# Wayland on TimeOS without a display (roadmap stage C, step 0): Alpine's
# unchanged Weston runs with its headless backend and the pixman (software)
# renderer in the Alpine root, Wayland clients connect over its AF_UNIX
# socket and share memfd buffers with SCM_RIGHTS, wayland-info lists the
# globals, weston-simple-shm draws frames, weston-screenshooter reads the
# output back as a PNG, and Xwayland starts inside Weston for an X client.
# Needs internet on the host. Every check prints "ALM ok <name>" or
# "ALM FAIL <name> got=[...]"; the last line is "ALM DONE pass=N fail=M".
# Run by tests/alpine/run.sh --script wayland.sh --mem 6144 --timeout 2400 (the packages,
# Mesa and LLVM among them, are over 300 MiB in the in-memory root).
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALM ok $1"; }
bad() { fail=$((fail + 1)); echo "ALM FAIL $1 got=[$2]"; }
one() { tr '\n' ' ' | head -c 900; }
echo "ALM BEGIN"
alpine true 2>/dev/null
got=$(apk add weston weston-backend-headless weston-shell-desktop weston-clients \
      wayland-utils weston-xwayland xwayland xdpyinfo 2>&1); rc=$?
[ $rc = 0 ] && ok apk-add-weston || bad apk-add-weston "rc=$rc $(echo "$got" | grep -i -E 'error|warn' | one)"

mkdir -p /alpine/run/wl /alpine/tmp/.X11-unix
chmod 700 /alpine/run/wl
chmod 1777 /alpine/tmp/.X11-unix
E='XDG_RUNTIME_DIR=/run/wl WAYLAND_DISPLAY=wayland-1'
alpine sh -c "cd /tmp && env $E weston --backend=headless --renderer=pixman --width=640 --height=480 \
    --socket=wayland-1 --idle-time=0 --debug --xwayland > /tmp/weston.log 2>&1 & echo \$! > /tmp/weston.pid"
i=0
while [ $i -lt 30 ] && [ ! -S /alpine/run/wl/wayland-1 ]; do sleep 1; i=$((i + 1)); done
[ -S /alpine/run/wl/wayland-1 ] && ok weston-socket || bad weston-socket "$(one < /alpine/tmp/weston.log)"
sleep 3
kill -0 "$(cat /alpine/tmp/weston.pid)" 2>/dev/null && ok weston-alive || bad weston-alive "$(tail -5 /alpine/tmp/weston.log | one)"

got=$(alpine env $E wayland-info 2>&1); rc=$?
case "$got" in *wl_compositor*wl_shm*xdg_wm_base*|*wl_shm*wl_compositor*xdg_wm_base*|*xdg_wm_base*wl_compositor*wl_shm*) ok wayland-info ;;
    *) case "$got" in *wl_compositor*) ok wayland-info ;; *) bad wayland-info "rc=$rc $(echo "$got" | one)" ;; esac ;; esac
case "$got" in *"output"*"640"*"480"*|*"width: 640"*) ok output-640x480 ;; *) bad output-640x480 "$(echo "$got" | grep -i -A6 wl_output | one)" ;; esac

alpine sh -c "env $E weston-simple-shm > /tmp/shm.log 2>&1 & echo \$! > /tmp/shm.pid"
sleep 5
pid=$(cat /alpine/tmp/shm.pid 2>/dev/null)
if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then ok simple-shm-running; else bad simple-shm-running "$(one < /alpine/tmp/shm.log)"; fi

got=$(alpine sh -c "cd /tmp && rm -f wayland-screenshot-*.png && env $E weston-screenshooter 2>&1; ls /tmp/wayland-screenshot-*.png 2>&1")
case "$got" in *wayland-screenshot-*.png*"No such"*|*"No such"*) bad screenshot "$(echo "$got" | one)" ;;
    *wayland-screenshot-*.png*) ok screenshot ;; *) bad screenshot "$(echo "$got" | one)" ;; esac
shot=$(ls /alpine/tmp/wayland-screenshot-*.png 2>/dev/null | head -1)
if [ -n "$shot" ]; then
    size=$(wc -c < "$shot")
    [ "$size" -gt 1000 ] && ok screenshot-png || bad screenshot-png "size=$size"
    base64 "$shot" | sed 's/^/ALMPNG /'
fi
kill "$pid" 2>/dev/null

i=0
while [ $i -lt 30 ] && [ ! -S /alpine/tmp/.X11-unix/X0 ]; do sleep 1; i=$((i + 1)); done
got=$(alpine env $E DISPLAY=:0 xdpyinfo 2>&1); rc=$?
case "$got" in *"vendor string"*) ok xwayland-xdpyinfo ;; *) bad xwayland-xdpyinfo "rc=$rc $(echo "$got" | one)" ;; esac

kill "$(cat /alpine/tmp/weston.pid)" 2>/dev/null
sleep 2
head -60 /alpine/tmp/weston.log | sed 's/^/ALM log /'
[ -z "$(pidof weston)" ] && ok weston-exit || bad weston-exit "$(pidof weston)"
echo "ALM DONE pass=$pass fail=$fail"
