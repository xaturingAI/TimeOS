#!/usr/bin/env python3
# Watch a QEMU serial log; on each TAG + " SCREEN rrggbb" line take a QEMU
# screendump and check that the centre and a corner pixel have that colour.
# "<TAG> SCREENNOT rrggbb" checks the centre no longer has that colour.
# Prints "<TAG> SCREENCHECK <rrggbb> ok|bad <seen>" lines. Stops at
# "<TAG> DONE", a bugcheck, a kernel panic or the timeout.
# Usage: drive.py SERIAL_LOG MONITOR_PORT TIMEOUT_SECONDS OUT_DIR [QEMU_PID]
import os
import re
import socket
import sys
import time
TAG = os.environ.get("TM_DISPLAY_TAG", "L37")

log, port, timeout, outdir = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
end = time.time() + timeout
seen = 0
mon = None


def monitor(command):
    global mon
    if mon is None:
        mon = socket.create_connection(("127.0.0.1", port))
    mon.sendall(command.encode() + b"\n")
    time.sleep(1.0)


def pixel(path, x, y):
    with open(path, "rb") as f:
        data = f.read()
    m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+(\d+)\s", data)
    w, h = int(m.group(1)), int(m.group(2))
    off = m.end() + (y * w + x) * 3
    return w, h, data[off:off + 3].hex()


while time.time() < end:
    if os.path.exists("/proc") and len(sys.argv) > 5 and not os.path.exists(f"/proc/{sys.argv[5]}"):
        print(TAG + " QEMU exited", flush=True)
        break
    try:
        with open(log, "rb") as f:
            text = f.read().decode("latin-1")
    except FileNotFoundError:
        text = ""
    found = re.findall(TAG + r" SCREEN(NOT)? ([0-9a-f]{6})", text)
    while seen < len(found):
        negate, color = found[seen]
        seen += 1
        path = os.path.join(outdir, f"screen{seen}.ppm")
        monitor(f"screendump {path}")
        for _ in range(20):
            if os.path.exists(path) and os.path.getsize(path) > 100:
                break
            time.sleep(0.2)
        try:
            w, h, _ = pixel(path, 0, 0)
            w, h, centre = pixel(path, w // 2, h // 2)
            _, _, corner = pixel(path, 5, 5)
            ok = (centre == color and corner == color) if not negate else (centre != color)
            word = "not " + color if negate else color
            print(f"{TAG} SCREENCHECK {word} {'ok' if ok else 'bad'} centre={centre} corner={corner} size={w}x{h}", flush=True)
        except Exception as e:
            print(f"{TAG} SCREENCHECK {color} bad error={e}", flush=True)
    if TAG + " DONE" in text or "Fatal System Error" in text or "Entered debugger" in text or "Kernel panic" in text:
        break
    time.sleep(0.3)
