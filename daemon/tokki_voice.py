#!/usr/bin/env python3
"""Talk to Claude through the Tokki: press the middle key (or long-press the
screen), ask, and the answer is read out loud.

    tokki_voice.py serve      run the voice helper (the setup script starts it at login)
    tokki_voice.py ask TEXT   skip the mic and ask straight away (testing)
    tokki_voice.py press      same as pressing the middle key (testing)

The board only listens and plays. Everything else runs here, on this Mac:
    board mic (Wi-Fi) → silero VAD (stops 1 s after you stop) → SenseVoice
    (local speech-to-text, English / Chinese / Japanese / Korean / Cantonese)
    → a warm `claude -p` (your own Claude plan) → macOS `say` → speaker

Where the answer is played (config key `voice_out`):
    mac    (default) whatever this Mac is playing sound through right now:
           a Bluetooth / AirPlay speaker if one is connected, else the Mac's own.
           The Tokki's speaker is small, so this sounds a lot better.
    board  the Tokki's own speaker (for a Tokki in a room the Mac can't be heard from)

Claude gets no tools: anyone in the room can talk to the Tokki, so it can't
read files, run commands or send anything. Each question uses the owner's
Claude plan, like any other Claude Code message.

Wire protocol with the board: see firmware/src/voice.cpp.
"""

import contextlib
import json
import os
import queue
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import wave
from pathlib import Path

HOME = Path.home()
CONFIG_FILE = HOME / ".config" / "claude-usage-monitor" / "config"
STATE = HOME / ".tokki" / "voice"
MODELS = Path(os.environ.get("TOKKI_VOICE_MODELS", STATE / "models"))
SV_MODEL = MODELS / "model.int8.onnx"
SV_TOKENS = MODELS / "tokens.txt"
VAD_MODEL = MODELS / "silero_vad.onnx"
SOCK = STATE / "sock"
LOG = STATE / "voice.jsonl"
IP_CACHE = STATE / "board_ip"

MODEL = "sonnet"
IDLE_RESET = 10 * 60      # after a conversation, this long idle → fresh warm session
SR = 16000                # SenseVoice / VAD rate
END_SILENCE = 1.0         # this much quiet after speech = done talking
NO_SPEECH = 8             # nothing heard for this long after the press → give up
MAX_REC = 30

BOARD_HOST = os.environ.get("TOKKI_BOARD", "tokki.local")
BOARD_PORT = 7710
BOARD_RATE = 44100        # the board's I2S bus runs at 44.1 kHz both ways
BOARD_VAD_GAIN = 10       # the board mic is quiet even at max gain; amplify for VAD only
BOARD_LEAD_OLD = 0.3      # old firmware plays straight from the network: stay close
BOARD_LEAD = 1.0          # firmware v2 buffers ~4 s and 'Q' empties it, so run well ahead
BOARD_RATE_V2 = 22050     # firmware v2 takes 'p' frames at half rate: half the Wi-Fi traffic
MAC_RATE = 24000
SPEAKER_WAKE = 0.3        # Bluetooth speakers swallow the first bit after a nap: pad with silence
TONES = {"listen": 1, "got": 2, "done": 3}
HIDDEN, LISTENING, THINKING, SPEAKING = 0, 1, 2, 3   # firmware voice_view_t

# Preferred macOS voices, best first. Premium / Enhanced copies win when the
# owner has downloaded them (System Settings > Accessibility > Spoken Content).
EN_VOICES = ["Ava", "Zoe", "Samantha", "Allison", "Evan", "Nathan", "Tom", "Susan"]
ZH_VOICES = ["Tingting", "Lilian", "Yu-shu", "Meijia"]

PROMPT = """You are the voice of Claude Tokki, a little desk screen. Everything you write is read out loud by text-to-speech, word for word, so:
- Usually one to three short sentences, spoken style. No markdown, lists, tables, links, code, file paths or emoji.
- Answer in the language you were asked in.
- You have no tools here: you can't read files, browse, run anything or send messages. If asked to, say it's something to do at the computer.
- The question comes from speech recognition and may have misheard words: go with the most likely meaning, and if two readings both make sense, ask which one.
It is now {now}."""

