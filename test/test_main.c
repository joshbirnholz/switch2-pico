// Host-side unit tests for the hardware independent modules.
// Build & run: make -C test

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ds5.h"
#include "usb_mode.h"
#include "x360.h"
#include "mode_select.h"
#include "battery.h"
#include "gc_adapter.h"
#include "hd_rumble.h"
#include "joycon.h"
#include "mapping.h"
#include "s2_proto.h"
#include "settings.h"
#include "sinput.h"

static int g_fail, g_pass;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        if (cond) {                                                                 \
            g_pass++;                                                               \
        } else {                                                                    \
            g_fail++;                                                               \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
        }                                                                           \
    } while (0)

#define CHECK_NEAR(a, b, tol) CHECK(fabs((double)(a) - (double)(b)) <= (tol))

// settings.c depends on the Pico SDK; provide the pieces the modules need.
settings_t g_settings;
const char *in_button_name(in_button_t b) { (void)b; return "?"; }
const char *out_button_name(out_button_t b) { (void)b; return "?"; }

// Stubs for ds5.c's runtime half (only its pure helpers are tested).
#include "platform.h"
#include "usb_hid.h"
static uint32_t test_now;
uint32_t platform_millis(void) { return test_now; }
void platform_unique_id(uint8_t out[PLATFORM_UNIQUE_ID_LEN]) { memset(out, 0x11, PLATFORM_UNIQUE_ID_LEN); }
bool usb_hid_mounted(void) { return false; }
bool usb_hid_ready(void) { return false; }
bool usb_hid_send(uint8_t id, const uint8_t *d, uint16_t n) { (void)id; (void)d; (void)n; return false; }
static rumble_sample_t test_rumble_l, test_rumble_r;
void procon_hook_rumble(const rumble_sample_t *l, int nl, const rumble_sample_t *r, int nr) { if(nl) test_rumble_l=*l; if(nr) test_rumble_r=*r; }
void procon_hook_player_lights(uint8_t lights) { (void)lights; }
void log_printf(const char *fmt, ...) { (void)fmt; }
usb_mode_t usb_mode_active(void) { return USB_MODE_DUALSENSE_EDGE; }
// sinput.c's runtime half.
#include "s2_link.h"
s2_link_state_t s2_link_state(void) { return S2_LINK_OFF; }
const mapping_ctx_t *s2_link_mapping_ctx(void) { return NULL; }
void app_request_usb_reconnect(void) {}

static void test_defaults(settings_t *s) {
    memset(s, 0, sizeof *s);
    // Both controller types: the Switch Pro profile active, identity map, no deadzone.
    for (int t = 0; t < CTRL_TYPE_COUNT; t++) {
        settings_default_profiles((ctrl_type_t)t, &s->prof[t]);
        s->prof[t].active = 0;
        profile_t *p = &s->prof[t].p[0];
        p->usb_mode = USB_MODE_SWITCH_PRO;
        for (int i = 0; i < IN_COUNT; i++) p->map[i] = OUT_NONE;
        for (int i = IN_A; i <= IN_RIGHT; i++) p->map[i] = (uint8_t)(OUT_A + i);
        p->stick_deadzone_pct = 0;
        p->stick_outer_pct = 100;
        p->trigger_threshold = 120;
    }
    s->gyro_enabled = 1;
    s->gyro_scale_pct = 100;
    s->accel_scale_pct = 100;
}

// ---------------------------------------------------------------------------
static void test_s1_rumble_classic(void) {
    s1_rumble_state_t st;
    rumble_sample_t out[3];
    s1_rumble_reset(&st);

    // Neutral frame: 320 Hz / 160 Hz, silent.
    const uint8_t neutral[4] = {0x00, 0x01, 0x40, 0x40};
    int n = s1_rumble_decode(&st, neutral, out);
    CHECK(n == 1);
    CHECK_NEAR(out[0].hi_freq_hz, 320.0, 0.5);
    CHECK_NEAR(out[0].lo_freq_hz, 160.0, 0.5);
    CHECK(out[0].hi_amp == 0.0f && out[0].lo_amp == 0.0f);

    // SDL encoding of max amplitude: high amp byte 0xc8 (code 100), low 0x0072.
    // HF 320 Hz (0x0100) -> bytes 00 01|c8 ; LF 160 Hz (0x40) | (0x72 << 8)
    const uint8_t full[4] = {0x00, 0x01 | 0xc8, 0x40, 0x72};
    n = s1_rumble_decode(&st, full, out);
    CHECK(n == 1);
    CHECK_NEAR(out[0].hi_amp, 1.0, 0.02);
    CHECK_NEAR(out[0].lo_amp, 1.0, 0.02);
    CHECK_NEAR(out[0].hi_freq_hz, 320.0, 0.5);

    // All zero means stop.
    const uint8_t zero[4] = {0, 0, 0, 0};
    s1_rumble_decode(&st, zero, out);
    CHECK(out[0].hi_amp == 0.0f && out[0].lo_amp == 0.0f);

    // Frequency check: HF 1252 Hz is the documented max (hf byte 0xfc,0x01).
    const uint8_t hf_hi[4] = {0xfc, 0x01 | 0xc8, 0x40, 0x40};
    s1_rumble_decode(&st, hf_hi, out);
    CHECK_NEAR(out[0].hi_freq_hz, 1252.6, 2.0);
}

static void test_s1_rumble_packed(void) {
    s1_rumble_state_t st;
    rumble_sample_t out[3];
    s1_rumble_reset(&st);
    // Mode 3: three 5-bit updates per band, preset 1 (= max) then silence then preset 3.
    uint32_t w = (3u << 30) | (1u << 25) | (1u << 20) | (0u << 15) | (0u << 10) | (3u << 5) | 3u;
    uint8_t b[4] = {(uint8_t)w, (uint8_t)(w >> 8), (uint8_t)(w >> 16), (uint8_t)(w >> 24)};
    int n = s1_rumble_decode(&st, b, out);
    CHECK(n == 3);
    CHECK_NEAR(out[0].lo_amp, s1_amp_code_to_linear(127), 0.01);
    CHECK(out[1].lo_amp == 0.0f);
    CHECK_NEAR(out[2].lo_amp, s1_amp_code_to_linear(127) / 2.0, 0.01);   // preset 3 = -1.0 log2

    // Mode 0 holds the state.
    const uint8_t hold[4] = {0x01, 0x00, 0x00, 0x00};
    n = s1_rumble_decode(&st, hold, out);
    CHECK(n == 1);
    CHECK_NEAR(out[0].lo_amp, s1_amp_code_to_linear(127) / 2.0, 0.01);
}

static void test_s2_rumble_encode(void) {
    // The console's idle frame is 87 01 20 11 00 (SDL / TommyWabg capture).
    uint8_t f[5];
    s2_rumble_encode_frame(S2_RUMBLE_NEUTRAL_HI_FREQ, 0, S2_RUMBLE_NEUTRAL_LO_FREQ, 0, f);
    const uint8_t idle[5] = {0x87, 0x01, 0x20, 0x11, 0x00};
    CHECK(memcmp(f, idle, 5) == 0);

    s2_rumble_params_t p = {.translate_freq = true, .freq_slope = 117, .strength_pct = 100};
    CHECK(s2_rumble_freq_code(320.0f, true, &p) == 0x187);
    CHECK(s2_rumble_freq_code(160.0f, false, &p) == 0x112);
    p.translate_freq = false;
    CHECK(s2_rumble_freq_code(1000.0f, true, &p) == 0x187);
    CHECK(s2_rumble_amp_code(0.0f, &p) == 0);
    CHECK(s2_rumble_amp_code(1.0f, &p) == 450);
    p.strength_pct = 200;
    CHECK(s2_rumble_amp_code(1.6f, &p) == 1023);

    rumble_sample_t s = {320.0f, 0.5f, 160.0f, 0.0f};
    uint8_t block[S2_RUMBLE_BLOCK_LEN];
    p.strength_pct = 100;
    s2_rumble_encode_block(5, &s, 1, &p, block);
    CHECK(block[0] == 0x55);
    CHECK(s2_rumble_block_active(block));
    // Repeated into all three frames.
    CHECK(memcmp(block + 1, block + 6, 5) == 0 && memcmp(block + 1, block + 11, 5) == 0);
    s2_rumble_encode_block(0, NULL, 0, &p, block);
    CHECK(!s2_rumble_block_active(block));
}

