#!/bin/sh
# NT drives in the Linux tree (docs/design/host-drives.md), run on TimeOS by
# tests/hostfs/run.sh: the FAT32 disk TMDATA, which has marker.txt
# ("hello from the host") and "Sub Dir/inner.txt". Prints "HFS ok NAME" or
# "HFS FAIL NAME got=[...]", then "HFS DONE pass=N fail=M".
pass=0; fail=0
ok() { pass=$((pass + 1)); echo "HFS ok $1"; }
bad() { fail=$((fail + 1)); echo "HFS FAIL $1 got=[$2]"; }
is() { [ "$2" = "$3" ] && ok "$1" || bad "$1" "$3"; }

D=
for m in /mnt/*; do [ -f "$m/marker.txt" ] && D=$m && break; done
[ -n "$D" ] && ok find-disk || { bad find-disk "$(ls -l /mnt 2>&1 | tr '\n' ' ')"; echo "HFS DONE pass=$pass fail=$fail"; exit 1; }
is link-target "/Devices/Storage/TMDATA" "$(readlink "$D")"
is storage-folder "yes" "$([ -d /Devices/Storage/TMDATA ] && echo yes)"
is read-host-file "hello from the host" "$(cat "$D/marker.txt")"
is case-insensitive "hello from the host" "$(cat "$D/MARKER.TXT" 2>&1)"
is listing-has-real-case "marker.txt" "$(ls "$D" | grep -i '^marker.txt$')"
is space-in-name "inner" "$(cat "$D/Sub Dir/inner.txt")"
is statfs-type "msdos" "$(stat -f -c %T "$D" 2>&1)"

echo "written by linux" > "$D/new.txt"
is write-read-back "written by linux" "$(cat "$D/new.txt")"
is size "17" "$(stat -c %s "$D/new.txt")"
echo "more" >> "$D/new.txt"
is append "2" "$(wc -l < "$D/new.txt" | tr -d ' ')"
mkdir "$D/newdir" && ok mkdir || bad mkdir "$?"
touch "$D/newdir/a" && mv "$D/newdir/a" "$D/newdir/b" && ok rename || bad rename "$(ls "$D/newdir" 2>&1)"
is renamed "b" "$(ls "$D/newdir")"
rmdir "$D/newdir" 2>/dev/null && bad rmdir-not-empty "removed" || ok rmdir-not-empty
cp "$D/new.txt" "$D/keep.txt" && rm "$D/new.txt" && [ ! -e "$D/new.txt" ] && ok unlink || bad unlink "$(ls "$D")"
dd if=/dev/urandom of=/tmp/big bs=4096 count=256 2>/dev/null
cp /tmp/big "$D/big.bin" && cmp /tmp/big "$D/big.bin" && ok big-file || bad big-file "$(ls -l "$D/big.bin" 2>&1)"
echo moved > "$D/tomove.txt"
mv "$D/tomove.txt" /tmp/moved.txt && [ ! -e "$D/tomove.txt" ] && is move-out-of-drive "moved" "$(cat /tmp/moved.txt)" || bad move-out-of-drive "$?"
ln -s marker.txt "$D/link" 2>/dev/null && bad symlink-refused "made" || ok symlink-refused
chmod 600 "$D/keep.txt" 2>/dev/null && bad chmod-refused "changed" || ok chmod-refused
touch -d "2001-02-03 04:05:06" "$D/keep.txt" && is touch-time "2001" "$(date -r "$D/keep.txt" +%Y 2>&1)" || bad touch-time "$?"
rm -r "$D/newdir" && [ ! -e "$D/newdir" ] && ok rm-r || bad rm-r "$(ls "$D" 2>&1)"
mkdir "$D/stay" && echo stays > "$D/stay/f.txt" && ok leave-for-host || bad leave-for-host "$?"
sync
echo "HFS DONE pass=$pass fail=$fail"
[ $fail = 0 ]
