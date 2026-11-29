# A GL program (kmscube: Mesa llvmpipe through GBM on /dev/dri/card0, with
# its render threads) ends on SIGTERM and gives the DRM device back, several
# times in a row (kmscube ends by itself when its standard input becomes
# readable, so it reads from a pipe that stays empty). Needs internet on the host and a UEFI boot.
# Run by tests/alpine/run.sh --script gl-kill.sh --mem 4096 --timeout 1200 --uefi
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALM ok $1"; }
bad() { fail=$((fail + 1)); echo "ALM FAIL $1 got=[$2]"; }
one() { tr '\n' ' ' | head -c 900; }
echo "ALM BEGIN"
alpine true 2>/dev/null
got=$(apk add mesa-dri-gallium mesa-gbm mesa-egl mesa-gles kmscube 2>&1); rc=$?
[ $rc = 0 ] && ok apk-add || bad apk-add "rc=$rc $(echo "$got" | tail -5 | one)"
for round in 1 2 3 4 5 6; do
    alpine sh -c "sleep 600 | kmscube -D /dev/dri/card0 > /tmp/kmscube.log 2>&1 & echo \$! > /tmp/kmscube.pid"
    sleep 5
    [ $round = 1 ] && echo "ALM SHOT gl-kill-cube"
    kpid=$(cat /alpine/tmp/kmscube.pid 2>/dev/null)
    if [ -n "$kpid" ] && kill -0 "$kpid" 2>/dev/null; then ok kmscube-ran-$round; else bad kmscube-ran-$round "$(tail -8 /alpine/tmp/kmscube.log | one)"; fi
    grep -v -i "extensions\|^ *GL_\|^ *EGL_" /alpine/tmp/kmscube.log | tail -8 | cut -c1-200 | sed "s/^/ALM log kmscube-$round: /"
    kill -TERM "$kpid" 2>/dev/null
    i=0
    while [ $i -lt 10 ] && kill -0 "$kpid" 2>/dev/null; do sleep 1; i=$((i + 1)); done
    if kill -0 "$kpid" 2>/dev/null; then
        bad kmscube-sigterm-$round "still there after 10 s"
        kill -KILL "$kpid" 2>/dev/null
        sleep 5
    else
        ok kmscube-sigterm-$round
    fi
done
sleep 2
echo "ALM SHOT gl-kill-nt-desktop"
sleep 2
echo "ALM DONE pass=$pass fail=$fail"
