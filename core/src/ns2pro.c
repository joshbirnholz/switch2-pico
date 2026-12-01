#include "ns2pro.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "battery.h"
#include "hd_rumble.h"
#include "log.h"
#include "platform.h"
#include "s2_link.h"
#include "settings.h"
#include "usb_hid.h"
#include "usb_mode.h"

// ---------------------------------------------------------------------------
// HID report descriptor of the real controller (as VIIPER's ns2pro device
// has it): input 0x05 (63 vendor bytes), input 0x09 (2 vendor bytes, 21
// buttons, 4 x 12-bit axes, 52 vendor bytes), output 0x02 (63 bytes).
// ---------------------------------------------------------------------------
static const uint8_t NS2PRO_REPORT_DESC[] = {
    0x05, 0x01,             // Usage Page (Generic Desktop)
    0x09, 0x05,             // Usage (Game Pad)
    0xA1, 0x01,             // Collection (Application)
    0x85, 0x05,             //   Report ID (0x05)
    0x05, 0xFF,             //   Usage Page (0xFF)
    0x09, 0x01,             //   Usage (1)
    0x15, 0x00,             //   Logical Minimum (0)
    0x26, 0xFF, 0x00,       //   Logical Maximum (255)
    0x95, 0x3F,             //   Report Count (63)
    0x75, 0x08,             //   Report Size (8)
    0x81, 0x02,             //   Input (Data, Var, Abs)
    0x85, 0x09,             //   Report ID (0x09)
    0x09, 0x01,             //   Usage (1)
    0x95, 0x02,             //   Report Count (2)
    0x81, 0x02,             //   Input
    0x05, 0x09,             //   Usage Page (Button)
    0x19, 0x01,             //   Usage Minimum (1)
    0x29, 0x15,             //   Usage Maximum (21)
    0x25, 0x01,             //   Logical Maximum (1)
    0x95, 0x15,             //   Report Count (21)
    0x75, 0x01,             //   Report Size (1)
    0x81, 0x02,             //   Input
    0x95, 0x01,             //   Report Count (1)
    0x75, 0x03,             //   Report Size (3)
    0x81, 0x03,             //   Input (Const)
    0x05, 0x01,             //   Usage Page (Generic Desktop)
    0x09, 0x01,             //   Usage (Pointer)
    0xA1, 0x00,             //   Collection (Physical)
    0x09, 0x30,             //     Usage (X)
    0x09, 0x31,             //     Usage (Y)
    0x09, 0x33,             //     Usage (Rx)
    0x09, 0x35,             //     Usage (Rz)
    0x26, 0xFF, 0x0F,       //     Logical Maximum (4095)
    0x95, 0x04,             //     Report Count (4)
    0x75, 0x0C,             //     Report Size (12)
    0x81, 0x02,             //     Input
    0xC0,                   //   End Collection
    0x05, 0xFF,             //   Usage Page (0xFF)
    0x09, 0x02,             //   Usage (2)
    0x26, 0xFF, 0x00,       //   Logical Maximum (255)
    0x95, 0x34,             //   Report Count (52)
    0x75, 0x08,             //   Report Size (8)
    0x81, 0x02,             //   Input
    0x85, 0x02,             //   Report ID (0x02)
    0x09, 0x01,             //   Usage (1)
    0x95, 0x3F,             //   Report Count (63)
    0x91, 0x02,             //   Output (Data, Var, Abs)
    0xC0,                   // End Collection
};

const uint8_t *ns2pro_report_descriptor(uint16_t *len) {
    *len = sizeof NS2PRO_REPORT_DESC;
    return NS2PRO_REPORT_DESC;
}

