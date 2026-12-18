#!/usr/bin/env python3
"""Claude Usage Tracker Daemon (BLE) — macOS port of claude-usage-daemon.sh.

Polls Claude API rate-limit headers and writes a JSON payload to the
ESP32 "Clawdmeter" peripheral over a custom GATT service. Uses
bleak (CoreBluetooth backend on macOS).
"""

import asyncio
import calendar
import datetime
import getpass
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time
import unicodedata
from pathlib import Path

import httpx
from bleak import BleakClient
from bleak.exc import BleakError

try:                                   # run as a script (launchd)
    import tokki_extras as tx
except ImportError:                    # imported as daemon.claude_usage_daemon (tests)
    from daemon import tokki_extras as tx

DEVICE_NAME = "Claude Tokki"
SERVICE_UUID = "4c41555a-4465-7669-6365-000000000001"
RX_CHAR_UUID = "4c41555a-4465-7669-6365-000000000002"
TX_CHAR_UUID = "4c41555a-4465-7669-6365-000000000003"
REQ_CHAR_UUID = "4c41555a-4465-7669-6365-000000000004"

POLL_INTERVAL = 60
TICK = 0.5              # permission cards must reach the board within a second
SESSIONS_EVERY = 5      # sessions page refresh check
SESSIONS_RESEND = 60    # resend even when unchanged (board may have rebooted)
CONNECT_TIMEOUT = 20.0

# macOS: token lives in Keychain (service "Claude Code-credentials").
# Linux: token lives in ~/.claude/.credentials.json.
KEYCHAIN_SERVICE = "Claude Code-credentials"
DEFAULT_CONFIG_DIR = Path.home() / ".claude"
SAVED_ADDR_FILE = Path.home() / ".config" / "claude-usage-monitor" / "ble-address"
CONFIG_FILE = Path.home() / ".config" / "claude-usage-monitor" / "config"
# Written by Claude Code hooks: `attention` holds {"m", "s"} (message, session
# id) when a session needs the user, and `clear-<session id>` is touched when
# that session moves on.
ATTENTION_DIR = Path.home() / ".config" / "claude-usage-monitor"
ATTENTION_FLAG = ATTENTION_DIR / "attention"
ATTENTION_MAX_AGE = 60
DEFAULT_MAX_WRITE = 180

API_URL = "https://api.anthropic.com/v1/messages"
API_HEADERS_TEMPLATE = {
    "anthropic-version": "2023-06-01",
    "anthropic-beta": "oauth-2025-04-20",
    "Content-Type": "application/json",
    "User-Agent": "claude-code/2.1.5",
}
API_BODY = {
    "model": "claude-haiku-4-5-20251001",
    "max_tokens": 1,
    "messages": [{"role": "user", "content": "hi"}],
}


# On a 401 the daemon asks Claude Code to renew its own token by running one tiny
# CLI prompt (the CLI refreshes an expired access token before calling the API).
# The daemon still never talks to the OAuth endpoint itself. Cooldown keeps a
# genuinely dead login from spawning the CLI every poll.
CLI_NUDGE_COOLDOWN = 30 * 60
CLI_NUDGE_TIMEOUT = 120.0
CLI_NUDGE_ARGS = (
    "-p", "ok", "--model", "haiku",
    "--no-session-persistence",
    # Run from a dir with no .claude/ so no user hooks fire (the attention hook
    # would otherwise flash the device) and no MCP servers start.
    "--setting-sources", "project", "--strict-mcp-config",
)
_last_cli_nudge: dict[Path, float] = {}


class TokenExpired(Exception):
    """Raised by poll_api on a 401/403 — the access token is dead. The daemon never
    calls the OAuth endpoint itself; poll_active nudges the Claude Code CLI to renew
    it (see nudge_cli_renewal), and if that fails signals "No data" to the device."""


def log(msg: str) -> None:
    print(f"[{time.strftime('%H:%M:%S')}] {msg}", flush=True)


def _extract_access_token(blob: str) -> str | None:
    """Pull the accessToken out of a credentials blob.

    Claude Code stores credentials as a JSON object; the blob may also be
    nested ({"claudeAiOauth": {"accessToken": "..."}}). Fall back to a
    regex match so unexpected shapes still work, and finally treat the
    blob as a raw token if nothing else matches.
    """
    blob = blob.strip()
    if not blob:
        return None
    try:
        data = json.loads(blob)
    except json.JSONDecodeError:
        data = None
    if isinstance(data, dict):
        # direct: {"accessToken": "..."}
        tok = data.get("accessToken")
        if isinstance(tok, str) and tok.strip():
            return tok
        # nested: {"claudeAiOauth": {"accessToken": "..."}}
        for v in data.values():
            if isinstance(v, dict):
                tok = v.get("accessToken")
                if isinstance(tok, str) and tok.strip():
                    return tok
    m = re.search(r'"accessToken"\s*:\s*"([^"]+)"', blob)
    if m:
        return m.group(1)
    # Raw token (no JSON wrapper) — must look plausible (sk-ant-... etc.)
    if re.fullmatch(r"[A-Za-z0-9_\-.~+/=]{20,}", blob):
        return blob
    return None


def _decode_keychain_blob(raw: str) -> str:
    """Transparently decode a hex-dumped Keychain secret back to text.

    ``security … -w`` prints the password as a continuous hex string whenever
    the stored bytes aren't cleanly printable (e.g. an embedded newline). A
    normal credentials blob is JSON, which is never valid hex (it contains
    '{', '"', …), so all-hex detection is unambiguous and safe.
    """
    s = raw.strip()
    if s and len(s) % 2 == 0 and re.fullmatch(r"[0-9a-fA-F]+", s):
        try:
            return bytes.fromhex(s).decode("utf-8")
        except (ValueError, UnicodeDecodeError):
            return raw
    return raw


