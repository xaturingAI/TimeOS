# Text consoles (docs/design/linux-vt.md): a shell on /dev/tty3, Ctrl+Alt+F3
# shows it, keys typed through the QEMU monitor reach it (the typed command
# creates /tmp/typed), Ctrl+Alt+F1 brings the NT desktop back, and the NT
# side gets no keys while the console is on the screen (ntkeys.exe).
# "KEY <name> <keys>" lines type keys, "SHOT <name>" lines take screendumps.
# Run by tests/alpine/run.sh --script console.sh --uefi
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALM ok $1"; }
bad() { fail=$((fail + 1)); echo "ALM FAIL $1 got=[$2]"; }
active() { cat /sys/class/tty/tty0/active 2>/dev/null; }
ntkeys() { cat /mnt/x/ntkeys.txt 2>/dev/null || echo none; }
wait_active() {
    i=0
    while [ $i -lt "$2" ] && [ "$(active)" != "$1" ]; do sleep 1; i=$((i + 1)); done
    [ "$(active)" = "$1" ]
}
n=0
type_keys() {
    for k in "$@"; do
        n=$((n + 1))
        echo "ALM KEY k$n $k"
        sleep 1
    done
}
probe_keys() {
    for k in "$@"; do
        n=$((n + 1))
        echo "ALM KEY k$n $k 300"
        sleep 1
    done
}
echo "ALM BEGIN"
[ "$(active)" = tty1 ] && ok active-tty1 || bad active-tty1 "$(active)"
rm -f /tmp/typed
setsid sh -c 'export TERM=linux PS1="tm3$ "; exec sh -i < /dev/tty3 > /dev/tty3 2>&1' &
sleep 2
printf '\033[1;32mTimeOS console 3\033[0m \033[7m reverse \033[0m\n' > /dev/tty3
got=$(stty -F /dev/tty3 size 2>&1)
case "$got" in [0-9]*" "[0-9]*) ok console-size ;; *) bad console-size "$got" ;; esac
echo "ALM log size $got"

probe_keys q q
sleep 2
k1=$(ntkeys)
echo "ALM KEY to3 ctrl-alt-f3"
wait_active tty3 15 && ok hotkey-to-3 || bad hotkey-to-3 "$(active)"
sleep 2
echo "ALM SHOT console-tty3"
sleep 3
type_keys t o u c h spc slash t m p slash t y p e d ret
sleep 3
[ -e /tmp/typed ] && ok typed-command-ran || bad typed-command-ran "$(ls -la /tmp 2>&1 | tail -5)"
probe_keys q q
sleep 2
k2=$(ntkeys)
[ "$k2" = "$k1" ] && ok nt-no-keys-on-console || bad nt-no-keys-on-console "before=$k1 after=$k2"
type_keys ctrl-u e c h o spc shift-h i ret
sleep 2
echo "ALM SHOT console-typed"
sleep 3
echo "ALM KEY to1 ctrl-alt-f1"
wait_active tty1 15 && ok hotkey-to-1 || bad hotkey-to-1 "$(active)"
sleep 2
echo "ALM SHOT console-nt"
sleep 3
probe_keys q
sleep 2
k3=$(ntkeys)
[ "$k3" != none ] && [ "$k3" -gt "$k2" ] && ok nt-keys-back || bad nt-keys-back "before=$k2 after=$k3"
pkill -f 'tm3' 2>/dev/null
echo "ALM DONE pass=$pass fail=$fail"
