# Diagnostics for the evtest SIGTERM bug (docs/STATUS.md): which kinds of
# background process survive SIGTERM. Run by tests/alpine/run.sh --script evtest-term.sh
echo "ALM BEGIN"
alpine true 2>/dev/null
apk add evtest > /tmp/apk.out 2>&1 || echo "ALM log apk failed $(tail -3 /tmp/apk.out)"
wget -q -O /alpine/tmp/selkill http://10.0.2.2:18080/selkill && chmod +x /alpine/tmp/selkill
try() {
    name=$1; shift
    alpine sh -c "$* < /dev/null > /tmp/$name.out 2>&1 & echo \$! > /tmp/$name.pid"
    sleep 3
    p=$(cat /alpine/tmp/$name.pid)
    before=$(cut -d' ' -f3,14,15 /proc/$p/stat 2>&1)
    kill "$p"
    sleep 3
    mid=$(cut -d' ' -f3,14,15 /proc/$p/stat 2>&1)
    sleep 5
    after=$(cut -d' ' -f3,14,15 /proc/$p/stat 2>&1)
    [ -d /proc/$p ] && echo "ALM log $name STILL-THERE pid=$p before=[$before] 3s=[$mid] 8s=[$after]" \
                    || echo "ALM log $name gone pid=$p before=[$before] 3s=[$mid]"
    kill -9 "$p" 2>/dev/null
}
try sleep sleep 100
try catevdev cat /dev/input/event0
try selkill /tmp/selkill
try evtest evtest /dev/input/event0
try catevdev2 cat /dev/input/event0
echo "ALM DONE pass=1 fail=0"
