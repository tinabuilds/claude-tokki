#!/usr/bin/env python3
"""Tests for the macOS daemon's CLI-nudge token renewal.

On a 401 the daemon runs one tiny `claude -p` so Claude Code renews its own
access token, then re-reads the token and retries once. Rate-limited by
CLI_NUDGE_COOLDOWN so a dead login doesn't spawn the CLI every poll.

Run: python -m pytest daemon/tests/test_macos_cli_renewal.py -x -q
"""
import asyncio
from pathlib import Path
from unittest.mock import AsyncMock, MagicMock, patch

import pytest

import daemon.claude_usage_daemon as mod
from daemon.claude_usage_daemon import PlanSelector, TokenExpired

PAYLOAD = {"s": 10, "ok": True}


@pytest.fixture(autouse=True)
def _isolate(tmp_path, monkeypatch):
    monkeypatch.setattr(mod, "_last_cli_nudge", {})
    monkeypatch.setattr(mod, "ATTENTION_DIR", tmp_path / "state")
    monkeypatch.setattr(mod, "DEFAULT_CONFIG_DIR", Path("/home/u/.claude"))
    monkeypatch.setattr(mod, "_claude_cli", lambda: "/fake/bin/claude")
    monkeypatch.setattr(mod, "read_config_dirs", lambda: [mod.DEFAULT_CONFIG_DIR])


def _proc(returncode=0, out=b"ok\n"):
    proc = MagicMock()
    proc.returncode = returncode
    proc.communicate = AsyncMock(return_value=(out, None))
    proc.wait = AsyncMock()
    return proc


def _spawn(proc):
    return patch.object(mod.asyncio, "create_subprocess_exec",
                        new=AsyncMock(return_value=proc))


def test_401_nudges_cli_then_retries_with_renewed_token(monkeypatch):
    tokens = iter(["old", "new"])
    monkeypatch.setattr(mod, "read_token_for", lambda d: next(tokens))

    async def fake_poll(token):
        if token == "old":
            raise TokenExpired()
        return PAYLOAD

    with _spawn(_proc()) as spawn, \
            patch.object(mod, "poll_api", new=AsyncMock(side_effect=fake_poll)):
        payload, dead = asyncio.run(mod.poll_active(PlanSelector()))
    assert payload == PAYLOAD and dead is False
    assert spawn.await_count == 1
    args = spawn.await_args
    assert args.args[0] == "/fake/bin/claude"
    assert args.args[1:5] == ("-p", "ok", "--model", "haiku")
    assert args.kwargs["cwd"] == str(mod.ATTENTION_DIR)
    assert args.kwargs["env"]["PATH"].startswith("/fake/bin:")
    assert "CLAUDE_CONFIG_DIR" not in args.kwargs["env"]


def test_cli_failure_signals_dead(monkeypatch):
    monkeypatch.setattr(mod, "read_token_for", lambda d: "old")
    with _spawn(_proc(returncode=1, out=b"Not logged in")), \
            patch.object(mod, "poll_api", new=AsyncMock(side_effect=TokenExpired())):
        payload, dead = asyncio.run(mod.poll_active(PlanSelector()))
    assert payload is None and dead is True


def test_still_401_after_renewal_signals_dead(monkeypatch):
    monkeypatch.setattr(mod, "read_token_for", lambda d: "old")
    poll = AsyncMock(side_effect=TokenExpired())
    with _spawn(_proc()), patch.object(mod, "poll_api", new=poll):
        payload, dead = asyncio.run(mod.poll_active(PlanSelector()))
    assert payload is None and dead is True
    assert poll.await_count == 2   # original + exactly one retry


def test_cooldown_limits_cli_to_once(monkeypatch):
    monkeypatch.setattr(mod, "read_token_for", lambda d: "old")
    with _spawn(_proc()) as spawn, \
            patch.object(mod, "poll_api", new=AsyncMock(side_effect=TokenExpired())):
        for _ in range(3):
            asyncio.run(mod.poll_active(PlanSelector()))
    assert spawn.await_count == 1


def test_cooldown_expires():
    d = mod.DEFAULT_CONFIG_DIR
    mod._last_cli_nudge[d] = mod.time.monotonic() - mod.CLI_NUDGE_COOLDOWN - 1
    with _spawn(_proc()) as spawn:
        assert asyncio.run(mod.nudge_cli_renewal(d)) is True
    assert spawn.await_count == 1


def test_non_default_dir_sets_claude_config_dir(monkeypatch):
    work = Path("/home/u/.claude-work")
    with _spawn(_proc()) as spawn:
        assert asyncio.run(mod.nudge_cli_renewal(work)) is True
    assert spawn.await_args.kwargs["env"]["CLAUDE_CONFIG_DIR"] == str(work)


def test_missing_cli_does_not_spawn(monkeypatch):
    monkeypatch.setattr(mod, "_claude_cli", lambda: None)
    with _spawn(_proc()) as spawn:
        assert asyncio.run(mod.nudge_cli_renewal(mod.DEFAULT_CONFIG_DIR)) is False
    assert spawn.await_count == 0


def test_timeout_kills_cli(monkeypatch):
    monkeypatch.setattr(mod, "CLI_NUDGE_TIMEOUT", 0.01)
    proc = _proc()

    async def hang():
        await asyncio.sleep(1)

    proc.communicate = AsyncMock(side_effect=hang)
    with _spawn(proc):
        assert asyncio.run(mod.nudge_cli_renewal(mod.DEFAULT_CONFIG_DIR)) is False
    proc.kill.assert_called_once()
