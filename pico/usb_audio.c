// USB speaker for the Pro Controller 2's headphone jack (see usb_audio.h).
//
// USB Audio Class 2.0 with connector controls and interrupt notifications.
// The host scales volume; playback remains adaptive and capture asynchronous.
//
// TinyUSB only queues the next receive from tud_task(), and the main loop is
// often busy for longer than the 1 ms between packets (Bluetooth, Wi-Fi):
// isochronous packets that find no buffer are lost. So we run the endpoint
// ourselves: double buffered, with no buffer interrupt, emptied and armed
// again at every start of frame (the class driver's SOF callback, in the
// USB interrupt). Each buffer has a whole frame of slack.
//
// Without a buffer interrupt the endpoint never shows in BUFF_STATUS, so
// TinyUSB's interrupt handler never sees it. (An earlier version took the
// packets in its own buffer interrupt handler ahead of TinyUSB's. A packet
// completing between the two handlers' reads of BUFF_STATUS reached TinyUSB,
// which panics on an endpoint it has no transfer for: the main loop stopped
// and the watchdog reset the dongle, minutes into a game.)

#include "usb_audio.h"

#include <string.h>

#include "hardware/structs/usb.h"
#include "tusb.h"

#include "headset_audio_pico.h"
#if S2_HEADSET_MIC
#include "headset_mic_pico.h"
#endif
#include "settings.h"
#include "usb_audio1.h"
#include "usb_mode.h"
#include "s2_link.h"
#include "ds5.h"

#define CHANNELS      (dual_audio() ? 4u : 2u)
static bool dual_audio(void) {
    return usb_mode_active() == USB_MODE_DUALSENSE || usb_mode_active() == USB_MODE_DUALSENSE_EDGE;
}
// Switch 2 Pro mode: the real controller's USB Audio 1.0 function, with its
// volume controls applied here (and a 2-channel microphone).
static bool uac1(void) {
    return usb_mode_active() == USB_MODE_SWITCH2_PRO;
}
static audio1_state_t s_a1;
static volatile float s_a1_gain[2] = {1.0f, 1.0f};
#define SAMPLE_BYTES  2
#define RATE          48000
// One more sample per channel than 1 ms holds: an adaptive endpoint's host
// may send 49 now and then.
#define EP_SIZE       ((RATE / 1000 + 1) * CHANNELS * SAMPLE_BYTES)
#if S2_HEADSET_MIC
#define MIC_EP_SIZE ((RATE / 1000 + 1) * SAMPLE_BYTES)
#define MIC_EP_BYTES_MAX ((RATE / 1000 + 1) * 2 * SAMPLE_BYTES)   // stereo (Switch 2 Pro mode)
#endif

// Buffer 1 starts 256 bytes after buffer 0 (the ISO offset field of the
// buffer control register); allocate room for both.
#define BUF1_OFFSET   (dual_audio() ? 512u : 256u)
#define ISO_OFFSET_256 ((dual_audio() ? 2u : 1u) << 27)
#define EP_ALLOC      (dual_audio() ? 1024u : 512u)

static struct {
    uint8_t itf_ac;   // AudioStreaming is itf_ac + 1
    uint8_t ep_out;
    uint8_t ep_notify;
    uint8_t notify_pending;
    uint8_t jack_last;
    uint8_t notify_buf[6];
    volatile uint8_t alt;
    volatile bool running;   // the endpoint is set up and armed by us
    uint8_t next;            // the buffer the next packet goes to (0, 1)
    tusb_desc_endpoint_t const *ep_desc;
    // The endpoint's buffer control register and buffers in the USB RAM.
    io_rw_32 *buf_ctrl;
    const volatile uint32_t *buf;
#if S2_HEADSET_MIC
    // The microphone (AudioStreaming itf_ac + 2), set up the same way.
    volatile uint8_t mic_alt;
    volatile bool mic_running;
    uint8_t mic_next;
    tusb_desc_endpoint_t const *mic_ep_desc;
    io_rw_32 *mic_buf_ctrl;
    volatile uint32_t *mic_buf;
#endif
} s_audio;

CFG_TUSB_MEM_SECTION CFG_TUSB_MEM_ALIGN static uint8_t s_ctrl[14];

// Write the buffer control register: the bits, then 12 cycles later the
// same with AVAIL (RP2350 datasheet, USB "concurrent access").
static void __not_in_flash_func(buf_ctrl_set)(io_rw_32 *reg, uint32_t v, uint32_t avail) {
    *reg = v;
    busy_wait_at_least_cycles(12);
    *reg = v | avail;
}

