#!/bin/bash
# Claude Tokki setup for macOS. The setup page (tokki/setup) builds the line
# that runs this, with the buyer's choices as flags:
#
#   /bin/bash -c "$(curl -fsSL <raw url>/tools/tokki-setup.sh)" - \
#       --style ring --clawd on --sessions on --fable on --credits on --clock off --keys on --brightness 3 --awake on \
#       --voice on --voice-out mac
#
# Run again with other flags to change settings: the helper picks them up in
# a few seconds. --uninstall removes everything this script added.
#
# What it does, all on this Mac:
#   1. checks for Claude Code's sign-in in the Keychain (it never reads it here)
#   2. puts the Tokki helper in ~/.tokki (Python venv: bleak + httpx)
#   3. writes the display settings to ~/.config/claude-usage-monitor/config
#   4. adds (or removes) Tokki's Claude Code hooks in ~/.claude/settings.json,
#      backing the file up first
#   5. starts the helper at login (LaunchAgent com.tinabuilds.tokki)
#   6. --voice on (optional): downloads the speech-to-text model (~240 MB) into
#      ~/.tokki/voice, gives the Tokki Wi-Fi over USB if it has none, and starts
#      the voice helper at login (LaunchAgent com.tinabuilds.tokki-voice)
# The helper reads the sign-in token from the Keychain and talks only to
# api.anthropic.com and to the Tokki over Bluetooth. The voice helper turns
# speech into text on this Mac, asks Claude through Claude Code (your own
# plan), and talks to the Tokki over your Wi-Fi.
#
# Testing: TOKKI_SRC=<repo dir> copies the daemon from a checkout instead of
# downloading it; TOKKI_DRY_RUN=1 skips launchctl and the Bluetooth prompt.
set -eEuo pipefail

REPO="${TOKKI_REPO:-tinabuilds/claude-tokki}"
BRANCH="${TOKKI_BRANCH:-buyer}"
HOME_DIR="$HOME/.tokki"
APP_DIR="$HOME_DIR/app"
VENV="$HOME_DIR/venv"
CONFIG_FILE="$HOME/.config/claude-usage-monitor/config"
SETTINGS="$HOME/.claude/settings.json"
LABEL="com.tinabuilds.tokki"
PLIST="$HOME/Library/LaunchAgents/$LABEL.plist"
LOG="$HOME/Library/Logs/claude-tokki.log"
VOICE_LABEL="com.tinabuilds.tokki-voice"
VOICE_PLIST="$HOME/Library/LaunchAgents/$VOICE_LABEL.plist"
VOICE_LOG="$HOME/Library/Logs/claude-tokki-voice.log"
MODELS="$HOME_DIR/voice/models"
SV_URL="https://huggingface.co/csukuangfj/sherpa-onnx-sense-voice-zh-en-ja-ko-yue-2024-07-17/resolve/main"
VAD_URL="https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/silero_vad.onnx"
DRY="${TOKKI_DRY_RUN:-}"

STYLE=ring CLAWD=on SESSIONS=on FABLE=on CREDITS=on CLOCK=off KEYS=on BRIGHTNESS=3 AWAKE=on VOICE=off VOICE_OUT=mac UNINSTALL=
say()  { printf '  %s\n' "$*"; }
step() { printf '\n\033[1m%s\033[0m\n' "$*"; }
die()  { printf '\n\033[31m%s\033[0m\n' "$*" >&2; exit 1; }
STEP="starting"
trap 'printf "\n\033[31mSetup stopped during: %s\033[0m\n  Check your internet connection and paste the same line again; it picks up where it left off.\n  Still stuck? Send us a screenshot of this window.\n" "$STEP" >&2' ERR
onoff() { case "$2" in on|off) ;; *) die "--$1 takes on or off (got '$2')";; esac; }