def _read_token_keychain() -> str | None:
    """Read the OAuth access token from the macOS Keychain, or None.

    ``security … -w`` may hex-dump the stored secret (see _decode_keychain_blob),
    so decode before extracting the access token.
    """
    try:
        out = subprocess.run(
            [
                "security",
                "find-generic-password",
                "-s",
                KEYCHAIN_SERVICE,
                "-a",
                getpass.getuser(),
                "-w",
            ],
            check=True,
            capture_output=True,
            text=True,
            timeout=10,
        )
    except subprocess.CalledProcessError as e:
        log(f"Keychain read failed (rc={e.returncode}): {e.stderr.strip()}")
        return None
    except (FileNotFoundError, subprocess.TimeoutExpired) as e:
        log(f"Keychain access error: {e}")
        return None
    return _extract_access_token(_decode_keychain_blob(out.stdout))


def read_config_dirs() -> list[Path]:
    """Claude config dirs to poll, from the `config_dirs` option (comma list).

    Defaults to [~/.claude] so existing single-plan setups are unchanged. ~ is
    expanded. Mirrors the Linux bash daemon's read_config_dirs.
    """
    raw = ""
    try:
        if CONFIG_FILE.exists():
            for line in CONFIG_FILE.read_text().splitlines():
                line = line.split("#", 1)[0].strip()
                if "=" not in line:
                    continue
                key, val = line.split("=", 1)
                if key.strip().lower() == "config_dirs":
                    raw = val.strip()
    except OSError:
        pass
    if not raw:
        return [DEFAULT_CONFIG_DIR]
    dirs = [Path(p.strip()).expanduser() for p in raw.split(",") if p.strip()]
    return dirs or [DEFAULT_CONFIG_DIR]


def read_token_for(config_dir: Path) -> str | None:
    """Read the OAuth token for one config dir.

    Linux: each dir keeps its own ``<dir>/.credentials.json``. macOS: the default
    install stores the token in Keychain with no file, so for the default dir we
    fall back to Keychain when no file is present — preserving existing
    single-plan macOS behavior. Additional macOS dirs are read from their files;
    a work plan whose token lives only in the single Keychain entry can't be told
    apart there (documented follow-up).
    """
    cred = config_dir / ".credentials.json"
    try:
        if cred.exists():
            return _extract_access_token(cred.read_text())
    except OSError as e:
        log(f"Error reading credentials in {config_dir}: {e}")
    if sys.platform == "darwin" and config_dir == DEFAULT_CONFIG_DIR:
        return _read_token_keychain()
    return None


def load_cached_address() -> str | None:
    if not SAVED_ADDR_FILE.exists():
        return None
    addr = SAVED_ADDR_FILE.read_text().strip()
    # Accept both Linux MAC (AA:BB:CC:DD:EE:FF) and macOS CoreBluetooth UUID
    # (E621E1F8-C36C-495A-93FC-0C247A3E6E5F).
    if re.fullmatch(r"(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}", addr) or re.fullmatch(
        r"[0-9A-Fa-f]{8}-(?:[0-9A-Fa-f]{4}-){3}[0-9A-Fa-f]{12}", addr
    ):
        return addr
    log("Cached address malformed, discarding")
    SAVED_ADDR_FILE.unlink(missing_ok=True)
    return None


# --- macOS: recover a device the OS already holds as an HID keyboard --------
#
# The firmware advertises as a BLE HID keyboard so its buttons type into the
# Mac. macOS auto-connects to that HID, and CoreBluetooth then EXCLUDES the
# peripheral from BleakScanner.discover() results (already-connected devices
# never appear in scans). bleak's connect-by-address path also scans
# internally, so a cached address can't help either. The documented escape
# hatch is retrieveConnectedPeripheralsWithServices_, which returns
# peripherals the system is already connected to. We wrap the result in a
# BLEDevice carrying the live (peripheral, manager) details so BleakClient
# connects to it directly without scanning. CoreBluetooth shares the single
# physical link, so this rides the existing HID connection — the keyboard
# keeps working.
_cb_manager = None  # reused CentralManagerDelegate (CoreBluetooth)


async def _get_cb_manager():
    """Lazily create and ready a shared CoreBluetooth central manager."""
    global _cb_manager
    if _cb_manager is None:
        from bleak.backends.corebluetooth.CentralManagerDelegate import (
            CentralManagerDelegate,
        )

        mgr = CentralManagerDelegate()
        await mgr.wait_until_ready()  # raises if Bluetooth is unauthorized/off
        _cb_manager = mgr
    return _cb_manager


async def retrieve_connected_macos(skip_addr: str | None = None):
    """Return a BLEDevice for a system-connected 'Clawdmeter', or None.

    Two-step lookup, strongest signal first:

    1. Peripherals connected under our CUSTOM service UUID. Membership in
       that service is unambiguous (no other device exposes it), so we accept
       by service alone — the peripheral's name can be None on macOS.
    2. Fall back to the generic HID service 0x1812, but ONLY trust a
       peripheral whose name matches DEVICE_NAME. 0x1812 also matches
       unrelated keyboards/mice, so picking blindly here could grab the
       wrong device.

    ``skip_addr`` skips a peripheral whose UUID just failed to connect, so a
    stale CoreBluetooth handle can't trap us into never trying a fresh scan.
    """
    from CoreBluetooth import CBUUID
    from bleak.backends.device import BLEDevice

    try:
        manager = await _get_cb_manager()
    except Exception as e:  # BleakBluetoothNotAvailableError etc.
        log(f"CoreBluetooth unavailable: {e}")
        return None

    cm = manager.central_manager

    def _wrap(p):
        addr = p.identifier().UUIDString()
        log(f"Found system-connected peripheral: {p.name()!r} [{addr}]")
        return BLEDevice(addr, p.name(), (p, manager))

    def _ok(p) -> bool:
        return not (skip_addr and p.identifier().UUIDString() == skip_addr)

    # 1. Custom service — accept by service membership alone.
    custom = cm.retrieveConnectedPeripheralsWithServices_(
        [CBUUID.UUIDWithString_(SERVICE_UUID)]
    )
    for p in custom or []:
        if _ok(p):
            return _wrap(p)

    # 2. Generic HID service — require an exact name match.
    hid = cm.retrieveConnectedPeripheralsWithServices_(
        [CBUUID.UUIDWithString_("1812")]
    )
    for p in hid or []:
        if _ok(p) and p.name() == DEVICE_NAME:
            return _wrap(p)

    return None


