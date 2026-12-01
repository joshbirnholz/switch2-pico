// USB descriptors: the device presents itself like a wired Nintendo Switch Pro
// Controller (057E:2009) or, in DualSense Edge mode, like a DualSense Edge
// (054C:0DF2); see core/src/usb_mode.c. Interface 0 is the controller's HID interface; in
// Switch 2 Pro Controller mode interface 1 is its command interface (bulk),
// and the rest move up by one. When
// WebUSB is enabled, interface 1 is a vendor interface for the configuration
// page and the device advertises USB 2.1 + a BOS descriptor (WebUSB landing
// page, Microsoft OS 2.0 descriptors for automatic WinUSB on Windows). With
// WebUSB disabled the descriptors match a genuine controller. A profile that
// uses the Joy-Con 2 mouse adds boot mouse interfaces after those. With the
// headphone audio (Pico 2 W, SInput or Switch 2 Pro mode) a USB speaker
// comes last (in Switch 2 Pro mode the real controller's Audio 1.0 function).

#include <assert.h>
#include <string.h>

#include "tusb.h"
#include "class/hid/hid.h"

#include "settings.h"
#include "usb_hid.h"
#include "usb_mode.h"
#include "webusb.h"
#if S2_HEADSET_AUDIO
#include "usb_audio.h"
#endif

#define USB_AUDIO_PRODUCT "Nintendo Switch 2 Pro Controller"

static bool has_audio(void) {
#if S2_HEADSET_AUDIO
    return usb_audio_present();
#else
    return false;
#endif
}

static tusb_desc_device_t s_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = 0x00,
    .bDeviceSubClass = 0x00,
    .bDeviceProtocol = 0x00,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x057E,
    .idProduct = 0x2009,
    .bcdDevice = 0x0200,
    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x03,
    .bNumConfigurations = 0x01,
};

uint8_t const *tud_descriptor_device_cb(void) {
    const usb_identity_t *id = usb_mode_identity();
    s_device.idVendor = id->vid;
    s_device.idProduct = id->pid;
    uint8_t cls = usb_mode_config_only() ? 0x00 : id->device_class;
    s_device.bDeviceClass = s_device.bDeviceSubClass = s_device.bDeviceProtocol = cls;
    if (has_audio()) {
        // AudioControl and the streaming interfaces share an association.
        s_device.bDeviceClass = TUSB_CLASS_MISC;
        s_device.bDeviceSubClass = MISC_SUBCLASS_COMMON;
        s_device.bDeviceProtocol = MISC_PROTOCOL_IAD;
    }
    // A distinct bcdDevice keeps Windows from reusing a cached "no MS OS
    // descriptor" answer from a genuine controller.
    s_device.bcdUSB = g_settings.webusb_enabled || usb_mode_config_only() ? 0x0210 : 0x0200;
    s_device.bcdDevice = (uint16_t)(id->bcd_device | (g_settings.webusb_enabled ? 1 : 0));
    // Distinguish the UAC2 layout from older cached UAC1 descriptors.
    if (has_audio()) s_device.bcdDevice |= 0x0010;
    return (uint8_t const *)&s_device;
}

uint8_t const *tud_descriptor_bos_cb(void) {
    return g_settings.webusb_enabled || usb_mode_config_only() ? usb_bos_descriptor() : NULL;
}

// ---------------------------------------------------------------------------
// Configuration descriptor
// ---------------------------------------------------------------------------
#define EP_IN  0x81
#define EP_OUT 0x01
#define EP_VENDOR_IN  0x82
#define EP_VENDOR_OUT 0x02
// Switch 2 Pro Controller mode: its command interface has the real one's
// endpoints (0x02 / 0x82), and the configuration interface these.
#define EP_NS2_CMD_OUT 0x02
#define EP_NS2_CMD_IN  0x82
#define EP_VENDOR_NS2_IN  0x88
#define EP_VENDOR_NS2_OUT 0x08
#define EP_MOUSE_IN   0x83   // .. 0x84 (one per Joy-Con 2)
#define EP_AUDIO_OUT  0x05
#define EP_AUDIO_NOTIFY 0x87
#define EP_AUDIO_IN   0x86   // the headset mic (S2_HEADSET_MIC)
#ifndef USB_AUDIO_DESC_LEN
#define USB_AUDIO_DESC_LEN 0
#endif
#define CONFIG_MAX (TUD_CONFIG_DESC_LEN + 64 + USB_NS2_CMD_ITF_DESC_LEN + TUD_VENDOR_DESC_LEN + USB_MOUSE_COUNT * USB_MOUSE_ITF_DESC_LEN + \
                    USB_AUDIO_DESC_LEN)