// ---------------------------------------------------------------------------
static void test_adv(void) {
    // Example adverts from ndeadly's research (manufacturer data payload).
    const uint8_t pairing[] = {0x53, 0x05, 0x01, 0x00, 0x03, 0x7e, 0x05, 0x69, 0x20, 0x00, 0x01, 0x00, 0x00,
                               0x00, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    const uint8_t wake[] = {0x53, 0x05, 0x01, 0x00, 0x03, 0x7e, 0x05, 0x69, 0x20, 0x00, 0x01, 0x81, 0x5f,
                            0x11, 0x85, 0xeb, 0xf1, 0x48, 0x0f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    s2_adv_info_t a;
    CHECK(s2_parse_manufacturer_data(pairing, sizeof pairing, &a));
    CHECK(a.pid == S2_PID_PRO2 && a.vid == 0x057E && a.pairing_mode && !a.wake_console);
    CHECK(s2_parse_manufacturer_data(wake, sizeof wake, &a));
    CHECK(!a.pairing_mode && a.wake_console && a.host_addr_le[0] == 0x5f && a.host_addr_le[5] == 0x48);
    uint8_t bad[sizeof pairing];
    memcpy(bad, pairing, sizeof bad);
    bad[0] = 0x4c;
    CHECK(!s2_parse_manufacturer_data(bad, sizeof bad, &a));
}

static void test_commands(void) {
    uint8_t buf[64];
    size_t n = s2_build_memory_read(buf, sizeof buf, 0x13000, 0x40);
    const uint8_t expect[] = {0x02, 0x91, 0x01, 0x04, 0x00, 0x08, 0x00, 0x00,
                              0x40, 0x7e, 0x00, 0x00, 0x00, 0x30, 0x01, 0x00};
    CHECK(n == sizeof expect && memcmp(buf, expect, n) == 0);

    // Response parsing + memory read validation.
    uint8_t rsp[8 + 8 + 4] = {0x02, 0x01, 0x01, 0x04, 0x10, 0x78, 0x00, 0x00,
                              0x04, 0x00, 0x00, 0x00, 0x40, 0x31, 0x01, 0x00, 0xde, 0xad, 0xbe, 0xef};
    s2_response_t r;
    CHECK(s2_parse_response(rsp, sizeof rsp, &r));
    const uint8_t *payload;
    CHECK(s2_parse_memory_read(&r, 0x13140, 4, &payload));
    CHECK(payload[0] == 0xde && payload[3] == 0xef);
    CHECK(!s2_parse_memory_read(&r, 0x13000, 4, &payload));

    // Trigger calibration is a pair: an erased byte must preserve both defaults.
    uint8_t neutral[2] = {30, 30};
    const uint8_t absent[][2] = {{0xFF, 0xFF}, {25, 0xFF}, {0xFF, 26}};
    for (size_t i = 0; i < sizeof absent / sizeof absent[0]; i++) {
        CHECK(!s2_parse_trigger_cal(absent[i], neutral));
        CHECK(neutral[0] == 30 && neutral[1] == 30);
    }
    CHECK(s2_parse_trigger_cal((const uint8_t[]){25, 26}, neutral));
    CHECK(neutral[0] == 25 && neutral[1] == 26);
    CHECK(s2_parse_trigger_cal((const uint8_t[]){0, 26}, neutral));
    CHECK(neutral[0] == 0 && neutral[1] == 26);
    CHECK(s2_parse_trigger_cal((const uint8_t[]){25, 0}, neutral));
    CHECK(neutral[0] == 25 && neutral[1] == 0);
    CHECK(s2_parse_trigger_cal((const uint8_t[]){0, 0}, neutral));
    CHECK(neutral[0] == 0 && neutral[1] == 0);
}

static void test_input_report(void) {
    uint8_t d[63];
    memset(d, 0, sizeof d);
    d[4] = 0x08;                  // A
    d[7] = 0x02;                  // GL (bit 25)
    d[0x0A] = 0x00; d[0x0B] = 0x08; d[0x0C] = 0x80;   // left stick 0x800, 0x800
    d[0x1F] = 0x10; d[0x20] = 0x0F;                   // 3856 mV
    d[0x30] = 0x00; d[0x31] = 0x10;                   // accel x = 4096
    d[0x36] = 0x01;                                   // gyro x = 1
    s2_input_t in;
    CHECK(s2_parse_input_report(d, sizeof d, &in));
    CHECK(in.buttons == (S2_BTN_A | S2_BTN_GL));
    CHECK(in.stick_l[0] == 0x800 && in.stick_l[1] == 0x800);
    CHECK(in.battery_mv == 3856);
    CHECK(in.accel[0] == 4096 && in.gyro[0] == 1);
    CHECK(!s2_parse_input_report(d, 10, &in));
}

// An audio-in notification as captured (mic-20261020-224105.raw), first
// half of a mic frame; the sticks at rest.
static void test_audio_in(void) {
    static const char hex[] = "0020000000d8d78446688330000f32f8789a46c05d5169a7186eb980f3d2b0adf44dbaa5ba"
                              "6436e06228760c4c7607488e828e8a62cf20705e9067faf80d0a844c";
    uint8_t d[112];
    memset(d, 0, sizeof d);
    for (size_t i = 0; i + 1 < sizeof hex; i += 2) {
        unsigned v;
        sscanf(hex + i, "%2x", &v);
        d[i / 2] = (uint8_t)v;
    }
    s2_audio_in_t a;
    CHECK(s2_parse_audio_in(d, sizeof d, &a));
    CHECK(a.seq == 0 && a.buttons == 0);
    CHECK(a.stick_l[0] == 0x7d8 && a.stick_l[1] == 0x84d);
    CHECK(a.stick_r[0] == 0x846 && a.stick_r[1] == 0x836);
    CHECK((a.jack & 0x07) == 0x07 && (a.jack & S2_AUDIO_IN_FIRST_HALF));
    CHECK(a.mic_len == S2_MIC_HALF_BYTES && a.mic[0] == 0xf8);
    d[2] = 0x02;   // A
    d[3] = 0x28;   // Up, ZL
    d[4] = 0x14;   // GR, C
    CHECK(s2_parse_audio_in(d, sizeof d, &a));
    CHECK(a.buttons == (S2_BTN_A | S2_BTN_UP | S2_BTN_ZL | S2_BTN_GR | S2_BTN_C));
    d[14] = 200;   // a length past the end: no mic data
    CHECK(s2_parse_audio_in(d, sizeof d, &a) && a.mic_len == 0);
    CHECK(!s2_parse_audio_in(d, 10, &a));
}

static void from_hex(const char *hex, uint8_t *out, size_t n) {
    for (size_t i = 0; i < n && hex[2 * i]; i++) {
        unsigned v;
        sscanf(hex + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
}

// Motion blocks as captured with input report 0x09 (motion-20261021-192212.raw):
// a roll and two blocks with x omitted. Expected values independently
// reconstructed from component ratios in the Python analysis.
static void test_motion(void) {
    uint8_t a[41], b[41];
    s2_motion_t ma, mb;
    int16_t g[3];
    from_hex("2870fb000e83d28e66533fac12f8f98f1f508ff28efe13c0f9770fe7437fbbfe2840e84f79543f8600", a, 41);
    from_hex("287ddb000e83698582453f7c1298fabb1df60f145fff10a0fb8f8e00f48da3ff1880f1bf7214408500", b, 41);
    CHECK(s2_parse_motion(a, sizeof a, &ma) && s2_parse_motion(b, sizeof b, &mb));
    CHECK(mb.tick == 2941 && mb.frame == 0);
    CHECK_NEAR(mb.q[0], 0.967592, 1e-5);
    CHECK_NEAR(mb.q[1], 0.252126, 1e-5);
    CHECK_NEAR(mb.q[2], -0.011014, 1e-5);
    CHECK_NEAR(mb.q[3], 0.008733, 1e-5);
    CHECK(mb.accel[0] == -87 && mb.accel[1] == 1902 && mb.accel[2] == 4086);
    CHECK(s2_motion_gyro(&ma, &mb, 14.3f, g));
    CHECK_NEAR(g[0], -2160, 2);
    CHECK_NEAR(g[1], -83, 2);
    CHECK_NEAR(g[2], 40, 2);
    CHECK(!s2_motion_gyro(&mb, &mb, 14.3f, g));   // no time between them

    // Frame 1 omits x and stores (y/x, z/x, w/x).
    from_hex("2864f7000ea7ae0e6ac6c052f79ff16b3dee7e542802c89ff1a79ecf4f2b2c028d3fc6eff40cfe8700", a, 41);
    from_hex("2871d7000e67b20feec540f4df9ff13b3dbd3f5d2802cabff19b9ef92f2f200298bfc68ff400008700", b, 41);
    CHECK(s2_parse_motion(a, sizeof a, &ma) && s2_parse_motion(b, sizeof b, &mb));
    CHECK(mb.frame == 1);
    CHECK(s2_motion_gyro(&ma, &mb, 14.3f, g));
    CHECK_NEAR(g[0], 728, 3);
    CHECK_NEAR(g[1], 144, 2);
    CHECK_NEAR(g[2], -119, 2);

    // The other two layouts, from the dongle's mic stream at 7.5 ms
    // (/api/motion dump): a 40-byte block with layout 6, then a 30-byte one,
    // and the gyro from a 30-byte block 16 ms before it.
    uint8_t c[31];
    s2_motion_t mc;
    from_hex("287cce000d83d0d617c138c8385f41d33ee599c20f22f071fe83ec062c70806bed232e29487a022301", b, 41);
    CHECK(s2_parse_motion(b, sizeof b, &mb));
    CHECK(mb.tick == 3708 && mb.frame == 0);
    CHECK_NEAR(mb.q[1], -0.014251, 1e-5);
    CHECK_NEAR(mb.q[2], -0.669384, 1e-5);
    CHECK_NEAR(mb.q[3], -0.222534, 1e-5);
    CHECK(mb.accel[0] == 4020 && mb.accel[1] == 665 && mb.accel[2] == 136);
    from_hex("1e701e000c00aab0f501e36e0d00c3b657f08db20f84e99d029a3d80002601", a, 31);
    from_hex("1e804e000c005ac2f501546e0f009ff657f0b0b40f885f8f02a42fb1002101", c, 31);
    CHECK(s2_parse_motion(a, 31, &ma) && s2_parse_motion(c, sizeof c, &mc));
    CHECK(mc.tick == 3712 && mc.frame == 0);
    CHECK_NEAR(mc.q[0], 0.710433, 1e-5);
    CHECK_NEAR(mc.q[2], -0.667610, 1e-5);
    CHECK(mc.accel[0] == 4020 && mc.accel[1] == 655 && mc.accel[2] == 177);
    CHECK(s2_motion_gyro(&ma, &mc, 14.3f, g));
    CHECK_NEAR(g[0], -24, 2);
    CHECK_NEAR(g[1], 402, 3);
    CHECK_NEAR(g[2], 102, 3);

    // Real frame transitions during the failed 2026-10-22 hardware test.
    // These include frame 3, which the original decoder rejected, and the
    // upside-down frame 2, which it reflected into the wrong orientation.
    static const struct {
        const char *before, *after;
        uint8_t frame_before, frame_after;
    } transitions[] = {
        {"28ff0a010ec36fc595fafcf995390e570060c5b97f36ffc20c43804781de4b361cc632bc02701315ff",
         "280cdb000ecb906eca297f3116b70ddb009044c837351cc30e9b800ef1e6973437c63e1c06ac0f17ff", 0, 2},
        {"281d94000d83dbf54f3e3d7ca2c4bde3f9aad00e8817f06a82c4b401679700459d5f76e404effe14ff",
         "282d04010e078b1de2ad386ddb6fe7bf3617bffb28016b40e81b1a947f7ae800ec40a5ffc774f614ff", 0, 1},
        {"2825cd000deb0cf64f0bce3b1a4822240343b5ce1c83a05199bb05024c9000f233f0f5e9b4240a1dff",
         "1e261d000c031af9e601ac162401a0fbfe98e0d600b0d9900e3895dc021aff00000000000000000000", 2, 3},
        {"281eb0000dcf068e57d59b4c9dfea730043a698e3207f1ed965c35ff48bd00e43f503de818d60e1dff",
         "282e00010e0b51f2e747bc0135b90e4c3a478339b1ff4fc00d149daea09db4ff7f4034d0e7fc0820ff", 3, 2},
        {"2887d6010f0b3543ea5bffb0c5f9335725b70012c2ccfc2abc72ee24fca04e01f51e163e8916469885",
         "1e8b46000c00ecd66f02e471ff01bffa8dc06fc5f460885c0890de0c0323ff00000000000000000000", 2, 0},
    };
    for (unsigned i = 0; i < sizeof transitions / sizeof transitions[0]; i++) {
        from_hex(transitions[i].before, a, sizeof a);
        from_hex(transitions[i].after, b, sizeof b);
        CHECK(s2_parse_motion(a, sizeof a, &ma) && s2_parse_motion(b, sizeof b, &mb));
        CHECK(ma.frame == transitions[i].frame_before && mb.frame == transitions[i].frame_after);
        float dot = 0, na = 0, nb = 0;
        for (int j = 0; j < 4; j++) {
            dot += ma.q[j] * mb.q[j];
            na += ma.q[j] * ma.q[j];
            nb += mb.q[j] * mb.q[j];
        }
        CHECK_NEAR(na, 1, 1e-6);
        CHECK_NEAR(nb, 1, 1e-6);
        CHECK(fabsf(dot) > 0.999f); // less than 5.2 degrees across the switch
    }
    // Either sign represents the same quaternion, including after a switch.
    mb = ma;
    mb.tick = (ma.tick + 16) & 0xFFF;
    for (int j = 0; j < 4; j++) mb.q[j] = -ma.q[j];
    CHECK(s2_motion_gyro(&ma, &mb, 14.3f, g));
    CHECK(g[0] == 0 && g[1] == 0 && g[2] == 0);

    CHECK(!s2_parse_motion(c, 20, &mc));   // shorter than its length byte
    c[0] = 35;
    CHECK(!s2_parse_motion(c, sizeof c, &mc));   // unknown layout
}

// ---------------------------------------------------------------------------
// The Pro Controller's active profile map (test_defaults: Switch Pro profile).
#define PRO_MAP(st) settings_active_map(&(st), CTRL_PRO)

static void test_mapping(void) {
    settings_t s;
    test_defaults(&s);
    PRO_MAP(s)[IN_GL] = OUT_B;
    mapping_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    s2_default_stick_cal(&ctx.cal_l);
    s2_default_stick_cal(&ctx.cal_r);
    ctx.gyro_lsb_per_dps = S1_GYRO_LSB_PER_DPS;   // unity gyro scale

    s2_input_t in;
    memset(&in, 0, sizeof in);
    in.buttons = S2_BTN_A | S2_BTN_GL | S2_BTN_ZL | S2_BTN_C;
    in.stick_l[0] = 2048 + 1400;  // full right
    in.stick_l[1] = 2048;
    in.stick_r[0] = in.stick_r[1] = 2048;
    in.accel[0] = 100; in.accel[1] = 200; in.accel[2] = 4096;
    in.gyro[0] = 10; in.gyro[1] = 20; in.gyro[2] = 30;

    procon_input_t out;
    mapping_apply(&s, &ctx, &in, &out);
    CHECK(out.buttons == (S1_BTN_A | S1_BTN_B | S1_BTN_ZL));   // C unmapped
    CHECK(out.stick_l[0] == S1_STICK_CENTER + S1_STICK_RANGE);
    CHECK(out.stick_l[1] == S1_STICK_CENTER);
    CHECK(out.stick_r[0] == S1_STICK_CENTER);
    // Switch 1 = (S2.y, -S2.x, S2.z)
    CHECK(out.accel[0] == 200 && out.accel[1] == -100 && out.accel[2] == 4096);
    CHECK(out.gyro[0] == 20 && out.gyro[1] == -10 && out.gyro[2] == 30);

    // Deadzone
    settings_active(&s, CTRL_PRO)->stick_deadzone_pct = 10;
    in.stick_l[0] = 2048 + 100;   // ~7% deflection
    mapping_apply(&s, &ctx, &in, &out);
    CHECK(out.stick_l[0] == S1_STICK_CENTER);

    // Packing matches the Switch format.
    uint16_t v[2] = {0x123, 0x456};
    uint8_t p[3];
    mapping_pack_stick(v, p);
    CHECK(p[0] == 0x23 && p[1] == 0x61 && p[2] == 0x45);

    // GameCube analog trigger past the threshold presses L.
    ctx.is_gamecube = true;
    ctx.gc_trigger_neutral[0] = 30;
    memset(&in, 0, sizeof in);
    in.trigger_l = 200;
    CHECK(mapping_buttons(&s, &ctx, &in) & S1_BTN_L);
}

static void test_quick_remap(void) {
    settings_t s;
    test_defaults(&s);
    PRO_MAP(s)[IN_GL] = OUT_LSTICK;
    in_button_t changed = IN_COUNT;
    uint32_t chord = S2_BTN_C | S2_BTN_GL;

    // C alone, or C + GL without another press: nothing.
    CHECK(!mapping_quick_remap(&s, CTRL_PRO, 0, S2_BTN_C, &changed));
    CHECK(!mapping_quick_remap(&s, CTRL_PRO, S2_BTN_C, chord, &changed));
    CHECK(mapping_quick_remap_held(chord) && !mapping_quick_remap_held(S2_BTN_GL));

    // C + GL + A: GL now sends A.
    CHECK(mapping_quick_remap(&s, CTRL_PRO, chord, chord | S2_BTN_A, &changed));
    CHECK(changed == IN_GL && PRO_MAP(s)[IN_GL] == OUT_A);
    // Holding A doesn't repeat.
    CHECK(!mapping_quick_remap(&s, CTRL_PRO, chord | S2_BTN_A, chord | S2_BTN_A, &changed));
    // Same again clears it.
    CHECK(mapping_quick_remap(&s, CTRL_PRO, chord, chord | S2_BTN_A, &changed));
    CHECK(PRO_MAP(s)[IN_GL] == OUT_NONE);
    // GL follows what the pressed button currently sends.
    PRO_MAP(s)[IN_B] = OUT_X;
    CHECK(mapping_quick_remap(&s, CTRL_PRO, chord, chord | S2_BTN_B, &changed));
    CHECK(PRO_MAP(s)[IN_GL] == OUT_X);

    // GR works the same and leaves GL alone; both held is ambiguous; Home is skipped.
    uint32_t chord_r = S2_BTN_C | S2_BTN_GR;
    CHECK(mapping_quick_remap(&s, CTRL_PRO, chord_r, chord_r | S2_BTN_UP, &changed));
    CHECK(changed == IN_GR && PRO_MAP(s)[IN_GR] == OUT_UP && PRO_MAP(s)[IN_GL] == OUT_X);
    CHECK(!mapping_quick_remap(&s, CTRL_PRO, chord | S2_BTN_GR, chord | S2_BTN_GR | S2_BTN_Y, &changed));
    CHECK(!mapping_quick_remap(&s, CTRL_PRO, chord, chord | S2_BTN_HOME, &changed));

    // A Joy-Con 2 pair: the (R)'s SL / SR are inputs of their own.
    uint8_t *jm = s.prof[CTRL_JOYCON_PAIR].p[s.prof[CTRL_JOYCON_PAIR].active].map;
    uint32_t chord_sl = S2_BTN_C | S2_BTN_SL_R;
    CHECK(mapping_quick_remap_held(chord_sl) && mapping_quick_remap_held(S2_BTN_C | S2_BTN_SR_R));
    CHECK(mapping_quick_remap(&s, CTRL_JOYCON_PAIR, chord_sl, chord_sl | S2_BTN_B, &changed));
    CHECK(changed == IN_SL_R && jm[IN_SL_R] == jm[IN_B] && jm[IN_GL] == OUT_NONE);
    CHECK(!mapping_quick_remap(&s, CTRL_JOYCON_PAIR, chord_sl | S2_BTN_GL, chord_sl | S2_BTN_GL | S2_BTN_A, &changed));
}

static void test_macro(void) {
    settings_t s;
    test_defaults(&s);
    PRO_MAP(s)[IN_C] = OUT_HOME_A;
    mapping_macro_t m;
    memset(&m, 0, sizeof m);
    uint32_t C = S2_BTN_C;

    // Tap C: nothing while held, then Home, Home + A, release.
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, 0, C, 1000) == 0);
    CHECK(mapping_macro_busy(&m));
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, C, C, 1100) == 0);
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, C, 0, 1150) == S1_BTN_HOME);
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, 0, 0, 1150 + MACRO_HOME_MS) == (S1_BTN_HOME | S1_BTN_A));
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, 0, 0, 1150 + MACRO_HOME_MS + MACRO_HOME_A_MS) == 0);
    CHECK(!mapping_macro_busy(&m));

    // C used as a chord modifier (C + GL ...): no macro.
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, 0, C, 2000) == 0);
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, C, C | S2_BTN_GL, 2010) == 0);
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, C | S2_BTN_GL, S2_BTN_GL, 2020) == 0);
    CHECK(!mapping_macro_busy(&m));
    // Pressed while another button is already held: no macro either.
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, S2_BTN_A, S2_BTN_A | C, 3000) == 0);
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, S2_BTN_A | C, S2_BTN_A, 3010) == 0);
    CHECK(!mapping_macro_busy(&m));
    // Not mapped: nothing.
    PRO_MAP(s)[IN_C] = OUT_NONE;
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, 0, C, 4000) == 0 && !mapping_macro_busy(&m));
    // The macro output itself sets no button through the normal mapping.
    CHECK(mapping_out_button_bit(OUT_HOME_A) == 0);

    // Screenshot: Home, then Home + R; each tap runs the macro of the button tapped.
    PRO_MAP(s)[IN_C] = OUT_HOME_R;
    PRO_MAP(s)[IN_CAPTURE] = OUT_HOME_A;
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, 0, C, 5000) == 0);
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, C, 0, 5010) == S1_BTN_HOME);
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, 0, 0, 5010 + MACRO_HOME_MS) == (S1_BTN_HOME | S1_BTN_R));
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, 0, 0, 5010 + MACRO_HOME_MS + MACRO_HOME_A_MS) == 0);
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, 0, S2_BTN_CAPTURE, 6000) == 0);
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, S2_BTN_CAPTURE, 0, 6010) == S1_BTN_HOME);
    CHECK(mapping_macro_step(&m, &s, CTRL_PRO, 0, 0, 6010 + MACRO_HOME_MS) == (S1_BTN_HOME | S1_BTN_A));
    CHECK(mapping_out_button_bit(OUT_HOME_R) == 0);
}

