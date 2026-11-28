# Wayland on the screen (docs/design/linux-drm.md step 2): Alpine's
# unchanged Weston with its DRM backend and the pixman renderer on
# /dev/dri/card0 (the UEFI frame buffer), input from /dev/input through
# libinput and udev, run as root with libseat's noop backend (no seat
# manager yet). weston-simple-shm draws a window; "SHOT <name>" lines make
# the harness take QEMU screendumps; when Weston exits the NT desktop
# comes back. Needs internet on the host and a UEFI boot.
# Run by tests/alpine/run.sh --script wayland-drm.sh --mem 6144 --timeout 2400 --uefi
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALM ok $1"; }
bad() { fail=$((fail + 1)); echo "ALM FAIL $1 got=[$2]"; }
one() { tr '\n' ' ' | head -c 900; }
echo "ALM BEGIN"
alpine true 2>/dev/null
[ -c /dev/dri/card0 ] && ok dev-dri-card0 || bad dev-dri-card0 "$(ls -la /dev/dri 2>&1 | one)"
got=$(apk add eudev weston weston-backend-drm weston-shell-desktop weston-clients weston-terminal \
      wayland-utils libinput-tools 2>&1); rc=$?
[ $rc = 0 ] && ok apk-add || bad apk-add "rc=$rc $(echo "$got" | grep -i -E 'error|warn' | one)"

alpine /sbin/udevd --daemon --resolve-names=never > /tmp/udevd.out 2>&1
sleep 2
alpine udevadm trigger --action=add > /dev/null 2>&1
alpine udevadm settle --timeout=30 > /dev/null 2>&1
got=$(alpine udevadm info --query=property --name=/dev/dri/card0 2>&1)
case "$got" in *SUBSYSTEM=drm*) ok udev-drm ;; *) bad udev-drm "$(echo "$got" | one)" ;; esac

mkdir -p /alpine/run/wl /alpine/tmp/.X11-unix
chmod 700 /alpine/run/wl
chmod 1777 /alpine/tmp/.X11-unix
E='XDG_RUNTIME_DIR=/run/wl WAYLAND_DISPLAY=wayland-1 LIBSEAT_BACKEND=noop'
alpine sh -c "cd /tmp && env $E weston --backend=drm --renderer=pixman --socket=wayland-1 --idle-time=0 --debug \
    --log=/tmp/weston.log > /tmp/weston.out 2>&1 & echo \$! > /tmp/weston.pid"
i=0
while [ $i -lt 40 ] && [ ! -S /alpine/run/wl/wayland-1 ]; do sleep 1; i=$((i + 1)); done
[ -S /alpine/run/wl/wayland-1 ] && ok weston-socket || bad weston-socket "$(tail -20 /alpine/tmp/weston.log 2>/dev/null | one) $(one < /alpine/tmp/weston.out)"
sleep 3
kill -0 "$(cat /alpine/tmp/weston.pid)" 2>/dev/null && ok weston-alive || bad weston-alive "$(tail -15 /alpine/tmp/weston.log | one)"
grep -q "DRM backend\|drm-backend\|Loading module '/usr/lib/libweston-14/drm-backend.so'" /alpine/tmp/weston.log && ok weston-drm-backend \
    || bad weston-drm-backend "$(head -30 /alpine/tmp/weston.log | one)"

got=$(alpine env $E wayland-info 2>&1)
case "$got" in *wl_output*) ok wayland-info-output ;; *) bad wayland-info-output "$(echo "$got" | one)" ;; esac
case "$got" in *1280*800*) ok output-1280x800 ;; *) bad output-1280x800 "$(echo "$got" | grep -i -A8 wl_output | one)" ;; esac
case "$got" in *wl_seat*) ok wayland-info-seat ;; *) bad wayland-info-seat "$(echo "$got" | one)" ;; esac
echo "ALM SHOT weston-desktop"
sleep 3

alpine sh -c "env $E weston-simple-shm > /tmp/shm.log 2>&1 & echo \$! > /tmp/shm.pid"
sleep 5
pid=$(cat /alpine/tmp/shm.pid 2>/dev/null)
if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then ok simple-shm-running; else bad simple-shm-running "$(one < /alpine/tmp/shm.log)"; fi
echo "ALM SHOT weston-simple-shm"
sleep 3
alpine sh -c "env $E weston-terminal > /tmp/term.log 2>&1 & echo \$! > /tmp/term.pid"
sleep 6
tpid=$(cat /alpine/tmp/term.pid 2>/dev/null)
if [ -n "$tpid" ] && kill -0 "$tpid" 2>/dev/null; then ok weston-terminal-running; else bad weston-terminal-running "$(one < /alpine/tmp/term.log)"; fi
echo "ALM SHOT weston-terminal"
sleep 3

kill "$pid" "$tpid" 2>/dev/null
kill "$(cat /alpine/tmp/weston.pid)" 2>/dev/null
sleep 4
[ -z "$(pidof weston)" ] && ok weston-exit || bad weston-exit "$(pidof weston)"
echo "ALM SHOT nt-desktop-back"
sleep 3
grep -i -E "drm|kms|output|head|error|fail|warn|libinput|seat|input device" /alpine/tmp/weston.log | head -60 | sed 's/^/ALM log /'
alpine udevadm control --exit > /dev/null 2>&1
echo "ALM DONE pass=$pass fail=$fail"
