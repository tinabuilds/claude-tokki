#include "makerworld.h"
#include <Arduino.h>
#include "task_log.h"

#if __has_include(<HTTPClient.h>)
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include "nvs_str.h"
#include <ArduinoJson.h>
#include "bambu_ca.h"
#include <esp_heap_caps.h>

// Runs in its own FreeRTOS task: each HTTPS call takes 1-3 s and must never
// stall LVGL. Wi-Fi is brought up by the printer task (same stored network);
// this task just waits for it. The UI reads a mutex-guarded copy of `work`.

static const char*    API = "https://api.bambulab.com";
static const uint32_t POLL_MS = 5 * 60 * 1000;   // creator stats move slowly; be a light client

static SemaphoreHandle_t lock;
static MakerWorldState shared = {};
static MakerWorldState work = {};
static uint32_t last_seen_seq = 0;
static mw_link_t last_seen_link = MW_OFF;

// Pending serial requests, handed from the loop to the task
static volatile bool want_code = false, want_login = false, want_off = false, want_points = false;
static char pending_email[96] = "";
static char pending_code[16] = "";

static String uid, token;
static String avatar_url, avatar_loaded;   // profile avatar, and the one on screen

// Per-model bookkeeping for comments: id, title, the commentCount we last read
// comments at, and that model's best comment (see better()).
struct Model { uint64_t id; int comments; int seen; char title[48]; MwComment best; };
static const int MAX_MODELS = 64;
static Model* models = nullptr;   // PSRAM, ~25 KB
static int n_models = 0;
static MwComment newest = {};   // best over every model's best

static const char* DEFAULT_REPLIES[MW_REPLIES] = { "Thank you so much!", "Thanks! I'll look into it.", "Glad you like it!" };
static char replies[MW_REPLIES][64];
static volatile int want_reply = -1;
static String pending_replies;           // JSON list from serial, applied on the task
static volatile bool want_set_replies = false;
static uint32_t sent_at[3] = {0, 0, 0};  // last three sends, for the 3-an-hour limit

static void publish_state() {
    memcpy(work.replies, replies, sizeof(replies));
    xSemaphoreTake(lock, portMAX_DELAY);
    shared = work;
    xSemaphoreGive(lock);
}

static void set_link(mw_link_t l) {
    if (work.link == l) return;
    work.link = l;
    publish_state();
}

static void load_cfg() {
    Preferences p;
    p.begin("mw", false);   // read-write so a fresh board creates the namespace instead of logging NOT_FOUND
    uid = nvs_str(p, "uid");
    token = nvs_str(p, "tok");
    bool expired = p.getBool("expired", false);   // a rejected token stays rejected across reboots
    for (int i = 0; i < MW_REPLIES; i++) {
        char k[4];
        snprintf(k, sizeof(k), "r%d", i);
        strlcpy(replies[i], nvs_str(p, k, DEFAULT_REPLIES[i]).c_str(), sizeof(replies[i]));
    }
    p.end();
    work.has_points = token.length() > 0;
    work.link = !uid.length() ? MW_OFF : expired ? MW_EXPIRED : MW_WAITING;
}

// One HTTPS call to the app API. Returns the HTTP status (<0 on transport error).
static int api(const char* path, const char* body, String* out) {
    WiFiClientSecure net;
    net.setCACert(BAMBU_API_ROOT_CA);
    HTTPClient http;
    http.setTimeout(12000);
    if (!http.begin(net, String(API) + path)) return -1;
    http.setUserAgent("Bambooboo/1.1");   // the default "ESP32HTTPClient" gets a Cloudflare 403
    http.addHeader("Content-Type", "application/json");
    if (token.length()) http.addHeader("Authorization", "Bearer " + token);
    int code = body ? http.POST(String(body)) : http.GET();
    if (code > 0 && out) *out = http.getString();
    http.end();
    return code;
}

static void send_code() {
    JsonDocument d;
    d["email"] = pending_email;
    d["type"] = "codeLogin";
    String body;
    serializeJson(d, body);
    String saved = token;
    token = "";   // the code request must go out unauthenticated
    int st = api("/v1/user-service/user/sendemail/code", body.c_str(), nullptr);
    token = saved;
    if (st == 200) task_log("mw: code sent");
    else           task_log("mw: code request failed (%d)", st);
}

