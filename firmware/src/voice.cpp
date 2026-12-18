#include "voice.h"
#include <Arduino.h>

#if VOICE_ENABLED
#include <WiFi.h>
#include <Wire.h>
#include <math.h>
#include <esp_heap_caps.h>
#include "ESP_I2S.h"
#include "chime.h"
#include "es7210.h"

// Wire protocol, both directions: [type:1][len:3, little-endian][payload]
//   board → Mac  'I' [ver]    sent on connect; ver 2 = takes 'p' and buffers speech
//                'G'          toggle (long-press, or a tap on the overlay)
//                'A' pcm      mic, 16-bit mono at the bus rate (44.1 kHz)
//   Mac → board  'M' / 'm'    mic on / off
//                'S' [view]   overlay: voice_view_t
//                'P' pcm      speech, 16-bit mono 44.1 kHz
//                'p' pcm      speech, 16-bit mono 22.05 kHz (half the Wi-Fi traffic;
//                             upsampled here). Sent only after the board's 'I'.
//                             Both go into a ~4 s jitter buffer: the Mac stays about
//                             a second ahead, and 'Q' empties the buffer at once.
//                'Q'          stop talking now (drop what's buffered)
//                'B' [id]     short tone: 1 listening, 2 got it, 3 conversation over
//                'V' [0-100]  speech volume (sent on connect; the chime keeps its own)
//
// The Mac does all the deciding (VAD, follow-up listening, interrupts) so the
// conversation logic lives in one place and the Mac-mic version keeps working.

static const uint16_t PORT      = 7710;
static const int      RATE      = 44100;  // the chime engine's bus rate
static const size_t   MIC_FRAMES = 1024;  // ~23 ms per 'A' frame
static const size_t   MAX_PLAY  = 8192;   // largest 'P' payload we accept (bytes, mono)
static const uint32_t AMP_IDLE_MS = 400;  // amp off after this long without speech
// Speech jitter buffer. With BLE on, Wi-Fi runs in modem sleep and delivers in
// bursts; with only the TCP window (~65 ms) between it and the speaker, speech
// stuttered and crackled (12-18). Playback waits for PREBUF, and on a dry spell
// writes silence: an I2S TX DMA left alone replays its last buffers (the crackle).
static const size_t   RING      = RATE * 4;       // samples, mono 44.1 kHz (~350 KB PSRAM)
static const size_t   PREBUF    = RATE * 3 / 10;  // start after 0.3 s queued...
static const uint32_t PUSH_GAP_MS = 150;          // ...or once the Mac pauses (short replies)
static const size_t   CHUNK     = 512;            // samples per I2S write (~12 ms)
static const uint8_t  PROTO_VER = 2;

static WiFiServer server(PORT);
static WiFiClient mac;
static volatile bool connected = false;
static volatile bool mic_on    = false;
static volatile bool toggle_req = false;
static volatile int  view      = VOICE_HIDDEN;
static int           last_view = VOICE_HIDDEN;

static int16_t* mic_buf;    // stereo frames from the bus
static int16_t* send_buf;   // 4-byte header + mono samples
static int16_t* play_mono;
static int16_t* play_st;
static uint8_t  speech_vol = 75;  // 0 dB on the ES8311; the chime's 65 was too quiet for speech
static bool     amp_is_on = false;
static uint32_t last_play_ms = 0;

static int16_t* ring;
static volatile uint32_t ring_wr = 0, ring_rd = 0;   // free-running sample counters
static volatile uint32_t last_push_ms = 0;
static volatile bool     flush_req = false;
static int16_t           up_prev = 0;                // last 22.05k sample, for upsampling
static int16_t*          play_out;                   // play task's own stereo chunk (tones use play_st)

static void send_frame(char type, const void* data, size_t len) {
    uint8_t h[4] = { (uint8_t)type, (uint8_t)len, (uint8_t)(len >> 8), (uint8_t)(len >> 16) };
    mac.write(h, 4);
    if (len) mac.write((const uint8_t*)data, len);
}

static void amp(bool on) {
    if (on == amp_is_on) return;
    amp_is_on = on;
    chime_amp(on);
    if (on) delay(8);   // same settle as the chime (avoids the turn-on pop)
}

