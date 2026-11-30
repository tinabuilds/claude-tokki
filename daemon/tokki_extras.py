"""Claude Tokki extras for the macOS daemon: permission cards, the sessions page,
and clearing "Claude is waiting" cards. Pure file work, no Bluetooth here —
claude_usage_daemon.py sends what these build. Payload kinds: firmware/src/tokki.h.

Inputs:
  ~/.config/claude-usage-monitor/perm-<id>.json   written by tokki_hook.py perm
  ~/.config/claude-lamp/sessions/<session id>      "state ts transcript" from claude_lamp.py hook
"""
from __future__ import annotations

import json
import os
import queue
import threading
import time
import urllib.request
import unicodedata
from pathlib import Path

MON_DIR = Path.home() / ".config" / "claude-usage-monitor"
LAMP_DIR = Path.home() / ".config" / "claude-lamp" / "sessions"
LINK_FILE = MON_DIR / "link"

BUSY_STALE = 10 * 60        # same as claude_lamp.py: a busy session with no event since is not running
WAIT_STALE = 60 * 60
SHOW_FOR = 3 * 3600         # sessions with any event this recent are listed
TAIL_BYTES = 256 * 1024


def ascii_text(text: str, limit: int) -> str:
    text = unicodedata.normalize("NFKD", text).encode("ascii", "ignore").decode()
    text = " ".join(text.split())
    return text if len(text) <= limit else text[: limit - 3].rstrip() + "..."


# ---------- permission cards ----------

def _pid_alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def pending_perms(mon_dir: Path = MON_DIR) -> list[dict]:
    """Open requests, oldest first. A request whose hook process died
    (the user answered on the Mac and Claude Code killed it) is dropped."""
    out = []
    for f in mon_dir.glob("perm-*.json"):
        try:
            req = json.loads(f.read_text())
        except (OSError, ValueError):
            continue
        pid = int(req.get("pid") or 0)
        if pid and not _pid_alive(pid):
            f.unlink(missing_ok=True)
            continue
        if time.time() - float(req.get("ts") or 0) > 60:
            f.unlink(missing_ok=True)      # hooks give up at 30 s
            continue
        # Answered on the Mac: the session moved past "waiting" (claude_lamp hook,
        # PostToolUse after an allow, Stop / a new prompt after a deny). Withdraw
        # the card; the hook sees its file gone and ends without a decision.
        ls = lamp_state(str(req.get("s") or "")) if req.get("s") else None
        if ls and ls[0] != "wait" and ls[1] > float(req.get("ts") or 0) + 1:
            f.unlink(missing_ok=True)
            continue
        out.append(req)
    out.sort(key=lambda r: r.get("ts", 0))
    return out


def perm_payload(req: dict, beep: bool, limit: int) -> dict:
    p = {
        "k": "p",
        "id": str(req["id"])[:10],
        "t": ascii_text(str(req.get("t", "")), 30),
        "w": ascii_text(str(req.get("w", "")), 30),
        "d": "",
    }
    if req.get("cf"):
        p["cf"] = 1
    if beep:
        p["b"] = 1
    room = limit - len(json.dumps(p, separators=(",", ":")).encode()) - 4
    p["d"] = ascii_text(str(req.get("d", "")), max(8, min(190, room)))
    while len(json.dumps(p, separators=(",", ":")).encode()) > limit and len(p["d"]) > 8:
        p["d"] = p["d"][:-12].rstrip() + "..."
    return p


def write_answer(rid: str, yes: bool, mon_dir: Path = MON_DIR) -> bool:
    """Board answered a card. Only an open request gets an answer file."""
    rid = "".join(c for c in rid if c.isalnum())
    if not rid or not (mon_dir / f"perm-{rid}.json").exists():
        return False
    tmp = mon_dir / f"answer-{rid}.tmp"
    tmp.write_text("y" if yes else "n")
    tmp.replace(mon_dir / f"answer-{rid}")
    return True


# ---------- sessions page ----------

def _lamp_sessions(lamp_dir: Path = LAMP_DIR) -> list[tuple[str, str, float, str]]:
    out = []
    for f in lamp_dir.glob("*"):
        if f.name.endswith(".tmp"):
            continue
        try:
            state, ts, *rest = f.read_text().split(" ", 2)
            out.append((f.name, state, float(ts), rest[0].strip() if rest else ""))
        except (OSError, ValueError):
            continue
    return out


def lamp_state(session_id: str, lamp_dir: Path = LAMP_DIR) -> tuple[str, float] | None:
    try:
        state, ts, *_ = (lamp_dir / session_id).read_text().split(" ", 2)
        return state, float(ts)
    except (OSError, ValueError):
        return None


_tail_cache: dict[str, tuple[tuple[float, int], tuple[str, int, str, str]]] = {}