// ---------------------------------------------------------------------------
// Buttons
// ---------------------------------------------------------------------------
static const struct {
    uint8_t gp;
    uint32_t bit;
} GP_TO_S2[] = {
    {GP_EAST, S2_BTN_A},       {GP_SOUTH, S2_BTN_B},       {GP_NORTH, S2_BTN_X},     {GP_WEST, S2_BTN_Y},
    {GP_L1, S2_BTN_L},         {GP_R1, S2_BTN_R},          {GP_L2, S2_BTN_ZL},       {GP_R2, S2_BTN_ZR},
    {GP_SELECT, S2_BTN_MINUS}, {GP_START, S2_BTN_PLUS},    {GP_L3, S2_BTN_LSTICK},   {GP_R3, S2_BTN_RSTICK},
    {GP_GUIDE, S2_BTN_HOME},   {GP_MIC, S2_BTN_CAPTURE},   {GP_UP, S2_BTN_UP},       {GP_DOWN, S2_BTN_DOWN},
    {GP_LEFT, S2_BTN_LEFT},    {GP_RIGHT, S2_BTN_RIGHT},   {GP_FN_L, S2_BTN_GL},     {GP_FN_R, S2_BTN_GR},
    {GP_MISC, S2_BTN_C},
};

uint32_t ns2pro_buttons_from_gp(uint32_t gp) {
    uint32_t b = 0;
    for (size_t i = 0; i < sizeof GP_TO_S2 / sizeof GP_TO_S2[0]; i++) {
        if (gp & GP_BIT(GP_TO_S2[i].gp)) b |= GP_TO_S2[i].bit;
    }
    return b;
}

// Report 0x09's three button bytes, bit by bit (as audio-in's: s2_proto.c).
static const uint32_t PRO_BUTTONS[21] = {
    S2_BTN_B,    S2_BTN_A,     S2_BTN_Y,    S2_BTN_X,  S2_BTN_R,  S2_BTN_ZR, S2_BTN_PLUS,  S2_BTN_RSTICK,
    S2_BTN_DOWN, S2_BTN_RIGHT, S2_BTN_LEFT, S2_BTN_UP, S2_BTN_L,  S2_BTN_ZL, S2_BTN_MINUS, S2_BTN_LSTICK,
    S2_BTN_HOME, S2_BTN_CAPTURE, S2_BTN_GR, S2_BTN_GL, S2_BTN_C,
};

// ---------------------------------------------------------------------------
// Reports
// ---------------------------------------------------------------------------
static void put16(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v) {
    put16(p, v);
    put16(p + 2, v >> 16);
}

static int16_t sat16(float v) {
    if (!(v == v)) return 0;
    if (v > 32767.0f) return 32767;
    if (v < -32768.0f) return -32768;
    return (int16_t)lrintf(v);
}

static int32_t sat32(double v) {
    if (!(v == v)) return 0;
    if (v > 2147483647.0) return 2147483647;
    if (v < -2147483648.0) return (int32_t)-2147483647 - 1;
    return (int32_t)llrint(v);
}

#define DEG2RAD 0.017453292519943295f

// SDL frame (x, y, z) to the controller's raw axes: x = x, y = -z, z = y
// (SDL reads raw x, z, -y).
static void raw_axes(const float sdl[3], float scale, int16_t out[3]) {
    out[0] = sat16(sdl[0] * scale);
    out[1] = sat16(-sdl[2] * scale);
    out[2] = sat16(sdl[1] * scale);
}

void ns2pro_build_report05(const ns2pro_state_t *st, uint32_t counter, uint32_t imu_us,
                           uint8_t r[NS2PRO_REPORT_LEN]) {
    memset(r, 0, NS2PRO_REPORT_LEN);
    r[0] = NS2PRO_REPORT_05;
    put32(r + 1, counter);
    put32(r + 5, st->buttons);
    mapping_pack_stick(st->stick_l, r + 11);
    mapping_pack_stick(st->stick_r, r + 14);
    put16(r + 0x20, st->battery_mv);
    r[0x22] = st->charge_state;
    r[0x2A] = 0x01;
    if (!imu_us) return;
    put32(r + 0x2B, imu_us);
    if (!st->motion) return;
    int16_t a[3], g[3];
    raw_axes(st->accel_g, NS2PRO_ACCEL_LSB_PER_G, a);
    raw_axes(st->gyro_dps, 32767.0f * DEG2RAD / NS2PRO_GYRO_FULL_SCALE, g);
    for (int i = 0; i < 3; i++) {
        put16(r + 0x31 + 2 * i, (uint16_t)a[i]);
        put16(r + 0x37 + 2 * i, (uint16_t)g[i]);
    }
}

