// Exercise the real settings serializer and validators without board hardware.
#include <assert.h>
#include <limits.h>
#include "../core/src/web_api.c"

static bool has_features;
ctrl_type_t s2_link_ctrl_type(void) { return CTRL_PRO; }
bool platform_has_sync_button(void) { return has_features; }
bool platform_has_headset_audio(void) { return has_features; }
bool mic_test_supported(void) { return has_features; }
void platform_unique_id(uint8_t out[PLATFORM_UNIQUE_ID_LEN]) {
    memset(out, 1, PLATFORM_UNIQUE_ID_LEN);
}

static uint64_t reply_hash(const http_response_t *r) {
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < r->body_len; i++) {
        h ^= r->body[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

static void normal_replies(void) {
    settings_defaults(&g_settings);
    http_response_t r = {0};
    api_settings_get(&r);
    assert(r.status == 200 && r.body_owned);
    // Captured from the original serializer before adding overflow checks.
    assert(r.body_len == 20356);
    assert(reply_hash(&r) == UINT64_C(10924678834151074930));
    free((void *)r.body);
    has_features = true;
    for (int t = 0; t < CTRL_TYPE_COUNT; t++) {
        for (int i = 0; i < PROFILE_MAX; i++) {
            profile_t *p = &g_settings.prof[t].p[i];
            settings_default_profile_for((ctrl_type_t)t, USB_MODE_SINPUT, p);
            memcpy(p->name, "A\"B\\C\nD\tE", 10);
        }
    }
    strcpy(g_settings.wifi_ssid, "SSID\"\\\n\t");
    settings_sanitize(&g_settings);
    memset(&r, 0, sizeof r);
    api_settings_get(&r);
    assert(r.status == 200 && r.body_owned);
    assert(r.body_len == 22979);
    assert(reply_hash(&r) == UINT64_C(16229568940981683980));
    free((void *)r.body);
}

// Maximize each independently serialized field, then run the real sanitizer.
// All 40 profiles are used; each map entry is a two-digit valid output.
// Non-Joy-Con mouse fields and unavailable combo bits are cleared by sanitize.
// The API accepts 0..255 for several top-level byte fields without normalizing
// them to bool, so those must be counted as three digits, too.
static void largest_settings(char name_byte, char ssid_byte) {
    has_features = false;  // JSON false is one byte longer than true
    settings_defaults(&g_settings);
    settings_t *s = &g_settings;
    for (int t = 0; t < CTRL_TYPE_COUNT; t++) {
        ctrl_profiles_t *c = &s->prof[t];
        c->active = PROFILE_MAX - 1;
        for (int i = 0; i < PROFILE_MAX; i++) {
            profile_t *p = &c->p[i];
            settings_default_profile_for((ctrl_type_t)t, USB_MODE_SINPUT, p);
            memset(p->name, name_byte, sizeof p->name - 1);
            p->name[sizeof p->name - 1] = 0;
            memset(p->map, GP_COUNT - 1, sizeof p->map);
            p->stick_deadzone_pct = p->stick_deadzone_right_pct = 40;
            p->stick_outer_pct = 100;
            p->swap_sticks = p->rumble_enabled = p->sinput_xbox_labels = 1;
            p->trigger_threshold = 255;
            p->rumble_strength_pct = p->impulse_strength = 200;
            p->rumble_style = 3;
            p->rumble_frequency = p->impulse_frequency = 10;
            p->impulse_flags = 3;
            p->joycon_gyro_side = JOYCON_GYRO_LEFT;
            p->mouse_src = p->gyro_mouse = 1;
            p->mouse_speed_pct = p->gyro_mouse_speed_pct = 250;
            p->mouse_flags = MOUSE_FLAGS_ALL;
            p->gyro_mouse_flags = GYRO_MOUSE_FLAGS_ALL;
            settings_combo_set(p->gyro_mouse_toggle, mapping_type_inputs((ctrl_type_t)t));
            settings_combo_set(p->gyro_mouse_recenter, mapping_type_inputs((ctrl_type_t)t));
        }
    }
    s->last_ctrl = CTRL_TYPE_COUNT - 1;
    s->joycon_single = s->decky_options = s->headset_low_latency = 1;
    s->gyro_enabled = s->led_follow_host = s->usb_remote_wakeup = 255;
    s->hotkey_enabled = s->wifi_autostart = 255;
    s->gyro_range = GYRO_RANGE_14_3;
    s->gyro_scale_pct = s->accel_scale_pct = 400;
    for (int i = 0; i < 3; i++) s->gyro_bias[i] = INT16_MIN;
    s->rumble_freq_mode = RUMBLE_FREQ_FIXED;
    s->rumble_freq_slope = 255;
    s->usb_report_interval_ms = 16;
    s->wifi_channel = 11;
    memset(s->wifi_ssid, ssid_byte, sizeof s->wifi_ssid - 1);
    s->wifi_ssid[sizeof s->wifi_ssid - 1] = 0;
    s->wifi_pass[0] = 0;  // only the presence boolean is serialized: false
    s->ble_tx_power = 3;
    s->idle_minutes = 240;
    settings_sanitize(s);
    settings_t sanitized = *s;
    settings_sanitize(s);
    assert(memcmp(s, &sanitized, sizeof *s) == 0);
}

static void writer_boundaries(void) {
    char buf[8];
    // Raw bytes need no terminator, but printf needs its extra NUL byte.
    jbuf_t j = {.buf = buf, .cap = sizeof buf};
    jb_raw(&j, "12345678", 8);
    assert(!j.failed && j.len == 8 && !memcmp(buf, "12345678", 8));
    jb_raw(&j, "9", 1);
    assert(j.failed && j.len == 8);
    j = (jbuf_t){.buf = buf, .cap = sizeof buf};
    jb_printf(&j, "%s", "1234567");
    assert(!j.failed && j.len == 7);
    jb_printf(&j, "%s", "8");
    assert(j.failed && j.len == 7);
    jb_raw(&j, "9", 1);
    assert(j.len == 7);
    j = (jbuf_t){.buf = buf, .cap = sizeof buf};
    jb_printf(&j, "%s", "12345678");
    assert(j.failed && j.len == 0);
    // Every non-NUL control byte uses six bytes; quote and backslash use two.
    for (int c = 1; c < 32; c++) {
        char str[] = {(char)c, 0};
        j = (jbuf_t){.buf = buf, .cap = sizeof buf};
        jb_str(&j, str);
        assert(!j.failed && j.len == 8);
        assert(buf[0] == '"' && buf[1] == '\\' && buf[2] == 'u' && buf[7] == '"');
    }
    j = (jbuf_t){.buf = buf, .cap = sizeof buf};
    jb_str(&j, "\"\\");
    assert(!j.failed && j.len == 6 && !memcmp(buf, "\"\\\"\\\\\"", 6));
}

int main(int argc, char **argv) {
    bool dump = argc == 2 && !strcmp(argv[1], "--json");
    normal_replies();
    writer_boundaries();
    largest_settings('A', 'S');
    jbuf_t plain;
    assert(jb_init(&plain, 65536));
    build_settings_json(&plain);
    assert(!plain.failed);
    size_t plain_len = plain.len;
    assert(plain_len == 23855);
    http_response_t r = {0};
    api_settings_get(&r);
    assert(r.status == 200 && r.body_owned && r.body_len == plain.len);
    assert(!memcmp(r.body, plain.buf, plain.len));
    free((void *)r.body);
    free(plain.buf);

    largest_settings('\1', '\1');
    jbuf_t full;
    assert(jb_init(&full, 65536));
    build_settings_json(&full);
    assert(!full.failed);
    // 40 * 19 profile-name bytes + 32 SSID bytes, each expanding 1 -> 6.
    size_t escape_growth = (CTRL_TYPE_COUNT * PROFILE_MAX * (PROFILE_NAME_LEN - 1)
                            + sizeof g_settings.wifi_ssid - 1) * 5;
    assert(full.len == plain_len + escape_growth);
    assert(full.len == 27815);
    // The final formatted fragment needs a terminator beyond the payload.
    jbuf_t exact;
    assert(jb_init(&exact, full.len + 1));
    build_settings_json(&exact);
    assert(!exact.failed && exact.len == full.len);
    assert(!memcmp(exact.buf, full.buf, full.len));
    free(exact.buf);
    assert(jb_init(&exact, full.len));
    build_settings_json(&exact);
    assert(exact.failed);
    r = (http_response_t){.body_owned = true};
    respond_json(&r, &exact);
    assert(r.status == 500 && !r.body_owned);
    r = (http_response_t){0};
    api_settings_get(&r);
    assert(full.len > 24576);
    assert(r.status == 500 && !r.body_owned);
    assert(!strcmp(r.content_type, "text/plain"));
    assert(r.body_len == strlen("JSON response too large"));
    assert(!memcmp(r.body, "JSON response too large", r.body_len));
    if (dump) {
        assert(fwrite(full.buf, 1, full.len, stdout) == full.len);
    } else {
        printf("Settings reply: plain maximum %zu, escaping +%zu, maximum %zu bytes; "
               "buffer 24576, shortfall %zu bytes (+1 printf NUL).\n",
               plain_len, escape_growth, full.len, full.len - 24576);
        puts("Settings reply overflow, escaping, boundaries and normal byte guards: passed");
    }
    free(full.buf);
}
