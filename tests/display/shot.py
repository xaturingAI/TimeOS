#!/usr/bin/env python3
# Watch a QEMU serial log; for each line containing "SHOT <name>" take a QEMU
# screendump to OUT_DIR/<name>.ppm and print "SHOT <name> centre=<rrggbb>".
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
while os.path.exists(f"/proc/{qpid}"):
    try:
        with open(log, "rb") as f:
            text = f.read().decode("latin-1")
    except FileNotFoundError:
        text = ""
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
