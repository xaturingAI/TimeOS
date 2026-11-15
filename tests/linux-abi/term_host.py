#!/usr/bin/env python3
"""Reference for tests/linux-abi/term_script.txt on real Linux.

Runs `busybox sh` (interactive, job control on) in a pseudo-terminal inside
a throwaway bubblewrap root, types the script into it with the same rules as
tmterm --script (base/applications/tmterm/tmterm.c), and prints what the
terminal shows, one line per line, control characters as \\xNN.

Usage: tests/linux-abi/term_host.py /path/to/static/busybox [script]
Needs: bwrap.
"""
import os, pty, select, shutil, struct, sys, tempfile, termios, fcntl, time

HERE = os.path.dirname(os.path.abspath(__file__))
busybox = sys.argv[1]
script = sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, "term_script.txt")

root = tempfile.mkdtemp()
try:
    for d in ("bin", "etc", "tmp", "proc", "dev", "usr/bin", "sbin", "usr/sbin"):
        os.makedirs(os.path.join(root, d), exist_ok=True)
    shutil.copy(busybox, os.path.join(root, "bin/busybox"))
    os.chmod(os.path.join(root, "bin/busybox"), 0o755)
    with open(os.path.join(root, "etc/passwd"), "w") as f:
        f.write("root:x:0:0:root:/root:/bin/sh\n")

    pid, master = pty.fork()
    if pid == 0:
        os.execvp("bwrap", ["bwrap", "--bind", root, "/", "--proc", "/proc", "--dev", "/dev",
                            "--unshare-all", "--uid", "0", "--gid", "0", "--hostname", "timeos",
                            "--clearenv", "--setenv", "PATH", "/bin:/usr/bin:/sbin:/usr/sbin",
                            "--setenv", "TERM", "linux", "--setenv", "HOME", "/", "--chdir", "/",
                            "/bin/busybox", "sh", "-c",
                            "/bin/busybox --install /bin && exec /bin/sh -i"])
    fcntl.ioctl(master, termios.TIOCSWINSZ, struct.pack("HHHH", 25, 80, 0, 0))

    line = bytearray()
    def show(data):
        global line
        for c in data:
            if c == 10:
                print("TMTERM| " + line.decode("latin-1")); line = bytearray()
            elif c == 13:
                pass
            elif c < 32 or c == 127:
                line += ("\\x%02x" % c).encode()
            else:
                line.append(c)
            if c == 0x6E and line.endswith(b"\\x1b[6n"):
                os.write(master, b"\x1b[1;%dR" % (len(line) - 7 + 1))

    def pump(timeout):
        r, _, _ = select.select([master], [], [], timeout / 1000)
        if not r:
            return 0
        try:
            data = os.read(master, 4096)
        except OSError:
            return 0
        show(data)
        return len(data)

    while pump(1500): pass
    for raw in open(script, encoding="latin-1"):
        raw = raw.rstrip("\r\n")
        if raw.startswith("@wait "):
            end = time.time() + int(raw[6:]) / 1000
            while time.time() < end: pump(50)
            continue
        enter = True
        if raw.endswith("\\"):
            raw = raw[:-1]; enter = False
        out = bytearray(); i = 0
        while i < len(raw):
            if raw[i] == "^" and i + 1 < len(raw) and raw[i + 1] == "?":
                out.append(0x7F); i += 2
            elif raw[i] == "^" and i + 1 < len(raw) and "@" <= raw[i + 1] <= "_":
                out.append(ord(raw[i + 1]) - 64); i += 2
            else:
                out += raw[i].encode("latin-1"); i += 1
        if enter: out.append(13)
        os.write(master, bytes(out))
        while pump(300): pass
    deadline = time.time() + 10
    status = None
    while time.time() < deadline:
        pump(100)
        done, st = os.waitpid(pid, os.WNOHANG)
        if done:
            status = os.waitstatus_to_exitcode(st); break
    if line: print("TMTERM| " + line.decode("latin-1"))
    print("TMTERM: end, exit code %s" % status)
finally:
    shutil.rmtree(root, ignore_errors=True)