while [ $# -gt 0 ]; do
    case "$1" in
        --style)      STYLE="${2:-}"; case "$STYLE" in ring|bars) ;; *) die "--style takes ring or bars";; esac; shift ;;
        --clawd)      CLAWD="${2:-}"; onoff clawd "$CLAWD"; shift ;;
        --sessions)   SESSIONS="${2:-}"; onoff sessions "$SESSIONS"; shift ;;
        --fable)      FABLE="${2:-}"; onoff fable "$FABLE"; shift ;;
        --credits)    CREDITS="${2:-}"; onoff credits "$CREDITS"; shift ;;
        --clock)      CLOCK="${2:-}"; onoff clock "$CLOCK"; shift ;;
        --keys)       KEYS="${2:-}"; onoff keys "$KEYS"; shift ;;
        --awake)      AWAKE="${2:-}"; onoff awake "$AWAKE"; shift ;;
        --voice)      VOICE="${2:-}"; onoff voice "$VOICE"; shift ;;
        --voice-out)  VOICE_OUT="${2:-}"; case "$VOICE_OUT" in mac|board) ;; *) die "--voice-out takes mac or board";; esac; shift ;;
        --brightness) BRIGHTNESS="${2:-}"; case "$BRIGHTNESS" in 1|2|3|4) ;; *) die "--brightness takes 1 to 4";; esac; shift ;;
        --uninstall)  UNINSTALL=1 ;;
        -) ;;
        *) die "Unknown option: $1" ;;
    esac
    shift
done

[ "$(uname -s)" = Darwin ] || die "This setup is for macOS."

# ---- Claude Code hooks: drop every Tokki hook, then add the chosen ones ----
write_hooks() {   # $1 = python to run, $2 = sessions on|off, $3 = keys on|off
    mkdir -p "$(dirname "$SETTINGS")"
    "$1" - "$SETTINGS" "$VENV/bin/python" "$APP_DIR/daemon/tokki_hook.py" "$2" "$3" <<'PY'
import json, os, shutil, sys
path, py, hook, sessions, keys = sys.argv[1:6]
data = {}
if os.path.exists(path):
    with open(path) as f:
        text = f.read()
    data = json.loads(text) if text.strip() else {}
    backup = path + ".before-tokki"
    if not os.path.exists(backup):
        shutil.copy2(path, backup)
hooks = data.get("hooks") or {}
for event in list(hooks):            # remove our old entries, keep everyone else's
    groups = []
    for g in hooks[event]:
        g = dict(g)
        g["hooks"] = [h for h in g.get("hooks", []) if "tokki_hook.py" not in h.get("command", "")]
        if g["hooks"]:
            groups.append(g)
    if groups:
        hooks[event] = groups
    else:
        del hooks[event]
cmd = lambda mode: {"type": "command", "command": f'"{py}" "{hook}" {mode}'}
want = {}
if keys == "on":
    want.setdefault("PermissionRequest", []).append(dict(cmd("perm"), timeout=40))
    want.setdefault("Notification", []).append(cmd("notify"))
if sessions == "on":
    for ev in ("PermissionRequest", "Notification", "UserPromptSubmit", "PreToolUse",
               "PostToolUse", "Stop", "SessionEnd"):
        want.setdefault(ev, []).append(cmd("session"))
for ev, hs in want.items():
    hooks.setdefault(ev, []).append({"hooks": hs})
if hooks:
    data["hooks"] = hooks
else:
    data.pop("hooks", None)
tmp = path + ".tokki-tmp"
with open(tmp, "w") as f:
    json.dump(data, f, indent=2)
    f.write("\n")
os.replace(tmp, path)
PY
}

