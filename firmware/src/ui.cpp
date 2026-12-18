#include "settings.h"
#include "ui.h"
#include "splash.h"
#include <lvgl.h>
#include <time.h>
#include "logo.h"
#include "clawd_still.h"
#include "icons.h"
#include "hal/board_caps.h"

// Custom fonts (scaled for 314 PPI, ~1.9x from original 165 PPI)
LV_FONT_DECLARE(font_tiempos_120);
LV_FONT_DECLARE(font_tiempos_56);
LV_FONT_DECLARE(font_tiempos_34);
LV_FONT_DECLARE(font_styrene_48);
LV_FONT_DECLARE(font_styrene_28);
LV_FONT_DECLARE(font_styrene_24);
LV_FONT_DECLARE(font_styrene_20);
LV_FONT_DECLARE(font_styrene_16);
LV_FONT_DECLARE(font_styrene_14);
LV_FONT_DECLARE(font_styrene_12);
LV_FONT_DECLARE(font_mono_32);
LV_FONT_DECLARE(font_mono_18);

// Layout values computed from the active board's geometry. Populated once
// in ui_init() and treated as const for the rest of the program. Adding a
// new display size means extending compute_layout() with another
// breakpoint — never editing the screen-builder functions below.
struct Layout {
    int16_t scr_w, scr_h;
    int16_t margin;
    int16_t title_y;
    int16_t content_y;
    int16_t content_w;

    // Usage screen
    int16_t usage_panel_h;
    int16_t usage_panel_gap;
    int16_t usage_bar_y;
    int16_t usage_reset_y;
    int16_t bar_h;
    int16_t panel_pad_x, panel_pad_y;
    int16_t pill_pad_x, pill_pad_y;
    const lv_font_t* title_font;     // screen title / clock
    const lv_font_t* pct_font;       // big percentage number
    const lv_font_t* ent_pct_font;   // enterprise spending number
    const lv_font_t* pill_font;      // "Current" / "Weekly" pill
    const lv_font_t* reset_font;     // "Resets in ..." line
    const lv_font_t* pace_font;      // enterprise "Under/On/Over pace" line
    const lv_font_t* anim_font;      // animated status line
    int16_t anim_y;                  // status line offset from bottom
    bool    ring;                    // ring-gauge usage view (480x480 only)
    int16_t ring_cy;                 // ring center y
    int16_t ring_d;                  // outer (weekly) ring diameter
    bool    small_icons;             // 40px logo + 24px battery (vs 80/48) on small screens
    int16_t title_nudge;             // title x-shift balancing the corner logo
    int16_t logo_y;                  // logo top edge
    int16_t batt_y;                  // battery icon top edge
    int16_t batt_w;                  // battery icon width, for position math

    // Pairing hint / idle screen
    int16_t pair_y1, pair_y2, pair_y3;
    int16_t idle_px;                 // sleeping-creature size on the idle screen

    // Bluetooth screen
    int16_t bt_info_panel_h;
    int16_t bt_reset_zone_h;
    const lv_font_t* bt_title_font;
    const lv_font_t* bt_status_font;
    const lv_font_t* bt_device_font;
    const lv_font_t* bt_credit_1_font;
    const lv_font_t* bt_credit_2_font;
};
static Layout L = {};

// Pick layout values from the active board's pixel dimensions. The two
// existing boards happen to land on the two breakpoints below; new ports
// inherit the closer one — visually OK, may need a polish pass for
// pixel-perfect alignment but never blocks the port from booting.
static void compute_layout(const BoardCaps& c) {
    L.scr_w = c.width;
    L.scr_h = c.height;
    L.margin = 20;
    L.title_y = 30;

    // Values shared by the two original breakpoints; the small branch below
    // overrides them wholesale.
    L.bar_h = 24;
    L.panel_pad_x = 16;
    L.panel_pad_y = 12;
    L.pill_pad_x = 18;
    L.pill_pad_y = 6;
    L.title_font   = &font_tiempos_56;
    L.pct_font     = &font_styrene_48;
    L.ent_pct_font = &font_tiempos_56;
    L.pill_font    = &font_styrene_28;
    L.reset_font   = &font_styrene_28;
    L.pace_font    = &font_styrene_16;
    L.anim_font    = &font_mono_32;
    L.anim_y = -15;
    L.small_icons = false;
    L.title_nudge = 16;
    L.logo_y = L.title_y - 10;
    L.batt_y = L.title_y;
    L.batt_w = ICON_BATTERY_W;
    L.pair_y1 = 40;
    L.pair_y2 = 120;
    L.pair_y3 = 160;
    L.idle_px = 160;
    L.ring = false;

    if (c.height >= 460) {
        // Large layout — tuned for 480x480 (AMOLED-2.16).
        L.content_y = 100;
        L.ring = true;
        L.ring_cy = 236;
        L.ring_d = 380;
        L.usage_panel_h = 150;
        L.usage_panel_gap = 16;
        L.usage_bar_y = 56;
        L.usage_reset_y = 94;
        L.bt_info_panel_h = 160;
        L.bt_reset_zone_h = 110;
        L.bt_title_font    = &font_tiempos_56;
        L.bt_status_font   = &font_styrene_48;
        L.bt_device_font   = &font_styrene_28;
        L.bt_credit_1_font = &font_styrene_24;
        L.bt_credit_2_font = &font_styrene_20;
    } else if (c.height >= 300) {
        // Compact layout — tuned for 368x448 (AMOLED-1.8).
        L.content_y = 85;
        L.usage_panel_h = 130;
        L.usage_panel_gap = 12;
        L.usage_bar_y = 48;
        L.usage_reset_y = 78;
        L.bt_info_panel_h = 140;
        L.bt_reset_zone_h = 90;
        L.bt_title_font    = &font_tiempos_34;
        L.bt_status_font   = &font_styrene_28;
        L.bt_device_font   = &font_styrene_20;
        L.bt_credit_1_font = &font_styrene_16;
        L.bt_credit_2_font = &font_styrene_14;
    } else {
        // Small layout — tuned for 240x240 (LCD-1.54 and similar square TFTs).
        // Everything shrinks: fonts two steps down, panels ~half height, and
        // the corner logo/battery switch to the 40px/24px small assets.
        L.margin = 8;
        L.title_y = 4;
        L.content_y = 44;
        L.usage_panel_h = 74;
        L.usage_panel_gap = 6;
        L.usage_bar_y = 30;
        L.usage_reset_y = 46;
        L.bar_h = 12;
        L.panel_pad_x = 10;
        L.panel_pad_y = 6;
        L.pill_pad_x = 8;
        L.pill_pad_y = 2;
        L.title_font   = &font_tiempos_34;
        L.pct_font     = &font_styrene_24;
        L.ent_pct_font = &font_tiempos_34;
        L.pill_font    = &font_styrene_14;
        L.reset_font   = &font_styrene_14;
        L.pace_font    = &font_styrene_12;
        L.anim_font    = &font_mono_18;
        // Center the status line in the strip below the weekly panel; flush
        // against the bottom edge it reads as unevenly spaced.
        L.anim_y = -10;
        L.small_icons = true;
        L.title_nudge = 8;
        L.logo_y = 2;
        L.batt_y = 10;
        L.batt_w = ICON_BATTERY_SMALL_W;
        L.pair_y1 = 12;
        L.pair_y2 = 56;
        L.pair_y3 = 80;
        L.idle_px = 96;
        L.bt_info_panel_h = 90;
        L.bt_reset_zone_h = 60;
        L.bt_title_font    = &font_tiempos_34;
        L.bt_status_font   = &font_styrene_20;
        L.bt_device_font   = &font_styrene_14;
        L.bt_credit_1_font = &font_styrene_12;
        L.bt_credit_2_font = &font_styrene_12;
    }

    L.content_w = L.scr_w - 2 * L.margin;
}

// Anthropic brand palette — design tokens live in theme.h
#include "theme.h"
#include "wifi.h"
#define COL_BG        THEME_BG
#define COL_PANEL     THEME_PANEL
#define COL_TEXT      THEME_TEXT
#define COL_DIM       THEME_DIM
#define COL_ACCENT    THEME_ACCENT
#define COL_GREEN     THEME_GREEN
#define COL_AMBER     THEME_AMBER
#define COL_RED       THEME_RED
#define COL_BAR_BG    THEME_BAR_BG

// ---- Usage screen widgets (single non-splash view) ----
static lv_obj_t* usage_container;
static lv_obj_t* lbl_title;
// Clock fed by the daemon: base epoch (local wall-clock seconds) + the lv_tick at
// which it landed, so the title ticks forward locally between 60s payloads.
static long     clock_base_epoch = 0;
static uint32_t clock_base_ms = 0;
static int      clock_fmt = 24;   // 12 or 24, set from the daemon payload
static int      clock_last_min = -1;   // last rendered minute; avoids redrawing the title every tick
static lv_obj_t* usage_group;   // the two usage panels — shown when connected
static lv_obj_t* pair_group;    // pairing hint — shown when disconnected
static lv_obj_t* bar_session;
static lv_obj_t* lbl_session_pct;
static lv_obj_t* lbl_session_label;
static lv_obj_t* lbl_session_reset;
static lv_obj_t* bar_weekly;
static lv_obj_t* lbl_weekly_pct;
static lv_obj_t* lbl_weekly_label;
static lv_obj_t* lbl_weekly_reset;
static lv_obj_t* panel_session = nullptr;
static lv_obj_t* panel_weekly = nullptr;
// Enterprise-only widgets inside panel_session
static lv_obj_t* lbl_session_pct_sym = nullptr;  // "%" in smaller font
static lv_obj_t* lbl_spending_desc = nullptr;     // "of your monthly budget"
static lv_obj_t* lbl_spending_status = nullptr;   // "Under pace" / "On pace" / "Over pace"
// Ring-gauge view (L.ring): thick inner arc = 5-hour session, thin outer arc = weekly
static lv_obj_t* ring_group = nullptr;
static lv_obj_t* arc_session;
static lv_obj_t* arc_weekly;
static lv_obj_t* arc_fable = nullptr;   // purple Fable share on the weekly ring
static lv_obj_t* bar_fable = nullptr;   // same on the weekly bar
#define COL_FABLE lv_color_hex(0x9775c7)
static UsageData last_usage;            // re-rendered when the settings change
static bool last_usage_set = false;
static lv_obj_t* lbl_ring_caption;
static lv_obj_t* lbl_ring_pct;
static lv_obj_t* lbl_ring_pct_sym;
static lv_obj_t* lbl_ring_reset;
static lv_obj_t* lbl_ring_week;
static lv_obj_t* arc_credit = nullptr;       // usage credits: thin outermost ring
static lv_obj_t* lbl_ring_credit = nullptr;  // "$36.22 of $40" inside the ring
static lv_obj_t* panel_credit = nullptr;     // usage credits: third, short bar
static lv_obj_t* bar_credit = nullptr;
static lv_obj_t* lbl_credit = nullptr;
// Pace marks: a short tick on each ring at the share of the window gone by
static lv_obj_t* arc_session_pace;
static lv_obj_t* arc_weekly_pace;
// Sessions page
static lv_obj_t* sessions_container = nullptr;
static lv_obj_t* lbl_anim;      // status line: connection state + whimsical idle

