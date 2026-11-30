#pragma once

// Hi Claude: the board is the ears and mouth, the brain stays on the Mac
// (a separate Mac app, not in this repo). The Mac finds the board (cached IP / LAN scan), holds
// one TCP connection, and runs the conversation; the board streams the mic up
// while told to and plays the speech it gets back. Hardware: voice.cpp
// (AMOLED-2.16 only — ES7210 mics + ES8311 speaker). Elsewhere these are stubs.

#if defined(BOARD_AMOLED_216) && !defined(PRINTER_ONLY)
#define VOICE_ENABLED 1
#else
#define VOICE_ENABLED 0
#endif

enum voice_view_t {
    VOICE_HIDDEN = 0,
    VOICE_LISTENING,
    VOICE_THINKING,
    VOICE_SPEAKING,
};

void voice_init(void);              // after sound_hal_init() and printer_init() (Wi-Fi)
bool voice_connected(void);         // Mac's hiclaude is attached
// Long-press, or a tap on the overlay: start / stop listening / stop talking —
// the Mac decides which, same as ⌃⌥C. Returns false when no Mac is attached.
bool voice_toggle(void);
// Latest overlay state from the Mac. Returns true when it changed since last call.
bool voice_poll(voice_view_t* out);
// Serial "mictest": record 1 s, print peak / RMS per I2S slot.
void voice_mictest(void);
