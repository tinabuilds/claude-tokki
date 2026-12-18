#!/usr/bin/env python3
"""Find the Claude Tokki on USB and give it Wi-Fi (needed for voice only).

    tokki_wifi.py status        print the port and "connected" / "not connected", or "none"
    tokki_wifi.py join PORT     send TOKKI_SSID / TOKKI_PASS (environment, so the
                                password never shows in `ps`) and wait for an IP

Opening the port restarts the Tokki (macOS raises DTR), so its Bluetooth link
drops for a few seconds; the helper reconnects by itself. 2.4 GHz networks only.
"""
import contextlib
import glob
import json
import os
import sys
import time

import serial


def read_for(s, secs, stop=None):
    lines, end = [], time.time() + secs
    while time.time() < end:
        line = s.readline().decode(errors="replace").strip()
        if line:
            lines.append(line)
            if stop and any(line.startswith(x) for x in stop):
                break
    return lines


def open_port(port):
    s = serial.Serial(port, 115200, timeout=0.3)
    s.dtr = False
    s.rts = False
    return s


def find():
    """(port, joined) for the first USB device that boots like a Tokki."""
    for port in sorted(glob.glob("/dev/cu.usbmodem*")):
        try:
            s = open_port(port)
        except (OSError, serial.SerialException):
            continue
        with s:
            boot = read_for(s, 6, stop=("Dashboard ready",))
            if not any("Dashboard ready" in l or l.startswith("wifi:") or l.startswith("BLE:") for l in boot):
                continue
            if any(l.startswith("wifi: not set up") for l in boot):
                return port, False
            more = read_for(s, 10, stop=("voice: waiting for", "wifi: not set up"))
            lines = boot + more
            if any(l.startswith("voice: waiting for") for l in lines):
                return port, True
            if any(l.startswith("wifi: joining") for l in lines):
                s.write(b"wifi\n")
                ans = read_for(s, 3, stop=("wifi: connected", "wifi: not connected"))
                return port, any(l == "wifi: connected" for l in ans)
            return port, False
    return None, False


def join(port):
    """Send the settings, then follow the board through its restart until it has an IP.

    New firmware restarts by itself after saving. Older firmware can freeze
    instead: then the settings are saved but it needs unplugging ("replug").
    """
    ssid, pw = os.environ.get("TOKKI_SSID", ""), os.environ.get("TOKKI_PASS", "")
    if not ssid:
        print("No Wi-Fi name given.")
        return 1
    s = open_port(port)
    read_for(s, 6, stop=("Dashboard ready",))
    s.reset_input_buffer()
    s.write(("wifi " + json.dumps({"ssid": ssid, "pass": pw}, separators=(",", ":")) + "\n").encode())
    saved, restarted, end = False, False, time.time() + 40
    while time.time() < end:
        try:
            line = s.readline().decode(errors="replace").strip()
        except (OSError, serial.SerialException):
            # the USB port vanishes while the board restarts: reopen it
            restarted = True
            with contextlib.suppress(Exception):
                s.close()
            time.sleep(1)
            with contextlib.suppress(OSError, serial.SerialException):
                s = open_port(port)
            continue
        if not line:
            continue
        if line.startswith("wifi: config saved"):
            saved = True
        elif line.startswith("wifi: restarting"):
            restarted = True
        elif line.startswith("voice: waiting for"):
            print("joined")
            return 0
        elif "bad config" in line:
            break
    with contextlib.suppress(Exception):
        s.close()
    print("replug" if saved and not restarted else "failed")
    return 1


if __name__ == "__main__":
    if len(sys.argv) >= 2 and sys.argv[1] == "status":
        port, ok = find()
        print(f"{port} {'connected' if ok else 'not-connected'}" if port else "none")
    elif len(sys.argv) >= 3 and sys.argv[1] == "join":
        sys.exit(join(sys.argv[2]))
    else:
        sys.exit(__doc__)