void ns2pro_build_report09(const ns2pro_state_t *st, uint8_t counter, bool rumble_on, const uint8_t motion[31],
                           uint8_t r[NS2PRO_REPORT_LEN]) {
    memset(r, 0, NS2PRO_REPORT_LEN);
    r[0] = NS2PRO_REPORT_09;
    r[1] = counter;
    r[2] = st->power_info;
    uint32_t b = 0;
    for (int i = 0; i < 21; i++) {
        if (st->buttons & PRO_BUTTONS[i]) b |= 1u << i;
    }
    r[3] = (uint8_t)b;
    r[4] = (uint8_t)(b >> 8);
    r[5] = (uint8_t)(b >> 16);
    mapping_pack_stick(st->stick_l, r + 6);
    mapping_pack_stick(st->stick_r, r + 9);
    r[12] = rumble_on ? 0x38 : 0x30;
    if (motion) memcpy(r + 15, motion, 31);
}

// ---------------------------------------------------------------------------
// Report 0x09's motion block
// ---------------------------------------------------------------------------
static void put_bits(uint8_t *b, unsigned pos, unsigned n, uint32_t v) {
    for (unsigned i = 0; i < n; i++, pos++) {
        if (v & (1u << i)) b[pos / 8] |= (uint8_t)(1u << (pos % 8));
        else b[pos / 8] &= (uint8_t)~(1u << (pos % 8));
    }
}

void ns2pro_motion_reset(ns2pro_motion_t *m) {
    memset(m, 0, sizeof *m);
    m->q[0] = 1.0f;
}

// q = d * q, d the rotation by roll `r` (x), pitch `p` (y), yaw `y` (z),
// radians, in the Z-Y-X order SDL takes them apart in: SDL takes
// current * conj(previous) as the rotation between blocks and reads its
// gyro off those angles, so they come back exactly.
static void rotate(float q[4], float r, float p, float y) {
    float cr = cosf(r * 0.5f), sr = sinf(r * 0.5f);
    float cp = cosf(p * 0.5f), sp = sinf(p * 0.5f);
    float cy = cosf(y * 0.5f), sy = sinf(y * 0.5f);
    float d[4] = {
        cr * cp * cy + sr * sp * sy,
        sr * cp * cy - cr * sp * sy,
        cr * sp * cy + sr * cp * sy,
        cr * cp * sy - sr * sp * cy,
    };
    float a[4] = {d[0], d[1], d[2], d[3]}, b[4] = {q[0], q[1], q[2], q[3]};
    q[0] = a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3];
    q[1] = a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2];
    q[2] = a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1];
    q[3] = a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0];
    float n = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (n > 0.0f) {
        for (int i = 0; i < 4; i++) q[i] /= n;
    } else {
        q[0] = 1.0f;
        q[1] = q[2] = q[3] = 0.0f;
    }
}