static void arm_both(void) {
    // Isochronous: always DATA0. SEL: start with buffer 0.
    buf_ctrl_set(s_audio.buf_ctrl, ISO_OFFSET_256 | USB_BUF_CTRL_SEL | EP_SIZE | EP_SIZE << 16,
                 USB_BUF_CTRL_AVAIL | USB_BUF_CTRL_AVAIL << 16);
    s_audio.next = 0;
}

// Take buffer b's packet and arm it again. Done right after a start of
// frame: the other buffer may be armed, but its packet (130 us on the wire)
// can't have completed yet, so rewriting its half of the register is safe.
static void __not_in_flash_func(take)(uint32_t bc, int b) {
    uint32_t shift = b ? 16u : 0u;
    uint32_t len = (bc >> shift) & USB_BUF_CTRL_LEN_MASK;
    // A stereo sample is one word of the buffer (L, then R, little-endian).
    if (s_audio.alt == 1) {
        const volatile uint32_t *pcm = s_audio.buf + (b ? BUF1_OFFSET / 4 : 0);
        uint32_t frames = len / (CHANNELS * SAMPLE_BYTES);
        if (dual_audio()) {
            uint32_t stereo[49];
            if (frames > 49) frames = 49;
            for (uint32_t i = 0; i < frames; i++) stereo[i] = pcm[i * 2];
            ds5_audio_push(pcm + 1, frames, 2);
            headset_audio_pcm(stereo, frames);
        } else if (uac1() && s_a1_gain[0] != 1.0f) {
            uint32_t stereo[49];
            if (frames > 49) frames = 49;
            audio1_apply_gain(pcm, stereo, frames, s_a1_gain[0]);
            headset_audio_pcm(stereo, frames);
        } else headset_audio_pcm(pcm, frames);
    }
    uint32_t other = bc & (0xffffu << (16u - shift)) & ~ISO_OFFSET_256 & ~USB_BUF_CTRL_SEL;
    buf_ctrl_set(s_audio.buf_ctrl, other | ISO_OFFSET_256 | (uint32_t)EP_SIZE << shift, USB_BUF_CTRL_AVAIL << shift);
}

#if S2_HEADSET_MIC
// Fill microphone buffer b with the next packet and hand it to the hardware
// (FULL: data to send). Update only this bank: the host can finish the
// other IN bank while we prepare PCM, even immediately after SOF.
static void __not_in_flash_func(mic_fill)(int b) {
    static int16_t pcm[MIC_EP_SIZE / 2 + 1];
    // Keep the packet-size controller advancing while the host is closed,
    // as it did before the reopen fix. Only silence the outgoing payload.
    uint32_t n = headset_mic_read(pcm, MIC_EP_SIZE / 2);
    if (s_audio.mic_alt != 1) memset(pcm, 0, n * sizeof pcm[0]);
    pcm[n] = 0;
    volatile uint32_t *dst = s_audio.mic_buf + (b ? 256u / 4 : 0);
    uint32_t bytes = n * SAMPLE_BYTES;
    if (uac1()) {
        // Two channels, like the real controller's microphone: the mono
        // headset mic on both, at the "Mic Capture" volume.
        float g = s_a1_gain[1];
        for (uint32_t i = 0; i < n; i++) {
            float v = (float)pcm[i] * g;
            int16_t x = v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : (int16_t)v;
            dst[i] = (uint16_t)x | (uint32_t)(uint16_t)x << 16;
        }
        bytes = n * 2 * SAMPLE_BYTES;
    } else {
        for (uint32_t i = 0; i < (n + 1) / 2; i++) dst[i] = (uint16_t)pcm[2 * i] | (uint32_t)(uint16_t)pcm[2 * i + 1] << 16;
    }
    // DPRAM supports independent 16-bit accesses. A whole-word read/modify/
    // write can resurrect the other bank's AVAIL/FULL bits after hardware
    // clears them, losing synchronization with the host. Preserve the ISO
    // offset in bank 1 without touching bank 0 (or vice versa).
    volatile uint16_t *ctrl = (volatile uint16_t *)s_audio.mic_buf_ctrl + b;
    uint16_t half = (uint16_t)(bytes | USB_BUF_CTRL_FULL |
                               (b ? (1u << 27) >> 16 : 0));
    *ctrl = half;
    busy_wait_at_least_cycles(12);
    *ctrl = (uint16_t)(half | USB_BUF_CTRL_AVAIL);
}

