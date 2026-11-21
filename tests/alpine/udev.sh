# udev on TimeOS (docs/design/linux-netlink.md step 3): Alpine's eudev from
# the real mirror, run in the Alpine root of the image (the alpine command):
# udevd reads the kernel's device events from netlink, udevadm trigger
# writes "add" to every /sys uevent file, udevadm settle waits for the
# queue, udevadm info reads the database udevd wrote, and udevadm monitor
# gets udevd's re-sent events through a subsystem filter (a BPF program).
# Needs internet on the host. Every check prints "ALM ok <name>" or
# "ALM FAIL <name> got=[...]"; the last line is "ALM DONE pass=N fail=M".
# Run by tests/alpine/run.sh --script udev.sh.
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALM ok $1"; }
bad() { fail=$((fail + 1)); echo "ALM FAIL $1 got=[$2]"; }
one() { tr '\n' ' ' | head -c 600; }
echo "ALM BEGIN"
alpine true 2>/dev/null
got=$(apk add eudev 2>&1); rc=$?
[ $rc = 0 ] && ok apk-add-eudev || bad apk-add-eudev "rc=$rc $(echo "$got" | one)"
got=$(alpine udevadm --version 2>&1)
case "$got" in [0-9]*) ok udevadm-version ;; *) bad udevadm-version "$got" ;; esac

alpine /sbin/udevd --daemon --resolve-names=never > /tmp/udevd.out 2>&1
rc=$?
sleep 2
got=$(pidof udevd)
[ $rc = 0 ] && [ -n "$got" ] && ok udevd-running || bad udevd-running "rc=$rc pid=[$got] $(one < /tmp/udevd.out)"
[ -S /alpine/run/udev/control ] && ok control-socket || bad control-socket "$(ls -la /alpine/run/udev 2>&1 | one)"

got=$(alpine udevadm trigger --action=add 2>&1); rc=$?
[ $rc = 0 ] && ok udevadm-trigger || bad udevadm-trigger "rc=$rc $(echo "$got" | one)"
got=$(alpine udevadm settle --timeout=30 2>&1); rc=$?
[ $rc = 0 ] && ok udevadm-settle || bad udevadm-settle "rc=$rc $(echo "$got" | one)"
[ -f /alpine/run/udev/data/c1:3 ] && ok database-entry || bad database-entry "$(ls /alpine/run/udev/data 2>&1 | one)"
got=$(alpine udevadm info --query=property --path=/devices/virtual/mem/null 2>&1)
case "$got" in *"SUBSYSTEM=mem"*"DEVNAME=/dev/null"*|*"DEVNAME=/dev/null"*"SUBSYSTEM=mem"*) ok udevadm-info ;;
    *) bad udevadm-info "$(echo "$got" | one)" ;; esac
got=$(alpine udevadm info --query=property --name=/dev/ptmx 2>&1)
case "$got" in *"DEVPATH=/devices/virtual/tty/ptmx"*) ok udevadm-info-by-name ;; *) bad udevadm-info-by-name "$(echo "$got" | one)" ;; esac
# udevd's database record of ptmx: with no links, tags or stored
# properties it is an empty file marking the device as handled (as on
# Linux: /run/udev/data/c1:3 of a Linux 7.3 machine with systemd-udevd is
# empty too)
[ -f /alpine/run/udev/data/c5:2 ] && ok database-record-ptmx || bad database-record-ptmx "$(ls /alpine/run/udev/data 2>&1 | one)"

alpine sh -c 'udevadm monitor --udev --property --subsystem-match=mem > /tmp/udev-mon.txt 2>&1 & echo $! > /tmp/udev-mon.pid'
sleep 2
echo change > /sys/devices/virtual/tty/ptmx/uevent
echo change > /sys/devices/virtual/mem/zero/uevent
sleep 3
kill "$(cat /tmp/udev-mon.pid)" 2>/dev/null
got=$(cat /tmp/udev-mon.txt)
case "$got" in *"UDEV"*"change"*"/devices/virtual/mem/zero (mem)"*) ok monitor-gets-udev-event ;;
    *) bad monitor-gets-udev-event "$(echo "$got" | one)" ;; esac
case "$got" in *ptmx*) bad monitor-filter "$(echo "$got" | one)" ;; *) ok monitor-filter ;; esac
case "$got" in *"SEQNUM="*) ok monitor-properties ;; *) bad monitor-properties "$(echo "$got" | one)" ;; esac

alpine udevadm control --exit > /dev/null 2>&1
sleep 1
[ -z "$(pidof udevd)" ] && ok udevd-exit || bad udevd-exit "$(pidof udevd)"
echo "ALM DONE pass=$pass fail=$fail"
