#ifndef S2P_NS2PRO_H
#define S2P_NS2PRO_H

#ifdef __cplusplus
extern "C" {
#endif

// Emulated wired Nintendo Switch 2 Pro Controller (057E:2069), laid out like
// the real one on USB:
//   interface 0  HID: 64-byte input reports 0x05 (with raw motion) or 0x09
//                (the Pro Controller's own, with a packed motion block),
//                output report 0x02 (HD rumble, both actuators)
//   interface 1  vendor class, bulk OUT / IN: commands and their replies, in
//                the same framing as over Bluetooth ([cmd] 91 00 [sub] 00
//                [len] 00 00 [data]; replies [cmd] 01 [seq] [sub] 10 78 00 00)
//   then, with headphone audio, the controller's USB Audio 1.0 function.
// Nothing arrives on the HID endpoint until the host has sent "start output"
// (03/0D), like the real controller. The host picks the report (03/0A).
//
// Built from SDL's SDL_hidapi_switch2.c (what it sends and reads), VIIPER's
// ns2pro device (descriptors, replies) and the AnyController fork's driver.
// Buttons come from the mode's generic map (gp_out_t) by Nintendo label:
// South B, East A, West Y, North X, GP_MIC Capture, GP_FN_L / GP_FN_R GL /
// GR, GP_MISC C.

#include <stdbool.h>
#include <stdint.h>

#include "hd_rumble.h"
#include "mapping.h"
#include "procon.h"
#include "s2_proto.h"

#define NS2PRO_REPORT_LEN   64
#define NS2PRO_REPORT_05    0x05
#define NS2PRO_REPORT_09    0x09
#define NS2PRO_OUT_RUMBLE   0x02
#define NS2PRO_CMD_MAX      64
#define NS2PRO_REPLY_MAX    (16 + 0x40)
// Stick values the emulation reports reach +-NS2PRO_STICK_RANGE around 2048;
// the factory calibration it hands out says the same.
#define NS2PRO_STICK_RANGE  S1_STICK_RANGE
// Raw IMU units of report 0x05: 4096 per g; gyro full scale 34.8 rad/s
// (the timestamps count microseconds, which is how SDL and AnyController
// pick that scale).
#define NS2PRO_ACCEL_LSB_PER_G   4096.0f
#define NS2PRO_GYRO_FULL_SCALE   34.8f

void ns2pro_init(void);
void ns2pro_task(void);
void ns2pro_get_status(procon_status_t *out);

// Latest controller state; `gp` holds the mapped GP_BIT() buttons. `in` NULL
// (or connected false) sends neutral input.
void ns2pro_set_input(const s2_input_t *in, const mapping_ctx_t *ctx, uint32_t gp, bool connected);

const uint8_t *ns2pro_report_descriptor(uint16_t *len);
// HID output report (rumble).
void ns2pro_on_output(const uint8_t *buf, uint16_t len, bool via_control, uint8_t control_report_id);
// A command from the bulk OUT endpoint (main loop).
void ns2pro_on_command(const uint8_t *buf, uint16_t len);

// ---- pure helpers (unit tested) ----
typedef struct {
    uint32_t buttons;                  // S2_BTN_* (the controller's own bits)
    uint16_t stick_l[2], stick_r[2];   // 12-bit, center 2048, y up
    float accel_g[3], gyro_dps[3];     // SDL frame (see mapping_imu_sdl())
    bool motion;                       // the IMU values are valid
    uint16_t battery_mv;
    uint8_t charge_state;              // as the controller reports it
    uint8_t power_info;                // report 0x09's byte 2
} ns2pro_state_t;

// The S2_BTN_* bits for the mode's generic buttons.
uint32_t ns2pro_buttons_from_gp(uint32_t gp);

// Report 0x05. `imu_us` 0: the IMU is off (no timestamp, no motion).
void ns2pro_build_report05(const ns2pro_state_t *st, uint32_t counter, uint32_t imu_us,
                           uint8_t out[NS2PRO_REPORT_LEN]);

// Report 0x09's motion: the controller's orientation, integrated from the
// gyro, and the accelerometer, as the 30-byte block SDL decodes (at byte 15).
// Time counts in 1/800 s ticks (SDL: 800 / delta).
typedef struct {
    float q[4];          // w, x, y, z
    uint32_t ticks;      // 800 Hz
    bool started;
} ns2pro_motion_t;
void ns2pro_motion_reset(ns2pro_motion_t *m);
// Advance to time `us` (microseconds) with the state's gyro and write the
// block (31 bytes: the length, 30, then the block). False when no time has
// passed (nothing written).
bool ns2pro_motion_block(ns2pro_motion_t *m, const ns2pro_state_t *st, uint32_t us, uint8_t out[31]);

// Report 0x09; `motion` NULL leaves the motion block out.
void ns2pro_build_report09(const ns2pro_state_t *st, uint8_t counter, bool rumble_on,
                           const uint8_t motion[31], uint8_t out[NS2PRO_REPORT_LEN]);

// The 0x40 bytes of flash at `addr` the emulation hands out (serial number,
// stick calibration for its own ranges, zero gyro / accelerometer bias, no
// user calibration).
void ns2pro_flash_block(uint32_t addr, const char *serial, uint8_t out[0x40]);

// Command handling. The protocol state the replies depend on and change.
typedef struct {
    uint8_t report_id;       // 0x05 / 0x09 (0x09 until the host picks one)
    bool reports_on;         // "start output" received
    uint8_t feature_mask;
    uint8_t features;        // enabled S2_FEATURE_* bits
    // Effects for the runtime to carry out:
    bool leds_set;
    uint8_t leds;
    bool sample_set;
    uint8_t sample;          // built-in vibration sample to play
    bool unknown;            // a command the emulation doesn't know (logged)
    // Pairing (0x15): the host's key A1, and so the LTK.
    uint8_t ltk[16];
    bool have_ltk;
} ns2pro_proto_t;
void ns2pro_proto_reset(ns2pro_proto_t *p);
// Returns the reply's length (0: none). `serial` is the flash's.
uint16_t ns2pro_handle_command(ns2pro_proto_t *p, const uint8_t *cmd, uint16_t len, const char *serial,
                               uint8_t reply[NS2PRO_REPLY_MAX]);

// Output report 0x02 (`buf` starting with the ID): the left and right
// actuator blocks (0x50|seq, three 5-byte frames each), as the Pro
// Controller 2 takes them over Bluetooth. False if it isn't one.
bool ns2pro_parse_rumble(const uint8_t *buf, uint16_t len, uint8_t left[S2_RUMBLE_BLOCK_LEN],
                         uint8_t right[S2_RUMBLE_BLOCK_LEN]);

// AES-128 (encryption only), for the pairing reply.
void ns2pro_aes128_encrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);

#ifdef __cplusplus
}
#endif

#endif