bool ns2pro_motion_block(ns2pro_motion_t *m, const ns2pro_state_t *st, uint32_t us, uint8_t out[31]) {
    uint32_t ticks = us / 1250u;   // 800 Hz
    if (!m->started) {
        ns2pro_motion_reset(m);
        m->started = true;
        m->ticks = ticks;
        return false;
    }
    uint32_t delta = ticks - m->ticks;
    if (delta == 0) return false;
    if (delta > 0xFFF) delta = 0xFFF;
    m->ticks = ticks;
    // SDL's gyro is (yaw, -roll, pitch) of the rotation between blocks,
    // times 800 / delta (in whole numbers: 266 for 3 ticks).
    uint32_t per_s = 800u / delta;
    float dt = per_s ? 1.0f / (float)per_s : 0.0f;
    float g[3] = {0.0f, 0.0f, 0.0f};
    if (st->motion) {
        for (int i = 0; i < 3; i++) g[i] = st->gyro_dps[i] * DEG2RAD;
    }
    rotate(m->q, -g[1] * dt, g[2] * dt, g[0] * dt);

    memset(out, 0, 31);
    out[0] = 30;
    uint8_t *b = out + 1;
    put_bits(b, 0, 12, ticks & 0xFFF);
    put_bits(b, 12, 12, delta);
    put_bits(b, 25, 3, 6);   // the 30-byte layout
    // The largest component is left out (taken as 1.0); the frame index
    // names it as SDL counts: 0 x, 1 y, 2 z, 3 w.
    int big = 0;
    for (int i = 1; i < 4; i++) {
        if (fabsf(m->q[i]) > fabsf(m->q[big])) big = i;
    }
    unsigned frame = (unsigned)(big + 3) % 4;
    put_bits(b, 32, 2, frame);
    for (int i = 0; i < 3; i++) {
        float r = m->q[(big + 1 + i) % 4] / m->q[big];
        if (r > 1.0f) r = 1.0f;
        if (r < -1.0f) r = -1.0f;
        double f = ((double)r + 1.0) * 0.5 * 2147483647.0;
        put_bits(b, 35 + 31 * (unsigned)i, 31, (uint32_t)llrint(f));
    }
    // Accelerometer, raw axes, 4096 per g with 16 fractional bits.
    if (st->motion) {
        const float sdl[3] = {st->accel_g[0], st->accel_g[1], st->accel_g[2]};
        double raw[3] = {sdl[0], -sdl[2], sdl[1]};
        for (int i = 0; i < 3; i++) {
            put_bits(b, 128 + 32 * (unsigned)i, 32, (uint32_t)sat32(raw[i] * NS2PRO_ACCEL_LSB_PER_G * 65536.0));
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Flash
// ---------------------------------------------------------------------------
static void pack12(uint16_t a, uint16_t b, uint8_t out[3]) {
    out[0] = (uint8_t)a;
    out[1] = (uint8_t)(((a >> 8) & 0x0F) | ((b & 0x0F) << 4));
    out[2] = (uint8_t)(b >> 4);
}

void ns2pro_flash_block(uint32_t addr, const char *serial, uint8_t out[0x40]) {
    memset(out, 0, 0x40);
    switch (addr) {
    case S2_ADDR_DEVICE_INFO: {
        // Serial number at 2 (SDL reads 16 characters), product ID at 0x14.
        size_t n = serial ? strlen(serial) : 0;
        if (n > 16) n = 16;
        if (n) memcpy(out + 2, serial, n);
        put16(out + 0x14, S2_PID_PRO2);
        break;
    }
    case S2_ADDR_FACTORY_STICK_L:
    case S2_ADDR_FACTORY_STICK_R:
        pack12(2048, 2048, out + 0x28);
        pack12(NS2PRO_STICK_RANGE, NS2PRO_STICK_RANGE, out + 0x28 + 3);
        pack12(NS2PRO_STICK_RANGE, NS2PRO_STICK_RANGE, out + 0x28 + 6);
        break;
    default:
        // Gyro / accelerometer bias (0x13040, 0x13100): zero, the dongle has
        // applied the controller's own. User stick calibration (0x1FC040,
        // 0x1FC080): none (no b2 a1 magic).
        break;
    }
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------
void ns2pro_proto_reset(ns2pro_proto_t *p) {
    memset(p, 0, sizeof *p);
    p->report_id = NS2PRO_REPORT_09;
}

static uint16_t header(uint8_t *r, const uint8_t *cmd) {
    r[0] = cmd[0];
    r[1] = 0x01;
    r[2] = cmd[2];
    r[3] = cmd[3];
    r[4] = 0x10;
    r[5] = 0x78;
    r[6] = 0;
    r[7] = 0;
    return 8;
}

static uint16_t with_word(uint8_t *r, const uint8_t *cmd, uint32_t v) {
    uint16_t n = header(r, cmd);
    put32(r + n, v);
    return (uint16_t)(n + 4);
}

static void reverse16(uint8_t *dst, const uint8_t *src) {
    for (int i = 0; i < 16; i++) dst[i] = src[15 - i];
}

// Feature info (0C/01): per feature, what VIIPER's device reports.
static void feature_info(uint8_t flags, uint8_t out[8]) {
    memset(out, 0, 8);
    if (flags & S2_FEATURE_BUTTONS) out[0] = 0x07;
    if (flags & S2_FEATURE_STICKS) out[1] = 0x07;
    if (flags & S2_FEATURE_IMU) out[2] = 0x01;
    if (flags & S2_FEATURE_MOUSE) out[4] = 0x03;
    if (flags & S2_FEATURE_RUMBLE) out[5] = 0x03;
}

uint16_t ns2pro_handle_command(ns2pro_proto_t *p, const uint8_t *cmd, uint16_t len, const char *serial,
                               uint8_t r[NS2PRO_REPLY_MAX]) {
    p->leds_set = p->sample_set = p->unknown = false;
    if (len < S2_CMD_HEADER_LEN) {
        p->unknown = true;
        return 0;
    }
    memset(r, 0, NS2PRO_REPLY_MAX);
    const uint8_t *d = cmd + S2_CMD_HEADER_LEN;
    uint16_t dn = (uint16_t)(len - S2_CMD_HEADER_LEN);
    uint8_t sub = cmd[3];
    switch (cmd[0]) {
    case S2_CMD_MEMORY:
        // Read: 01 over USB (SDL: address at data + 4), 04 over Bluetooth
        // (length, 7e, 00 00, address). The reply echoes length and address.
        if ((sub == 0x01 || sub == S2_SUB_MEMORY_READ) && dn >= 8) {
            uint32_t addr = (uint32_t)d[4] | (uint32_t)d[5] << 8 | (uint32_t)d[6] << 16 | (uint32_t)d[7] << 24;
            uint16_t n = header(r, cmd);
            r[n] = 0x40;
            if (sub == S2_SUB_MEMORY_READ) r[n + 1] = 0x7E;
            put32(r + n + 4, addr);
            ns2pro_flash_block(addr, serial, r + n + 8);
            return (uint16_t)(n + 8 + 0x40);
        }
        p->unknown = true;
        return header(r, cmd);
    case S2_CMD_INIT:
        switch (sub) {
        case 0x0A:   // report format
            if (dn >= 1 && (d[0] == NS2PRO_REPORT_05 || d[0] == NS2PRO_REPORT_09)) p->report_id = d[0];
            return header(r, cmd);
        case 0x0D:   // start output
            p->reports_on = true;
            return with_word(r, cmd, 1);
        case 0x03:   // reports on / off
            if (dn >= 1) p->reports_on = d[0] != 0;
            return with_word(r, cmd, 1);
        default:
            p->unknown = true;
            return header(r, cmd);
        }
    case S2_CMD_FEATURE: {
        uint8_t f = dn >= 1 ? d[0] : 0;
        uint8_t masked = p->feature_mask ? (uint8_t)(f & p->feature_mask) : f;
        switch (sub) {
        case 0x01: {
            uint16_t n = header(r, cmd);
            feature_info(f, r + n + 4);
            return (uint16_t)(n + 12);
        }
        case S2_SUB_FEATURE_SET_MASK: p->feature_mask = f; break;
        case 0x03: p->feature_mask = p->features = 0; break;
        case S2_SUB_FEATURE_ENABLE:
            // SDL sends the whole set it wants (27, or 23 with motion off).
            p->features = masked;
            break;
        case 0x05: p->features &= (uint8_t)~masked; break;
        default: p->unknown = true; break;
        }
        return with_word(r, cmd, 0);
    }
    case S2_CMD_LEDS:
        if (sub == S2_SUB_LEDS_SET_PATTERN && dn >= 1) {
            p->leds_set = true;
            p->leds = d[0] & 0x0F;
        }
        return header(r, cmd);
    case S2_CMD_VIBRATION:
        if (sub == S2_SUB_VIB_PLAY_SAMPLE && dn >= 1) {
            p->sample_set = true;
            p->sample = d[0];
        }
        return header(r, cmd);
    case S2_CMD_PAIR: {
        // As the controller answers the dongle over Bluetooth (s2_link.c):
        // 04: the host's A1 in, the fixed B1 out, LTK = A1 ^ B1; 02: A2 in,
        // AES-128(LTK, A2) out. Keys travel byte reversed.
        uint16_t n = header(r, cmd);
        if (sub == S2_SUB_PAIR_EXCHANGE_KEY && dn >= 17) {
            uint8_t a1[16];
            reverse16(a1, d + 1);
            for (int i = 0; i < 16; i++) p->ltk[i] = a1[i] ^ S2_PAIR_DEVICE_KEY_B1[i];
            p->have_ltk = true;
            r[n] = 0x01;
            reverse16(r + n + 1, S2_PAIR_DEVICE_KEY_B1);
            return (uint16_t)(n + 17);
        }
        if (sub == S2_SUB_PAIR_CONFIRM_LTK && dn >= 17 && p->have_ltk) {
            uint8_t a2[16], b2[16];
            reverse16(a2, d + 1);
            ns2pro_aes128_encrypt(p->ltk, a2, b2);
            r[n] = 0x01;
            reverse16(r + n + 1, b2);
            return (uint16_t)(n + 17);
        }
        if (sub == S2_SUB_PAIR_SET_ADDRESS || sub == S2_SUB_PAIR_FINALIZE) {
            r[n] = 0x01;
            return (uint16_t)(n + 1);
        }
        p->unknown = true;
        return n;
    }
    case 0x01: case S2_CMD_UNK07: case 0x08: case S2_CMD_UNK11:
        // In SDL's init sequence; it doesn't read their replies.
        return header(r, cmd);
    default:
        p->unknown = true;
        return header(r, cmd);
    }
}

bool ns2pro_parse_rumble(const uint8_t *buf, uint16_t len, uint8_t left[S2_RUMBLE_BLOCK_LEN],
                         uint8_t right[S2_RUMBLE_BLOCK_LEN]) {
    if (len < 1 + 2 * S2_RUMBLE_BLOCK_LEN || buf[0] != NS2PRO_OUT_RUMBLE) return false;
    memcpy(left, buf + 1, S2_RUMBLE_BLOCK_LEN);
    memcpy(right, buf + 1 + S2_RUMBLE_BLOCK_LEN, S2_RUMBLE_BLOCK_LEN);
    return true;
}

// ---------------------------------------------------------------------------
// AES-128 encryption (FIPS-197), small and slow: one block per pairing.
// ---------------------------------------------------------------------------
static uint8_t xtime(uint8_t x) {
    return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1B : 0x00));
}

static uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        a = xtime(a);
        b >>= 1;
    }
    return r;
}