static void test_ds5(void) {
    ds5_state_t st;
    memset(&st, 0, sizeof st);
    st.stick_l[0] = st.stick_l[1] = st.stick_r[0] = st.stick_r[1] = S1_STICK_CENTER;
    uint8_t r[DS5_INPUT_REPORT_LEN];

    // Neutral: centered sticks, hat released, no touches.
    ds5_build_input(&st, 7, 3000, r);
    CHECK(r[0] == 0x01 && r[1] == 128 && r[2] == 128 && r[3] == 128 && r[4] == 128);
    CHECK(r[7] == 7 && (r[8] & 0x0F) == 8 && r[9] == 0 && r[10] == 0);
    CHECK(r[33] == 0x80 && r[37] == 0x80);
    CHECK(r[28] == (3000 & 0xFF) && r[29] == (3000 >> 8));

    // Face buttons, d-pad, guide; full stick deflection (DualSense y up = 0).
    st.gp = GP_BIT(GP_EAST) | GP_BIT(GP_SOUTH) | GP_BIT(GP_UP) | GP_BIT(GP_RIGHT) | GP_BIT(GP_GUIDE) |
            GP_BIT(GP_L2) | GP_BIT(GP_PADDLE_L) | GP_BIT(GP_PADDLE_R) | GP_BIT(GP_FN_R) | GP_BIT(GP_MIC);
    st.stick_l[1] = S1_STICK_CENTER + S1_STICK_RANGE;
    st.stick_r[0] = S1_STICK_CENTER - S1_STICK_RANGE;
    st.trigger_l = 255;
    ds5_build_input(&st, 0, 0, r);
    CHECK((r[8] & 0x0F) == 1);              // up-right
    CHECK((r[8] & 0x40) && (r[8] & 0x20));  // circle, cross
    CHECK(!(r[8] & 0x10) && !(r[8] & 0x80));
    CHECK(r[9] & 0x04);                     // L2
    CHECK(r[10] == (0x01 | 0x04));          // PS, mic; no paddles / Fn on a plain DualSense
    st.edge = true;
    ds5_build_input(&st, 0, 0, r);
    CHECK(r[10] == (0x01 | 0x04 | 0x20 | 0x40 | 0x80));   // + right Fn, paddles
    CHECK(r[2] == 1 && r[3] == 1);
    CHECK(r[5] == 255);

    // Touchpad clicks: click bit plus a touch on the matching side.
    st.gp = GP_BIT(GP_TP_LEFT);
    st.touch_id = 5;
    ds5_build_input(&st, 0, 0, r);
    int x = r[34] | ((r[35] & 0x0F) << 8), y = (r[35] >> 4) | (r[36] << 4);
    CHECK((r[10] & 0x02) && r[33] == 5 && x < 960 && y == 540);
    st.gp = GP_BIT(GP_TP_RIGHT);
    ds5_build_input(&st, 0, 0, r);
    x = r[34] | ((r[35] & 0x0F) << 8);
    CHECK((r[10] & 0x02) && x > 960);
    st.gp = GP_BIT(GP_TOUCHPAD);
    ds5_build_input(&st, 0, 0, r);
    x = r[34] | ((r[35] & 0x0F) << 8);
    CHECK((r[10] & 0x02) && x == 960 && r[37] == 0x80);

    // Motion: 16 LSB per deg/s, 8192 LSB per g.
    st.gp = 0;
    st.gyro_dps[1] = 100.0f;
    st.accel_g[2] = -1.0f;
    ds5_build_input(&st, 0, 0, r);
    CHECK((int16_t)(r[18] | r[19] << 8) == 1600);
    CHECK((int16_t)(r[26] | r[27] << 8) == -8192);

    // Battery nibbles.
    st.battery_pct = 55;
    st.charging = true;
    ds5_build_input(&st, 0, 0, r);
    CHECK(r[53] == 0x15);

    // Output report 0x02: rumble (v1 and v2 flags) and player LEDs.
    uint8_t o[48];
    memset(o, 0, sizeof o);
    o[0] = 0x02;
    o[1] = 0x03;    // compatible vibration + haptics select
    o[3] = 40;      // right (weak)
    o[4] = 200;     // left (strong)
    o[2] = 0x10;    // player LED control
    o[44] = 0x0A;   // two LEDs
    ds5_output_t out;
    CHECK(ds5_parse_output(o, sizeof o, &out));
    CHECK(out.rumble && out.motor_left == 200 && out.motor_right == 40);
    CHECK(out.player_leds && out.player_pattern == 0x0A);
    o[1] = 0x02;    // haptics select only
    o[39] = 0x04;   // vibration v2 (SDL "enhanced rumble", Linux v2)
    CHECK(ds5_parse_output(o, sizeof o, &out) && out.rumble && out.motor_left == 200);
    // SDL's stop: the vibration bits off (values left as they were or zero).
    o[39] = 0;
    o[1] = 0;
    o[2] = 0;
    CHECK(ds5_parse_output(o, sizeof o, &out) && out.rumble && out.motor_left == 0 && out.motor_right == 0);
    CHECK(!out.player_leds);
    // SDL's "rumble start" (disable audio haptics only): still off.
    o[1] = 0x02;
    CHECK(ds5_parse_output(o, sizeof o, &out) && out.motor_left == 0 && out.motor_right == 0);
    o[0] = 0x31;
    CHECK(!ds5_parse_output(o, sizeof o, &out));

    // Feature reports: sizes the Linux driver insists on, calibration values.
    uint8_t f[64];
    CHECK(ds5_get_feature(0x05, f, 64) == 41 && f[0] == 0x05);
    CHECK((int16_t)(f[7] | f[8] << 8) == 1024 && (int16_t)(f[9] | f[10] << 8) == -1024);
    CHECK((f[19] | f[20] << 8) == 64 && (int16_t)(f[23] | f[24] << 8) == 8192);
    CHECK(ds5_get_feature(0x09, f, 64) == 20 && f[0] == 0x09);
    CHECK(ds5_get_feature(0x20, f, 64) == 64 && f[0] == 0x20 && (f[44] | f[45] << 8) == 0x0300);
    CHECK(ds5_get_feature(0x05, f, 10) == 10);   // never more than asked for
    uint16_t dl;
    const uint8_t *d = ds5_report_descriptor(&dl);
    CHECK(dl > 0 && d[0] == 0x05 && d[dl - 1] == 0xC0);
}

static void test_x360(void) {
    uint16_t c[2] = {S1_STICK_CENTER, S1_STICK_CENTER};
    uint16_t full[2] = {S1_STICK_CENTER + S1_STICK_RANGE, S1_STICK_CENTER - S1_STICK_RANGE};
    uint8_t r[X360_INPUT_LEN];
    x360_build_input(0, c, c, 0, 0, r);
    CHECK(r[0] == 0x00 && r[1] == 20 && r[2] == 0 && r[3] == 0 && r[6] == 0 && r[7] == 0);
    x360_build_input(GP_BIT(GP_SOUTH) | GP_BIT(GP_NORTH) | GP_BIT(GP_GUIDE) | GP_BIT(GP_L1) | GP_BIT(GP_UP) |
                         GP_BIT(GP_START) | GP_BIT(GP_R2),
                     full, c, 10, 0, r);
    CHECK(r[2] == (0x01 | 0x10));                    // up, start
    CHECK(r[3] == (0x01 | 0x04 | 0x10 | 0x80));      // LB, guide, A, Y
    CHECK(r[4] == 10 && r[5] == 255);
    CHECK((int16_t)(r[6] | r[7] << 8) == 32767);     // x right
    CHECK((int16_t)(r[8] | r[9] << 8) == -32767);    // y down (XInput y grows upwards)

    uint8_t rum[8] = {0x00, 0x08, 0x00, 200, 50, 0, 0, 0};
    x360_output_t o;
    CHECK(x360_parse_output(rum, sizeof rum, &o) && o.rumble && o.motor_left == 200 && o.motor_right == 50);
    uint8_t led[3] = {0x01, 0x03, 0x07};
    CHECK(x360_parse_output(led, sizeof led, &o) && o.led && o.player == 2);
    led[2] = 0x02;
    CHECK(x360_parse_output(led, sizeof led, &o) && o.player == 1);

    uint8_t desc[X360_ITF_DESC_LEN];
    x360_interface_desc(desc, 0, 0x81, 0x01);
    CHECK(desc[5] == 0xFF && desc[6] == 0x5D && desc[7] == 0x01);   // vendor, XInput
    CHECK(desc[9] == 17 && desc[10] == 0x21 && desc[15] == 0x81 && desc[22] == 0x01);
    CHECK(desc[26 + 2] == 0x81 && desc[33 + 2] == 0x01);
}

static void test_gp_map(void) {
    settings_t s;
    test_defaults(&s);
    uint8_t map[IN_COUNT];
    settings_default_mode_map(CTRL_PRO, USB_MODE_DUALSENSE_EDGE, map);
    CHECK(map[IN_A] == GP_EAST && map[IN_B] == GP_SOUTH && map[IN_GL] == GP_PADDLE_L && map[IN_C] == GP_FN_R);
    settings_default_mode_map(CTRL_PRO, USB_MODE_XBOX360, map);
    CHECK(map[IN_GL] == GP_NONE && map[IN_CAPTURE] == GP_NONE && map[IN_HOME] == GP_GUIDE);
    s2_input_t in;
    memset(&in, 0, sizeof in);
    in.buttons = S2_BTN_A | S2_BTN_ZL | S2_BTN_GL;
    map[IN_GL] = GP_MACRO_QAM;   // macros never set a button directly
    CHECK(mapping_gp_buttons(&s, map, NULL, &in) == (GP_BIT(GP_EAST) | GP_BIT(GP_L2)));
    // Quick remap works on generic maps: C + GR + Y -> GR = Y's output (West).
    in_button_t changed;
    uint32_t chord = S2_BTN_C | S2_BTN_GR;
    CHECK(mapping_quick_remap_map(map, chord, chord | S2_BTN_Y, &changed) && changed == IN_GR &&
          map[IN_GR] == GP_WEST);
    CHECK(mapping_quick_remap_map(map, chord, chord | S2_BTN_Y, &changed) && map[IN_GR] == GP_NONE);
    // Generic macro phases.
    mapping_macro_t m;
    memset(&m, 0, sizeof m);
    map[IN_C] = GP_MACRO_QAM;
    CHECK(mapping_macro_run(&m, map, GP_MACRO_QAM, GP_MACRO_SHOT, 0, S2_BTN_C, 0) == MACRO_IDLE);
    CHECK(mapping_macro_run(&m, map, GP_MACRO_QAM, GP_MACRO_SHOT, S2_BTN_C, 0, 10) == MACRO_GUIDE);
    CHECK(mapping_macro_run(&m, map, GP_MACRO_QAM, GP_MACRO_SHOT, 0, 0, 10 + MACRO_HOME_MS) == MACRO_GUIDE_SOUTH);
    map[IN_C] = GP_MACRO_SHOT;
    CHECK(mapping_macro_run(&m, map, GP_MACRO_QAM, GP_MACRO_SHOT, 0, 0, 1000) == MACRO_IDLE);
    CHECK(mapping_macro_run(&m, map, GP_MACRO_QAM, GP_MACRO_SHOT, 0, S2_BTN_C, 2000) == MACRO_IDLE);
    CHECK(mapping_macro_run(&m, map, GP_MACRO_QAM, GP_MACRO_SHOT, S2_BTN_C, 0, 2010) == MACRO_GUIDE);
    CHECK(mapping_macro_run(&m, map, GP_MACRO_QAM, GP_MACRO_SHOT, 0, 0, 2010 + MACRO_HOME_MS) == MACRO_GUIDE_R1);
    s2_input_t sin;
    memset(&sin, 0, sizeof sin);
    sin.buttons = S2_BTN_C;
    CHECK(mapping_gp_buttons(&s, map, NULL, &sin) == 0);   // sets nothing directly
    // Quick Access Menu (Decky): a press is counted elsewhere, never a host button.
    map[IN_C] = GP_DECKY_QAM;
    CHECK(mapping_gp_buttons(&s, map, NULL, &sin) == 0);
    // Counted on a clean tap (released, nothing else pressed meanwhile).
    mapping_tap_t tap = {0};
    CHECK(!mapping_tap(&tap, map, GP_DECKY_QAM, 0, S2_BTN_C));
    CHECK(!mapping_tap(&tap, map, GP_DECKY_QAM, S2_BTN_C, S2_BTN_C));
    CHECK(mapping_tap(&tap, map, GP_DECKY_QAM, S2_BTN_C, 0));
    // C + Home (profile switch) or C + GL: not a tap.
    CHECK(!mapping_tap(&tap, map, GP_DECKY_QAM, 0, S2_BTN_C));
    CHECK(!mapping_tap(&tap, map, GP_DECKY_QAM, S2_BTN_C, S2_BTN_C | S2_BTN_HOME));
    CHECK(!mapping_tap(&tap, map, GP_DECKY_QAM, S2_BTN_C | S2_BTN_HOME, S2_BTN_HOME));
    CHECK(!mapping_tap(&tap, map, GP_DECKY_QAM, S2_BTN_HOME, S2_BTN_HOME | S2_BTN_C));   // Home first
    CHECK(!mapping_tap(&tap, map, GP_DECKY_QAM, S2_BTN_HOME | S2_BTN_C, 0));
    CHECK(!mapping_tap(&tap, map, GP_DECKY_QAM, 0, S2_BTN_A) && !mapping_tap(&tap, map, GP_DECKY_QAM, S2_BTN_A, 0));
    CHECK(mapping_out_button_bit(OUT_DECKY_QAM) == 0);
}