static void login() {
    JsonDocument d;
    d["account"] = pending_email;
    d["code"] = pending_code;
    String body, resp;
    serializeJson(d, body);
    token = "";
    int st = api("/v1/user-service/user/login", body.c_str(), &resp);
    JsonDocument r;
    if (st != 200 || deserializeJson(r, resp) || !r["accessToken"].is<const char*>()) {
        task_log("mw: sign-in failed (%d) - check the code", st);
        load_cfg();   // keep whatever account was there before
        return;
    }
    token = r["accessToken"].as<const char*>();

    // The token tells us who this is; the user id is all public mode keeps
    JsonDocument filter;
    filter["uid"] = true;
    st = api("/v1/user-service/my/profile", nullptr, &resp);
    JsonDocument prof;
    if (st != 200 || deserializeJson(prof, resp, DeserializationOption::Filter(filter)) || !prof["uid"]) {
        task_log("mw: signed in but profile failed (%d)", st);
        load_cfg();
        return;
    }
    uid = String(prof["uid"].as<uint64_t>());
    if (!want_points) token = "";

    Preferences p;
    p.begin("mw", false);
    p.putString("uid", uid);
    if (token.length()) p.putString("tok", token);
    else                p.remove("tok");
    p.putBool("expired", false);
    p.end();

    work = {};
    work.has_points = token.length() > 0;
    work.link = MW_WAITING;
    publish_state();
    task_log("mw: signed in (%s mode)", work.has_points ? "points" : "public");
}

static void forget() {
    Preferences p;
    p.begin("mw", false);
    p.clear();
    p.end();
    uid = token = "";
    avatar_loaded = "";
    n_models = 0;
    newest = {};
    for (int i = 0; i < MW_REPLIES; i++) strlcpy(replies[i], DEFAULT_REPLIES[i], sizeof(replies[i]));
    work = {};
    publish_state();
    task_log("mw: signed out");
}

static void mark_expired() {
    Preferences p;
    p.begin("mw", false);
    p.putBool("expired", true);
    p.end();
    task_log("mw: token rejected - sign in again");
    set_link(MW_EXPIRED);
}

// The image CDN resizes on request: a 44px PNG (the on-screen size) is a few KB
// instead of the 450 KB original.
static bool fetch_avatar() {
    WiFiClientSecure net;
    net.setCACert(BAMBU_API_ROOT_CA);   // same DigiCert root as the API
    HTTPClient http;
    http.setTimeout(12000);
    http.setUserAgent("Bambooboo/1.1");
    String url = avatar_url + "?x-oss-process=image/resize,w_44,h_44/format,png";
    if (!http.begin(net, url)) { task_log("mw: avatar url rejected"); return false; }
    int st = http.GET();
    int len = http.getSize();
    const char* why = nullptr;
    if (st != 200)                       why = "http";
    else if (len <= 0 || len >= 65536)   why = "size";
    uint8_t* png = why ? nullptr : (uint8_t*)malloc(len);
    if (!why && !png)                    why = "memory";
    if (!why) {
        WiFiClient* in = http.getStreamPtr();
        int got = 0;
        uint32_t t0 = millis();
        while (got < len && millis() - t0 < 10000) {   // TLS hands bytes over in chunks
            int n = in->available() ? in->read(png + got, len - got) : 0;
            if (n > 0) got += n; else delay(5);
        }
        if (got != len)                                   why = "short read";
        else if (!makerworld_set_avatar_png(png, len))    why = "decode";
    }
    free(png);
    http.end();
    if (why) task_log("mw: avatar download failed (%s, status %d, size %d)", why, st, len);
    return !why;
}

// Downloads and prints summed over every published model - the same totals
// the MakerWorld profile page shows (the profile API's downloadCount is a
// different, larger number). Pages through the public model list keeping only
// the two counts (the full list is ~10 KB per model; the filter streams past
// the rest). Returns false on failure so the old numbers stay on screen.
// Per-model bookkeeping for comments: id, title, and the commentCount we last read comments at.