async def discover_target(skip_addr: str | None = None):
    """Return a connectable target, or None.

    The daemon only ever targets the device this system already holds — it
    never scans for a nearby device by name, so it can't grab a stranger's or
    the wrong nearby unit. On macOS that's the system-connected peripheral (the
    firmware advertises as an HID keyboard, so once paired the OS auto-connects
    and holds it — HID-grabbed devices are invisible to scans anyway). On other
    platforms it's a previously-pinned address in the cache file. If the device
    isn't held/pinned, we log and wait rather than scanning. ``skip_addr`` skips
    a peripheral whose handle just failed to connect.
    """
    if sys.platform == "darwin":
        dev = await retrieve_connected_macos(skip_addr=skip_addr)
        if dev is None:
            log("Device not held by OS; waiting (not scanning by name)")
        return dev

    address = load_cached_address()
    if not address:
        log("No pinned address cached; waiting (not scanning by name)")
    return address


def read_onoff_setting(name: str) -> str:
    """Read an off|on option from the config file.

    Defaults to "off" (the device stays silent) so existing setups are
    unaffected until the user opts in.
    """
    try:
        if CONFIG_FILE.exists():
            for line in CONFIG_FILE.read_text().splitlines():
                line = line.split("#", 1)[0].strip()
                if "=" not in line:
                    continue
                key, val = line.split("=", 1)
                if key.strip().lower() == name:
                    val = val.strip().lower()
                    if val in ("off", "on"):
                        return val
    except OSError:
        pass
    return "off"


def read_value_setting(name: str, allowed: tuple[str, ...], default: str) -> str:
    """Read a one-of option from the config file; anything else is the default."""
    try:
        if CONFIG_FILE.exists():
            for line in CONFIG_FILE.read_text().splitlines():
                line = line.split("#", 1)[0].strip()
                if "=" not in line:
                    continue
                key, val = line.split("=", 1)
                if key.strip().lower() == name and val.strip().lower() in allowed:
                    default = val.strip().lower()
    except OSError:
        pass
    return default


def display_settings_payload() -> dict:
    """The board's display settings (firmware settings.h), from the config file:

        style      = ring | bars      usage page as ring gauges or two bars
        clawd      = on | off         Clawd page + the small Clawd on the usage page
        sessions   = on | off         sessions page
        fable      = on | off         purple Fable strip on the weekly meter
        credits    = on | off         usage credits (extra usage) meter
        brightness = 1 | 2 | 3 | 4    dim .. full (3 = the factory level)
        awake      = on | off         screen stays on while plugged in (off: sleeps after 1 min)

    Unset keys keep the board as it ships: ring, everything on, brightness 3, awake when plugged in.
    """
    on = lambda k: 0 if read_value_setting(k, ("on", "off"), "on") == "off" else 1
    return {
        "k": "cfg",
        "style": read_value_setting("style", ("ring", "bars"), "ring"),
        "clawd": on("clawd"),
        "sess": on("sessions"),
        "fable": on("fable"),
        "cred": on("credits"),
        "brt": int(read_value_setting("brightness", ("1", "2", "3", "4"), "3")),
        "awk": on("awake"),
    }


# Fable's weekly limit and the usage credits come from the usage endpoint,
# not the rate-limit headers. Read at most every FABLE_EVERY seconds; the
# board keeps the last value.
USAGE_URL = "https://api.anthropic.com/api/oauth/usage"
FABLE_EVERY = 300
_fable_cache: dict = {"at": 0.0, "pct": None, "xc": None, "xl": None}


async def _read_usage_extras(token: str) -> None:
    now = time.time()
    if now - _fable_cache["at"] < FABLE_EVERY:
        return
    _fable_cache["at"] = now
    headers = {k: v for k, v in API_HEADERS_TEMPLATE.items() if k != "Content-Type"}
    headers["Authorization"] = f"Bearer {token}"
    try:
        async with httpx.AsyncClient(timeout=20.0) as http:
            resp = await http.get(USAGE_URL, headers=headers)
        if resp.status_code >= 400:
            log(f"Usage endpoint HTTP {resp.status_code}")
            return
        body = resp.json()
        pct = None
        for lim in body.get("limits") or []:
            model = ((lim.get("scope") or {}).get("model") or {})
            if lim.get("kind") == "weekly_scoped" and model.get("display_name") == "Fable":
                pct = int(round(float(lim.get("percent") or 0)))
        _fable_cache["pct"] = pct
        # Usage credits: amounts in cents ("decimal_places": 2), USD.
        xu = body.get("extra_usage") or {}
        if xu.get("is_enabled") and xu.get("monthly_limit"):
            _fable_cache["xc"] = int(round(float(xu.get("used_credits") or 0)))
            _fable_cache["xl"] = int(round(float(xu["monthly_limit"])))
        else:
            _fable_cache["xc"] = _fable_cache["xl"] = None
    except (httpx.HTTPError, ValueError, TypeError) as e:
        log(f"Usage endpoint failed: {e}")


async def fable_pct(token: str) -> int | None:
    """Percent of the Fable weekly limit used, or None when the account has none."""
    await _read_usage_extras(token)
    return _fable_cache["pct"]


async def usage_credits(token: str) -> tuple[int, int] | None:
    """(used, monthly limit) in cents, or None when usage credits are off."""
    await _read_usage_extras(token)
    if _fable_cache["xl"] is None:
        return None
    return _fable_cache["xc"], _fable_cache["xl"]


def read_chime_setting() -> str:
    """Read the `chime` option (session-reset chime). One of: off|on."""
    return read_onoff_setting("chime")