MSG = {   # spoken by the helper itself, in the asker's language when known
    "en": {"unclear": "Sorry, I didn't catch that. Try again?",
           "error": "Something went wrong on the Mac. Try again in a moment.",
           "no_claude": "Claude Code isn't installed or signed in on the Mac."},
    "zh": {"unclear": "没听清，再说一次？",
           "error": "Mac 那边出错了，等一下再试。",
           "no_claude": "Mac 上没装 Claude Code，或者还没登录。"},
}


def log(rec):
    with contextlib.suppress(OSError):
        LOG.parent.mkdir(parents=True, exist_ok=True)
        with open(LOG, "a") as f:
            f.write(json.dumps(rec, ensure_ascii=False) + "\n")


def config():
    out = {}
    with contextlib.suppress(OSError):
        for line in CONFIG_FILE.read_text().splitlines():
            if "=" in line and not line.lstrip().startswith("#"):
                k, v = line.split("=", 1)
                out[k.strip()] = v.strip()
    return out


def find_claude():
    path = os.pathsep.join([str(HOME / ".local" / "bin"), str(HOME / ".claude" / "local"),
                            "/opt/homebrew/bin", "/usr/local/bin", os.environ.get("PATH", "")])
    return shutil.which("claude", path=path)


def mac_silent():
    """True when the Mac's output is muted or at volume 0: playing there would
    look like the Tokki ignoring you, so the board speaks instead."""
    try:
        out = subprocess.run(["osascript", "-e", "set v to get volume settings",
                              "-e", "(output muted of v as text) & \" \" & (output volume of v as text)"],
                             capture_output=True, text=True, timeout=3).stdout.split()
        return out[0] == "true" or out[1] in ("0", "missing")
    except Exception:  # noqa: BLE001 — can't tell: assume it's audible
        return False


def is_english(s):
    letters = sum(c.isascii() and c.isalpha() for c in s)
    cjk = sum("一" <= c <= "鿿" for c in s)
    return letters > 3 * cjk


_voices = None


def pick_voice(s):
    """Best installed voice for this sentence's language, or None (the system voice)."""
    global _voices
    if _voices is None:
        _voices = []
        try:
            out = subprocess.run(["say", "-v", "?"], capture_output=True, text=True, timeout=10).stdout
            for line in out.splitlines():
                m = re.match(r"(.+?)\s+([a-z]{2}_[A-Z]{2})\s+#", line)
                if m:
                    _voices.append((m.group(1).strip(), m.group(2)))
        except Exception:  # noqa: BLE001
            pass
    en = is_english(s)
    names, langs = (EN_VOICES, ("en_US", "en_GB", "en_AU")) if en else (ZH_VOICES, ("zh_CN", "zh_TW"))
    have = [n for n, loc in _voices if loc in langs]
    for base in names:
        mine = [n for n in have if n == base or n.startswith(base + " (")]
        for tier in ("Premium", "Enhanced", ""):
            hit = next((n for n in mine if tier in n), None)
            if hit:
                return hit
    return have[0] if have and not en else None


def say_pcm(s, rate):
    """Render one sentence with macOS `say` to 16-bit mono PCM at `rate`."""
    voice = pick_voice(s)
    with tempfile.NamedTemporaryFile(suffix=".wav") as f:
        cmd = ["say", "-o", f.name, "--file-format=WAVE", f"--data-format=LEI16@{rate}"]
        if voice:
            cmd += ["-v", voice]
        subprocess.run(cmd + [s], check=True, capture_output=True, timeout=30)
        with wave.open(f.name) as w:
            return w.readframes(w.getnframes())


def resample(x, src, dst):
    import numpy as np
    t = np.arange(int(len(x) * dst / src)) * (src / dst)
    return np.interp(t, np.arange(len(x)), x).astype(np.int16)


def downsample_16k(x, sr=BOARD_RATE):
    """44.1k → 16k with a low-pass first (aliasing makes SenseVoice mishear)."""
    import numpy as np
    taps = 101
    k = np.arange(taps) - (taps - 1) / 2
    h = np.sinc(2 * 7000 / sr * k) * np.hamming(taps)
    y = np.convolve(x, h / h.sum(), mode="same")
    t = np.arange(int(len(y) * SR / sr)) * (sr / SR)
    return np.interp(t, np.arange(len(y)), y).astype(np.float32)


