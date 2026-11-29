# Linux session services started by Dinit at boot (boot/tminit/dinit.d,
# LinuxBase package alpine-session): no apk, no network needed for them.
#   alpine-session  Alpine root unpacked, eudev/dbus/seatd installed offline
#   udevd + udev-trigger  devices tagged by udev
#   dbus            the system bus answers
#   seatd           its socket exists, group seat exists
# Run by tests/alpine/run.sh --script boot-services.sh
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALM ok $1"; }
bad() { fail=$((fail + 1)); echo "ALM FAIL $1 got=[$2]"; }
one() { tr '\n' ' ' | head -c 900; }
echo "ALM BEGIN"
i=0
while [ $i -lt 120 ] && ! dinitctl status linux-base 2>/dev/null | grep -q STARTED; do sleep 1; i=$((i + 1)); done
got=$(dinitctl list 2>&1)
echo "$got" | sed 's/^/ALM log dinit /'
for s in alpine-session udevd udev-trigger dbus seatd linux-base; do
    case "$(dinitctl status $s 2>&1)" in *STARTED*) ok "dinit-$s" ;; *) bad "dinit-$s" "$(dinitctl status $s 2>&1 | one) $(tail -5 /tmp/$s.log 2>/dev/null | one)" ;; esac
done
got=$(alpine udevadm info --query=property --name=/dev/input/event0 2>&1)
case "$got" in *ID_INPUT_KEYBOARD=1*) ok udev-tagged-keyboard ;; *) bad udev-tagged-keyboard "$(echo "$got" | one)" ;; esac
got=$(alpine dbus-send --system --print-reply --dest=org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.ListNames 2>&1)
case "$got" in *org.freedesktop.DBus*) ok dbus-system-bus ;; *) bad dbus-system-bus "$(echo "$got" | one) $(tail -5 /tmp/dbus.log | one)" ;; esac
[ -S /alpine/run/seatd.sock ] && ok seatd-socket || bad seatd-socket "$(ls -la /alpine/run 2>&1 | one) $(tail -5 /tmp/seatd.log | one)"
alpine getent group seat > /dev/null && ok group-seat || bad group-seat "$(alpine cat /etc/group | one)"
echo "ALM DONE pass=$pass fail=$fail"
