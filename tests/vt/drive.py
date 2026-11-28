#!/usr/bin/env python3
# Watch a QEMU serial log and act on the test's requests through the QEMU
# monitor: "L39 SENDKEY <keys>" and "L39 SENDKEY2 <keys>" type the QEMU
# key combination once each. Stops at "L39 DONE", at a bugcheck, or after
# the timeout.
# Usage: drive.py SERIAL_LOG MONITOR_PORT TIMEOUT_SECONDS
import re
import socket
import sys
import time

log, port, timeout = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
end = time.time() + timeout
done = set()
mon = None


def monitor(*commands):
    global mon
    if mon is None:
        mon = socket.create_connection(("127.0.0.1", port))
    for c in commands:
        mon.sendall(c.encode() + b"\n")
        time.sleep(0.3)


while time.time() < end:
    try:
        with open(log, "rb") as f:
            text = f.read().decode("latin-1")
    except FileNotFoundError:
        text = ""
    for m in re.finditer(r"L39 (SENDKEY2?) ([a-z0-9-]+)", text):
        if m.group(1) not in done:
            done.add(m.group(1))
            time.sleep(0.5)
            monitor("sendkey " + m.group(2))
    if "L39 DONE" in text or "Fatal System Error" in text or "Entered debugger" in text \
            or "Kernel panic" in text:
        break
    time.sleep(0.5)
time.sleep(1)
