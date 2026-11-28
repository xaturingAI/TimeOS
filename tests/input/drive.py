#!/usr/bin/env python3
# Watch a QEMU serial log and act on the test's requests through the QEMU
# monitor: "L36 SENDKEY" types the key a, "L36 SENDMOUSE" moves the mouse
# right and down and clicks the left button. Stops at "L36 DONE", at a
# bugcheck, or after the timeout.
# Usage: drive.py SERIAL_LOG MONITOR_PORT TIMEOUT_SECONDS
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
    if "L36 SENDKEY" in text and "key" not in done:
        done.add("key")
        time.sleep(0.5)
        monitor("sendkey a")
    if "L36 SENDMOUSE" in text and "mouse" not in done:
        done.add("mouse")
        time.sleep(0.5)
        monitor("mouse_move 20 10", "mouse_move 20 10", "mouse_button 1", "mouse_button 0")
    if "L36 DONE" in text or "Fatal System Error" in text or "Entered debugger" in text \
            or "Kernel panic" in text:
        break
    time.sleep(0.5)
time.sleep(1)