static void __not_in_flash_func(mic_sof)(void) {
    // Keep both buffers queued: the host takes one per frame, alternately.
    for (int i = 0; i < 2; i++) {
        uint32_t bc = *s_audio.mic_buf_ctrl;
        int b = s_audio.mic_next;
        if ((bc >> (b ? 16 : 0)) & USB_BUF_CTRL_AVAIL) return;   // still waiting to go
        mic_fill(b);
        s_audio.mic_next = (uint8_t)(b ^ 1);
    }
}
#endif

// Diagnostics: start-of-frame callbacks that found both buffers full or
// were out of step, and frame numbers skipped between callbacks.
static volatile uint32_t s_both_full, s_out_of_step, s_frames_skipped;
static uint32_t s_last_frame;

void usb_audio_stats(uint32_t *both_full, uint32_t *out_of_step, uint32_t *frames_skipped) {
    *both_full = s_both_full;
    *out_of_step = s_out_of_step;
    *frames_skipped = s_frames_skipped;
    s_both_full = s_out_of_step = s_frames_skipped = 0;
}

static void __not_in_flash_func(audio_sof)(uint8_t rhport, uint32_t frame_count) {
    (void)rhport;
#if S2_HEADSET_MIC
    if (s_audio.mic_running) mic_sof();
#endif
    if (!s_audio.running) return;
    uint32_t gap = (frame_count - s_last_frame) & 0x7ffu;
    if (gap > 1 && s_last_frame) s_frames_skipped += gap - 1;
    s_last_frame = frame_count;
    {
        uint32_t bc = *s_audio.buf_ctrl;
        if ((bc & USB_BUF_CTRL_FULL) && (bc & (USB_BUF_CTRL_FULL << 16))) s_both_full++;
    }
    // Usually one buffer is full; both after a late start of frame. In the
    // order they were filled, starting with s_audio.next.
    for (int i = 0; i < 2; i++) {
        uint32_t bc = *s_audio.buf_ctrl;
        int b = s_audio.next;
        if (!((bc >> (b ? 16 : 0)) & USB_BUF_CTRL_FULL)) {
            b ^= 1;   // out of step (a packet lost): follow the hardware
            if (!((bc >> (b ? 16 : 0)) & USB_BUF_CTRL_FULL)) return;
            s_out_of_step++;
        }
        take(bc, b);
        s_audio.next = (uint8_t)(b ^ 1);
    }
}

bool usb_audio_present(void) {
    // A Pro Controller 2 (the controller type the dongle started for) in
    // SInput mode, with headphone audio on, or a DualSense mode. Latched like the USB mode:
    // descriptors must not change.
    static int present = -1;
    if (usb_mode_config_only()) return false;
    if (present < 0) {
        // DualSense modes always have it: the actuators are audio channels.
        present = dual_audio() || (settings_mode_has_headset_audio(usb_mode_active()) && settings_boot_audio(&g_settings));
    }
    return present == 1;
}

uint16_t usb_audio_desc(uint8_t *buf, uint16_t cap, uint8_t itf, uint8_t ep_out,
                        uint8_t ep_in, uint8_t ep_notify, uint8_t str_idx) {
    if (uac1()) return audio1_descriptor(buf, cap, itf, ep_out, ep_in, str_idx);
    return dual_audio() ? audio2_haptic_descriptor(buf, cap, itf, ep_out, ep_in, ep_notify, str_idx) :
                          audio2_descriptor(buf, cap, itf, ep_out, ep_in, ep_notify, str_idx);
}

// Main loop only: retain changes while an interrupt transfer is outstanding.
void usb_audio_task(void) {
    if (!s_audio.ep_notify || !tud_mounted() || tud_suspended()) return;
    uint8_t jack = s2_link_headset_jack();
    uint8_t changed = jack ^ s_audio.jack_last;
    if (dual_audio()) changed &= ~1u; // the actuator channels are always connected
    if (changed & 1) s_audio.notify_pending |= 1;
#if S2_HEADSET_MIC
    if (changed & 2) s_audio.notify_pending |= 2;
#endif
    s_audio.jack_last = jack;
    if (!s_audio.notify_pending || usbd_edpt_busy(0, s_audio.ep_notify)) return;
    if (!usbd_edpt_claim(0, s_audio.ep_notify)) return;
    uint8_t bit = (s_audio.notify_pending & 1) ? 1 : 2;
    audio2_notification(s_audio.notify_buf, s_audio.itf_ac,
                        bit == 1 ? AUDIO2_TERMINAL_HEADPHONES : AUDIO2_TERMINAL_MIC);
    if (usbd_edpt_xfer(0, s_audio.ep_notify, s_audio.notify_buf, 6))
        s_audio.notify_pending &= ~bit;
    else
        usbd_edpt_release(0, s_audio.ep_notify);
}

