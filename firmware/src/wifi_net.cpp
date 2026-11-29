#include "wifi_net.h"
#include <Arduino.h>
#include <string.h>
#include "task_log.h"

#if __has_include(<WiFiMulti.h>) && __has_include(<WebServer.h>)
#include <WiFi.h>
#include <WiFiMulti.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include "nvs_str.h"
#include <ArduinoJson.h>

// Own FreeRTOS task: a connect attempt blocks for up to 15 s.
// NVS namespace "wifi": s0..s4 / p0..p4 (slot 0 = most recently added), "appw" = hotspot password.

static const uint32_t TRY_MS         = 15000;   // one WiFiMulti attempt
static const uint32_t PORTAL_AFTER   = 60000;   // unreachable this long → open the hotspot
static const uint32_t RETRY_IDLE_MS  = 120000;  // hotspot up, nobody on it: try the stored networks again

static SemaphoreHandle_t lock;
static volatile bool dirty = true;        // stored list changed: rebuild
static volatile bool want_portal = false;
static bool portal_forced = false;        // opened on request: stays up while connected until a save or 10 min
static uint32_t portal_opened_at = 0;
static volatile bool saved_in_portal = false;
static volatile bool connected = false;
static WifiPortal portal = {};

static WebServer* web = nullptr;
static DNSServer* dns = nullptr;
static String scan_html;                  // <option>s of nearby networks, built when the hotspot opens

struct Net { String ssid, pass; };

static int load(Net* out) {
    Preferences p;
    p.begin("wifi", true);
    int n = 0;
    for (int i = 0; i < WIFI_SLOTS; i++) {
        char k[4];
        snprintf(k, sizeof(k), "s%d", i);
        String s = nvs_str(p, k);
        if (!s.length()) continue;
        k[0] = 'p';
        out[n].ssid = s;
        out[n].pass = nvs_str(p, k);
        n++;
    }
    p.end();
    return n;
}

static void save(Net* nets, int n) {
    Preferences p;
    p.begin("wifi", false);
    for (int i = 0; i < WIFI_SLOTS; i++) {
        char k[4];
        snprintf(k, sizeof(k), "s%d", i);
        if (i < n) p.putString(k, nets[i].ssid); else p.remove(k);
        k[0] = 'p';
        if (i < n) p.putString(k, nets[i].pass); else p.remove(k);
    }
    p.end();
}

void wifi_add(const char* ssid, const char* pass) {
    if (!ssid || !*ssid) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    Net cur[WIFI_SLOTS], next[WIFI_SLOTS];
    int n = load(cur), m = 0;
    next[m++] = { ssid, pass ? pass : "" };
    for (int i = 0; i < n && m < WIFI_SLOTS; i++)
        if (cur[i].ssid != ssid) next[m++] = cur[i];   // oldest drops off the end
    save(next, m);
    xSemaphoreGive(lock);
    dirty = true;
    task_log("wifi: saved \"%s\" (%d stored)", ssid, m);
}

static bool forget(const char* ssid) {
    xSemaphoreTake(lock, portMAX_DELAY);
    Net cur[WIFI_SLOTS], next[WIFI_SLOTS];
    int n = load(cur), m = 0;
    for (int i = 0; i < n; i++) if (cur[i].ssid != ssid) next[m++] = cur[i];
    if (m != n) save(next, m);
    xSemaphoreGive(lock);
    if (m != n) dirty = true;
    return m != n;
}

// v2 boards kept one network in the printer namespace
static void migrate_old() {
    Net cur[WIFI_SLOTS];
    if (load(cur)) return;
    Preferences p;
    p.begin("printer", true);
    String s = nvs_str(p, "ssid"), pw = nvs_str(p, "pass");
    p.end();
    if (!s.length()) return;
    wifi_add(s.c_str(), pw.c_str());
    p.begin("printer", false);   // one copy of the password is enough
    p.remove("ssid");
    p.remove("pass");
    p.end();
}

static String html_escape(const String& s) {
    String o;
    for (char c : s) {
        if (c == '<') o += "&lt;"; else if (c == '>') o += "&gt;"; else if (c == '&') o += "&amp;";
        else if (c == '"') o += "&quot;"; else o += c;
    }
    return o;
}

static void build_scan() {
    int n = WiFi.scanNetworks();
    scan_html = "";
    for (int i = 0; i < n && i < 20; i++) {
        String s = WiFi.SSID(i);
        if (!s.length() || scan_html.indexOf(">" + html_escape(s) + "<") >= 0) continue;
        scan_html += "<option>" + html_escape(s) + "</option>";
    }
    WiFi.scanDelete();
}

