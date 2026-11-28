# evdev input devices with the real Linux tools (docs/design/linux-evdev.md
# step 2): Alpine's eudev classifies /dev/input/event* (input_id builtin:
# ID_INPUT_KEYBOARD, ID_INPUT_MOUSE), evtest reads the device description,
# libinput list-devices finds a keyboard and a pointer through udev.
# Needs internet on the host. Every check prints "ALM ok <name>" or
# "ALM FAIL <name> got=[...]"; the last line is "ALM DONE pass=N fail=M".
# Run by tests/alpine/run.sh --script input.sh.
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALM ok $1"; }
bad() { fail=$((fail + 1)); echo "ALM FAIL $1 got=[$2]"; }
one() { tr '\n' ' ' | head -c 900; }
echo "ALM BEGIN"
alpine true 2>/dev/null
got=$(apk add eudev evtest libinput-tools 2>&1); rc=$?
[ $rc = 0 ] && ok apk-add || bad apk-add "rc=$rc $(echo "$got" | grep -i -E 'error|warn' | one)"
ls /dev/input/event0 /dev/input/event1 > /dev/null 2>&1 && ok dev-nodes || bad dev-nodes "$(ls -la /dev/input 2>&1 | one)"

alpine /sbin/udevd --daemon --resolve-names=never > /tmp/udevd.out 2>&1
sleep 2
alpine udevadm trigger --action=add > /dev/null 2>&1
alpine udevadm settle --timeout=30 > /dev/null 2>&1
got=$(alpine udevadm info --query=property --name=/dev/input/event0 2>&1)
case "$got" in *ID_INPUT_KEYBOARD=1*) ok udev-keyboard ;; *) bad udev-keyboard "$(echo "$got" | one)" ;; esac
got=$(alpine udevadm info --query=property --name=/dev/input/event1 2>&1)
case "$got" in *ID_INPUT_MOUSE=1*) ok udev-mouse ;; *) bad udev-mouse "$(echo "$got" | one)" ;; esac
got=$(alpine udevadm info --query=property --name=/dev/input/event2 2>&1)
case "$got" in *ID_INPUT_MOUSE=1*|*ID_INPUT_TABLET=1*) ok udev-tablet ;; *) bad udev-tablet "$(echo "$got" | one)" ;; esac

alpine sh -c 'evtest /dev/input/event0 < /dev/null > /tmp/evtest.txt 2>&1 & echo $! > /tmp/evtest.pid'
sleep 3
kill "$(cat /alpine/tmp/evtest.pid)" 2>/dev/null
sleep 1
got=$(cat /alpine/tmp/evtest.txt)
# Known bug (docs/STATUS.md): evtest started like this does not end on
# SIGTERM on TimeOS, although select() returns EINTR to a handler in
# l38-style reproducers (glibc and musl). Reported, not counted.
if [ -n "$(pidof evtest)" ]; then
    ep=$(pidof evtest)
    echo "ALM log known-bug evtest still running after SIGTERM: $(cut -d' ' -f3-8 /proc/$ep/stat 2>&1)"
    kill -9 $ep 2>/dev/null
fi
case "$got" in *'Input device name: "TimeOS Keyboard"'*) ok evtest-name ;; *) bad evtest-name "$(echo "$got" | head -5 | one)" ;; esac
case "$got" in *"Event code 30 (KEY_A)"*) ok evtest-key-a ;; *) bad evtest-key-a "$(echo "$got" | head -20 | one)" ;; esac
case "$got" in *"Event type 17 (EV_LED)"*) ok evtest-led ;; *) bad evtest-led "$(echo "$got" | head -40 | one)" ;; esac

got=$(alpine libinput list-devices 2>&1)
case "$got" in *"Device:"*"TimeOS Keyboard"*"Capabilities:"*keyboard*) ok libinput-keyboard ;;
    *) bad libinput-keyboard "$(echo "$got" | one)" ;; esac
case "$got" in *"Device:"*"TimeOS Mouse"*"Capabilities:"*pointer*) ok libinput-pointer ;;
    *) bad libinput-pointer "$(echo "$got" | one)" ;; esac
echo "$got" | grep -E "Device:|Capabilities:|Kernel:" | sed 's/^/ALM log /'

alpine udevadm control --exit > /dev/null 2>&1

# busybox timeout (not used above): a watcher process kills the command
( timeout 2 sleep 30; echo "rc=$?" > /tmp/timeout.rc ) &
sleep 6
got=$(cat /tmp/timeout.rc 2>/dev/null)
case "$got" in rc=143|rc=124) ok busybox-timeout ;; *) bad busybox-timeout "rc file: [$got]" ;; esac
echo "ALM DONE pass=$pass fail=$fail"