bool usb_audio_streaming(void) {
    return s_audio.alt == 1 && tud_mounted() && !tud_suspended();
}

bool usb_audio_active(void) {
    bool open = s_audio.alt == 1;
#if S2_HEADSET_MIC
    open = open || s_audio.mic_alt == 1;
#endif
    return open && tud_mounted() && !tud_suspended();
}

static void a1_reset(void) {
    audio1_reset(&s_a1);
    s_a1_gain[0] = s_a1_gain[1] = 1.0f;
}

static void audio_init(void) {
    memset(&s_audio, 0, sizeof s_audio);
    a1_reset();
}

static bool audio_deinit(void) {
    return true;
}

static void audio_reset(uint8_t rhport) {
    (void)rhport;
    s_audio.running = false;   // before the rest, for audio_sof()
#if S2_HEADSET_MIC
    s_audio.mic_running = false;
#endif
    memset(&s_audio, 0, sizeof s_audio);
    a1_reset();
    // A bus reset need not be preceded by SET_INTERFACE(0). Clear the codec
    // side's open flags too, or the old mic session can survive a USB reset.
    ds5_audio_reset();
    headset_audio_usb_stream(false);
#if S2_HEADSET_MIC
    headset_audio_usb_mic(false);
#endif
}

static uint16_t audio_open(uint8_t rhport, tusb_desc_interface_t const *desc_itf, uint16_t max_len) {
    TU_VERIFY(desc_itf->bInterfaceClass == TUSB_CLASS_AUDIO && desc_itf->bInterfaceSubClass == 0x01, 0);
    // Take the whole function: everything up to the next interface that isn't ours.
    uint8_t const *p = (uint8_t const *)desc_itf, *end = p + max_len;
    uint8_t const itf = desc_itf->bInterfaceNumber;
    uint16_t len = 0;
    while (p + len < end) {
        uint8_t const *d = p + len;
        if (tu_desc_type(d) == TUSB_DESC_INTERFACE_ASSOCIATION) break;
        if (tu_desc_type(d) == TUSB_DESC_INTERFACE) {
            uint8_t n = ((tusb_desc_interface_t const *)d)->bInterfaceNumber;
            if (n < itf || n >= itf + USB_AUDIO_ITF_COUNT) break;
        }
        if (tu_desc_type(d) == TUSB_DESC_ENDPOINT) {
            tusb_desc_endpoint_t const *e = (tusb_desc_endpoint_t const *)d;
            if (e->bmAttributes.xfer == TUSB_XFER_INTERRUPT) {
                s_audio.ep_notify = e->bEndpointAddress;
                TU_ASSERT(usbd_edpt_open(rhport, e), 0);
                len = (uint16_t)(len + tu_desc_len(d));
                continue;
            }
#if S2_HEADSET_MIC
            if (tu_edpt_dir(e->bEndpointAddress) == TUSB_DIR_IN) s_audio.mic_ep_desc = e;
            else
#endif
            s_audio.ep_desc = e;
        }
        len = (uint16_t)(len + tu_desc_len(d));
    }
    TU_ASSERT(s_audio.ep_desc, 0);
    s_audio.itf_ac = itf;
    s_audio.ep_out = s_audio.ep_desc->bEndpointAddress;
    s_audio.alt = 0;
    s_audio.running = false;   // allocating resets the endpoint
    TU_ASSERT(usbd_edpt_iso_alloc(rhport, s_audio.ep_out, EP_ALLOC), 0);
#if S2_HEADSET_MIC
    TU_ASSERT(s_audio.mic_ep_desc, 0);
    s_audio.mic_alt = 0;
    s_audio.mic_running = false;
    TU_ASSERT(usbd_edpt_iso_alloc(rhport, s_audio.mic_ep_desc->bEndpointAddress, 512u), 0);
#endif
    return len;
}

