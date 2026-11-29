# Toward KDE (docs/design/linux-drm.md step 4 and 5): Mesa's software
# renderer (llvmpipe) through GBM on /dev/dri/card0, then KWin's Wayland
# compositor on the DRM device as root (KWin's no-logind session), with a
# client window. A probe as much as a test: every step logs what it saw so
# the next missing piece shows up. "SHOT <name>" lines take screendumps.
# Needs internet on the host and a UEFI boot.
# Run by tests/alpine/run.sh --script kde.sh --mem 8192 --timeout 3600 --uefi
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALM ok $1"; }
bad() { fail=$((fail + 1)); echo "ALM FAIL $1 got=[$2]"; }
one() { tr '\n' ' ' | head -c 900; }
logf() { grep -v '^$' "$1" 2>/dev/null | head -"${2:-40}" | sed "s/^/ALM log $3: /"; }
echo "ALM BEGIN"
alpine true 2>/dev/null
sed 's/^/ALM log repositories: /' /alpine/etc/apk/repositories
grep -q '/community' /alpine/etc/apk/repositories ||
    sed -n 's#/main$#/community#p' /alpine/etc/apk/repositories >> /alpine/etc/apk/repositories

got=$(apk add eudev dbus mesa-dri-gallium mesa-gbm mesa-egl mesa-gles kmscube mesa-utils \
      weston weston-backend-drm weston-shell-desktop weston-clients weston-terminal 2>&1); rc=$?
[ $rc = 0 ] && ok apk-mesa || bad apk-mesa "rc=$rc $(echo "$got" | grep -i -E 'error|warn' | one)"

if [ -z "$(pidof udevd)" ]; then
    alpine /sbin/udevd --daemon --resolve-names=never > /tmp/udevd.out 2>&1
    sleep 2
fi
alpine udevadm trigger --action=add > /dev/null 2>&1
alpine udevadm settle --timeout=30 > /dev/null 2>&1

mkdir -p /alpine/run/wl
chmod 700 /alpine/run/wl
E='XDG_RUNTIME_DIR=/run/wl LIBSEAT_BACKEND=noop EGL_LOG_LEVEL=debug MESA_DEBUG=1 LIBGL_DEBUG=verbose'

# 1. GBM + EGL + GLES on the KMS device, no compositor.
tasks() {
    for t in /proc/$1/task/*; do
        echo "ALM log $2 task ${t##*/}: $(cut -d' ' -f2-3 "$t/stat" 2>/dev/null) $(grep -E '^(SigPnd|ShdPnd|SigBlk)' "$t/status" 2>/dev/null | tr '\n' ' ')"
    done
}
for round in 1 2 3; do
    alpine sh -c "sleep 600 | env $E kmscube -D /dev/dri/card0 > /tmp/kmscube.log 2>&1 & echo \$! > /tmp/kmscube.pid"
    sleep 6
    [ $round = 1 ] && echo "ALM SHOT kmscube"
    sleep 2
    kpid=$(cat /alpine/tmp/kmscube.pid 2>/dev/null)
    if [ -n "$kpid" ] && kill -0 "$kpid" 2>/dev/null; then ok kmscube-ran-$round; else bad kmscube-ran-$round "$(tail -12 /alpine/tmp/kmscube.log | one)"; fi
    echo "ALM log kmscube threads: $(ls /proc/$kpid/task 2>/dev/null | wc -l)"
    kill -TERM "$kpid" 2>/dev/null
    i=0
    while [ $i -lt 10 ] && kill -0 "$kpid" 2>/dev/null; do sleep 1; i=$((i + 1)); done
    if kill -0 "$kpid" 2>/dev/null; then
        bad kmscube-sigterm-$round "still there after 10 s"
        tasks "$kpid" after-term
        kill -KILL "$kpid" 2>/dev/null
        i=0
        while [ $i -lt 10 ] && kill -0 "$kpid" 2>/dev/null; do sleep 1; i=$((i + 1)); done
        if kill -0 "$kpid" 2>/dev/null; then bad kmscube-sigkill-$round "still there"; tasks "$kpid" after-kill; else ok kmscube-sigkill-$round; fi
    else
        ok kmscube-sigterm-$round
    fi
done
logf /alpine/tmp/kmscube.log 40 kmscube

# 2. Weston with the GL renderer and an EGL client.
alpine sh -c "cd /tmp && env $E WAYLAND_DISPLAY=wayland-1 weston --backend=drm --renderer=gl --socket=wayland-1 \
    --idle-time=0 --log=/tmp/weston-gl.log > /tmp/weston-gl.out 2>&1 & echo \$! > /tmp/weston.pid"
