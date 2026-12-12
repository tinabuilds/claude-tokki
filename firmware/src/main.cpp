#include <Arduino.h>
#include <Wire.h>
#include <lvgl.h>
#include <ArduinoJson.h>
#include <esp_heap_caps.h>

#include "data.h"
#include "ui.h"
#include "ble.h"
#include "splash.h"
#include "usage_rate.h"
#include "idle.h"
#include "idle_cfg.h"
#include "brightness.h"
#include "settings.h"
#include "wifi.h"
#include "tokki.h"
#include "voice.h"

#include "hal/board_caps.h"
#include "hal/display_hal.h"
#include "hal/touch_hal.h"
#include "hal/input_hal.h"
#include "hal/power_hal.h"
#include "hal/imu_hal.h"
#include "hal/sound_hal.h"

// Which input is the Y key and which the N key (from the screen side: Y left,
// N right). Boards can override in their board.h.
#ifndef KEY_YES_BTN
#define KEY_YES_BTN INPUT_BTN_PRIMARY
#endif
#ifndef KEY_NO_BTN
#define KEY_NO_BTN  INPUT_BTN_SECONDARY
#endif

static UsageData usage = {};

// ---- LVGL draw buffers (partial render mode) ----
// PSRAM-equipped boards (S3) can comfortably hold larger strips. PSRAM-free
// boards (e.g. ESP32-C6) allocate from internal SRAM, so we shrink the strip
// — 480×20 RGB565 = 19 KB × 2 buffers = 38 KB, fits beside everything else.
#ifdef BOARD_HAS_PSRAM
#define BUF_LINES 40
#define LV_BUF_CAPS (MALLOC_CAP_SPIRAM)
#else
#define BUF_LINES 20
#define LV_BUF_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#endif
static uint16_t* buf1 = nullptr;
static uint16_t* buf2 = nullptr;

static uint32_t my_tick(void) { return millis(); }

static void my_flush_cb(lv_display_t* disp, const lv_area_t* area, uint8_t* px_map) {
    int32_t w = area->x2 - area->x1 + 1;
    int32_t h = area->y2 - area->y1 + 1;
    display_hal_draw_bitmap(area->x1, area->y1, w, h, (uint16_t*)px_map);
    lv_display_flush_ready(disp);
}

static void rounder_cb(lv_event_t* e) {
    lv_area_t* area = (lv_area_t*)lv_event_get_param(e);
    display_hal_round_area(&area->x1, &area->y1, &area->x2, &area->y2);
}

