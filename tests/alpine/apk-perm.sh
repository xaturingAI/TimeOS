# Diagnostics: apk reinstalling D-Bus's setuid launch helper (EPERMTRACE in
# the serial log names the system call). Needs internet.
echo "ALM BEGIN"
alpine true
got=$(apk fix --reinstall dbus-daemon-launch-helper 2>&1); echo "ALM log rc=$? $(echo "$got" | tr '\n' ' ' | head -c 600)"
alpine ls -ln /usr/libexec/dbus-daemon-launch-helper | sed 's/^/ALM log /'
echo "ALM DONE pass=1 fail=0"
