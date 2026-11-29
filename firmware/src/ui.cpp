#include <math.h>
#include <stdlib.h>
#include "ui.h"
#include "idle.h"
#include "splash.h"
#include <lvgl.h>
#include <time.h>
#include "logo.h"
#include "clawd_still.h"
#include "icons.h"
#include "stat_icons.h"
#include "bambu_logo.h"
#include "hal/board_caps.h"

// Custom fonts (scaled for 314 PPI, ~1.9x from original 165 PPI)
LV_FONT_DECLARE(font_tiempos_120);
LV_FONT_DECLARE(font_tiempos_84);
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
        L.ring_cy = 262;
        L.ring_d = 316;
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
#define COL_BG        THEME_BG
#define COL_PANEL     THEME_PANEL
#define COL_TEXT      THEME_TEXT
#define COL_DIM       THEME_DIM
#define COL_ACCENT    THEME_ACCENT
#define COL_GREEN     THEME_GREEN
#define COL_AMBER     THEME_AMBER
#define COL_RED       THEME_RED
#define COL_BAR_BG    THEME_BAR_BG
#define COL_BAMBU     THEME_BAMBU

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
static lv_obj_t* lbl_ring_caption;
static lv_obj_t* lbl_ring_pct;
static lv_obj_t* lbl_ring_pct_sym;
static lv_obj_t* lbl_ring_reset;
static lv_obj_t* lbl_ring_week;
// Printer page
static lv_obj_t* printer_container = nullptr;
static lv_obj_t* arc_print;
static lv_obj_t* lbl_pr_caption;
static lv_obj_t* lbl_pr_pct;
static lv_obj_t* lbl_pr_pct_sym;
static lv_obj_t* lbl_pr_word;      // "Idle" / messages instead of the big number
static lv_obj_t* lbl_pr_line1;     // time left
static lv_obj_t* lbl_pr_line2;     // layer + temps
static lv_obj_t* lbl_pr_task;      // file name at the bottom
static lv_obj_t* pr_dots[PRINTER_TRAYS];

// MakerWorld, folded into the printer page. Once signed in the page switches
// to a combined layout: a smaller print ring (percent, layer and file name
// inside it), print status in the title slot, lime stats along the bottom
// (downloads / prints / boosts / points; downloads / prints in public mode), and an envelope in the top-right corner for unread comments + replies.
#define CB_STATS 4               // most stats on screen (points mode); public mode shows 2
static lv_obj_t* lbl_cb_status;    // title slot: "1h 46m left" / "Printer idle" / ...
static lv_obj_t* lbl_cb_num[CB_STATS];   // the last one is the headline (big ring on the idle card)
static lv_obj_t* lbl_cb_cap[CB_STATS];   // only used for "sign in again"; stats are labelled by icons
static lv_obj_t* img_cb_icon[CB_STATS];
static const int GIFT_CARD_POINTS = 490;  // a $40 gift card in the US points store: the idle ring fills toward it
static lv_obj_t* cb_small_ring[CB_STATS - 1];   // idle view: rings around the non-headline stats
static lv_obj_t* cb_avatar_wrap;     // idle view: round avatar + name in the title slot
static lv_obj_t* cb_avatar_img;
static lv_obj_t* lbl_cb_name;
static lv_image_dsc_t cb_avatar_dsc;
static uint32_t  cb_avatar_seq = 0;

// Count-up: each stat eases from its old value to a new one instead of jumping
enum { ST_POINTS, ST_BOOSTS, ST_PRINTS, ST_DOWNLOADS, ST_COUNT };
static int st_target[ST_COUNT] = {-1, -1, -1, -1};
static int st_shown[ST_COUNT];
static lv_obj_t* mw_mail;          // envelope outline
static lv_obj_t* mw_mail_flap;     // the "V" across it
static lv_obj_t* mw_badge;         // unread count bubble
static lv_obj_t* lbl_mw_badge;
static lv_point_precise_t mw_flap_pts[3];
static PrinterState    pr_last = {};
static MakerWorldState mw_last = {};
static bool      mw_enabled = false;   // signed in: the printer page uses the combined layout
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
    arc_session = make_ring_arc(ring_group, L.ring_d - 44, 26);

    lbl_ring_caption = make_ring_label(ring_group, &font_styrene_20, COL_DIM);
    lv_label_set_text(lbl_ring_caption, "5-HOUR");
    lv_obj_set_style_text_letter_space(lbl_ring_caption, 3, 0);
    lv_obj_align(lbl_ring_caption, LV_ALIGN_TOP_MID, 0, L.ring_cy - 102);

    lbl_ring_pct = make_ring_label(ring_group, &font_tiempos_120, COL_TEXT);
    lv_label_set_text(lbl_ring_pct, "--");
    lv_obj_align(lbl_ring_pct, LV_ALIGN_TOP_MID, 0, L.ring_cy - 62);

    lbl_ring_pct_sym = make_ring_label(ring_group, &font_styrene_28, COL_DIM);
    lv_label_set_text(lbl_ring_pct_sym, "%");

    lbl_ring_reset = make_ring_label(ring_group, &font_styrene_20, COL_DIM);
    lv_obj_align(lbl_ring_reset, LV_ALIGN_TOP_MID, 0, L.ring_cy + 46);

    // Weekly readout sits in the gap at the bottom of the gauge
    lbl_ring_week = make_ring_label(ring_group, &font_styrene_24, COL_TEXT);
    lv_label_set_recolor(lbl_ring_week, true);
    lv_obj_align(lbl_ring_week, LV_ALIGN_TOP_MID, 0, L.ring_cy + L.ring_d / 2 - 44);
}

static void format_reset_short(int mins, char* buf, size_t len) {
    if (mins < 0)          snprintf(buf, len, "---");
    else if (mins < 60)    snprintf(buf, len, "%dm", mins);
    else if (mins < 1440)  snprintf(buf, len, "%dh %dm", mins / 60, mins % 60);
    else                   snprintf(buf, len, "%dd %dh", mins / 1440, (mins % 1440) / 60);
}