static void note_model(uint64_t id, int comments, const char* title) {
    for (int i = 0; i < n_models; i++) if (models[i].id == id) {
        models[i].comments = comments;
        strlcpy(models[i].title, title, sizeof(models[i].title));
        return;
    }
    if (!models) models = (Model*)heap_caps_calloc(MAX_MODELS, sizeof(Model), MALLOC_CAP_SPIRAM);
    if (!models || n_models >= MAX_MODELS) return;
    Model& m = models[n_models++];
    m = {};
    m.id = id; m.comments = comments; m.seen = -1;
    strlcpy(m.title, title, sizeof(m.title));
}

static bool fetch_model_totals(int* downloads, int* prints) {
    JsonDocument filter;
    filter["total"] = true;
    filter["hits"][0]["id"] = true;
    filter["hits"][0]["title"] = true;
    filter["hits"][0]["commentCount"] = true;
    filter["hits"][0]["printCount"] = true;
    filter["hits"][0]["downloadCount"] = true;
    int sum = 0, dl = 0, total = 0, offset = 0;
    const int PAGE = 20;    // ~10 KB per model: a page fits the PSRAM buffer with room to spare
    do {
        WiFiClientSecure net;
        net.setCACert(BAMBU_API_ROOT_CA);
        HTTPClient http;
        http.setTimeout(15000);
        http.useHTTP10(true);   // no chunked encoding, so the body is plain JSON
        String url = String(API) + "/v1/design-service/published/" + uid +
                     "/design?offset=" + offset + "&limit=" + PAGE;
        if (!http.begin(net, url)) return false;
        http.setUserAgent("Bambooboo/1.1");
        int st = http.GET();
        // The API sends no Content-Length and closes when done; parsing straight
        // off the TLS stream ends early (IncompleteInput). Read the page into
        // PSRAM until the connection closes, then parse it.
        const size_t CAP = 400 * 1024;
        char* body = st == 200 ? (char*)heap_caps_malloc(CAP, MALLOC_CAP_SPIRAM) : nullptr;
        size_t got = 0;
        if (body) {
            WiFiClient* in = http.getStreamPtr();
            uint32_t t0 = millis(), last = millis();
            while (got < CAP - 1 && millis() - t0 < 30000 && millis() - last < 5000) {
                int n = in->available() ? in->read((uint8_t*)body + got, CAP - 1 - got) : 0;
                if (n > 0) { got += n; last = millis(); }
                else if (!in->connected()) break;
                else delay(5);
            }
        }
        http.end();
        JsonDocument d;
        // model entries nest deeper than ArduinoJson's default limit of 10
        DeserializationError err = body
            ? deserializeJson(d, body, got, DeserializationOption::Filter(filter), DeserializationOption::NestingLimit(32))
            : DeserializationError::NoMemory;
        free(body);
        if (err) { task_log("mw: model list fetch failed (%d, %s, %u bytes)", st, err.c_str(), (unsigned)got); return false; }
        JsonArray hits = d["hits"];
        for (JsonVariant h : hits) {
            sum += h["printCount"] | 0;
            dl += h["downloadCount"] | 0;
            note_model(h["id"] | (uint64_t)0, h["commentCount"] | 0, h["title"] | "");
        }
        total = d["total"] | 0;
        if (hits.size() == 0) break;
        offset += hits.size();
    } while (offset < total && offset < 1000);
    *downloads = dl;
    *prints = sum;
    return true;
}