# ── The board: one TCP link to tokki.local:7710 ──────────────────

class Board:
    """Frames are [type 1B][len 3B little-endian][payload].
    board → Mac: 'G' key press, 'A' mic PCM.  Mac → board: 'M'/'m' mic on/off,
    'S' overlay, 'P' speech PCM, 'Q' stop, 'B' tone, 'V' volume, 'h' heartbeat.
    """
    def __init__(self, on_press, volume):
        self.on_press = on_press
        self.volume = volume
        self.ver = 1          # firmware sends 'I' [version] on connect; none = old firmware
        self.sock = None
        self.wlock = threading.Lock()
        self.mic = None
        threading.Thread(target=self._run, daemon=True).start()

    @property
    def up(self):
        return self.sock is not None

    @property
    def rate(self):
        return BOARD_RATE_V2 if self.ver >= 2 else BOARD_RATE

    def send(self, kind, payload=b""):
        s = self.sock
        if s is None:
            return False
        n = len(payload)
        try:
            with self.wlock:
                s.sendall(bytes([ord(kind), n & 255, (n >> 8) & 255, n >> 16]) + payload)
            return True
        except OSError:
            self._drop(s)
            return False

    def view(self, v):
        self.send("S", bytes([v]))

    def tone(self, name):
        self.send("B", bytes([TONES[name]]))

    def halt(self):
        self.send("Q")

    def _drop(self, s):
        if self.sock is s:
            self.sock = None
            with contextlib.suppress(OSError):
                s.close()
            if self.mic is not None:
                self.mic.put(None)

    @staticmethod
    def _scan():
        """Knock on port 7710 across this Mac's /24 and return the first IP that answers.

        The board keeps Bluetooth on, so its Wi-Fi is in power-save and misses
        multicast: tokki.local often doesn't resolve. The cached IP plus this
        scan is what actually finds it.
        """
        import select
        try:
            probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            probe.connect(("192.168.0.1", 9))    # sends nothing; picks our LAN address
            me = probe.getsockname()[0]
            probe.close()
        except OSError:
            return None
        net = me.rsplit(".", 1)[0]
        pending = {}
        for i in range(1, 255):
            ip = f"{net}.{i}"
            if ip == me:
                continue
            c = socket.socket()
            c.setblocking(False)
            c.connect_ex((ip, BOARD_PORT))
            pending[c] = ip
        found, deadline = None, time.time() + 1.5
        while pending and not found and time.time() < deadline:
            _, w, _ = select.select([], list(pending), [], 0.2)
            for c in w:
                if c.getsockopt(socket.SOL_SOCKET, socket.SO_ERROR) == 0:
                    found = pending[c]
                    break
                c.close()
                del pending[c]
        for c in pending:
            c.close()
        return found

    def _connect(self):
        cands = [BOARD_HOST]
        with contextlib.suppress(OSError):
            cands.append(IP_CACHE.read_text().strip())
        for host in cands:
            try:
                return socket.create_connection((host, BOARD_PORT), timeout=2)
            except OSError:
                pass
        if BOARD_HOST != "tokki.local":
            return None
        ip = self._scan()
        if not ip:
            return None
        try:
            s = socket.create_connection((ip, BOARD_PORT), timeout=2)
        except OSError:
            return None
        IP_CACHE.parent.mkdir(parents=True, exist_ok=True)
        IP_CACHE.write_text(ip)
        return s

    def _run(self):
        wait = 5
        while True:
            s = self._connect()
            if s is None:
                time.sleep(wait)
                wait = min(wait * 2, 60)
                continue
            wait = 5
            s.settimeout(None)
            s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self.ver = 1
            self.sock = s
            self.send("V", bytes([self.volume]))
            print(f"[board] connected ({s.getpeername()[0]}): press the middle key to talk", flush=True)
            threading.Thread(target=self._heartbeat, args=(s,), daemon=True).start()
            try:
                self._read(s)
            except OSError:
                pass
            self._drop(s)
            print("[board] disconnected, reconnecting", flush=True)
            time.sleep(5)

    def _heartbeat(self, s):
        # A reflashed / rebooted board leaves a half-open socket: only a write finds out.
        while self.sock is s:
            time.sleep(10)
            self.send("h")

    def _read(self, s):
        f = s.makefile("rb")
        while True:
            h = f.read(4)
            if len(h) < 4:
                return
            n = h[1] | h[2] << 8 | h[3] << 16
            body = f.read(n) if n else b""
            if h[0] == ord("I") and body:
                self.ver = body[0]
                print(f"[board] firmware voice v{self.ver}", flush=True)
            elif h[0] == ord("G"):
                threading.Thread(target=self.on_press, daemon=True).start()
            elif h[0] == ord("A") and self.mic is not None:
                self.mic.put(body)

    def play(self, pcm, alive, rate=None):
        """Stream PCM (at self.rate) ahead of real time; returns when it's done (or alive() goes false)."""
        rate = rate or self.rate
        kind, lead = ("p", BOARD_LEAD) if rate == BOARD_RATE_V2 else ("P", BOARD_LEAD_OLD)
        self.view(SPEAKING)
        chunk = rate // 50 * 2                # 20 ms
        t0, sent = time.time(), 0.0
        for i in range(0, len(pcm), chunk):
            if not alive() or not self.send(kind, pcm[i:i + chunk]):
                return
            sent += len(pcm[i:i + chunk]) / 2 / rate
            ahead = sent - (time.time() - t0)
            if ahead > lead:
                time.sleep(ahead - lead)
        while alive() and time.time() - t0 < sent:
            time.sleep(0.02)
        if os.environ.get("TOKKI_VOICE_DEBUG"):
            print(f"[board] sent {sent:.2f}s of audio in {time.time() - t0:.2f}s", flush=True)