# LaunchAgent: $1 plist, $2 label, $3 log, then the script and its arguments
write_agent() {
    local plist="$1" label="$2" log="$3" args="" a; shift 3
    for a in "$@"; do args="$args<string>$a</string>"; done
    cat > "$plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>Label</key><string>$label</string>
    <key>ProgramArguments</key>
    <array><string>$VENV/bin/python</string>$args</array>
    <key>WorkingDirectory</key><string>$APP_DIR</string>
    <key>RunAtLoad</key><true/>
    <key>KeepAlive</key><dict><key>SuccessfulExit</key><false/></dict>
    <key>ThrottleInterval</key><integer>10</integer>
    <key>StandardOutPath</key><string>$log</string>
    <key>StandardErrorPath</key><string>$log</string>
    <key>EnvironmentVariables</key><dict>
        <key>HOME</key><string>$HOME</string>
        <key>PATH</key><string>$HOME/.local/bin:/usr/local/bin:/opt/homebrew/bin:/usr/bin:/bin</string>
    </dict>
</dict>
</plist>
EOF
}

if [ -n "$UNINSTALL" ]; then
    step "Removing Claude Tokki from this Mac"
    if [ -z "$DRY" ]; then
        launchctl unload "$PLIST" 2>/dev/null || true
        launchctl unload "$VOICE_PLIST" 2>/dev/null || true
    fi
    rm -f "$PLIST" "$VOICE_PLIST"
    if [ -f "$SETTINGS" ]; then write_hooks /usr/bin/python3 off off; say "Tokki hooks removed from Claude Code settings"; fi
    rm -rf "$HOME_DIR"
    say "Done. Forget \"Claude Tokki\" in System Settings > Bluetooth if you like."
    exit 0
fi

STEPS=5; [ "$VOICE" = on ] && STEPS=6
printf '\n\033[1mClaude Tokki setup\033[0m\n'
say "Your Claude sign-in stays on this Mac. Nothing is sent to the Tokki shop."

step "1/$STEPS  Checking Claude Code"; STEP="Checking Claude Code"
if security find-generic-password -s "Claude Code-credentials" >/dev/null 2>&1; then
    say "Found Claude Code's sign-in in your Keychain."
else
    say "Claude Code's sign-in wasn't found. Setup will finish, but the Tokki"
    say "shows numbers only after you run 'claude' once and sign in."
fi

step "2/$STEPS  Installing the Tokki helper (about a minute the first time)"; STEP="Installing the Tokki helper"
mkdir -p "$HOME_DIR"
if [ -n "${TOKKI_SRC:-}" ]; then
    rm -rf "$APP_DIR"; mkdir -p "$APP_DIR"
    cp -R "$TOKKI_SRC/daemon" "$APP_DIR/daemon"
    rm -rf "$APP_DIR/daemon/.venv" "$APP_DIR/daemon/tests"