static void test_imu_sdl(void) {
    settings_t s;
    test_defaults(&s);
    mapping_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.gyro_lsb_per_dps = 16.0f;
    s2_input_t in;
    memset(&in, 0, sizeof in);
    in.accel[0] = 4096;    // +1 g on S2 x
    in.accel[1] = 2048;    // +0.5 g on S2 y
    in.accel[2] = -4096;
    in.gyro[0] = 160;      // 10 dps
    in.gyro[1] = 320;
    in.gyro[2] = -480;
    float a[3], g[3];
    mapping_imu_sdl(&s, &ctx, &in, a, g);
    // SDL frame = (S2 x, S2 z, -S2 y), as SDL's Switch 2 driver.
    CHECK_NEAR(a[0], 1.0, 1e-4);
    CHECK_NEAR(a[1], -1.0, 1e-4);
    CHECK_NEAR(a[2], -0.5, 1e-4);
    CHECK_NEAR(g[0], 10.0, 1e-3);
    CHECK_NEAR(g[1], -30.0, 1e-3);
    CHECK_NEAR(g[2], -20.0, 1e-3);
    s.gyro_enabled = 0;
    mapping_imu_sdl(&s, &ctx, &in, a, g);
    CHECK(a[0] == 0 && g[1] == 0);
}

static void test_mode_select(void) {
    const uint32_t CH = S2_BTN_C | S2_BTN_HOME;
    uint8_t slots[MODE_SLOT_COUNT];
    settings_default_mode_slots(slots);
    CHECK(slots[MODE_SLOT_A] == USB_MODE_DUALSENSE_EDGE + 1 && slots[MODE_SLOT_B] == USB_MODE_XBOX360 + 1);
    CHECK(slots[MODE_SLOT_X] == USB_MODE_DUALSENSE + 1 && slots[MODE_SLOT_Y] == USB_MODE_SWITCH_PRO + 1);
    CHECK(slots[MODE_SLOT_UP] == MODE_SLOT_EMPTY && slots[MODE_SLOT_RIGHT] == MODE_SLOT_EMPTY);
    mode_select_t m;
    uint8_t mode = USB_MODE_COUNT;
    mode_select_init(&m);
    // A short hold does nothing; the full hold enters once.
    CHECK(mode_select_update(&m, slots, CH, 1000, &mode) == MODE_SELECT_NONE);
    CHECK(mode_select_update(&m, slots, CH, 1000 + MODE_SELECT_HOLD_MS - 1, &mode) == MODE_SELECT_NONE);
    CHECK(mode_select_update(&m, slots, CH, 1000 + MODE_SELECT_HOLD_MS, &mode) == MODE_SELECT_ENTER);
    CHECK(m.active);
    CHECK(mode_select_update(&m, slots, CH, 4000, &mode) == MODE_SELECT_NONE);   // still holding: no cancel
    CHECK(mode_select_update(&m, slots, 0, 4100, &mode) == MODE_SELECT_NONE);
    // Empty D-pad slot: ignored, still active.
    CHECK(mode_select_update(&m, slots, S2_BTN_UP, 4200, &mode) == MODE_SELECT_NONE && m.active);
    CHECK(mode_select_update(&m, slots, 0, 4300, &mode) == MODE_SELECT_NONE);
    // B: Xbox 360.
    CHECK(mode_select_update(&m, slots, S2_BTN_B, 4400, &mode) == MODE_SELECT_CHOSEN);
    CHECK(mode == USB_MODE_XBOX360 && !m.active);

    // C + Home again leaves; so does the timeout.
    mode_select_init(&m);
    mode_select_update(&m, slots, CH, 0, &mode);
    CHECK(mode_select_update(&m, slots, CH, MODE_SELECT_HOLD_MS + 5, &mode) == MODE_SELECT_ENTER);
    CHECK(mode_select_update(&m, slots, 0, 2000, &mode) == MODE_SELECT_NONE);
    CHECK(mode_select_update(&m, slots, S2_BTN_C, 2100, &mode) == MODE_SELECT_NONE);
    CHECK(mode_select_update(&m, slots, CH, 2200, &mode) == MODE_SELECT_CANCEL);
    // Still held after leaving: no re-entry until released.
    CHECK(mode_select_update(&m, slots, CH, 9000, &mode) == MODE_SELECT_NONE && !m.active);
    mode_select_update(&m, slots, 0, 9100, &mode);
    mode_select_update(&m, slots, CH, 9200, &mode);
    CHECK(mode_select_update(&m, slots, CH, 9200 + MODE_SELECT_HOLD_MS, &mode) == MODE_SELECT_ENTER);
    CHECK(mode_select_update(&m, slots, 0, 11000, &mode) == MODE_SELECT_NONE);
    CHECK(mode_select_update(&m, slots, 0, 10700 + MODE_SELECT_TIMEOUT_MS - 1, &mode) == MODE_SELECT_NONE);
    CHECK(mode_select_update(&m, slots, 0, 10700 + MODE_SELECT_TIMEOUT_MS, &mode) == MODE_SELECT_CANCEL);

    // D-pad slot with a mode; no slots at all disables the shortcut.
    slots[MODE_SLOT_LEFT] = USB_MODE_DUALSENSE + 1;
    mode_select_init(&m);
    mode_select_update(&m, slots, CH, 0, &mode);
    mode_select_update(&m, slots, CH, MODE_SELECT_HOLD_MS, &mode);
    CHECK(mode_select_update(&m, slots, CH | S2_BTN_LEFT, MODE_SELECT_HOLD_MS + 10, &mode) == MODE_SELECT_CHOSEN);
    CHECK(mode == USB_MODE_DUALSENSE);
    memset(slots, MODE_SLOT_EMPTY, sizeof slots);
    CHECK(!mode_select_enabled(slots));
    mode_select_init(&m);
    mode_select_update(&m, slots, CH, 0, &mode);
    CHECK(mode_select_update(&m, slots, CH, 10000, &mode) == MODE_SELECT_NONE && !m.active);
}

static void test_classic_rumble(void) {
    rumble_sample_t l, r;
    s2_rumble_params_t p = {.translate_freq = true, .freq_slope = 117, .strength_pct = 100};
    uint8_t bl[S2_RUMBLE_BLOCK_LEN], br[S2_RUMBLE_BLOCK_LEN];
    // Left motor only: only the left actuator moves.
    rumble_from_motors(255, 0, &l, &r);
    CHECK(l.lo_amp > 0.9f && r.lo_amp == 0.0f && r.hi_amp == 0.0f);
    s2_rumble_encode_block(0, &l, 1, &p, bl);
    s2_rumble_encode_block(0, &r, 1, &p, br);
    CHECK(s2_rumble_block_active(bl) && !s2_rumble_block_active(br));
    // Right motor only: only the right actuator moves.
    rumble_from_motors(0, 255, &l, &r);
    CHECK(l.lo_amp == 0.0f && l.hi_amp == 0.0f && r.hi_amp > 0.5f);
    s2_rumble_encode_block(0, &l, 1, &p, bl);
    s2_rumble_encode_block(0, &r, 1, &p, br);
    CHECK(!s2_rumble_block_active(bl) && s2_rumble_block_active(br));
    // Strong vs weak: the left motor is the heavier, lower one.
    rumble_from_motors(255, 255, &l, &r);
    CHECK(l.lo_amp + l.hi_amp > r.lo_amp + r.hi_amp);
    CHECK(l.lo_freq_hz < r.lo_freq_hz && l.hi_freq_hz < r.hi_freq_hz);
    // Off is silent.
    rumble_from_motors(0, 0, &l, &r);
    s2_rumble_encode_block(0, &l, 1, &p, bl);
    CHECK(!s2_rumble_block_active(bl));
}

// Feed reports every 8 ms from t0 to t1 (exclusive): `mv`, with a load dip
// to `dip` mV for the first `dip_ms` of every second.
static uint32_t feed_battery(battery_t *b, uint32_t t0, uint32_t t1, uint16_t mv, uint16_t dip, uint32_t dip_ms,
                             uint8_t state) {
    for (uint32_t t = t0; t < t1; t += 8) battery_update(b, (t % 1000) < dip_ms ? dip : mv, state, t);
    return t1;
}

static void test_battery(void) {
    CHECK(battery_mv_to_percent(3300) == 0 && battery_mv_to_percent(4200) == 100);
    CHECK(battery_mv_to_percent(3700) == 30 && battery_mv_to_percent(3725) == 36);
    CHECK(battery_mv_to_percent(3900) > battery_mv_to_percent(3800));
    battery_t b;
    battery_reset(&b);
    CHECK(b.pct == 100);
    // A level from the first reading.
    battery_update(&b, 3900, 0, 1);
    CHECK(b.pct == 72);
    // Rumble / radio dips (300 ms of every second, 150 mV down) don't pull it down:
    // each window keeps its highest reading.
    uint32_t t = feed_battery(&b, 9, 120000, 3900, 3750, 300, 0);
    CHECK(b.pct >= 71 && b.pct <= 73);
    // Noise of +-20 mV after settling: the level holds within a couple of percent.
    uint8_t p0 = b.pct;
    for (int k = 0; k < 30; k++) t = feed_battery(&b, t, t + 4000, k & 1 ? 3920 : 3880, 3880, 0, 0);
    CHECK(b.pct <= p0 && b.pct + 3 >= p0);
    // A real drop goes through, but at most 1 % per 20 s.
    p0 = b.pct;
    t = feed_battery(&b, t, t + 60000, 3700, 3700, 0, 0);
    CHECK(b.pct < p0 && b.pct >= p0 - 3);
    t = feed_battery(&b, t, t + 30 * 60000, 3700, 3700, 0, 0);
    CHECK(b.pct >= 29 && b.pct <= 31);
    // Discharging never rises.
    p0 = b.pct;
    t = feed_battery(&b, t, t + 5 * 60000, 3800, 3800, 0, 0);
    CHECK(b.pct == p0);
    // A flicker of the charger flag (under 3 s) changes nothing.
    t = feed_battery(&b, t, t + 1000, 3920, 3920, 0, 0x34);
    t = feed_battery(&b, t, t + 8000, 3800, 3800, 0, 0);
    CHECK(!b.charging && b.pct == p0);
    // Charger connected: the reading is corrected for the charging voltage,
    // settles, then only rises.
    t = feed_battery(&b, t, t + 70000, 3900, 3900, 0, 0x34);
    CHECK(b.charging && !b.full && b.pct == battery_mv_to_percent(3780));
    p0 = b.pct;
    t = feed_battery(&b, t, t + 60000, 3850, 3850, 0, 0x34);
    CHECK(b.pct == p0);
    // Full on external power: 100 %, not charging any more.
    t = feed_battery(&b, t, t + 8000, 4180, 4180, 0, 0x20);
    CHECK(b.full && b.pct == 100);
    // No reading (0 mV) is ignored.
    battery_update(&b, 0, 0x20, t);
    CHECK(b.pct == 100);
    // The controller's own level replaces the estimate.
    battery_reset(&b);
    t = feed_battery(&b, 0, 8000, 3660, 3660, 0, 0);
    battery_set_level(&b, 8, false, false);
    CHECK(b.pct == 88 && !b.charging && !b.full);
    t = feed_battery(&b, t, t + 120000, 3500, 3500, 0, 0);
    CHECK(b.pct == 88);
    battery_set_level(&b, 7, true, true);
    CHECK(b.pct == 77 && b.charging && !b.full);
    battery_set_level(&b, 9, true, false);
    CHECK(b.pct == 100 && b.full);
}

