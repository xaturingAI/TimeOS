# busybox shell test for the TimeOS Linux personality (ladder L1 and L2).
#
# Run by busybox "sh" (ash). Every check prints one line:
#   BBT ok <name>
#   BBT FAIL <name> got=[...] want=[...]
# and the last line is "BBT DONE pass=<n> fail=<n>".
#
# The reference is real Linux: tests/linux-abi/bb_host.sh runs this same file
# with the same busybox binary and every check must pass there.
#
# Needs: busybox applets on PATH (/bin), a writable /tmp.
# BBT_BIN: the folder with busybox and its applets (default /bin; the
# dynamically linked busybox run of l8_run.c uses another one).
# BBT_TAG: the word that starts each result line (default BBT).

B=${BBT_BIN:-/bin}
G=${BBT_TAG:-BBT}
PATH=$B:/usr/bin:/sbin:/usr/sbin
export PATH
pass=0
fail=0
T=/tmp/bbt.$$

ok() { pass=$((pass + 1)); echo "$G ok $1"; }
bad() { fail=$((fail + 1)); echo "$G FAIL $1 got=[$2] want=[$3]"; }
# is NAME WANT GOT
is() { if [ "$3" = "$2" ]; then ok "$1"; else bad "$1" "$3" "$2"; fi; }

echo "$G BEGIN"

# --- the shell on its own (no fork needed) --------------------------------
is builtin-echo "hello" "$(echo hello)"
is arithmetic "42" "$((6 * 7))"
x=abc.def; is param-strip "abc" "${x%.*}"
is param-default "dflt" "${unset_var:-dflt}"
n=0; for i in 1 2 3 4; do n=$((n + i)); done; is for-loop "10" "$n"
n=0; while [ $n -lt 5 ]; do n=$((n + 1)); done; is while-loop "5" "$n"
case "timeos" in time*) r=yes ;; *) r=no ;; esac; is case "yes" "$r"
f() { return 7; }; f; is function-return "7" "$?"

# --- external commands (fork + execve + wait) ------------------------------
is ext-true "0" "$(true; echo $?)"
false; is ext-false "1" "$?"
is ext-echo "ext" "$($B/echo ext)"
is ext-basename "c" "$(basename /a/b/c)"
is ext-dirname "/a/b" "$(dirname /a/b/c)"
is ext-expr "5" "$(expr 2 + 3)"
is ext-seq "1 2 3" "$(echo $(seq 1 3))"
is ext-printf "007-x" "$(printf '%03d-%s' 7 x)"
sh -c 'exit 3'; is exit-status "3" "$?"
is uname-s "Linux" "$(uname -s)"
is id-u "0" "$(id -u)"
is env-pass "v1" "$(BBT_V=v1 sh -c 'echo $BBT_V')"
is sh-args "b" "$(sh -c 'echo $2' a0 a b)"

# --- files and directories -------------------------------------------------
mkdir "$T"; is mkdir "0" "$?"
[ -d "$T" ]; is test-d "0" "$?"
cd "$T"; is cd-pwd "$T" "$(pwd)"
echo "line one" > f1; is redirect-out "line one" "$(cat f1)"
echo "line two" >> f1; is redirect-append "2" "$(wc -l < f1)"
is cat-two "line one line two" "$(echo $(cat f1))"
cp f1 f2; is cp "$(cat f1)" "$(cat f2)"
cmp -s f1 f2; is cmp-same "0" "$?"
mv f2 f3; [ ! -e f2 ] && [ -f f3 ]; is mv "0" "$?"
rm f3; [ ! -e f3 ]; is rm "0" "$?"
mkdir -p d1/d2/d3; [ -d d1/d2/d3 ]; is mkdir-p "0" "$?"
echo deep > d1/d2/d3/leaf; is nested-file "deep" "$(cat d1/d2/d3/leaf)"
is rel-dotdot "deep" "$(cd d1/d2 && cat ../d2/d3/leaf)"
is ls-names "d1 f1" "$(echo $(ls))"
is ls-a "." "$(ls -a | head -n 1)"
is find-name "./d1/d2/d3/leaf" "$(find . -name leaf)"
is find-type-d "4" "$(find . -type d | wc -l)"
rm -r d1; [ ! -e d1 ]; is rm-r "0" "$?"
touch empty; [ -f empty ] && [ ! -s empty ]; is touch "0" "$?"
is stat-size "18" "$(stat -c %s f1)"
is stat-type "regular file" "$(stat -c %F f1)"
is stat-dir "directory" "$(stat -c %F .)"
chmod 640 f1; is chmod "640" "$(stat -c %a f1)"
cat nonexistent 2>/dev/null; is cat-missing "1" "$?"
is dev-null "" "$(cat /dev/null)"
is dev-zero "4" "$(head -c 4 /dev/zero | wc -c)"
is dd "8" "$(dd if=/dev/zero bs=4 count=2 2>/dev/null | wc -c)"