static uint8_t s_config[CONFIG_MAX];

uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    bool config_only = usb_mode_config_only();
    bool webusb = g_settings.webusb_enabled || config_only;
    uint16_t n = TUD_CONFIG_DESC_LEN;
    uint8_t itfs = 0;
    if (!config_only) {
        // Interface 0: the controller (HID, or XInput in Xbox 360 mode).
        n += usb_mode_interface_desc(s_config + n, (uint16_t)(sizeof s_config - n), 0, EP_IN, EP_OUT);
        itfs = 1;
    }
    bool ns2 = usb_mode_has_cmd_interface();
    if (ns2) {
        // Interface 1: the Switch 2 Pro Controller's commands.
        n += usb_ns2_cmd_interface_desc(s_config + n, (uint16_t)(sizeof s_config - n), itfs, EP_NS2_CMD_OUT, EP_NS2_CMD_IN);
        itfs++;
    }
    if (webusb) {
        // Interface 1 (0 when it's the only one, 2 in Switch 2 Pro mode):
        // WebUSB configuration (vendor class, bulk)
        const uint8_t vendor[] = {TUD_VENDOR_DESCRIPTOR(itfs, 4, ns2 ? EP_VENDOR_NS2_OUT : EP_VENDOR_OUT,
                                                        ns2 ? EP_VENDOR_NS2_IN : EP_VENDOR_IN, 64)};
        memcpy(s_config + n, vendor, sizeof vendor);
        n += sizeof vendor;
        itfs++;
    }
    if (usb_mode_has_mouse() && !config_only) {
        // Last: the Joy-Con 2 mice, (L) then (R) (the WebUSB interface keeps its number).
        for (uint8_t i = 0; i < USB_MOUSE_COUNT; i++) {
            n += usb_mouse_interface_desc(s_config + n, (uint16_t)(sizeof s_config - n), itfs, (uint8_t)(EP_MOUSE_IN + i));
            itfs++;
        }
    }
#if S2_HEADSET_AUDIO
    if (has_audio()) {
        n += usb_audio_desc(s_config + n, (uint16_t)(sizeof s_config - n), itfs, EP_AUDIO_OUT, EP_AUDIO_IN, EP_AUDIO_NOTIFY, 5);
        itfs += USB_AUDIO_ITF_COUNT;
    }
#endif
    // Configuration: bus powered, remote wakeup, 500 mA
    const uint8_t head[] = {9, TUSB_DESC_CONFIGURATION, U16_TO_U8S_LE(n), itfs, 1, 0, 0xA0, 0xFA};
    static_assert(sizeof head == TUD_CONFIG_DESC_LEN, "config header length");
    memcpy(s_config, head, sizeof head);
    return s_config;
}

// ---------------------------------------------------------------------------
// Strings
// ---------------------------------------------------------------------------
static const char *string_for(uint8_t index) {
    switch (index) {
    case 1: return usb_mode_identity()->manufacturer;
    // The product name stays the mode's even with the headphones: Steam
    // keys a controller's settings by it (with the name changed, Steam saw
    // a new controller and lost the user's button mapping). Linux names
    // the sound card after it too.
    case 2: return usb_mode_identity()->product;
    case 3: return usb_mode_serial();
    case 4: return "Switch2-Pico Config";
    case 5: return USB_AUDIO_PRODUCT;
    default: return NULL;
    }
}

static uint16_t s_str[48];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    uint8_t chr_count;
    if (index == 0) {
        s_str[1] = 0x0409;
        chr_count = 1;
    } else {
        const char *str = string_for(index);
        if (!str) return NULL;
        chr_count = (uint8_t)strlen(str);
        if (chr_count > 47) chr_count = 47;
        for (uint8_t i = 0; i < chr_count; i++) s_str[1 + i] = str[i];
    }
    s_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * chr_count + 2));
    return s_str;
}
