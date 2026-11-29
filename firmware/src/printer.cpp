#include "printer.h"
#include <Arduino.h>
#include "task_log.h"
#include "wifi_net.h"

#if __has_include(<PubSubClient.h>)
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include "nvs_str.h"
#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <mbedtls/platform.h>
#include <HTTPClient.h>
#include "bambu_ca.h"

// Runs in its own FreeRTOS task so Wi-Fi joins and TLS handshakes (1-3 s)
// never stall LVGL. The task owns `work`; the UI reads a mutex-guarded copy.

static const uint32_t PARSE_EVERY_MS = 2000;   // printer pushes ~1/s; the screen needs far less
static const size_t   MQTT_BUF = 24 * 1024;    // one full P2S report is ~19 KB (lands in PSRAM)

static const char* CLOUD_HOST = "us.mqtt.bambulab.com";   // US/EU/global accounts; China accounts would need cn.*
static const char* API = "https://api.bambulab.com";

// lan: ip + sn + code. cloud: user = "u_<uid>", code = token, sn picked from the account (or stored).
struct Cfg { bool cloud; String ip, sn, code, user; };

static SemaphoreHandle_t lock;
static PrinterState shared = {};
static PrinterState work = {};
static uint32_t last_seen_seq = 0;
static printer_link_t last_seen_link = PRINTER_UNCONFIGURED;
static volatile bool reconfig = false;
static volatile bool want_list = false;   // serial asked for the account's printers
static uint32_t last_parse_ms = 0;

static void publish_state() {
    xSemaphoreTake(lock, portMAX_DELAY);
    shared = work;
    xSemaphoreGive(lock);
}

static void set_link(printer_link_t l) {
    if (work.link == l) return;
    work.link = l;
    publish_state();
}

// The MakerWorld sign-in (points mode) keeps uid + token in NVS "mw"
static bool load_account(String* uid, String* tok) {
    Preferences p;
    p.begin("mw", true);
    *uid = nvs_str(p, "uid");
    *tok = nvs_str(p, "tok");
    bool expired = p.getBool("expired", false);
    p.end();
    return uid->length() && tok->length() && !expired;
}

static bool load_cfg(Cfg* c) {
    Preferences p;
    p.begin("printer", true);
    String mode = nvs_str(p, "mode");
    c->ip   = nvs_str(p, "ip");
    c->sn   = nvs_str(p, "sn");
    c->code = nvs_str(p, "code");
    p.end();
    bool lan_ok = c->ip.length() && c->sn.length() && c->code.length();
    String uid, tok;
    bool acct = load_account(&uid, &tok);
    c->cloud = mode == "cloud" || (mode != "lan" && !lan_ok && acct);
    if (!c->cloud) { c->user = "bblp"; return lan_ok; }
    if (!acct) return false;
    c->user = "u_" + uid;
    c->code = tok;
    if (mode != "cloud") c->sn = "";   // a LAN serial left behind isn't a choice; pick from the account
    return true;
}

// Cloud: the printers bound to the account. Fills sns/names (max n), returns the count, -1 on failure.
static int fetch_bound(const String& tok, String* sns, String* names, bool* online, int n) {
    WiFiClientSecure net;
    net.setCACert(BAMBU_API_ROOT_CA);
    HTTPClient http;
    http.setTimeout(12000);
    if (!http.begin(net, String(API) + "/v1/iot-service/api/user/bind")) return -1;
    http.setUserAgent("Bambooboo/1.1");
    http.addHeader("Authorization", "Bearer " + tok);
    int st = http.GET();
    String body = st == 200 ? http.getString() : "";
    http.end();
    if (st != 200) { task_log("printer: cloud printer list failed (%d)", st); return st == 401 ? -2 : -1; }
    JsonDocument filter;
    filter["devices"][0]["dev_id"] = true;
    filter["devices"][0]["name"] = true;
    filter["devices"][0]["online"] = true;
    filter["devices"][0]["dev_product_name"] = true;
    JsonDocument d;
    if (deserializeJson(d, body, DeserializationOption::Filter(filter))) return -1;
    int k = 0;
    for (JsonVariant v : d["devices"].as<JsonArray>()) {
        if (k < n) {
            sns[k] = v["dev_id"] | "";
            names[k] = v["name"] | "";
            online[k] = v["online"] | false;
        }
        // one line per printer (task_log lines are short); the setup page reads these
        task_log("printer: cloud printer %s %d %.24s | %.40s", v["dev_id"] | "?", (v["online"] | false) ? 1 : 0,
                 v["dev_product_name"] | "?", v["name"] | "");
        k++;
    }
    task_log("printer: cloud list done (%d)", k);
    return k;
}

