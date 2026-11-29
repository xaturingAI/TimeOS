# Dinit process services (docs/design/dinit-init.md stage 1): plain programs,
# scripts and the alpine wrapper start (Dinit sees its close-on-exec status
# pipe close at exec), and a service whose start times out fails alone:
# Dinit interrupts that service's process group, not itself, so boot stays
# started and dinitctl still answers.
# Run by tests/alpine/run.sh --script dinit-services.sh
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALM ok $1"; }
bad() { fail=$((fail + 1)); echo "ALM FAIL $1 got=[$2]"; }
st() { dinitctl status $1 2>&1 | tr '\n' ' '; }
echo "ALM BEGIN"
i=0
while [ $i -lt 120 ] && ! dinitctl status linux-base 2>/dev/null | grep -q STARTED; do sleep 1; i=$((i + 1)); done
printf '#!/bin/sh\nexec /bin/sleep 1000\n' > /tmp/t-script.sh
chmod 755 /tmp/t-script.sh
mk() { printf 'type = process\ncommand = %s\nstart-timeout = 15\n' "$2" > /etc/dinit.d/$1; }
mk t-elf "/bin/sleep 1000"
mk t-script "/tmp/t-script.sh"
mk t-alpine "/usr/bin/alpine /bin/sleep 1000"
printf 'type = process\ncommand = /bin/sleep 1000\nready-notification = pipefd:3\nstart-timeout = 5\n' > /etc/dinit.d/t-timeout
for s in t-elf t-script t-alpine; do
    got=$(dinitctl start $s 2>&1)
    case "$(st $s)" in *STARTED*) ok "start-$s" ;; *) bad "start-$s" "$got $(st $s)" ;; esac
done
got=$(dinitctl start t-timeout 2>&1)
case "$got $(st t-timeout)" in *"timed out"*|*STOPPED*) ok timeout-fails ;; *) bad timeout-fails "$got $(st t-timeout)" ;; esac
sleep 2
case "$(st boot)" in *STARTED*) ok boot-still-started ;; *) bad boot-still-started "$(st boot)" ;; esac
case "$(st linux-base)" in *STARTED*) ok linux-base-still-started ;; *) bad linux-base-still-started "$(st linux-base)" ;; esac
case "$(st t-elf)" in *STARTED*) ok other-service-untouched ;; *) bad other-service-untouched "$(st t-elf)" ;; esac
got=$(dinitctl stop t-elf 2>&1)
case "$(st t-elf)" in *STOPPED*) ok stop-service ;; *) bad stop-service "$got $(st t-elf)" ;; esac
echo "ALM DONE pass=$pass fail=$fail"