static void test_gc_adapter(void) {
    uint8_t r[GC_REPORT_LEN];
    // No controller: four empty ports with rumble power.
    gc_build_report(NULL, r);
    CHECK(r[0] == 0x21 && r[1] == 0x04 && r[10] == 0x04 && r[19] == 0x04 && r[28] == 0x04 && r[2] == 0);
    // Controller in port 1.
    gc_port_t p = {.connected = true, .stick = {128, 228}, .cstick = {28, 128}, .l = 200, .r = 0};
    p.gp = GP_BIT(GP_SOUTH) | GP_BIT(GP_NORTH) | GP_BIT(GP_UP) | GP_BIT(GP_START) | GP_BIT(GP_R1) | GP_BIT(GP_L2);
    gc_build_report(&p, r);
    CHECK(r[1] == 0x14);
    CHECK(r[2] == (0x01 | 0x08 | 0x80));          // A, Y, D-up
    CHECK(r[3] == (0x01 | 0x02 | 0x08));          // Start, Z, L
    CHECK(r[4] == 128 && r[5] == 228 && r[6] == 28 && r[7] == 128 && r[8] == 200 && r[9] == 0);
    CHECK(r[10] == 0x04);                          // port 2 empty
    // Stick scaling: center, full deflection = +-100, clamped.
    CHECK(gc_axis(S1_STICK_CENTER) == 128);
    CHECK(gc_axis(S1_STICK_CENTER + S1_STICK_RANGE) == 228 && gc_axis(S1_STICK_CENTER - S1_STICK_RANGE) == 28);
    CHECK(gc_axis(4095) == 241 && gc_axis(0) == 15);   // beyond full deflection: no wrap
    // Host commands.
    gc_output_t o;
    const uint8_t start[] = {0x13};
    CHECK(gc_parse_output(start, 1, &o) && o.start && !o.rumble);
    const uint8_t on[] = {0x11, 0x01, 0x00, 0x00, 0x00}, brake[] = {0x11, 0x02, 0, 0, 0};
    CHECK(gc_parse_output(on, 5, &o) && o.rumble && o.rumble_on);
    CHECK(gc_parse_output(brake, 5, &o) && o.rumble && !o.rumble_on);
    const uint8_t bad[] = {0x55};
    CHECK(!gc_parse_output(bad, 1, &o));
    // Report descriptor: same length as the real adapter's.
    uint16_t len;
    gc_adapter_report_descriptor(&len);
    CHECK(len == 214);
    // Default map: by label.
    uint8_t map[IN_COUNT];
    settings_default_mode_map(CTRL_GAMECUBE, USB_MODE_GC_ADAPTER, map);
    CHECK(map[IN_A] == GP_SOUTH && map[IN_B] == GP_WEST && map[IN_ZR] == GP_R1 && map[IN_PLUS] == GP_START);
    CHECK(map[IN_L] == GP_L2 && map[IN_R] == GP_R2 && map[IN_HOME] == GP_NONE);
    // Pro Controller in GameCube adapter mode: triggers are L / R, R is Z.
    settings_default_mode_map(CTRL_PRO, USB_MODE_GC_ADAPTER, map);
    CHECK(map[IN_ZL] == GP_L2 && map[IN_ZR] == GP_R2 && map[IN_R] == GP_R1 && map[IN_L] == GP_NONE);
    // GameCube controller in a gamepad mode: analog L / R are the triggers, Z / ZL the bumpers.
    settings_default_mode_map(CTRL_GAMECUBE, USB_MODE_XBOX360, map);
    CHECK(map[IN_L] == GP_L2 && map[IN_R] == GP_R2 && map[IN_ZR] == GP_R1 && map[IN_ZL] == GP_L1);
    settings_default_mode_map(CTRL_PRO, USB_MODE_XBOX360, map);
    CHECK(map[IN_L] == GP_L1 && map[IN_ZR] == GP_R2);
    mapping_ctx_t gcx;
    memset(&gcx, 0, sizeof gcx);
    gcx.is_gamecube = true;
    CHECK(mapping_ctrl_type(&gcx) == CTRL_GAMECUBE && mapping_ctrl_type(NULL) == CTRL_PRO);
}

static void test_profiles(void) {
    static settings_t st;
    memset(&st, 0, sizeof st);
    // Defaults: one profile per mode on the buttons the shortcut used before.
    for (int t = 0; t < CTRL_TYPE_COUNT; t++) settings_default_profiles((ctrl_type_t)t, &st.prof[t]);
    ctrl_profiles_t *pro = settings_profiles(&st, CTRL_PRO), *gc = settings_profiles(&st, CTRL_GAMECUBE);
    CHECK(pro->p[MODE_SLOT_Y].usb_mode == USB_MODE_SWITCH_PRO && pro->p[MODE_SLOT_A].usb_mode == USB_MODE_DUALSENSE_EDGE);
    CHECK(pro->p[MODE_SLOT_X].usb_mode == USB_MODE_DUALSENSE && pro->p[MODE_SLOT_B].usb_mode == USB_MODE_XBOX360);
    CHECK(pro->p[MODE_SLOT_UP].usb_mode == USB_MODE_GC_ADAPTER && strcmp(pro->p[MODE_SLOT_UP].name, "GameCube adapter") == 0);
    CHECK(pro->p[MODE_SLOT_DOWN].usb_mode == USB_MODE_SINPUT && strcmp(pro->p[MODE_SLOT_DOWN].name, "SInput") == 0);
    CHECK(pro->p[MODE_SLOT_LEFT].usb_mode == USB_MODE_SWITCH2_PRO && strcmp(pro->p[MODE_SLOT_LEFT].name, "Switch 2 Pro") == 0);
    CHECK(!pro->p[MODE_SLOT_RIGHT].used);
    CHECK(pro->active == MODE_SLOT_Y && gc->active == MODE_SLOT_UP);
    // The shortcut sees the buttons that have a profile.
    uint8_t slots[MODE_SLOT_COUNT];
    settings_profile_slots(&st, CTRL_PRO, slots);
    CHECK(slots[MODE_SLOT_A] == MODE_SLOT_A + 1 && slots[MODE_SLOT_RIGHT] == MODE_SLOT_EMPTY && mode_select_enabled(slots));
    // Per controller type: the GameCube controller's Xbox map has its triggers on L / R.
    CHECK(gc->p[MODE_SLOT_B].map[IN_L] == GP_L2 && pro->p[MODE_SLOT_B].map[IN_L] == GP_L1);
    // The profile in use gives the map, options and the boot mode.
    pro->p[MODE_SLOT_Y].stick_deadzone_pct = 12;
    gc->p[MODE_SLOT_UP].rumble_strength_pct = 40;
    CHECK(settings_tuning(&st, CTRL_PRO).deadzone == 12 && settings_tuning(&st, CTRL_GAMECUBE).rumble_strength == 40);
    CHECK(settings_active_map(&st, CTRL_GAMECUBE) == gc->p[MODE_SLOT_UP].map);
    st.last_ctrl = CTRL_PRO;
    CHECK(settings_boot_usb_mode(&st) == USB_MODE_SWITCH_PRO);
    st.last_ctrl = CTRL_GAMECUBE;
    CHECK(settings_boot_usb_mode(&st) == USB_MODE_GC_ADAPTER);
    // Sanitize: the profile in use cleared -> the first of Y, A, X, B, ... takes
    // over; bad maps reset; names filled in; ranges clamped.
    memset(&pro->p[MODE_SLOT_Y], 0, sizeof pro->p[0]);
    pro->p[MODE_SLOT_X].map[IN_B] = 200;
    pro->p[MODE_SLOT_B].name[0] = 0;
    pro->p[MODE_SLOT_A].stick_outer_pct = 10;
    settings_sanitize_profiles(CTRL_PRO, pro);
    CHECK(pro->active == MODE_SLOT_A);
    CHECK(pro->p[MODE_SLOT_X].map[IN_B] == GP_SOUTH && strcmp(pro->p[MODE_SLOT_B].name, "Profile 2") == 0);
    CHECK(pro->p[MODE_SLOT_A].stick_outer_pct == 50);
    // No profiles at all: defaults again.
    memset(pro, 0, sizeof *pro);
    settings_sanitize_profiles(CTRL_PRO, pro);
    CHECK(pro->p[MODE_SLOT_Y].used && pro->active == MODE_SLOT_Y);

    // ext_rev 10 -> 11: profiles move to the buttons that selected them.
    ctrl_profiles_t c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < 6; i++) settings_default_profile_for(CTRL_PRO, (usb_mode_t)(i % USB_MODE_COUNT), &c.p[i]);
    snprintf(c.p[5].name, PROFILE_NAME_LEN, "Extra");
    c.slot[MODE_SLOT_A] = 2;   // profile 1 (DualSense Edge)
    c.slot[MODE_SLOT_B] = 4;   // profile 3 (Xbox 360)
    c.slot[MODE_SLOT_Y] = 1;   // profile 0 (Switch Pro)
    c.slot[MODE_SLOT_DOWN] = 2;   // profile 1 again: copied
    c.active = 3;
    settings_profiles_to_buttons(&c);
    settings_sanitize_profiles(CTRL_PRO, &c);
    CHECK(c.p[MODE_SLOT_A].usb_mode == USB_MODE_DUALSENSE_EDGE && c.p[MODE_SLOT_DOWN].usb_mode == USB_MODE_DUALSENSE_EDGE);
    CHECK(c.p[MODE_SLOT_B].usb_mode == USB_MODE_XBOX360 && c.p[MODE_SLOT_Y].usb_mode == USB_MODE_SWITCH_PRO);
    CHECK(c.active == MODE_SLOT_B);
    // Unselected ones (2 DualSense, 4 GameCube adapter, 5 Extra) on free buttons, D-pad first.
    CHECK(c.p[MODE_SLOT_UP].usb_mode == USB_MODE_DUALSENSE && c.p[MODE_SLOT_RIGHT].usb_mode == USB_MODE_GC_ADAPTER);
    CHECK(strcmp(c.p[MODE_SLOT_LEFT].name, "Extra") == 0 && !c.p[MODE_SLOT_X].used);
}

static void test_bonds(void) {
    static settings_t st;
    memset(&st, 0, sizeof st);
    uint8_t a[BOND_MAX + 1][6];
    for (int i = 0; i <= BOND_MAX; i++) {
        memset(a[i], 0, 6);
        a[i][5] = (uint8_t)(i + 1);
    }
    bond_t old;
    for (int i = 0; i < BOND_MAX; i++) CHECK(!settings_bond_add(&st, a[i], 0, 0x2069, &old));
    CHECK(settings_bond_count(&st) == BOND_MAX);
    // All remembered, newest first; the single-controller fields follow the newest.
    for (int i = 0; i < BOND_MAX; i++) CHECK(settings_bond_find(&st, a[i]) == BOND_MAX - 1 - i);
    CHECK(st.bonded && memcmp(st.ctrl_addr, a[BOND_MAX - 1], 6) == 0);
    // Re-pairing a known one moves it to the front without dropping anything.
    CHECK(!settings_bond_add(&st, a[0], 0, 0x2073, &old));
    CHECK(settings_bond_find(&st, a[0]) == 0 && st.ctrl_pid == 0x2073 && settings_bond_count(&st) == BOND_MAX);
    // One more when full forgets the oldest pairing (a[1] now).
    CHECK(settings_bond_add(&st, a[BOND_MAX], 0, 0x2069, &old));
    CHECK(memcmp(old.addr, a[1], 6) == 0 && settings_bond_find(&st, a[1]) < 0);
    CHECK(settings_bond_find(&st, a[0]) == 1 && settings_bond_count(&st) == BOND_MAX);
    // Forget one, then all.
    CHECK(settings_bond_remove(&st, a[BOND_MAX]) && !settings_bond_remove(&st, a[BOND_MAX]));
    CHECK(settings_bond_find(&st, a[0]) == 0 && memcmp(st.ctrl_addr, a[0], 6) == 0);
    CHECK(settings_bond_count(&st) == BOND_MAX - 1 && !st.bonds[BOND_MAX - 1].used);
    settings_bond_clear(&st);
    CHECK(!st.bonded && settings_bond_count(&st) == 0);
}

// UUID byte arrays against their printed form (catches typos in the tables).
static bool uuid_is(const uint8_t u[16], const char *str) {
    uint8_t b[16];
    int n = 0;
    for (const char *c = str; *c && n < 16; c++) {
        if (*c == '-') continue;
        unsigned v;
        if (sscanf(c, "%2x", &v) != 1) return false;
        b[n++] = (uint8_t)v;
        c++;
    }
    return n == 16 && memcmp(b, u, 16) == 0;
}

static void test_uuids(void) {
    CHECK(uuid_is(S2_UUID_INPUT_JOYCON_L, "cc1bbbb5-7354-4d32-a716-a81cb241a32a"));
    CHECK(uuid_is(S2_UUID_INPUT_JOYCON_R, "d5a9e01e-2ffc-4cca-b20c-8b67142bf442"));
    CHECK(uuid_is(S2_UUID_VIB_JOYCON_L, "289326cb-a471-485d-a8f4-240c14f18241"));
    CHECK(uuid_is(S2_UUID_VIB_JOYCON_R, "fa19b0fb-cd1f-46a7-84a1-bbb09e00c149"));
    CHECK(uuid_is(S2_UUID_INPUT_PRO, "7492866c-ec3e-4619-8258-32755ffcc0f8"));
    CHECK(uuid_is(S2_UUID_INPUT_GC, "8261cba1-9435-420c-84d6-f0c75a2c8e4d"));
    CHECK(uuid_is(S2_UUID_VIB_PRO, "cc483f51-9258-427d-a939-630c31f72b05"));
}

static joycon_side_t jc_side(uint32_t buttons, uint16_t lx, uint16_t ly, uint16_t rx, uint16_t ry) {
    joycon_side_t s;
    memset(&s, 0, sizeof s);
    s.present = true;
    s.in.buttons = buttons;
    s.in.stick_l[0] = lx;
    s.in.stick_l[1] = ly;
    s.in.stick_r[0] = rx;
    s.in.stick_r[1] = ry;
    s2_default_stick_cal(&s.cal);
    s.gyro_lsb_per_dps = 16.4f;
    return s;
}