# --- links -----------------------------------------------------------------
ln f1 hard; is hardlink "$(cat f1)" "$(cat hard)"
is hardlink-count "2" "$(stat -c %h f1)"
rm hard; is hardlink-drop "1" "$(stat -c %h f1)"
ln -s f1 soft; is symlink-read "$(cat f1)" "$(cat soft)"
is readlink "f1" "$(readlink soft)"
[ -L soft ]; is test-L "0" "$?"
is symlink-type "symbolic link" "$(stat -c %F soft)"
mkdir sd; echo in > sd/x; ln -s sd sdl; is symlink-dir "in" "$(cat sdl/x)"
ln -s /nonexistent/target dangling; cat dangling 2>/dev/null; is symlink-dangling "1" "$?"
rm soft sdl dangling; rm -r sd; [ -f f1 ]; is symlink-rm-keeps-target "0" "$?"

# --- text tools ------------------------------------------------------------
printf 'alpha\nbeta\ngamma\nbeta\n' > words
is grep "2" "$(grep -c beta words)"
is grep-v "alpha gamma" "$(echo $(grep -v beta words))"
grep -q delta words; is grep-nomatch "1" "$?"
is sed-subst "ALPHA" "$(sed -n '1s/alpha/ALPHA/p' words)"
is sed-delete "3" "$(sed '2d' words | wc -l)"
sed -i 's/gamma/GAMMA/' words; is sed-inplace "GAMMA" "$(sed -n 3p words)"
is sort-uniq "GAMMA alpha beta" "$(echo $(sort words | uniq))"
is sort-r "beta" "$(sort -r words | head -n 1)"
is head-tail "beta" "$(head -n 2 words | tail -n 1)"
is wc-c "22" "$(wc -c < words)"
is cut "lph" "$(head -n 1 words | cut -c2-4)"
is tr "ALPHA" "$(head -n 1 words | tr a-z A-Z)"
is awk-sum "6" "$(printf '1\n2\n3\n' | awk '{s += $1} END {print s}')"
is awk-field "b" "$(echo 'a b c' | awk '{print $2}')"
is xargs "x 1 2 3" "$(printf '1\n2\n3\n' | xargs echo x)"
is md5sum "d41d8cd98f00b204e9800998ecf8427e" "$(md5sum < /dev/null | cut -d' ' -f1)"

# --- pipes and redirection -------------------------------------------------
is pipe-2 "3" "$(printf 'a\nb\nc\n' | wc -l)"
is pipe-3 "B" "$(printf 'a\nb\nc\n' | grep b | tr b B)"
is pipe-long "2000" "$(seq 1 2000 | cat | cat | wc -l)"
is pipe-big "200000" "$(head -c 200000 /dev/zero | cat | wc -c)"
is pipe-head-early "1" "$(seq 1 100000 | head -n 1)"
false | true; is pipe-status-last "0" "$?"
true | false; is pipe-status-last-fail "1" "$?"
is stderr-to-stdout "err" "$(sh -c 'echo err >&2' 2>&1)"
n=0; for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 \
                  26 27 28 29 30 31 32 33 34 35 36 37 38 39 40 41 42 43 44 45 46 47 48 49 50; do
    [ "$(sh -c 'echo err >&2' 2>&1)" = err ] && n=$((n + 1))