static void play_mono_pcm(const int16_t* s, size_t n) {
    I2SClass* i2s = chime_i2s();
    if (!i2s) return;
    for (size_t i = 0; i < n; i++) play_st[2 * i] = play_st[2 * i + 1] = s[i];
    chime_lock();
    chime_volume(speech_vol);
    amp(true);
    i2s->write((uint8_t*)play_st, n * 4);
    chime_unlock();
    last_play_ms = millis();
}

static void tone(int id) {
    // 1 = rising blip (listening), 2 = falling blip (got it), 3 = two low blips (done)
    static const struct { int hz; int ms; } seq[][2] = {
        {{880, 70}, {0, 0}}, {{660, 70}, {0, 0}}, {{520, 60}, {390, 90}},
    };
    if (id < 1 || id > 3) return;
    for (auto& t : seq[id - 1]) {
        if (!t.hz) break;
        size_t n = (size_t)RATE * t.ms / 1000;
        if (n > MAX_PLAY / 2) n = MAX_PLAY / 2;
        for (size_t i = 0; i < n; i++) {
            float env = fminf(1.0f, fminf(i, n - i) / 200.0f);   // 4.5 ms fade in/out: no clicks
            play_mono[i] = (int16_t)(6000 * env * sinf(2 * M_PI * t.hz * i / RATE));
        }
        play_mono_pcm(play_mono, n);
    }
}

// Read exactly n bytes or give up (connection gone / stalled > 2 s).
static bool read_exact(uint8_t* dst, size_t n) {
    uint32_t t0 = millis();
    while (n) {
        int a = mac.available();
        if (a > 0) {
            int r = mac.read(dst, n < (size_t)a ? n : (size_t)a);
            if (r > 0) { dst += r; n -= r; t0 = millis(); continue; }
        }
        if (!mac.connected() || millis() - t0 > 2000) return false;
        vTaskDelay(1);
    }
    return true;
}