static void test_joycon(void) {
    s2_stick_cal_t def;
    s2_default_stick_cal(&def);
    uint16_t c = def.center[0];
    mapping_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    s2_input_t out;

    // Pair: each side's own buttons (a stray bit from the other side's
    // layout is dropped), the (L)'s SL / SR as GL / GR and the (R)'s as
    // their own inputs, the (L)'s left stick and the (R)'s right stick,
    // motion from the (R), the lower battery.
    joycon_side_t l = jc_side(S2_BTN_UP | S2_BTN_SL_L | S2_BTN_A, c + 500, c, 0, 0);
    joycon_side_t r = jc_side(S2_BTN_A | S2_BTN_SR_R | S2_BTN_UP, 0, 0, c, c - 400);
    l.in.battery_mv = 3600;
    r.in.battery_mv = 3900;
    r.in.gyro[0] = 77;
    l.in.gyro[0] = 11;
    joycon_merge(CTRL_JOYCON_PAIR, JOYCON_GYRO_RIGHT, &l, &r, &out, &ctx);
    CHECK(out.buttons == (S2_BTN_UP | S2_BTN_SL_L | S2_BTN_A | S2_BTN_SR_R | S2_BTN_GL));
    CHECK(out.stick_l[0] == c + 500 && out.stick_r[1] == c - 400);
    CHECK(out.gyro[0] == 77);
    CHECK(out.battery_mv == 3600);
    l.gyro_lsb_per_dps = 14.3f; r.gyro_lsb_per_dps = 16.4f;
    l.in.accel[0] = 101; r.in.accel[0] = 202;
    joycon_merge(CTRL_JOYCON_PAIR, JOYCON_GYRO_LEFT, &l, &r, &out, &ctx);
    CHECK(out.gyro[0] == 11 && out.accel[0] == 101 && ctx.gyro_lsb_per_dps == 14.3f);
    l.in.battery_mv = 4000;
    joycon_merge(CTRL_JOYCON_PAIR, JOYCON_GYRO_LEFT, &l, &r, &out, &ctx);
    CHECK(out.battery_mv == 3900 && out.gyro[0] == 11);
    l.present = false;
    joycon_merge(CTRL_JOYCON_PAIR, JOYCON_GYRO_LEFT, &l, &r, &out, &ctx);
    CHECK(out.gyro[0] == 77 && out.accel[0] == 202 && ctx.gyro_lsb_per_dps == 16.4f);
    l.present = true;
    joycon_merge(CTRL_JOYCON_PAIR, JOYCON_GYRO_LEFT, &l, &r, &out, &ctx);
    CHECK(out.gyro[0] == 11);

    // Pair with only the (L): its half, motion from it, the right stick centered.
    r.present = false;
    joycon_merge(CTRL_JOYCON_PAIR, JOYCON_GYRO_RIGHT, &l, &r, &out, &ctx);
    CHECK(out.buttons == (S2_BTN_UP | S2_BTN_SL_L | S2_BTN_GL));
    CHECK(out.gyro[0] == 11);
    CHECK(out.stick_r[0] == c && out.stick_r[1] == c);

    // (L) sideways: pushing toward the rail (its right) is up; toward its
    // bottom (its down) is right.
    joycon_side_t sl = jc_side(S2_BTN_SR_L, c + 600, c, 0, 0);
    joycon_merge(CTRL_JOYCON_L, JOYCON_GYRO_RIGHT, &sl, NULL, &out, &ctx);
    CHECK(out.stick_l[0] == c && out.stick_l[1] == c + 600);
    CHECK(out.buttons == (S2_BTN_SR_L | S2_BTN_GR));
    sl.in.stick_l[0] = c;
    sl.in.stick_l[1] = c - 300;   // its down
    joycon_merge(CTRL_JOYCON_L, JOYCON_GYRO_RIGHT, &sl, NULL, &out, &ctx);
    CHECK(out.stick_l[0] == c + 300 && out.stick_l[1] == c);

    // (R) sideways: toward its left (the rail) is up, its up is right; its
    // stick becomes the left stick.
    joycon_side_t sr = jc_side(0, 0, 0, c - 500, c);
    joycon_merge(CTRL_JOYCON_R, JOYCON_GYRO_RIGHT, NULL, &sr, &out, &ctx);
    CHECK(out.stick_l[0] == c && out.stick_l[1] == c + 500);
    // ... its SL / SR are GL / GR (not the pair's (R) inputs).
    sr.in.buttons = S2_BTN_SL_R | S2_BTN_SR_R;
    joycon_merge(CTRL_JOYCON_R, JOYCON_GYRO_RIGHT, NULL, &sr, &out, &ctx);
    CHECK(out.buttons == (S2_BTN_GL | S2_BTN_GR));
    sr.in.buttons = 0;
    sr.in.stick_r[0] = c;
    sr.in.stick_r[1] = c + 200;
    joycon_merge(CTRL_JOYCON_R, JOYCON_GYRO_RIGHT, NULL, &sr, &out, &ctx);
    CHECK(out.stick_l[0] == c + 200 && out.stick_l[1] == c);
    CHECK(out.stick_r[0] == c && out.stick_r[1] == c);

    // Turned calibration: full range follows the direction.
    s2_stick_cal_t cal = {{2000, 2100}, {1500, 1400}, {1300, 1200}, true}, rc;
    uint16_t raw[2] = {2000, 2100}, o[2];
    joycon_rotate_stick(true, raw, &cal, o, &rc);
    CHECK(rc.center[0] == 2100 && rc.max[0] == 1200 && rc.min[0] == 1400);
    CHECK(rc.center[1] == 2000 && rc.max[1] == 1500 && rc.min[1] == 1300);
    CHECK(o[0] == 2100 && o[1] == 2000);
    joycon_rotate_stick(false, raw, &cal, o, &rc);
    CHECK(rc.center[0] == 2100 && rc.max[0] == 1400 && rc.min[0] == 1200);
    CHECK(rc.center[1] == 2000 && rc.max[1] == 1300 && rc.min[1] == 1500);

    // Mouse pose: gravity along X (either way), not upright or flat; a
    // tilt of 60 degrees stays in once in, not comes in; moving keeps it.
    const int16_t G = 4096;
    int16_t side[3] = {G, 0, 0}, side2[3] = {-G, 0, 0}, flat[3] = {0, 0, G}, upright[3] = {0, G, 0};
    int16_t tilt45[3] = {2896, 2896, 0}, tilt60[3] = {2048, 3547, 0}, shake[3] = {3 * G, 0, 0};
    CHECK(joycon_mouse_pose(side, false) && joycon_mouse_pose(side2, false));
    CHECK(!joycon_mouse_pose(flat, true) && !joycon_mouse_pose(upright, true));
    CHECK(joycon_mouse_pose(tilt45, false));
    CHECK(!joycon_mouse_pose(tilt60, false) && joycon_mouse_pose(tilt60, true));
    CHECK(!joycon_mouse_pose(shake, false) && joycon_mouse_pose(shake, true));

    // Mouse: deltas across the 16-bit wrap.
    joycon_mouse_track_t t;
    joycon_mouse_reset(&t);
    int32_t dx, dy;
    joycon_mouse_delta(&t, 65530, 10, &dx, &dy);
    CHECK(dx == 0 && dy == 0);
    joycon_mouse_delta(&t, 4, 3, &dx, &dy);
    CHECK(dx == 10 && dy == -7);

    profile_t p;
    memset(&p, 0, sizeof p);
    p.mouse_speed_pct = 150;
    int32_t ox, oy;
    joycon_mouse_apply(&p, 10, -7, &ox, &oy);
    CHECK(ox == 1500 && oy == -1050);

    // Scrolling: the stronger direction; left / right sideways (both
    // Joy-Cons alike), or up / down with the option (the (R) the other way).
    float wv, pv;
    joycon_mouse_scroll(true, 0.2f, 0.9f, 0, &wv, &pv);
    CHECK(wv == 0.9f && pv == 0.0f);
    joycon_mouse_scroll(true, 0.8f, 0.1f, 0, &wv, &pv);
    CHECK(wv == 0.0f && pv == 0.8f);
    joycon_mouse_scroll(false, 0.8f, 0.1f, 0, &wv, &pv);
    CHECK(wv == 0.0f && pv == 0.8f);
    joycon_mouse_scroll(true, -0.8f, 0.1f, MOUSE_FLAG_SCROLL_UP_DOWN_ONLY, &wv, &pv);   // (L) left: up
    CHECK(wv == 0.8f && pv == 0.0f);
    joycon_mouse_scroll(false, 0.8f, 0.1f, MOUSE_FLAG_SCROLL_UP_DOWN_ONLY, &wv, &pv);   // (R) left: up
    CHECK(wv == 0.8f && pv == 0.0f);
    // Inverted: each direction on its own.
    joycon_mouse_scroll(true, 0.2f, 0.9f, MOUSE_FLAG_INVERT_UP_DOWN, &wv, &pv);
    CHECK(wv == -0.9f && pv == 0.0f);
    joycon_mouse_scroll(true, 0.8f, 0.1f, MOUSE_FLAG_INVERT_UP_DOWN | MOUSE_FLAG_INVERT_LEFT_RIGHT, &wv, &pv);
    CHECK(wv == 0.0f && pv == -0.8f);
    joycon_mouse_scroll(false, 0.8f, 0.1f, MOUSE_FLAG_SCROLL_UP_DOWN_ONLY | MOUSE_FLAG_INVERT_LEFT_RIGHT, &wv, &pv);
    CHECK(wv == -0.8f && pv == 0.0f);

    // Mouse buttons and wheel: that Joy-Con's shoulder, trigger, stick click
    // and stick (a single one's stick is the left stick).
    joycon_mouse_buttons_t mb;
    joycon_mouse_buttons(CTRL_JOYCON_PAIR, true, &mb);
    CHECK(mb.left == S2_BTN_L && mb.right == S2_BTN_ZL && mb.middle == S2_BTN_LSTICK && mb.stick_left);
    joycon_mouse_buttons(CTRL_JOYCON_PAIR, false, &mb);
    CHECK(mb.left == S2_BTN_R && mb.right == S2_BTN_ZR && mb.middle == S2_BTN_RSTICK && !mb.stick_left);
    joycon_mouse_buttons(CTRL_JOYCON_R, false, &mb);
    CHECK(mb.left == S2_BTN_R && mb.stick_left);
}

static void test_joycon_profiles(void) {
    // Sideways maps: the buttons under the thumb by where they end up.
    uint8_t m[IN_COUNT];
    settings_default_button_map(CTRL_JOYCON_L, m);
    CHECK(m[IN_DOWN] == OUT_A && m[IN_LEFT] == OUT_B && m[IN_RIGHT] == OUT_X && m[IN_UP] == OUT_Y);
    CHECK(m[IN_GL] == OUT_L && m[IN_GR] == OUT_R && m[IN_A] == OUT_NONE && m[IN_MINUS] == OUT_PLUS);
    settings_default_button_map(CTRL_JOYCON_R, m);
    CHECK(m[IN_X] == OUT_A && m[IN_A] == OUT_B && m[IN_Y] == OUT_X && m[IN_B] == OUT_Y);
    CHECK(m[IN_RSTICK] == OUT_LSTICK && m[IN_UP] == OUT_NONE && m[IN_HOME] == OUT_HOME);
    settings_default_button_map(CTRL_JOYCON_PAIR, m);
    CHECK(m[IN_A] == OUT_A && m[IN_GL] == OUT_NONE && m[IN_GR] == OUT_NONE);
    settings_default_mode_map(CTRL_JOYCON_L, USB_MODE_XBOX360, m);
    CHECK(m[IN_DOWN] == GP_EAST && m[IN_LEFT] == GP_SOUTH && m[IN_GL] == GP_L1 && m[IN_MINUS] == GP_START);
    settings_default_mode_map(CTRL_JOYCON_R, USB_MODE_GC_ADAPTER, m);
    CHECK(m[IN_X] == GP_SOUTH && m[IN_A] == GP_WEST && m[IN_ZR] == GP_R1 && m[IN_PLUS] == GP_START);

    // Profiles: a single Joy-Con 2's are numbered (one per mode, the first
    // in use); the pair's are on buttons like the Pro's.
    ctrl_profiles_t c;
    settings_default_profiles(CTRL_JOYCON_L, &c);
    CHECK(c.active == 0 && c.p[0].used && c.p[0].usb_mode == USB_MODE_SWITCH_PRO);
    CHECK(c.p[1].usb_mode == USB_MODE_DUALSENSE_EDGE && c.p[4].usb_mode == USB_MODE_GC_ADAPTER && c.p[5].usb_mode == USB_MODE_SINPUT && c.p[6].usb_mode == USB_MODE_SWITCH2_PRO && !c.p[7].used);
    CHECK(c.p[0].mouse_src == MOUSE_OFF && c.p[0].mouse_speed_pct == 100);
    settings_default_profiles(CTRL_JOYCON_PAIR, &c);
    CHECK(c.active == MODE_SLOT_Y && c.p[MODE_SLOT_A].used);
    CHECK(!mode_select_for(CTRL_JOYCON_R) && mode_select_for(CTRL_JOYCON_PAIR) && mode_select_for(CTRL_PRO));

    // A cleared profile in use: the first numbered one takes over.
    settings_default_profiles(CTRL_JOYCON_R, &c);
    c.p[0].used = 0;
    settings_sanitize_profiles(CTRL_JOYCON_R, &c);
    CHECK(c.active == 1);

    // ext_rev 12 -> 13: profiles on an (L)'s D-pad become numbered, in order.
    memset(&c, 0, sizeof c);
    settings_default_profile_for(CTRL_JOYCON_L, USB_MODE_XBOX360, &c.p[MODE_SLOT_UP]);
    settings_default_profile_for(CTRL_JOYCON_L, USB_MODE_DUALSENSE, &c.p[MODE_SLOT_RIGHT]);
    c.active = MODE_SLOT_RIGHT;
    settings_profiles_numbered(&c);
    CHECK(c.p[0].usb_mode == USB_MODE_XBOX360 && c.p[1].usb_mode == USB_MODE_DUALSENSE && !c.p[2].used);
    CHECK(c.active == 1);

    // Mouse fields: on / off, speed and the scroll option on Joy-Con types
    // (an older side value is "on", other flag bits go), cleared on the others.
    settings_default_profiles(CTRL_JOYCON_L, &c);
    c.p[0].mouse_src = 2;
    c.p[0].mouse_speed_pct = 0;
    c.p[0].mouse_flags = 0x0F;   // bit 3: none
    settings_sanitize_profiles(CTRL_JOYCON_L, &c);
    CHECK(c.p[0].mouse_src == MOUSE_ON && c.p[0].mouse_speed_pct == 100 && c.p[0].mouse_flags == MOUSE_FLAGS_ALL);
    // ... and only used when the profile emulates an Xbox 360 controller.
    CHECK(!settings_profile_mouse(&c.p[0], CTRL_JOYCON_L));
    c.p[0].usb_mode = USB_MODE_XBOX360;
    CHECK(settings_profile_mouse(&c.p[0], CTRL_JOYCON_L));
    settings_default_profiles(CTRL_PRO, &c);
    c.p[MODE_SLOT_Y].mouse_src = MOUSE_ON;
    settings_sanitize_profiles(CTRL_PRO, &c);
    CHECK(c.p[MODE_SLOT_Y].mouse_src == MOUSE_OFF);
    CHECK(!settings_profile_mouse(&c.p[MODE_SLOT_Y], CTRL_PRO));

    // Single Joy-Con 2 off (default): a single one is its half of the pair,
    // also for the type the dongle starts as.
    settings_t st;
    memset(&st, 0, sizeof st);
    st.last_ctrl = CTRL_JOYCON_R;
    CHECK(settings_boot_ctrl(&st) == CTRL_JOYCON_PAIR);
    st.joycon_single = 1;
    CHECK(settings_boot_ctrl(&st) == CTRL_JOYCON_R);
    st.last_ctrl = CTRL_GAMECUBE;
    st.joycon_single = 0;
    CHECK(settings_boot_ctrl(&st) == CTRL_GAMECUBE);

    // Mapping follows the context's type.
    mapping_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.type = CTRL_JOYCON_R;
    CHECK(mapping_ctrl_type(&ctx) == CTRL_JOYCON_R);
    ctx.is_gamecube = true;
    CHECK(mapping_ctrl_type(&ctx) == CTRL_GAMECUBE);
}