i=0
while [ $i -lt 40 ] && [ ! -S /alpine/run/wl/wayland-1 ]; do sleep 1; i=$((i + 1)); done
[ -S /alpine/run/wl/wayland-1 ] && ok weston-gl-socket || bad weston-gl-socket "$(tail -15 /alpine/tmp/weston-gl.log | one)"
grep -q -i "renderer: gl\|GL renderer\|EGL version" /alpine/tmp/weston-gl.log && ok weston-gl-renderer \
    || bad weston-gl-renderer "$(grep -i -E 'egl|gl|render' /alpine/tmp/weston-gl.log | head -12 | one)"
alpine sh -c "env $E WAYLAND_DISPLAY=wayland-1 weston-simple-egl > /tmp/egl.log 2>&1 & echo \$! > /tmp/egl.pid"
sleep 6
pid=$(cat /alpine/tmp/egl.pid 2>/dev/null)
if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then ok simple-egl-running; else bad simple-egl-running "$(one < /alpine/tmp/egl.log)"; fi
echo "ALM SHOT weston-simple-egl"
sleep 3
kill "$pid" 2>/dev/null
kill "$(cat /alpine/tmp/weston.pid)" 2>/dev/null
sleep 4
logf /alpine/tmp/weston-gl.log 50 weston-gl
logf /alpine/tmp/egl.log 20 simple-egl
rm -f /alpine/run/wl/wayland-1 /alpine/run/wl/wayland-1.lock

# 3. KWin (Plasma's compositor) on the DRM device.
apk add kwin qt6-qtwayland xkeyboard-config > /tmp/apk-kwin.log 2>&1 &
apkpid=$!
i=0
while [ $i -lt 600 ] && kill -0 $apkpid 2>/dev/null; do sleep 2; i=$((i + 2)); done
if kill -0 $apkpid 2>/dev/null; then
    bad apk-kwin "still running after 600 s: $(tail -3 /tmp/apk-kwin.log | one)"
    for d in /proc/[0-9]*; do
        echo "ALM log ps ${d#/proc/}: $(cut -d' ' -f2-5 $d/stat 2>/dev/null) threads=$(ls $d/task 2>/dev/null | wc -l) $(tr '\0' ' ' < $d/cmdline 2>/dev/null | cut -c1-120)"
    done
    ls -l /proc/$apkpid/fd 2>/dev/null | sed 's/^/ALM log apk fd: /'
    kill -9 $apkpid
    wait $apkpid
else
    wait $apkpid; rc=$?
    [ $rc = 0 ] && ok apk-kwin || bad apk-kwin "rc=$rc $(tail -8 /tmp/apk-kwin.log | one)"
fi
mkdir -p /alpine/run/dbus
[ -S /alpine/run/dbus/system_bus_socket ] || alpine dbus-daemon --system --fork > /dev/null 2>&1
K="$E QT_LOGGING_RULES='kwin_*.debug=true;qt.qpa.*=true'"
alpine sh -c "cd /tmp && env $K dbus-run-session -- kwin_wayland --drm --no-lockscreen --no-global-shortcuts \
    --socket wayland-2 > /tmp/kwin.log 2>&1 & echo \$! > /tmp/kwin.pid"
i=0
while [ $i -lt 90 ] && [ ! -S /alpine/run/wl/wayland-2 ]; do sleep 1; i=$((i + 1)); done
[ -S /alpine/run/wl/wayland-2 ] && ok kwin-socket || bad kwin-socket "$(tail -15 /alpine/tmp/kwin.log | one)"
sleep 8
[ -n "$(pidof kwin_wayland)" ] && ok kwin-alive || bad kwin-alive "$(tail -15 /alpine/tmp/kwin.log | one)"
echo "ALM SHOT kwin"
alpine sh -c "env $E WAYLAND_DISPLAY=wayland-2 weston-simple-egl > /tmp/kegl.log 2>&1 & echo \$! > /tmp/kegl.pid"
alpine sh -c "env $E WAYLAND_DISPLAY=wayland-2 weston-terminal > /tmp/kterm.log 2>&1 & echo \$! > /tmp/kterm.pid"
sleep 10
pid=$(cat /alpine/tmp/kegl.pid 2>/dev/null)
if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then ok kwin-client-egl; else bad kwin-client-egl "$(one < /alpine/tmp/kegl.log)"; fi
tpid=$(cat /alpine/tmp/kterm.pid 2>/dev/null)
if [ -n "$tpid" ] && kill -0 "$tpid" 2>/dev/null; then ok kwin-client-shm; else bad kwin-client-shm "$(one < /alpine/tmp/kterm.log)"; fi
echo "ALM SHOT kwin-clients"
sleep 3
kill "$pid" "$tpid" 2>/dev/null
kill "$(pidof kwin_wayland)" 2>/dev/null
sleep 5
[ -z "$(pidof kwin_wayland)" ] && ok kwin-exit || bad kwin-exit "$(pidof kwin_wayland)"
echo "ALM SHOT nt-desktop-back"
sleep 2
grep -v -i "debug: \[\|qt.qpa.*wayland.*event" /alpine/tmp/kwin.log | head -120 | sed 's/^/ALM log kwin: /'
echo "ALM DONE pass=$pass fail=$fail"