def read_clock_setting() -> str:
    """Read the `clock` option from the config file. One of: off|auto|12|24.

    Defaults to "off" (no clock at the top of the screen) so existing
    setups are unaffected until the user opts in.
    """
    try:
        if CONFIG_FILE.exists():
            for line in CONFIG_FILE.read_text().splitlines():
                line = line.split("#", 1)[0].strip()
                if "=" not in line:
                    continue
                key, val = line.split("=", 1)
                if key.strip().lower() == "clock":
                    val = val.strip().lower()
                    if val in ("off", "auto", "12", "24"):
                        return val
    except OSError:
        pass
    return "off"


def add_chime_field(payload: dict) -> None:
    """Add "c":1 to the payload when the config opts in, so the firmware may
    sound the session-reset chime. Omitted entirely when chime is off."""
    if read_chime_setting() == "on":
        payload["c"] = 1


def detect_hour_format() -> int:
    """Best-effort 12h/24h detection for the host. Returns 12 or 24 (default 24)."""
    # macOS: the explicit System Settings toggle lives in NSGlobalDomain.
    for key, result in (("AppleICUForce24HourTime", 24), ("AppleICUForce12HourTime", 12)):
        try:
            out = subprocess.run(["defaults", "read", "-g", key],
                                 capture_output=True, text=True, timeout=3)
            if out.stdout.strip() == "1":
                return result
        except (OSError, subprocess.SubprocessError):
            pass
    # Fallback to the C locale's time format (may be C/24h under launchd).
    try:
        import locale
        locale.setlocale(locale.LC_TIME, "")
        fmt = locale.nl_langinfo(locale.T_FMT)
        if "%p" in fmt or "%r" in fmt or "%I" in fmt:
            return 12
    except (ImportError, locale.Error, AttributeError):
        pass
    return 24


def add_clock_fields(payload: dict) -> None:
    """Add wall-clock fields to the payload when the config opts in.

    "t"  = local wall-clock epoch (UTC epoch shifted by the tz offset) so the
           device can show the time without an RTC.
    "tf" = 12 or 24, the hour format the device should render.
    """
    clock = read_clock_setting()
    if clock == "off":
        return
    tf = 24 if clock == "24" else 12 if clock == "12" else detect_hour_format()
    payload["t"] = int(time.time()) + time.localtime().tm_gmtoff
    payload["tf"] = tf


async def poll_api(token: str) -> dict | None:
    headers = dict(API_HEADERS_TEMPLATE)
    headers["Authorization"] = f"Bearer {token}"
    try:
        async with httpx.AsyncClient(timeout=20.0) as http:
            resp = await http.post(API_URL, headers=headers, json=API_BODY)
    except httpx.HTTPError as e:
        log(f"API call failed: {e}")
        return None
    if resp.status_code in (401, 403):
        log(f"API HTTP {resp.status_code} (token expired/invalid)")
        raise TokenExpired()
    if resp.status_code >= 400:
        log(f"API HTTP {resp.status_code}: {resp.text[:200]}")
        return None

    def hdr(name: str, default: str = "0") -> str:
        return resp.headers.get(name, default)

    now = time.time()

    def reset_minutes(reset_ts: str) -> int:
        try:
            r = float(reset_ts)
        except ValueError:
            return 0
        mins = (r - now) / 60.0
        return int(round(mins)) if mins > 0 else 0

    def pct(util: str) -> int:
        try:
            return int(round(float(util) * 100))
        except ValueError:
            return 0

    # Pro/Max accounts expose 5h/7d windows; Enterprise/overage use a single
    # spending-limit model reported via overage-utilization.
    if resp.headers.get("anthropic-ratelimit-unified-5h-utilization"):
        payload = {
            "s": pct(hdr("anthropic-ratelimit-unified-5h-utilization")),
            "sr": reset_minutes(hdr("anthropic-ratelimit-unified-5h-reset")),
            "w": pct(hdr("anthropic-ratelimit-unified-7d-utilization")),
            "wr": reset_minutes(hdr("anthropic-ratelimit-unified-7d-reset")),
            "st": hdr("anthropic-ratelimit-unified-5h-status", "unknown"),
            "acct": "pro",
            "ok": True,
        }
    else:
        reset_ts = hdr("anthropic-ratelimit-unified-overage-reset")
        payload = {
            "s": pct(hdr("anthropic-ratelimit-unified-overage-utilization")),
            "sr": reset_minutes(reset_ts),
            "w": 0,
            "wr": 0,
            "st": hdr("anthropic-ratelimit-unified-status", "unknown"),
            "acct": "ent",
            **_billing_period_info(now, reset_ts),
            "ok": True,
        }
    add_chime_field(payload)   # adds "c":1 iff the config opts in
    add_clock_fields(payload)   # adds "t" + "tf" iff the config opts in
    if payload["acct"] == "pro":
        cfg = display_settings_payload()
        if cfg["fable"]:
            wf = await fable_pct(token)
            if wf is not None:
                payload["wf"] = wf
        if cfg["cred"]:
            xc = await usage_credits(token)
            if xc is not None:
                payload["xc"], payload["xl"] = xc
    return payload


