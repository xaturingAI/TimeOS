#!/usr/bin/bash
# Survey of everyday Linux commands on TimeOS. Each probe runs a command
# (10 s limit), checks its output against a pattern, and prints
#   CMD ok <category> <command> <gnu|busybox|bash|other>
#   CMD FAIL <category> <command> <impl> rc=<n> out=[...]
#   CMD missing <category> <command>
# and at the end "CMD DONE ok=N fail=M missing=K".
# PATH puts GNU coreutils (/usr/bin) before busybox (/bin), as a normal
# distribution would. Run by bash (the image's /usr/bin/bash).

export PATH=/usr/bin:/bin:/usr/sbin:/sbin
export LC_ALL=C
ok=0; fail=0; missing=0
T=/tmp/cmdprobe.$$
rm -rf "$T"; mkdir -p "$T"; cd "$T" || exit 1
printf 'banana\napple\ncherry\napple\n' > fruits
printf 'a:1\nb:2\nc:3\n' > kv
printf 'line one\nline two\n' > two

impl() {
    local p
    p=$(type -P "$1" 2>/dev/null) || { echo missing; return; }
    case "$(readlink -f "$p" 2>/dev/null)" in
        */coreutils) echo gnu ;;
        */busybox) echo busybox ;;
        */bash) echo bash ;;
        *) echo other ;;
    esac
}

# probe CATEGORY NAME PATTERN COMMAND...   (PATTERN is a shell glob; "" = exit 0 only)
probe() {
    local cat=$1 name=$2 pat=$3 cmd i out rc
    shift 3
    cmd=$1
    [ -n "$PROBE_FROM" ] && [ "$name" != "$PROBE_FROM" ] && return
    PROBE_FROM=
    echo "CMD run $name"
    i=$(impl "$cmd")
    if [ "$i" = missing ] && ! type -t "$cmd" >/dev/null 2>&1; then
        echo "CMD missing $cat $name"; missing=$((missing + 1)); return
    fi
    [ "$i" = missing ] && i=bash
    out=$(timeout 10 "$@" 2>&1); rc=$?
    if [ -z "$pat" ] && [ $rc = 0 ]; then
        echo "CMD ok $cat $name $i"; ok=$((ok + 1))
    elif [ -n "$pat" ] && [[ $out == $pat ]]; then
        echo "CMD ok $cat $name $i"; ok=$((ok + 1))
    else
        echo "CMD FAIL $cat $name $i rc=$rc out=[$(printf '%s' "$out" | head -c 160 | tr '\n' '|')]"
        fail=$((fail + 1))
    fi
}
sh_probe() {   # CATEGORY NAME PATTERN SHELL-TEXT
    local cat=$1 name=$2 pat=$3 out rc
    [ -n "$PROBE_FROM" ] && [ "$name" != "$PROBE_FROM" ] && return
    PROBE_FROM=
    echo "CMD run $name"
    out=$(timeout 20 bash -c "$4" 2>&1); rc=$?
    if { [ -z "$pat" ] && [ $rc = 0 ]; } || { [ -n "$pat" ] && [[ $out == $pat ]]; }; then
        echo "CMD ok $cat $name bash"; ok=$((ok + 1))
    else
        echo "CMD FAIL $cat $name bash rc=$rc out=[$(printf '%s' "$out" | head -c 160 | tr '\n' '|')]"
        fail=$((fail + 1))
    fi
}

