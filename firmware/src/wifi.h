#pragma once

// Wi-Fi for Hi Claude (voice.cpp). Settings live in NVS namespace "printer"
// (keys ssid / pass) — the name is historical: boards set up by the old printer
// page or by Bambooboo keep their Wi-Fi after a reflash. 2.4 GHz only.
// Set over USB serial: `wifi {"ssid":"...","pass":"..."}` (tools/wifi_setup.py).

void wifi_init(void);
bool wifi_connected(void);
// Serial "wifi {json}" → store ssid/pass in NVS and rejoin. False on bad input.
bool wifi_config_cmd(const char* json);