static uint8_t sbox(uint8_t x) {
    // Multiplicative inverse, then the affine transform.
    uint8_t inv = 0;
    if (x) {
        inv = 1;
        // x^254
        uint8_t p = x;
        for (int e = 254; e; e >>= 1) {
            if (e & 1) inv = gmul(inv, p);
            p = gmul(p, p);
        }
    }
    uint8_t s = inv;
    for (int i = 1; i < 5; i++) s ^= (uint8_t)((inv << i) | (inv >> (8 - i)));
    return (uint8_t)(s ^ 0x63);
}

void ns2pro_aes128_encrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
    uint8_t rk[176];
    memcpy(rk, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4] = {rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1]};
        if (i % 16 == 0) {
            uint8_t t0 = t[0];
            t[0] = (uint8_t)(sbox(t[1]) ^ rcon);
            t[1] = sbox(t[2]);
            t[2] = sbox(t[3]);
            t[3] = sbox(t0);
            rcon = xtime(rcon);
        }
        for (int j = 0; j < 4; j++) rk[i + j] = (uint8_t)(rk[i - 16 + j] ^ t[j]);
    }
    uint8_t s[16];
    for (int i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ rk[i]);
    for (int round = 1; round <= 10; round++) {
        uint8_t t[16];
        // SubBytes + ShiftRows (column-major state)
        for (int c = 0; c < 4; c++)
            for (int r = 0; r < 4; r++) t[c * 4 + r] = sbox(s[((c + r) % 4) * 4 + r]);
        if (round != 10) {
            for (int c = 0; c < 4; c++) {
                uint8_t *a = t + c * 4;
                uint8_t a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3];
                a[0] = (uint8_t)(xtime(a0) ^ (xtime(a1) ^ a1) ^ a2 ^ a3);
                a[1] = (uint8_t)(a0 ^ xtime(a1) ^ (xtime(a2) ^ a2) ^ a3);
                a[2] = (uint8_t)(a0 ^ a1 ^ xtime(a2) ^ (xtime(a3) ^ a3));
                a[3] = (uint8_t)((xtime(a0) ^ a0) ^ a1 ^ a2 ^ xtime(a3));
            }
        }
        for (int i = 0; i < 16; i++) s[i] = (uint8_t)(t[i] ^ rk[round * 16 + i]);
    }
    memcpy(out, s, 16);
}

