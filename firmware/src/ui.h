#pragma once
#include "data.h"
#include "ble.h"
#include "voice.h"
#include "tokki.h"

enum screen_t {
    SCREEN_SPLASH,
    SCREEN_USAGE,
    SCREEN_SESSIONS,
    SCREEN_COUNT,
};

void ui_init(void);
void ui_update(const UsageData* data);
// Redraw after the settings (settings.h) changed: style, pages, Fable strip.
void ui_apply_settings(void);
void ui_tick_anim(void);
void ui_show_screen(screen_t screen);
void ui_toggle_splash(void);
screen_t ui_get_current_screen(void);
void ui_update_ble_status(ble_state_t state, const char* name, const char* mac);
void ui_update_battery(int percent, bool charging, bool usb_power);  // percent < 0 = no battery
// "Claude is waiting" card (Notification hooks): the message on a card over
// any page. Ends on a tap, a Y/N key, after 2 minutes, or ui_hide_alert() when
// the session moves on.
void ui_show_alert(const char* message);
void ui_hide_alert(void);
bool ui_alert_active(void);
// PWR tap with no Mac attached for Hi Claude
void ui_voice_hint(void);
// Permission card: tool + command, Y / N next to the physical keys.
void ui_show_perm(const PermCard* card);
void ui_hide_perm(const char* id);          // nullptr = whatever is showing
const char* ui_perm_id(void);               // id on screen, nullptr when none
bool ui_perm_confined(void);
void ui_perm_answered(bool yes);            // brief "Sent" before the card closes
// Sessions page.
void ui_update_sessions(const SessionList* list);
// Hi Claude overlay (listening / thinking / speaking), driven by voice_poll().
void ui_voice_state(voice_view_t v);
