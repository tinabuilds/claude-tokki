"""Display settings (config file -> cfg frame), the Fable reading and usage credits."""
import asyncio
import json

import httpx
import pytest

from daemon import claude_usage_daemon as d


def test_defaults_without_config(tmp_path, monkeypatch):
    monkeypatch.setattr(d, "CONFIG_FILE", tmp_path / "config")
    assert d.display_settings_payload() == {
        "k": "cfg", "style": "ring", "clawd": 1, "sess": 1, "fable": 1, "cred": 1, "brt": 3}


def test_config_values_and_junk(tmp_path, monkeypatch):
    cfg = tmp_path / "config"
    cfg.write_text("style = bars\nclawd = off\nsessions = off  # private\n"
                   "fable = maybe\nbrightness = 9\n")
    monkeypatch.setattr(d, "CONFIG_FILE", cfg)
    p = d.display_settings_payload()
    assert p == {"k": "cfg", "style": "bars", "clawd": 0, "sess": 0, "fable": 1, "cred": 1, "brt": 3}
    # The frame fits one BLE write with room to spare.
    assert len(json.dumps(p, separators=(",", ":"))) < 80


def test_fable_from_usage_endpoint(monkeypatch):
    body = {"five_hour": {"utilization": 35.0}, "limits": [
        {"kind": "weekly_all", "percent": 20},
        {"kind": "weekly_scoped", "percent": 12.6, "scope": {"model": {"display_name": "Fable"}}},
        {"kind": "weekly_scoped", "percent": 9, "scope": {"model": {"display_name": "Opus"}}},
        {"kind": "weekly_scoped", "percent": 1, "scope": {"model": None, "surface": "cowork"}}]}
    seen = {}

    def handler(req):
        seen["auth"] = req.headers["authorization"]
        seen["url"] = str(req.url)
        return httpx.Response(200, json=body)

    real = httpx.AsyncClient
    monkeypatch.setattr(d.httpx, "AsyncClient",
                        lambda **kw: real(transport=httpx.MockTransport(handler), **kw))
    monkeypatch.setattr(d, "_fable_cache", {"at": 0.0, "pct": None, "xc": None, "xl": None})
    assert asyncio.run(d.fable_pct("tok")) == 13
    assert seen == {"auth": "Bearer tok", "url": d.USAGE_URL}
    # Cached: a second call inside FABLE_EVERY doesn't hit the network.
    seen.clear()
    assert asyncio.run(d.fable_pct("tok")) == 13 and not seen


def test_no_fable_limit(monkeypatch):
    real = httpx.AsyncClient
    monkeypatch.setattr(d.httpx, "AsyncClient", lambda **kw: real(
        transport=httpx.MockTransport(lambda r: httpx.Response(200, json={"limits": []})), **kw))
    monkeypatch.setattr(d, "_fable_cache", {"at": 0.0, "pct": None, "xc": None, "xl": None})
    assert asyncio.run(d.fable_pct("tok")) is None


def test_usage_credits(monkeypatch):
    body = {"limits": [], "extra_usage": {
        "is_enabled": True, "monthly_limit": 4000, "used_credits": 3622.0,
        "currency": "USD", "decimal_places": 2}}
    real = httpx.AsyncClient
    monkeypatch.setattr(d.httpx, "AsyncClient", lambda **kw: real(
        transport=httpx.MockTransport(lambda r: httpx.Response(200, json=body)), **kw))
    monkeypatch.setattr(d, "_fable_cache", {"at": 0.0, "pct": None, "xc": None, "xl": None})
    assert asyncio.run(d.usage_credits("tok")) == (3622, 4000)


def test_usage_credits_off(monkeypatch):
    body = {"limits": [], "extra_usage": {"is_enabled": False, "monthly_limit": None}}
    real = httpx.AsyncClient
    monkeypatch.setattr(d.httpx, "AsyncClient", lambda **kw: real(
        transport=httpx.MockTransport(lambda r: httpx.Response(200, json=body)), **kw))
    monkeypatch.setattr(d, "_fable_cache", {"at": 0.0, "pct": None, "xc": None, "xl": None})
    assert asyncio.run(d.usage_credits("tok")) is None