done; is stderr-to-stdout-50 "50" "$n"
is stderr-dropped "" "$(sh -c 'echo err >&2' 2>/dev/null)"
is stdin-file "alpha" "$(head -n 1 < words)"
is heredoc "h1 h2" "$(echo $(cat <<EOF
h1
h2
EOF
))"
is read-builtin "one two" "$(echo 'one two three' | { read a b c; echo "$a $b"; })"
is while-read "3" "$(printf 'x\ny\nz\n' | { n=0; while read l; do n=$((n + 1)); done; echo $n; })"
exec 5> fd5; echo viafd >&5; exec 5>&-; is exec-fd "viafd" "$(cat fd5)"
is subshell-isolated "outer" "$(v=outer; (v=inner); echo $v)"
is subshell-exit "4" "$( (exit 4); echo $?)"
is nested-subst "abc" "$(echo $(echo $(echo abc)))"
is tee "t t" "$(echo $(echo t | tee teeout; cat teeout))"

# --- background jobs, wait, signals ---------------------------------------
(exit 9) & wait $!; is bg-wait-status "9" "$?"
(echo bg > bgout) & wait; is bg-wait-all "bg" "$(cat bgout)"
sleep 1 & p1=$!; sleep 1 & p2=$!; wait $p1 $p2; is bg-two "0" "$?"
sleep 30 & p=$!; kill $p; wait $p; is kill-term "143" "$?"
sleep 30 & p=$!; kill -9 $p; wait $p; is kill-kill "137" "$?"
sleep 30 & p=$!; kill -0 $p; r=$?; kill $p; wait $p; is kill-0-alive "0" "$r"
kill -0 $p 2>/dev/null; is kill-0-gone "1" "$?"
# kill -1 reaches every process but the caller and init. SIGCONT, so the rest
# of the system (on TimeOS: Dinit's services, no pid namespace) is not hurt.
sleep 30 & k1=$!; kill -STOP $k1; sleep 1
s1=$(cut -d' ' -f3 /proc/$k1/stat); kill -CONT -1; r=$?; sleep 1
is kill-minus-1 "T 0 S" "$s1 $r $(cut -d' ' -f3 /proc/$k1/stat)"
kill $k1; wait $k1
is trap-exit "bye" "$(sh -c 'trap "echo bye" EXIT; exit 0')"
is trap-usr1 "caught" "$(sh -c 'trap "echo caught" USR1; kill -USR1 $$; :')"
sh -c 'trap "echo term; exit 0" TERM; sleep 30 & wait' > tt & c=$!; sleep 1; kill $c; wait $c; r=$?; is trap-term-child "term 0" "$(cat tt) $r"
(yes 2>/dev/null; echo $? > yesrc) | head -n 1 > /dev/null; is sigpipe "141" "$(cat yesrc)"
is timeout "143" "$(timeout 1 sleep 30; echo $?)"
is sleep-elapsed "ok" "$(a=$(date +%s); sleep 2; b=$(date +%s); d=$((b - a)); [ $d -ge 2 ] && [ $d -le 4 ] && echo ok || echo $d)"

# --- scripts and exec ------------------------------------------------------
printf '#!%s/sh\necho script $1\n' "$B" > s1; chmod +x s1
is script-shebang "script arg" "$(./s1 arg)"
printf 'echo noshebang\n' > s2; chmod +x s2
is script-noshebang "noshebang" "$(./s2)"
is script-sh-file "script x" "$(sh s1 x)"
printf '#!%s/busybox sh\necho viabb\n' "$B" > s3; chmod +x s3
is script-shebang-arg "viabb" "$(./s3)"
is exec-replace "replaced" "$(sh -c 'exec echo replaced; echo not')"
./nonexistent 2>/dev/null; is exec-missing "127" "$?"
touch noexec; ./noexec 2>/dev/null; is exec-noperm "126" "$?"
is dot-source "sourced" "$(echo 'v=sourced' > inc; . ./inc; echo $v)"
is command-v "$B/ls" "$(command -v ls)"
is which "$B/cat" "$(which cat)"

