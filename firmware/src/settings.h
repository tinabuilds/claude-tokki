#pragma once
#include <stdint.h>

// Buyer-facing display settings, pushed by the host daemon as
//   {"k":"cfg","style":"ring"|"bars","clawd":0|1,"sess":0|1,"fable":0|1,"cred":0|1,"brt":1..4,"awk":0|1}
// (every field optional) and kept in NVS so the board boots the way it was set.
struct TokkiSettings {
    bool ring;      // usage home page: ring gauges (true) or the two bars
    bool clawd;     // Clawd page in the swipe cycle + the small Clawd on the usage page
    bool sessions;  // sessions page in the swipe cycle
    bool fable;     // purple Fable strip on the weekly ring / bar
    bool credits;   // usage credits meter (outer ring / third bar)
    bool awake;     // screen stays on while USB power is in (off: sleeps after the idle timeout like on battery)
};

void settings_init(void);
const TokkiSettings& settings_get(void);
// Apply a cfg JSON object (already parsed). Returns true when something changed.
bool settings_apply_cfg(const char* json);