static bool set_alt(uint8_t rhport, uint8_t alt) {
    s_audio.alt = alt;
    // Once enabled, the endpoint stays armed through alternate 0 (the host
    // sends nothing then): set it up the first time only.
    if (alt == 1 && !s_audio.running) {
        TU_ASSERT(usbd_edpt_iso_activate(rhport, s_audio.ep_desc));
        uint8_t num = tu_edpt_number(s_audio.ep_out);
        io_rw_32 *ep_ctrl = &usb_dpram->ep_ctrl[num - 1].out;
        // Double buffered, and no buffer interrupt (see the top).
        *ep_ctrl = (*ep_ctrl & ~(EP_CTRL_INTERRUPT_PER_BUFFER | EP_CTRL_INTERRUPT_PER_DOUBLE_BUFFER)) |
                   EP_CTRL_DOUBLE_BUFFERED_BITS;
        s_audio.buf = (const volatile uint32_t *)((uintptr_t)usb_dpram + (*ep_ctrl & 0xffc0u));
        s_audio.buf_ctrl = &usb_dpram->ep_buf_ctrl[num].out;
        arm_both();
        s_audio.running = true;
        usbd_sof_enable(rhport, SOF_CONSUMER_AUDIO, true);
    }
    if (!alt) ds5_audio_reset();
    headset_audio_usb_stream(alt == 1);
    return true;
}

#if S2_HEADSET_MIC
static bool set_mic_alt(uint8_t rhport, uint8_t alt) {
    s_audio.mic_alt = alt;
    headset_audio_usb_mic(alt == 1); // flush PCM before any new USB packets
    if (alt == 1 && !s_audio.mic_running) {
        TU_ASSERT(usbd_edpt_iso_activate(rhport, s_audio.mic_ep_desc));
        uint8_t num = tu_edpt_number(s_audio.mic_ep_desc->bEndpointAddress);
        io_rw_32 *ep_ctrl = &usb_dpram->ep_ctrl[num - 1].in;
        *ep_ctrl = (*ep_ctrl & ~(EP_CTRL_INTERRUPT_PER_BUFFER | EP_CTRL_INTERRUPT_PER_DOUBLE_BUFFER)) |
                   EP_CTRL_DOUBLE_BUFFERED_BITS;
        s_audio.mic_buf = (volatile uint32_t *)((uintptr_t)usb_dpram + (*ep_ctrl & 0xffc0u));
        s_audio.mic_buf_ctrl = &usb_dpram->ep_buf_ctrl[num].in;
        *s_audio.mic_buf_ctrl = (1u << 27) | USB_BUF_CTRL_SEL;
        s_audio.mic_next = 0;
        s_audio.mic_running = true;
        usbd_sof_enable(rhport, SOF_CONSUMER_AUDIO, true);
    }
    if (alt == 0 && s_audio.mic_buf) {
        // Leave the running endpoint's bank selector/control alone. Resetting
        // it on each open can lose IN polls. Zero both queued payloads instead:
        // no old samples can survive into the next capture. Closed SOF fills
        // also use silence until the host opens this interface again.
        for (uint32_t i = 0; i < (MIC_EP_BYTES_MAX + 3) / 4; i++) {
            s_audio.mic_buf[i] = 0;
            s_audio.mic_buf[256u / 4 + i] = 0;
        }
    }
    return true;
}
#endif

// Audio 1.0 class requests: feature units on AudioControl, sampling
// frequency on the endpoints.
static bool uac1_control(uint8_t rhport, uint8_t stage, tusb_control_request_t const *request) {
    if (request->bmRequestType_bit.type != TUSB_REQ_TYPE_CLASS) return false;
    bool to_ep = request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_ENDPOINT;
    if (!to_ep && (request->bmRequestType_bit.recipient != TUSB_REQ_RCPT_INTERFACE ||
                   tu_u16_low(request->wIndex) != s_audio.itf_ac)) return false;
    uint8_t ep = tu_u16_low(request->wIndex);
    bool in = request->bmRequestType_bit.direction == TUSB_DIR_IN;
    uint16_t len = tu_min16(request->wLength, sizeof s_ctrl);
    if (in) {
        if (stage != CONTROL_STAGE_SETUP) return true;
        int n = audio1_request(&s_a1, to_ep, tu_u16_high(request->wIndex), ep, tu_edpt_dir(ep) == TUSB_DIR_IN,
                               request->bRequest, request->wValue, s_ctrl, len);
        if (n < 0) return false;
        return tud_control_xfer(rhport, request, s_ctrl, tu_min16((uint16_t)n, request->wLength));
    }
    if (stage == CONTROL_STAGE_SETUP) {
        if (!request->wLength || request->wLength > sizeof s_ctrl) return false;
        return tud_control_xfer(rhport, request, s_ctrl, request->wLength);
    }
    if (stage == CONTROL_STAGE_DATA) {
        int n = audio1_request(&s_a1, to_ep, tu_u16_high(request->wIndex), ep, tu_edpt_dir(ep) == TUSB_DIR_IN,
                               request->bRequest, request->wValue, s_ctrl, len);
        if (n < 0) return false;
        s_a1_gain[0] = audio1_gain(&s_a1, 0);
        s_a1_gain[1] = audio1_gain(&s_a1, 1);
    }
    return true;
}