static void show_ring(bool on) {
    if (!ring_group) return;
    if (on) {
        lv_obj_clear_flag(ring_group, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(panel_session, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(panel_weekly, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(ring_group, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(panel_session, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(panel_weekly, LV_OBJ_FLAG_HIDDEN);
    }
}

static void update_ring(const UsageData* data) {
    char buf[48], rbuf[24];
    int s_pct = (int)(data->session_pct + 0.5f);
    int w_pct = (int)(data->weekly_pct + 0.5f);

    lv_arc_set_value(arc_session, s_pct);
    lv_obj_set_style_arc_color(arc_session, pct_color(data->session_pct), LV_PART_INDICATOR);
    lv_arc_set_value(arc_weekly, w_pct);
    lv_obj_set_style_arc_color(arc_weekly, pct_color(data->weekly_pct), LV_PART_INDICATOR);

    lv_label_set_text_fmt(lbl_ring_pct, "%d", s_pct);
    lv_obj_align(lbl_ring_pct, LV_ALIGN_TOP_MID, -8, L.ring_cy - 62);
    lv_obj_align_to(lbl_ring_pct_sym, lbl_ring_pct, LV_ALIGN_OUT_RIGHT_TOP, 4, 14);

    format_reset_short(data->session_reset_mins, rbuf, sizeof(rbuf));
    snprintf(buf, sizeof(buf), "resets in %s", rbuf);
    lv_label_set_text(lbl_ring_reset, buf);
    lv_obj_align(lbl_ring_reset, LV_ALIGN_TOP_MID, 0, L.ring_cy + 46);

    format_reset_short(data->weekly_reset_mins, rbuf, sizeof(rbuf));
    lv_color_t wc = pct_color(data->weekly_pct);
    snprintf(buf, sizeof(buf), "#%02x%02x%02x Week %d%%#  #b0aea5 %s#",
             wc.red, wc.green, wc.blue, w_pct, rbuf);
    lv_label_set_text(lbl_ring_week, buf);
    lv_obj_align(lbl_ring_week, LV_ALIGN_TOP_MID, 0, L.ring_cy + L.ring_d / 2 - 44);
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
    lv_label_set_text(lbl_title, "Usage");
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

// ---- Attention: the mascot walk-on (splash_mascot_attention) plus the
// message on the status line. Ends on a tap, after 2 minutes, or ui_hide_alert().
static const uint32_t ALERT_TIMEOUT_MS = 120000;
static bool        alert_active = false;
static lv_timer_t* alert_timer;

static void alert_timer_cb(lv_timer_t* t) { (void)t; ui_hide_alert(); }

// Registered on the input device, so it sees every tap. A tap that dismisses
// does nothing else.
static void alert_tap_cb(lv_event_t* e) {
    if (!alert_active) return;
    ui_hide_alert();
    lv_indev_stop_processing((lv_indev_t*)lv_event_get_user_data(e));
}

static void init_alert(void) {
    alert_timer = lv_timer_create(alert_timer_cb, ALERT_TIMEOUT_MS, NULL);
    lv_timer_pause(alert_timer);
    lv_indev_t* indev = lv_indev_get_next(NULL);
    if (indev) lv_indev_add_event_cb(indev, alert_tap_cb, LV_EVENT_CLICKED, indev);
    lv_obj_set_style_text_align(lbl_anim, LV_TEXT_ALIGN_CENTER, 0);
}

// ======== Printer Screen ========

// Corner icon for the printer page: the Bambu Lab mark, tinted Bambu lime.
static lv_image_dsc_t bambu_logo_dsc;

static void build_printer_icon(lv_obj_t* parent) {
    init_icon_dsc_rgb565a8(&bambu_logo_dsc, BAMBU_LOGO_W, BAMBU_LOGO_H, bambu_logo_data);
    lv_obj_t* img = lv_image_create(parent);
    lv_image_set_src(img, &bambu_logo_dsc);
    lv_obj_set_pos(img, L.margin + 6, L.logo_y + (LOGO_HEIGHT - BAMBU_LOGO_H) / 2);
}

static void build_mw_widgets(lv_obj_t* parent);
static void swipe_tap_cb(lv_event_t* e);   // printer-only tap handler

static void build_printer_screen(lv_obj_t* scr) {
    printer_container = lv_obj_create(scr);
    lv_obj_set_size(printer_container, L.scr_w, L.scr_h);
    lv_obj_set_pos(printer_container, 0, 0);
    lv_obj_set_style_bg_opa(printer_container, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(printer_container, 0, 0);
    lv_obj_set_style_pad_all(printer_container, 0, 0);
    lv_obj_clear_flag(printer_container, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(printer_container, global_click_cb, LV_EVENT_CLICKED, NULL);
#ifdef PRINTER_ONLY
    lv_obj_add_event_cb(printer_container, swipe_tap_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(printer_container, swipe_tap_cb, LV_EVENT_RELEASED, NULL);
#endif

    arc_print = make_ring_arc(printer_container, L.ring_d - 24, 28);

    lbl_pr_caption = make_ring_label(printer_container, &font_styrene_20, COL_DIM);
    lv_obj_set_style_text_letter_space(lbl_pr_caption, 3, 0);

    lbl_pr_pct = make_ring_label(printer_container, &font_tiempos_120, COL_TEXT);
    lbl_pr_pct_sym = make_ring_label(printer_container, &font_styrene_28, COL_DIM);
    lv_label_set_text(lbl_pr_pct_sym, "%");

    lbl_pr_word = make_ring_label(printer_container, &font_tiempos_56, COL_TEXT);
    lbl_pr_line1 = make_ring_label(printer_container, &font_styrene_24, COL_DIM);
    lbl_pr_line2 = make_ring_label(printer_container, &font_styrene_16, COL_DIM);

    // AMS slots as filament-colored dots in the gauge's bottom gap
    const int dot = 26, gap = 16;
    const int x0 = (L.scr_w - (PRINTER_TRAYS * dot + (PRINTER_TRAYS - 1) * gap)) / 2;
    for (int i = 0; i < PRINTER_TRAYS; i++) {
        lv_obj_t* d = lv_obj_create(printer_container);
        lv_obj_set_size(d, dot, dot);
        lv_obj_set_pos(d, x0 + i * (dot + gap), L.ring_cy + L.ring_d / 2 - 46);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_color(d, COL_DIM, 0);
        lv_obj_set_style_border_opa(d, LV_OPA_50, 0);
        lv_obj_set_style_border_width(d, 2, 0);
        lv_obj_set_style_pad_all(d, 0, 0);
        lv_obj_clear_flag(d, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(d, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(d, LV_OBJ_FLAG_EVENT_BUBBLE);
        pr_dots[i] = d;
    }

    build_printer_icon(printer_container);
    build_mw_widgets(printer_container);

    lbl_pr_task = make_ring_label(printer_container, &font_styrene_20, COL_DIM);
    lv_label_set_long_mode(lbl_pr_task, LV_LABEL_LONG_DOT);
    lv_obj_set_width(lbl_pr_task, L.content_w - 40);
    lv_obj_set_style_text_align(lbl_pr_task, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(lbl_pr_task, LV_ALIGN_BOTTOM_MID, 0, -22);

    lv_obj_add_flag(printer_container, LV_OBJ_FLAG_HIDDEN);
}

static void format_left(int mins, char* buf, size_t len) {
    if (mins <= 0)        snprintf(buf, len, "almost done");
    else if (mins < 60)   snprintf(buf, len, "%dm left", mins);
    else                  snprintf(buf, len, "%dh %02dm left", mins / 60, mins % 60);
}

// Big centered word instead of the percentage (idle, setup and error states)
static void printer_show_word(const char* caption, const char* word, const char* line1) {
    lv_obj_set_style_text_color(lbl_pr_caption, COL_DIM, 0);
    // "Idle" gets the big serif; longer messages must fit inside the ring
    lv_obj_set_style_text_font(lbl_pr_word, strlen(word) <= 6 ? &font_tiempos_56 : &font_tiempos_34, 0);
    lv_obj_add_flag(lbl_pr_pct, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(lbl_pr_pct_sym, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(lbl_pr_word, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(lbl_pr_caption, caption);
    lv_obj_align(lbl_pr_caption, LV_ALIGN_TOP_MID, 0, L.ring_cy - 92);
    lv_label_set_text(lbl_pr_word, word);
    lv_obj_align(lbl_pr_word, LV_ALIGN_TOP_MID, 0, L.ring_cy - 46);
    lv_label_set_text(lbl_pr_line1, line1);
    lv_obj_align(lbl_pr_line1, LV_ALIGN_TOP_MID, 0, L.ring_cy + 28);
}

static void render_combo(void);
static void mw_render_mail(void);
static void set_ring_geometry(bool combo);

// Full-page card while the Wi-Fi setup hotspot is open: what to join, with what password.
static lv_obj_t* wifi_card = nullptr;
static lv_obj_t* wifi_card_ssid = nullptr;
static lv_obj_t* wifi_card_pass = nullptr;

static lv_obj_t* wifi_card_label(const char* txt, const lv_font_t* font, lv_color_t col, int y) {
    lv_obj_t* l = lv_label_create(wifi_card);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, col, 0);
    lv_label_set_text(l, txt);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
    return l;
}

static void render_wifi_card(const PrinterState* ps) {
    if (!ps->wifi_setup) { if (wifi_card) lv_obj_add_flag(wifi_card, LV_OBJ_FLAG_HIDDEN); return; }
    if (!wifi_card) {
        wifi_card = lv_obj_create(printer_container);
        lv_obj_remove_style_all(wifi_card);
        lv_obj_set_size(wifi_card, LV_PCT(100), LV_PCT(100));
        lv_obj_set_style_bg_color(wifi_card, COL_BG, 0);
        lv_obj_set_style_bg_opa(wifi_card, LV_OPA_COVER, 0);
        lv_obj_clear_flag(wifi_card, LV_OBJ_FLAG_SCROLLABLE);
        int top = L.ring_cy - 150;
        wifi_card_label("WI-FI SETUP", &font_styrene_16, COL_BAMBU, top);
        wifi_card_label("Add a Wi-Fi network:\non your phone, join", &font_styrene_24, COL_TEXT, top + 40);
        wifi_card_ssid = wifi_card_label("", &font_mono_32, COL_BAMBU, top + 116);
        wifi_card_label("password", &font_styrene_16, COL_DIM, top + 172);
        wifi_card_pass = wifi_card_label("", &font_mono_32, COL_TEXT, top + 196);
        wifi_card_label("then pick your network on\nthe page that opens", &font_styrene_20, COL_DIM, top + 252);
        lv_obj_t* lines[] = { lv_obj_get_child(wifi_card, 1), lv_obj_get_child(wifi_card, 5) };
        for (lv_obj_t* l : lines) lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }
    lv_label_set_text(wifi_card_ssid, ps->ap_ssid);
    lv_label_set_text(wifi_card_pass, ps->ap_pass);
    lv_obj_align(wifi_card_ssid, LV_ALIGN_TOP_MID, 0, L.ring_cy - 34);
    lv_obj_align(wifi_card_pass, LV_ALIGN_TOP_MID, 0, L.ring_cy + 46);
    lv_obj_clear_flag(wifi_card, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(wifi_card);
}

static void render_printer_page(void) {
    if (!printer_container) return;
    render_wifi_card(&pr_last);
    mw_render_mail();
    if (mw_enabled) { render_combo(); return; }
    set_ring_geometry(false);
    const PrinterState* ps = &pr_last;
    char buf[64], buf2[64];
    const char* gs = ps->gcode_state;
    bool running  = !strcmp(gs, "RUNNING") || !strcmp(gs, "PREPARE");
    bool paused   = !strcmp(gs, "PAUSE");
    bool finished = !strcmp(gs, "FINISH");
    bool failed   = !strcmp(gs, "FAILED");

    lv_obj_align(lbl_pr_task, LV_ALIGN_BOTTOM_MID, 0, -22);
    snprintf(buf2, sizeof(buf2), "Nozzle %dC   Bed %dC", ps->nozzle, ps->bed);
    lv_label_set_text(lbl_pr_line2, "");
    lv_label_set_text(lbl_pr_task, "");

    if (ps->link == PRINTER_UNCONFIGURED) {
        lv_arc_set_value(arc_print, 0);
        printer_show_word("PRINTER", "Not set up", "set up over USB");
    } else if (ps->link == PRINTER_AUTH_FAILED) {
        lv_arc_set_value(arc_print, 0);
        lv_obj_set_style_arc_color(arc_print, COL_RED, LV_PART_INDICATOR);
        printer_show_word("PRINTER", ps->cloud ? "Sign in again" : "Code rejected", ps->cloud ? "from the setup page" : "check access code");
    } else if (ps->link == PRINTER_NO_DATA) {
        lv_arc_set_value(arc_print, 0);
        printer_show_word("PRINTER", "No data", ps->cloud ? "is the printer on?" : "check serial number");
    } else if (ps->link == PRINTER_NO_PRINTER) {
        lv_arc_set_value(arc_print, 0);
        printer_show_word("PRINTER", "No printer", "none on this Bambu account");
    } else if (!ps->has_report) {
        lv_arc_set_value(arc_print, 0);
        printer_show_word("PRINTER", "Connecting", ps->link == PRINTER_WIFI ? "joining Wi-Fi" : "finding printer");
    } else if (running || paused || finished || failed) {
        int pct = finished ? 100 : ps->pct;
        lv_color_t col = failed ? COL_RED : paused ? COL_DIM : COL_BAMBU;
        lv_arc_set_value(arc_print, pct);
        lv_obj_set_style_arc_color(arc_print, col, LV_PART_INDICATOR);

        lv_obj_add_flag(lbl_pr_word, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(lbl_pr_pct, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(lbl_pr_pct_sym, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_text_color(lbl_pr_caption, failed ? COL_RED : paused ? COL_DIM : COL_BAMBU, 0);
        lv_label_set_text(lbl_pr_caption, failed ? "FAILED" : finished ? "DONE" : paused ? "PAUSED"
                                          : !strcmp(gs, "PREPARE") ? "PREPARING" : "PRINTING");
        lv_obj_align(lbl_pr_caption, LV_ALIGN_TOP_MID, 0, L.ring_cy - 102);
        lv_label_set_text_fmt(lbl_pr_pct, "%d", pct);
        lv_obj_align(lbl_pr_pct, LV_ALIGN_TOP_MID, -8, L.ring_cy - 62);
        lv_obj_align_to(lbl_pr_pct_sym, lbl_pr_pct, LV_ALIGN_OUT_RIGHT_TOP, 4, 14);

        if (finished)      snprintf(buf, sizeof(buf), "ready to collect");
        else if (failed)   snprintf(buf, sizeof(buf), "check the printer");
        else               format_left(ps->remain_min, buf, sizeof(buf));
        lv_label_set_text(lbl_pr_line1, buf);
        lv_obj_align(lbl_pr_line1, LV_ALIGN_TOP_MID, 0, L.ring_cy + 32);

        if (ps->total_layer > 0) snprintf(buf2, sizeof(buf2), "Layer %d / %d", ps->layer, ps->total_layer);
        lv_label_set_text(lbl_pr_line2, buf2);
        lv_label_set_text(lbl_pr_task, ps->task);
    } else {
        lv_arc_set_value(arc_print, 0);
        printer_show_word("PRINTER", "Idle", buf2);   // temps under the word
    }
    lv_obj_align(lbl_pr_line2, LV_ALIGN_TOP_MID, 0, L.ring_cy + 68);

    for (int i = 0; i < PRINTER_TRAYS; i++) {
        lv_obj_t* d = pr_dots[i];
        bool show = ps->has_report && i < ps->tray_count;
        if (!show) { lv_obj_add_flag(d, LV_OBJ_FLAG_HIDDEN); continue; }
        lv_obj_clear_flag(d, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(d, lv_color_hex(ps->tray_rgb[i]), 0);
        lv_obj_set_style_bg_opa(d, ps->tray_loaded[i] ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        bool active = (i == ps->tray_now) && (running || paused);
        lv_obj_set_style_border_color(d, active ? COL_TEXT : COL_DIM, 0);
        lv_obj_set_style_border_opa(d, active ? LV_OPA_COVER : LV_OPA_50, 0);
        lv_obj_set_style_border_width(d, active ? 4 : 2, 0);
    }
}

static void pulse_cb(void* obj, int32_t v) {
    lv_obj_set_style_arc_opa((lv_obj_t*)obj, (lv_opa_t)v, LV_PART_INDICATOR);
}

void ui_printer_event(void) {
    ui_hide_alert();
    ui_show_screen(SCREEN_PRINTER);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, arc_print);
    lv_anim_set_exec_cb(&a, pulse_cb);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_20);
    lv_anim_set_duration(&a, 500);
    lv_anim_set_playback_duration(&a, 500);
    lv_anim_set_repeat_count(&a, 10);
    lv_anim_start(&a);
}

void ui_update_printer(const PrinterState* ps) {
    pr_last = *ps;
    render_printer_page();
}

static void cm_render(void);
static void cm_open(void);
#ifdef BOARD_SIM
static void cm_sim_hook(void);
#endif

void ui_update_makerworld(const MakerWorldState* ms) {
    mw_last = *ms;
    cm_render();
#ifdef BOARD_SIM
    cm_sim_hook();
#endif
    mw_enabled = ms->link != MW_OFF;
    render_printer_page();
    if (current_screen == SCREEN_PRINTER) ui_show_screen(SCREEN_PRINTER);   // re-apply title visibility
}

void ui_makerworld_event(void) {
    ui_hide_alert();
    ui_show_screen(SCREEN_PRINTER);
}

// Envelope in the top-right corner, left of the battery: an outline + flap,
// lime with a count bubble while comments/replies are unread.
static void build_mw_mail(lv_obj_t* parent) {
    const int w = 40, h = 28;
    const int x = L.scr_w - L.margin - L.batt_w - 22 - w;
    const int y = L.batt_y + 6;
    mw_mail = lv_obj_create(parent);
    lv_obj_set_size(mw_mail, w, h);
    lv_obj_set_pos(mw_mail, x, y);
    lv_obj_set_style_bg_opa(mw_mail, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(mw_mail, 3, 0);
    lv_obj_set_style_radius(mw_mail, 4, 0);
    lv_obj_set_style_pad_all(mw_mail, 0, 0);
    lv_obj_clear_flag(mw_mail, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(mw_mail, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(mw_mail, LV_OBJ_FLAG_EVENT_BUBBLE);

    const int iw = w - 6;   // points are inside the 3px border
    mw_flap_pts[0] = {1, 1};
    mw_flap_pts[1] = {(lv_value_precise_t)(iw / 2), (lv_value_precise_t)(h / 2)};
    mw_flap_pts[2] = {(lv_value_precise_t)(iw - 1), 1};
    mw_mail_flap = lv_line_create(mw_mail);
    lv_line_set_points(mw_mail_flap, mw_flap_pts, 3);
    lv_obj_set_style_line_width(mw_mail_flap, 3, 0);
    lv_obj_set_style_line_rounded(mw_mail_flap, true, 0);
    lv_obj_set_pos(mw_mail_flap, 0, 0);

    mw_badge = lv_obj_create(parent);
    lv_obj_set_size(mw_badge, 26, 26);
    lv_obj_set_pos(mw_badge, x + w - 12, y - 14);
    lv_obj_set_style_radius(mw_badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(mw_badge, COL_BAMBU, 0);
    lv_obj_set_style_bg_opa(mw_badge, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(mw_badge, COL_BG, 0);
    lv_obj_set_style_border_width(mw_badge, 3, 0);
    lv_obj_set_style_pad_all(mw_badge, 0, 0);
    lv_obj_clear_flag(mw_badge, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(mw_badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(mw_badge, LV_OBJ_FLAG_EVENT_BUBBLE);
    lbl_mw_badge = lv_label_create(mw_badge);
    lv_obj_set_style_text_font(lbl_mw_badge, &font_styrene_14, 0);
    lv_obj_set_style_text_color(lbl_mw_badge, COL_BG, 0);
    lv_obj_center(lbl_mw_badge);

    lv_obj_add_flag(mw_mail, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(mw_badge, LV_OBJ_FLAG_HIDDEN);
}

// Combined layout geometry (480x480 ring boards)
static const int CB_RING_D = 250, CB_RING_W = 18, CB_CY = 206;
static const int CB_SMALL_D = 128, CB_AVATAR = 44;

// 999 → "999", 5230 → "5.2K", 12400 → "12K", 1250000 → "1.3M"
static void fmt_count(int n, char* buf, size_t len) {
    if (n < 1000)            snprintf(buf, len, "%d", n);
    else if (n < 10000)      snprintf(buf, len, "%d.%dK", n / 1000, (n % 1000) / 100);
    else if (n < 1000000)    snprintf(buf, len, "%dK", n / 1000);
    else                     snprintf(buf, len, "%d.%dM", n / 1000000, (n % 1000000) / 100000);
    size_t l = strlen(buf);   // "5.0K" → "5K"
    if (l > 3 && buf[l - 3] == '.' && buf[l - 2] == '0') { buf[l - 3] = buf[l - 1]; buf[l - 2] = '\0'; }
}

// Stat icons, A8 (tinted by image_recolor). [kind][0] = 32 px row, [kind][1] = 24 px ring
enum { IC_DOWNLOAD, IC_PRINT, IC_BOOST, IC_POINTS, IC_COUNT };
static lv_image_dsc_t stat_icon_dsc[IC_COUNT][2];
static const lv_image_dsc_t* stat_icon(int kind, bool small) {
    static bool ready = false;
    if (!ready) {
        const uint8_t* src[IC_COUNT][2] = {
            {stat_icon_download_32, stat_icon_download_24}, {stat_icon_print_32, stat_icon_print_24},
            {stat_icon_boost_32, stat_icon_boost_24},       {stat_icon_points_32, stat_icon_points_24}};
        for (int k = 0; k < IC_COUNT; k++)
            for (int z = 0; z < 2; z++) {
                int n = z ? 24 : 32;
                lv_image_dsc_t* d = &stat_icon_dsc[k][z];
                memset(d, 0, sizeof(*d));
                d->header.magic = LV_IMAGE_HEADER_MAGIC;
                d->header.cf = LV_COLOR_FORMAT_A8;
                d->header.w = n;
                d->header.h = n;
                d->header.stride = n;
                d->data = src[k][z];
                d->data_size = n * n;
            }
        ready = true;
    }
    return &stat_icon_dsc[kind][small ? 1 : 0];
}

static lv_obj_t* make_stat(lv_obj_t* parent, const lv_font_t* font) {
    lv_obj_t* l = make_ring_label(parent, font, COL_BAMBU);
    lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
    return l;
}

static void build_mw_widgets(lv_obj_t* parent) {
    build_mw_mail(parent);
    lbl_cb_status = make_ring_label(parent, &font_styrene_24, COL_TEXT);
    lv_obj_add_flag(lbl_cb_status, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < CB_STATS - 1; i++) {   // drawn first so the numbers sit on top
        cb_small_ring[i] = lv_arc_create(parent);
        lv_obj_set_size(cb_small_ring[i], CB_SMALL_D, CB_SMALL_D);
        lv_arc_set_bg_angles(cb_small_ring[i], 0, 360);
        lv_arc_set_value(cb_small_ring[i], 0);
        lv_obj_remove_style(cb_small_ring[i], NULL, LV_PART_KNOB);
        lv_obj_clear_flag(cb_small_ring[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(cb_small_ring[i], LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_set_style_arc_width(cb_small_ring[i], 6, LV_PART_MAIN);
        lv_obj_set_style_arc_width(cb_small_ring[i], 0, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(cb_small_ring[i], COL_BAMBU, LV_PART_MAIN);
        lv_obj_set_style_arc_opa(cb_small_ring[i], LV_OPA_40, LV_PART_MAIN);
        lv_obj_add_flag(cb_small_ring[i], LV_OBJ_FLAG_HIDDEN);
    }
    for (int i = 0; i < CB_STATS; i++) {
        lbl_cb_num[i] = make_stat(parent, &font_tiempos_84);
        lbl_cb_cap[i] = make_stat(parent, &font_styrene_20);
        img_cb_icon[i] = lv_image_create(parent);
        lv_obj_set_style_image_recolor(img_cb_icon[i], COL_BAMBU, 0);
        lv_obj_set_style_image_recolor_opa(img_cb_icon[i], LV_OPA_COVER, 0);
        lv_obj_clear_flag(img_cb_icon[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(img_cb_icon[i], LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_add_flag(img_cb_icon[i], LV_OBJ_FLAG_HIDDEN);
    }

    cb_avatar_wrap = lv_obj_create(parent);   // circle that clips the square avatar
    lv_obj_set_size(cb_avatar_wrap, CB_AVATAR, CB_AVATAR);
    lv_obj_set_style_radius(cb_avatar_wrap, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_clip_corner(cb_avatar_wrap, true, 0);
    lv_obj_set_style_border_width(cb_avatar_wrap, 0, 0);
    lv_obj_set_style_pad_all(cb_avatar_wrap, 0, 0);
    lv_obj_set_style_bg_color(cb_avatar_wrap, COL_PANEL, 0);
    lv_obj_clear_flag(cb_avatar_wrap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(cb_avatar_wrap, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(cb_avatar_wrap, LV_OBJ_FLAG_EVENT_BUBBLE);
    cb_avatar_img = lv_image_create(cb_avatar_wrap);
    lv_obj_center(cb_avatar_img);
    lv_obj_add_flag(cb_avatar_wrap, LV_OBJ_FLAG_HIDDEN);
    lbl_cb_name = make_ring_label(parent, &font_styrene_24, COL_TEXT);
    lv_label_set_long_mode(lbl_cb_name, LV_LABEL_LONG_DOT);
    lv_obj_add_flag(lbl_cb_name, LV_OBJ_FLAG_HIDDEN);
}

// The classic page and the combined layout share the arc, the AMS dots and
// most labels; each render puts them where its layout wants them.
static void set_ring_geometry(bool combo) {
    const int d = combo ? CB_RING_D : L.ring_d - 24;
    const int w = combo ? CB_RING_W : 28;
    const int cy = combo ? CB_CY : L.ring_cy;
    lv_obj_clear_flag(arc_print, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(arc_print, d, d);
    lv_obj_set_style_arc_width(arc_print, w, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc_print, w, LV_PART_INDICATOR);
    lv_obj_align(arc_print, LV_ALIGN_TOP_MID, 0, cy - d / 2);

    const int dot = combo ? 20 : 26, gap = combo ? 10 : 16;
    const int x0 = (L.scr_w - (PRINTER_TRAYS * dot + (PRINTER_TRAYS - 1) * gap)) / 2;
    const int y = combo ? cy + d / 2 - 28 : L.ring_cy + L.ring_d / 2 - 46;
    for (int i = 0; i < PRINTER_TRAYS; i++) {
        lv_obj_set_size(pr_dots[i], dot, dot);
        lv_obj_set_pos(pr_dots[i], x0 + i * (dot + gap), y);
    }

    // file name: wide strip at the bottom (classic) or inside the ring (combo)
    const lv_font_t* task_font = combo ? &font_styrene_16 : &font_styrene_20;
    lv_obj_set_style_text_font(lbl_pr_task, task_font, 0);
    lv_obj_set_width(lbl_pr_task, combo ? d - 2 * w - 40 : L.content_w - 40);
    lv_obj_set_height(lbl_pr_task, lv_font_get_line_height(task_font));   // one line: long names end in "..."
    lv_obj_set_style_text_font(lbl_pr_pct, combo ? &font_tiempos_84 : &font_tiempos_120, 0);

    lv_obj_t* classic_only[] = {lbl_pr_pct_sym, lbl_pr_line1};
    for (lv_obj_t* o : classic_only) if (combo) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    if (!combo) {
        for (lv_obj_t* o : cb_small_ring) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(cb_avatar_wrap, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(lbl_cb_name, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_style_arc_color(arc_print, COL_PANEL, LV_PART_MAIN);   // idle view tints it
    lv_obj_set_style_arc_opa(arc_print, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_t* combo_only[1 + 2 * CB_STATS] = {lbl_cb_status};
    for (int i = 0; i < CB_STATS; i++) { combo_only[1 + i] = lbl_cb_num[i]; combo_only[1 + CB_STATS + i] = lbl_cb_cap[i]; }
    for (lv_obj_t* o : combo_only) {
        if (combo) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
        else       lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
    if (!combo) for (lv_obj_t* o : img_cb_icon) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void render_combo(void);
static void count_anim_cb(void* var, int32_t v) {
    st_shown[(intptr_t)var] = v;
    render_combo();
}

// Text for a stat slot: what's on screen now (mid count-up or settled)
static void stat_text(int slot, int target, char* buf, size_t len) {
    if (st_target[slot] != target) {
        bool first = st_target[slot] < 0;
        st_target[slot] = target;
        if (first) {
            st_shown[slot] = target;
        } else {
            lv_anim_t a;
            lv_anim_init(&a);
            lv_anim_set_var(&a, (void*)(intptr_t)slot);
            lv_anim_set_exec_cb(&a, count_anim_cb);
            lv_anim_set_values(&a, st_shown[slot], target);
            lv_anim_set_duration(&a, 1200);
            lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
            lv_anim_start(&a);
        }
    }
    fmt_count(st_shown[slot], buf, len);
}

// A big number that must fit `max_w`: try each font, largest first
static void fit_number(lv_obj_t* lbl, const char* text, int max_w, const lv_font_t* const* fonts, int n) {
    lv_label_set_text(lbl, text);
    for (int i = 0; i < n; i++) {
        lv_obj_set_style_text_font(lbl, fonts[i], 0);
        lv_obj_update_layout(lbl);
        if (lv_obj_get_width(lbl) <= max_w) return;
    }
}

static void render_combo(void) {
    const PrinterState* ps = &pr_last;
    const MakerWorldState* ms = &mw_last;
    set_ring_geometry(true);
    char buf[48];
    const char* gs = ps->gcode_state;
    bool running  = !strcmp(gs, "RUNNING") || !strcmp(gs, "PREPARE");
    bool paused   = !strcmp(gs, "PAUSE");
    bool finished = !strcmp(gs, "FINISH");
    bool failed   = !strcmp(gs, "FAILED");
    // A printer sits in FINISH/FAILED until the next print starts; show the
    // result for a while, then hand the page back to the MakerWorld card.
    static uint32_t ended_at = 0;
    static bool was_ended = false;
    bool ended = finished || failed;
    if (ended && !was_ended) ended_at = lv_tick_get();
    was_ended = ended;
    bool result_fresh = ended && lv_tick_get() - ended_at < 15UL * 60UL * 1000UL;
    bool active   = ps->has_report && (running || paused || result_fresh);
    bool ok       = ms->has_data && ms->link != MW_EXPIRED;
    // Printer idle and MakerWorld numbers in hand: the page becomes a MakerWorld card
    bool idle_card = !active && ps->has_report && ok;

    const int left = L.margin + 6 + BAMBU_LOGO_W + 8;
    const int right = L.scr_w - L.margin - L.batt_w - 22 - 40 - 10;   // envelope's left edge
    const int mid = (left + right) / 2;

    // ---- title slot: avatar + name (idle card) or print status
    int aw = 0, ah = 0;
    const uint8_t* av = makerworld_avatar(&aw, &ah);
    if (idle_card) {
        lv_obj_add_flag(lbl_cb_status, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(lbl_cb_name, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(lbl_cb_name, ms->name[0] ? ms->name : "MakerWorld");
        lv_obj_set_width(lbl_cb_name, LV_SIZE_CONTENT);
        lv_obj_update_layout(lbl_cb_name);
        const int gap = 10;
        int name_w = lv_obj_get_width(lbl_cb_name);
        int max_name = right - left - (av ? CB_AVATAR + gap : 0);
        if (name_w > max_name) { name_w = max_name; lv_obj_set_width(lbl_cb_name, name_w); }
        int total = (av ? CB_AVATAR + gap : 0) + name_w;
        int x = mid - total / 2;
        if (av) {
            if (ms->avatar_seq != cb_avatar_seq) {
                cb_avatar_seq = ms->avatar_seq;
                memset(&cb_avatar_dsc, 0, sizeof(cb_avatar_dsc));
                cb_avatar_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
                cb_avatar_dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
                cb_avatar_dsc.header.w = aw;
                cb_avatar_dsc.header.h = ah;
                cb_avatar_dsc.header.stride = aw * 4;
                cb_avatar_dsc.data = av;
                cb_avatar_dsc.data_size = aw * ah * 4;
                lv_image_set_src(cb_avatar_img, &cb_avatar_dsc);   // fetched at CB_AVATAR px: no scaling
                lv_obj_center(cb_avatar_img);
            }
            lv_obj_clear_flag(cb_avatar_wrap, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(cb_avatar_wrap, x, L.batt_y + 22 - CB_AVATAR / 2);
            x += CB_AVATAR + gap;
        } else {
            lv_obj_add_flag(cb_avatar_wrap, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_pos(lbl_cb_name, x, L.batt_y + 10);
    } else {
        lv_obj_add_flag(cb_avatar_wrap, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(lbl_cb_name, LV_OBJ_FLAG_HIDDEN);
        lv_color_t st_col = COL_TEXT;
        if (ps->link == PRINTER_UNCONFIGURED)     { snprintf(buf, sizeof(buf), "Printer not set up"); st_col = COL_DIM; }
        else if (ps->link == PRINTER_AUTH_FAILED) { snprintf(buf, sizeof(buf), ps->cloud ? "Sign in again" : "Check access code"); st_col = COL_RED; }
        else if (ps->link == PRINTER_NO_DATA)     { snprintf(buf, sizeof(buf), ps->cloud ? "Printer off?" : "Check serial number"); st_col = COL_RED; }
        else if (ps->link == PRINTER_NO_PRINTER)  { snprintf(buf, sizeof(buf), "No printer on account"); st_col = COL_RED; }
        else if (!ps->has_report)                 { snprintf(buf, sizeof(buf), "Connecting"); st_col = COL_DIM; }
        else if (failed)                          { snprintf(buf, sizeof(buf), "Check the printer"); st_col = COL_RED; }
        else if (finished)                        { snprintf(buf, sizeof(buf), "Ready to collect"); st_col = COL_BAMBU; }
        else if (running || paused)               format_left(ps->remain_min, buf, sizeof(buf));
        else                                      { snprintf(buf, sizeof(buf), "Printer idle"); st_col = COL_DIM; }
        lv_obj_clear_flag(lbl_cb_status, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(lbl_cb_status, buf);
        lv_obj_set_style_text_font(lbl_cb_status, strlen(buf) > 15 ? &font_styrene_20 : &font_styrene_24, 0);
        lv_obj_set_style_text_color(lbl_cb_status, st_col, 0);
        lv_obj_update_layout(lbl_cb_status);
        lv_obj_set_pos(lbl_cb_status, mid - lv_obj_get_width(lbl_cb_status) / 2, L.batt_y + 10);
    }

    // ---- stats (slot values drive the count-up)
    // left to right the way points come in: downloads → prints → boosts → points.
    // The last slot is the headline the idle card puts in the big ring.
    int sl[CB_STATS], icon[CB_STATS];
    int n = 0;
    sl[n] = ST_DOWNLOADS; icon[n++] = IC_DOWNLOAD;
    sl[n] = ST_PRINTS;    icon[n++] = IC_PRINT;
    if (ms->has_points) {
        sl[n] = ST_BOOSTS; icon[n++] = IC_BOOST;
        sl[n] = ST_POINTS; icon[n++] = IC_POINTS;
    }
    const int head = n - 1;
    for (int i = 0; i < CB_STATS; i++) {
        lv_obj_add_flag(lbl_cb_cap[i], LV_OBJ_FLAG_HIDDEN);
        if (i < n) { lv_obj_clear_flag(lbl_cb_num[i], LV_OBJ_FLAG_HIDDEN); lv_obj_clear_flag(img_cb_icon[i], LV_OBJ_FLAG_HIDDEN); }
        else       { lv_obj_add_flag(lbl_cb_num[i], LV_OBJ_FLAG_HIDDEN);   lv_obj_add_flag(img_cb_icon[i], LV_OBJ_FLAG_HIDDEN); }
    }
    const int val[ST_COUNT] = {ms->points, ms->boosts, ms->prints, ms->downloads};
    char txt[CB_STATS][16];
    for (int i = 0; i < n; i++) {
        if (ok) stat_text(sl[i], val[sl[i]], txt[i], sizeof(txt[i]));
        else    strcpy(txt[i], "0");
    }

    // ---- ring
    int pct = !active ? 0 : finished ? 100 : ps->pct;
    lv_color_t col = failed ? COL_RED : paused ? COL_DIM : COL_BAMBU;
    lv_arc_set_value(arc_print, pct);
    lv_obj_set_style_arc_color(arc_print, col, LV_PART_INDICATOR);
    lv_label_set_text(lbl_pr_line2, "");
    lv_label_set_text(lbl_pr_task, "");
    const int inner = CB_RING_D - 2 * CB_RING_W - 24;
    if (active) {
        lv_obj_add_flag(lbl_pr_word, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(lbl_pr_pct, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_text_color(lbl_pr_caption, col, 0);
        lv_label_set_text(lbl_pr_caption, failed ? "FAILED" : finished ? "DONE" : paused ? "PAUSED"
                                          : !strcmp(gs, "PREPARE") ? "PREPARING" : "PRINTING");
        lv_obj_align(lbl_pr_caption, LV_ALIGN_TOP_MID, 0, CB_CY - 74);
        lv_obj_set_style_text_color(lbl_pr_pct, COL_TEXT, 0);
        snprintf(buf, sizeof(buf), "%d%%", pct);
        static const lv_font_t* const pct_fonts[] = {&font_tiempos_84, &font_tiempos_56};
        fit_number(lbl_pr_pct, buf, inner - 10, pct_fonts, 2);   // "100%" steps down a size
        lv_obj_align(lbl_pr_pct, LV_ALIGN_TOP_MID, 0, CB_CY - 50);
        if (ps->total_layer > 0) {
            snprintf(buf, sizeof(buf), "Layer %d / %d", ps->layer, ps->total_layer);
            lv_label_set_text(lbl_pr_line2, buf);
        }
        lv_obj_align(lbl_pr_line2, LV_ALIGN_TOP_MID, 0, CB_CY + 22);
        lv_label_set_text(lbl_pr_task, ps->task);
        lv_obj_align(lbl_pr_task, LV_ALIGN_TOP_MID, 0, CB_CY + 44);
    } else if (idle_card) {
        // the ring stays as a frame (tinted lime) around the headline number
        lv_obj_set_style_arc_color(arc_print, COL_BAMBU, LV_PART_MAIN);
        lv_obj_set_style_arc_opa(arc_print, LV_OPA_40, LV_PART_MAIN);
        lv_obj_add_flag(lbl_pr_word, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(lbl_pr_pct, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_text_color(lbl_pr_caption, COL_DIM, 0);
        lv_label_set_text(lbl_pr_caption, ms->has_points ? "POINTS" : "PRINTS");
        lv_obj_align(lbl_pr_caption, LV_ALIGN_TOP_MID, 0, CB_CY - 70);
        lv_obj_set_style_text_color(lbl_pr_pct, COL_BAMBU, 0);
        static const lv_font_t* const big[] = {&font_tiempos_120, &font_tiempos_84};
        fit_number(lbl_pr_pct, txt[head], inner, big, 2);
        int h = lv_obj_get_height(lbl_pr_pct);
        lv_obj_align(lbl_pr_pct, LV_ALIGN_TOP_MID, 0, CB_CY - h / 2 + 8);
        if (ms->has_points) {
            // the ring fills toward the next $40 gift card
            int p = ms->points < 0 ? 0 : ms->points;
            lv_arc_set_value(arc_print, p >= GIFT_CARD_POINTS ? 100 : p * 100 / GIFT_CARD_POINTS);
            if (p >= GIFT_CARD_POINTS) snprintf(buf, sizeof(buf), "$40 card ready");
            else                       snprintf(buf, sizeof(buf), "%d to $40", GIFT_CARD_POINTS - p);
            lv_label_set_text(lbl_pr_line2, buf);
            lv_obj_align(lbl_pr_line2, LV_ALIGN_TOP_MID, 0, CB_CY + 64);
        }
    } else {
        lv_obj_add_flag(lbl_pr_pct, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(lbl_pr_word, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_text_color(lbl_pr_caption, COL_DIM, 0);
        lv_label_set_text(lbl_pr_caption, "PRINTER");
        lv_obj_align(lbl_pr_caption, LV_ALIGN_TOP_MID, 0, CB_CY - 52);
        lv_obj_set_style_text_font(lbl_pr_word, &font_tiempos_56, 0);
        lv_label_set_text(lbl_pr_word, ps->link == PRINTER_AUTH_FAILED ? "Code?" : ps->link == PRINTER_NO_DATA ? "No data"
                                     : ps->link == PRINTER_NO_PRINTER ? "None" : !ps->has_report ? "..." : "Idle");
        lv_obj_align(lbl_pr_word, LV_ALIGN_TOP_MID, 0, CB_CY - 22);
    }

    // ---- bottom stats
    if (idle_card) {
        // the headline lives in the big ring; the rest sit in small rings along the bottom
        lv_obj_add_flag(lbl_cb_num[head], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(img_cb_icon[head], LV_OBJ_FLAG_HIDDEN);
        const int rings = n - 1;
        const int ry = CB_CY + CB_RING_D / 2 + 4 + CB_SMALL_D / 2 - 18;   // ring centre y
        static const lv_font_t* const small[] = {&font_tiempos_56, &font_tiempos_34};
        for (int k = 0; k < CB_STATS - 1; k++) {
            if (k >= rings) { lv_obj_add_flag(cb_small_ring[k], LV_OBJ_FLAG_HIDDEN); continue; }
            // one ring: centre, under the big ring's gap; two: both corners; three: corners + centre
            const int edge_l = CB_SMALL_D / 2 + 14, edge_r = L.scr_w - CB_SMALL_D / 2 - 14;
            int rx = rings == 1 ? L.scr_w / 2 : edge_l + (edge_r - edge_l) * k / (rings - 1);
            int i = k;
            lv_obj_clear_flag(cb_small_ring[k], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(cb_small_ring[k], rx - CB_SMALL_D / 2, ry - CB_SMALL_D / 2);
            lv_obj_set_style_opa(lbl_cb_num[i], LV_OPA_COVER, 0);
            fit_number(lbl_cb_num[i], txt[i], CB_SMALL_D - 30, small, 2);
            lv_image_set_src(img_cb_icon[i], stat_icon(icon[i], true));
            lv_obj_set_style_image_recolor(img_cb_icon[i], COL_DIM, 0);
            int nh = lv_obj_get_height(lbl_cb_num[i]);
            lv_obj_set_pos(lbl_cb_num[i], rx - lv_obj_get_width(lbl_cb_num[i]) / 2, ry - nh / 2 - 10);
            lv_obj_set_pos(img_cb_icon[i], rx - 12, ry + nh / 2 - 8);
        }
    } else {
        for (lv_obj_t* o : cb_small_ring) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
        const int top = CB_CY + CB_RING_D / 2 + 4;
        const int col = (L.scr_w - 12) / n;          // 6 px clear of each panel edge
        const int col_w = col - 12;                  // and of the neighbours
        static const lv_font_t* const row[] = {&font_tiempos_84, &font_tiempos_56};
        // one size for the whole row: the widest number decides
        const lv_font_t* row_font = row[0];
        for (int i = 0; i < n; i++) {
            fit_number(lbl_cb_num[i], txt[i], col_w, row, 2);
            if (lv_obj_get_style_text_font(lbl_cb_num[i], LV_PART_MAIN) != row[0]) row_font = row[1];
        }
        for (int i = 0; i < n; i++) {
            int cx = 6 + col * i + col / 2;
            lv_obj_set_style_opa(lbl_cb_num[i], ok ? LV_OPA_COVER : LV_OPA_30, 0);
            lv_obj_set_style_text_font(lbl_cb_num[i], row_font, 0);
            lv_obj_update_layout(lbl_cb_num[i]);
            int ny = lv_obj_get_style_text_font(lbl_cb_num[i], LV_PART_MAIN) == &font_tiempos_84 ? top : top + 16;
            lv_obj_set_pos(lbl_cb_num[i], cx - lv_obj_get_width(lbl_cb_num[i]) / 2, ny);
            if (i == head && ms->link == MW_EXPIRED) {   // a word, not an icon: this one needs reading
                lv_obj_add_flag(img_cb_icon[i], LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(lbl_cb_cap[i], LV_OBJ_FLAG_HIDDEN);
                lv_label_set_text(lbl_cb_cap[i], "sign in again");
                lv_obj_set_style_text_font(lbl_cb_cap[i], &font_styrene_16, 0);
                lv_obj_set_style_text_color(lbl_cb_cap[i], COL_RED, 0);
                lv_obj_update_layout(lbl_cb_cap[i]);
                lv_obj_set_pos(lbl_cb_cap[i], cx - lv_obj_get_width(lbl_cb_cap[i]) / 2, top + 80);
            } else {
                lv_image_set_src(img_cb_icon[i], stat_icon(icon[i], false));
                lv_obj_set_style_image_recolor(img_cb_icon[i], COL_BAMBU, 0);
                lv_obj_set_pos(img_cb_icon[i], cx - 16, top + 78);
            }
        }
    }

    // ---- AMS dots sit in the ring's bottom gap; the idle card doesn't need them
    for (int i = 0; i < PRINTER_TRAYS; i++) {
        lv_obj_t* d = pr_dots[i];
        bool show = ps->has_report && i < ps->tray_count && !idle_card;
        if (!show) { lv_obj_add_flag(d, LV_OBJ_FLAG_HIDDEN); continue; }
        lv_obj_clear_flag(d, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(d, lv_color_hex(ps->tray_rgb[i]), 0);
        lv_obj_set_style_bg_opa(d, ps->tray_loaded[i] ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        bool on = (i == ps->tray_now) && (running || paused);
        lv_obj_set_style_border_color(d, on ? COL_TEXT : COL_DIM, 0);
        lv_obj_set_style_border_opa(d, on ? LV_OPA_COVER : LV_OPA_50, 0);
        lv_obj_set_style_border_width(d, on ? 4 : 2, 0);
    }
}

// Envelope: points mode only (public mode has no unread count)
static void mw_render_mail(void) {
    const MakerWorldState* ms = &mw_last;
    bool show = ms->link != MW_OFF && ms->has_points && ms->has_data;
    if (!show) {
        lv_obj_add_flag(mw_mail, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(mw_badge, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    bool unread = ms->new_comments > 0;
    lv_color_t c = unread ? COL_BAMBU : COL_DIM;
    lv_obj_set_style_border_color(mw_mail, c, 0);
    lv_obj_set_style_border_opa(mw_mail, unread ? LV_OPA_COVER : LV_OPA_60, 0);
    lv_obj_set_style_line_color(mw_mail_flap, c, 0);
    lv_obj_set_style_line_opa(mw_mail_flap, unread ? LV_OPA_COVER : LV_OPA_60, 0);
    lv_obj_clear_flag(mw_mail, LV_OBJ_FLAG_HIDDEN);
    if (unread) {
        lv_label_set_text_fmt(lbl_mw_badge, "%d", ms->new_comments > 9 ? 9 : ms->new_comments);
        lv_obj_center(lbl_mw_badge);
        lv_obj_clear_flag(mw_badge, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(mw_badge, LV_OBJ_FLAG_HIDDEN);
    }
}

// ---- Comment card: tap the envelope. Newest comment needing an answer, plus
// quick replies. A reply needs two taps on the same button within 4 s; nothing
// is ever sent on its own.
static lv_obj_t* cm_card = nullptr;
static lv_obj_t* lbl_cm_head;
static lv_obj_t* lbl_cm_who;
static lv_obj_t* lbl_cm_model;
static lv_obj_t* lbl_cm_text;
static lv_obj_t* cm_btn[MW_REPLIES];
static lv_obj_t* lbl_cm_btn[MW_REPLIES];
static int cm_armed = -1;
static uint32_t cm_armed_at = 0;
static uint32_t cm_touched_at = 0;   // last tap on the card; it closes CM_CLOSE_MS after
static lv_timer_t* cm_timer = nullptr;
static const uint32_t CM_CLOSE_MS = 45000;
static const uint32_t CM_CONFIRM_MS = 4000;

static void cm_close(void) {
    if (!cm_card) return;
    lv_obj_add_flag(cm_card, LV_OBJ_FLAG_HIDDEN);
    cm_armed = -1;
    if (cm_timer) lv_timer_pause(cm_timer);
}

static void cm_render(void);

static void cm_btn_cb(lv_event_t* e) {
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    cm_touched_at = lv_tick_get();
    const MakerWorldState* ms = &mw_last;
    if (ms->reply_state == MW_REPLY_SENDING && ms->reply_item == ms->comment.item_id) return;
    if (cm_armed == i && lv_tick_elaps(cm_armed_at) < CM_CONFIRM_MS) {
        cm_armed = -1;
        mw_last.reply_state = MW_REPLY_SENDING;   // shown at once; the task confirms
        mw_last.reply_item = ms->comment.item_id;
        makerworld_send_reply(i);
    } else {
        cm_armed = i;
        cm_armed_at = lv_tick_get();
    }
    cm_render();
}

static void cm_bg_cb(lv_event_t* e) { (void)e; cm_close(); }
static void cm_timer_cb(lv_timer_t* t) {   // every second while the card is open
    (void)t;
    if (cm_armed >= 0 && lv_tick_elaps(cm_armed_at) >= CM_CONFIRM_MS) { cm_armed = -1; cm_render(); }
    if (cm_armed < 0 && lv_tick_elaps(cm_touched_at) >= CM_CLOSE_MS) cm_close();
}

static lv_obj_t* cm_label(const lv_font_t* f, lv_color_t c, int y, int h) {
    lv_obj_t* l = lv_label_create(cm_card);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    lv_obj_set_width(l, L.scr_w - 100);
    if (h) { lv_obj_set_height(l, h); lv_label_set_long_mode(l, LV_LABEL_LONG_DOT); }
    else lv_label_set_long_mode(l, LV_LABEL_LONG_DOT), lv_obj_set_height(l, lv_font_get_line_height(f));
    lv_obj_set_pos(l, 50, y);
    return l;
}

static void cm_build(void) {
    cm_card = lv_obj_create(printer_container);
    lv_obj_remove_style_all(cm_card);
    lv_obj_set_size(cm_card, L.scr_w, L.scr_h);
    lv_obj_set_style_bg_color(cm_card, COL_BG, 0);
    lv_obj_set_style_bg_opa(cm_card, LV_OPA_COVER, 0);
    lv_obj_clear_flag(cm_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(cm_card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(cm_card, cm_bg_cb, LV_EVENT_CLICKED, NULL);
    int y = L.scr_h / 2 - 180;
    lbl_cm_head  = cm_label(&font_styrene_16, COL_BAMBU, y, 0);
    lv_obj_set_style_text_letter_space(lbl_cm_head, 2, 0);
    lbl_cm_who   = cm_label(&font_styrene_20, COL_TEXT, y + 28, 0);
    lbl_cm_model = cm_label(&font_styrene_16, COL_DIM, y + 56, 0);
    lbl_cm_text  = cm_label(&font_styrene_20, COL_TEXT, y + 88, 4 * lv_font_get_line_height(&font_styrene_20));
    int by = y + 88 + 4 * lv_font_get_line_height(&font_styrene_20) + 18;
    for (int i = 0; i < MW_REPLIES; i++) {
        lv_obj_t* b = lv_obj_create(cm_card);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, L.scr_w - 100, 46);
        lv_obj_set_pos(b, 50, by + i * 54);
        lv_obj_set_style_radius(b, 23, 0);
        lv_obj_set_style_border_width(b, 2, 0);
        lv_obj_set_style_border_color(b, COL_BAMBU, 0);
        lv_obj_set_style_bg_color(b, COL_BAMBU, 0);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(b, cm_btn_cb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
        lv_obj_t* l = lv_label_create(b);
        lv_obj_set_style_text_font(l, &font_styrene_20, 0);
        lv_obj_set_width(l, L.scr_w - 140);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_height(l, lv_font_get_line_height(&font_styrene_20));
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(l);
        cm_btn[i] = b;
        lbl_cm_btn[i] = l;
    }
    cm_timer = lv_timer_create(cm_timer_cb, 1000, NULL);
    lv_timer_pause(cm_timer);
}

// The fonts are ASCII only: fold common punctuation, drop the rest.
// Returns false when nothing readable is left (e.g. a comment all in Chinese).
static bool ascii_fold(const char* in, char* out, size_t n) {
    size_t o = 0;
    bool any = false;
    const uint8_t* p = (const uint8_t*)in;
    while (*p && o + 4 < n) {
        if (*p < 0x80) { out[o++] = (char)*p; if (*p > ' ') any = true; p++; continue; }
        uint32_t cp = 0;
        int len = (*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3 : (*p & 0xF8) == 0xF0 ? 4 : 1;
        cp = len == 2 ? *p & 0x1F : len == 3 ? *p & 0x0F : len == 4 ? *p & 0x07 : 0;
        for (int i = 1; i < len && p[i]; i++) cp = (cp << 6) | (p[i] & 0x3F);
        for (int i = 0; i < len && *p; i++) p++;
        const char* rep = nullptr;
        switch (cp) {
            case 0x2018: case 0x2019: case 0x2032: rep = "'"; break;
            case 0x201C: case 0x201D: case 0x2033: rep = "\""; break;
            case 0x2013: case 0x2014: rep = "-"; break;
            case 0x2026: rep = "..."; break;
            case 0x00A0: rep = " "; break;
            case 0x00B0: rep = " deg"; break;
        }
        if (rep) { while (*rep && o + 1 < n) out[o++] = *rep++; }
        else if (o && out[o - 1] != ' ') out[o++] = ' ';   // emoji / other scripts: a gap, not a box
    }
    out[o] = 0;
    return any;
}

static void format_age(int64_t created, char* out, size_t n) {
    time_t now = time(nullptr);
    if (now < 1700000000 || !created || now < created) { out[0] = 0; return; }
    long m = (long)((now - created) / 60);
    if (m < 60)            snprintf(out, n, "  -  %ldm ago", m);
    else if (m < 48 * 60)  snprintf(out, n, "  -  %ldh ago", m / 60);
    else                   snprintf(out, n, "  -  %ldd ago", m / 1440);
}

static void cm_render(void) {
    if (!cm_card || lv_obj_has_flag(cm_card, LV_OBJ_FLAG_HIDDEN)) return;
    const MakerWorldState* ms = &mw_last;
    const MwComment* c = &ms->comment;
    if (!c->valid) { cm_close(); return; }
    bool this_one = ms->reply_item == c->item_id;
    int rs = this_one ? ms->reply_state : MW_REPLY_NONE;
    const char* head = rs == MW_REPLY_SENDING ? "SENDING..."
                     : rs == MW_REPLY_SENT ? "REPLY SENT"
                     : rs == MW_REPLY_FAILED ? "NOT SENT - TRY AGAIN LATER"
                     : rs == MW_REPLY_LIMIT ? "NOT SENT - 3 AN HOUR MAX"
                     : rs == MW_REPLY_NEEDS_POINTS ? "SIGN IN WITH POINTS MODE TO REPLY"
                     : c->answered ? "LATEST COMMENT" : c->is_reply ? "NEW REPLY" : "NEW COMMENT";
    lv_label_set_text(lbl_cm_head, head);
    lv_obj_set_style_text_color(lbl_cm_head, rs == MW_REPLY_FAILED || rs == MW_REPLY_LIMIT || rs == MW_REPLY_NEEDS_POINTS ? COL_RED
                                             : c->answered && rs == MW_REPLY_NONE ? COL_DIM : COL_BAMBU, 0);
    char age[24], name[40], buf[96], text[sizeof(c->text) + 8];
    format_age(c->created, age, sizeof(age));
    if (!ascii_fold(c->author, name, sizeof(name))) strcpy(name, "Someone");
    snprintf(buf, sizeof(buf), "%s%s", name, age);
    lv_label_set_text(lbl_cm_who, buf);
    char model[sizeof(c->model)];
    ascii_fold(c->model, model, sizeof(model));
    snprintf(buf, sizeof(buf), "on %s", model);
    lv_label_set_text(lbl_cm_model, buf);
    if (!ascii_fold(c->text, text, sizeof(text))) strcpy(text, "(written in a script this screen can't show - open MakerWorld to read it)");
    lv_label_set_text(lbl_cm_text, text);
    bool can_send = rs != MW_REPLY_SENDING && rs != MW_REPLY_SENT;
    for (int i = 0; i < MW_REPLIES; i++) {
        bool armed = cm_armed == i;
        bool on = can_send && ms->replies[i][0];
        if (!ms->replies[i][0]) lv_obj_add_flag(cm_btn[i], LV_OBJ_FLAG_HIDDEN); else lv_obj_clear_flag(cm_btn[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_opa(cm_btn[i], armed ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_opa(cm_btn[i], on ? LV_OPA_COVER : LV_OPA_30, 0);
        lv_obj_set_style_text_color(lbl_cm_btn[i], armed ? COL_BG : on ? COL_TEXT : COL_DIM, 0);
        char rb[72];
        ascii_fold(ms->replies[i], rb, sizeof(rb));
        lv_label_set_text(lbl_cm_btn[i], armed ? "Tap again to send" : rb);
        if (on) lv_obj_add_flag(cm_btn[i], LV_OBJ_FLAG_CLICKABLE); else lv_obj_clear_flag(cm_btn[i], LV_OBJ_FLAG_CLICKABLE);
    }
}

void ui_toggle_comments(void) {
    if (cm_card && !lv_obj_has_flag(cm_card, LV_OBJ_FLAG_HIDDEN)) cm_close();
    else cm_open();
}

static void cm_open(void) {
    if (!mw_last.comment.valid) return;
    if (!cm_card) cm_build();
    cm_armed = -1;
    lv_obj_clear_flag(cm_card, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(cm_card);
    cm_touched_at = lv_tick_get();
    lv_timer_resume(cm_timer);
    cm_render();
}

#ifdef BOARD_SIM
// SIM_OPEN_COMMENT=1 opens the comment card at start (2 = with reply 1 armed)
static void cm_sim_hook(void) {
    static bool done = false;
    if (done || !getenv("SIM_OPEN_COMMENT") || !mw_last.comment.valid || !printer_container) return;
    done = true;
    cm_open();
    if (atoi(getenv("SIM_OPEN_COMMENT")) == 2) { cm_armed = 0; cm_armed_at = lv_tick_get(); cm_render(); }
}
#endif

// Tap landed in the envelope's corner? The top-right quarter of the top bar
// counts: the icon itself is smaller than a fingertip, and a stand may cover its edge.
static bool cm_hit_mail(lv_point_t p) {
    if (!mw_mail || lv_obj_has_flag(mw_mail, LV_OBJ_FLAG_HIDDEN) || !mw_last.comment.valid) return false;
    lv_area_t a;
    lv_obj_get_coords(mw_mail, &a);
    return p.x >= a.x1 - 60 && p.y <= a.y2 + 50;
}

// ======== Public API ========

void ui_init(void) {
    compute_layout(board_caps());

    lv_obj_t* scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, COL_BG, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);   // the burn-in drift pushes pages a few px off-screen; no scrollbar for that

#ifndef BOARD_HAS_PSRAM
    // Static corner mascot (see clawd_still.h) — the animated one needs PSRAM.
    if (L.small_icons) init_icon_dsc_rgb565a8(&logo_dsc, CLAWD_STILL_SMALL_W, CLAWD_STILL_SMALL_H, clawd_still_small_data);
    else               init_icon_dsc_rgb565a8(&logo_dsc, CLAWD_STILL_W, CLAWD_STILL_H, clawd_still_data);
#endif
    init_battery_icons();

    init_usage_screen(scr);
    if (L.ring) build_printer_screen(scr);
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

    init_alert();
}

void ui_update(const UsageData* data) {
    if (!data->valid) return;
    data_ok = data->ok;
    if (!data->ok) return;          // a {"ok":false} "no data" beat → fall through to idle, keep last numbers
    last_data_ms = lv_tick_get();   // a real usage update just landed
    data_received = true;

    if (data->clock_epoch > 0) {    // daemon supplied wall-clock time → drive the title clock
        clock_base_epoch = data->clock_epoch;
        clock_base_ms = last_data_ms;
        clock_fmt = data->clock_fmt;
    } else if (clock_base_epoch != 0) {   // clock turned off daemon-side → revert title to "Usage"
        clock_base_epoch = 0;
        clock_last_min = -1;
        lv_label_set_text(lbl_title, "Usage");
    }

    if (L.ring) {
        show_ring(!data->enterprise);
        if (!data->enterprise) { update_ring(data); return; }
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
    } else {
        int w_pct = (int)(data->weekly_pct + 0.5f);
        lv_label_set_text_fmt(lbl_weekly_pct, "%d%%", w_pct);
        lv_bar_set_value(bar_weekly, w_pct, LV_ANIM_ON);
        lv_obj_set_style_bg_color(bar_weekly, pct_color(data->weekly_pct), LV_PART_INDICATOR);
        format_reset_time(data->weekly_reset_mins, buf, sizeof(buf));
        lv_label_set_text(lbl_weekly_reset, buf);
    }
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

// Always-on AMOLED: nudge the printer page a few pixels every 2 minutes so
// static numbers don't burn in. Too small and slow to notice.
static void burn_in_shift(void) {
    static const int8_t path[][2] = {{0,0},{3,0},{3,3},{0,3},{-3,3},{-3,0},{-3,-3},{0,-3},{3,-3}};
    static uint32_t last = 0;
    static uint8_t k = 0;
    if (!printer_container || lv_tick_get() - last < 120000) return;
    last = lv_tick_get();
    k = (k + 1) % (sizeof(path) / sizeof(path[0]));
    lv_obj_set_pos(printer_container, path[k][0], path[k][1]);
}

void ui_tick_anim(void) {
    burn_in_shift();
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

    if (alert_active) return;          // the status line holds the alert message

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

// Printer-only build: a tap fades the always-on panel to black (the next tap
// wakes it, see idle.cpp). Drags are ignored.
static lv_point_t press_at;
static void swipe_tap_cb(lv_event_t* e) {
    lv_indev_t* in = lv_indev_active();
    if (!in) return;
    lv_point_t p;
    lv_indev_get_point(in, &p);
    if (lv_event_get_code(e) == LV_EVENT_PRESSED) { press_at = p; return; }
    int dx = p.x - press_at.x, dy = p.y - press_at.y;
    // Tap the envelope corner: comments. Tap the logo corner: screen off.
    // Anywhere else does nothing, so a stray touch never blanks the screen.
    if (abs(dx) < 20 && abs(dy) < 20) {
        if (cm_card && !lv_obj_has_flag(cm_card, LV_OBJ_FLAG_HIDDEN)) return;
        if (cm_hit_mail(p)) { cm_open(); return; }
        if (p.x < L.scr_w / 4 && p.y < L.batt_y + 70) idle_sleep_now();
    }
}

static void global_click_cb(lv_event_t* e) {
    (void)e;
#ifdef PRINTER_ONLY
    return;   // taps are swipe_tap_cb's in this build
#endif
    if (current_screen == SCREEN_SPLASH)                         ui_show_screen(SCREEN_USAGE);
    else if (current_screen == SCREEN_USAGE && printer_container) ui_show_screen(SCREEN_PRINTER);
    else                                                          ui_show_screen(SCREEN_SPLASH);
}

void ui_show_screen(screen_t screen) {
    lv_obj_add_flag(usage_container, LV_OBJ_FLAG_HIDDEN);
    if (printer_container) lv_obj_add_flag(printer_container, LV_OBJ_FLAG_HIDDEN);
    splash_hide();

    switch (screen) {
    case SCREEN_SPLASH:  splash_show(); break;
    case SCREEN_USAGE:   lv_obj_clear_flag(usage_container, LV_OBJ_FLAG_HIDDEN); break;
    case SCREEN_PRINTER:
        if (printer_container) {
            lv_obj_clear_flag(printer_container, LV_OBJ_FLAG_HIDDEN);
        } else {
            screen = SCREEN_USAGE;   // board without the printer page
            lv_obj_clear_flag(usage_container, LV_OBJ_FLAG_HIDDEN);
        }
        break;
    default: break;
    }
#ifdef PRINTER_ONLY
    const bool title_free = false;   // no clock source in this build; the slot is MakerWorld's
#else
    const bool title_free = !(screen == SCREEN_PRINTER && mw_enabled);
#endif
    if (screen == SCREEN_SPLASH || !title_free) lv_obj_add_flag(lbl_title, LV_OBJ_FLAG_HIDDEN);
    else                                        lv_obj_clear_flag(lbl_title, LV_OBJ_FLAG_HIDDEN);

    splash_mascot_set_visible(screen == SCREEN_USAGE);
    if (logo_img) {
        if (screen != SCREEN_USAGE) lv_obj_add_flag(logo_img, LV_OBJ_FLAG_HIDDEN);
        else                         lv_obj_clear_flag(logo_img, LV_OBJ_FLAG_HIDDEN);
    }

    if (screen != SCREEN_SPLASH) prev_non_splash_screen = screen;
    current_screen = screen;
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

void ui_show_alert(const char* message) {
    alert_active = true;
    if (current_screen != SCREEN_USAGE) ui_show_screen(SCREEN_USAGE);   // the mascot lives there
    splash_mascot_attention(true);
    lv_label_set_long_mode(lbl_anim, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(lbl_anim, L.content_w);
    lv_label_set_text(lbl_anim, message);
    lv_timer_reset(alert_timer);
    lv_timer_resume(alert_timer);
}

void ui_hide_alert(void) {
    if (!alert_active) return;
    alert_active = false;
    splash_mascot_attention(false);
    lv_label_set_long_mode(lbl_anim, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(lbl_anim, LV_SIZE_CONTENT);
    lv_timer_pause(alert_timer);
}