// ---------------------------------------------------------------------------
// Runtime
// ---------------------------------------------------------------------------
#ifndef S2P_NS2PRO_HOST_TEST
static ns2pro_state_t s_state;
static ns2pro_proto_t s_proto;
static ns2pro_motion_t s_motion;
static procon_status_t s_status;
static bool s_was_mounted;
static uint32_t s_next_report;
static uint32_t s_counter;
static uint8_t s_counter8;

#define REPLY_QUEUE 4
static uint8_t s_replies[REPLY_QUEUE][NS2PRO_REPLY_MAX];
static uint16_t s_reply_len[REPLY_QUEUE];
static uint8_t s_reply_head, s_reply_count;

static uint8_t power_info(const s2_input_t *in) {
    s2_link_info_t info;
    s2_link_get_info(&info);
    if (info.pid == S2_PID_PRO2 && info.power_level >= 0) return info.power_info;
    uint8_t level = (uint8_t)(battery_percent() * 9u / 100u);
    return (uint8_t)((level << 2) | (in && in->charge_state ? 0x01 : 0) | (battery_charging() ? 0x02 : 0));
}

void ns2pro_init(void) {
    memset(&s_state, 0, sizeof s_state);
    s_state.stick_l[0] = s_state.stick_l[1] = s_state.stick_r[0] = s_state.stick_r[1] = S1_STICK_CENTER;
    s_state.battery_mv = 4000;
    ns2pro_proto_reset(&s_proto);
    ns2pro_motion_reset(&s_motion);
    memset(&s_status, 0, sizeof s_status);
}

