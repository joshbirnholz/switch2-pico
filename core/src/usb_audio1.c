// The Switch 2 Pro Controller's USB Audio Class 1.0 function (see usb_audio1.h).
#include "usb_audio1.h"

#include <math.h>
#include <string.h>

#define LE16(x) (uint8_t)(x), (uint8_t)((x) >> 8)
#define LE24(x) (uint8_t)(x), (uint8_t)((x) >> 8), (uint8_t)((x) >> 16)

#if S2_HEADSET_MIC
#define AC_HEADER_LEN 10
#define AC_LENGTH (AC_HEADER_LEN + 12 + 10 + 9 + 12 + 10 + 9)
#else
#define AC_HEADER_LEN 9
#define AC_LENGTH (AC_HEADER_LEN + 12 + 10 + 9)
#endif

uint16_t audio1_descriptor(uint8_t *buf, uint16_t cap, uint8_t itf, uint8_t ep_out, uint8_t ep_in, uint8_t str) {
    (void)ep_in;
    const uint8_t as = (uint8_t)(itf + 1);
    const uint8_t d[] = {
        8, 11, itf, AUDIO1_INTERFACE_COUNT, 1, 1, 0, str,   // IAD
        9, 4, itf, 0, 0, 1, 1, 0, str,                      // AudioControl
#if S2_HEADSET_MIC
        AC_HEADER_LEN, 0x24, 1, LE16(0x0100), LE16(AC_LENGTH), 2, as, (uint8_t)(as + 1),
#else
        AC_HEADER_LEN, 0x24, 1, LE16(0x0100), LE16(AC_LENGTH), 1, as,
#endif
        // Playback: USB streaming -> feature unit (master mute, volume) -> headphones.
        12, 0x24, 2, AUDIO1_TERMINAL_USB_OUT, LE16(0x0101), 0, 2, LE16(0x0003), 0, 0,
        10, 0x24, 6, AUDIO1_UNIT_PLAYBACK, AUDIO1_TERMINAL_USB_OUT, 1, 0x03, 0, 0, 0,
        9, 0x24, 3, AUDIO1_TERMINAL_HEADPHONES, LE16(0x0302), 0, AUDIO1_UNIT_PLAYBACK, 0,
#if S2_HEADSET_MIC
        // Capture: microphone (2 channels) -> feature unit -> USB streaming.
        12, 0x24, 2, AUDIO1_TERMINAL_MIC, LE16(0x0201), 0, 2, LE16(0x0003), 0, 0,
        10, 0x24, 6, AUDIO1_UNIT_MIC, AUDIO1_TERMINAL_MIC, 1, 0x03, 0, 0, 0,
        9, 0x24, 3, AUDIO1_TERMINAL_USB_IN, LE16(0x0101), 0, AUDIO1_UNIT_MIC, 0,
#endif
        9, 4, as, 0, 0, 1, 2, 0, 0,
        9, 4, as, 1, 1, 1, 2, 0, 0,
        7, 0x24, 1, AUDIO1_TERMINAL_USB_OUT, 1, LE16(0x0001),
        11, 0x24, 2, 1, 2, 2, 16, 1, LE24(AUDIO1_RATE),
        9, 5, ep_out, 0x09, LE16(AUDIO1_EP_SIZE), 1, 0, 0,   // adaptive OUT
        7, 0x25, 1, 0x01, 0, LE16(0),                       // sampling frequency control
#if S2_HEADSET_MIC
        9, 4, (uint8_t)(as + 1), 0, 0, 1, 2, 0, 0,
        9, 4, (uint8_t)(as + 1), 1, 1, 1, 2, 0, 0,
        7, 0x24, 1, AUDIO1_TERMINAL_USB_IN, 1, LE16(0x0001),
        11, 0x24, 2, 1, 2, 2, 16, 1, LE24(AUDIO1_RATE),
        9, 5, ep_in, 0x05, LE16(AUDIO1_EP_SIZE), 1, 0, 0,    // asynchronous IN
        7, 0x25, 1, 0x01, 0, LE16(0),
#endif
    };
    _Static_assert(sizeof d == AUDIO1_DESCRIPTOR_LENGTH, "UAC1 descriptor length");
    if (cap < sizeof d) return 0;
    memcpy(buf, d, sizeof d);
    return sizeof d;
}

