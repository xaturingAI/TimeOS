#!/usr/bin/env python3
# Watch a QEMU serial log; for each line containing "SHOT <name>" take a QEMU
# screendump to OUT_DIR/<name>.ppm and print "SHOT <name> centre=<rrggbb>";
# for each "KEY <name> <qemu keys> [hold ms]" type the keys once (QEMU
# sendkey, for example ctrl-alt-f2) and print "KEY <name> sent".
# TM_BOOT_ENTRY=N: when the boot loader starts, press Down N times and Enter
# (choose the boot menu entry). TM_SHOT_ON="pattern=name=seconds;...": take
# screendump <name> that many seconds after <pattern> appears in the log.
# Runs until the QEMU process is gone.
# Usage: shot.py SERIAL_LOG MONITOR_PORT OUT_DIR QEMU_PID
import os
import re
import socket
import sys
import time

log, port, outdir, qpid = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
done = set()
mon = None
boot_entry = int(os.environ.get("TM_BOOT_ENTRY", "0") or 0)
shot_on = []
for item in filter(None, os.environ.get("TM_SHOT_ON", "").split(";")):
    pattern, sname, delay = item.split("=")
    shot_on.append([pattern, sname, float(delay), None])


def take(name):
    global mon
    path = os.path.join(outdir, name + ".ppm")
    try:
        if mon is None:
            mon = socket.create_connection(("127.0.0.1", port))
        mon.sendall(f"screendump {path}\n".encode())
        time.sleep(1.5)
        with open(path, "rb") as f:
            data = f.read()
        m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+(\d+)\s", data)
        w, h = int(m.group(1)), int(m.group(2))
        off = m.end() + ((h // 2) * w + w // 2) * 3
        print(f"SHOT {name} centre={data[off:off + 3].hex()} size={w}x{h} file={path}", flush=True)
    except Exception as e:
        print(f"SHOT {name} failed {e}", flush=True)
while os.path.exists(f"/proc/{qpid}"):
    try:
        with open(log, "rb") as f:
            text = f.read().decode("latin-1")
    except FileNotFoundError:
        text = ""
    uefi = "BdsDxe: starting" in text
    if boot_entry and "boot" not in done and (uefi or "BootMain() called" in text):
        done.add("boot")
        try:
            time.sleep(float(os.environ.get("TM_BOOT_DELAY", "1")))
            if mon is None:
                mon = socket.create_connection(("127.0.0.1", port))
            if uefi:
                mon.sendall(b"sendkey down\n")
                time.sleep(1)
            for _ in range(boot_entry):
                mon.sendall(b"sendkey down\n")
                time.sleep(0.3)
            mon.sendall(b"sendkey ret\n")
            print(f"BOOT entry {boot_entry} chosen", flush=True)
        except Exception as e:
            print(f"BOOT entry failed {e}", flush=True)
    for item in shot_on:
        if item[3] is None and item[0] in text:
            item[3] = time.time() + item[2]
        if item[3] is not None and item[3] is not True and time.time() >= item[3]:
            item[3] = True
            take(item[1])
    for name, keys, hold in re.findall(r"KEY ([A-Za-z0-9_-]+) ([a-z0-9-]+)(?: ([0-9]+))?", text):
        if "key:" + name in done:
            continue
        done.add("key:" + name)
        try:
            if mon is None:
                mon = socket.create_connection(("127.0.0.1", port))
            mon.sendall(f"sendkey {keys} {hold}\n".encode() if hold else f"sendkey {keys}\n".encode())
            time.sleep(0.5)
            print(f"KEY {name} sent {keys}", flush=True)
        except Exception as e:
            print(f"KEY {name} failed {e}", flush=True)
    for name in re.findall(r"SHOT ([A-Za-z0-9_-]+)", text):
        if name in done:
            continue
        done.add(name)
        path = os.path.join(outdir, name + ".ppm")
        try:
            if mon is None:
                mon = socket.create_connection(("127.0.0.1", port))
            mon.sendall(f"screendump {path}\n".encode())
            time.sleep(1.5)
            with open(path, "rb") as f:
                data = f.read()
            m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+(\d+)\s", data)
            w, h = int(m.group(1)), int(m.group(2))
            off = m.end() + ((h // 2) * w + w // 2) * 3
            print(f"SHOT {name} centre={data[off:off + 3].hex()} size={w}x{h} file={path}", flush=True)
        except Exception as e:
            print(f"SHOT {name} failed {e}", flush=True)
    time.sleep(0.5)