def _billing_period_info(now: float, reset_ts: str) -> dict:
    """Fraction of billing period elapsed (tp, 0-100) and period length in days (pd).

    Billing periods are assumed calendar-monthly: period_end is the reset
    timestamp, period_start is the same day/time one calendar month earlier.

    The rate-limit headers expose only the reset timestamp, not the period
    length, so the monthly window is an assumption — but a documented one:
    Enterprise spend-limit `period` "the only value today is monthly"
    (Claude Enterprise Admin API reference). The doc notes period is an open
    string that may gain other values later; revisit this if so.
    """
    try:
        period_end = float(reset_ts)
    except ValueError:
        return {"tp": 0, "pd": 30}
    if period_end <= 0:
        # reset_ts defaults to "0" when the overage-reset header is absent.
        # fromtimestamp(0) is 1970; stepping a month back lands in 1969, and
        # datetime.timestamp() raises OSError for pre-1970 dates on Windows.
        # Benign on macOS/Linux, but guard here too to keep the daemons parallel.
        return {"tp": 0, "pd": 30}
    dt_end = datetime.datetime.fromtimestamp(period_end)
    prev_month = dt_end.month - 1 or 12
    prev_year = dt_end.year if dt_end.month > 1 else dt_end.year - 1
    prev_day = min(dt_end.day, calendar.monthrange(prev_year, prev_month)[1])
    dt_start = dt_end.replace(year=prev_year, month=prev_month, day=prev_day)
    period_start = dt_start.timestamp()
    period_len = period_end - period_start
    if period_len <= 0:
        return {"tp": 0, "pd": 30}
    pct_val = (now - period_start) / period_len * 100
    total_days = int(round(period_len / 86400))
    rd = f"{dt_end.strftime('%b')} {dt_end.day}"
    return {
        "tp": max(0, min(100, int(round(pct_val)))),
        "pd": total_days,
        "rd": rd,
    }


class PlanSelector:
    """Decide which config dir's plan is "active" across polls.

    "Active" = the plan whose session % rose most recently (recent API activity).
    A rise stamps a monotonic poll counter, so the choice is sticky and a window
    reset (a drop to 0) isn't mistaken for use. Before any rise is seen (startup)
    the highest current session % wins. Mirrors the Linux bash daemon.
    """

    def __init__(self) -> None:
        self.prev_s: dict[Path, int] = {}
        self.last_active: dict[Path, int] = {}
        self.seq = 0

    def choose(self, sessions: dict[Path, int]) -> Path:
        """Update state from this cycle's {dir: session_pct} and return the active dir."""
        self.seq += 1
        for d, s in sessions.items():
            if d in self.prev_s and s > self.prev_s[d]:
                self.last_active[d] = self.seq
            self.prev_s[d] = s
        # Most recent activity wins; ties (and the startup case) break by highest %.
        return max(sessions, key=lambda d: (self.last_active.get(d, 0), sessions[d]))


# Module-level so the active-plan state survives reconnects.
_SELECTOR = PlanSelector()


def _claude_cli() -> str | None:
    """Path to the Claude Code CLI. launchd's PATH is short, so look in the
    native installer's ~/.local/bin as well."""
    extra = f"{Path.home() / '.local' / 'bin'}:/opt/homebrew/bin:/usr/local/bin"
    return shutil.which("claude", path=f"{extra}:{os.environ.get('PATH', '')}")