class MacSpeaker:
    """Plays on whatever output this Mac is using right now. The overlay and the
    tones stay on the board. If playback fails mid-answer (speaker switched off),
    the rest goes to the board's speaker."""
    rate = MAC_RATE

    def __init__(self, board):
        import sounddevice as sd
        # PortAudio fixes its device list at start-up: restart it so a speaker
        # connected since then is seen. Only called between conversations.
        with contextlib.suppress(Exception):
            sd._terminate()
            sd._initialize()
        self.board = board
        self.name = sd.query_devices(kind="output")["name"]
        self.wake = "MacBook" not in self.name and "Mac mini" not in self.name and "iMac" not in self.name
        self.idle_since = 0.0
        self.dead = False
        self.warm = None

    def view(self, v):
        self.board.view(v)

    def warm_up(self):
        """Open the output while the person is still talking: the first open after
        a long idle can take seconds (4.6 s on Bluetooth headphones), later ones don't."""
        import numpy as np
        import sounddevice as sd

        def run():
            with contextlib.suppress(Exception):
                sd.play(np.zeros(self.rate // 10, np.int16), self.rate)
                sd.wait()
        self.warm = threading.Thread(target=run, daemon=True)
        self.warm.start()

    def halt(self):
        import sounddevice as sd
        sd.stop()
        if self.dead:
            self.board.halt()

    def play(self, pcm, alive):
        import numpy as np
        import sounddevice as sd
        x = np.frombuffer(pcm, dtype=np.int16)
        if self.warm:
            self.warm.join()
            self.warm = None
        if not self.dead:
            self.view(SPEAKING)
            if self.wake and time.time() - self.idle_since > 3:
                x = np.concatenate([np.zeros(int(self.rate * SPEAKER_WAKE), np.int16), x])
            try:
                sd.play(x, self.rate)
                end = time.time() + len(x) / self.rate + 1
                while alive() and time.time() < end and sd.get_stream().active:
                    time.sleep(0.02)
                if not alive():
                    sd.stop()
                return
            except Exception as e:  # noqa: BLE001 — a lost speaker mustn't mute the answer
                print(f"[mouth] {self.name} failed, using the Tokki's speaker: {e}", flush=True)
                self.dead = True
                x = np.frombuffer(pcm, dtype=np.int16)
            finally:
                self.idle_since = time.time()
        r = self.board.rate
        self.board.play(resample(x, self.rate, r).tobytes(), alive, r)


# ── Brain: one warm `claude -p` ──────────────────────────────────

class Brain:
    """A cold `claude -p` takes 7–9 s to start; a long-lived stream-json one
    answers follow-ups in 1–2 s. Replaced after IDLE_RESET so context stays short."""

    def __init__(self):
        self.p = None
        self.events = None
        self.used_at = None
        self.lock = threading.Lock()
        self.cwd = STATE / "session"

    def spawn(self):
        self.close()
        claude = find_claude()
        if not claude:
            raise FileNotFoundError("claude")
        self.cwd.mkdir(parents=True, exist_ok=True)
        cmd = [claude, "-p", "--input-format", "stream-json", "--output-format", "stream-json",
               "--verbose", "--include-partial-messages", "--model", MODEL,
               "--tools", "", "--strict-mcp-config",
               # project settings only (an empty folder): keeps the Tokki's own
               # Claude Code hooks from showing this as a session on the screen
               "--setting-sources", "project",
               "--append-system-prompt", PROMPT.format(now=time.strftime("%A %Y-%m-%d %H:%M"))]
        self.p = subprocess.Popen(cmd, cwd=self.cwd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, text=True, bufsize=1)
        self.events = queue.Queue()
        threading.Thread(target=self._read, args=(self.p, self.events), daemon=True).start()
        t = time.time()
        for _ in self.ask("(warm-up: reply with just the word ok)"):
            pass
        self.used_at = None
        print(f"[brain] ready, warm-up {time.time() - t:.1f}s", flush=True)

    @staticmethod
    def _read(p, q):
        for line in p.stdout:
            with contextlib.suppress(ValueError):
                q.put(json.loads(line))
        q.put(None)

    def close(self):
        if self.p and self.p.poll() is None:
            self.p.terminate()
        self.p = None

    def ready(self):
        return self.p is not None and self.p.poll() is None

    def ask(self, text):
        """Yields text deltas until the result. Always reads to the result, even
        when interrupted, or the next question gets this one's tail."""
        msg = {"type": "user", "message": {"role": "user", "content": text}}
        self.p.stdin.write(json.dumps(msg, ensure_ascii=False) + "\n")
        self.p.stdin.flush()
        while True:
            e = self.events.get(timeout=180)
            if e is None:
                raise RuntimeError("claude exited")
            t = e.get("type")
            if t == "stream_event":
                ev = e["event"]
                if ev.get("type") == "content_block_delta" and ev["delta"].get("type") == "text_delta":
                    yield ev["delta"]["text"]
            elif t == "result":
                if e.get("is_error"):
                    raise RuntimeError(f"claude: {str(e.get('result'))[:200]}")
                return


# ── Mouth: sentence by sentence ──────────────────────────────────

class Mouth:
    """Synthesis and playback run on two threads: sentence N+1 renders while N plays."""

    def __init__(self):
        self.texts = queue.Queue()
        self.clips = queue.Queue()
        self.gen = 0
        self.pending = 0
        self.cv = threading.Condition()
        self.first_at = None
        self.out = None
        self.cur = None
        threading.Thread(target=self._synth, daemon=True).start()
        threading.Thread(target=self._play, daemon=True).start()

    def say(self, s):
        with self.cv:
            self.pending += 1
        self.texts.put((self.gen, s, self.out))

    def _synth(self):
        while True:
            g, s, out = self.texts.get()
            pcm = None
            if g == self.gen and out:
                try:
                    pcm = say_pcm(s, out.rate)
                except Exception as e:  # noqa: BLE001
                    print(f"[mouth] say failed, skipping a sentence: {e}", flush=True)
            self.clips.put((g, pcm, out))

    def _play(self):
        while True:
            g, pcm, out = self.clips.get()
            if g == self.gen and out and pcm:
                if self.first_at is None:
                    self.first_at = time.time()
                self.cur = out
                with contextlib.suppress(Exception):
                    out.play(pcm, lambda: g == self.gen)
                self.cur = None
                if self.pending <= 1 and g == self.gen:
                    out.view(THINKING)
            with self.cv:
                self.pending -= 1
                self.cv.notify_all()

    def stop(self):
        self.gen += 1
        if self.cur:
            self.cur.halt()

    def wait(self):
        with self.cv:
            self.cv.wait_for(lambda: self.pending == 0)


def speakable(s):
    s = re.sub(r"https?://\S+", "", s)
    s = re.sub(r"[*#`|>_~]+", "", s)
    s = re.sub(r"^\s*([-•]|\d+\.)\s+", "", s, flags=re.M)
    return s.strip()


END = re.compile(r"[。！？!?；;\n]|\.(\s|$)")
COMMA = re.compile(r"[，,：:]")


def split_ready(buf, first):
    """Cut speakable sentences off the front of buf. The very first one may end at
    a comma (at least 8 chars in) so the answer starts sooner."""
    out = []
    while True:
        m = END.search(buf)
        if not m and first and not out:
            m = next((c for c in COMMA.finditer(buf) if c.start() >= 8), None)
        if not m:
            return out, buf
        out.append(buf[:m.end()])
        buf = buf[m.end():]


# ── Ears: VAD + SenseVoice ───────────────────────────────────────

class Ears:
    def __init__(self):
        import sherpa_onnx
        t = time.time()
        self.rec = sherpa_onnx.OfflineRecognizer.from_sense_voice(
            model=str(SV_MODEL), tokens=str(SV_TOKENS), language="", use_itn=True, num_threads=4)
        self.peak = 0.0
        print(f"[ears] SenseVoice loaded in {time.time() - t:.1f}s", flush=True)

    @staticmethod
    def _vad(max_speech=None):
        import sherpa_onnx
        cfg = sherpa_onnx.VadModelConfig()
        cfg.silero_vad.model = str(VAD_MODEL)
        cfg.silero_vad.threshold = 0.5
        cfg.silero_vad.min_silence_duration = 0.25
        cfg.silero_vad.min_speech_duration = 0.25
        if max_speech:
            cfg.silero_vad.max_speech_duration = max_speech
        cfg.sample_rate = SR
        return sherpa_onnx.VoiceActivityDetector(cfg, buffer_size_in_seconds=60), cfg.silero_vad.window_size

    def record(self, board, stop_evt, no_speech):
        """Board mic until 1 s of quiet after speech (or another press). None = nothing heard."""
        import numpy as np
        q = queue.Queue()
        vad, win = self._vad()
        chunks, buf = [], np.zeros(0, np.float32)
        heard, quiet, t0 = False, 0.0, time.time()
        self.peak = 0.0
        board.mic = q
        board.send("M")
        board.view(LISTENING)
        try:
            while not stop_evt.is_set():
                try:
                    x = q.get(timeout=0.1)
                except queue.Empty:
                    x = b""
                if x is None or not board.up:
                    break
                if x:
                    x = np.frombuffer(x, dtype=np.int16).astype(np.float32) / 32768
                    chunks.append(x)
                    self.peak = max(self.peak, float(np.abs(x).max()))
                    x = np.interp(np.arange(int(len(x) * SR / BOARD_RATE)) * (BOARD_RATE / SR),
                                  np.arange(len(x)), x).astype(np.float32)
                    buf = np.concatenate([buf, x])
                while len(buf) >= win:
                    vad.accept_waveform(np.clip(buf[:win] * BOARD_VAD_GAIN, -1, 1))
                    buf = buf[win:]
                    if vad.is_speech_detected():
                        heard, quiet = True, 0.0
                    elif heard:
                        quiet += win / SR
                while not vad.empty():
                    vad.pop()
                el = time.time() - t0
                if (heard and quiet >= END_SILENCE) or el > MAX_REC:
                    break
                if not heard and el > no_speech:
                    break
        finally:
            board.send("m")
            board.mic = None
        if not chunks or not heard:
            return None
        return downsample_16k(np.concatenate(chunks))

    def transcribe(self, audio):
        """Cut at pauses only to stay under ~20 s per piece (SenseVoice drops words
        on long input), but keep neighbouring speech together for context."""
        import numpy as np
        peak = float(np.abs(audio).max())
        if peak > 0:
            audio = audio * (0.9 / peak)
        vad, win = self._vad(max_speech=20.0)
        raw = []
        for i in range(0, len(audio), win):
            vad.accept_waveform(audio[i:i + win])
            while not vad.empty():
                raw.append((vad.front.start, len(vad.front.samples)))
                vad.pop()
        vad.flush()
        while not vad.empty():
            raw.append((vad.front.start, len(vad.front.samples)))
            vad.pop()
        spans, cur = [], None
        for start, n in raw:
            end = start + n
            if cur is None:
                cur = [start, end]
            elif (end - cur[0]) / SR > 20:
                spans.append(cur)
                cur = [start, end]
            else:
                cur[1] = end
        if cur:
            spans.append(cur)
        pad = int(0.2 * SR)
        segs = [audio[max(0, s - pad):e + pad] for s, e in spans] or [audio]
        parts = []
        for seg in segs:
            st = self.rec.create_stream()
            st.accept_waveform(SR, seg)
            self.rec.decode_stream(st)
            parts.append(st.result.text.strip())
        return " ".join(p for p in parts if p).strip()


# ── Service ──────────────────────────────────────────────────────

class Server:
    def __init__(self):
        cfg = config()
        self.out_pref = os.environ.get("TOKKI_VOICE_OUT") or cfg.get("voice_out", "mac")
        try:
            vol = max(0, min(100, int(cfg.get("voice_volume", "75"))))
        except ValueError:
            vol = 75
        self.brain = Brain()
        self.mouth = Mouth()
        self.ears = Ears()
        self.state = "idle"            # idle / rec / busy
        self.stop_rec = threading.Event()
        self.cancel = False
        self.last_cancel = False
        self.lang = "en"
        self.board = Board(self.press, vol)

    def press(self):
        """Middle key / long press: idle → listen; listening → done talking; talking → hush."""
        if self.state == "idle":
            if not self.board.up:
                return "board not connected"
            self.state = "rec"
            spk = None
            if self.out_pref != "board" and mac_silent():
                print("[mouth] the Mac is muted: using the Tokki's speaker", flush=True)
            elif self.out_pref != "board":
                try:
                    spk = MacSpeaker(self.board)
                    print(f"[mouth] playing on {spk.name}", flush=True)
                    spk.warm_up()
                except Exception as e:  # noqa: BLE001 — no Mac output → use the board
                    print(f"[mouth] no Mac output, using the Tokki's speaker: {e}", flush=True)
            self.mouth.out = spk or self.board
            self.stop_rec.clear()
            threading.Thread(target=self.conversation, daemon=True).start()
            return "listening"
        if self.state == "rec":
            self.stop_rec.set()
            return "got it"
        self.cancel = True
        self.mouth.stop()
        self.board.tone("got")
        return "stopped"

    def conversation(self):
        """One press = one question. No follow-up listening: the owner found it
        pushy, and an always-open mic is odd for something anyone can talk to."""
        try:
            self.turn()
        finally:
            self.mouth.wait()          # closing lines switch the overlay; let them finish first
            self.board.view(HIDDEN)

    def turn(self):
        rec = {"ts": time.strftime("%Y-%m-%dT%H:%M:%S"), "out": getattr(self.mouth.out, "name", "board")}
        try:
            self.board.tone("listen")
            t = time.time()
            audio = self.ears.record(self.board, self.stop_rec, NO_SPEECH)
            rec["rec_s"] = round(time.time() - t, 1)
            rec["peak"] = round(self.ears.peak, 3)
            self.board.view(THINKING)
            self.board.tone("got")
            if audio is None:        # nothing said: end quietly, no spoken nudge
                self.board.tone("done")
                log(rec)
                return None
            self.state = "busy"
            t_end = time.time()
            text = self.ears.transcribe(audio)
            rec["stt_s"] = round(time.time() - t_end, 2)
            if not text:
                self.mouth.say(MSG[self.lang]["unclear"])
                return None
            self.lang = "en" if is_english(text) else "zh"
            print(f"you: {text}", flush=True)
            rec["q"] = text
            return self.think(text, t_end, rec)
        except FileNotFoundError:
            rec["err"] = "claude not found"
            self.mouth.say(MSG[self.lang]["no_claude"])
            return None
        except Exception as e:  # noqa: BLE001 — one bad turn mustn't kill the helper
            rec["err"] = repr(e)
            print(f"[error] {e!r}", flush=True)
            self.mouth.say(MSG[self.lang]["error"])
            self.brain.close()
            return None
        finally:
            if "q" in rec or "err" in rec:
                log(rec)
            self.state = "idle"
            self.last_cancel = self.cancel
            self.cancel = False

    def think(self, text, t_end, rec):
        with self.brain.lock:
            if not self.brain.ready():
                self.brain.spawn()
            self.mouth.first_at = None
            first, buf, said, full = None, "", 0, ""
            for d in self.brain.ask(text):
                if first is None:
                    first = time.time()
                full += d
                if self.cancel:
                    continue
                buf += d
                sents, buf = split_ready(buf, first=(said == 0))
                for s in sents:
                    s = speakable(s)
                    if s:
                        self.mouth.say(s)
                        said += 1
            tail = speakable(buf)
            if tail and not self.cancel:
                self.mouth.say(tail)
            self.brain.used_at = time.time()
        self.mouth.wait()
        rec.update({"a": full.strip(), "cancelled": self.cancel,
                    "first_text_s": round(first - t_end, 2) if first else None,
                    "first_say_s": round(self.mouth.first_at - t_end, 2) if self.mouth.first_at else None})
        print(f"claude: {full.strip()}  (spoke after {rec['first_say_s']}s)", flush=True)
        return full.strip()

    def janitor(self):
        while True:
            time.sleep(30)
            b = self.brain
            if self.state == "idle" and b.used_at and time.time() - b.used_at > IDLE_RESET:
                with b.lock:
                    with contextlib.suppress(Exception):
                        b.spawn()

    def serve(self):
        try:
            self.brain.spawn()
        except Exception as e:  # noqa: BLE001 — retried on the first question
            print(f"[brain] not ready yet ({e!r}); will retry on the first question", flush=True)
        threading.Thread(target=self.janitor, daemon=True).start()
        SOCK.parent.mkdir(parents=True, exist_ok=True)
        with contextlib.suppress(FileNotFoundError):
            SOCK.unlink()
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(str(SOCK))
        srv.listen(4)
        print(f"Tokki voice ready (answers play on: {self.out_pref})", flush=True)
        while True:
            conn, _ = srv.accept()
            threading.Thread(target=self.handle, args=(conn,), daemon=True).start()

    def handle(self, conn):
        with conn:
            cmd = conn.recv(65536).decode()
            if cmd == "press":
                reply = self.press()
            elif cmd.startswith("ask "):
                if self.state != "idle" or not self.board.up:
                    reply = "busy or board not connected"
                else:
                    self.state = "busy"
                    self.mouth.out = self.board if self.out_pref == "board" else MacSpeaker(self.board)
                    try:
                        reply = self.think(cmd[4:], time.time(), {}) or ""
                    finally:
                        self.state = "idle"
                        self.board.view(HIDDEN)
            else:
                reply = "?"
            conn.sendall(reply.encode())


def send(cmd):
    c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        c.connect(str(SOCK))
    except OSError:
        sys.exit("The Tokki voice helper isn't running.")
    with c:
        c.sendall(cmd.encode())
        return c.recv(1 << 20).decode()


if __name__ == "__main__":
    arg = sys.argv[1] if len(sys.argv) > 1 else ""
    if arg == "serve":
        missing = [p for p in (SV_MODEL, SV_TOKENS, VAD_MODEL) if not p.exists()]
        if missing:
            sys.exit(f"Voice models missing: {', '.join(map(str, missing))}. Re-run setup with --voice on.")
        Server().serve()
    elif arg == "press":
        print(send("press"))
    elif arg == "ask":
        print(send("ask " + " ".join(sys.argv[2:])))
    else:
        sys.exit(__doc__)
