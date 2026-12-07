#!/usr/bin/env python3
"""Claude Code hooks for Claude Tokki's cards.

    tokki_hook.py perm     PermissionRequest: card with Y / N; waits up to 30 s
    tokki_hook.py notify   Notification: "Claude is waiting" card
    tokki_hook.py session  any session event: feeds the sessions page
                           (UserPromptSubmit, PreToolUse, PostToolUse, PermissionRequest,
                           Notification, Stop, SessionEnd)

Hooks only touch files; the daemon (claude_usage_daemon.py) carries them over
Bluetooth and writes the board's answer back:

    ~/.config/claude-usage-monitor/perm-<id>.json   request (gone = withdrawn)
    ~/.config/claude-usage-monitor/answer-<id>      "y" / "n" from the board
    ~/.config/claude-usage-monitor/attention        notification card
    ~/.config/claude-usage-monitor/link             touched while the board is connected
    ~/.config/claude-lamp/sessions/<session id>     "state ts transcript" per session

Claude Code shows its own permission prompt at the same time; whoever answers
first wins. No answer within 30 s → no decision, the Mac prompt carries on.
A confined session (CLAUDE_CODE_EVAL_CONFINED) ignores a hook's allow, so the
card says so and only N works there. Never prints anything but the decision.
"""
from __future__ import annotations
import json
import os
import signal
import sys
import time
import uuid
from pathlib import Path

D = Path.home() / ".config" / "claude-usage-monitor"
WAIT_S = 30
LINK_FRESH_S = 15          # daemon touches `link` every tick while connected


def folder(cwd: str) -> str:
    return Path(cwd).name if cwd else ""


def summarize(tool: str, inp: dict) -> str:
    if not isinstance(inp, dict):
        return ""
    if tool == "Bash":
        return str(inp.get("command", ""))
    for k in ("file_path", "notebook_path", "path"):
        if inp.get(k):
            return str(inp[k]).replace(str(Path.home()), "~")
    for k in ("url", "pattern", "query", "description", "prompt"):
        if inp.get(k):
            return str(inp[k])
    for v in inp.values():
        if isinstance(v, str) and v:
            return v
    return ""


def tool_label(tool: str) -> str:
    if tool.startswith("mcp__"):            # mcp__server__tool → tool
        return tool.rsplit("__", 1)[-1]
    return tool


def link_up() -> bool:
    try:
        return time.time() - (D / "link").stat().st_mtime < LINK_FRESH_S
    except OSError:
        return False


ASKING_TOOLS = {"AskUserQuestion", "ExitPlanMode"}   # questions, not Y/N: the Notification card covers them

# The desktop app confirms its own tools in its own dialog and ignores a hook's
# allow (2026-12-07: board said Y at +4 s, run_in_terminal still waited for the
# Mac). A card there would be a button that does nothing, so skip them.
APP_GATED = ("mcp__terminal__", "mcp__computer-use__request_",
             "mcp__Claude_Browser__request_access")


def perm(ev: dict) -> None:
    tool_name = str(ev.get("tool_name", ""))
    if tool_name in ASKING_TOOLS or tool_name.startswith(APP_GATED):
        return
    if not link_up():
        return                              # board not connected: Mac prompt only
    rid = uuid.uuid4().hex[:8]
    req = D / f"perm-{rid}.json"
    ans = D / f"answer-{rid}"

    def cleanup(*_):
        req.unlink(missing_ok=True)
        ans.unlink(missing_ok=True)
        sys.exit(0)

    signal.signal(signal.SIGTERM, cleanup)
    signal.signal(signal.SIGINT, cleanup)
    signal.signal(signal.SIGHUP, cleanup)

    tool = str(ev.get("tool_name", ""))
    body = {
        "id": rid,
        "s": str(ev.get("session_id", "")),
        "t": tool_label(tool),
        "d": summarize(tool, ev.get("tool_input") or {}),
        "w": folder(str(ev.get("cwd", ""))),
        "cf": 1 if os.environ.get("CLAUDE_CODE_EVAL_CONFINED") else 0,
        "pid": os.getpid(),
        "ts": time.time(),
    }
    tmp = req.with_suffix(".tmp")
    tmp.write_text(json.dumps(body))
    tmp.replace(req)

    verdict = None
    end = time.time() + WAIT_S
    while time.time() < end:
        try:
            verdict = ans.read_text().strip()
            break
        except FileNotFoundError:
            if not req.exists():
                break                       # daemon withdrew it: answered on the Mac
            time.sleep(0.2)
    req.unlink(missing_ok=True)
    ans.unlink(missing_ok=True)
    if verdict == "y":
        decision = {"behavior": "allow"}
    elif verdict == "n":
        decision = {"behavior": "deny", "message": "Denied on Claude Tokki"}
    else:
        return                              # timeout: let the Mac prompt decide
    print(json.dumps({"hookSpecificOutput": {
        "hookEventName": "PermissionRequest", "decision": decision}}))


def notify(ev: dict) -> None:
    # The permission card already covers permission prompts.
    if ev.get("notification_type") == "permission_prompt":
        return
    msg = str(ev.get("message") or "")
    w = folder(str(ev.get("cwd", "")))
    body = {"m": f"{w}: {msg}" if w else msg, "s": str(ev.get("session_id", ""))}
    tmp = D / f"attention.{os.getpid()}"
    tmp.write_text(json.dumps(body))
    tmp.replace(D / "attention")


SESSIONS = Path.home() / ".config" / "claude-lamp" / "sessions"
ASKING_TOOLS = {"AskUserQuestion", "ExitPlanMode"}     # calling these means it waits for you


def session_state(ev: dict) -> str | None:
    name = ev.get("hook_event_name")
    if name in ("UserPromptSubmit", "PostToolUse"):
        return "busy"
    if name == "PreToolUse":
        return "wait" if ev.get("tool_name") in ASKING_TOOLS else "busy"
    if name == "PermissionRequest":
        return "wait"
    if name == "Notification":
        kind = ev.get("notification_type") or ""
        if kind in ("permission_prompt", "elicitation_dialog") or (not kind and "permission" in ev.get("message", "").lower()):
            return "wait"
        return None
    if name == "Stop":
        return "done"
    if name == "SessionEnd":
        return "end"
    return None


def session(ev: dict) -> None:
    state = session_state(ev)
    sid = "".join(c for c in str(ev.get("session_id", "")) if c.isalnum() or c == "-")
    if not state or not sid:
        return
    SESSIONS.mkdir(parents=True, exist_ok=True)
    path = SESSIONS / sid
    if state == "end":
        path.unlink(missing_ok=True)
        return
    tmp = SESSIONS / f"{sid}.{os.getpid()}.tmp"      # parallel tool calls run several hooks at once
    tmp.write_text(f"{state} {time.time():.1f} {ev.get('transcript_path', '')}")
    tmp.replace(path)


def main() -> None:
    mode = sys.argv[1] if len(sys.argv) > 1 else ""
    try:
        ev = json.load(sys.stdin)
        D.mkdir(parents=True, exist_ok=True)
        if mode == "perm":
            perm(ev)
        elif mode == "notify":
            notify(ev)
        elif mode == "session":
            session(ev)
    except SystemExit:
        raise
    except Exception:
        pass                                # never break Claude Code over a status screen


if __name__ == "__main__":
    main()