async def nudge_cli_renewal(config_dir: Path) -> bool:
    """Run one tiny `claude -p` so Claude Code renews the expired access token for
    ``config_dir`` with its refresh token. Returns True when the CLI ran cleanly.

    At most once per CLI_NUDGE_COOLDOWN per dir, so a login that's truly dead
    (refresh token revoked) doesn't spawn the CLI every poll.
    """
    now = time.monotonic()
    last = _last_cli_nudge.get(config_dir)
    if last is not None and now - last < CLI_NUDGE_COOLDOWN:
        return False
    _last_cli_nudge[config_dir] = now
    cli = _claude_cli()
    if not cli:
        log("Token expired and Claude Code CLI not found; can't renew")
        return False
    env = dict(os.environ)
    env["PATH"] = f"{Path(cli).parent}:{env.get('PATH', '/usr/bin:/bin')}"
    # Keychain lookups need USER; launchd doesn't always set it.
    env.setdefault("USER", getpass.getuser())
    env.setdefault("LOGNAME", env["USER"])
    if config_dir != DEFAULT_CONFIG_DIR:
        env["CLAUDE_CONFIG_DIR"] = str(config_dir)
    ATTENTION_DIR.mkdir(parents=True, exist_ok=True)
    log(f"Token in {config_dir} expired; asking Claude Code CLI to renew it")
    try:
        proc = await asyncio.create_subprocess_exec(
            cli, *CLI_NUDGE_ARGS, cwd=str(ATTENTION_DIR), env=env,
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    except OSError as e:
        log(f"CLI renewal failed to start: {e}")
        return False
    try:
        out, _ = await asyncio.wait_for(proc.communicate(), timeout=CLI_NUDGE_TIMEOUT)
    except asyncio.TimeoutError:
        proc.kill()
        await proc.wait()
        log("CLI renewal timed out")
        return False
    if proc.returncode != 0:
        log(f"CLI renewal exited {proc.returncode}: "
            f"{out.decode(errors='replace').strip()[:200]}")
        return False
    log("CLI renewal done; retrying with the renewed token")
    return True


async def _poll_with_renewal(config_dir: Path, token: str) -> dict | None:
    """poll_api; on a 401 nudge the CLI to renew the token and retry once.
    Raises TokenExpired when the token is still dead."""
    try:
        return await poll_api(token)
    except TokenExpired:
        if not await nudge_cli_renewal(config_dir):
            raise
    token = read_token_for(config_dir)
    if not token:
        raise TokenExpired()
    return await poll_api(token)


async def poll_active(selector: PlanSelector = _SELECTOR) -> tuple[dict | None, bool]:
    """Poll every configured config dir; return ``(active_payload, all_dead)``.

    ``active_payload`` — the active plan's payload dict, or None when no dir
    yields a usable payload this cycle. A single configured dir (the default)
    collapses to exactly the old single-poll path.

    ``all_dead`` — True when *every* configured dir lacked a usable token this
    cycle (file/Keychain empty, or a 401/expired token), so the caller can
    signal "No data". False when at least one token authenticated — including a
    transient non-auth poll failure worth retrying silently rather than idling.

    Free-ride: a 401 (TokenExpired) means that dir's token has expired and only
    Claude Code (its owner) can re-seed it. We never refresh it ourselves; we nudge
    the CLI to do so (at most once per CLI_NUDGE_COOLDOWN) and retry once.
    """
    dirs = read_config_dirs()
    payloads: dict[Path, dict] = {}
    sessions: dict[Path, int] = {}
    any_live = False
    for d in dirs:
        token = read_token_for(d)
        if not token:
            log(f"No token in {d}; skipping")
            continue
        try:
            payload = await _poll_with_renewal(d, token)
        except TokenExpired:
            log(f"Token in {d} expired/invalid; skipping")
            continue
        # Authenticated: a transient None here isn't an auth failure, so the
        # dir counts as live and we stay silent rather than idling the device.
        any_live = True
        if payload is not None:
            payloads[d] = payload
            sessions[d] = int(payload.get("s", 0) or 0)
    if not payloads:
        return None, not any_live
    active = selector.choose(sessions)
    if len(dirs) > 1:
        log(f"Active plan: {active} (s={sessions[active]})")
    return payloads[active], False


async def poll_active_payload(selector: PlanSelector = _SELECTOR) -> dict | None:
    """The active plan's payload, or None when no dir yields one this cycle.

    Thin wrapper over :func:`poll_active` for callers that don't need the
    all-dead flag.
    """
    payload, _dead = await poll_active(selector)
    return payload


def to_ascii(text: str, limit: int) -> str:
    """The device fonts are ASCII only: drop accents, collapse whitespace, cap."""
    text = unicodedata.normalize("NFKD", text).encode("ascii", "ignore").decode()
    text = " ".join(text.split())
    return text if len(text) <= limit else text[: limit - 3].rstrip() + "..."


def take_attention_flag() -> dict | None:
    """Consume the attention file. Only a fresh one counts, so a file written
    while the device was away doesn't beep on reconnect. A bare `touch` with no
    JSON still beeps, just without a card."""
    try:
        mtime = ATTENTION_FLAG.stat().st_mtime
        raw = ATTENTION_FLAG.read_text()
        ATTENTION_FLAG.unlink()
    except FileNotFoundError:
        return None
    if time.time() - mtime >= ATTENTION_MAX_AGE:
        return None
    try:
        data = json.loads(raw)
    except ValueError:
        data = None
    if not isinstance(data, dict):
        data = {}
    return {
        "m": to_ascii(str(data.get("m") or ""), 120),
        "s": str(data.get("s") or ""),
        "t": mtime,
    }


def take_clears() -> dict[str, float]:
    """Consume every clear-<session id> file and return {session id: mtime}."""
    clears = {}
    for f in ATTENTION_DIR.glob("clear-*"):
        try:
            clears[f.name.removeprefix("clear-")] = f.stat().st_mtime
            f.unlink()
        except FileNotFoundError:
            pass
    return clears


def encode_payload(payload: dict, limit: int) -> bytes:
    """JSON-encode for one write-without-response of at most `limit` bytes.
    Shortens the alert message, then drops it, until it fits."""
    data = json.dumps(payload, separators=(",", ":")).encode()
    msg = payload.get("m", "")
    while len(data) > limit and msg:
        msg = msg[: max(0, len(msg) - (len(data) - limit) - 3)].rstrip()
        payload = {**payload, "m": msg + "..." if msg else ""}
        data = json.dumps(payload, separators=(",", ":")).encode()
    if len(data) > limit:
        payload = {k: v for k, v in payload.items() if k != "m"}
        data = json.dumps(payload, separators=(",", ":")).encode()
    return data


class Session:
    def __init__(self, client: BleakClient) -> None:
        self.client = client
        self.refresh_requested = asyncio.Event()
        rx = client.services.get_characteristic(RX_CHAR_UUID)
        self.max_write = rx.max_write_without_response_size if rx else DEFAULT_MAX_WRITE
        log(f"Max write size: {self.max_write} bytes")

    def _on_tx(self, _char, data: bytearray) -> None:
        """Board → Mac: acks, and permission answers {"pa": id, "v": "y"|"n"}."""
        try:
            msg = json.loads(bytes(data).decode())
        except (ValueError, UnicodeDecodeError):
            return
        if isinstance(msg, dict) and msg.get("pa"):
            yes = msg.get("v") == "y"
            ok = tx.write_answer(str(msg["pa"]), yes)
            log(f"Board answered {msg['pa']}: {'allow' if yes else 'deny'}"
                + ("" if ok else " (request already gone)"))

    async def setup_tx_subscription(self) -> None:
        try:
            await asyncio.wait_for(self.client.start_notify(TX_CHAR_UUID, self._on_tx), timeout=10)
        except (BleakError, ValueError, asyncio.TimeoutError) as e:
            log(f"Answer subscription unavailable: {e!r}")

    async def write_raw(self, payload: dict) -> bool:
        data = json.dumps(payload, separators=(",", ":")).encode()
        if len(data) > self.max_write:
            log(f"Dropping oversize {payload.get('k')} payload ({len(data)} bytes)")
            return False
        log(f"Sending: {data.decode()}")
        try:
            await self.client.write_gatt_char(RX_CHAR_UUID, data, response=False)
            return True
        except BleakError as e:
            log(f"Write failed: {e}")
            return False

    def _on_refresh(self, _char, _data: bytearray) -> None:
        log("Refresh requested by device")
        self.refresh_requested.set()

    async def setup_refresh_subscription(self) -> None:
        # start_notify awaits CoreBluetooth's CCCD-write confirmation, which
        # never arrives if the peripheral doesn't ACK the subscribe (a
        # half-open link after the OS auto-connects the HID). Unbounded, that
        # await wedges the whole daemon between "Connected" and the first poll
        # — the device then shows nothing until a manual restart. Bound it: the
        # subscription is only an optional device-initiated refresh nudge (we
        # poll every POLL_INTERVAL regardless), so on timeout we proceed.
        try:
            await asyncio.wait_for(
                self.client.start_notify(REQ_CHAR_UUID, self._on_refresh),
                timeout=10,
            )
        except (BleakError, ValueError) as e:
            log(f"Refresh subscription unavailable: {e}")
        except asyncio.TimeoutError:
            log("Refresh subscription timed out; polling without it")

    async def write_payload(self, payload: dict) -> bool:
        data = encode_payload(payload, self.max_write)
        log(f"Sending: {data.decode()}")
        try:
            await self.client.write_gatt_char(RX_CHAR_UUID, data, response=False)
            return True
        except BleakError as e:
            log(f"Write failed: {e}")
            return False


def _is_encryption_error(exc: BaseException) -> bool:
    """True if a connect error is a macOS bonding/encryption mismatch.

    macOS reports a stale bond as CBErrorDomain Code=15 ("Failed to encrypt
    the connection..."). Match on the message text so we don't depend on how
    bleak wraps the underlying CoreBluetooth error.
    """
    s = str(exc).lower()
    return "code=15" in s or "encrypt" in s


# blueutil talks to Bluetooth via IOBluetooth, which on recent macOS needs its
# OWN Bluetooth TCC grant (separate from the daemon's CoreBluetooth grant).
# Without it, blueutil *hangs* instead of erroring — so every call is bounded
# by a timeout and a hang is reported as a permission problem, not a crash.
BLUEUTIL_TIMEOUT = 8


def _blueutil(*args: str) -> str | None:
    """Run `blueutil <args>`, returning stdout, or None on failure/timeout.

    A timeout almost always means blueutil lacks Bluetooth permission (it
    blocks rather than failing), so we surface that cause explicitly.
    """
    try:
        return subprocess.run(
            ["blueutil", *args],
            capture_output=True, text=True,
            timeout=BLUEUTIL_TIMEOUT, check=True,
        ).stdout
    except subprocess.TimeoutExpired:
        log(f"blueutil {' '.join(args)} timed out — it likely lacks Bluetooth "
            "permission. Grant it under System Settings > Privacy & Security > "
            "Bluetooth (run `blueutil --paired` once from Terminal to prompt).")
        return None
    except (subprocess.SubprocessError, OSError) as e:
        log(f"blueutil {' '.join(args)} failed: {e}")
        return None


def unpair_macos() -> bool:
    """Forget a stale macOS bond for DEVICE_NAME so the device can re-pair.

    A Code=15 "failed to encrypt" connect error means macOS holds bonding
    keys that no longer match the ESP32's (e.g. after a firmware reflash or
    the on-device bond-clear gesture). The firmware pairs "just works" (no
    MITM), so once the stale bond is gone the next connect re-bonds silently
    with no GUI prompt.

    CoreBluetooth exposes no unpair API, so we shell out to `blueutil`. The
    daemon only knows the peripheral's CoreBluetooth UUID, not the BD_ADDR
    that blueutil needs, so we map by name via `blueutil --paired`. Returns
    True if a bond was removed. Mirrors the Linux daemon's `bluetoothctl
    remove` self-heal.
    """
    if not shutil.which("blueutil"):
        log("Stale bond detected but `blueutil` is not installed; cannot "
            "auto-recover. Run `brew install blueutil`, or forget "
            f"'{DEVICE_NAME}' in System Settings > Bluetooth and reconnect.")
        return False

    out = _blueutil("--paired")
    if out is None:
        return False

    # Each line looks like:
    #   address: 28-84-85-55-5c-3d, ... name: "Clawdmeter", ...
    addr = None
    for line in out.splitlines():
        if f'name: "{DEVICE_NAME}"' in line:
            m = re.search(r"address:\s*([0-9a-fA-F:-]+)", line)
            if m:
                addr = m.group(1)
                break
    if not addr:
        log(f"No paired '{DEVICE_NAME}' found to unpair (already forgotten?)")
        return False

    if _blueutil("--unpair", addr) is None:
        return False
    log(f"Unpaired stale bond for '{DEVICE_NAME}' [{addr}]; re-pairing on "
        "next connect")
    return True


async def connect_and_run(target, stop_event: asyncio.Event) -> bool:
    """Connect to a target and poll until disconnected or stopped.

    ``target`` is either an address string (Linux) or a BLEDevice carrying
    live CoreBluetooth details (macOS). Returns True if the connection was
    used successfully (so the caller keeps the cached address), False if the
    connection failed and the cache should be invalidated.
    """
    display = target if isinstance(target, str) else target.address
    log(f"Connecting to {display}...")
    client = BleakClient(target)
    try:
        # Bound the connect the same way #84 bounded the refresh subscribe.
        # On macOS the OS auto-connects the firmware's HID link, so
        # CoreBluetooth can hand us a half-open peripheral whose GATT connect
        # handshake never completes. BleakClient's own timeout governs
        # discovery, not connectPeripheral, so an unbounded await here wedges
        # the single-threaded daemon forever at "Connecting..." (observed ~13h,
        # device stuck on stale data). wait_for raises TimeoutError, which the
        # handler below already treats as a connection failure -> drop the
        # cached address and rescan.
        await asyncio.wait_for(client.connect(), timeout=CONNECT_TIMEOUT)
    except (BleakError, asyncio.TimeoutError) as e:
        log(f"Connection failed: {e}")
        if sys.platform == "darwin" and _is_encryption_error(e):
            log("Encryption failed — likely a stale macOS bond; self-healing")
            unpair_macos()
        return False

    if not client.is_connected:
        log("Connection failed (no error but not connected)")
        return False

    log("Connected")
    ATTENTION_FLAG.unlink(missing_ok=True)
    take_clears()
    session = Session(client)
    await session.setup_refresh_subscription()
    await session.setup_tx_subscription()
    shown_perm = None       # id of the permission card on the board
    last_sessions = None
    last_sessions_sent = 0.0
    last_sessions_check = 0.0
    last_cfg = None          # display settings last written to the board

    last_poll = 0.0
    used_successfully = False
    alert = None            # latest alert, kept to match its session's clear
    alert_unsent = False
    clear_unsent = False
    try:
        while client.is_connected and not stop_event.is_set():
            now = time.time()
            elapsed = now - last_poll
            tx.touch_link(True)

            # Permission cards: one on the board at a time, oldest first.
            perms = tx.pending_perms()
            ids = {p["id"] for p in perms}
            if shown_perm and shown_perm not in ids:
                if await session.write_raw({"k": "pc", "id": shown_perm}):
                    shown_perm = None
            if not shown_perm and perms:
                req = perms[0]
                beep = read_onoff_setting("beep") == "on"
                if await session.write_raw(tx.perm_payload(req, beep, session.max_write)):
                    shown_perm = req["id"]

            # Sessions page (and the display settings, re-read at the same pace)
            if now - last_sessions_check >= SESSIONS_EVERY:
                last_sessions_check = now
                cfg = display_settings_payload()
                if cfg != last_cfg and await session.write_raw(cfg):
                    last_cfg = cfg
                sp = tx.sessions_payload(now) if cfg["sess"] else None
                if sp is not None and (sp != last_sessions
                                       or now - last_sessions_sent >= SESSIONS_RESEND):
                    if await session.write_raw(sp):
                        last_sessions, last_sessions_sent = sp, now

            # The firmware treats every write as a full payload, so alerts and
            # clears go out with a fresh poll, never on their own.
            # One alert slot, latest wins: two sessions alerting in the same tick
            # keep only the last one.
            new_alert = take_attention_flag()
            # A session that is still waiting can notify twice (AskUserQuestion
            # fires PreToolUse, then a permission_prompt). Keep the first card
            # and beep once until that session clears.
            repeat = new_alert and alert and alert["s"] and new_alert["s"] == alert["s"]
            if new_alert is not None and not repeat:
                alert, alert_unsent, clear_unsent = new_alert, True, False
            clears = take_clears()
            ls = tx.lamp_state(alert["s"]) if alert and alert["s"] else None
            if ls and ls[0] != "wait" and ls[1] > alert["t"] + 1:
                clears[alert["s"]] = ls[1]     # the session moved on (claude_lamp hook)
            if alert and clears.get(alert["s"], 0) > alert["t"]:
                clear_unsent = not alert_unsent   # never shown, nothing to clear
                alert, alert_unsent = None, False
            if (alert_unsent or clear_unsent or session.refresh_requested.is_set()
                    or elapsed >= POLL_INTERVAL):
                session.refresh_requested.clear()
                # Free-ride: read whatever access token(s) Claude Code currently
                # holds across the configured config dirs and NEVER refresh them
                # ourselves. Claude Code (the token's owner) does all refreshing;
                # refreshing here would race its rotation and feed the OAuth
                # endpoint's rate limit (429). On a 401 poll_active nudges the CLI
                # to renew (rate-limited). When no dir still has a usable token
                # we signal "No data" so the device idles instead of holding stale
                # numbers.
                payload, dead = await poll_active()
                extra = {}
                if alert_unsent:
                    if read_onoff_setting("beep") == "on":
                        extra["b"] = 1
                    if alert["m"]:
                        extra["m"] = alert["m"]
                if clear_unsent:
                    extra["x"] = 1
                if payload is not None:
                    if await session.write_payload({**payload, **extra}):
                        last_poll = time.time()
                        used_successfully = True
                        alert_unsent = clear_unsent = False
                elif dead:
                    # No live token in any config dir (missing, or a 401/expired
                    # token) -> show "No data" now instead of stale numbers. Guard
                    # last_poll on the write result (like the data path) so a
                    # failed beat retries next tick instead of throttling what may
                    # be a healthy link for a full POLL_INTERVAL.
                    log("No usable token; signalling no-data to device — run "
                        "`claude login` or use the CLI to let Claude Code renew it")
                    if await session.write_payload({"ok": False, **extra}):
                        last_poll = time.time()
                        alert_unsent = clear_unsent = False
                else:
                    # Transient poll failure (a live token that didn't answer this
                    # cycle) -> stay silent and retry next tick.
                    log("No usable config dir this cycle")

            try:
                await asyncio.wait_for(session.refresh_requested.wait(), timeout=TICK)
            except asyncio.TimeoutError:
                pass
    finally:
        tx.touch_link(False)
        try:
            await client.disconnect()
        except BleakError:
            pass

    log("Device disconnected" if not stop_event.is_set() else "Stopping")
    return used_successfully


async def main() -> None:
    stop_event = asyncio.Event()
    loop = asyncio.get_running_loop()

    def _stop(*_args: object) -> None:
        log("Daemon stopping")
        stop_event.set()

    for sig in (signal.SIGINT, signal.SIGTERM):
        try:
            loop.add_signal_handler(sig, _stop)
        except NotImplementedError:
            signal.signal(sig, _stop)

    log("=== Claude Usage Tracker Daemon (BLE, macOS) ===")
    log(f"Poll interval: {POLL_INTERVAL}s")

    backoff = 1
    skip_addr: str | None = None  # macOS: a peripheral to skip for one cycle
    while not stop_event.is_set():
        # Apply any pending skip exactly once, then clear it so the next
        # cycle re-tries retrieveConnected (the device may have recovered).
        target = await discover_target(skip_addr=skip_addr)
        skip_addr = None
        if not target:
            log(f"Device not found, retrying in {backoff}s...")
            try:
                await asyncio.wait_for(stop_event.wait(), timeout=backoff)
            except asyncio.TimeoutError:
                pass
            backoff = min(backoff * 2, 60)
            continue

        addr = target if isinstance(target, str) else target.address
        ok = await connect_and_run(target, stop_event)
        if not ok:
            if sys.platform == "darwin":
                # No string cache to drop; instead skip this stale handle on
                # the next retrieveConnected so the scan fallback is reachable.
                skip_addr = addr
            else:
                log("Invalidating cached address")
                SAVED_ADDR_FILE.unlink(missing_ok=True)
            try:
                await asyncio.wait_for(stop_event.wait(), timeout=backoff)
            except asyncio.TimeoutError:
                pass
            backoff = min(backoff * 2, 60)
        else:
            backoff = 1


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(0)