void audio1_reset(audio1_state_t *s) {
    memset(s, 0, sizeof *s);
    s->rate[0] = s->rate[1] = AUDIO1_RATE;
}

enum { SET_CUR = 0x01, GET_CUR = 0x81, GET_MIN = 0x82, GET_MAX = 0x83, GET_RES = 0x84 };
enum { CS_MUTE = 1, CS_VOLUME = 2, CS_SAMPLING_FREQ = 1 };

static int put16(uint8_t *data, uint16_t len, int16_t v) {
    if (len < 2) return -1;
    data[0] = (uint8_t)v;
    data[1] = (uint8_t)((uint16_t)v >> 8);
    return 2;
}

int audio1_request(audio1_state_t *s, bool to_endpoint, uint8_t entity, uint8_t ep, bool ep_is_in,
                   uint8_t request, uint16_t wvalue, uint8_t *data, uint16_t len) {
    uint8_t cs = (uint8_t)(wvalue >> 8), cn = (uint8_t)wvalue;
    if (to_endpoint) {
        (void)ep;
        int i = ep_is_in ? 1 : 0;
#if !S2_HEADSET_MIC
        if (i) return -1;
#endif
        if (cs != CS_SAMPLING_FREQ || len < 3) return -1;
        if (request == SET_CUR) {
            uint32_t r = data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16;
            if (r != AUDIO1_RATE) return -1;   // the only rate it has
            s->rate[i] = r;
            return 3;
        }
        if (request == GET_CUR) {
            data[0] = (uint8_t)s->rate[i];
            data[1] = (uint8_t)(s->rate[i] >> 8);
            data[2] = (uint8_t)(s->rate[i] >> 16);
            return 3;
        }
        return -1;
    }
    int u;
    if (entity == AUDIO1_UNIT_PLAYBACK) u = 0;
#if S2_HEADSET_MIC
    else if (entity == AUDIO1_UNIT_MIC) u = 1;
#endif
    else return -1;
    if (cn != 0) return -1;   // master channel only
    if (cs == CS_MUTE) {
        if (len < 1) return -1;
        if (request == SET_CUR) { s->mute[u] = data[0] != 0; return 1; }
        if (request == GET_CUR) { data[0] = s->mute[u]; return 1; }
        return -1;
    }
    if (cs == CS_VOLUME) {
        switch (request) {
        case SET_CUR: {
            if (len < 2) return -1;
            int16_t v = (int16_t)(data[0] | data[1] << 8);
            if (v < AUDIO1_VOL_MIN) v = AUDIO1_VOL_MIN;
            if (v > AUDIO1_VOL_MAX) v = AUDIO1_VOL_MAX;
            s->volume[u] = v;
            return 2;
        }
        case GET_CUR: return put16(data, len, s->volume[u]);
        case GET_MIN: return put16(data, len, AUDIO1_VOL_MIN);
        case GET_MAX: return put16(data, len, AUDIO1_VOL_MAX);
        case GET_RES: return put16(data, len, AUDIO1_VOL_RES);
        default: return -1;
        }
    }
    return -1;
}

float audio1_gain(const audio1_state_t *s, int unit) {
    if (s->mute[unit]) return 0.0f;
    return powf(10.0f, (float)s->volume[unit] / 256.0f / 20.0f);
}

static inline int16_t sat16(float v) {
    if (v > 32767.0f) return 32767;
    if (v < -32768.0f) return -32768;
    return (int16_t)v;
}

void audio1_apply_gain(const volatile uint32_t *in, uint32_t *out, uint32_t n, float gain) {
    for (uint32_t i = 0; i < n; i++) {
        uint32_t w = in[i];
        int16_t l = sat16((float)(int16_t)(w & 0xFFFF) * gain);
        int16_t r = sat16((float)(int16_t)(w >> 16) * gain);
        out[i] = (uint16_t)l | (uint32_t)(uint16_t)r << 16;
    }
}
