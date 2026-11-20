#!/usr/bin/env bash
# Networking steps 1 and 2 (docs/design/linux-net.md) on TimeOS in QEMU:
# l19_inet.c (UDP), l20_tcp.c (TCP), DNS through the generated
# /etc/resolv.conf, and busybox wget from a small HTTP server started here on
# 127.0.0.1:18080 (the guest reaches it as 10.0.2.2:18080). The l19 and l20
# binaries are the same ones that pass on real Linux.
# With --alpine DIR (tests/linux-abi/alpine_fetch.sh DIR) and --mirror DIR
# (tests/net/alpine_mirror_fetch.sh DIR) it also runs apk_net.sh: Alpine's apk
# installing packages from an HTTP repository on the host.
# Usage: tests/net/inet_run.sh [--model e1000e|virtio-net-pci] [--out DIR] [--busybox PATH]
#                              [--alpine DIR --mirror DIR]
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${TMPDIR:-/tmp}/timeos-inet"
MODEL=e1000e
BUSYBOX="$ROOT/output-Clang-amd64-debug/linuxbase/busybox-1.35.0/busybox"
ALPINE=""
MIRROR=""
while [ $# -gt 0 ]; do
    case "$1" in
        --model) MODEL="$2"; shift 2 ;;
        --out) OUT="$2"; shift 2 ;;
        --busybox) BUSYBOX="$2"; shift 2 ;;
        --alpine) ALPINE="$2"; shift 2 ;;
        --mirror) MIRROR="$2"; shift 2 ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
mkdir -p "$OUT/bin" "$OUT/www"
CFLAGS=(-nostdlib -static -fno-pie -no-pie -fno-stack-protector -fno-builtin -O2)
gcc "${CFLAGS[@]}" -o "$OUT/bin/l19inet.exe" "$ROOT/tests/linux-abi/l19_inet.c"
gcc "${CFLAGS[@]}" -o "$OUT/bin/l20tcp.exe" "$ROOT/tests/linux-abi/l20_tcp.c"
cp "$BUSYBOX" "$OUT/bin/busybox.exe"
echo "hello-from-the-host" > "$OUT/www/hello.txt"
head -c 1048576 /dev/urandom > "$OUT/www/big.bin"
WANT="$(sha256sum "$OUT/www/big.bin" | cut -d' ' -f1)"
cp "$HERE/apk_net.sh" "$OUT/www/apk_net.sh"
if [ -n "$ALPINE" ] && [ -n "$MIRROR" ]; then
    cp "$ALPINE/minirootfs.tar.gz" "$ALPINE/apk-tools-static.apk" "$OUT/www/"
    cp -r "$MIRROR/alpine" "$OUT/www/"
fi
python3 -I -m http.server 18080 --bind 127.0.0.1 --directory "$OUT/www" > "$OUT/http.log" 2>&1 &
HPID=$!
trap 'kill $HPID 2>/dev/null || true' EXIT
"$HERE/run.sh" --timeout 600 --model "$MODEL" --out "$OUT/vm" --launcher "$HERE/inet_launcher.cmd" \
    --add "$OUT/bin/l19inet.exe" --add "$OUT/bin/l20tcp.exe" --add "$OUT/bin/busybox.exe" > "$OUT/run.log" 2>&1 || true
LOG="$OUT/vm/serial.log"
STATUS=0
rc() { grep -a "TMNET_RC $1 " "$LOG" | sed 's/.*TMNET_RC [^ ]* //' | tr -d '\r' | head -1; }
step() {  # name, wanted exit code, text that must appear after the step (optional)
    local got; got="$(rc "$1")"
    if [ "$got" != "$2" ]; then echo "FAIL $1: exit code '${got:-none}', wanted $2"; STATUS=1; return; fi
    local text; text="$(sed -n "/TMNET_STEP $1/,/TMNET_RC $1 /p" "$LOG")"
    if [ -n "${3:-}" ] && ! grep -aqF -- "$3" <<< "$text"; then
        echo "FAIL $1: '$3' not in the output"; STATUS=1; return
    fi
    echo "ok   $1"
}
grep -aq 'Fatal System Error\|Entered debugger' "$LOG" && { echo "FAIL: the kernel crashed (see $LOG)"; exit 2; }
for t in L19 L20; do
    grep -a "\[TTY\] $t FAIL" -A1 "$LOG" | sed 's/^\[[^]]*\] //' | paste - - | sed 's/^/     /' || true
done
step l19inet 0
step l20tcp 0
step nslookup-server 0 "Address: "
step nslookup-resolv.conf 0 "Address: "
step hosts 0
step wget-small 0 "hello-from-the-host"
step wget-big 0 "$WANT"
step wget-refused 1
step program-writes-resolv.conf 0 "written by a program"
step resolv.conf-kept 0 "written by a program"
if [ -n "$ALPINE" ] && [ -n "$MIRROR" ]; then
    grep -a "\[TTY\] APN FAIL" "$LOG" | sed 's/^\[[^]]*\] /     /' || true
    step apk-net 0 "APN DONE pass=12 fail=0"
fi
grep -a "TMABI LINUX: .*refused\|mapped to -EIO\|Unknown syscall" "$LOG" | sed 's/^\[[^]]*\] ([^)]*) //' | sort | uniq -c | sed 's/^/note:/' || true
[ $STATUS -eq 0 ] && echo "RESULT: PASS" || echo "RESULT: FAIL (serial log: $LOG)"
exit $STATUS
