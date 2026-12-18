#include "wifi.h"
#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <ArduinoJson.h>

static const char* NS = "printer";   // see wifi.h

static void join(void) {
    Preferences p;
    p.begin(NS, true);
    String ssid = p.getString("ssid", "");
    String pass = p.getString("pass", "");
    p.end();
    WiFi.disconnect(true);
    if (!ssid.length()) {
        Serial.println("wifi: not set up (tools/wifi_setup.py)");
        return;
    }
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(ssid.c_str(), pass.c_str());
    Serial.printf("wifi: joining %s\n", ssid.c_str());
}

void wifi_init(void) { join(); }

bool wifi_connected(void) { return WiFi.status() == WL_CONNECTED; }

bool wifi_config_cmd(const char* json) {
    JsonDocument doc;
    if (deserializeJson(doc, json) || !doc["ssid"].is<const char*>()) return false;
    Preferences p;
    p.begin(NS, false);
    p.putString("ssid", doc["ssid"].as<const char*>());
    p.putString("pass", doc["pass"] | "");
    p.end();
    Serial.printf("wifi: config saved (ssid=%s)\n", doc["ssid"].as<const char*>());   // never echo the password
    // Restart instead of join(): starting Wi-Fi for the first time while BLE and
    // the UI are running froze a fresh board (12-18, needed a power cycle), while
    // the same settings join fine at boot. tokki_wifi.py waits through the restart.
    Serial.println("wifi: restarting to join");
    Serial.flush();
    delay(200);
    ESP.restart();
    return true;
}