static bool audio_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const *request) {
    uint8_t const type = request->bmRequestType_bit.type;
    if (request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_INTERFACE && type == TUSB_REQ_TYPE_STANDARD) {
        uint8_t const itf = tu_u16_low(request->wIndex);
        switch (request->bRequest) {
        case TUSB_REQ_SET_INTERFACE:
            if (stage != CONTROL_STAGE_SETUP) return true;
            if (itf == s_audio.itf_ac + 1) {
                TU_VERIFY(request->wValue <= 1);
                TU_VERIFY(set_alt(rhport, (uint8_t)request->wValue));
#if S2_HEADSET_MIC
            } else if (itf == s_audio.itf_ac + 2) {
                TU_VERIFY(request->wValue <= 1);
                TU_VERIFY(set_mic_alt(rhport, (uint8_t)request->wValue));
#endif
            } else {
                TU_VERIFY(request->wValue == 0);
            }
            return tud_control_status(rhport, request);
        case TUSB_REQ_GET_INTERFACE:
            if (stage != CONTROL_STAGE_SETUP) return true;
            s_ctrl[0] = itf == s_audio.itf_ac + 1 ? s_audio.alt : 0;
#if S2_HEADSET_MIC
            if (itf == s_audio.itf_ac + 2) s_ctrl[0] = s_audio.mic_alt;
#endif
            return tud_control_xfer(rhport, request, s_ctrl, 1);
        default:
            return false;
        }
    }
    if (uac1()) return uac1_control(rhport, stage, request);
    // UAC2 controls address entities on AudioControl, never endpoints.
    if (type != TUSB_REQ_TYPE_CLASS ||
        request->bmRequestType_bit.recipient != TUSB_REQ_RCPT_INTERFACE ||
        request->bmRequestType_bit.direction != TUSB_DIR_IN ||
        tu_u16_low(request->wIndex) != s_audio.itf_ac) return false;
    if (stage != CONTROL_STAGE_SETUP) return true;
    uint8_t jack = s2_link_headset_jack();
    uint16_t n = audio2_get(tu_u16_high(request->wIndex), tu_u16_high(request->wValue),
                           tu_u16_low(request->wValue), request->bRequest,
                           (jack & 1) != 0, (jack & 2) != 0, s_ctrl, sizeof s_ctrl);
    if (dual_audio() && tu_u16_high(request->wIndex) == AUDIO2_TERMINAL_HEADPHONES &&
        tu_u16_high(request->wValue) == AUDIO2_CONNECTOR_CONTROL && n == 6) {
        s_ctrl[0] = 4; s_ctrl[1] = 0x33; // always expose the haptic channels without a headset
    }
    if (!n) return false;
    return tud_control_xfer(rhport, request, s_ctrl, tu_min16(n, request->wLength));
}

static bool audio_xfer_cb(uint8_t rhport, uint8_t ep_addr, xfer_result_t result, uint32_t xferred_bytes) {
    return true;   // the endpoint is handled in audio_sof()
}

const usbd_class_driver_t usb_audio_driver = {
#if CFG_TUSB_DEBUG >= 2
    .name = "AUDIO",
#else
    .name = NULL,
#endif
    .init = audio_init,
    .deinit = audio_deinit,
    .reset = audio_reset,
    .open = audio_open,
    .control_xfer_cb = audio_control_xfer_cb,
    .xfer_cb = audio_xfer_cb,
    .sof = audio_sof,
};
