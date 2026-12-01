// Switch 2 Pro Controller emulation (ns2pro.c's pure helpers), its USB Audio
// 1.0 function (usb_audio1.c) and native rumble frames (hd_rumble.c).
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "hd_rumble.h"
#include "ns2pro.h"
#include "s2_proto.h"
#include "usb_audio1.h"

static int s_pass, s_fail;
#define CHECK(c) do { if (c) s_pass++; else { s_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static unsigned rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | (uint32_t)rd16(p + 2) << 16; }

static void test_aes(void) {
    // FIPS-197 appendix C.1.
    uint8_t key[16], pt[16], ct[16];
    for (int i = 0; i < 16; i++) { key[i] = (uint8_t)i; pt[i] = (uint8_t)(i * 0x11); }
    ns2pro_aes128_encrypt(key, pt, ct);
    const uint8_t want[16] = {0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
                              0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
    CHECK(memcmp(ct, want, 16) == 0);
}

static uint16_t cmd(uint8_t *c, uint8_t id, uint8_t sub, const uint8_t *data, uint8_t n) {
    memset(c, 0, NS2PRO_CMD_MAX);
    c[0] = id; c[1] = 0x91; c[2] = 0x00; c[3] = sub; c[5] = n;
    if (n) memcpy(c + 8, data, n);
    return (uint16_t)(8 + n);
}

static void test_commands(void) {
    ns2pro_proto_t p;
    ns2pro_proto_reset(&p);
    uint8_t c[NS2PRO_CMD_MAX], r[NS2PRO_REPLY_MAX];
    CHECK(p.report_id == NS2PRO_REPORT_09 && !p.reports_on);

    // Flash read over USB (SDL): 02/01, address at data + 4.
    const uint8_t rd[8] = {0x40, 0, 0, 0, 0x00, 0x30, 0x01, 0x00};
    uint16_t n = ns2pro_handle_command(&p, c, cmd(c, 0x02, 0x01, rd, 8), "SER123", r);
    CHECK(n == 0x50 && r[0] == 0x02 && r[1] == 0x01 && r[3] == 0x01 && r[4] == 0x10 && r[5] == 0x78);
    CHECK(r[8] == 0x40 && rd32(r + 12) == 0x13000 && memcmp(r + 16 + 2, "SER123", 6) == 0);
    CHECK(rd16(r + 16 + 0x14) == 0x2069 && !p.unknown);
    // Stick calibration: center 2048, the emulation's range.
    const uint8_t rs[8] = {0x40, 0, 0, 0, 0x80, 0x30, 0x01, 0x00};
    n = ns2pro_handle_command(&p, c, cmd(c, 0x02, 0x01, rs, 8), "S", r);
    const uint8_t *cal = r + 16 + 0x28;
    CHECK(n == 0x50 && (cal[0] | (cal[1] & 0x0F) << 8) == 2048 && ((cal[1] >> 4) | cal[2] << 4) == 2048);
    CHECK((cal[3] | (cal[4] & 0x0F) << 8) == NS2PRO_STICK_RANGE);
    // User calibration: none (no b2 a1 magic).
    const uint8_t ru[8] = {0x40, 0, 0, 0, 0x40, 0xC0, 0x1F, 0x00};
    ns2pro_handle_command(&p, c, cmd(c, 0x02, 0x01, ru, 8), "S", r);
    CHECK(r[16] == 0 && r[17] == 0);

    // Report choice, features, start output.
    uint8_t d = NS2PRO_REPORT_05;
    n = ns2pro_handle_command(&p, c, cmd(c, 0x03, 0x0A, &d, 1), "S", r);
    CHECK(n == 8 && p.report_id == NS2PRO_REPORT_05);
    d = 0x27;
    ns2pro_handle_command(&p, c, cmd(c, 0x0C, 0x02, &d, 1), "S", r);
    ns2pro_handle_command(&p, c, cmd(c, 0x0C, 0x04, &d, 1), "S", r);
    CHECK(p.features == 0x27);
    d = 0x23;   // SDL turning the IMU off
    ns2pro_handle_command(&p, c, cmd(c, 0x0C, 0x04, &d, 1), "S", r);
    CHECK(p.features == 0x23);
    n = ns2pro_handle_command(&p, c, cmd(c, 0x03, 0x0D, NULL, 0), "S", r);
    CHECK(n == 12 && p.reports_on && rd32(r + 8) == 1);

    // LEDs, vibration sample.
    d = 0x05;
    ns2pro_handle_command(&p, c, cmd(c, 0x09, 0x07, &d, 1), "S", r);
    CHECK(p.leds_set && p.leds == 0x05);
    d = 0x03;
    ns2pro_handle_command(&p, c, cmd(c, 0x0A, 0x02, &d, 1), "S", r);
    CHECK(p.sample_set && p.sample == 0x03 && !p.leds_set);

    // Unknown commands are flagged (and still answered).
    n = ns2pro_handle_command(&p, c, cmd(c, 0x42, 0x01, NULL, 0), "S", r);
    CHECK(p.unknown && n == 8);
    n = ns2pro_handle_command(&p, c, 4, "S", r);
    CHECK(p.unknown && n == 0);

    // Pairing: LTK = A1 ^ B1, and the confirm is AES-128(LTK, A2), byte reversed.
    uint8_t a1[17] = {0}, a2[17] = {0};
    for (int i = 0; i < 16; i++) { a1[1 + i] = (uint8_t)(0xA0 + i); a2[1 + i] = (uint8_t)(3 * i); }
    n = ns2pro_handle_command(&p, c, cmd(c, 0x15, 0x04, a1, 17), "S", r);
    CHECK(n == 25 && p.have_ltk);
    bool ok = true;
    for (int i = 0; i < 16; i++) {
        ok = ok && p.ltk[i] == (uint8_t)(a1[16 - i] ^ S2_PAIR_DEVICE_KEY_B1[i]);
        ok = ok && r[9 + i] == S2_PAIR_DEVICE_KEY_B1[15 - i];
    }
    CHECK(ok);
    n = ns2pro_handle_command(&p, c, cmd(c, 0x15, 0x02, a2, 17), "S", r);
    uint8_t a2n[16], b2[16];
    for (int i = 0; i < 16; i++) a2n[i] = a2[16 - i];
    ns2pro_aes128_encrypt(p.ltk, a2n, b2);
    ok = n == 25;
    for (int i = 0; i < 16; i++) ok = ok && r[9 + i] == b2[15 - i];
    CHECK(ok);
}

static void test_reports(void) {
    ns2pro_state_t st;
    memset(&st, 0, sizeof st);
    st.buttons = S2_BTN_A | S2_BTN_HOME;
    st.stick_l[0] = 2048 + 1000; st.stick_l[1] = 2048;
    st.stick_r[0] = 2048; st.stick_r[1] = 100;
    st.battery_mv = 3900;
    st.charge_state = 0x34;
    st.motion = true;
    st.accel_g[1] = 1.0f;       // SDL y: gravity along raw z
    st.gyro_dps[0] = 90.0f;     // SDL x: raw x
    uint8_t r[NS2PRO_REPORT_LEN];
    ns2pro_build_report05(&st, 7, 12345, r);
    CHECK(r[0] == 0x05 && rd32(r + 1) == 7 && rd32(r + 5) == (S2_BTN_A | S2_BTN_HOME));
    CHECK((r[11] | (r[12] & 0x0F) << 8) == 3048 && ((r[15] >> 4) | r[16] << 4) == 100);
    CHECK(rd16(r + 0x20) == 3900 && r[0x22] == 0x34 && r[0x2A] == 1 && rd32(r + 0x2B) == 12345);
    CHECK((int16_t)rd16(r + 0x31 + 4) == 4096 && (int16_t)rd16(r + 0x31) == 0);
    float gx = (float)(int16_t)rd16(r + 0x37) * NS2PRO_GYRO_FULL_SCALE / 32767.0f;
    CHECK(fabsf(gx - 90.0f * 3.14159265f / 180.0f) < 0.01f);
    ns2pro_build_report05(&st, 8, 0, r);
    CHECK(rd32(r + 0x2B) == 0 && rd16(r + 0x31 + 4) == 0);

    // Report 0x09: buttons in the Pro Controller's own order (A bit 1, Home bit 16).
    st.buttons = S2_BTN_A | S2_BTN_HOME | S2_BTN_GL | S2_BTN_C;
    ns2pro_build_report09(&st, 3, true, NULL, r);
    uint32_t b = r[3] | r[4] << 8 | (uint32_t)r[5] << 16;
    CHECK(r[0] == 0x09 && r[1] == 3 && r[12] == 0x38);
    CHECK(b == ((1u << 1) | (1u << 16) | (1u << 19) | (1u << 20)));
}

// SDL's decoder for the 30-byte motion block (SDL_hidapi_switch2.c).
typedef struct { float last[4]; } sdl_ctx_t;
static void sdl_decode(sdl_ctx_t *ctx, const uint8_t *blk, float gyro[3], float accel[3]) {
    const uint8_t *md = blk + 1;
    int delta = (md[1] >> 4) | (md[2] << 4);
    const float accel_scale = (float)(9.80665 * 8. / 2147483647);
    accel[0] = (int32_t)(md[0x10] | (md[0x11] << 8) | (md[0x12] << 16) | ((uint32_t)md[0x13] << 24)) * accel_scale;
    accel[1] = (int32_t)(md[0x18] | (md[0x19] << 8) | (md[0x1a] << 16) | ((uint32_t)md[0x1b] << 24)) * accel_scale;
    accel[2] = (int32_t)(md[0x14] | (md[0x15] << 8) | (md[0x16] << 16) | ((uint32_t)md[0x17] << 24)) * -accel_scale;
    static const int swiz[4][4] = {{1, 2, 3, 0}, {2, 3, 0, 1}, {3, 0, 1, 2}, {0, 1, 2, 3}};
    int qi = md[4] & 3;
    float q[4], d[4];
    q[swiz[qi][0]] = (float)0x1FFFFFF;
    q[swiz[qi][1]] = (float)(int32_t)((md[5] >> 1) | md[6] << 7 | md[7] << 15 | ((md[8] & 0x3) << 23));
    q[swiz[qi][2]] = (float)(int32_t)(md[9] | md[10] << 8 | md[11] << 16 | ((md[12] & 0x1) << 24));
    q[swiz[qi][3]] = (float)(int32_t)((md[12] >> 7) | md[13] << 1 | md[14] << 9 | md[15] << 17);
    for (int i = 0; i < 4; i++) q[i] = q[i] / (float)0x1FFFFFF * 2 - 1;
    if (q[0] < 0) for (int i = 0; i < 4; i++) q[i] = -q[i];
    float n = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (int i = 0; i < 4; i++) q[i] /= n;
    const float *l = ctx->last;
    d[0] = +q[0] * l[0] + q[1] * l[1] + q[2] * l[2] + q[3] * l[3];
    d[1] = +q[1] * l[0] - q[0] * l[1] - q[2] * l[3] + q[3] * l[2];
    d[2] = -q[0] * l[2] + q[1] * l[3] + q[2] * l[0] - q[3] * l[1];
    d[3] = -q[0] * l[3] - q[1] * l[2] + q[2] * l[1] + q[3] * l[0];
    gyro[0] = atan2f(2 * (d[0] * d[3] + d[1] * d[2]), 1 - 2 * (d[2] * d[2] + d[3] * d[3]));
    gyro[1] = -atan2f(2 * (d[0] * d[1] + d[2] * d[3]), 1 - 2 * (d[1] * d[1] + d[2] * d[2]));
    gyro[2] = asinf(2 * (d[0] * d[2] - d[1] * d[3]));
    for (int i = 0; i < 3; i++) gyro[i] *= (float)(800 / delta);   // SDL: integer division
    memcpy(ctx->last, q, sizeof q);
}

static void test_motion(void) {
    ns2pro_state_t st;
    memset(&st, 0, sizeof st);
    st.motion = true;
    st.accel_g[0] = 0.25f; st.accel_g[1] = -1.0f; st.accel_g[2] = 0.5f;
    ns2pro_motion_t m;
    ns2pro_motion_reset(&m);
    sdl_ctx_t ctx = {{1, 0, 0, 0}};
    uint8_t blk[31];
    CHECK(!ns2pro_motion_block(&m, &st, 1000, blk));   // first call: start time only
    const float rates[][3] = {{120, 0, 0}, {0, -200, 0}, {0, 0, 300}, {50, 80, -60}, {-400, 250, 100}};
    uint32_t us = 1000;
    bool ok = true, acc_ok = true, wrote = true;
    float worst = 0.0f;
    for (int step = 0; step < 400; step++) {
        const float *g = rates[(step / 80) % 5];
        for (int i = 0; i < 3; i++) st.gyro_dps[i] = g[i];
        us += (step & 1) ? 3750 : 5000;   // 3 and 4 ticks
        wrote = wrote && ns2pro_motion_block(&m, &st, us, blk);
        ok = ok && blk[0] == 30 && ((blk[4] >> 1) & 7) == 6;
        float gy[3], ac[3];
        sdl_decode(&ctx, blk, gy, ac);
        if (getenv("NS2DBG") && step % 80 == 5) printf("want %.3f %.3f %.3f got %.3f %.3f %.3f\n", g[0]*0.0174533, g[1]*0.0174533, g[2]*0.0174533, gy[0], gy[1], gy[2]);
        if (step % 80 == 0) continue;   // the rate just changed
        for (int i = 0; i < 3; i++) {
            float want = g[i] * 3.14159265f / 180.0f;
            float err = fabsf(gy[i] - want);
            if (err > worst) worst = err;
            acc_ok = acc_ok && fabsf(ac[i] - st.accel_g[i] * 9.80665f) < 0.01f;
        }
    }
    CHECK(wrote && ok && acc_ok);
    CHECK(worst < 0.002f);   // rad/s
    // No time passed: nothing.
    CHECK(!ns2pro_motion_block(&m, &st, us + 100, blk));
}

static void test_buttons(void) {
    CHECK(ns2pro_buttons_from_gp(GP_BIT(GP_EAST)) == S2_BTN_A);
    CHECK(ns2pro_buttons_from_gp(GP_BIT(GP_SOUTH)) == S2_BTN_B);
    CHECK(ns2pro_buttons_from_gp(GP_BIT(GP_MIC) | GP_BIT(GP_MISC)) == (S2_BTN_CAPTURE | S2_BTN_C));
    CHECK(ns2pro_buttons_from_gp(GP_BIT(GP_FN_L) | GP_BIT(GP_FN_R)) == (S2_BTN_GL | S2_BTN_GR));
}

static void test_rumble(void) {
    uint8_t out[1 + 2 * S2_RUMBLE_BLOCK_LEN], l[S2_RUMBLE_BLOCK_LEN], r[S2_RUMBLE_BLOCK_LEN];
    memset(out, 0, sizeof out);
    out[0] = NS2PRO_OUT_RUMBLE;
    out[1] = 0x53;
    s2_rumble_encode_frame(0x187, 400, 0x112, 200, out + 2);
    s2_rumble_encode_frame(0x190, 100, 0x120, 0, out + 2 + 5);
    s2_rumble_encode_frame(0x187, 0, 0x112, 1000, out + 2 + 10);
    out[17] = 0x53;
    CHECK(ns2pro_parse_rumble(out, sizeof out, l, r) && l[0] == 0x53 && r[0] == 0x53);
    CHECK(!ns2pro_parse_rumble(out, 20, l, r));
    // Scaling keeps frequencies, scales amplitudes.
    uint8_t s[S2_RUMBLE_BLOCK_LEN - 1], ref[5];
    s2_rumble_scale_frames(l + 1, 50, s);
    s2_rumble_encode_frame(0x187, 200, 0x112, 100, ref);
    CHECK(memcmp(s, ref, 5) == 0);
    s2_rumble_encode_frame(0x187, 0, 0x112, 500, ref);
    CHECK(memcmp(s + 10, ref, 5) == 0);
    s2_rumble_scale_frames(l + 1, 100, s);
    CHECK(memcmp(s, l + 1, 15) == 0);
    // Decoded: the encoder's inverse.
    s2_rumble_params_t p = {.translate_freq = true, .freq_slope = 117, .strength_pct = 100};
    rumble_sample_t smp[3];
    s2_rumble_decode_block(l, &p, smp);
    CHECK(fabsf(smp[0].lo_freq_hz - 160.0f) < 0.1f && fabsf(smp[0].hi_amp - 400.0f / 450.0f) < 1e-4f);
    CHECK(s2_rumble_freq_code(smp[1].hi_freq_hz, true, &p) == 0x190 && smp[1].lo_amp == 0.0f);
}

static void test_audio1(void) {
    uint8_t b[256];
    memset(b, 0xa5, sizeof b);
    CHECK(!audio1_descriptor(b, AUDIO1_DESCRIPTOR_LENGTH - 1, 3, 0x05, 0x86, 5));
    unsigned n = audio1_descriptor(b, sizeof b, 3, 0x05, 0x86, 5);
    CHECK(n == AUDIO1_DESCRIPTOR_LENGTH && b[n] == 0xa5);
    unsigned pos, itfs = 0, eps = 0, fus = 0, ac_len = 0, ac_sum = 0;
    bool in_ac = false, ok = true;
    for (pos = 0; pos < n; pos += b[pos]) {
        const uint8_t *d = b + pos;
        ok = ok && d[0] >= 2 && pos + d[0] <= n;
        if (d[1] == 4) { itfs += d[3] == 0; in_ac = d[6] == 1; }
        if (d[1] == 0x24 && in_ac) {
            if (d[2] == 1) { ok = ok && rd16(d + 3) == 0x0100; ac_len = rd16(d + 5); }
            ac_sum += d[0];
            if (d[2] == 6) { fus++; ok = ok && d[5] == 1 && d[6] == 0x03; }
            if (d[2] == 2) ok = ok && d[7] == 2;   // 2 channels in and out
        }
        if (d[1] == 0x24 && !in_ac && d[2] == 2) ok = ok && d[4] == 2 && d[5] == 2 && d[6] == 16 && (d[8] | d[9] << 8 | d[10] << 16) == 48000;
        if (d[1] == 5) { eps++; ok = ok && d[0] == 9 && rd16(d + 4) == AUDIO1_EP_SIZE; }
    }
    CHECK(ok && pos == n && itfs == AUDIO1_INTERFACE_COUNT && ac_len == ac_sum);
#if S2_HEADSET_MIC
    CHECK(eps == 2 && fus == 2);
#else
    CHECK(eps == 1 && fus == 1);
#endif

    audio1_state_t s;
    audio1_reset(&s);
    uint8_t r[8];
    CHECK(audio1_request(&s, false, AUDIO1_UNIT_PLAYBACK, 0, false, 0x82, 0x0200, r, 2) == 2 && (int16_t)rd16(r) == -39 * 256);
    CHECK(audio1_request(&s, false, AUDIO1_UNIT_PLAYBACK, 0, false, 0x83, 0x0200, r, 2) == 2 && (int16_t)rd16(r) == 39 * 256);
    CHECK(audio1_request(&s, false, AUDIO1_UNIT_PLAYBACK, 0, false, 0x84, 0x0200, r, 2) == 2 && rd16(r) == 256);
    CHECK(fabsf(audio1_gain(&s, 0) - 1.0f) < 1e-6f);
    r[0] = 0x00; r[1] = 0xFA;   // -6 dB
    CHECK(audio1_request(&s, false, AUDIO1_UNIT_PLAYBACK, 0, false, 0x01, 0x0200, r, 2) == 2);
    CHECK(fabsf(audio1_gain(&s, 0) - 0.501f) < 0.01f);
    r[0] = 1;
    CHECK(audio1_request(&s, false, AUDIO1_UNIT_PLAYBACK, 0, false, 0x01, 0x0100, r, 1) == 1 && audio1_gain(&s, 0) == 0.0f);
    CHECK(audio1_request(&s, false, AUDIO1_UNIT_PLAYBACK, 0, false, 0x81, 0x0100, r, 1) == 1 && r[0] == 1);
    CHECK(audio1_request(&s, false, AUDIO1_UNIT_PLAYBACK, 0, false, 0x81, 0x0201, r, 2) < 0);   // channel 1
    CHECK(audio1_request(&s, false, 9, 0, false, 0x81, 0x0200, r, 2) < 0);
    // Endpoint sampling frequency: 48 kHz only.
    r[0] = 0x80; r[1] = 0xBB; r[2] = 0x00;
    CHECK(audio1_request(&s, true, 0, 0x05, false, 0x01, 0x0100, r, 3) == 3);
    r[0] = 0x44; r[1] = 0xAC;
    CHECK(audio1_request(&s, true, 0, 0x05, false, 0x01, 0x0100, r, 3) < 0);
    CHECK(audio1_request(&s, true, 0, 0x05, false, 0x81, 0x0100, r, 3) == 3 && (r[0] | r[1] << 8) == 48000);
    // Gain saturates.
    uint32_t in[2] = {(uint16_t)20000 | (uint32_t)(uint16_t)-100 << 16, 0}, out[2];
    audio1_apply_gain(in, out, 1, 2.0f);
    CHECK((int16_t)(out[0] & 0xFFFF) == 32767 && (int16_t)(out[0] >> 16) == -200);
}

int main(void) {
    test_aes();
    test_commands();
    test_reports();
    test_motion();
    test_buttons();
    test_rumble();
    test_audio1();
    printf("Switch 2 Pro emulation (commands, reports, motion, rumble, UAC1): %d passed, %d failed\n", s_pass, s_fail);
    return s_fail != 0;
}