static int16_t le16s(const uint8_t *p) { return (int16_t)(p[0] | (p[1] << 8)); }

static void test_sinput(void) {
    // Input report: buttons by SInput bit, sticks / triggers / IMU as SDL reads them.
    sinput_state_t st;
    memset(&st, 0, sizeof st);
    st.stick_l[0] = st.stick_l[1] = st.stick_r[0] = st.stick_r[1] = S1_STICK_CENTER;
    st.gp = GP_BIT(GP_SOUTH) | GP_BIT(GP_NORTH) | GP_BIT(GP_PADDLE_L) | GP_BIT(GP_FN_R) | GP_BIT(GP_MIC) | GP_BIT(GP_MISC) |
            GP_BIT(GP_GUIDE) | GP_BIT(GP_DECKY_QAM);
    st.stick_l[1] = S1_STICK_CENTER + S1_STICK_RANGE;   // full up
    st.trigger_r = 255;
    st.accel_g[1] = 1.0f;                               // SDL y
    st.gyro_dps[0] = 100.0f;                            // SDL x
    st.battery_pct = 55;
    uint8_t r[SINPUT_REPORT_LEN];
    sinput_build_input(&st, 1234, r);
    uint32_t b = (uint32_t)r[3] | (uint32_t)r[4] << 8 | (uint32_t)r[5] << 16 | (uint32_t)r[6] << 24;
    CHECK(r[0] == 0x01 && r[1] == 4 && r[2] == 55);
    CHECK(b == ((1u << 0) | (1u << 3) | (1u << 14) | (1u << 21) | (1u << 19) | (1u << 24) | (1u << 18)));
    CHECK(le16s(r + 7) == 0 && le16s(r + 9) == -32767 && le16s(r + 11) == 0);
    CHECK(le16s(r + 15) == -32768 && le16s(r + 17) == 32767);
    CHECK(r[19] == (1234 & 0xFF) && r[20] == (1234 >> 8));
    // SDL: x = -X, y = Z, z = -Y, scaled by the ranges in the features reply.
    CHECK(le16s(r + 27) == 4096 && le16s(r + 23) == 0 && le16s(r + 25) == 0);
    CHECK_NEAR(-le16s(r + 29) * (float)SINPUT_GYRO_RANGE_DPS / 32768.0f, 100.0f, 0.1f);

    // Features reply: what SDL needs to build the mapping.
    uint8_t mac[6] = {1, 2, 3, 4, 5, 6};
    uint8_t masks[4];
    uint8_t pm[IN_COUNT];
    settings_default_mode_map(CTRL_PRO, USB_MODE_SINPUT, pm);
    sinput_usage_masks(pm, mapping_type_inputs(CTRL_PRO), masks);
    sinput_build_features(mac, masks, false, r);
    const uint8_t *d = r + 2;
    CHECK(r[0] == 0x02 && r[1] == 0x02 && d[0] == 1 && d[2] == 0xFF &&
          d[4] == 7 && (d[5] >> 5) == 3);  // Switch type and Nintendo face style by default.
    sinput_build_features(mac, masks, true, r);
    CHECK(d[4] == 3 && (d[5] >> 5) == 1);  // Xbox One type and ABXY face style for Steam.
    sinput_build_features(mac, masks, false, r);
    CHECK(le16s(d + 8) == SINPUT_ACCEL_RANGE_G && le16s(d + 10) == SINPUT_GYRO_RANGE_DPS);
    // Pro defaults: both paddle pairs (GL / GR need L4 / R4 with them), Back /
    // Guide / Capture, C; no digital triggers.
    CHECK(d[12] == 0xFF && d[13] == 0xCF && d[14] == 0x3F && d[15] == 0x01 && memcmp(d + 18, mac, 6) == 0);
    // C only when the profile sends it; the rest always, so no button moves
    // (Steam labels them by position): C on the Quick Access menu, Capture
    // unassigned, GL / GR on the stick clicks.
    pm[IN_C] = GP_DECKY_QAM;
    pm[IN_CAPTURE] = GP_NONE;
    pm[IN_GL] = GP_L3;
    pm[IN_GR] = GP_R3;
    sinput_usage_masks(pm, mapping_type_inputs(CTRL_PRO), masks);
    CHECK(masks[0] == 0xFF && masks[1] == 0xCF && masks[2] == 0x3F && masks[3] == 0x00);
    pm[IN_C] = GP_MISC;
    sinput_usage_masks(pm, mapping_type_inputs(CTRL_PRO), masks);
    CHECK(masks[1] == 0xCF && masks[2] == 0x3F && masks[3] == 0x01);
    // Mapping changes that keep C: the same list.
    uint8_t again[4];
    pm[IN_GR] = GP_FN_L;
    pm[IN_A] = GP_NORTH;
    sinput_usage_masks(pm, mapping_type_inputs(CTRL_PRO), again);
    CHECK(memcmp(masks, again, 4) == 0);
    // Inputs the controller doesn't have don't count: a Pro Controller has
    // no Joy-Con 2 (R) SL / SR.
    pm[IN_C] = GP_NONE;
    pm[IN_SL_R] = GP_MISC;
    sinput_usage_masks(pm, mapping_type_inputs(CTRL_PRO), again);
    CHECK(again[3] == 0x00);
    sinput_usage_masks(pm, mapping_type_inputs(CTRL_JOYCON_PAIR), again);
    CHECK(again[3] == 0x01);
    CHECK(!(mapping_type_inputs(CTRL_JOYCON_L) & (1u << IN_C)) && (mapping_type_inputs(CTRL_JOYCON_R) & (1u << IN_C)));

    // Commands.
    sinput_command_t c;
    uint8_t feat[48] = {0x03, 0x02};
    CHECK(sinput_parse_output(feat, sizeof feat, &c) && c.features && !c.rumble);
    uint8_t erm[48] = {0x03, 0x01, 2, 200, 0, 50, 0};
    CHECK(sinput_parse_output(erm, sizeof erm, &c) && c.rumble && c.motor_left == 200 && c.motor_right == 50);
    uint8_t precise[48] = {0x03, 0x01, 1, 0, 0, 0x00, 0x40, 0, 0, 0x10, 0x00, 0, 0, 0x00, 0x00, 0, 0, 0x80, 0x00};
    CHECK(sinput_parse_output(precise, sizeof precise, &c) && c.rumble && c.motor_left == 0x40 && c.motor_right == 0x80);
    uint8_t led[48] = {0x03, 0x03, 2};
    CHECK(sinput_parse_output(led, sizeof led, &c) && c.player && c.player_num == 2);
    CHECK(sinput_player_pattern(1) == 0x1 && sinput_player_pattern(2) == 0x3 && sinput_player_pattern(4) == 0xF);
    CHECK(sinput_player_pattern(5) == 0x9 && sinput_player_pattern(6) == 0x5 && sinput_player_pattern(7) == 0xD &&
          sinput_player_pattern(8) == 0x6);
    CHECK(sinput_player_pattern(0) == 0x1 && sinput_player_pattern(9) == 0x1 && sinput_player_pattern(255) == 0x1);
    CHECK(!sinput_parse_output(erm, 1, &c) && !sinput_parse_output((const uint8_t[]){0x01, 0x02}, 2, &c));

    // Default maps: paddles top to bottom, Capture, C as the extra button.
    uint8_t m[IN_COUNT];
    settings_default_mode_map(CTRL_PRO, USB_MODE_SINPUT, m);
    CHECK(m[IN_GL] == GP_FN_L && m[IN_GR] == GP_FN_R && m[IN_CAPTURE] == GP_MIC && m[IN_C] == GP_MISC);
    CHECK(m[IN_A] == GP_EAST && m[IN_B] == GP_SOUTH && m[IN_HOME] == GP_GUIDE);
    settings_default_mode_map(CTRL_JOYCON_PAIR, USB_MODE_SINPUT, m);
    CHECK(m[IN_GL] == GP_PADDLE_L && m[IN_GR] == GP_FN_L && m[IN_SR_R] == GP_PADDLE_R && m[IN_SL_R] == GP_FN_R);
    settings_default_mode_map(CTRL_GAMECUBE, USB_MODE_SINPUT, m);
    CHECK(m[IN_C] == GP_MISC && m[IN_GL] == GP_NONE && m[IN_L] == GP_L2);

    // Mouse Mode works alongside SInput (no kernel driver claims the device).
    profile_t pr;
    settings_default_profile_for(CTRL_JOYCON_PAIR, USB_MODE_SINPUT, &pr);
    pr.mouse_src = MOUSE_ON;
    CHECK(settings_profile_mouse(&pr, CTRL_JOYCON_PAIR));
    // The mice are there with Mouse Mode off too, so it toggles without a restart.
    pr.mouse_src = MOUSE_OFF;
    CHECK(!settings_profile_mouse(&pr, CTRL_JOYCON_PAIR) && settings_mouse_interfaces(&pr, CTRL_JOYCON_PAIR));
    CHECK(!settings_mouse_interfaces(&pr, CTRL_PRO));
    pr.mouse_src = MOUSE_ON;
    pr.usb_mode = USB_MODE_DUALSENSE;
    CHECK(!settings_profile_mouse(&pr, CTRL_JOYCON_PAIR) && !settings_mouse_interfaces(&pr, CTRL_JOYCON_PAIR));
}

static void test_rumble_options(void) {
    profile_t p = {.rumble_style=1, .impulse_strength=100, .impulse_frequency=10};
    rumble_sample_t l, r, weak;
    rumble_motors_profile(255, 0, &p, &l, &r);
    CHECK(l.lo_amp > 1 && l.hi_amp == 0 && l.lo_amp == r.lo_amp);
    CHECK(l.lo_freq_hz >= 90 && l.lo_freq_hz <= 130);
    rumble_motors_profile(0, 255, &p, &weak, &r);
    CHECK(weak.lo_amp == 0 && weak.hi_amp > 0 && weak.hi_amp < l.lo_amp * .3f);
    CHECK(weak.hi_freq_hz > l.lo_freq_hz);
    float previous = 0;
    for (int i=0; i<=255; i++) {
        rumble_motors_profile(i, i, &p, &l, &r);
        CHECK(l.lo_amp >= previous && l.lo_amp == r.lo_amp && l.hi_amp == r.hi_amp);
        previous=l.lo_amp;
    }
    p.rumble_frequency=1; rumble_motors_profile(0,255,&p,&l,&r);
    p.rumble_frequency=10; rumble_motors_profile(0,255,&p,&weak,&r);
    CHECK(l.hi_freq_hz < weak.hi_freq_hz);
    rumble_motors_profile(0,0,&p,&l,&r); CHECK(l.lo_amp==0 && l.hi_amp==0);
    rumble_impulse_t impulse={0};
    rumble_impulse_set(&impulse,255,100);
    rumble_impulse_mix(&impulse,100,&p,&l); CHECK(l.hi_amp==1);
    rumble_impulse_set(&impulse,0,110);
    l=(rumble_sample_t){0}; rumble_impulse_mix(&impulse,155,&p,&l);
    CHECK(fabsf(l.hi_amp-.5f)<.001f && fabsf(l.hi_freq_hz-400)<.001f);
    rumble_impulse_set(&impulse,0,160); // repeated stops do not restart release
    l=(rumble_sample_t){0}; rumble_impulse_mix(&impulse,200,&p,&l); CHECK(l.hi_amp==0);
    rumble_impulse_set(&impulse,128,210); p.impulse_flags=2;
    l=(rumble_sample_t){0}; rumble_impulse_mix(&impulse,210,&p,&l); CHECK(l.hi_freq_hz==640);
    p.impulse_flags=1; l=(rumble_sample_t){0}; rumble_impulse_mix(&impulse,220,&p,&l); CHECK(l.hi_amp==0);
    // Only flagged, complete adaptive effect blocks change a trigger.
    uint8_t report[48]={2}; ds5_output_t out;
    report[1]=4; report[11]=0x21; report[12]=1; report[14]=7;
    CHECK(ds5_parse_output(report,sizeof report,&out) && out.trigger_right && out.impulse_right==255 && !out.trigger_left);
    CHECK(ds5_parse_output(report,20,&out) && !out.trigger_right);
    report[1]=8; report[22]=0x05;
    CHECK(ds5_parse_output(report,sizeof report,&out) && out.trigger_left && out.impulse_left==0);
    // Real PCM through the IRQ queue / main-loop DSP: left audio cannot leak
    // to the right actuator, and silence / stream close explicitly stop it.
    memset(&g_settings,0,sizeof g_settings);
    profile_t *active=&g_settings.prof[0].p[0]; active->rumble_style=3; active->impulse_flags=1;
    ds5_audio_reset(); test_now=1000; ds5_task();
    uint32_t pcm[240];
    for(int i=0;i<240;i++) pcm[i]=(uint16_t)(int16_t)(16000*sinf(2*3.14159265f*200*i/48000));
    ds5_audio_push(pcm,240,1); test_now+=8; ds5_task();
    CHECK(test_rumble_l.lo_amp>0 || test_rumble_l.hi_amp>0);
    CHECK(test_rumble_r.lo_amp==0 && test_rumble_r.hi_amp==0);
    memset(pcm,0,sizeof pcm);
    for(int i=0;i<8;i++) { ds5_audio_push(pcm,240,1); test_now+=8; ds5_task(); }
    CHECK(test_rumble_l.lo_amp<.001f && test_rumble_l.hi_amp<.001f);
    ds5_audio_reset(); test_now+=8; ds5_task();
    CHECK(test_rumble_l.lo_amp==0 && test_rumble_l.hi_amp==0);
    test_now=0;
}