else
    tmp="$(mktemp -d)"
    curl -fsSL "https://github.com/$REPO/archive/refs/heads/$BRANCH.tar.gz" | tar -xz -C "$tmp"
    rm -rf "$APP_DIR"; mkdir -p "$APP_DIR"
    mv "$tmp"/*/daemon "$APP_DIR/daemon"
    rm -rf "$tmp"
fi
VOICE_PKGS=""
[ "$VOICE" = on ] && VOICE_PKGS="numpy sounddevice sherpa-onnx pyserial"
# Python 3.10+: use one that's already here, or fetch a private copy with uv
# (into ~/.tokki only; nothing system-wide).
PY=""
for c in python3.13 python3.12 python3.11 python3.10 /opt/homebrew/bin/python3 /usr/local/bin/python3 python3; do
    p="$(command -v "$c" 2>/dev/null || true)"
    [ -n "$p" ] && "$p" -c 'import sys; sys.exit(sys.version_info < (3, 10))' 2>/dev/null && { PY="$p"; break; }
done
if [ -n "$PY" ]; then
    [ -x "$VENV/bin/python" ] || "$PY" -m venv "$VENV"
    "$VENV/bin/python" -m pip install --quiet --disable-pip-version-check "bleak>=0.22" "httpx>=0.27" $VOICE_PKGS
else
    say "Fetching a private Python for the helper..."
    if [ ! -x "$HOME_DIR/uv" ]; then
        curl -LsSf https://astral.sh/uv/install.sh | env UV_INSTALL_DIR="$HOME_DIR" UV_NO_MODIFY_PATH=1 sh >/dev/null
    fi
    [ -x "$VENV/bin/python" ] || UV_PYTHON_INSTALL_DIR="$HOME_DIR/python" "$HOME_DIR/uv" venv --quiet --python 3.12 "$VENV"
    VIRTUAL_ENV="$VENV" "$HOME_DIR/uv" pip install --quiet "bleak>=0.22" "httpx>=0.27" $VOICE_PKGS
fi
say "Helper ready in ~/.tokki"

step "3/$STEPS  Saving your display settings"; STEP="Saving your display settings"
mkdir -p "$(dirname "$CONFIG_FILE")"
touch "$CONFIG_FILE"
for kv in "style=$STYLE" "clawd=$CLAWD" "sessions=$SESSIONS" "fable=$FABLE" "credits=$CREDITS" "clock=$( [ "$CLOCK" = on ] && echo auto || echo off )" "brightness=$BRIGHTNESS" "awake=$AWAKE" "voice=$VOICE" "voice_out=$VOICE_OUT"; do
    k="${kv%%=*}"; v="${kv#*=}"
    grep -vE "^[[:space:]]*$k[[:space:]]*=" "$CONFIG_FILE" > "$CONFIG_FILE.tmp" || true
    echo "$k = $v" >> "$CONFIG_FILE.tmp"
    mv "$CONFIG_FILE.tmp" "$CONFIG_FILE"
done
say "Style: $STYLE | Clawd: $CLAWD | Sessions: $SESSIONS | Fable: $FABLE | Credits: $CREDITS | Clock: $CLOCK | Brightness: $BRIGHTNESS/4 | Awake when plugged in: $AWAKE | Voice: $VOICE"

step "4/$STEPS  Connecting Claude Code to the Tokki"; STEP="Connecting Claude Code to the Tokki"
write_hooks "$VENV/bin/python" "$SESSIONS" "$KEYS"
[ "$KEYS" = on ]     && say "Y / N keys answer Claude Code's permission prompts" || say "Y / N keys: off"
[ "$SESSIONS" = on ] && say "Sessions page gets your live Claude Code sessions" || say "Sessions page: off"
[ -f "$SETTINGS.before-tokki" ] && say "(Your earlier Claude Code settings are saved as ~/.claude/settings.json.before-tokki)"

step "5/$STEPS  Starting the helper"; STEP="Starting the helper"
mkdir -p "$(dirname "$PLIST")" "$(dirname "$LOG")"
write_agent "$PLIST" "$LABEL" "$LOG" "$APP_DIR/daemon/claude_usage_daemon.py"
if [ -z "$DRY" ]; then
    if ! launchctl list 2>/dev/null | grep -q "$LABEL"; then
        # macOS asks for Bluetooth access only for a foreground app: run the
        # helper here for a few seconds so the prompt shows up for Terminal.
        say "If macOS asks to let Terminal use Bluetooth, click Allow."
        "$VENV/bin/python" "$APP_DIR/daemon/claude_usage_daemon.py" >/dev/null 2>&1 &
        pid=$!; sleep 12; kill "$pid" 2>/dev/null || true
    fi
    launchctl unload "$PLIST" 2>/dev/null || true
    launchctl load -w "$PLIST"
fi
say "Running. It starts by itself when you log in."

if [ "$VOICE" = on ]; then
    step "6/6  Setting up voice"; STEP="Setting up voice"
    mkdir -p "$MODELS"
    fetch() {   # $1 url, $2 file: resumable, and skipped when already there
        [ -s "$MODELS/$2" ] && return 0
        curl -fL --retry 3 -C - --progress-bar -o "$MODELS/$2.part" "$1"
        mv "$MODELS/$2.part" "$MODELS/$2"
    }
    if [ ! -s "$MODELS/model.int8.onnx" ]; then say "Downloading the speech-to-text model (about 240 MB, once)..."; fi
    fetch "$SV_URL/model.int8.onnx" model.int8.onnx
    fetch "$SV_URL/tokens.txt" tokens.txt
    fetch "$VAD_URL" silero_vad.onnx
    say "Speech-to-text runs on this Mac; your voice isn't uploaded anywhere."

    STEP="Giving the Tokki Wi-Fi"
    if [ -n "$DRY" ]; then found=skip; else
    say "Looking for the Tokki on USB (it restarts for a moment)..."
    found="$("$VENV/bin/python" "$APP_DIR/daemon/tokki_wifi.py" status 2>/dev/null || echo none)"
    fi
    port="${found%% *}"
    if [ "$found" = skip ]; then
        say "(dry run: Wi-Fi step skipped)"
    elif [ "$found" = none ] || [ -z "$port" ]; then
        say "The Tokki isn't plugged into this Mac with a USB cable, so it can't get Wi-Fi yet."
        say "Plug it in with a data USB-C cable and paste the same line again. (Skip this if it's already on Wi-Fi.)"
    elif [ "${found#* }" = connected ]; then
        say "The Tokki is already on Wi-Fi."
    else
        say "Voice talks to the Tokki over Wi-Fi. Use a 2.4 GHz network (most home routers have one)."
        say "The password goes straight to the Tokki over USB; it isn't saved on this Mac."
        for try in 1 2 3; do
            printf '  Wi-Fi name: ' > /dev/tty; IFS= read -r ssid < /dev/tty
            printf '  Wi-Fi password: ' > /dev/tty; IFS= read -rs pass < /dev/tty; printf '\n' > /dev/tty
            say "Joining $ssid..."
            res="$(TOKKI_SSID="$ssid" TOKKI_PASS="$pass" "$VENV/bin/python" "$APP_DIR/daemon/tokki_wifi.py" join "$port" 2>/dev/null || true)"
            if [ "$res" = joined ]; then
                say "The Tokki is on Wi-Fi."; break
            fi
            if [ "$res" = replug ]; then
                say "The Tokki saved your Wi-Fi but needs a restart: unplug it, plug it back in,"
                say "and it joins by itself. (Paste the same line again later to check.)"; break
            fi
            say "It didn't join. Check the password, and that it's a 2.4 GHz network (not 5 GHz)."
            [ "$try" = 3 ] && say "Paste the same line again to retry later; everything else is set up."
        done
        unset pass
    fi

    STEP="Starting the voice helper"
    write_agent "$VOICE_PLIST" "$VOICE_LABEL" "$VOICE_LOG" "$APP_DIR/daemon/tokki_voice.py" serve
    if [ -z "$DRY" ]; then
        launchctl unload "$VOICE_PLIST" 2>/dev/null || true
        launchctl load -w "$VOICE_PLIST"
    fi
    [ "$VOICE_OUT" = mac ] && say "Answers play on this Mac's sound output (or the speaker it's connected to)." \
                           || say "Answers play on the Tokki's own speaker."
    say "Press the Tokki's middle key (or hold the screen), ask, and pause: it answers out loud."
    say "If macOS asks to let Python find devices on your local network, click Allow."
else
    if [ -f "$VOICE_PLIST" ]; then
        [ -z "$DRY" ] && launchctl unload "$VOICE_PLIST" 2>/dev/null || true
        rm -f "$VOICE_PLIST"
        rm -rf "$HOME_DIR/voice"
        say "Voice turned off (model removed)."
    fi
fi

printf '\n\033[32mAll set.\033[0m\n'
say "Last step, once: System Settings > Bluetooth > click Connect next to \"Claude Tokki\"."
say "Numbers show up within a minute. Changed your mind? Re-run with new options."
