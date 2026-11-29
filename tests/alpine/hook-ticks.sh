# Diagnostics: does typing stall the NT side while a Win32 program has a
# low-level keyboard hook? Prints a tick every second through the NT
# console and types keys between ticks 5 and 15, while text console 3 is on
# the screen from tick 3 to 20 (NT then gets only key releases). Run with
#   TM_NTKEYS_SOURCE=<hook program.c> tests/alpine/run.sh --script hook-ticks.sh --uefi
echo "ALM BEGIN"
i=0
while [ $i -lt 30 ]; do
    i=$((i + 1))
    echo "ALM tick $i"
    [ $i = 3 ] && chvt 3
    [ $i = 20 ] && chvt 1
    [ $i -ge 5 ] && [ $i -le 15 ] && echo "ALM KEY k$i a"
    sleep 1
done
echo "ALM DONE pass=1 fail=0"
