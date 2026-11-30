#!/usr/bin/env python3
"""Send Wi-Fi settings to Claude Tokki over USB serial (Hi Claude needs Wi-Fi).

The password is typed at a hidden prompt and never echoed by the board.
2.4 GHz networks only.

    wifi_setup.py --port /dev/cu.usbmodem1101 [--ssid NAME]

--ssid defaults to the network this Mac is on. Give --port explicitly: other
boards (the traffic light) also show up as /dev/cu.usbmodem*.
"""
import argparse
import getpass
import json
import re
import subprocess
import sys
import time

import serial


def current_ssid() -> str | None:
    try:
        out = subprocess.run(["ipconfig", "getsummary", "en0"], capture_output=True, text=True).stdout
    except OSError:
        return None
    m = re.search(r"^\s*SSID : (.+)$", out, re.M)
    ssid = m.group(1).strip() if m else ""
    return ssid if ssid and ssid != "<redacted>" else None   # recent macOS hides it


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--ssid")
    a = ap.parse_args()
    ssid = a.ssid or current_ssid()
    if not ssid:
        ssid = input("Wi-Fi name: ").strip()
    pw = getpass.getpass(f"Password for {ssid}: ")

    s = serial.Serial(a.port, 115200, timeout=0.3)
    s.dtr = False
    s.rts = False
    time.sleep(2.5)            # opening the port may reset the board
    s.reset_input_buffer()
    s.write(("wifi " + json.dumps({"ssid": ssid, "pass": pw}, separators=(",", ":")) + "\n").encode())
    end = time.time() + 25
    joined = False
    while time.time() < end:
        line = s.readline().decode(errors="replace").strip()
        if line.startswith("wifi:"):
            print(line)
        if line.startswith("voice: waiting for hiclaude at"):
            print("Joined. " + line)
            joined = True
            break
        if "bad config" in line:
            break
    if not joined:
        print("No IP after 25 s: check the password and that the network is 2.4 GHz.")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
