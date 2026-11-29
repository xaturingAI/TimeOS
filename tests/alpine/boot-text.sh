# Boot messages instead of the boot animation (/NOGUIBOOT, second boot menu
# entry): the kernel showed Dinit's messages and handed the screen to the NT
# desktop once linux-base was up. Screendumps: boot-text (during the boot,
# taken by the harness) and nt-after-boot-text (now).
# Run by tests/alpine/run.sh --script boot-text.sh --uefi --boot-entry 1
# with TM_SHOT_ON="boot text on the screen=boot-text=2" (the text shows for
# about 8 seconds, until Dinit has started the boot services)
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "ALM ok $1"; }
bad() { fail=$((fail + 1)); echo "ALM FAIL $1 got=[$2]"; }
echo "ALM BEGIN"
case "$(dinitctl status boot-text-off 2>&1)" in *STARTED*) ok dinit-boot-text-off ;; *) bad dinit-boot-text-off "$(dinitctl status boot-text-off 2>&1 | tr '\n' ' ')" ;; esac
echo "ALM SHOT nt-after-boot-text"
sleep 3
echo "ALM DONE pass=$pass fail=$fail"