// Producer (voice task): append mono 44.1k samples, waiting for room if the Mac
// got too far ahead. False if the Mac went away while waiting.
static bool ring_push(const int16_t* s, size_t n) {
    while (n) {
        uint32_t space = RING - (ring_wr - ring_rd);
        if (!space) {
            if (!mac.connected()) return false;
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        size_t k = n < space ? n : space;
        for (size_t i = 0; i < k; i++) ring[(ring_wr + i) % RING] = s[i];
        ring_wr += k;
        s += k; n -= k;
        last_push_ms = millis();
    }
    return true;
}

// Consumer: one task owns the speaker while speech plays.
static void play_task(void*) {
    bool running = false;
    for (;;) {
        if (flush_req) { ring_rd = ring_wr; flush_req = false; running = false; }
        uint32_t avail = ring_wr - ring_rd;
        if (!running && avail && (avail >= PREBUF || millis() - last_push_ms > PUSH_GAP_MS)) running = true;
        if (running && !avail) running = false;            // dry: wait for PREBUF again
        I2SClass* i2s = chime_i2s();
        if (running && i2s) {
            size_t n = avail < CHUNK ? avail : CHUNK;
            for (size_t i = 0; i < n; i++) play_out[2 * i] = play_out[2 * i + 1] = ring[(ring_rd + i) % RING];
            chime_lock();
            chime_volume(speech_vol);
            amp(true);
            i2s->write((uint8_t*)play_out, n * 4);
            chime_unlock();
            ring_rd += n;
            last_play_ms = millis();
        } else if (amp_is_on && i2s) {
            // Keep the DMA fed with silence until the amp goes off (no replayed scraps).
            memset(play_out, 0, CHUNK * 4);
            chime_lock();
            i2s->write((uint8_t*)play_out, CHUNK * 4);
            if (millis() - last_play_ms > AMP_IDLE_MS) amp(false);
            chime_unlock();
        } else {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
}

static bool handle_frame(void) {
    uint8_t h[4];
    if (!read_exact(h, 4)) return false;
    size_t len = h[1] | (h[2] << 8) | (h[3] << 16);
    switch (h[0]) {
    case 'P':
        if (len > MAX_PLAY || (len & 1)) break;
        if (!read_exact((uint8_t*)play_mono, len)) return false;
        return ring_push(play_mono, len / 2);
    case 'p': {                                            // 22.05 kHz → 44.1 kHz
        if (len > MAX_PLAY / 2 || (len & 1)) break;
        int16_t* half = play_mono + MAX_PLAY / 4;          // upper half of play_mono as input
        if (!read_exact((uint8_t*)half, len)) return false;
        size_t n = len / 2;
        for (size_t i = 0; i < n; i++) {
            play_mono[2 * i]     = (int16_t)(((int32_t)up_prev + half[i]) / 2);
            play_mono[2 * i + 1] = half[i];
            up_prev = half[i];
        }
        return ring_push(play_mono, n * 2);
    }
    case 'S': case 'B': case 'V': {
        uint8_t v;
        if (len != 1) break;
        if (!read_exact(&v, 1)) return false;
        if (h[0] == 'S') view = v;
        else if (h[0] == 'B') tone(v);
        else speech_vol = v > 100 ? 100 : v;
        return true;
    }
    case 'M': mic_on = true;  if (!len) return true; break;
    case 'm': mic_on = false; if (!len) return true; break;
    case 'Q': flush_req = true; if (!len) return true; break;   // play task empties the buffer
    }
    // Unknown or malformed: skip the payload so the stream stays aligned.
    uint8_t junk[64];
    while (len) {
        size_t k = len < sizeof(junk) ? len : sizeof(junk);
        if (!read_exact(junk, k)) return false;
        len -= k;
    }
    return true;
}

static void drop_mac(void) {
    flush_req = true;
    mac.stop();
    connected = false;
    mic_on = false;
    view = VOICE_HIDDEN;
    amp(false);
}

static void voice_task(void*) {
    bool listening = false;    // server + mDNS up
    bool was_mic = false;
    for (;;) {
        if (WiFi.status() != WL_CONNECTED) {
            if (connected) drop_mac();
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        if (!listening) {
            // No mDNS: with BLE on, Wi-Fi runs in modem sleep and misses multicast
            // queries (tokki.local never resolved), and the mDNS task costs internal
            // RAM the printer's TLS needs. hiclaude finds us by scanning the /24.
            server.begin();
            server.setNoDelay(true);
            listening = true;
            Serial.printf("voice: waiting for hiclaude at %s:%u\n", WiFi.localIP().toString().c_str(), PORT);
        }
        if (server.hasClient()) {          // newest Mac wins (it reconnects after sleep)
            if (connected) drop_mac();
            mac = server.accept();
            mac.setNoDelay(true);
            connected = true;
            up_prev = 0;
            send_frame('I', &PROTO_VER, 1);
            Serial.println("voice: hiclaude attached");
        }
        if (connected && !mac.connected()) {
            Serial.println("voice: hiclaude left");
            drop_mac();
        }
        if (!connected) { vTaskDelay(pdMS_TO_TICKS(50)); continue; }

        // Toggles are checked between frames too: a tap mid-reply must reach the Mac.
        do {
            if (toggle_req) { toggle_req = false; send_frame('G', nullptr, 0); }
            if (mac.available() < 1) break;
            if (!handle_frame()) drop_mac();
        } while (connected);
        if (!connected) continue;

        I2SClass* i2s = chime_i2s();
        if (mic_on && i2s) {
            if (!was_mic) {
                // The RX DMA ran unattended since last time; drop ~100 ms of stale audio.
                for (int i = 0; i < 4; i++) i2s->readBytes((char*)mic_buf, MIC_FRAMES * 4);
            }
            size_t got = i2s->readBytes((char*)mic_buf, MIC_FRAMES * 4) / 4;
            int16_t* mono = send_buf + 2;   // after the 4-byte header
            // L/R = ES7210 MIC1/MIC2, both real mics (MIC3 is the speaker loopback
            // Xiaozhi uses for echo cancel). Averaging them buys ~3 dB of SNR.
            for (size_t i = 0; i < got; i++) mono[i] = (mic_buf[2 * i] + mic_buf[2 * i + 1]) / 2;
            size_t len = got * 2;
            uint8_t* h = (uint8_t*)send_buf;
            h[0] = 'A'; h[1] = len; h[2] = len >> 8; h[3] = len >> 16;
            if (mac.write((uint8_t*)send_buf, 4 + len) != 4 + len) drop_mac();
        } else {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        was_mic = mic_on;
    }
}

void voice_init(void) {
    if (!chime_i2s()) { Serial.println("voice: no I2S (chime init failed), Hi Claude off"); return; }

    // ES7210 as I2S slave on the chime's bus (shared MCLK/BCLK/LRCK, data on GPIO10).
    audio_hal_codec_config_t cfg = {};
    cfg.adc_input  = AUDIO_HAL_ADC_INPUT_ALL;
    cfg.codec_mode = AUDIO_HAL_CODEC_MODE_ENCODE;
    cfg.i2s_iface.mode    = AUDIO_HAL_MODE_SLAVE;
    cfg.i2s_iface.fmt     = AUDIO_HAL_I2S_NORMAL;
    cfg.i2s_iface.samples = AUDIO_HAL_44K_SAMPLES;
    cfg.i2s_iface.bits    = AUDIO_HAL_BIT_LENGTH_16BITS;
    esp_err_t err = es7210_adc_init(&Wire, &cfg);
    err |= es7210_adc_config_i2s(cfg.codec_mode, &cfg.i2s_iface);
    err |= es7210_adc_set_gain((es7210_input_mics_t)(ES7210_INPUT_MIC1 | ES7210_INPUT_MIC2), GAIN_37_5DB);   // max; speech still peaks ~-30 dBFS at desk distance
    err |= es7210_adc_ctrl_state(cfg.codec_mode, AUDIO_HAL_CTRL_START);
    if (err != ESP_OK) Serial.println("voice: ES7210 init reported errors");

    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    mic_buf   = (int16_t*)heap_caps_malloc(MIC_FRAMES * 4, caps);
    send_buf  = (int16_t*)heap_caps_malloc(4 + MIC_FRAMES * 2, caps);
    play_mono = (int16_t*)heap_caps_malloc(MAX_PLAY, caps);
    play_st   = (int16_t*)heap_caps_malloc(MAX_PLAY * 2, caps);
    ring      = (int16_t*)heap_caps_malloc(RING * 2, caps);
    play_out  = (int16_t*)heap_caps_malloc(CHUNK * 4, caps);
    if (!mic_buf || !send_buf || !play_mono || !play_st || !ring || !play_out) { Serial.println("voice: out of PSRAM"); return; }
    xTaskCreatePinnedToCore(voice_task, "voice", 6144, nullptr, 1, nullptr, 0);
    xTaskCreatePinnedToCore(play_task, "voice_play", 3072, nullptr, 2, nullptr, 0);
}

bool voice_connected(void) { return connected; }

bool voice_toggle(void) {
    if (!connected) return false;
    toggle_req = true;
    return true;
}

bool voice_poll(voice_view_t* out) {
    int v = view;
    *out = (voice_view_t)v;
    if (v == last_view) return false;
    last_view = v;
    return true;
}

void voice_mictest(void) {
    I2SClass* i2s = chime_i2s();
    if (!i2s || !mic_buf || mic_on) { Serial.println("mictest: busy or no I2S"); return; }
    for (int i = 0; i < 4; i++) i2s->readBytes((char*)mic_buf, MIC_FRAMES * 4);   // stale DMA
    int peak[2] = {0, 0};
    double sq[2] = {0, 0};
    size_t total = 0;
    while (total < (size_t)RATE) {
        size_t got = i2s->readBytes((char*)mic_buf, MIC_FRAMES * 4) / 4;
        if (!got) break;
        for (size_t i = 0; i < got; i++)
            for (int c = 0; c < 2; c++) {
                int v = mic_buf[2 * i + c];
                if (abs(v) > peak[c]) peak[c] = abs(v);
                sq[c] += (double)v * v;
            }
        total += got;
    }
    if (!total) { Serial.println("mictest: no samples"); return; }
    Serial.printf("mictest: %u frames  L peak %d rms %.0f | R peak %d rms %.0f\n", (unsigned)total,
                  peak[0], sqrt(sq[0] / total), peak[1], sqrt(sq[1] / total));
}

#else
void voice_init(void) {}
bool voice_connected(void) { return false; }
bool voice_toggle(void) { return false; }
bool voice_poll(voice_view_t* out) { *out = VOICE_HIDDEN; return false; }
void voice_mictest(void) {}
#endif
