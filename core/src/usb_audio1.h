#ifndef S2P_USB_AUDIO1_H
#define S2P_USB_AUDIO1_H

// The Switch 2 Pro Controller's own USB audio function (USB Audio Class
// 1.0), as the real controller has it over USB-C: 48 kHz 16-bit stereo
// playback with a mute / volume feature unit ("PCM Playback", -39..+39 dB)
// and, with S2_HEADSET_MIC, a 2-channel microphone with its own ("Mic
// Capture"). No host or board dependencies.

#include <stdbool.h>
#include <stdint.h>

#define AUDIO1_TERMINAL_USB_OUT    1
#define AUDIO1_UNIT_PLAYBACK       2
#define AUDIO1_TERMINAL_HEADPHONES 3
#define AUDIO1_TERMINAL_MIC        4
#define AUDIO1_UNIT_MIC            5
#define AUDIO1_TERMINAL_USB_IN     6

#if S2_HEADSET_MIC
#define AUDIO1_INTERFACE_COUNT 3
#define AUDIO1_DESCRIPTOR_LENGTH 193
#else
#define AUDIO1_INTERFACE_COUNT 2
#define AUDIO1_DESCRIPTOR_LENGTH 109
#endif

#define AUDIO1_RATE        48000
#define AUDIO1_EP_SIZE     196       // 49 stereo 16-bit samples
#define AUDIO1_VOL_MIN     (-39 * 256)
#define AUDIO1_VOL_MAX     (39 * 256)
#define AUDIO1_VOL_RES     256

// Interface association, AudioControl `itf`, playback streaming `itf` + 1
// (endpoint `ep_out`), microphone streaming `itf` + 2 (`ep_in`).
uint16_t audio1_descriptor(uint8_t *buf, uint16_t cap, uint8_t itf, uint8_t ep_out, uint8_t ep_in, uint8_t str);

// The feature units' controls (index 0 playback, 1 microphone).
typedef struct {
    bool mute[2];
    int16_t volume[2];     // 1/256 dB
    uint32_t rate[2];      // the endpoints' sampling frequency
} audio1_state_t;
void audio1_reset(audio1_state_t *s);

// A class request. `entity` is wIndex's high byte for an interface request,
// `ep` the endpoint address for an endpoint request (`to_endpoint`), and
// `data` / `len` the request's data (what the host sent for a SET; the
// reply buffer, `len` its size, for a GET). Returns the reply length for a
// GET, `len` for a SET it took, -1 to stall.
int audio1_request(audio1_state_t *s, bool to_endpoint, uint8_t entity, uint8_t ep, bool ep_is_in,
                   uint8_t request, uint16_t wvalue, uint8_t *data, uint16_t len);

// The linear gain a feature unit applies (0 when muted).
float audio1_gain(const audio1_state_t *s, int unit);

// `n` stereo samples (L in the low half) at `gain`, saturated.
void audio1_apply_gain(const volatile uint32_t *in, uint32_t *out, uint32_t n, float gain);

#endif