static void on_message(char* topic, byte* payload, unsigned int len) {
    (void)topic;
    uint32_t now = millis();
    if (work.has_report && now - last_parse_ms < PARSE_EVERY_MS) return;
    last_parse_ms = now;
    bool first = !work.has_report;
    if (printer_parse_report((const char*)payload, len, &work)) {
        if (first && work.has_report) task_log("printer: receiving status");   // setup page waits for this
        publish_state();
    }
}

static void publish_portal() {
    WifiPortal wp;
    bool on = wifi_portal(&wp);
    if (on == work.wifi_setup && (!on || !strcmp(wp.ssid, work.ap_ssid))) return;
    work.wifi_setup = on;
    strlcpy(work.ap_ssid, wp.ssid, sizeof(work.ap_ssid));
    strlcpy(work.ap_pass, wp.pass, sizeof(work.ap_pass));
    publish_state();
}

static void printer_task(void*) {
    WiFiClientSecure net;
    PubSubClient mqtt(net);
    mqtt.setBufferSize(MQTT_BUF);
    mqtt.setKeepAlive(30);
    mqtt.setSocketTimeout(10);
    mqtt.setCallback(on_message);

    Cfg cfg;
    bool have_cfg = false;
    uint32_t backoff_ms = 2000;
    uint32_t connected_at = 0, cfg_retry_at = 0;

    for (;;) {
        publish_portal();
        if (reconfig) { reconfig = false; have_cfg = false; cfg_retry_at = 0; if (mqtt.connected()) mqtt.disconnect(); }

        if (!wifi_connected()) {
            if (mqtt.connected()) mqtt.disconnect();
            static uint32_t checked_at = 0;
            static bool cfg_ok = false;
            if (!checked_at || millis() - checked_at > 5000) { checked_at = millis(); cfg_ok = have_cfg || load_cfg(&cfg); }
            set_link(cfg_ok ? PRINTER_WIFI : PRINTER_UNCONFIGURED);
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        if (want_list) {
            want_list = false;
            String uid, tok, sns[1], names[1];
            bool online[1];
            if (load_account(&uid, &tok)) fetch_bound(tok, sns, names, online, 1);
        }

        if (!have_cfg) {
            if (millis() < cfg_retry_at) { vTaskDelay(pdMS_TO_TICKS(500)); continue; }
            cfg_retry_at = millis() + 60000;   // nothing usable yet: look again in a minute (a sign-in may land)
            if (!load_cfg(&cfg)) { set_link(PRINTER_UNCONFIGURED); continue; }
            if (cfg.cloud && !cfg.sn.length()) {
                String sns[4], names[4];
                bool online[4];
                int n = fetch_bound(cfg.code, sns, names, online, 4);
                if (n == -2) { set_link(PRINTER_AUTH_FAILED); continue; }
                if (n < 0) { set_link(PRINTER_CONNECTING); cfg_retry_at = millis() + 30000; continue; }
                if (n == 0) { set_link(PRINTER_NO_PRINTER); continue; }
                int pick = 0;   // first online one, else the first
                for (int i = 0; i < n && i < 4; i++) if (online[i]) { pick = i; break; }
                cfg.sn = sns[pick];
                task_log("printer: cloud using %.40s", names[pick].c_str());
            }
            if (cfg.cloud) { net.setCACert(BAMBU_API_ROOT_CA); mqtt.setServer(CLOUD_HOST, 8883); }   // same DigiCert G2 root as the API
            else           { net.setInsecure(); mqtt.setServer(cfg.ip.c_str(), 8883); }   // printer cert is self-signed by Bambu's device CA; LAN only
            work.cloud = cfg.cloud;
            work.has_report = false;
            have_cfg = true;
            backoff_ms = 2000;
        }

        if (!mqtt.connected()) {
            if (work.link != PRINTER_AUTH_FAILED) set_link(PRINTER_CONNECTING);
            char cid[32];
            snprintf(cid, sizeof(cid), "bambooboo-%06lx-%04lx", (unsigned long)(ESP.getEfuseMac() & 0xffffff),
                     (unsigned long)(esp_random() & 0xffff));   // cloud kicks duplicate client ids
            if (mqtt.connect(cid, cfg.user.c_str(), cfg.code.c_str())) {
                String topic = "device/" + cfg.sn + "/report";
                mqtt.subscribe(topic.c_str());
                String req = "device/" + cfg.sn + "/request";
                mqtt.publish(req.c_str(), "{\"pushing\":{\"sequence_id\":\"0\",\"command\":\"pushall\"}}");
                task_log("printer: connected (%s)", cfg.cloud ? "cloud" : "lan");
                connected_at = millis();
                set_link(PRINTER_ONLINE);
                backoff_ms = 2000;
            } else {
                int rc = mqtt.state();
                task_log("printer: mqtt connect failed rc=%d (internal free %u, largest %u)", rc,
                              (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                              (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
                // 4 = bad credentials, 5 = not authorized → wrong access code (lan) / expired sign-in (cloud)
                set_link((rc == 4 || rc == 5) ? PRINTER_AUTH_FAILED : PRINTER_CONNECTING);
                vTaskDelay(pdMS_TO_TICKS(backoff_ms));
                if (backoff_ms < 60000) backoff_ms *= 2;
                if (cfg.cloud && (rc == 4 || rc == 5)) have_cfg = false;   // re-read: a new sign-in may have landed
                continue;
            }
        }

        mqtt.loop();
        // Connected, yet no report after 20 s: the printer only publishes on its own serial's topic
        // (cloud: or the printer is off)
        if (work.link == PRINTER_ONLINE && !work.has_report && millis() - connected_at > 20000) {
            task_log(cfg.cloud ? "printer: connected but no data - is the printer on?"
                               : "printer: connected but no data - check the serial number");
            set_link(PRINTER_NO_DATA);
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

// The prebuilt Arduino libs pin mbedTLS to internal RAM, which BLE + LVGL leave
// too little of for a TLS handshake ("SSL - Memory allocation failed"). Route
// its allocations to PSRAM first; heap_caps_free releases blocks from either heap.
static void* tls_calloc(size_t n, size_t size) {
    void* p = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
static void tls_free(void* p) { heap_caps_free(p); }

void printer_init(void) {
    mbedtls_platform_set_calloc_free(tls_calloc, tls_free);
    lock = xSemaphoreCreateMutex();
    work.tray_now = -1;
    shared = work;
    xTaskCreatePinnedToCore(printer_task, "printer", 12288, nullptr, 1, nullptr, 0);
}

bool printer_get(PrinterState* out) {
    xSemaphoreTake(lock, portMAX_DELAY);
    *out = shared;
    xSemaphoreGive(lock);
    bool changed = out->seq != last_seen_seq || out->link != last_seen_link;
    last_seen_seq = out->seq;
    last_seen_link = out->link;
    return changed;
}

bool printer_config_cmd(const char* json) {
    JsonDocument doc;
    if (deserializeJson(doc, json)) return false;
    if (doc["list"] | false) {   // answered on the printer task, which owns the network calls
        String uid, tok;
        if (!load_account(&uid, &tok)) { task_log("printer: cloud needs a points-mode MakerWorld sign-in"); return true; }
        want_list = true;
        return true;
    }
    if (doc["ssid"].is<const char*>()) wifi_add(doc["ssid"], doc["pass"] | "");
    Preferences p;
    p.begin("printer", false);
    for (const char* k : {"ip", "sn", "code"}) {
        if (doc[k].is<const char*>()) p.putString(k, doc[k].as<const char*>());
    }
    const char* mode = doc["mode"] | "";
    if (!strcmp(mode, "cloud") || !strcmp(mode, "lan")) p.putString("mode", mode);
    if (!strcmp(mode, "cloud") && !doc["sn"].is<const char*>()) p.remove("sn");   // pick from the account
    p.end();
    reconfig = true;
    // Never echo secrets back over serial
    task_log("printer: config saved (mode=%s ip=%s)", *mode ? mode : "-", doc["ip"] | "-");
    return true;
}

#else
// Boards built without PubSubClient: printer page stays "not set up".
static PrinterState none = {};
void printer_init(void) { none.tray_now = -1; }
bool printer_get(PrinterState* out) { *out = none; return false; }
bool printer_config_cmd(const char* json) { (void)json; return false; }
#endif