def transcript_info(path: str) -> tuple[str, int, str, str]:
    """(cwd, context tokens, model, session title) from the end of a transcript."""
    try:
        st = os.stat(path)
    except OSError:
        return "", 0, "", ""
    key = (st.st_mtime, st.st_size)
    hit = _tail_cache.get(path)
    if hit and hit[0] == key:
        return hit[1]
    cwd, tokens, model, title = "", 0, "", ""
    with open(path, "rb") as f:
        f.seek(max(0, st.st_size - TAIL_BYTES))
        lines = f.read().splitlines()
    if st.st_size > TAIL_BYTES:
        lines = lines[1:]
    for line in reversed(lines):
        try:
            rec = json.loads(line)
        except ValueError:
            continue
        if not cwd and rec.get("cwd"):
            cwd = rec["cwd"]
        if not title and rec.get("type") == "custom-title":
            title = str(rec.get("customTitle", ""))
        if not title and rec.get("type") == "last-prompt":
            title = "prompt:" + str(rec.get("lastPrompt", ""))[:200]
        msg = rec.get("message")
        if not tokens and rec.get("type") == "assistant" and isinstance(msg, dict) and msg.get("usage"):
            u = msg["usage"]
            tokens = (u.get("input_tokens", 0) + u.get("cache_read_input_tokens", 0)
                      + u.get("cache_creation_input_tokens", 0) + u.get("output_tokens", 0))
            model = str(msg.get("model", ""))
        if cwd and tokens and title and not title.startswith("prompt:"):
            break
    _tail_cache[path] = (key, (cwd, tokens, model, title))
    return cwd, tokens, model, title


# ---------- English labels for session titles ----------
# The board font is ASCII only and most titles are Chinese, so a local model
# (Ollama, free, on this Mac) turns each title into a 2-3 word English label
# once; cached on disk. Runs in a worker thread so the BLE loop never waits.
LABEL_CACHE = MON_DIR / "session-labels.json"
OLLAMA_URL = "http://127.0.0.1:11434/api/generate"
OLLAMA_MODEL = "qwen3.5:9b"
_labels: dict[str, str] | None = None
_label_q: "queue.Queue[str]" = queue.Queue()
_label_pending: set[str] = set()
_label_lock = threading.Lock()


def _load_labels() -> dict[str, str]:
    global _labels
    if _labels is None:
        try:
            _labels = json.loads(LABEL_CACHE.read_text())
        except (OSError, ValueError):
            _labels = {}
    return _labels


def _translate(text: str) -> str:
    prompt = ("Give a short English label (2 to 4 words, title case, ASCII only, no quotes, "
              "no punctuation at the end) for this coding-session topic. Reply with the label only.\n\n"
              + text)
    body = json.dumps({"model": OLLAMA_MODEL, "prompt": prompt, "stream": False,
                       "think": False, "options": {"temperature": 0}}).encode()
    req = urllib.request.Request(OLLAMA_URL, data=body, headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=60) as r:
        out = json.loads(r.read()).get("response", "")
    out = ascii_text(out.strip().splitlines()[0] if out.strip() else "", 26).strip(" .\"'")
    return out if len(out) >= 3 else ""


def _label_worker() -> None:
    while True:
        text = _label_q.get()
        try:
            label = _translate(text)
        except Exception:
            label = ""
        with _label_lock:
            labels = _load_labels()
            labels[text] = label
            _label_pending.discard(text)
            try:
                MON_DIR.mkdir(parents=True, exist_ok=True)
                tmp = LABEL_CACHE.with_suffix(".tmp")
                tmp.write_text(json.dumps(labels, ensure_ascii=False))
                tmp.replace(LABEL_CACHE)
            except OSError:
                pass


_worker_started = False


def session_label(title: str) -> str:
    """English label for a session title or prompt; "" until the model has answered."""
    global _worker_started
    title = title.removeprefix("prompt:").strip()
    if not title:
        return ""
    plain = ascii_text(title, 26)
    if plain == " ".join(title.split())[:26] and len(plain) >= 3:
        return plain                      # already ASCII
    with _label_lock:
        labels = _load_labels()
        if title in labels:
            return labels[title]
        if title not in _label_pending:
            _label_pending.add(title)
            _label_q.put(title)
            if not _worker_started:
                threading.Thread(target=_label_worker, daemon=True).start()
                _worker_started = True
    return ""


def context_window_k(model: str, tokens: int) -> int:
    if "opus" in model or "fable" in model or "[1m]" in model or tokens > 210_000:
        return 1000
    return 200


def folder_name(cwd: str) -> str:
    p = Path(cwd)
    for part in [p, *p.parents]:
        name = ascii_text(part.name, 26)
        if sum(c.isalpha() for c in name) >= 3:   # "05-" from "05-项目" doesn't count
            return name
    return "session"


def sessions_payload(now: float | None = None, lamp_dir: Path = LAMP_DIR) -> dict:
    now = now or time.time()
    rows = []
    for sid, state, ts, transcript in _lamp_sessions(lamp_dir):
        age = now - ts
        if age > SHOW_FOR:
            continue
        if state == "wait" and age < WAIT_STALE:
            code = 2
        elif state == "busy" and age < BUSY_STALE:
            code = 1
        else:
            code = 0
        cwd, tokens, model, title = transcript_info(transcript) if transcript else ("", 0, "", "")
        rows.append((code, ts, [folder_name(cwd) if cwd else "session", code,
                                round(tokens / 1000), context_window_k(model, tokens)], title))
    # waiting first, then running, then most recent
    rows.sort(key=lambda r: (-(r[0] == 2), -(r[0] == 1), -r[1]))
    rows = rows[:4]
    # Name = the session's title (or last prompt) as an English label; the
    # folder name until the label is ready.
    for r in rows:
        label = session_label(r[3])
        if label:
            r[2][0] = label
    return {"k": "ss", "r": [r[2] for r in rows]}


def touch_link(up: bool) -> None:
    try:
        if up:
            MON_DIR.mkdir(parents=True, exist_ok=True)
            LINK_FILE.touch()
        else:
            LINK_FILE.unlink(missing_ok=True)
    except OSError:
        pass