// Touch policy is driven by IDLE_WAKE_ON_TOUCH:
//   true  → a press edge while asleep wakes the device and the first touch is
//           swallowed (mirrors the button wake-consumption); a press while
//           awake counts as activity.
//   false → touch never counts as activity and is fully swallowed while the
//           panel is dark, so pets/sleeves can't wake it overnight and LVGL
//           can't quietly toggle splash<->usage on a black panel.
static void my_touch_cb(lv_indev_t* indev, lv_indev_data_t* data) {
    uint16_t x, y;
    bool pressed;
    touch_hal_read(&x, &y, &pressed);
    const bool raw_pressed = pressed;

    if (IDLE_WAKE_ON_TOUCH) {
        static bool touch_was = false;
        static bool touch_wake_swallowed = false;
        if (raw_pressed && !touch_was) {
            // Press edge — consume as wake if asleep.
            if (idle_consume_wake_press()) {
                touch_wake_swallowed = true;
                pressed = false;
            }
        } else if (!raw_pressed && touch_was) {
            // Release edge.
            if (touch_wake_swallowed) {
                touch_wake_swallowed = false;
                pressed = false;
            }
        } else if (raw_pressed && touch_wake_swallowed) {
            // Held finger through wake — keep hiding until release.
            pressed = false;
        }
        touch_was = raw_pressed;
    } else if (idle_is_asleep()) {
        pressed = false;
    }

    if (pressed) {
        data->point.x = x;
        data->point.y = y;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

// Parse a JSON line into UsageData.
static bool parse_json(const char* json, UsageData* out) {
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, json);
    if (err) {
        Serial.printf("JSON parse error: %s\n", err.c_str());
        return false;
    }

    out->session_pct = doc["s"] | 0.0f;
    out->session_reset_mins = doc["sr"] | -1;
    out->weekly_pct = doc["w"] | 0.0f;
    out->weekly_reset_mins = doc["wr"] | -1;
    strlcpy(out->status, doc["st"] | "unknown", sizeof(out->status));
    // as<bool>, not `| false`: daemons send 1, and `|` only accepts a JSON bool.
    out->chime = doc["c"].as<bool>();   // absent (old daemon / chime off) → stay silent
    out->beep = doc["b"].as<bool>();
    strlcpy(out->alert_msg, doc["m"] | "", sizeof(out->alert_msg));
    out->alert_clear = doc["x"].as<bool>();
    const char* acct = doc["acct"] | "pro";
    out->enterprise = (strcmp(acct, "ent") == 0);
    out->time_pct = doc["tp"] | 0;
    out->period_days = doc["pd"] | 30;
    strlcpy(out->reset_date, doc["rd"] | "", sizeof(out->reset_date));
    out->clock_epoch = doc["t"] | 0L;
    out->clock_fmt = doc["tf"] | 24;
    out->fable_pct = doc["wf"] | -1;
    out->credit_used = doc["xc"] | -1;
    out->credit_limit = doc["xl"] | 0;
    out->ok = doc["ok"] | false;
    out->valid = true;
    return true;
}

// Tokki extras (tokki.h): handled here, never touch the usage numbers.
// Returns false when the payload is a plain usage update.
static bool handle_extra(const char* json, bool* ok) {
    if (!strstr(json, "\"k\":")) return false;
    *ok = false;
    JsonDocument doc;
    if (deserializeJson(doc, json)) return true;
    const char* k = doc["k"] | "";
    if (!strcmp(k, "p")) {
        PermCard c = {};
        strlcpy(c.id, doc["id"] | "", sizeof(c.id));
        strlcpy(c.tool, doc["t"] | "", sizeof(c.tool));
        strlcpy(c.detail, doc["d"] | "", sizeof(c.detail));
        strlcpy(c.where, doc["w"] | "", sizeof(c.where));
        c.confined = doc["cf"].as<bool>();
        if (!c.id[0]) return true;
        Serial.printf("perm card %s: %s\n", c.id, c.tool);
        idle_note_activity();
        ui_show_perm(&c);
        if (doc["b"].as<bool>()) sound_hal_play_reset();
    } else if (!strcmp(k, "cfg")) {
        settings_apply_cfg(json);
        ui_apply_settings();   // brightness applies itself; pages and style redraw here
    } else if (!strcmp(k, "pc")) {
        ui_hide_perm(doc["id"] | "");
    } else if (!strcmp(k, "ss")) {
        SessionList list = {};
        for (JsonArray r : doc["r"].as<JsonArray>()) {
            if (list.count >= SESSION_ROWS) break;
            SessionRow& row = list.rows[list.count++];
            strlcpy(row.name, r[0] | "", sizeof(row.name));
            row.state = r[1] | 0;
            row.tokens_k = r[2] | 0;
            row.max_k = r[3] | 200;
        }
        ui_update_sessions(&list);
    } else {
        return true;
    }
    *ok = true;
    return true;
}

// ---- Serial command buffer ----
#define CMD_BUF_SIZE 512   // fits "wifi {json}" config lines
static char cmd_buf[CMD_BUF_SIZE];
static int cmd_pos = 0;

static void send_screenshot() {
#ifndef BOARD_HAS_PSRAM
    // A full RGB565 framebuffer doesn't fit in internal SRAM on PSRAM-free
    // boards (e.g. 480×480×2 = 460 KB). Capture is unsupported there.
    Serial.println("SCREENSHOT_UNSUPPORTED");
    return;
#else
    const uint32_t w = board_caps().width;
    const uint32_t h = board_caps().height;
    const uint32_t row_bytes = w * 2;
    const uint32_t buf_size = row_bytes * h;
    uint8_t* sbuf = (uint8_t*)heap_caps_malloc(buf_size, MALLOC_CAP_SPIRAM);
    if (!sbuf) {
        Serial.println("SCREENSHOT_ERR");
        return;
    }

    lv_draw_buf_t draw_buf;
    lv_draw_buf_init(&draw_buf, w, h, LV_COLOR_FORMAT_RGB565, row_bytes, sbuf, buf_size);

    // Cards and the voice overlay live on the top layer, full-screen and opaque:
    // capture the visible one instead of the page underneath.
    lv_obj_t* target = lv_screen_active();
    lv_obj_t* top = lv_layer_top();
    for (uint32_t i = 0; i < lv_obj_get_child_count(top); i++) {
        lv_obj_t* c = lv_obj_get_child(top, i);
        if (!lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) target = c;
    }
    lv_result_t res = lv_snapshot_take_to_draw_buf(target, LV_COLOR_FORMAT_RGB565, &draw_buf);
    if (res != LV_RESULT_OK) {
        heap_caps_free(sbuf);
        Serial.println("SCREENSHOT_ERR");
        return;
    }

    Serial.printf("SCREENSHOT_START %lu %lu %lu\n",
        (unsigned long)w, (unsigned long)h, (unsigned long)buf_size);
    Serial.flush();
    Serial.write(sbuf, buf_size);
    Serial.flush();
    Serial.println();
    Serial.println("SCREENSHOT_END");
    heap_caps_free(sbuf);
#endif
}

static void check_serial_cmd() {
    while (Serial.available()) {
        char c = Serial.read();
        if (c == '\n' || c == '\r') {
            cmd_buf[cmd_pos] = '\0';
            if (strcmp(cmd_buf, "screenshot") == 0) send_screenshot();
            else if (strcmp(cmd_buf, "buzz") == 0)  sound_hal_play_reset();
            else if (strcmp(cmd_buf, "mictest") == 0) voice_mictest();
#ifndef BOARD_SIM
            else if (strcmp(cmd_buf, "heap") == 0)
                Serial.printf("heap: internal free %u largest %u | psram free %u\n",
                              (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                              (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                              (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
#endif
            else if (strncmp(cmd_buf, "wifi ", 5) == 0) {
                if (!wifi_config_cmd(cmd_buf + 5)) Serial.println("wifi: bad config");
            }
            else if (strncmp(cmd_buf, "page ", 5) == 0)      // test: page 0 Clawd / 1 usage / 2 sessions
                ui_show_screen((screen_t)atoi(cmd_buf + 5));
            else if (strcmp(cmd_buf, "wifi") == 0)
                Serial.printf("wifi: %s\n", wifi_connected() ? "connected" : "not connected");
            else if (strncmp(cmd_buf, "inject ", 7) == 0) {   // test: feed a payload as if over BLE
                bool ok;
                if (!handle_extra(cmd_buf + 7, &ok)) Serial.println("inject: only k-payloads");
            }
            cmd_pos = 0;
        } else if (cmd_pos < CMD_BUF_SIZE - 1) {
            cmd_buf[cmd_pos++] = c;
        }
    }
}

// Each board provides this. Must bring up the shared I2C bus (Wire.begin
// with the board's SDA/SCL pins) and any board-private hardware that has
// to settle before display/touch (e.g. an IO expander gating the LCD
// reset line). Called exactly once at the start of setup().
extern "C" void board_init(void);

void setup() {
    Serial.begin(115200);
    delay(300);
    Serial.println("{\"ready\":true}");

    board_init();

    display_hal_init();
    display_hal_begin();
    idle_init();        // takes over panel brightness and starts the idle timer
    settings_init();    // style / pages / Fable strip from NVS, before the UI is built
    brightness_init();  // load the user's saved brightness level and apply via idle

    power_hal_init();
    imu_hal_init();
    // Touch before sound: attachInterrupt registers its ISR through the tiny
    // ipc1 task, and once the speaker's I2S interrupts are running one can land
    // on that stack and overflow it (boot loop, "Stack canary watchpoint (ipc1)").
    touch_hal_init();
    sound_hal_init();

    // ---- LVGL ----
    const int W = board_caps().width;
    const int H = board_caps().height;

    lv_init();
    lv_tick_set_cb(my_tick);

    buf1 = (uint16_t*)heap_caps_malloc(W * BUF_LINES * 2, LV_BUF_CAPS);
    buf2 = (uint16_t*)heap_caps_malloc(W * BUF_LINES * 2, LV_BUF_CAPS);

    lv_display_t* disp = lv_display_create(W, H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(disp, my_flush_cb);
    lv_display_set_buffers(disp, buf1, buf2, W * BUF_LINES * 2,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_add_event_cb(disp, rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);

    lv_indev_t* indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, my_touch_cb);

    ble_init();
    input_hal_init();
    wifi_init();
    voice_init();

    ui_init();
    ui_update_ble_status(ble_get_state(), ble_get_device_name(), ble_get_mac_address());
    ui_update_battery(power_hal_battery_pct(), power_hal_is_charging(), power_hal_is_vbus_in());
    ui_show_screen(SCREEN_USAGE);   // usage is home
#ifdef BOARD_SIM
    if (getenv("SIM_START_USAGE")) ui_show_screen(SCREEN_USAGE);   // headless shots of the usage view
    if (getenv("SIM_START_SESSIONS")) ui_show_screen(SCREEN_SESSIONS);
    if (getenv("SIM_START_CLAWD")) ui_show_screen(SCREEN_SPLASH);
    if (getenv("SIM_VOICE")) ui_voice_state((voice_view_t)atoi(getenv("SIM_VOICE")));   // 1-3
#endif

    Serial.printf("Dashboard ready (%s, %dx%d), waiting for data on BLE...\n",
        board_caps().name, W, H);
}

static ble_state_t last_ble_state = BLE_STATE_INIT;

// Hold-to-pair gesture: hold the PWR button ~3s, then RELEASE → clear all BLE
// bonds and re-advertise. Clearing on *release* (not while held) is deliberate:
// holding to power the device OFF (AXP hardware shutdown at 8s) must not wipe
// the bond — a power-off hold never releases before shutdown. To stop a
// "chicken-out" release just before 8s from pairing, the gesture disarms at 6s.
//
//   ~1.5s long-press edge → PENDING
//   3.0s (+1500)          → ARMED   (release from here clears bonds)
//   6.0s (+4500)          → DISARMED (no clear; AXP powers off at 8s)
#define PAIR_ARM_AFTER_LONG_MS    1500   // 3.0s total
#define PAIR_DISARM_AFTER_LONG_MS 4500   // 6.0s total
enum pair_state_t { PAIR_IDLE, PAIR_PENDING, PAIR_ARMED };
static pair_state_t pair_state        = PAIR_IDLE;
static uint32_t     pair_long_seen_ms = 0;

static void pair_tick(void) {
    if (pair_state == PAIR_IDLE && power_hal_pwr_long_pressed()) {
        // The middle key is also the Hi Claude mic key, and holding a mic key to
        // talk is natural: that hold used to wipe the bond (Mac lost the board,
        // screen said "To pair"). While a host is connected there is nothing to
        // re-pair, so a hold is just a mic press and the bond stays. The gesture
        // still pairs whenever the board is not connected.
        if (ble_get_state() == BLE_STATE_CONNECTED) {
            Serial.println("PWR long-press while connected: mic key, bond kept");
            idle_note_activity();
            if (!voice_toggle() && wifi_connected()) ui_voice_hint();   // no Wi-Fi (buyer boards): the press just wakes the screen
            return;
        }
        pair_state = PAIR_PENDING;
        pair_long_seen_ms = millis();
        (void)power_hal_pwr_released();  // drain any stale release edge
        Serial.println("PWR long-press: hold to ~3s then release to pair");
        return;
    }
    if (pair_state == PAIR_IDLE) return;

    if (power_hal_pwr_released()) {
        if (pair_state == PAIR_ARMED) {
            Serial.println("Pair: released in window — clearing bonds, advertising");
            ble_clear_bonds();
        } else {
            Serial.println("Pair: released too early — cancelled");
        }
        pair_state = PAIR_IDLE;
        return;
    }

    uint32_t held = millis() - pair_long_seen_ms;
    if (pair_state == PAIR_PENDING && held >= PAIR_ARM_AFTER_LONG_MS) {
        pair_state = PAIR_ARMED;
        Serial.println("Pair: armed — release to pair");
    } else if (pair_state == PAIR_ARMED && held >= PAIR_DISARM_AFTER_LONG_MS) {
        pair_state = PAIR_IDLE;  // power-off territory; don't pair
        Serial.println("Pair: disarmed (holding toward power-off)");
    }
}

void loop() {
    idle_tick();
    lv_timer_handler();
    ui_tick_anim();
    ble_tick();
    power_hal_tick();
    imu_hal_tick();
    sound_hal_tick();
    splash_tick();
    splash_mascot_tick();
    // Rotation transition (blank + ramp) would fight the idle fade — skip
    // ticks while the panel is dark. A rotation that happens during sleep
    // is detected by the next tick after wake and ramped in then.
    if (!idle_is_asleep()) display_hal_tick();

    // ---- Physical buttons ----
    // Looking at the screen, the stand's key caps read Y / mic / N, left to right:
    //   YES key  → allow the permission card on screen
    //   PWR      → tap: Hi Claude talk / stop (hold ~3s + release: pairing mode)
    //   NO key   → deny the card, or dismiss a "Claude is waiting" card
    // With no card up the side keys only wake the screen. Which GPIO sits where
    // was checked on the board (serial log "key: ..."), see board.h.
    {
        struct Key { InputButton btn; bool yes; bool was; uint32_t edge_ms; };
        static Key keys[2] = { { KEY_YES_BTN, true, false, 0 }, { KEY_NO_BTN, false, false, 0 } };
        for (Key& k : keys) {
            if (k.btn == INPUT_BTN_SECONDARY && board_caps().button_count < 2) continue;
            bool now = input_hal_is_held(k.btn);
            if (now == k.was || millis() - k.edge_ms < 60) continue;   // 60 ms debounce
            k.was = now;
            k.edge_ms = millis();
            if (!now) continue;                        // act on the press edge
            Serial.printf("key: %s (input %d)\n", k.yes ? "YES" : "NO", (int)k.btn);
            const char* id = ui_perm_id();
            if (id) {
                idle_note_activity();
                if (k.yes && ui_perm_confined()) continue;   // that session ignores hook grants
                ble_send_answer(id, k.yes);
                ui_perm_answered(k.yes);
            } else if (ui_alert_active()) {
                idle_note_activity();
                ui_hide_alert();
            } else {
                (void)idle_consume_wake_press();       // wake only
            }
        }

        if (power_hal_pwr_pressed()) {
            Serial.println("key: PWR");
            idle_note_activity();
            if (!voice_toggle() && wifi_connected()) ui_voice_hint();   // no Wi-Fi (buyer boards): the press just wakes the screen
        }

        pair_tick();
    }

    ble_state_t bs = ble_get_state();
    if (bs != last_ble_state) {
        last_ble_state = bs;
        ui_update_ble_status(bs, ble_get_device_name(), ble_get_mac_address());
    }

    static int  last_pct      = -2;
    static bool last_charging = false;
    static bool last_vbus     = false;
    int  pct      = power_hal_battery_pct();
    bool charging = power_hal_is_charging();
    bool vbus     = power_hal_is_vbus_in();
    if (pct != last_pct || charging != last_charging || vbus != last_vbus) {
        if (pct != last_pct) ble_set_battery_level(pct);
        last_pct = pct;
        last_charging = charging;
        last_vbus = vbus;
        ui_update_battery(pct, charging, vbus);
    }

    check_serial_cmd();

    // Hi Claude: mirror the Mac's conversation state; keep the panel awake through it.
    {
        voice_view_t vv;
        if (voice_poll(&vv)) ui_voice_state(vv);
        if (vv != VOICE_HIDDEN) idle_note_activity();
    }

    // A permission card keeps the panel lit while it waits for a key.
    if (ui_perm_id()) idle_note_activity();

    if (ble_has_data()) {
        const char* raw = ble_get_data();
        bool extra_ok;
        if (handle_extra(raw, &extra_ok)) {
            if (extra_ok) ble_send_ack(); else ble_send_nack();
        } else if (parse_json(raw, &usage)) {
            int g_before = usage_rate_group();
            bool session_reset = usage_rate_sample(usage.session_pct);
            int g_after = usage_rate_group();
            // 5-hour session limit refilled → chime so the user knows they can
            // use Claude again (no-op on boards without a buzzer). Gated on the
            // daemon's opt-in `chime` config; the `buzz` serial cmd ignores it.
            if (session_reset && usage.chime) {
                Serial.println("session reset detected — chime");
                sound_hal_play_reset();
            }
            // Claude Code hook fired on the host. Not gated on `chime`: the daemon
            // only sets `b` when that hook ran.
            if (usage.beep) {
                Serial.println("attention — chime");
                sound_hal_play_reset();
            }
            if (usage.alert_msg[0]) {
                Serial.println("attention — mascot");
                idle_note_activity();
                ui_show_alert(usage.alert_msg);
            }
            if (usage.alert_clear) ui_hide_alert();
            if (g_after != g_before) {
                Serial.printf("usage rate: group %d -> %d (s=%.2f%%)\n",
                    g_before, g_after, usage.session_pct);
                if (splash_is_active()) splash_pick_for_current_rate();
            }
            ui_update(&usage);
            ble_send_ack();
        } else {
            ble_send_nack();
        }
    }

    delay(5);
}