// ---- Battery indicator (shared, on top) ----
static lv_obj_t* battery_img;
static lv_obj_t* logo_img;
static lv_image_dsc_t battery_dscs[6];  // empty, low, medium, full, charging, plug-zap (no battery)

// ---- Live-data freshness → which usage sub-view to show ----
// usage panels when data is flowing, an idle "Zzz" screen when the host is
// connected but no usage update landed within DATA_FRESH_MS, the pairing hint
// when BLE is down. Re-evaluated every loop in ui_tick_anim().
static lv_obj_t* idle_group;            // the "Zzz" idle screen
static uint32_t  last_data_ms = 0;      // lv_tick when the last valid usage update landed
static bool      data_received = false; // any valid update since boot
static bool      data_ok = true;        // last payload's ok flag; a {"ok":false} beat = "no fresh data"
static int       view_state = -1;       // -1 unknown / 0 pair / 1 idle / 2 usage
static const uint32_t DATA_FRESH_MS = 90000;  // usage counts as "live" within this window (daemon sends ~60s)

// ---- Shared ----
static lv_image_dsc_t logo_dsc;
static screen_t current_screen = SCREEN_USAGE;
static bool     s_ble_connected = false;   // cached BLE connection state
static uint32_t connected_at_ms = 0;       // when we last entered CONNECTED ("Connected" dwell)

// Animation state
static uint32_t anim_last_ms = 0;
static uint8_t anim_spinner_idx = 0;
static uint8_t anim_phase = 0;
static uint8_t anim_msg_idx = 0;
static uint32_t anim_msg_start = 0;
#define ANIM_MSG_MS     4000

static const char* const spinner_frames[] = {
    "\xC2\xB7", "\xE2\x9C\xBB", "\xE2\x9C\xBD",
    "\xE2\x9C\xB6", "\xE2\x9C\xB3", "\xE2\x9C\xA2",
};
#define SPINNER_COUNT 6
#define SPINNER_PHASES (2 * (SPINNER_COUNT - 1))  // 10: ping-pong 0..5..0

static const uint16_t spinner_ms[SPINNER_COUNT] = {
    260, 130, 130, 130, 130, 260,
};

static const char* const anim_messages[] = {
    "Accomplishing", "Elucidating", "Perusing",
    "Actioning", "Enchanting", "Philosophising",
    "Actualizing", "Envisioning", "Pondering",
    "Baking", "Finagling", "Pontificating",
    "Booping", "Flibbertigibbeting", "Processing",
    "Brewing", "Forging", "Puttering",
    "Calculating", "Forming", "Puzzling",
    "Cerebrating", "Frolicking", "Reticulating",
    "Channelling", "Generating", "Ruminating",
    "Churning", "Germinating", "Scheming",
    "Clauding", "Hatching", "Schlepping",
    "Coalescing", "Herding", "Shimmying",
    "Cogitating", "Honking", "Shucking",
    "Combobulating", "Hustling", "Simmering",
    "Computing", "Ideating", "Smooshing",
    "Concocting", "Imagining", "Spelunking",
    "Conjuring", "Incubating", "Spinning",
    "Considering", "Inferring", "Stewing",
    "Contemplating", "Jiving", "Sussing",
    "Cooking", "Manifesting", "Synthesizing",
    "Crafting", "Marinating", "Thinking",
    "Creating", "Meandering", "Tinkering",
    "Crunching", "Moseying", "Transmuting",
    "Deciphering", "Mulling", "Unfurling",
    "Deliberating", "Mustering", "Unravelling",
    "Determining", "Musing", "Vibing",
    "Discombobulating", "Noodling", "Wandering",
    "Divining", "Percolating", "Whirring",
    "Doing", "Wibbling",
    "Effecting", "Wizarding",
    "Working", "Wrangling",
};
#define ANIM_MSG_COUNT (sizeof(anim_messages) / sizeof(anim_messages[0]))

static lv_color_t pct_color(float pct) {
    if (pct >= 80.0f) return COL_RED;
    if (pct >= 50.0f) return COL_AMBER;
    return COL_GREEN;
}

static void format_reset_time(int mins, char* buf, size_t len) {
    if (mins < 0) {
        snprintf(buf, len, "---");
    } else if (mins < 60) {
        snprintf(buf, len, "Resets in %dm", mins);
    } else if (mins < 1440) {
        snprintf(buf, len, "Resets in %dh %dm", mins / 60, mins % 60);
    } else {
        snprintf(buf, len, "Resets in %dd %dh", mins / 1440, (mins % 1440) / 60);
    }
}

// Forward decls — callbacks defined near ui_show_screen below
static void global_click_cb(lv_event_t* e);
static void gesture_cb(lv_event_t* e);
static void pulse_cb(void* obj, int32_t v);

