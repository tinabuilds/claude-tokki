#include "settings.h"
#include "brightness.h"
#include <Arduino.h>
#include <ArduinoJson.h>
#include <Preferences.h>

static TokkiSettings S = { true, true, true, true, true, true };

static void save(void) {
    Preferences p;
    p.begin("clawdmeter", false);
    p.putUChar("st_ring", S.ring);
    p.putUChar("st_clawd", S.clawd);
    p.putUChar("st_sess", S.sessions);
    p.putUChar("st_fable", S.fable);
    p.putUChar("st_cred", S.credits);
    p.putUChar("st_awake", S.awake);
    p.end();
}

void settings_init(void) {
    Preferences p;
    p.begin("clawdmeter", true);
    S.ring     = p.getUChar("st_ring", 1);
    S.clawd    = p.getUChar("st_clawd", 1);
    S.sessions = p.getUChar("st_sess", 1);
    S.fable    = p.getUChar("st_fable", 1);
    S.credits  = p.getUChar("st_cred", 1);
    S.awake    = p.getUChar("st_awake", 1);
    p.end();
    Serial.printf("Settings: style=%s clawd=%d sessions=%d fable=%d credits=%d awake=%d\n",
                  S.ring ? "ring" : "bars", S.clawd, S.sessions, S.fable, S.credits, S.awake);
}

const TokkiSettings& settings_get(void) { return S; }

bool settings_apply_cfg(const char* json) {
    JsonDocument doc;
    if (deserializeJson(doc, json)) return false;
    TokkiSettings n = S;
    const char* style = doc["style"] | (const char*)nullptr;
    if (style) n.ring = strcmp(style, "bars") != 0;
    if (!doc["clawd"].isNull()) n.clawd = doc["clawd"].as<bool>();
    if (!doc["sess"].isNull())  n.sessions = doc["sess"].as<bool>();
    if (!doc["fable"].isNull()) n.fable = doc["fable"].as<bool>();
    if (!doc["cred"].isNull())  n.credits = doc["cred"].as<bool>();
    if (!doc["awk"].isNull())   n.awake = doc["awk"].as<bool>();
    if (!doc["brt"].isNull()) {
        int b = doc["brt"].as<int>();
        if (b >= 1 && b <= 4) brightness_set_level((uint8_t)(b - 1));
    }
    bool changed = memcmp(&n, &S, sizeof(S)) != 0;
    if (changed) {
        S = n;
        save();
        Serial.printf("Settings set: style=%s clawd=%d sessions=%d fable=%d credits=%d awake=%d\n",
                      S.ring ? "ring" : "bars", S.clawd, S.sessions, S.fable, S.credits, S.awake);
    }
    return changed;
}