static int64_t parse_iso(const char* t) {   // "2026-10-25T00:10:18Z" → unix seconds
    int Y, M, D, h, m, sec;
    if (!t || sscanf(t, "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &sec) != 6) return 0;
    // days from civil (Howard Hinnant)
    Y -= M <= 2;
    int era = (Y >= 0 ? Y : Y - 399) / 400;
    unsigned yoe = (unsigned)(Y - era * 400);
    unsigned doy = (153 * (M + (M > 2 ? -3 : 9)) + 2) / 5 + D - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + (int64_t)doe - 719468;
    return days * 86400 + h * 3600 + m * 60 + sec;
}

static void copy_utf8(char* dst, size_t cap, const char* src) {
    size_t n = strlen(src ? src : "");
    if (n >= cap) {
        n = cap - 1;
        while (n && ((uint8_t)src[n] & 0xC0) == 0x80) n--;   // don't split a multi-byte character
    }
    memcpy(dst, src, n);
    dst[n] = 0;
    for (size_t i = 0; i < n; i++) if (dst[i] == '\n' || dst[i] == '\r') dst[i] = ' ';
}


// Better = unanswered beats answered, then newer beats older
static bool better(const MwComment& a, const MwComment& b) {
    if (!b.valid) return a.valid;
    if (a.answered != b.answered) return !a.answered;
    return a.created > b.created;
}

// Read one model's comments into m.best.
static bool fetch_comments(Model& m) {
    String path = "/v1/comment-service/commentandrating?designId=" + String(m.id) + "&limit=20&msgType=0";
    String resp;
    String saved = token;
    token = "";   // public read; no need to send the token
    int st = api(path.c_str(), nullptr, &resp);
    token = saved;
    if (st != 200) { task_log("mw: comments for %llu failed (%d)", (unsigned long long)m.id, st); return false; }
    JsonDocument filter;
    JsonObject c = filter["hits"][0]["comment"].to<JsonObject>();
    c["id"] = true; c["content"] = true; c["createTime"] = true; c["replyByDesignUser"] = true;
    c["user"]["uid"] = true; c["user"]["name"] = true;
    JsonObject r = c["commentReply"][0].to<JsonObject>();
    r["id"] = true; r["content"] = true; r["createTime"] = true;
    r["user"]["uid"] = true; r["user"]["name"] = true;
    JsonDocument d;
    if (deserializeJson(d, resp, DeserializationOption::Filter(filter), DeserializationOption::NestingLimit(16))) return false;
    uint64_t me = strtoull(uid.c_str(), nullptr, 10);
    MwComment best = {};
    for (JsonVariant h : d["hits"].as<JsonArray>()) {
        JsonObject cm = h["comment"];
        if (cm.isNull()) continue;
        uint64_t top = cm["id"] | (uint64_t)0;
        JsonArray replies = cm["commentReply"];
        // walk the thread: the comment, then its replies; "answered" = I spoke after it
        auto consider = [&](JsonObject it, bool is_reply, int idx) {
            if ((it["user"]["uid"] | (uint64_t)0) == me) return;
            MwComment x = {};
            x.valid = true;
            x.is_reply = is_reply;
            x.design_id = m.id;
            x.comment_id = top;
            x.item_id = it["id"] | (uint64_t)0;
            x.created = parse_iso(it["createTime"] | "");
            bool mine_after = false;
            for (int j = idx + 1; j < (int)replies.size(); j++)
                if ((replies[j]["user"]["uid"] | (uint64_t)0) == me) mine_after = true;
            x.answered = mine_after || (!is_reply && (cm["replyByDesignUser"] | false));
            copy_utf8(x.author, sizeof(x.author), it["user"]["name"] | "");
            copy_utf8(x.model, sizeof(x.model), m.title);
            copy_utf8(x.text, sizeof(x.text), it["content"] | "");
            if (better(x, best)) best = x;
        };
        consider(cm, false, -1);
        for (int j = 0; j < (int)replies.size(); j++) consider(replies[j], true, j);
    }
    m.best = best;
    return true;
}

static void refresh_comments() {
    bool any = false;
    for (int i = 0; i < n_models; i++) {
        Model& m = models[i];
        if (m.comments <= 0 || m.comments == m.seen) continue;
        if (fetch_comments(m)) { m.seen = m.comments; any = true; }
        vTaskDelay(pdMS_TO_TICKS(300));   // be gentle: one model at a time
    }
    newest = {};
    for (int i = 0; i < n_models; i++) if (better(models[i].best, newest)) newest = models[i].best;
    if (any) task_log("mw: newest comment by %.24s%s", newest.valid ? newest.author : "-",
                      newest.valid && !newest.answered ? " (unanswered)" : "");
}

// Returns true when the numbers were refreshed.
static bool fetch() {
    String resp;
    JsonDocument filter;
    filter["fanCount"] = true;
    filter["likeCount"] = true;
    filter["point"] = true;
    filter["name"] = true;
    filter["avatar"] = true;

    MakerWorldState next = work;
    if (token.length()) {
        int st = api("/v1/user-service/my/profile", nullptr, &resp);
        if (st == 401) { mark_expired(); return false; }
        JsonDocument d;
        if (st != 200 || deserializeJson(d, resp, DeserializationOption::Filter(filter))) {
            task_log("mw: profile fetch failed (%d)", st);
            return false;
        }
        next.fans = d["fanCount"] | 0;
        next.likes = d["likeCount"] | 0;
        next.points = d["point"] | 0;
        strlcpy(next.name, d["name"] | "", sizeof(next.name));
        avatar_url = d["avatar"] | "";

        // totalIncome = every boost ever received (redeemed or not)
        if (api("/v1/point-service/boost/boostbill?offset=0&limit=1", nullptr, &resp) == 200) {
            JsonDocument b;
            if (!deserializeJson(b, resp)) next.boosts = b["totalIncome"] | 0;
        }
        if (api("/v1/user-service/my/message/count", nullptr, &resp) == 200) {
            JsonDocument m;
            if (!deserializeJson(m, resp)) next.new_comments = m["commentCount"] | 0;
        }
    } else {
        int st = api(("/v1/user-service/user/profile/" + uid).c_str(), nullptr, &resp);
        JsonDocument d;
        if (st != 200 || deserializeJson(d, resp, DeserializationOption::Filter(filter))) {
            task_log("mw: public profile fetch failed (%d)", st);
            return false;
        }
        next.fans = d["fanCount"] | 0;
        next.likes = d["likeCount"] | 0;
        strlcpy(next.name, d["name"] | "", sizeof(next.name));
        avatar_url = d["avatar"] | "";
    }
    int dl, prints;
    if (fetch_model_totals(&dl, &prints)) {
        next.downloads = dl;
        next.prints = prints;
        refresh_comments();
        next.comment = newest;
    }
    if (avatar_url.length() && avatar_url != avatar_loaded && fetch_avatar()) {
        avatar_loaded = avatar_url;
        next.avatar_seq++;
    }
    next.has_points = token.length() > 0;
    next.has_data = true;
    next.link = MW_ONLINE;
    next.seq++;
    work = next;
    publish_state();
    return true;
}

static void set_replies() {
    JsonDocument d;
    if (deserializeJson(d, pending_replies) || !d.is<JsonArray>()) { task_log("mw: replies must be a list"); return; }
    JsonArray a = d.as<JsonArray>();
    Preferences p;
    p.begin("mw", false);
    for (int i = 0; i < MW_REPLIES; i++) {
        const char* t = i < (int)a.size() ? (a[i] | "") : "";
        char k[4];
        snprintf(k, sizeof(k), "r%d", i);
        if (*t) { copy_utf8(replies[i], sizeof(replies[i]), t); p.putString(k, replies[i]); }
        else    { strlcpy(replies[i], DEFAULT_REPLIES[i], sizeof(replies[i])); p.remove(k); }
    }
    p.end();
    publish_state();
    task_log("mw: quick replies saved");
}

// Reply = what the MakerWorld web page sends (checked 2026-11-28):
//   POST /v1/comment-service/comment/<top-level comment id>/reply
//   {"content":..., "images":[], "message":..., "atCommentId":<reply being answered, only inside a thread>}
static void send_reply(int preset) {
    const MwComment c = work.comment;
    work.reply_item = c.item_id;
    task_log("mw: reply %d requested (comment %s)", preset, c.valid ? "ok" : "none");
    if (!token.length())        { work.reply_state = MW_REPLY_NEEDS_POINTS; publish_state(); task_log("mw: reply needs points mode"); return; }
    if (!c.valid || preset < 0 || preset >= MW_REPLIES) return;
    uint32_t now = millis();
    if (sent_at[2] && now - sent_at[2] < 3600UL * 1000) {   // oldest of the last three is under an hour old
        work.reply_state = MW_REPLY_LIMIT;
        publish_state();
        task_log("mw: reply not sent - 3 in the last hour");
        return;
    }
    work.reply_state = MW_REPLY_SENDING;
    publish_state();
    JsonDocument d;
    d["content"] = replies[preset];
    d["message"] = replies[preset];
    d["images"].to<JsonArray>();
    if (c.is_reply) d["atCommentId"] = c.item_id;
    String body, resp, path = "/v1/comment-service/comment/" + String(c.comment_id) + "/reply";
    serializeJson(d, body);
    int st = api(path.c_str(), body.c_str(), &resp);
    if (st == 401) mark_expired();
    bool ok = st >= 200 && st < 300;
    if (ok) {
        sent_at[2] = sent_at[1]; sent_at[1] = sent_at[0]; sent_at[0] = now;
        work.comment.answered = true;
        for (int i = 0; i < n_models; i++) if (models[i].id == c.design_id) models[i].seen = -1;   // re-read that thread next poll
        task_log("mw: reply sent");
    } else {
        task_log("mw: reply failed (%d) %.60s", st, resp.c_str());
    }
    work.reply_state = ok ? MW_REPLY_SENT : MW_REPLY_FAILED;
    work.seq++;
    publish_state();
}

static void mw_task(void*) {
    load_cfg();
    publish_state();
    uint32_t last_fetch = 0;
    bool fetched = false;

    for (;;) {
        if (want_off) { want_off = false; forget(); fetched = false; }
        if (want_set_replies) { want_set_replies = false; set_replies(); }   // local only, no Wi-Fi needed

        if (WiFi.status() != WL_CONNECTED) {
            if (want_code || want_login) {   // drop it: the setup page asks again once Wi-Fi is up
                want_code = want_login = false;
                task_log("mw: waiting for Wi-Fi (add a network first)");
            }
            if (want_reply >= 0) {   // never send a stale tap later
                want_reply = -1;
                work.reply_state = MW_REPLY_FAILED;
                work.seq++;
                publish_state();
            }
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        if (want_reply >= 0) { int r = want_reply; want_reply = -1; send_reply(r); }
        if (want_code)  { want_code = false;  send_code(); }
        if (want_login) { want_login = false; login(); fetched = false; }

        if (uid.length() && work.link != MW_EXPIRED &&
            (!fetched || millis() - last_fetch >= POLL_MS)) {
            last_fetch = millis();
            fetched = fetch() || fetched;
            if (!fetched) last_fetch = millis() - POLL_MS + 30000;   // first fetch failed: retry in 30 s
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

void makerworld_init(void) {
    lock = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(mw_task, "makerworld", 10240, nullptr, 1, nullptr, 0);
}

bool makerworld_get(MakerWorldState* out) {
    xSemaphoreTake(lock, portMAX_DELAY);
    *out = shared;
    xSemaphoreGive(lock);
    bool changed = out->seq != last_seen_seq || out->link != last_seen_link;
    last_seen_seq = out->seq;
    last_seen_link = out->link;
    return changed;
}

bool makerworld_cmd(const char* json) {
    JsonDocument doc;
    if (deserializeJson(doc, json)) return false;
    if (doc["off"] | false) { want_off = true; return true; }
    if (doc["replies"].is<JsonArray>()) {
        serializeJson(doc["replies"], pending_replies);
        want_set_replies = true;
        return true;
    }
    if (doc["email"].is<const char*>() && doc["code"].is<const char*>()) {   // both at once: sign in, no new code
        strlcpy(pending_email, doc["email"], sizeof(pending_email));
    } else if (doc["email"].is<const char*>()) {
        strlcpy(pending_email, doc["email"], sizeof(pending_email));
        want_code = true;
        return true;
    }
    if (doc["code"].is<const char*>()) {
        if (!pending_email[0]) { task_log("mw: send the email first"); return true; }
        strlcpy(pending_code, doc["code"], sizeof(pending_code));
        want_points = doc["points"] | false;
        want_login = true;
        return true;
    }
    return false;
}

void makerworld_send_reply(int preset) { want_reply = preset; }

#else
// Boards built without the network stack: no MakerWorld page.
static MakerWorldState none = {};
void makerworld_init(void) {}
bool makerworld_get(MakerWorldState* out) { *out = none; return false; }
bool makerworld_cmd(const char* json) { (void)json; return false; }
void makerworld_send_reply(int preset) { (void)preset; }
#endif