echo "CMD BEGIN"
# --- files and directories
probe files ls '*fruits*kv*' ls
probe files ls-l '*-rw-*fruits*' ls -la
probe files pwd "$T" pwd
probe files mkdir '' mkdir -p d1/d2/d3
probe files touch '' touch d1/new
probe files cp '' cp fruits d1/fruits2
probe files cp-a '' cp -a d1 d1copy
probe files mv '' mv d1/fruits2 d1/moved
probe files ln-s '' ln -s fruits flink
probe files ln '' ln fruits fhard
probe files readlink 'fruits' readlink flink
probe files realpath "$T/fruits" realpath flink
probe files stat '*Size: 26*' stat fruits
probe files find '*d1/d2/d3*' find . -type d
probe files du '*d1*' du -s d1
probe files df '*/*' df -h
probe files chmod '' chmod 600 kv
probe files chown '' chown 0:0 kv
probe files chgrp '' chgrp 0 kv
probe files rm '' rm fhard
probe files rmdir '' rmdir d1/d2/d3
probe files rm-r '' rm -rf d1copy
probe files basename 'fruits' basename /x/fruits
probe files dirname '/x' dirname /x/fruits
probe files mktemp '/tmp/*' mktemp
probe files truncate '' truncate -s 100 trunc
probe files dd '*copied*' dd if=/dev/zero of=zeros bs=1k count=4
probe files sync '' sync
probe files mkfifo '' mkfifo fifo
probe files tree-like-ls-R '*d1:*' ls -R
probe files file-info-wc '*26*' wc -c fruits
probe files install '' install -m 755 fruits inst
probe files shred '' sh -c 'cp kv sh.tmp && shred -u sh.tmp'
probe files split '' split -l 2 fruits part
probe files lsof '' lsof -p $$

# --- text
probe text cat '*banana*' cat fruits
probe text head 'banana' head -1 fruits
probe text tail 'apple' tail -1 fruits
probe text wc '*4*' wc -l fruits
probe text sort $'apple\napple\nbanana\ncherry' sort fruits
probe text sort-u $'apple\nbanana\ncherry' sort -u fruits
probe text uniq-c '*2 apple*' sh -c 'sort fruits | uniq -c'
probe text cut 'b' sh -c 'cut -d: -f1 kv | head -2 | tail -1'
probe text tr 'BANANA' sh -c 'head -1 fruits | tr a-z A-Z'
probe text grep 'apple*apple' grep apple fruits
probe text grep-r '*fruits*' grep -r cherry .
probe text grep-E 'banana*cherry' grep -E 'ban|che' fruits
probe text egrep '*cherry*' egrep 'che' fruits
probe text sed 'pear' sh -c 'head -1 fruits | sed s/banana/pear/'
probe text sed-i '' sed -i s/cherry/plum/ fruits
probe text awk '6' awk -F: '{s+=$2} END {print s}' kv
probe text diff '*banana*' diff fruits kv
probe text cmp '*differ*' cmp fruits kv
probe text comm '' comm <(sort fruits) <(sort fruits)
probe text paste '*a:1*' paste fruits kv
probe text join '' join kv kv
probe text tee 'x' sh -c 'echo x | tee teeout'
probe text xargs 'banana apple plum apple' sh -c 'cat fruits | xargs echo'
probe text printf '42 hi' printf '%d %s' 42 hi
probe text echo 'hello' echo hello
probe text nl '*1*banana*' nl fruits
probe text fold '' fold -w 3 fruits
probe text rev 'ananab' sh -c 'head -1 fruits | rev'
probe text tac 'apple' sh -c 'tac fruits | head -1'
probe text od '*0000000*' od -c fruits
probe text hexdump '*62 61 6e*' hexdump -C fruits
probe text xxd '*6261*' xxd fruits
probe text base64 'YmFuYW5h*' sh -c 'head -1 fruits | base64'
probe text md5sum '*fruits*' md5sum fruits
probe text sha256sum '*fruits*' sha256sum fruits
probe text strings '*banana*' strings fruits
probe text expand '' expand fruits
probe text column-like-pr '' pr -t fruits
probe text seq $'1\n2\n3' seq 3
probe text yes 'y' sh -c 'yes | head -1'
probe text shuf '' shuf fruits
probe text factor '12: 2 2 3' factor 12
probe text expr '7' expr 3 + 4
probe text bc '7' sh -c 'echo 3+4 | bc'
probe text less '*banana*' less fruits
probe text more '*banana*' more fruits
probe text vi-ex '' sh -c 'printf ":wq\n" | vi -c ":wq" fruits >/dev/null 2>&1; true'
probe text dos2unix '' dos2unix fruits
probe text patch '' sh -c 'diff -u fruits fruits > p.diff; patch -p0 < p.diff || true'