static const char PAGE_HEAD[] PROGMEM =
    "<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Bambooboo Wi-Fi</title><style>body{font:17px system-ui;margin:24px;max-width:420px;background:#111;color:#eee}"
    "input,select,button{font:inherit;width:100%;box-sizing:border-box;margin:6px 0 14px;padding:10px;border-radius:8px;border:1px solid #555;background:#222;color:#eee}"
    "button{background:#8bc34a;color:#111;border:0;font-weight:600}small{color:#999}</style>";

static void page_root() {
    task_log("wifi: portal page served");
    String h = FPSTR(PAGE_HEAD);
    h += "<h2>Bambooboo Wi-Fi</h2><form method=post action=/save>"
         "<label>Network<select name=pick onchange=\"ssid.value=this.value\"><option value=''>Pick one…</option>";
    h += scan_html;
    h += "</select></label><label>or type the name<input name=ssid id=ssid autocomplete=off></label>"
         "<label>Password <small>(empty for open networks)</small><input name=pass type=password autocomplete=off></label>"
         "<button>Save and connect</button></form>"
         "<p><small>2.4 GHz networks only. The screen keeps up to 5 networks and picks whichever is in range. "
         "The password stays on the screen.</small></p><p><a href=/rescan style=color:#8bc34a>Scan again</a></p>";
    web->send(200, "text/html", h);
}

static void page_save() {
    String s = web->arg("ssid");
    if (!s.length()) s = web->arg("pick");
    s.trim();
    if (!s.length() || s.length() > 32 || web->arg("pass").length() > 63) {
        web->send(400, "text/html", String(FPSTR(PAGE_HEAD)) + "<p>Pick a network first.</p><p><a href=/ style=color:#8bc34a>Back</a>");
        return;
    }
    wifi_add(s.c_str(), web->arg("pass").c_str());
    saved_in_portal = true;
    web->send(200, "text/html", String(FPSTR(PAGE_HEAD)) +
              "<h2>Saved</h2><p>The screen is joining <b>" + html_escape(s) +
              "</b> now. Your phone will drop off this hotspot; look at the screen. "
              "If it comes back here, the password was probably wrong.</p>");
}

static void hotspot_pass(char* out, size_t len) {
    Preferences p;
    p.begin("wifi", false);
    String pw = nvs_str(p, "appw");
    if (pw.length() != 8) {   // made once per board, so it can go on a sticker
        char b[9];
        for (int i = 0; i < 8; i++) b[i] = '0' + esp_random() % 10;
        b[8] = 0;
        pw = b;
        p.putString("appw", pw);
    }
    p.end();
    strlcpy(out, pw.c_str(), len);
}