static lv_obj_t* make_panel(lv_obj_t* parent, int x, int y, int w, int h) {
    lv_obj_t* panel = lv_obj_create(parent);
    lv_obj_set_pos(panel, x, y);
    lv_obj_set_size(panel, w, h);
    lv_obj_set_style_bg_color(panel, COL_PANEL, 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(panel, 8, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_pad_left(panel, L.panel_pad_x, 0);
    lv_obj_set_style_pad_right(panel, L.panel_pad_x, 0);
    lv_obj_set_style_pad_top(panel, L.panel_pad_y, 0);
    lv_obj_set_style_pad_bottom(panel, L.panel_pad_y, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_EVENT_BUBBLE);
    return panel;
}

static lv_obj_t* make_bar(lv_obj_t* parent, int x, int y, int w, int h) {
    lv_obj_t* bar = lv_bar_create(parent);
    lv_obj_set_pos(bar, x, y);
    lv_obj_set_size(bar, w, h);
    lv_bar_set_range(bar, 0, 100);
    lv_bar_set_value(bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(bar, COL_BAR_BG, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, 6, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, COL_GREEN, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(bar, 6, LV_PART_INDICATOR);
    return bar;
}

static void init_icon_dsc_rgb565a8(lv_image_dsc_t* dsc, int w, int h, const uint8_t* data) {
    dsc->header.w = w;
    dsc->header.h = h;
    dsc->header.cf = LV_COLOR_FORMAT_RGB565A8;
    dsc->header.stride = w * 2;
    dsc->data = data;
    dsc->data_size = w * h * 3;
}

static lv_obj_t* make_pill(lv_obj_t* parent, const char* text) {
    lv_obj_t* lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, L.pill_font, 0);
    lv_obj_set_style_text_color(lbl, COL_TEXT, 0);
    lv_obj_set_style_bg_color(lbl, COL_BAR_BG, 0);
    lv_obj_set_style_bg_opa(lbl, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(lbl, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_left(lbl, L.pill_pad_x, 0);
    lv_obj_set_style_pad_right(lbl, L.pill_pad_x, 0);
    lv_obj_set_style_pad_top(lbl, L.pill_pad_y, 0);
    lv_obj_set_style_pad_bottom(lbl, L.pill_pad_y, 0);
    return lbl;
}

static void init_battery_icons(void) {
    if (L.small_icons) {
        init_icon_dsc_rgb565a8(&battery_dscs[0], ICON_BATTERY_SMALL_W, ICON_BATTERY_SMALL_H, icon_battery_small_data);
        init_icon_dsc_rgb565a8(&battery_dscs[1], ICON_BATTERY_LOW_SMALL_W, ICON_BATTERY_LOW_SMALL_H, icon_battery_low_small_data);
        init_icon_dsc_rgb565a8(&battery_dscs[2], ICON_BATTERY_MEDIUM_SMALL_W, ICON_BATTERY_MEDIUM_SMALL_H, icon_battery_medium_small_data);
        init_icon_dsc_rgb565a8(&battery_dscs[3], ICON_BATTERY_FULL_SMALL_W, ICON_BATTERY_FULL_SMALL_H, icon_battery_full_small_data);
        init_icon_dsc_rgb565a8(&battery_dscs[4], ICON_BATTERY_CHARGING_SMALL_W, ICON_BATTERY_CHARGING_SMALL_H, icon_battery_charging_small_data);
        init_icon_dsc_rgb565a8(&battery_dscs[5], ICON_PLUG_ZAP_SMALL_W, ICON_PLUG_ZAP_SMALL_H, icon_plug_zap_small_data);
        return;
    }
    init_icon_dsc_rgb565a8(&battery_dscs[0], ICON_BATTERY_W, ICON_BATTERY_H, icon_battery_data);
    init_icon_dsc_rgb565a8(&battery_dscs[1], ICON_BATTERY_LOW_W, ICON_BATTERY_LOW_H, icon_battery_low_data);
    init_icon_dsc_rgb565a8(&battery_dscs[2], ICON_BATTERY_MEDIUM_W, ICON_BATTERY_MEDIUM_H, icon_battery_medium_data);
    init_icon_dsc_rgb565a8(&battery_dscs[3], ICON_BATTERY_FULL_W, ICON_BATTERY_FULL_H, icon_battery_full_data);
    init_icon_dsc_rgb565a8(&battery_dscs[4], ICON_BATTERY_CHARGING_W, ICON_BATTERY_CHARGING_H, icon_battery_charging_data);
    init_icon_dsc_rgb565a8(&battery_dscs[5], ICON_PLUG_ZAP_W, ICON_PLUG_ZAP_H, icon_plug_zap_data);
}

// ======== Usage Screen ========

static lv_obj_t* make_usage_panel(lv_obj_t* parent, int y, const char* pill_text,
                                  lv_obj_t** out_pct, lv_obj_t** out_pill,
                                  lv_obj_t** out_bar, lv_obj_t** out_reset) {
    lv_obj_t* panel = make_panel(parent, L.margin, y, L.content_w, L.usage_panel_h);

    *out_pct = lv_label_create(panel);
    lv_label_set_text(*out_pct, "---%");
    lv_obj_set_style_text_font(*out_pct, L.pct_font, 0);
    lv_obj_set_style_text_color(*out_pct, COL_TEXT, 0);
    lv_obj_set_pos(*out_pct, 0, 0);

    *out_pill = make_pill(panel, pill_text);
    lv_obj_align(*out_pill, LV_ALIGN_TOP_RIGHT, 0, 1);

    *out_bar = make_bar(panel, 0, L.usage_bar_y,
                        L.content_w - 2 * L.panel_pad_x, L.bar_h);

    *out_reset = lv_label_create(panel);
    lv_label_set_text(*out_reset, "---");
    lv_obj_set_style_text_font(*out_reset, L.reset_font, 0);
    lv_obj_set_style_text_color(*out_reset, COL_DIM, 0);
    lv_obj_set_pos(*out_reset, 0, L.usage_reset_y);

    return panel;
}

// Gauge arc opening at the bottom (270 degrees). Display-only: no knob, not
// clickable, taps bubble up to the container's splash toggle.
static lv_obj_t* make_ring_arc(lv_obj_t* parent, int d, int w) {
    lv_obj_t* arc = lv_arc_create(parent);
    lv_obj_set_size(arc, d, d);
    lv_arc_set_rotation(arc, 135);
    lv_arc_set_bg_angles(arc, 0, 270);
    lv_arc_set_range(arc, 0, 100);
    lv_arc_set_value(arc, 0);
    lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(arc, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_style_pad_all(arc, 0, 0);
    lv_obj_set_style_arc_width(arc, w, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, w, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, COL_PANEL, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, COL_GREEN, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    lv_obj_align(arc, LV_ALIGN_TOP_MID, 0, L.ring_cy - d / 2);
    return arc;
}

// Pace mark: a 3-degree arc segment, wider than its ring so it pokes out both
// sides. Positioned by set_pace_tick().
static lv_obj_t* make_pace_tick(lv_obj_t* parent, int d, int w) {
    lv_obj_t* t = make_ring_arc(parent, d, w);
    lv_obj_set_style_arc_opa(t, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(t, false, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(t, COL_TEXT, LV_PART_INDICATOR);
    lv_obj_add_flag(t, LV_OBJ_FLAG_HIDDEN);
    return t;
}

// frac < 0 hides the mark (no reset time known)
static void set_pace_tick(lv_obj_t* t, float frac) {
    if (frac < 0) { lv_obj_add_flag(t, LV_OBJ_FLAG_HIDDEN); return; }
    if (frac > 1) frac = 1;
    int a = (int)(frac * 270.0f + 0.5f);
    int a0 = a - 2 < 0 ? 0 : a - 2;
    int a1 = a0 + 3 > 270 ? 270 : a0 + 3;
    lv_arc_set_angles(t, a0, a1);
    lv_obj_clear_flag(t, LV_OBJ_FLAG_HIDDEN);
}

// Ring colour: red near the limit, orange when usage runs ahead of the clock
static lv_color_t pace_color(float pct, float elapsed_pct) {
    if (pct >= 80.0f) return COL_RED;
    if (elapsed_pct >= 0 && pct > elapsed_pct + 5.0f) return COL_ACCENT;
    return COL_GREEN;
}

static lv_obj_t* make_ring_label(lv_obj_t* parent, const lv_font_t* font, lv_color_t col) {
    lv_obj_t* lbl = lv_label_create(parent);
    lv_label_set_text(lbl, "");
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, col, 0);
    return lbl;
}

static void build_ring_group(lv_obj_t* parent) {
    ring_group = lv_obj_create(parent);
    lv_obj_set_size(ring_group, L.scr_w, L.scr_h);
    lv_obj_set_pos(ring_group, 0, 0);
    lv_obj_set_style_bg_opa(ring_group, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ring_group, 0, 0);
    lv_obj_set_style_pad_all(ring_group, 0, 0);
    lv_obj_clear_flag(ring_group, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ring_group, LV_OBJ_FLAG_EVENT_BUBBLE);

    arc_weekly  = make_ring_arc(ring_group, L.ring_d, 8);
    arc_fable   = make_ring_arc(ring_group, L.ring_d, 8);
    lv_obj_set_style_arc_opa(arc_fable, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc_fable, COL_FABLE, LV_PART_INDICATOR);
    lv_obj_add_flag(arc_fable, LV_OBJ_FLAG_HIDDEN);
    arc_session = make_ring_arc(ring_group, L.ring_d - 44, 26);
    arc_credit  = make_ring_arc(ring_group, L.ring_d + 34, 6);
    lv_obj_add_flag(arc_credit, LV_OBJ_FLAG_HIDDEN);
    arc_weekly_pace  = make_pace_tick(ring_group, L.ring_d + 8, 16);
    arc_session_pace = make_pace_tick(ring_group, L.ring_d - 44 + 12, 38);

    lbl_ring_caption = make_ring_label(ring_group, &font_styrene_28, COL_DIM);
    lv_label_set_text(lbl_ring_caption, "5-HOUR");
    lv_obj_set_style_text_letter_space(lbl_ring_caption, 3, 0);
    lv_obj_align(lbl_ring_caption, LV_ALIGN_TOP_MID, 0, L.ring_cy - 104);

    lbl_ring_pct = make_ring_label(ring_group, &font_tiempos_120, COL_TEXT);
    lv_label_set_text(lbl_ring_pct, "--");
    lv_obj_align(lbl_ring_pct, LV_ALIGN_TOP_MID, 0, L.ring_cy - 66);

    lbl_ring_pct_sym = make_ring_label(ring_group, &font_styrene_28, COL_DIM);
    lv_label_set_text(lbl_ring_pct_sym, "%");

    lbl_ring_reset = make_ring_label(ring_group, &font_styrene_28, COL_DIM);
    lv_obj_align(lbl_ring_reset, LV_ALIGN_TOP_MID, 0, L.ring_cy + 50);

    lbl_ring_credit = make_ring_label(ring_group, &font_styrene_24, COL_TEXT);
    lv_obj_add_flag(lbl_ring_credit, LV_OBJ_FLAG_HIDDEN);

    // Weekly readout sits in the gap at the bottom of the gauge
    lbl_ring_week = make_ring_label(ring_group, &font_styrene_28, COL_TEXT);
    lv_label_set_recolor(lbl_ring_week, true);
    lv_obj_align(lbl_ring_week, LV_ALIGN_TOP_MID, 0, L.ring_cy + L.ring_d / 2 - 40);
}

static void format_reset_short(int mins, char* buf, size_t len) {
    if (mins < 0)          snprintf(buf, len, "---");
    else if (mins < 60)    snprintf(buf, len, "%dm", mins);
    else if (mins < 1440)  snprintf(buf, len, "%dh %dm", mins / 60, mins % 60);
    else                   snprintf(buf, len, "%dd %dh", mins / 1440, (mins % 1440) / 60);
}

static bool ring_shown = false;
// No "Usage" title: the top line is only the optional clock. Over the ring
// it is small and sits above the gauge; elsewhere it takes the title spot.
static void sync_title(void) {
    if (!lbl_title) return;
    if (clock_base_epoch <= 0 || current_screen == SCREEN_SPLASH) {
        lv_obj_add_flag(lbl_title, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    bool small = current_screen == SCREEN_USAGE && ring_shown;
    lv_obj_set_style_text_font(lbl_title, small ? &font_styrene_28 : L.title_font, 0);
    lv_obj_align(lbl_title, LV_ALIGN_TOP_MID, small ? 0 : L.title_nudge, small ? 0 : L.title_y);
    lv_obj_clear_flag(lbl_title, LV_OBJ_FLAG_HIDDEN);
}

static void show_ring(bool on) {
    if (!ring_group) return;
    ring_shown = on;
    sync_title();
    if (on) {
        lv_obj_clear_flag(ring_group, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(panel_session, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(panel_weekly, LV_OBJ_FLAG_HIDDEN);
        if (panel_credit) lv_obj_add_flag(panel_credit, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(ring_group, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(panel_session, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(panel_weekly, LV_OBJ_FLAG_HIDDEN);
    }
}

// Fable's weekly limit is half the weekly limit, so its share grows to the
// middle of the weekly scale; it never runs past the weekly fill.
static int fable_extent(const UsageData* data, int w_pct) {
    if (!settings_get().fable || data->fable_pct < 0) return -1;
    int f = (data->fable_pct + 1) / 2;
    return f < w_pct ? f : w_pct;
}

// Usage credits (extra usage) are shown when the setting is on and the
// account has them turned on; amounts arrive in cents.
static bool credit_shown(const UsageData* data) {
    return settings_get().credits && !data->enterprise &&
           data->credit_used >= 0 && data->credit_limit > 0;
}

static int credit_pct(const UsageData* data) {
    int p = (int)((long)data->credit_used * 100 / data->credit_limit);
    return p > 100 ? 100 : p;
}

static void format_money(int cents, char* buf, size_t len) {
    if (cents % 100 == 0) snprintf(buf, len, "$%d", cents / 100);
    else                  snprintf(buf, len, "$%d.%02d", cents / 100, cents % 100);
}

static void update_ring(const UsageData* data) {
    char buf[48], rbuf[24];
    int s_pct = (int)(data->session_pct + 0.5f);
    int w_pct = (int)(data->weekly_pct + 0.5f);

    // Share of each window already gone by (5 h and 7 d), -1 when unknown
    float s_el = data->session_reset_mins >= 0 ? 1.0f - data->session_reset_mins / 300.0f : -1.0f;
    float w_el = data->weekly_reset_mins >= 0 ? 1.0f - data->weekly_reset_mins / 10080.0f : -1.0f;
    if (s_el > 1) s_el = 1;
    if (w_el > 1) w_el = 1;
    lv_color_t sc = pace_color(data->session_pct, s_el < 0 ? -1 : s_el * 100);
    lv_color_t wc = pace_color(data->weekly_pct, w_el < 0 ? -1 : w_el * 100);

    lv_arc_set_value(arc_session, s_pct);
    lv_obj_set_style_arc_color(arc_session, sc, LV_PART_INDICATOR);
    lv_arc_set_value(arc_weekly, w_pct);
    lv_obj_set_style_arc_color(arc_weekly, wc, LV_PART_INDICATOR);
    set_pace_tick(arc_session_pace, s_el);
    set_pace_tick(arc_weekly_pace, w_el);
    int fx = fable_extent(data, w_pct);
    if (fx > 0) {
        lv_arc_set_value(arc_fable, fx);
        lv_obj_clear_flag(arc_fable, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(arc_fable, LV_OBJ_FLAG_HIDDEN);
    }

    // With credits on, the middle text moves up to make room for the $ line.
    bool cred = credit_shown(data);
    int up = cred ? 14 : 0;
    lv_obj_align(lbl_ring_caption, LV_ALIGN_TOP_MID, 0, L.ring_cy - 104 - up);
    lv_label_set_text_fmt(lbl_ring_pct, "%d", s_pct);
    lv_obj_align(lbl_ring_pct, LV_ALIGN_TOP_MID, -8, L.ring_cy - 66 - up);
    lv_obj_align_to(lbl_ring_pct_sym, lbl_ring_pct, LV_ALIGN_OUT_RIGHT_TOP, 4, 14);
    if (cred) {
        int cp = credit_pct(data);
        lv_color_t cc = pct_color((float)cp);
        lv_arc_set_value(arc_credit, cp);
        lv_obj_set_style_arc_color(arc_credit, cc, LV_PART_INDICATOR);
        lv_obj_clear_flag(arc_credit, LV_OBJ_FLAG_HIDDEN);
        char u[16], l[16];
        format_money(data->credit_used, u, sizeof(u));
        format_money(data->credit_limit, l, sizeof(l));
        lv_label_set_text_fmt(lbl_ring_credit, "%s of %s", u, l);
        lv_obj_set_style_text_color(lbl_ring_credit, cc, 0);
        lv_obj_align(lbl_ring_credit, LV_ALIGN_TOP_MID, 0, L.ring_cy + 74);
        lv_obj_clear_flag(lbl_ring_credit, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(arc_credit, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(lbl_ring_credit, LV_OBJ_FLAG_HIDDEN);
    }

    format_reset_short(data->session_reset_mins, rbuf, sizeof(rbuf));
    snprintf(buf, sizeof(buf), "resets in %s", rbuf);
    lv_label_set_text(lbl_ring_reset, buf);
    lv_obj_align(lbl_ring_reset, LV_ALIGN_TOP_MID, 0, L.ring_cy + 50 - (cred ? 18 : 0));

    format_reset_short(data->weekly_reset_mins, rbuf, sizeof(rbuf));
    if (fx >= 0)
        snprintf(buf, sizeof(buf), "#%02x%02x%02x Week %d%%#  #9775c7 Fable %d%%#",
                 wc.red, wc.green, wc.blue, w_pct, data->fable_pct);
    else
        snprintf(buf, sizeof(buf), "#%02x%02x%02x Week %d%%#  #b0aea5 %s#",
                 wc.red, wc.green, wc.blue, w_pct, rbuf);
    lv_label_set_text(lbl_ring_week, buf);
    lv_obj_align(lbl_ring_week, LV_ALIGN_TOP_MID, 0, L.ring_cy + L.ring_d / 2 - 40);
}

// Pairing hint — shown when disconnected so the screen isn't empty and the
// user knows how to (re)pair. Wording matches the 3-second release gesture.
static void build_pair_group(lv_obj_t* parent) {
    pair_group = lv_obj_create(parent);
    lv_obj_set_size(pair_group, L.scr_w, L.scr_h - L.content_y);
    lv_obj_set_pos(pair_group, 0, L.content_y);
    lv_obj_set_style_bg_opa(pair_group, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(pair_group, 0, 0);
    lv_obj_set_style_pad_all(pair_group, 0, 0);
    lv_obj_clear_flag(pair_group, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(pair_group, LV_OBJ_FLAG_EVENT_BUBBLE);

    lv_obj_t* l1 = lv_label_create(pair_group);
    lv_label_set_text(l1, "To pair");
    lv_obj_set_style_text_font(l1, L.bt_status_font, 0);
    lv_obj_set_style_text_color(l1, COL_TEXT, 0);
    lv_obj_align(l1, LV_ALIGN_TOP_MID, 0, L.pair_y1);

    lv_obj_t* l2 = lv_label_create(pair_group);
    lv_label_set_text(l2, "hold the power button");
    lv_obj_set_style_text_font(l2, L.bt_device_font, 0);
    lv_obj_set_style_text_color(l2, COL_DIM, 0);
    lv_obj_align(l2, LV_ALIGN_TOP_MID, 0, L.pair_y2);

    lv_obj_t* l3 = lv_label_create(pair_group);
    lv_label_set_text(l3, "for 3 seconds, then release");
    lv_obj_set_style_text_font(l3, L.bt_device_font, 0);
    lv_obj_set_style_text_color(l3, COL_DIM, 0);
    lv_obj_align(l3, LV_ALIGN_TOP_MID, 0, L.pair_y3);

    lv_obj_add_flag(pair_group, LV_OBJ_FLAG_HIDDEN);  // ui_update_ble_status decides
}

// Idle "Zzz" screen — shown when the host is connected but no usage update has
// landed recently (token expired, daemon down, host asleep…). Full-screen, like
// the pairing hint, so we never render hours-old numbers as if they were live.
static void build_idle_group(lv_obj_t* parent) {
    idle_group = lv_obj_create(parent);
    lv_obj_set_size(idle_group, L.scr_w, L.scr_h - L.content_y);
    lv_obj_set_pos(idle_group, 0, L.content_y);
    lv_obj_set_style_bg_opa(idle_group, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(idle_group, 0, 0);
    lv_obj_set_style_pad_all(idle_group, 0, 0);
    lv_obj_clear_flag(idle_group, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(idle_group, LV_OBJ_FLAG_EVENT_BUBBLE);

    // A shrunk-down resting creature (the official cloud-ride animation)
    // sits between the header and the status line; the animated "Listening…"
    // status line carries the words, so no extra text is needed here.
    lv_obj_t* creature = splash_mini_create(idle_group, "cloud", L.idle_px);
    if (creature) lv_obj_align(creature, LV_ALIGN_CENTER, 0, -20);

    lv_obj_add_flag(idle_group, LV_OBJ_FLAG_HIDDEN);  // update_view_state decides
}

static void init_usage_screen(lv_obj_t* scr) {
    usage_container = lv_obj_create(scr);
    lv_obj_set_size(usage_container, L.scr_w, L.scr_h);
    lv_obj_set_pos(usage_container, 0, 0);
    lv_obj_set_style_bg_opa(usage_container, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(usage_container, 0, 0);
    lv_obj_set_style_pad_all(usage_container, 0, 0);
    lv_obj_clear_flag(usage_container, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(usage_container, global_click_cb, LV_EVENT_CLICKED, NULL);

    lbl_title = lv_label_create(scr);
    lv_label_set_text(lbl_title, "");
    lv_obj_set_style_text_font(lbl_title, L.title_font, 0);
    lv_obj_set_style_text_color(lbl_title, COL_TEXT, 0);
    // The nudge balances the corner logo on the left; smaller on small
    // screens where the logo is 40px and the battery icon sits closer.
    lv_obj_align(lbl_title, LV_ALIGN_TOP_MID, L.title_nudge, L.title_y);

    // Usage panels (shown when connected) live in a transparent full-size group
    // so they can be toggled against the pairing hint as one unit.
    usage_group = lv_obj_create(usage_container);
    lv_obj_set_size(usage_group, L.scr_w, L.scr_h);
    lv_obj_set_pos(usage_group, 0, 0);
    lv_obj_set_style_bg_opa(usage_group, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(usage_group, 0, 0);
    lv_obj_set_style_pad_all(usage_group, 0, 0);
    lv_obj_clear_flag(usage_group, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(usage_group, LV_OBJ_FLAG_EVENT_BUBBLE);

    panel_session = make_usage_panel(usage_group, L.content_y, "Current",
                     &lbl_session_pct, &lbl_session_label,
                     &bar_session, &lbl_session_reset);

    // Enterprise-only overlays inside panel_session — hidden until enterprise data arrives
    lbl_session_pct_sym = lv_label_create(panel_session);
    lv_label_set_text(lbl_session_pct_sym, "%");
    lv_obj_set_style_text_font(lbl_session_pct_sym, L.reset_font, 0);
    lv_obj_set_style_text_color(lbl_session_pct_sym, COL_TEXT, 0);
    lv_obj_add_flag(lbl_session_pct_sym, LV_OBJ_FLAG_HIDDEN);

    lbl_spending_desc = lv_label_create(panel_session);
    lv_label_set_text(lbl_spending_desc, "of your monthly budget");
    lv_obj_set_style_text_font(lbl_spending_desc, L.reset_font, 0);
    lv_obj_set_style_text_color(lbl_spending_desc, COL_DIM, 0);
    lv_obj_set_pos(lbl_spending_desc, 0, L.usage_reset_y);
    lv_obj_add_flag(lbl_spending_desc, LV_OBJ_FLAG_HIDDEN);

    lbl_spending_status = lv_label_create(panel_session);
    lv_label_set_text(lbl_spending_status, "");
    lv_obj_set_style_text_font(lbl_spending_status, L.pace_font, 0);
    lv_obj_set_pos(lbl_spending_status, 0, L.usage_reset_y + 20);
    lv_obj_add_flag(lbl_spending_status, LV_OBJ_FLAG_HIDDEN);

    panel_weekly = make_usage_panel(usage_group,
                     L.content_y + L.usage_panel_h + L.usage_panel_gap, "Weekly",
                     &lbl_weekly_pct, &lbl_weekly_label,
                     &bar_weekly, &lbl_weekly_reset);
    // Recolor enabled so enterprise period box can color pace and reset separately
    lv_label_set_recolor(lbl_weekly_reset, true);

    // Fable strip: drawn over the left end of the weekly fill
    bar_fable = lv_obj_create(panel_weekly);
    lv_obj_set_pos(bar_fable, 0, L.usage_bar_y);
    lv_obj_set_size(bar_fable, 0, L.bar_h);
    lv_obj_set_style_bg_color(bar_fable, COL_FABLE, 0);
    lv_obj_set_style_bg_opa(bar_fable, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bar_fable, 0, 0);
    lv_obj_set_style_radius(bar_fable, 6, 0);
    lv_obj_set_style_pad_all(bar_fable, 0, 0);
    lv_obj_clear_flag(bar_fable, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_add_flag(bar_fable, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(bar_fable, LV_OBJ_FLAG_HIDDEN);

    // Usage credits: one short row under the two panels (480x480 only)
    if (L.ring) {
        panel_credit = make_panel(usage_group, L.margin, 0, L.content_w, 52);
        lbl_credit = lv_label_create(panel_credit);
        lv_label_set_recolor(lbl_credit, true);
        lv_obj_set_style_text_font(lbl_credit, &font_styrene_24, 0);
        lv_obj_set_style_text_color(lbl_credit, COL_TEXT, 0);
        lv_obj_set_pos(lbl_credit, 0, 0);
        bar_credit = make_bar(panel_credit, 0, 4, 100, 20);
        lv_obj_add_flag(panel_credit, LV_OBJ_FLAG_HIDDEN);
    }

    if (L.ring) {
        build_ring_group(usage_group);
        show_ring(true);
    }

    build_pair_group(usage_container);
    build_idle_group(usage_container);

    // Status line — always visible on the usage view. Driven by ui_tick_anim().
    lbl_anim = lv_label_create(usage_container);
    lv_label_set_text(lbl_anim, "");
    lv_obj_set_style_text_font(lbl_anim, L.anim_font, 0);
    lv_obj_set_style_text_color(lbl_anim, COL_ACCENT, 0);
    lv_obj_align(lbl_anim, LV_ALIGN_BOTTOM_MID, 0, L.anim_y);
}

// ======== Hi Claude voice overlay ========
// Long-press anywhere toggles Hi Claude (voice.cpp; the conversation runs on
// the Mac). While a conversation is on, a full-screen overlay on the top layer
// shows listening / thinking / speaking, and a tap on it is the same toggle:
// stop listening, or cut the reply short.
#if VOICE_ENABLED || defined(BOARD_SIM)
static lv_obj_t* voice_layer = nullptr;
static lv_obj_t* voice_ring;
static lv_obj_t* lbl_voice;
static lv_obj_t* lbl_voice_hint;

static void voice_toggle_or_hint(void) {
    if (!voice_toggle() && wifi_connected()) ui_voice_hint();   // no Wi-Fi: no hint
}

static void voice_longpress_cb(lv_event_t* e) {
    lv_indev_wait_release((lv_indev_t*)lv_event_get_user_data(e));   // release sends no CLICKED: page stays
    voice_toggle_or_hint();
}

static void voice_tap_cb(lv_event_t* e) { (void)e; voice_toggle_or_hint(); }

static void voice_spin_cb(void* obj, int32_t v) { lv_arc_set_rotation((lv_obj_t*)obj, v); }

static void init_voice(void) {
    voice_layer = lv_obj_create(lv_layer_top());
    lv_obj_set_size(voice_layer, L.scr_w, L.scr_h);
    lv_obj_set_pos(voice_layer, 0, 0);
    lv_obj_set_style_bg_color(voice_layer, COL_BG, 0);
    lv_obj_set_style_bg_opa(voice_layer, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(voice_layer, 0, 0);
    lv_obj_set_style_radius(voice_layer, 0, 0);
    lv_obj_set_style_pad_all(voice_layer, 0, 0);
    lv_obj_clear_flag(voice_layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(voice_layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(voice_layer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(voice_layer, voice_tap_cb, LV_EVENT_CLICKED, NULL);

    voice_ring = make_ring_arc(voice_layer, L.ring_d + 40, 18);   // wide enough for "Listening"
    lv_arc_set_bg_angles(voice_ring, 0, 360);
    lv_obj_set_style_arc_color(voice_ring, COL_ACCENT, LV_PART_INDICATOR);

    lbl_voice = make_ring_label(voice_layer, &font_tiempos_56, COL_TEXT);
    lv_obj_align(lbl_voice, LV_ALIGN_TOP_MID, 0, L.ring_cy - 40);
    lbl_voice_hint = make_ring_label(voice_layer, &font_styrene_20, COL_DIM);
    lv_obj_align(lbl_voice_hint, LV_ALIGN_TOP_MID, 0, L.ring_cy + 36);

#if VOICE_ENABLED
    lv_indev_t* indev = lv_indev_get_next(NULL);
    if (indev) lv_indev_add_event_cb(indev, voice_longpress_cb, LV_EVENT_LONG_PRESSED, indev);
#endif
}

void ui_voice_state(voice_view_t v) {
    if (!voice_layer) return;
    lv_anim_delete(voice_ring, NULL);
    lv_arc_set_rotation(voice_ring, 270);
    lv_obj_set_style_arc_opa(voice_ring, LV_OPA_COVER, LV_PART_INDICATOR);
    if (v == VOICE_HIDDEN) { lv_obj_add_flag(voice_layer, LV_OBJ_FLAG_HIDDEN); return; }
    lv_obj_clear_flag(voice_layer, LV_OBJ_FLAG_HIDDEN);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, voice_ring);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    switch (v) {
    case VOICE_LISTENING:   // full ring, breathing
        lv_label_set_text(lbl_voice, "Listening");
        lv_label_set_text(lbl_voice_hint, "tap when you're done");
        lv_arc_set_value(voice_ring, 100);
        lv_anim_set_exec_cb(&a, pulse_cb);
        lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_30);
        lv_anim_set_duration(&a, 700);
        lv_anim_set_playback_duration(&a, 700);
        break;
    case VOICE_THINKING:    // quarter arc going round
        lv_label_set_text(lbl_voice, "Thinking");
        lv_label_set_text(lbl_voice_hint, "");
        lv_arc_set_value(voice_ring, 25);
        lv_anim_set_exec_cb(&a, voice_spin_cb);
        lv_anim_set_values(&a, 0, 360);
        lv_anim_set_duration(&a, 1100);
        break;
    default:                // speaking: steady ring
        lv_label_set_text(lbl_voice, "Speaking");
        lv_label_set_text(lbl_voice_hint, "tap to interrupt");
        lv_arc_set_value(voice_ring, 100);
        return;
    }
    lv_anim_start(&a);
}
#else
void ui_voice_state(voice_view_t v) { (void)v; }
#endif

// ======== Sessions page ========
// Up to four Claude Code sessions, waiting ones first: a state dot, the
// project folder, and how full the context window is.
static lv_obj_t* lbl_sess_caption;
static lv_obj_t* lbl_sess_empty;
static lv_obj_t* sess_dot[SESSION_ROWS];
static lv_obj_t* sess_name[SESSION_ROWS];
static lv_obj_t* sess_tokens[SESSION_ROWS];
static lv_obj_t* sess_bar[SESSION_ROWS];
static const int SESS_Y0 = 128, SESS_ROW_H = 80;

static lv_obj_t* make_plain(lv_obj_t* parent) {
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_EVENT_BUBBLE);
    return o;
}

static void build_sessions_screen(lv_obj_t* scr) {
    sessions_container = lv_obj_create(scr);
    lv_obj_set_size(sessions_container, L.scr_w, L.scr_h);
    lv_obj_set_pos(sessions_container, 0, 0);
    lv_obj_set_style_bg_opa(sessions_container, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(sessions_container, 0, 0);
    lv_obj_set_style_pad_all(sessions_container, 0, 0);
    lv_obj_clear_flag(sessions_container, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(sessions_container, global_click_cb, LV_EVENT_CLICKED, NULL);

    lbl_sess_caption = make_ring_label(sessions_container, &font_styrene_20, COL_DIM);
    lv_label_set_text(lbl_sess_caption, "SESSIONS");
    lv_obj_set_style_text_letter_space(lbl_sess_caption, 3, 0);
    lv_obj_align(lbl_sess_caption, LV_ALIGN_TOP_MID, 0, 96);

    lbl_sess_empty = make_ring_label(sessions_container, &font_tiempos_34, COL_DIM);
    lv_label_set_text(lbl_sess_empty, "No sessions");
    lv_obj_align(lbl_sess_empty, LV_ALIGN_CENTER, 0, 10);

    const int x_name = 76, right = 40;
    const int bar_w = L.scr_w - x_name - right;
    for (int i = 0; i < SESSION_ROWS; i++) {
        int y = SESS_Y0 + i * SESS_ROW_H;
        lv_obj_t* d = make_plain(sessions_container);
        lv_obj_set_size(d, 18, 18);
        lv_obj_set_pos(d, 44, y + 12);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        sess_dot[i] = d;

        // one line: long names end in "..." instead of wrapping under the bar
        sess_name[i] = make_ring_label(sessions_container, &font_styrene_24, COL_TEXT);
        lv_label_set_long_mode(sess_name[i], LV_LABEL_LONG_DOT);
        lv_obj_set_size(sess_name[i], bar_w - 92, 32);
        lv_obj_set_pos(sess_name[i], x_name, y + 4);

        sess_tokens[i] = make_ring_label(sessions_container, &font_styrene_24, COL_DIM);
        lv_obj_set_width(sess_tokens[i], 90);
        lv_obj_set_style_text_align(sess_tokens[i], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_pos(sess_tokens[i], L.scr_w - right - 90, y + 4);

        lv_obj_t* bar = lv_bar_create(sessions_container);
        lv_obj_set_size(bar, bar_w, 8);
        lv_obj_set_pos(bar, x_name, y + 46);
        lv_bar_set_range(bar, 0, 100);
        lv_obj_set_style_bg_color(bar, COL_BAR_BG, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(bar, 4, LV_PART_MAIN);
        lv_obj_set_style_radius(bar, 4, LV_PART_INDICATOR);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(bar, LV_OBJ_FLAG_EVENT_BUBBLE);
        sess_bar[i] = bar;
    }
    SessionList none = {};
    ui_update_sessions(&none);
    lv_obj_add_flag(sessions_container, LV_OBJ_FLAG_HIDDEN);
}

static void dot_pulse_cb(void* obj, int32_t v) { lv_obj_set_style_bg_opa((lv_obj_t*)obj, (lv_opa_t)v, 0); }

void ui_update_sessions(const SessionList* list) {
    if (!sessions_container) return;
    if (list->count == 0) lv_obj_clear_flag(lbl_sess_empty, LV_OBJ_FLAG_HIDDEN);
    else                  lv_obj_add_flag(lbl_sess_empty, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < SESSION_ROWS; i++) {
        lv_obj_t* parts[] = { sess_dot[i], sess_name[i], sess_tokens[i], sess_bar[i] };
        lv_anim_delete(sess_dot[i], dot_pulse_cb);
        if (i >= list->count) {
            for (lv_obj_t* o : parts) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        for (lv_obj_t* o : parts) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
        const SessionRow& r = list->rows[i];
        lv_color_t dc = r.state == SESSION_WAITING ? COL_ACCENT
                      : r.state == SESSION_RUNNING ? COL_GREEN : lv_color_hex(0x55544f);
        lv_obj_set_style_bg_color(sess_dot[i], dc, 0);
        lv_obj_set_style_bg_opa(sess_dot[i], LV_OPA_COVER, 0);
        if (r.state != SESSION_IDLE) {   // a live session breathes
            lv_anim_t a;
            lv_anim_init(&a);
            lv_anim_set_var(&a, sess_dot[i]);
            lv_anim_set_exec_cb(&a, dot_pulse_cb);
            lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_30);
            lv_anim_set_duration(&a, r.state == SESSION_WAITING ? 450 : 900);
            lv_anim_set_playback_duration(&a, r.state == SESSION_WAITING ? 450 : 900);
            lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
            lv_anim_start(&a);
        }
        lv_label_set_text(sess_name[i], r.name);
        lv_obj_set_style_text_color(sess_name[i],
            r.state == SESSION_WAITING ? COL_ACCENT : r.state == SESSION_RUNNING ? COL_TEXT : COL_DIM, 0);

        int pct = r.max_k > 0 ? (r.tokens_k * 100) / r.max_k : 0;
        if (pct > 100) pct = 100;
        lv_color_t bc = pct >= 85 ? COL_RED : pct >= 65 ? COL_AMBER : COL_GREEN;
        if (r.tokens_k >= 1000) lv_label_set_text_fmt(sess_tokens[i], "%d.%dM", r.tokens_k / 1000, (r.tokens_k % 1000) / 100);
        else                    lv_label_set_text_fmt(sess_tokens[i], "%dK", r.tokens_k);
        lv_obj_set_style_text_color(sess_tokens[i], pct >= 85 ? COL_RED : COL_DIM, 0);
        lv_bar_set_value(sess_bar[i], pct, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(sess_bar[i], bc, LV_PART_INDICATOR);
    }
}

// ======== Cards: permission requests and "Claude is waiting" ========
// One full-screen card on the top layer. The physical keys sit along one edge
// of the board; CARD_KEYS_* put the Y / N marks right next to them.
#ifndef CARD_KEYS_TOP
#define CARD_KEYS_TOP 1          // 1 = keys along the top edge (Tokki on its stand), 0 = bottom
#endif
#define CARD_KEY_X 92            // mark centre, from the left / right edge
static const uint32_t ALERT_TIMEOUT_MS = 120000;
static const uint32_t PERM_TIMEOUT_MS  = 40000;    // the hook gives up at 30 s
static lv_obj_t* card_layer = nullptr;
static lv_obj_t* lbl_card_kicker;
static lv_obj_t* lbl_card_title;
static lv_obj_t* lbl_card_body;
static lv_obj_t* lbl_card_note;
static lv_obj_t* card_key_y;
static lv_obj_t* card_key_n;
static lv_timer_t* card_timer;
static bool alert_active = false;
static bool perm_active = false;
static bool perm_confined = false;
static char perm_id[12] = "";

static lv_obj_t* make_key_mark(lv_obj_t* parent, const char* text, lv_color_t col, bool left) {
    lv_obj_t* m = make_plain(parent);
    lv_obj_set_size(m, 76, 76);
    lv_obj_set_style_radius(m, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(m, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(m, col, 0);
    lv_obj_set_style_border_width(m, 4, 0);
    lv_obj_t* l = make_ring_label(m, &font_styrene_48, col);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    lv_obj_align(m, CARD_KEYS_TOP ? (left ? LV_ALIGN_TOP_LEFT : LV_ALIGN_TOP_RIGHT)
                                  : (left ? LV_ALIGN_BOTTOM_LEFT : LV_ALIGN_BOTTOM_RIGHT),
                 left ? CARD_KEY_X - 38 : 38 - CARD_KEY_X, CARD_KEYS_TOP ? 22 : -22);
    return m;
}

static void upper_copy(char* dst, const char* src, size_t n) {
    size_t i = 0;
    for (; src[i] && i + 1 < n; i++) dst[i] = (src[i] >= 'a' && src[i] <= 'z') ? src[i] - 32 : src[i];
    dst[i] = '\0';
}

static void card_close(void) {
    alert_active = perm_active = false;
    perm_id[0] = '\0';
    lv_timer_pause(card_timer);
    lv_obj_add_flag(card_layer, LV_OBJ_FLAG_HIDDEN);
    splash_mascot_attention(false);
}

static void card_timer_cb(lv_timer_t* t) { (void)t; card_close(); }

static void card_tap_cb(lv_event_t* e) {
    (void)e;
    if (alert_active) card_close();   // a permission card waits for a key instead
}

static void init_cards(void) {
    card_layer = lv_obj_create(lv_layer_top());
    lv_obj_set_size(card_layer, L.scr_w, L.scr_h);
    lv_obj_set_pos(card_layer, 0, 0);
    lv_obj_set_style_bg_color(card_layer, COL_BG, 0);
    lv_obj_set_style_bg_opa(card_layer, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card_layer, 0, 0);
    lv_obj_set_style_radius(card_layer, 0, 0);
    lv_obj_set_style_pad_all(card_layer, 0, 0);
    lv_obj_clear_flag(card_layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(card_layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card_layer, card_tap_cb, LV_EVENT_CLICKED, NULL);

    const int top = CARD_KEYS_TOP ? 128 : 56;
    lbl_card_kicker = make_ring_label(card_layer, &font_styrene_20, COL_ACCENT);
    lv_obj_set_style_text_letter_space(lbl_card_kicker, 2, 0);
    lv_label_set_long_mode(lbl_card_kicker, LV_LABEL_LONG_DOT);
    lv_obj_set_size(lbl_card_kicker, L.content_w - 40, 26);
    lv_obj_set_style_text_align(lbl_card_kicker, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(lbl_card_kicker, LV_ALIGN_TOP_MID, 0, top);

    lbl_card_title = make_ring_label(card_layer, &font_tiempos_56, COL_TEXT);
    lv_label_set_long_mode(lbl_card_title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(lbl_card_title, L.content_w - 40);
    lv_obj_set_style_text_align(lbl_card_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(lbl_card_title, LV_ALIGN_TOP_MID, 0, top + 34);

    lbl_card_body = make_ring_label(card_layer, &font_styrene_24, COL_TEXT);
    lv_label_set_long_mode(lbl_card_body, LV_LABEL_LONG_DOT);
    lv_obj_set_size(lbl_card_body, L.content_w - 40, 5 * 30);
    lv_obj_set_style_text_align(lbl_card_body, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(lbl_card_body, LV_ALIGN_TOP_MID, 0, top + 112);

    lbl_card_note = make_ring_label(card_layer, &font_styrene_20, COL_DIM);
    lv_label_set_long_mode(lbl_card_note, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(lbl_card_note, L.content_w - 200);
    lv_obj_set_style_text_align(lbl_card_note, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(lbl_card_note, CARD_KEYS_TOP ? LV_ALIGN_TOP_MID : LV_ALIGN_BOTTOM_MID, 0,
                 CARD_KEYS_TOP ? 34 : -34);

    card_key_y = make_key_mark(card_layer, "Y", COL_GREEN, true);
    card_key_n = make_key_mark(card_layer, "N", COL_RED, false);

    card_timer = lv_timer_create(card_timer_cb, ALERT_TIMEOUT_MS, NULL);
    lv_timer_pause(card_timer);
    lv_obj_add_flag(card_layer, LV_OBJ_FLAG_HIDDEN);
}

static void card_open(uint32_t timeout_ms) {
    lv_obj_set_style_text_color(lbl_card_title, COL_TEXT, 0);
    lv_obj_clear_flag(card_layer, LV_OBJ_FLAG_HIDDEN);
    lv_timer_set_period(card_timer, timeout_ms);
    lv_timer_reset(card_timer);
    lv_timer_resume(card_timer);
    splash_mascot_attention(true);
}

static void card_notice(const char* kicker, const char* title, const char* body) {
    alert_active = true;
    lv_label_set_text(lbl_card_kicker, kicker);
    lv_label_set_text(lbl_card_title, title);
    lv_label_set_text(lbl_card_body, body);
    lv_label_set_text(lbl_card_note, "tap to dismiss");
    lv_obj_add_flag(card_key_y, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(card_key_n, LV_OBJ_FLAG_HIDDEN);
    card_open(ALERT_TIMEOUT_MS);
}

void ui_voice_hint(void) {
    if (perm_active || !card_layer) return;
    card_notice("VOICE", "Not listening", "Turn on voice in Tokki setup on your Mac");
}

void ui_show_alert(const char* message) {
    if (perm_active) return;          // the permission card already says it
    // "Folder: message" from the daemon → kicker + body
    const char* sep = strstr(message, ": ");
    char where[40] = "";
    if (sep && sep - message < (int)sizeof(where) - 1) {
        memcpy(where, message, sep - message);
        where[sep - message] = '\0';
        message = sep + 2;
    }
    char kick[40];
    upper_copy(kick, where[0] ? where : "Claude", sizeof(kick));
    card_notice(kick, "Your turn", message[0] ? message : "Claude needs your input");
}

void ui_hide_alert(void) { if (alert_active) card_close(); }
bool ui_alert_active(void) { return alert_active; }

void ui_show_perm(const PermCard* c) {
    alert_active = false;
    perm_active = true;
    perm_confined = c->confined;
    strlcpy(perm_id, c->id, sizeof(perm_id));
    char kick[40];
    upper_copy(kick, c->where[0] ? c->where : "Claude", sizeof(kick));
    lv_label_set_text(lbl_card_kicker, kick);
    lv_label_set_text(lbl_card_title, c->tool[0] ? c->tool : "Permission");
    lv_label_set_text(lbl_card_body, c->detail);
    lv_obj_clear_flag(card_key_n, LV_OBJ_FLAG_HIDDEN);
    if (c->confined) {
        lv_obj_add_flag(card_key_y, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(lbl_card_note, "Approve on the Mac\nN still denies");
    } else {
        lv_obj_clear_flag(card_key_y, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(lbl_card_note, "allow?");
    }
    card_open(PERM_TIMEOUT_MS);
}

void ui_hide_perm(const char* id) {
    if (!perm_active) return;
    if (id && strcmp(id, perm_id) != 0) return;
    card_close();
}

const char* ui_perm_id(void) { return perm_active && perm_id[0] ? perm_id : nullptr; }
bool ui_perm_confined(void) { return perm_active && perm_confined; }

void ui_perm_answered(bool yes) {
    if (!perm_active) return;
    perm_id[0] = '\0';                // later presses do nothing
    lv_label_set_text(lbl_card_title, yes ? "Allowed" : "Denied");
    lv_obj_set_style_text_color(lbl_card_title, yes ? COL_GREEN : COL_RED, 0);
    lv_label_set_text(lbl_card_note, "sent");
    lv_timer_set_period(card_timer, 1200);
    lv_timer_reset(card_timer);
}


static void pulse_cb(void* obj, int32_t v) {
    lv_obj_set_style_arc_opa((lv_obj_t*)obj, (lv_opa_t)v, LV_PART_INDICATOR);
}

// ======== Public API ========

void ui_init(void) {
    compute_layout(board_caps());

    lv_obj_t* scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

#ifndef BOARD_HAS_PSRAM
    // Static corner mascot (see clawd_still.h) — the animated one needs PSRAM.
    if (L.small_icons) init_icon_dsc_rgb565a8(&logo_dsc, CLAWD_STILL_SMALL_W, CLAWD_STILL_SMALL_H, clawd_still_small_data);
    else               init_icon_dsc_rgb565a8(&logo_dsc, CLAWD_STILL_W, CLAWD_STILL_H, clawd_still_data);
#endif
    init_battery_icons();

    init_usage_screen(scr);
    if (L.ring) build_sessions_screen(scr);
    splash_init(scr);

    if (splash_get_root()) {
        lv_obj_add_event_cb(splash_get_root(), global_click_cb, LV_EVENT_CLICKED, NULL);
    }

    // Corner mascot in the old logo slot. The still Clawd is shorter than the
    // 80/40 px slot the spark logo used; center it vertically in that slot.
    {
        const int slot  = L.small_icons ? LOGO_SMALL_HEIGHT : LOGO_HEIGHT;
        const int art_h = L.small_icons ? CLAWD_STILL_SMALL_H : CLAWD_STILL_H;
        const int top   = L.logo_y + (slot - art_h) / 2;
#ifdef BOARD_HAS_PSRAM
        // Animated: idles, does acts, and takes walk-off/lurk trips.
        splash_mascot_create(scr, L.margin, top + art_h, L.small_icons ? 2 : 3);
#else
        logo_img = lv_image_create(scr);
        lv_image_set_src(logo_img, &logo_dsc);
        lv_obj_set_pos(logo_img, L.margin, top);
#endif
    }

    battery_img = lv_image_create(scr);
    lv_image_set_src(battery_img, &battery_dscs[0]);
    lv_obj_set_pos(battery_img, L.scr_w - L.batt_w - L.margin, L.batt_y);
    // Boards without battery telemetry never show the indicator (per the HAL
    // contract; previously every board drew the empty-battery glyph).
    if (!board_caps().has_battery) {
        lv_obj_del(battery_img);
        battery_img = nullptr;
    }

    lv_obj_set_style_text_align(lbl_anim, LV_TEXT_ALIGN_CENTER, 0);
#if VOICE_ENABLED || defined(BOARD_SIM)
    if (L.ring) init_voice();
#endif
    init_cards();   // above the voice overlay
    lv_obj_add_event_cb(scr, gesture_cb, LV_EVENT_GESTURE, NULL);
}

static void render_usage(const UsageData* data);
static void layout_bars(const UsageData* data);

void ui_update(const UsageData* data) {
    if (!data->valid) return;
    data_ok = data->ok;
    if (!data->ok) return;          // a {"ok":false} "no data" beat → fall through to idle, keep last numbers
    last_data_ms = lv_tick_get();   // a real usage update just landed
    data_received = true;

    if (data->clock_epoch > 0) {    // daemon supplied wall-clock time → drive the title clock
        if (clock_base_epoch <= 0) clock_last_min = -1;   // just turned on: draw it now
        clock_base_epoch = data->clock_epoch;
        clock_base_ms = last_data_ms;
        clock_fmt = data->clock_fmt;
    } else if (clock_base_epoch != 0) {   // clock turned off daemon-side → hide it
        clock_base_epoch = 0;
        clock_last_min = -1;
        lv_label_set_text(lbl_title, "");
    }
    sync_title();

    last_usage = *data;
    last_usage_set = true;
    render_usage(data);
}

// Draw the numbers in the chosen style (ring or bars). Separate from
// ui_update so a settings change can redraw without counting as fresh data.
static void render_usage(const UsageData* data) {
    if (L.ring) {
        bool r = settings_get().ring && !data->enterprise;
        show_ring(r);
        if (r) { update_ring(data); return; }
    }

    int s_pct = (int)(data->session_pct + 0.5f);

    if (data->enterprise) {
        // Spending box: big number-only label + small "%" symbol + desc + pace
        lv_obj_set_style_text_font(lbl_session_pct, L.ent_pct_font, 0);
        lv_label_set_text(lbl_session_label, "Spending");
        lv_obj_add_flag(lbl_session_reset, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(lbl_session_pct_sym, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(lbl_spending_desc,   LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(lbl_spending_status,   LV_OBJ_FLAG_HIDDEN);
        if (panel_weekly) lv_obj_clear_flag(panel_weekly, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_set_style_text_font(lbl_session_pct, L.pct_font, 0);
        lv_label_set_text(lbl_session_label, "Current");
        lv_obj_clear_flag(lbl_session_reset, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(lbl_session_pct_sym, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(lbl_spending_desc,   LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(lbl_spending_status, LV_OBJ_FLAG_HIDDEN);
        if (panel_weekly) lv_obj_clear_flag(panel_weekly, LV_OBJ_FLAG_HIDDEN);
    }

    char buf[48];

    // Pace vars used in both enterprise blocks below
    const char* pace_text = "Under pace";
    lv_color_t  pace_color = COL_GREEN;
    const char* pace_hex   = "788c5d";   // matches THEME_GREEN
    if (data->session_pct > (float)data->time_pct + 15.0f) {
        pace_text = "Over pace";  pace_color = COL_RED;   pace_hex = "c0392b";
    } else if (data->session_pct > (float)data->time_pct - 15.0f) {
        pace_text = "On pace";    pace_color = COL_AMBER; pace_hex = "d97757";
    }

    if (data->enterprise) {
        lv_label_set_text_fmt(lbl_session_pct, "%d", s_pct);
        lv_obj_align_to(lbl_session_pct_sym, lbl_session_pct,
                        LV_ALIGN_OUT_RIGHT_TOP, 4, 12);
    } else {
        lv_label_set_text_fmt(lbl_session_pct, "%d%%", s_pct);
        format_reset_time(data->session_reset_mins, buf, sizeof(buf));
        lv_label_set_text(lbl_session_reset, buf);
    }

    lv_bar_set_value(bar_session, s_pct, LV_ANIM_ON);
    lv_obj_set_style_bg_color(bar_session, pct_color(data->session_pct), LV_PART_INDICATOR);

    if (data->enterprise) {
        // Period box: time % + dynamic pace color + "Resets <date>" label
        lv_label_set_text(lbl_weekly_label, "Period");
        lv_label_set_text_fmt(lbl_weekly_pct, "%d%%", data->time_pct);
        lv_bar_set_value(bar_weekly, data->time_pct, LV_ANIM_ON);
        lv_color_t bar_pace = (data->session_pct <= (float)data->time_pct) ? COL_GREEN :
                              (data->session_pct <= (float)data->time_pct + 15.0f) ? COL_AMBER :
                              COL_RED;
        lv_obj_set_style_bg_color(bar_weekly, bar_pace, LV_PART_INDICATOR);
        snprintf(buf, sizeof(buf), "#%s %s# - #faf9f5 Resets %s#",
                 pace_hex, pace_text, data->reset_date);
        lv_label_set_text(lbl_weekly_reset, buf);
        if (bar_fable) lv_obj_add_flag(bar_fable, LV_OBJ_FLAG_HIDDEN);
    } else {
        int w_pct = (int)(data->weekly_pct + 0.5f);
        lv_label_set_text_fmt(lbl_weekly_pct, "%d%%", w_pct);
        lv_bar_set_value(bar_weekly, w_pct, LV_ANIM_ON);
        lv_obj_set_style_bg_color(bar_weekly, pct_color(data->weekly_pct), LV_PART_INDICATOR);
        format_reset_time(data->weekly_reset_mins, buf, sizeof(buf));
        int fx = fable_extent(data, w_pct);
        if (fx >= 0) {
            char fb[64];
            snprintf(fb, sizeof(fb), "%s  #9775c7 Fable %d%%#", buf, data->fable_pct);
            lv_label_set_text(lbl_weekly_reset, fb);
        } else {
            lv_label_set_text(lbl_weekly_reset, buf);
        }
        int bw = (L.content_w - 2 * L.panel_pad_x) * (fx > 0 ? fx : 0) / 100;
        if (bar_fable && bw >= 12) {    // wider than the rounded ends
            lv_obj_set_width(bar_fable, bw);
            lv_obj_clear_flag(bar_fable, LV_OBJ_FLAG_HIDDEN);
        } else if (bar_fable) {
            lv_obj_add_flag(bar_fable, LV_OBJ_FLAG_HIDDEN);
        }
    }
    layout_bars(data);
}

// Two tall panels, or (credits on) two slightly shorter ones plus the short
// credits row, all above the status line.
static void layout_bars(const UsageData* data) {
    if (!panel_credit) return;
    bool cred = credit_shown(data);
    int y0  = cred ? 88  : L.content_y;
    int h   = cred ? 132 : L.usage_panel_h;
    int gap = cred ? 8   : L.usage_panel_gap;
    int by  = cred ? 50  : L.usage_bar_y;
    int ry  = cred ? 80  : L.usage_reset_y;
    lv_obj_set_y(panel_session, y0);
    lv_obj_set_height(panel_session, h);
    lv_obj_set_y(panel_weekly, y0 + h + gap);
    lv_obj_set_height(panel_weekly, h);
    lv_obj_set_y(bar_session, by);
    lv_obj_set_y(bar_weekly, by);
    lv_obj_set_y(bar_fable, by);
    lv_obj_set_y(lbl_session_reset, ry);
    lv_obj_set_y(lbl_weekly_reset, ry);
    if (!cred) { lv_obj_add_flag(panel_credit, LV_OBJ_FLAG_HIDDEN); return; }

    lv_obj_set_y(panel_credit, y0 + 2 * (h + gap));
    lv_obj_clear_flag(panel_credit, LV_OBJ_FLAG_HIDDEN);
    int cp = credit_pct(data);
    char u[16], l[16], buf[64];
    format_money(data->credit_used, u, sizeof(u));
    format_money(data->credit_limit, l, sizeof(l));
    snprintf(buf, sizeof(buf), "#b0aea5 Credits#  %s / %s", u, l);
    lv_label_set_text(lbl_credit, buf);
    lv_obj_update_layout(panel_credit);
    int inner = L.content_w - 2 * L.panel_pad_x;
    int x = lv_obj_get_width(lbl_credit) + 16;
    lv_obj_set_pos(bar_credit, x, 6);
    lv_obj_set_width(bar_credit, inner - x);
    lv_bar_set_value(bar_credit, cp, LV_ANIM_ON);
    lv_obj_set_style_bg_color(bar_credit, pct_color((float)cp), LV_PART_INDICATOR);
}

// Pick the usage-view sub-screen: pairing hint (BLE down), the idle "Zzz" screen
// (connected but data has gone stale), or the live usage panels. Only re-lays-out
// on an actual change. The animated status line stays visible everywhere — it
// reads "Listening…" on the idle screen, keeping it alive rather than frozen.
static void update_view_state(void) {
    if (!usage_group || !pair_group || !idle_group) return;
    int v;
    if (!s_ble_connected) {
        v = 0;  // pairing hint
    } else if (data_received && data_ok && (lv_tick_get() - last_data_ms) < DATA_FRESH_MS) {
        v = 2;  // live usage
    } else {
        v = 1;  // idle / Zzz
    }
    if (v == view_state) return;
    view_state = v;
    lv_obj_add_flag(pair_group, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(idle_group, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(usage_group, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(v == 0 ? pair_group : v == 1 ? idle_group : usage_group,
                      LV_OBJ_FLAG_HIDDEN);
}

static const uint32_t HOME_AFTER_MS = 60000;   // other pages fall back to usage
static uint32_t screen_shown_ms = 0;

void ui_tick_anim(void) {
    if (current_screen != SCREEN_USAGE && lv_display_get_inactive_time(NULL) > HOME_AFTER_MS
        && lv_tick_elaps(screen_shown_ms) > HOME_AFTER_MS)
        ui_show_screen(SCREEN_USAGE);
    if (current_screen == SCREEN_SPLASH) return;
    update_view_state();
    if (view_state == 1) splash_mini_tick();   // animate the sleeping creature on the idle screen

    uint32_t now = lv_tick_get();

    // Title clock: once the daemon has sent wall-clock time, replace "Usage" with
    // the live time, advanced locally so it ticks every minute between payloads.
    if (clock_base_epoch > 0) {
        time_t cur = (time_t)(clock_base_epoch + (now - clock_base_ms) / 1000);
        struct tm tmv;
        gmtime_r(&cur, &tmv);   // epoch is already local wall-clock → gmtime keeps it as-is
        if (tmv.tm_min != clock_last_min) {   // only rewrite the title when the minute changes
            clock_last_min = tmv.tm_min;
            char tbuf[12];
            if (clock_fmt == 12) {
                int h12 = tmv.tm_hour % 12;
                if (h12 == 0) h12 = 12;
                snprintf(tbuf, sizeof(tbuf), "%d:%02d %s", h12, tmv.tm_min,
                         tmv.tm_hour < 12 ? "AM" : "PM");
            } else {
                snprintf(tbuf, sizeof(tbuf), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
            }
            lv_label_set_text(lbl_title, tbuf);
        }
    }

    if (now - anim_msg_start >= ANIM_MSG_MS) {
        anim_msg_idx = (anim_msg_idx + 1) % ANIM_MSG_COUNT;
        anim_msg_start = now;
    }

    if (now - anim_last_ms < spinner_ms[anim_spinner_idx]) return;
    anim_last_ms = now;
    anim_phase = (anim_phase + 1) % SPINNER_PHASES;
    anim_spinner_idx = (anim_phase < SPINNER_COUNT) ? anim_phase
                                                    : (SPINNER_PHASES - anim_phase);

    // Status text by priority. Whimsical messages only when connected & settled.
    const char* text;
    if (!s_ble_connected) {
        text = "Waiting";              // advertising / waiting for a host connection
    } else if (view_state == 1) {      // idle — alternate so it reads as alive AND data-less
        text = (anim_msg_idx & 1) ? "No data" : "Listening";
    } else if (now - connected_at_ms < 5000) {
        text = "Connected";
    } else {
        text = anim_messages[anim_msg_idx];
    }

    // All states share the whimsical style: "<glyph> <Title-case word>…"
    static char buf[80];
    snprintf(buf, sizeof(buf), "%s %s\xE2\x80\xA6",
             spinner_frames[anim_spinner_idx], text);
    lv_label_set_text(lbl_anim, buf);
}

static screen_t prev_non_splash_screen = SCREEN_USAGE;
static void apply_battery_visibility(void) {
    if (!battery_img) return;
    if (current_screen == SCREEN_SPLASH) lv_obj_add_flag(battery_img, LV_OBJ_FLAG_HIDDEN);
    else                                  lv_obj_clear_flag(battery_img, LV_OBJ_FLAG_HIDDEN);
}

// Usage is home: a tap elsewhere comes back to it, a tap on it does nothing.
// Swipe left / right steps usage -> sessions -> Clawd (and back).
static void global_click_cb(lv_event_t* e) {
    (void)e;
    if (current_screen != SCREEN_USAGE) ui_show_screen(SCREEN_USAGE);
}

static void gesture_cb(lv_event_t* e) {
    (void)e;
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
    if (dir != LV_DIR_LEFT && dir != LV_DIR_RIGHT) return;
    // The pages the settings leave on, in swipe order
    screen_t order[3];
    int n = 0;
    order[n++] = SCREEN_USAGE;
    if (sessions_container && settings_get().sessions) order[n++] = SCREEN_SESSIONS;
    if (settings_get().clawd) order[n++] = SCREEN_SPLASH;
    if (n == 1) return;   // only the usage page: nothing to swipe to
    int i = 0;
    for (int k = 0; k < n; k++) if (order[k] == current_screen) i = k;
    int step = dir == LV_DIR_LEFT ? 1 : n - 1;
    ui_show_screen(order[(i + step) % n]);
    lv_indev_wait_release(lv_indev_active());   // the release after a swipe is not a tap
}

void ui_show_screen(screen_t screen) {
    lv_obj_add_flag(usage_container, LV_OBJ_FLAG_HIDDEN);
    if (sessions_container) lv_obj_add_flag(sessions_container, LV_OBJ_FLAG_HIDDEN);
    splash_hide();

    switch (screen) {
    case SCREEN_SPLASH:  splash_show(); break;
    case SCREEN_USAGE:   lv_obj_clear_flag(usage_container, LV_OBJ_FLAG_HIDDEN); break;
    case SCREEN_SESSIONS:
        if (sessions_container) {
            lv_obj_clear_flag(sessions_container, LV_OBJ_FLAG_HIDDEN);
        } else {
            screen = SCREEN_USAGE;   // small boards: no sessions page
            lv_obj_clear_flag(usage_container, LV_OBJ_FLAG_HIDDEN);
        }
        break;
    default: break;
    }

    splash_mascot_set_visible(screen == SCREEN_USAGE && settings_get().clawd);
    if (logo_img) {
        if (screen != SCREEN_USAGE) lv_obj_add_flag(logo_img, LV_OBJ_FLAG_HIDDEN);
        else                         lv_obj_clear_flag(logo_img, LV_OBJ_FLAG_HIDDEN);
    }

    if (screen != SCREEN_SPLASH) prev_non_splash_screen = screen;
    current_screen = screen;
    sync_title();
    screen_shown_ms = lv_tick_get();
    apply_battery_visibility();
}

void ui_toggle_splash(void) {
    if (current_screen == SCREEN_SPLASH) ui_show_screen(prev_non_splash_screen);
    else                                  ui_show_screen(SCREEN_SPLASH);
}

screen_t ui_get_current_screen(void) {
    return current_screen;
}

void ui_update_ble_status(ble_state_t state, const char* name, const char* mac) {
    (void)name; (void)mac;
    bool was_connected = s_ble_connected;
    s_ble_connected = (state == BLE_STATE_CONNECTED);

    if (s_ble_connected && !was_connected) connected_at_ms = lv_tick_get();
    // pair / idle / usage — picked from connection + data freshness.
    update_view_state();
}

void ui_update_battery(int percent, bool charging, bool usb_power) {
    if (!battery_img) return;
    int idx;
    if (percent < 0 && usb_power) {
        idx = 5;   // no battery, running on USB: show the plug-zap glyph, not an empty battery
    } else if (charging) {
        idx = 4;
    } else if (percent < 0) {
        idx = 0;
    } else if (percent <= 10) {
        idx = 0;
    } else if (percent <= 35) {
        idx = 1;
    } else if (percent <= 75) {
        idx = 2;
    } else {
        idx = 3;
    }
    lv_image_set_src(battery_img, &battery_dscs[idx]);
    apply_battery_visibility();
}

void ui_apply_settings(void) {
    const TokkiSettings& st = settings_get();
    if ((current_screen == SCREEN_SPLASH && !st.clawd) ||
        (current_screen == SCREEN_SESSIONS && !st.sessions))
        ui_show_screen(SCREEN_USAGE);
    else
        ui_show_screen(current_screen);   // re-applies the mascot's visibility
    if (last_usage_set) render_usage(&last_usage);
}