# --- the Linux root --------------------------------------------------------
[ -d /proc ] && [ -d /dev ] && [ -d /etc ] && [ -d /tmp ]; is root-dirs "0" "$?"
[ -c /dev/null ]; is dev-null-chardev "0" "$?"
[ -r /etc/passwd ]; is etc-passwd "0" "$?"
is passwd-root "root" "$(grep '^root:' /etc/passwd | cut -d: -f1)"
[ -x $B/busybox ]; is bin-busybox "0" "$?"
is proc-self-exe "$B/readlink" "$(readlink /proc/self/exe)"
is hostname-nonempty "ok" "$([ -n "$(hostname)" ] && echo ok)"
is date-year "ok" "$([ "$(date +%Y)" -ge 2024 ] && echo ok)"
is env-path "$PATH" "$(env | sed -n 's/^PATH=//p')"

# --- processes in /proc ---------------------------------------------------
killall sleep 2>/dev/null       # leftovers from the checks above
is proc-self-stat "ok" "$(sh -c 'read p rest < /proc/self/stat; [ "$p" = "$$" ] && echo ok')"
is proc-self-status "ok" "$(grep -q "^Pid:" /proc/self/status && echo ok)"
sleep 30 & p=$!; sleep 1
is proc-comm "sleep" "$(cat /proc/$p/comm)"
is proc-cmdline "sleep 30" "$(tr '\0' ' ' < /proc/$p/cmdline | sed 's/ $//')"
is proc-exe "$B/sleep" "$(readlink /proc/$p/exe)"
is proc-stat-ppid "$$" "$(cut -d' ' -f4 /proc/$p/stat)"
is pidof "$p" "$(pidof sleep)"
is ps-lists-it "ok" "$(ps | grep -q "^ *$p .*sleep 30" && echo ok)"
killall sleep; wait $p; is killall "143" "$?"
[ ! -e /proc/$p ]; is proc-gone "0" "$?"
setsid sh -c 'sleep 30 & sleep 30 & wait' & p=$!; sleep 1
kill -- -$p; wait $p; is kill-group "143" "$?"
sleep 1; is kill-group-all "" "$(pidof sleep)"

# --- more file system ------------------------------------------------------
cd "$T"
is umask-default "0022" "$(umask)"
is umask-applies "600" "$(umask 077; : > um; stat -c %a um)"
mkdir many; i=0; while [ $i -lt 150 ]; do : > many/f$i; i=$((i + 1)); done
is ls-many "150" "$(ls many | wc -l)"
rm -r many; [ ! -e many ]; is rm-r-many "0" "$?"
echo keep > ro; exec 6< ro; rm ro; read l <&6; exec 6<&-; is read-after-unlink "keep" "$l"
echo 1 > o1; echo 2 > o2; mv o1 o2; is mv-overwrite "1" "$(cat o2)"
mkdir md; echo m > md/x; mv md md2; is mv-dir "m" "$(cat md2/x)"
ln -s o2 l1; ln -sf f1 l1; is ln-sf-replace "f1" "$(readlink l1)"
touch -d '2020-01-02 03:04:05' td; is touch-date "1577934245" "$(stat -c %Y td)"
touch older; sleep 1; touch newer; [ newer -nt older ]; is test-nt "0" "$?"
seq 1 20000 > big; is big-file-lines "20000" "$(wc -l < big)"
is big-file-sum "$(seq 1 20000 | md5sum)" "$(md5sum < big)"
is sort-big "5000" "$(seq 1 5000 | sort -rn | head -n 1)"
mkdir ta; echo t > ta/x; tar cf t.tar ta; rm -r ta; tar xf t.tar; is tar-roundtrip "t" "$(cat ta/x)"
is tar-pipe "ta/ ta/x" "$(echo $(tar cf - ta | tar tf -))"
is gzip-roundtrip "zz" "$(echo zz | gzip | gunzip)"
is env-i "1" "$(env -i A=1 $B/sh -c 'echo $A')"
is pipefail "1" "$(sh -c 'set -o pipefail; false | true; echo $?')"
is du-s "ok" "$([ "$(du -s ta | cut -f1)" -ge 0 ] && echo ok)"

cd /; rm -rf "$T"; [ ! -e "$T" ]; is cleanup "0" "$?"

echo "$G DONE pass=$pass fail=$fail"
[ "$fail" -eq 0 ]