# --- archives and compression
probe archive tar-c '' tar -cf a.tar fruits kv
probe archive tar-t '*fruits*' tar -tf a.tar
probe archive tar-czf '' tar -czf a.tgz fruits kv
probe archive tar-xzf '' sh -c 'mkdir -p x && tar -xzf a.tgz -C x'
probe archive gzip '' gzip -k two
probe archive gunzip 'line one*' gunzip -c two.gz
probe archive zcat 'line one*' zcat two.gz
probe archive bzip2 '' bzip2 -k kv
probe archive bunzip2 'a:1*' bunzip2 -c kv.bz2
probe archive xz '' xz -k fruits
probe archive unxz '*banana*' unxz -c fruits.xz
probe archive cpio '*fruits*' sh -c 'echo fruits | cpio -o -H newc 2>/dev/null | cpio -t 2>/dev/null'
probe archive unzip-version '*' unzip -h

# --- processes and jobs
probe process ps '*PID*' ps
probe process ps-aux '*PID*' ps aux
probe process top '*PID*' top -b -n 1
probe process pgrep '' pgrep -f cmd_probe
probe process pidof '' pidof bash
probe process kill '' sh -c 'sleep 30 & kill $!'
probe process killall '' sh -c 'sleep 31 & sleep 0.2; killall sleep'
probe process pkill '' sh -c 'sleep 32 & sleep 0.2; pkill -x sleep'
probe process sleep '' sleep 0.1
probe process nohup '' nohup true
probe process nice '' nice -n 5 true
probe process renice '' renice -n 1 -p $$
probe process timeout '' sh -c 'timeout 1 sleep 5; [ $? = 124 ] || [ $? = 143 ]'
sh_probe process time '*real*' 'time true'
probe process pstree '*' pstree
probe process free '*Mem:*' free
probe process uptime '*load average*' uptime
probe process watch-version '*' watch -h
probe process nproc '' nproc
sh_probe process bash-jobs '*Done*' 'sleep 0.1 & wait; jobs; echo Done'
sh_probe process pipeline '3' 'printf "a\nb\nc\n" | sort | wc -l'
sh_probe process subshell-redirect 'x' 'echo x > o; cat < o'

# --- system information
probe system uname 'Linux*' uname -a
probe system hostname '' hostname
probe system id 'uid=0*' id
probe system whoami 'root' whoami
probe system groups '*' groups
probe system env '*PATH=*' env
probe system printenv '/usr/bin*' printenv PATH
probe system date '*20*' date
probe system date-format '????-??-??' date +%F
probe system cal '*Su*' cal
probe system which '/usr/bin/ls' which ls
probe system dmesg '' dmesg
probe system mount-list '*proc*' mount
probe system lsmod '' lsmod
probe system sysctl '' sysctl -a
probe system tty '' sh -c 'tty || true'
probe system stty '' sh -c 'stty -a < /dev/tty || true'
probe system clear '' clear
probe system logger '' logger probe
probe system arch 'x86_64' arch
probe system getconf-like-nproc '' nproc
probe system lspci '' lspci
probe system lsusb '' lsusb
probe system blkid '' blkid
probe system fdisk-l '' fdisk -l
probe system crontab-l '' sh -c 'crontab -l || true'
probe system man '' sh -c 'man ls >/dev/null 2>&1 || true'

# --- users and permissions
probe users adduser '' adduser -D -H probeuser
probe users passwd-file '*probeuser*' grep probeuser /etc/passwd
probe users su-other '' su probeuser -c true
probe users deluser '' deluser probeuser
probe users chroot '' chroot / true
probe users unshare-mount '' unshare -m true
probe users mount-tmpfs '' sh -c 'mkdir -p mt && mount -t tmpfs none mt && umount mt'

# --- network
probe network hostname-i '' hostname -i
probe network ip-addr '*lo*' ip addr
probe network ifconfig '*lo*' ifconfig -a
probe network ping '*bytes from*' ping -c 1 127.0.0.1
probe network wget-local '*refused*' wget -O /dev/null http://127.0.0.1:1/
probe network nslookup '*Address*' nslookup localhost
probe network netstat '' netstat -an
probe network nc-listen '' sh -c 'nc -l -p 5555 & sleep 0.2; kill $!'

cd /; rm -rf "$T"
echo "CMD DONE ok=$ok fail=$fail missing=$missing"