void ns2pro_set_input(const s2_input_t *in, const mapping_ctx_t *ctx, uint32_t gp, bool connected) {
    ns2pro_state_t st;
    memset(&st, 0, sizeof st);
    st.stick_l[0] = st.stick_l[1] = st.stick_r[0] = st.stick_r[1] = S1_STICK_CENTER;
    st.battery_mv = s_state.battery_mv;
    st.charge_state = s_state.charge_state;
    st.power_info = s_state.power_info;
    if (in && connected) {
        st.buttons = ns2pro_buttons_from_gp(gp) | (in->buttons & S2_BTN_HEADSET);
        procon_input_t tmp;
        mapping_apply(&g_settings, ctx, in, &tmp);
        memcpy(st.stick_l, tmp.stick_l, sizeof st.stick_l);
        memcpy(st.stick_r, tmp.stick_r, sizeof st.stick_r);
        mapping_imu_sdl(&g_settings, ctx, in, st.accel_g, st.gyro_dps);
        st.motion = true;
        st.battery_mv = in->battery_mv;
        st.charge_state = in->charge_state;
        st.power_info = power_info(in);
    }
    s_state = st;
}

static void queue_reply(const uint8_t *r, uint16_t n) {
    if (!n) return;
    if (s_reply_count == REPLY_QUEUE) {
        LOG("ns2pro: reply queue full, dropped %02x/%02x", r[0], r[3]);
        return;
    }
    uint8_t i = (uint8_t)((s_reply_head + s_reply_count) % REPLY_QUEUE);
    memcpy(s_replies[i], r, n);
    s_reply_len[i] = n;
    s_reply_count++;
}

static void log_command(const char *what, const uint8_t *buf, uint16_t len) {
    char hex[3 * 24 + 1];
    size_t o = 0;
    for (uint16_t i = 0; i < len && i < 24; i++) o += (size_t)snprintf(hex + o, sizeof hex - o, "%02x ", buf[i]);
    hex[o ? o - 1 : 0] = 0;
    LOG("ns2pro: %s (%u bytes): %s", what, len, hex);
}

