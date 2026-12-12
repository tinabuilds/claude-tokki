#!/bin/bash
# Claude Tokki setup for macOS. The setup page (tokki/setup) builds the line
# that runs this, with the buyer's choices as flags:
#
#   /bin/bash -c "$(curl -fsSL <raw url>/tools/tokki-setup.sh)" - \
#       --style ring --clawd on --sessions on --fable on --credits on --clock off --keys on --brightness 3 --awake on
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
# The helper reads the sign-in token from the Keychain and talks only to
# api.anthropic.com and to the Tokki over Bluetooth.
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
DRY="${TOKKI_DRY_RUN:-}"

STYLE=ring CLAWD=on SESSIONS=on FABLE=on CREDITS=on CLOCK=off KEYS=on BRIGHTNESS=3 AWAKE=on UNINSTALL=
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

if [ -n "$UNINSTALL" ]; then
    step "Removing Claude Tokki from this Mac"
    if [ -z "$DRY" ]; then
        launchctl unload "$PLIST" 2>/dev/null || true
    fi
    rm -f "$PLIST"
    if [ -f "$SETTINGS" ]; then write_hooks /usr/bin/python3 off off; say "Tokki hooks removed from Claude Code settings"; fi
    rm -rf "$HOME_DIR"
    say "Done. Forget \"Claude Tokki\" in System Settings > Bluetooth if you like."
    exit 0
fi

printf '\n\033[1mClaude Tokki setup\033[0m\n'
say "Your Claude sign-in stays on this Mac. Nothing is sent to the Tokki shop."

step "1/5  Checking Claude Code"; STEP="Checking Claude Code"
if security find-generic-password -s "Claude Code-credentials" >/dev/null 2>&1; then
    say "Found Claude Code's sign-in in your Keychain."
else
    say "Claude Code's sign-in wasn't found. Setup will finish, but the Tokki"
    say "shows numbers only after you run 'claude' once and sign in."
fi

step "2/5  Installing the Tokki helper (about a minute the first time)"; STEP="Installing the Tokki helper"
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
# Python 3.10+: use one that's already here, or fetch a private copy with uv
# (into ~/.tokki only; nothing system-wide).
PY=""
for c in python3.13 python3.12 python3.11 python3.10 /opt/homebrew/bin/python3 /usr/local/bin/python3 python3; do
    p="$(command -v "$c" 2>/dev/null || true)"
    [ -n "$p" ] && "$p" -c 'import sys; sys.exit(sys.version_info < (3, 10))' 2>/dev/null && { PY="$p"; break; }
done
if [ -n "$PY" ]; then
    [ -x "$VENV/bin/python" ] || "$PY" -m venv "$VENV"
    "$VENV/bin/python" -m pip install --quiet --disable-pip-version-check "bleak>=0.22" "httpx>=0.27"
else
    say "Fetching a private Python for the helper..."
    if [ ! -x "$HOME_DIR/uv" ]; then
        curl -LsSf https://astral.sh/uv/install.sh | env UV_INSTALL_DIR="$HOME_DIR" UV_NO_MODIFY_PATH=1 sh >/dev/null
    fi
    [ -x "$VENV/bin/python" ] || UV_PYTHON_INSTALL_DIR="$HOME_DIR/python" "$HOME_DIR/uv" venv --quiet --python 3.12 "$VENV"
    VIRTUAL_ENV="$VENV" "$HOME_DIR/uv" pip install --quiet "bleak>=0.22" "httpx>=0.27"
fi
say "Helper ready in ~/.tokki"

step "3/5  Saving your display settings"; STEP="Saving your display settings"
mkdir -p "$(dirname "$CONFIG_FILE")"
touch "$CONFIG_FILE"
for kv in "style=$STYLE" "clawd=$CLAWD" "sessions=$SESSIONS" "fable=$FABLE" "credits=$CREDITS" "clock=$( [ "$CLOCK" = on ] && echo auto || echo off )" "brightness=$BRIGHTNESS" "awake=$AWAKE"; do
    k="${kv%%=*}"; v="${kv#*=}"
    grep -vE "^[[:space:]]*$k[[:space:]]*=" "$CONFIG_FILE" > "$CONFIG_FILE.tmp" || true
    echo "$k = $v" >> "$CONFIG_FILE.tmp"
    mv "$CONFIG_FILE.tmp" "$CONFIG_FILE"
done
say "Style: $STYLE | Clawd: $CLAWD | Sessions: $SESSIONS | Fable: $FABLE | Credits: $CREDITS | Clock: $CLOCK | Brightness: $BRIGHTNESS/4 | Awake when plugged in: $AWAKE"

step "4/5  Connecting Claude Code to the Tokki"; STEP="Connecting Claude Code to the Tokki"
write_hooks "$VENV/bin/python" "$SESSIONS" "$KEYS"
[ "$KEYS" = on ]     && say "Y / N keys answer Claude Code's permission prompts" || say "Y / N keys: off"
[ "$SESSIONS" = on ] && say "Sessions page gets your live Claude Code sessions" || say "Sessions page: off"
[ -f "$SETTINGS.before-tokki" ] && say "(Your earlier Claude Code settings are saved as ~/.claude/settings.json.before-tokki)"

step "5/5  Starting the helper"; STEP="Starting the helper"
mkdir -p "$(dirname "$PLIST")" "$(dirname "$LOG")"
cat > "$PLIST" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>Label</key><string>$LABEL</string>
    <key>ProgramArguments</key>
    <array><string>$VENV/bin/python</string><string>$APP_DIR/daemon/claude_usage_daemon.py</string></array>
    <key>WorkingDirectory</key><string>$APP_DIR</string>
    <key>RunAtLoad</key><true/>
    <key>KeepAlive</key><dict><key>SuccessfulExit</key><false/></dict>
    <key>ThrottleInterval</key><integer>10</integer>
    <key>StandardOutPath</key><string>$LOG</string>
    <key>StandardErrorPath</key><string>$LOG</string>
    <key>EnvironmentVariables</key><dict>
        <key>HOME</key><string>$HOME</string>
        <key>PATH</key><string>$HOME/.local/bin:/usr/local/bin:/opt/homebrew/bin:/usr/bin:/bin</string>
    </dict>
</dict>
</plist>
EOF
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

printf '\n\033[32mAll set.\033[0m\n'
say "Last step, once: System Settings > Bluetooth > click Connect next to \"Claude Tokki\"."
say "Numbers show up within a minute. Changed your mind? Re-run with new options."