static void test_separate_deadzones(void) {
    settings_t s; test_defaults(&s);
    profile_t *p = settings_active(&s, CTRL_PRO);
    p->stick_deadzone_pct = 20; p->stick_deadzone_right_pct = 0;
    mapping_ctx_t ctx = {0}; s2_default_stick_cal(&ctx.cal_l); s2_default_stick_cal(&ctx.cal_r);
    s2_input_t in = {0}; procon_input_t out;
    in.stick_l[0] = in.stick_r[0] = 2148;
    in.stick_l[1] = in.stick_r[1] = 2048;
    mapping_apply(&s, &ctx, &in, &out);
    CHECK(out.stick_l[0] == S1_STICK_CENTER && out.stick_r[0] > S1_STICK_CENTER);
    p->swap_sticks = 1; mapping_apply(&s, &ctx, &in, &out);
    CHECK(out.stick_l[0] > S1_STICK_CENTER && out.stick_r[0] == S1_STICK_CENTER);
    p->swap_sticks = 0; p->stick_deadzone_pct = 0; p->stick_deadzone_right_pct = 40;
    mapping_apply(&s, &ctx, &in, &out);
    CHECK(out.stick_l[0] > S1_STICK_CENTER && out.stick_r[0] == S1_STICK_CENTER);
}

static void test_gyro_mouse(void) {
    // Defaults: off, 100%, an on / off combination per type, no recenter.
    profile_t p;
    settings_default_profile_for(CTRL_JOYCON_PAIR, USB_MODE_SINPUT, &p);
    CHECK(!p.gyro_mouse && p.gyro_mouse_speed_pct == 100 && !p.gyro_mouse_flags);
    CHECK(settings_combo_get(p.gyro_mouse_toggle) == ((1u << IN_C) | (1u << IN_CAPTURE)));
    CHECK(settings_combo_get(p.gyro_mouse_recenter) == 0);
    CHECK(!settings_profile_gyro_mouse(&p, CTRL_JOYCON_PAIR));
    p.gyro_mouse = 1;
    CHECK(settings_profile_gyro_mouse(&p, CTRL_JOYCON_PAIR) && !settings_profile_gyro_mouse(&p, CTRL_PRO));
    p.usb_mode = USB_MODE_SWITCH_PRO;
    CHECK(!settings_profile_gyro_mouse(&p, CTRL_JOYCON_PAIR));   // no USB mice there
    settings_default_profile_for(CTRL_JOYCON_L, USB_MODE_XBOX360, &p);
    CHECK(settings_combo_get(p.gyro_mouse_toggle) == ((1u << IN_MINUS) | (1u << IN_CAPTURE)));
    settings_default_profile_for(CTRL_JOYCON_R, USB_MODE_XBOX360, &p);
    CHECK(settings_combo_get(p.gyro_mouse_toggle) == ((1u << IN_C) | (1u << IN_PLUS)));
    settings_default_profile_for(CTRL_PRO, USB_MODE_XBOX360, &p);
    CHECK(settings_combo_get(p.gyro_mouse_toggle) == 0);

    // Sanitize: speed range, flag bits, only the controller's own buttons;
    // cleared on other controller types.
    ctrl_profiles_t c;
    settings_default_profiles(CTRL_JOYCON_R, &c);
    c.p[0].gyro_mouse = 7;
    c.p[0].gyro_mouse_speed_pct = 0;
    c.p[0].gyro_mouse_flags = 0xFF;
    settings_combo_set(c.p[0].gyro_mouse_toggle, (1u << IN_UP) | (1u << IN_ZR));      // Up: the (L)'s
    settings_combo_set(c.p[0].gyro_mouse_recenter, (1u << IN_R) | (1u << IN_LSTICK));
    settings_sanitize_profiles(CTRL_JOYCON_R, &c);
    CHECK(c.p[0].gyro_mouse == 1 && c.p[0].gyro_mouse_speed_pct == 100 && c.p[0].gyro_mouse_flags == GYRO_MOUSE_FLAGS_ALL);
    CHECK(settings_combo_get(c.p[0].gyro_mouse_toggle) == (1u << IN_ZR));
    CHECK(settings_combo_get(c.p[0].gyro_mouse_recenter) == (1u << IN_R));
    settings_default_profiles(CTRL_PRO, &c);
    c.p[MODE_SLOT_Y].gyro_mouse = 1;
    settings_combo_set(c.p[MODE_SLOT_Y].gyro_mouse_toggle, 1u << IN_A);
    settings_sanitize_profiles(CTRL_PRO, &c);
    CHECK(!c.p[MODE_SLOT_Y].gyro_mouse && !settings_combo_get(c.p[MODE_SLOT_Y].gyro_mouse_toggle));

    // Which Joy-Con moves the pointer: as joycon_merge() picks the motion.
    CHECK(joycon_gyro_mouse_side(CTRL_JOYCON_PAIR, JOYCON_GYRO_RIGHT, true, true) == 1);
    CHECK(joycon_gyro_mouse_side(CTRL_JOYCON_PAIR, JOYCON_GYRO_LEFT, true, true) == 0);
    CHECK(joycon_gyro_mouse_side(CTRL_JOYCON_PAIR, JOYCON_GYRO_RIGHT, true, false) == 0);
    CHECK(joycon_gyro_mouse_side(CTRL_JOYCON_PAIR, JOYCON_GYRO_LEFT, false, true) == 1);
    CHECK(joycon_gyro_mouse_side(CTRL_JOYCON_L, JOYCON_GYRO_RIGHT, true, true) == 0);
    CHECK(joycon_gyro_mouse_side(CTRL_JOYCON_R, JOYCON_GYRO_LEFT, true, true) == 1);
    CHECK(joycon_gyro_mouse_side(CTRL_JOYCON_R, JOYCON_GYRO_RIGHT, true, false) == -1);

    // Combinations: in_button_t bits as raw bits, fully held on the press
    // that completes them.
    uint32_t combo = joycon_combo_raw((1u << IN_C) | (1u << IN_CAPTURE) | (1u << IN_SR_R));
    CHECK(combo == (S2_BTN_C | S2_BTN_CAPTURE | S2_BTN_SR_R));
    uint32_t two = S2_BTN_C | S2_BTN_CAPTURE;
    CHECK(!joycon_combo_pressed(two, 0, S2_BTN_C));
    CHECK(joycon_combo_pressed(two, S2_BTN_C, two | S2_BTN_A));
    CHECK(!joycon_combo_pressed(two, two, two));
    CHECK(!joycon_combo_pressed(0, 0, S2_BTN_A) && !joycon_combo_held(0, S2_BTN_A));
    CHECK(joycon_combo_held(two, two | S2_BTN_B) && !joycon_combo_held(two, S2_BTN_C));

    // Motion. Held upright (gravity along +Z, its face up): a turn around Z
    // is a turn left / right, one around its width (X) a tilt.
    settings_default_profile_for(CTRL_JOYCON_PAIR, USB_MODE_SINPUT, &p);
    joycon_gyro_mouse_t g;
    joycon_gyro_mouse_reset(&g);
    const int16_t flat[3] = {0, 0, 4096};
    float dx, dy;
    const float still[3] = {0, 0, 0};
    joycon_gyro_mouse_step(&g, CTRL_JOYCON_PAIR, 1, &p, still, flat, 0.01f, &dx, &dy);
    CHECK(g.have_up && dx == 0.0f && dy == 0.0f);
    const float turn_left[3] = {0, 0, 50};   // 50 deg/s counter-clockwise from above
    joycon_gyro_mouse_step(&g, CTRL_JOYCON_PAIR, 1, &p, turn_left, flat, 0.01f, &dx, &dy);
    CHECK(fabsf(dx + 50 * 0.01f * GYRO_MOUSE_COUNTS_PER_DEG) < 0.01f && fabsf(dy) < 0.001f);
    const float tilt_up[3] = {30, 0, 0};
    joycon_gyro_mouse_step(&g, CTRL_JOYCON_PAIR, 1, &p, tilt_up, flat, 0.01f, &dx, &dy);
    CHECK(fabsf(dy + 30 * 0.01f * GYRO_MOUSE_COUNTS_PER_DEG) < 0.01f && fabsf(dx) < 0.001f);
    // Speed and inverted axes.
    p.gyro_mouse_speed_pct = 200;
    p.gyro_mouse_flags = GYRO_MOUSE_FLAG_INVERT_X | GYRO_MOUSE_FLAG_INVERT_Y;
    joycon_gyro_mouse_step(&g, CTRL_JOYCON_PAIR, 1, &p, turn_left, flat, 0.01f, &dx, &dy);
    CHECK(fabsf(dx - 2 * 50 * 0.01f * GYRO_MOUSE_COUNTS_PER_DEG) < 0.01f);
    joycon_gyro_mouse_step(&g, CTRL_JOYCON_PAIR, 1, &p, tilt_up, flat, 0.01f, &dx, &dy);
    CHECK(dy > 0.0f);
    p.gyro_mouse_speed_pct = 100;
    p.gyro_mouse_flags = 0;
    // Tremor: slow turns are damped (half the threshold: a quarter as far).
    const float slow[3] = {0, 0, 0.5f};
    joycon_gyro_mouse_step(&g, CTRL_JOYCON_PAIR, 1, &p, slow, flat, 1.0f, &dx, &dy);
    CHECK(fabsf(dx + 0.25f * GYRO_MOUSE_COUNTS_PER_DEG) < 0.01f);
    // Held pointing up (gravity along +Y, its length): the vertical is Y now,
    // so a turn around Y is the turn left / right; a tilt is still around X.
    joycon_gyro_mouse_reset(&g);
    const int16_t up_y[3] = {0, 4096, 0};
    const float turn_y[3] = {0, 50, 0};
    joycon_gyro_mouse_step(&g, CTRL_JOYCON_PAIR, 1, &p, turn_y, up_y, 0.01f, &dx, &dy);
    CHECK(dx < -9.0f && fabsf(dy) < 0.001f);
    joycon_gyro_mouse_step(&g, CTRL_JOYCON_PAIR, 1, &p, tilt_up, up_y, 0.01f, &dx, &dy);
    CHECK(dy < -5.0f && fabsf(dx) < 0.001f);
    // A single (L) held sideways: tilting is around its length, its top
    // pointing left; the (R)'s pointing right.
    joycon_gyro_mouse_reset(&g);
    const float roll_y[3] = {0, 30, 0};
    joycon_gyro_mouse_step(&g, CTRL_JOYCON_L, 0, &p, roll_y, flat, 0.01f, &dx, &dy);
    CHECK(dy > 5.0f && fabsf(dx) < 0.001f);
    joycon_gyro_mouse_reset(&g);
    joycon_gyro_mouse_step(&g, CTRL_JOYCON_R, 1, &p, roll_y, flat, 0.01f, &dx, &dy);
    CHECK(dy < -5.0f && fabsf(dx) < 0.001f);
    // Shaken (far from 1 g): "up" stays where it was.
    const int16_t shake[3] = {9000, 0, 0};
    joycon_gyro_mouse_step(&g, CTRL_JOYCON_R, 1, &p, still, shake, 0.01f, &dx, &dy);
    CHECK(fabsf(g.up[2] - 1.0f) < 0.001f);
    // No accelerometer reading yet: no movement.
    joycon_gyro_mouse_reset(&g);
    const int16_t none[3] = {0, 0, 0};
    joycon_gyro_mouse_step(&g, CTRL_JOYCON_R, 1, &p, turn_left, none, 0.01f, &dx, &dy);
    CHECK(!g.have_up && dx == 0.0f && dy == 0.0f);
}

int main(void) {
    test_s1_rumble_classic();
    test_s1_rumble_packed();
    test_s2_rumble_encode();
    test_adv();
    test_commands();
    test_input_report();
    test_audio_in();
    test_motion();
    test_mapping();
    test_separate_deadzones();
    test_quick_remap();
    test_macro();
    test_ds5();
    test_x360();
    test_gp_map();
    test_imu_sdl();
    test_mode_select();
    test_classic_rumble();
    test_battery();
    test_gc_adapter();
    test_bonds();
    test_profiles();
    test_uuids();
    test_joycon();
    test_joycon_profiles();
    test_gyro_mouse();
    test_sinput();
    test_rumble_options();
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