void ns2pro_on_command(const uint8_t *buf, uint16_t len) {
    uint8_t r[NS2PRO_REPLY_MAX];
    uint8_t before_report = s_proto.report_id, before_features = s_proto.features;
    bool before_on = s_proto.reports_on;
    uint16_t n = ns2pro_handle_command(&s_proto, buf, len, usb_mode_serial(), r);
    s_status.subcommands++;
    // Commands the emulation doesn't know: what a host (a Switch 2 console,
    // say) asks for that it doesn't answer properly yet.
    if (s_proto.unknown) log_command("unknown command", buf, len);
    if (s_proto.leds_set) {
        s_status.player_lights = s_proto.leds;
        procon_hook_player_lights(s_proto.leds);
    }
    if (s_proto.sample_set) s2_link_play_sample(s_proto.sample);
    if (s_proto.report_id != before_report) LOG("ns2pro: host picked report 0x%02x", s_proto.report_id);
    if (s_proto.features != before_features) LOG("ns2pro: features %02x", s_proto.features);
    if (s_proto.reports_on != before_on) {
        LOG("ns2pro: input reports %s", s_proto.reports_on ? "on" : "off");
        ns2pro_motion_reset(&s_motion);
    }
    if (len >= 4 && buf[0] == S2_CMD_PAIR) LOG("ns2pro: pairing step %02x", buf[3]);
    queue_reply(r, n);
}

void ns2pro_on_output(const uint8_t *buf, uint16_t len, bool via_control, uint8_t control_report_id) {
    uint8_t tmp[64];
    if (via_control && control_report_id && (len == 0 || buf[0] != control_report_id)) {
        if (len > sizeof tmp - 1) len = sizeof tmp - 1;
        tmp[0] = control_report_id;
        memcpy(tmp + 1, buf, len);
        buf = tmp;
        len = (uint16_t)(len + 1);
    }
    uint8_t l[S2_RUMBLE_BLOCK_LEN], r[S2_RUMBLE_BLOCK_LEN];
    if (!ns2pro_parse_rumble(buf, len, l, r)) {
        if (len) log_command("unknown output report", buf, len);
        return;
    }
    s2_link_rumble_native(l, r);
    s_status.rumble_frames++;
}

void ns2pro_task(void) {
    bool mounted = usb_hid_mounted();
    if (mounted != s_was_mounted) {
        s_was_mounted = mounted;
        ns2pro_proto_reset(&s_proto);
        ns2pro_motion_reset(&s_motion);
        s_reply_count = 0;
        s_counter = 0;
        LOG("ns2pro: USB %s", mounted ? "mounted" : "unmounted");
    }
    if (!mounted) return;
    if (s_reply_count && usb_ns2_cmd_ready()) {
        if (usb_ns2_cmd_send(s_replies[s_reply_head], s_reply_len[s_reply_head])) {
            s_reply_head = (uint8_t)((s_reply_head + 1) % REPLY_QUEUE);
            s_reply_count--;
        }
    }
    if (!s_proto.reports_on || !usb_hid_ready() || !platform_time_reached(s_next_report)) return;
    uint8_t interval = g_settings.usb_report_interval_ms ? g_settings.usb_report_interval_ms : 4;
    s_next_report = platform_deadline_ms(interval);
    bool imu = (s_proto.features & S2_FEATURE_IMU) != 0;
    uint32_t us = platform_millis() * 1000u;
    uint8_t rep[NS2PRO_REPORT_LEN];
    if (s_proto.report_id == NS2PRO_REPORT_05) {
        ns2pro_build_report05(&s_state, ++s_counter, imu ? (us | 1u) : 0, rep);
    } else {
        uint8_t block[31];
        bool have = imu && ns2pro_motion_block(&s_motion, &s_state, us, block);
        ns2pro_build_report09(&s_state, s_counter8++, (s_proto.features & S2_FEATURE_RUMBLE) != 0,
                              have ? block : NULL, rep);
    }
    if (usb_hid_send(rep[0], rep + 1, NS2PRO_REPORT_LEN - 1)) s_status.reports_sent++;
}

void ns2pro_get_status(procon_status_t *out) {
    *out = s_status;
    out->usb_mounted = usb_hid_mounted();
    out->handshake_done = s_proto.reports_on;
    out->report_mode = s_proto.report_id;
    out->imu_enabled = (s_proto.features & S2_FEATURE_IMU) != 0;
    out->vibration_enabled = (s_proto.features & S2_FEATURE_RUMBLE) != 0;
}
#endif