static void open_portal() {
    if (portal.active) return;
    WifiPortal next = {};
    uint8_t mac[6];
    WiFi.macAddress(mac);
    snprintf(next.ssid, sizeof(next.ssid), "Bambooboo-%02X%02X", mac[4], mac[5]);
    hotspot_pass(next.pass, sizeof(next.pass));
    WiFi.mode(WIFI_AP_STA);
    build_scan();
    WiFi.softAP(next.ssid, next.pass);
    // Arduino-ESP32 3.x no longer hands out the board as DNS by default; without it
    // phones never resolve anything, so the setup page never pops up
    WiFi.AP.enableDhcpCaptivePortal();
    if (!dns) dns = new DNSServer();
    dns->start(53, "*", WiFi.softAPIP());
    if (!web) {
        web = new WebServer(80);
        web->on("/", HTTP_GET, page_root);
        web->on("/save", HTTP_POST, page_save);
        web->on("/rescan", HTTP_GET, [] { build_scan(); web->sendHeader("Location", "/"); web->send(302); });
        // any other URL (phone captive-portal probes) lands on the form
        web->onNotFound([] { task_log("wifi: portal probe %.40s%.40s", web->hostHeader().c_str(), web->uri().c_str()); web->sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/"); web->send(302); });
    }
    web->begin();
    next.active = true;
    portal_opened_at = millis();
    saved_in_portal = false;
    xSemaphoreTake(lock, portMAX_DELAY);
    portal = next;
    xSemaphoreGive(lock);
    task_log("wifi: setup hotspot %s open on %s (ch %d)", next.ssid, WiFi.softAPIP().toString().c_str(), WiFi.channel());
}

static void close_portal() {
    if (!portal.active) return;
    web->stop();
    dns->stop();
    WiFi.softAPdisconnect(true);
    portal_forced = false;
    WiFi.mode(WIFI_STA);
    xSemaphoreTake(lock, portMAX_DELAY);
    portal.active = false;
    xSemaphoreGive(lock);
    task_log("wifi: setup hotspot closed");
}

static void wifi_task(void*) {
    // Setup hotspot: log who joins, so "the page never opened" can be told apart from "never joined"
    WiFi.onEvent([](WiFiEvent_t ev, WiFiEventInfo_t) {
        if (ev == ARDUINO_EVENT_WIFI_AP_STACONNECTED)    task_log("wifi: hotspot device joined");
        if (ev == ARDUINO_EVENT_WIFI_AP_STADISCONNECTED) task_log("wifi: hotspot device left");
        if (ev == ARDUINO_EVENT_WIFI_AP_STAIPASSIGNED)   task_log("wifi: hotspot device got an address");
    });
    WiFi.persistent(false);   // our list lives in NVS "wifi"; don't let the core keep its own copy
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    migrate_old();

    WiFiMulti* multi = nullptr;
    int count = 0;
    uint32_t down_since = millis(), last_try = 0, up_since = 0;
    bool force_try = true;

    for (;;) {
        if (dirty) {
            dirty = false;
            Net nets[WIFI_SLOTS];
            xSemaphoreTake(lock, portMAX_DELAY);
            count = load(nets);
            xSemaphoreGive(lock);
            delete multi;
            multi = new WiFiMulti();
            for (int i = 0; i < count; i++) multi->addAP(nets[i].ssid.c_str(), nets[i].pass.c_str());
            if (WiFi.status() == WL_CONNECTED && count && WiFi.SSID() != nets[0].ssid) WiFi.disconnect(false);
            force_try = true;
            down_since = millis();
        }
        if (want_portal) { want_portal = false; open_portal(); portal_forced = true; }

        bool up = WiFi.status() == WL_CONNECTED;
        if (up != connected) {
            connected = up;
            if (up) { up_since = millis(); configTime(0, 0, "pool.ntp.org", "time.google.com"); task_log("wifi: connected to \"%s\" (%d dBm)", WiFi.SSID().c_str(), WiFi.RSSI()); }
            else    { down_since = millis(); task_log("wifi: lost"); }
        }

        if (up) {
            bool done = !portal_forced || saved_in_portal || millis() - portal_opened_at > 600000;
            if (portal.active && done && millis() - up_since > 5000) close_portal();
        } else {
            bool idle_portal = portal.active && WiFi.softAPgetStationNum() == 0 && millis() - last_try > RETRY_IDLE_MS;
            if (count && (force_try || !portal.active || idle_portal) && millis() - last_try > 3000) {
                force_try = false;
                last_try = millis();
                multi->run(TRY_MS);   // scans, joins the strongest stored network in range
            }
            if (WiFi.status() != WL_CONNECTED && (!count || millis() - down_since > PORTAL_AFTER)) open_portal();
        }

        if (portal.active) { dns->processNextRequest(); web->handleClient(); }
        vTaskDelay(pdMS_TO_TICKS(portal.active ? 5 : 100));
    }
}

void wifi_init(void) {
    lock = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(wifi_task, "wifi", 8192, nullptr, 1, nullptr, 0);
}

bool wifi_connected(void) { return connected; }

bool wifi_portal(WifiPortal* out) {
    xSemaphoreTake(lock, portMAX_DELAY);
    *out = portal;
    xSemaphoreGive(lock);
    return out->active;
}

bool wifi_cmd(const char* json) {
    JsonDocument doc;
    if (deserializeJson(doc, json)) return false;
    if (doc["ssid"].is<const char*>()) { wifi_add(doc["ssid"], doc["pass"] | ""); return true; }
    if (doc["forget"].is<const char*>()) {
        task_log(forget(doc["forget"]) ? "wifi: forgot \"%s\"" : "wifi: \"%s\" not stored", doc["forget"].as<const char*>());
        return true;
    }
    if (doc["setup"] | false) { want_portal = true; return true; }
    if (doc["list"] | false) {
        Net nets[WIFI_SLOTS];
        xSemaphoreTake(lock, portMAX_DELAY);
        int n = load(nets);
        xSemaphoreGive(lock);
        String names;
        for (int i = 0; i < n; i++) { if (i) names += "\", \""; names += nets[i].ssid; }
        task_log("wifi: stored %d: [\"%s\"]%s", n, names.c_str(), connected ? " (connected)" : "");
        return true;
    }
    return false;
}

#else
void wifi_init(void) {}
bool wifi_connected(void) { return false; }
bool wifi_portal(WifiPortal* out) { *out = {}; return false; }
bool wifi_cmd(const char* json) { (void)json; return false; }
void wifi_add(const char*, const char*) {}
#endif
