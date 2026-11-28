# Sessions on virtual consoles (docs/design/linux-vt.md): Alpine's seatd
# and Weston (DRM backend, pixman) run as an ordinary user on console 2.
# "KEY <name> <keys>" lines make the harness type the keys through the
# QEMU monitor, "SHOT <name>" lines take screendumps:
#  - Ctrl+Alt+F1 is handled by Weston (libseat asks seatd, seatd switches
#    with VT_ACTIVATE and answers the release signal): the NT desktop is
#    back on console 1.
#  - Ctrl+Alt+F2 is handled by the kernel (console 1 is in K_UNICODE mode):
#    seatd gets the acquire signal, gives Weston its devices back, and
#    Weston is on the screen again.
# Needs internet on the host and a UEFI boot.
# Run by tests/alpine/run.sh --script seat.sh --mem 6144 --timeout 2400 --uefi
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALM ok $1"; }
bad() { fail=$((fail + 1)); echo "ALM FAIL $1 got=[$2]"; }
one() { tr '\n' ' ' | head -c 900; }
active() { cat /sys/class/tty/tty0/active 2>/dev/null; }
wait_active() {
    i=0
    while [ $i -lt "$2" ] && [ "$(active)" != "$1" ]; do sleep 1; i=$((i + 1)); done
    [ "$(active)" = "$1" ]
}
echo "ALM BEGIN"
alpine true 2>/dev/null
[ -c /dev/tty0 ] && [ -c /dev/tty2 ] && ok dev-tty || bad dev-tty "$(ls -la /dev/tty0 /dev/tty2 2>&1 | one)"
[ "$(active)" = tty1 ] && ok active-tty1 || bad active-tty1 "$(active)"
got=$(apk add eudev seatd weston weston-backend-drm weston-shell-desktop weston-clients libinput-tools 2>&1); rc=$?
[ $rc = 0 ] && ok apk-add || bad apk-add "rc=$rc $(echo "$got" | grep -i -E 'error|warn' | one)"

alpine /sbin/udevd --daemon --resolve-names=never > /tmp/udevd.out 2>&1
sleep 2
alpine udevadm trigger --action=add > /dev/null 2>&1
alpine udevadm settle --timeout=30 > /dev/null 2>&1

alpine chvt 2
wait_active tty2 10 && ok chvt-2 || bad chvt-2 "$(active)"

alpine sh -c 'getent group seat >/dev/null || addgroup -S seat; adduser -D -s /bin/sh tester; addgroup tester seat; addgroup tester video; addgroup tester input' > /tmp/user.out 2>&1
alpine sh -c 'mkdir -p /run/wl-tester && chown tester /run/wl-tester && chmod 700 /run/wl-tester'
got=$(alpine id tester 2>&1)
case "$got" in *seat*) ok user-tester ;; *) bad user-tester "$got $(one < /alpine/tmp/user.out)" ;; esac

alpine sh -c 'seatd -g seat -l debug > /tmp/seatd.log 2>&1 & echo $! > /tmp/seatd.pid'
i=0
while [ $i -lt 20 ] && [ ! -S /alpine/run/seatd.sock ]; do sleep 1; i=$((i + 1)); done
[ -S /alpine/run/seatd.sock ] && ok seatd-socket || bad seatd-socket "$(one < /alpine/tmp/seatd.log)"

E='XDG_RUNTIME_DIR=/run/wl-tester WAYLAND_DISPLAY=wayland-1 LIBSEAT_BACKEND=seatd'
alpine su -s /bin/sh tester -c "cd /tmp && env $E weston --backend=drm --renderer=pixman --socket=wayland-1 \
    --idle-time=0 --log=/tmp/weston-seat.log > /tmp/weston-seat.out 2>&1 & echo \$! > /tmp/weston-seat.pid"
i=0
while [ $i -lt 40 ] && [ ! -S /alpine/run/wl-tester/wayland-1 ]; do sleep 1; i=$((i + 1)); done
[ -S /alpine/run/wl-tester/wayland-1 ] && ok weston-socket \
    || bad weston-socket "$(tail -20 /alpine/tmp/weston-seat.log 2>/dev/null | one) $(one < /alpine/tmp/weston-seat.out) $(tail -20 /alpine/tmp/seatd.log | one)"
wpid=$(cat /alpine/tmp/weston-seat.pid 2>/dev/null)
sleep 3
got=$(grep '^Uid:' /proc/"$wpid"/status 2>/dev/null)
set -- $got
[ "$1" = Uid: ] && [ "$2" != 0 ] && [ "$3" != 0 ] && ok weston-not-root || bad weston-not-root "pid=$wpid $got"
grep -q "Seat opened with backend 'seatd'" /alpine/tmp/weston-seat.log && ok libseat-seatd \
    || bad libseat-seatd "$(head -20 /alpine/tmp/weston-seat.log | one)"
grep -q "Opened client" /alpine/tmp/seatd.log && ok seatd-client || bad seatd-client "$(tail -20 /alpine/tmp/seatd.log | one)"
echo "ALM SHOT seat-weston-vt2"
sleep 3

echo "ALM KEY to-nt ctrl-alt-f1"
wait_active tty1 20 && ok weston-switches-to-1 || bad weston-switches-to-1 "$(active) $(tail -12 /alpine/tmp/seatd.log | one)"
sleep 2
grep -q "Disabled client" /alpine/tmp/seatd.log && ok seatd-disabled-client || bad seatd-disabled-client "$(tail -15 /alpine/tmp/seatd.log | one)"
kill -0 "$wpid" 2>/dev/null && ok weston-alive-on-1 || bad weston-alive-on-1 "$(tail -10 /alpine/tmp/weston-seat.log | one)"
echo "ALM SHOT seat-nt-vt1"
sleep 3

echo "ALM KEY to-weston ctrl-alt-f2"
wait_active tty2 20 && ok kernel-switches-to-2 || bad kernel-switches-to-2 "$(active) $(tail -12 /alpine/tmp/seatd.log | one)"
sleep 3
[ "$(grep -c 'Opened client' /alpine/tmp/seatd.log)" -ge 2 ] && ok seatd-reopened-client || bad seatd-reopened-client "$(tail -15 /alpine/tmp/seatd.log | one)"
kill -0 "$wpid" 2>/dev/null && ok weston-alive-on-2 || bad weston-alive-on-2 "$(tail -10 /alpine/tmp/weston-seat.log | one)"
echo "ALM SHOT seat-weston-back"
sleep 3

kill "$wpid" 2>/dev/null
sleep 4
kill -0 "$wpid" 2>/dev/null && bad weston-exit "$wpid" || ok weston-exit
echo "ALM SHOT seat-weston-gone"
sleep 3
kill "$(cat /alpine/tmp/seatd.pid)" 2>/dev/null
sleep 1
alpine chvt 1
wait_active tty1 10 && ok back-to-1 || bad back-to-1 "$(active)"
sed 's/^/ALM seatd /' /alpine/tmp/seatd.log | tail -40
grep -i -E "seat|session|drm|activ|vt|error|fail" /alpine/tmp/weston-seat.log | head -40 | sed 's/^/ALM log /'
alpine udevadm control --exit > /dev/null 2>&1
echo "ALM DONE pass=$pass fail=$fail"
