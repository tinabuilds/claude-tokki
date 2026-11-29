#pragma once
#include <stdbool.h>

// Wi-Fi for the whole board (printer + MakerWorld tasks just wait for it).
// Up to WIFI_SLOTS networks are stored; the strongest one in range wins.
// When none of them is reachable for a minute (or none is stored), the board
// also opens its own hotspot "Bambooboo-XXXX" with a password shown on screen:
// join it on a phone, a setup page pops up, pick the network, type its password.
// Hardware: wifi_net.cpp. The sim has no Wi-Fi (wifi_portal() stays false).

#define WIFI_SLOTS 5

struct WifiPortal {
    bool active;
    char ssid[24];   // hotspot name
    char pass[12];   // hotspot password (WPA2), shown on screen
};

void wifi_init(void);
bool wifi_connected(void);
// Fills *out; returns out->active.
bool wifi_portal(WifiPortal* out);
// Serial "wifi {json}":
//   {"ssid":"Home","pass":"..."}  → add (or move to the top), try it now
//   {"forget":"Home"}             → remove one
//   {"list":true}                 → print stored names (never passwords)
//   {"setup":true}                → open the phone setup hotspot now (stays up until a network
//                                   is saved there, or 10 min, even while connected)
bool wifi_cmd(const char* json);
// Used by the old "printer {json}" command: same as {"ssid","pass"}.
void wifi_add(const char* ssid, const char* pass);
