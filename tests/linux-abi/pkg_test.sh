#!/usr/bin/bash
# LinuxBase package test (roadmap step 3): GNU bash and GNU coreutils as
# built by LinuxBase/build.sh. Run by pkg_run.c on TimeOS and by pkg_host.sh in
# a bubblewrap root on real Linux (the reference). Every check prints
# "PKG ok <name>" or "PKG FAIL <name>: <detail>"; the last line is
# "PKG DONE pass=N fail=M". Programs are called by their /usr/bin path so the
# busybox applets in /bin are not used by mistake.

shopt -s extglob
pass=0
fail=0
ok() { echo "PKG ok $1"; pass=$((pass + 1)); }
bad() { echo "PKG FAIL $1: $2"; fail=$((fail + 1)); }
expect() {  # name, wanted, command...
    local name=$1 want=$2 got
    shift 2
    got=$("$@" 2>&1)
    if [ "$got" = "$want" ]; then ok "$name"; else bad "$name" "got [$got] want [$want]"; fi
}

U=/usr/bin
T=/tmp/pkgtest.$$
$U/rm -rf "$T"
$U/mkdir -p "$T" && cd "$T" || { echo "PKG FAIL setup"; exit 1; }

# --- bash ---
expect "bash version" "5.3" eval 'echo ${BASH_VERSINFO[0]}.${BASH_VERSINFO[1]}'
a=(one two three)
expect "bash indexed array" "3 two" eval 'echo ${#a[@]} ${a[1]}'
declare -A m=([x]=1 [y]=2)
expect "bash associative array" "1 2" eval 'echo ${m[x]} ${m[y]}'
expect "bash [[ regex ]] and BASH_REMATCH" "abc123 123" eval '[[ abc123 =~ ^[a-z]+([0-9]+)$ ]] && echo ${BASH_REMATCH[0]} ${BASH_REMATCH[1]}'
expect "bash arithmetic" "42 7" eval 'echo $(( 6 * 7 )) $(( 2**3 - 1 ))'
s="a-b-c"
expect "bash parameter expansion" "a_b_c A-B-C 5 b-c" eval 'echo ${s//-/_} ${s^^} ${#s} ${s#*-}'
expect "bash here-string" "hello" eval 'read -r v <<< "hello"; echo $v'
expect "bash process substitution" "x" eval 'cat <(echo x)'
expect "bash function and local" "inner
outer" eval 'v=outer; f() { local v=inner; echo $v; }; f; echo $v'
expect "bash printf %q" "a\ b" eval "printf '%q' 'a b'"
expect "bash mapfile" "3 c" eval 'mapfile -t L < <(printf "a\nb\nc\n"); echo ${#L[@]} ${L[2]}'
expect "bash pipefail" "1" eval 'set -o pipefail; false | true; echo $?'
expect "bash trap EXIT in a subshell" "bye" eval '( trap "echo bye" EXIT; true )'
expect "bash brace expansion" "f1 f2 f3" eval 'echo f{1..3}'
expect "bash coproc" "PONG" eval 'coproc C { read l; echo ${l^^}; }; echo pong >&"${C[1]}"; read r <&"${C[0]}"; echo $r'
expect "bash background job and wait" "done 3" eval '( exit 3 ) & wait $!; echo done $?'
expect "bash \$(< file)" "content" eval 'echo content > f; echo $(< f)'
expect "bash extglob" "b.c" eval 'mkdir g && cd g && touch a.c b.c a.h && echo !(a*)'
expect "bash /dev/stdin redirection" "in" eval 'echo in | cat /dev/stdin'

# --- coreutils ---
expect "coreutils is the single binary" "coreutils" $U/basename "$($U/readlink $U/ls)"
expect "ls --version" "ls (GNU coreutils) 9.12" eval "$U/ls --version | $U/head -1"
printf '3\n1\n2\n3\n' > nums
expect "sort -n -u" "1 2 3 " eval "$U/sort -n -u nums | $U/tr '\n' ' '"
expect "sort | uniq -c" "1 1|1 2|2 3|" eval "$U/sort nums | $U/uniq -c | while read c v; do printf '%s %s|' \$c \$v; done"
expect "wc -l -w -c" "4 4 8" eval "echo \$($U/wc -l -w -c < nums)"
expect "cut -d -f" "b" eval "echo a:b:c | $U/cut -d: -f2"
expect "tr ranges" "HELLO" eval "echo hello | $U/tr a-z A-Z"
expect "head and tail" "2 3" eval "$U/seq 5 | $U/head -3 | $U/tail -2 | $U/tr '\n' ' ' | $U/cut -c1-3"
expect "seq -s" "1,2,3" $U/seq -s, 3
expect "sha256sum" "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" eval "printf abc | $U/sha256sum | $U/cut -d' ' -f1"
expect "md5sum" "900150983cd24fb0d6963f7d28e17f72" eval "printf abc | $U/md5sum | $U/cut -d' ' -f1"
expect "base64 round trip" "TimeOS" eval "echo TimeOS | $U/base64 | $U/base64 -d"
expect "date -u -d @0" "1970-01-01T00:00:00+0000" $U/date -u -d @0 +%Y-%m-%dT%H:%M:%S%z
$U/touch -d "2020-02-02 02:02:02" stamp
expect "touch -d and stat -c %Y" "1580608922" eval "TZ=UTC0 $U/touch -d '2020-02-02 02:02:02' stamp; $U/stat -c %Y stamp"
expect "stat -c %F %a" "regular empty file 640" eval "$U/chmod 640 stamp; $U/stat -c '%F %a' stamp"
$U/mkdir -p d/e/f && echo x > d/e/f/file && $U/ln -s e/f/file d/link
expect "mkdir -p, ln -s, readlink" "e/f/file" $U/readlink d/link
expect "readlink -f" "$T/d/e/f/file" $U/readlink -f d/link
expect "realpath" "$T/d/e" $U/realpath d/e/f/..
expect "cp -a keeps a symlink" "e/f/file" eval "$U/cp -a d d2 && $U/readlink d2/link"
expect "mv and cat" "x" eval "$U/mv d2/e/f/file d2/moved && $U/cat d2/moved"
expect "rm -r" "gone" eval "$U/rm -r d2 && [ ! -e d2 ] && echo gone"
expect "du -s (apparent size)" "1" eval "$U/du -s --apparent-size --block-size=1K d/e/f/file | $U/cut -f1"
expect "dd" "6+0 records in" eval "$U/dd if=/dev/zero of=z bs=512 count=6 2>&1 | $U/head -1"
expect "split and cat back" "6" eval "$U/seq 6 > s; $U/split -l 2 s part_; $U/cat part_* | $U/wc -l"
expect "paste" "1	a" eval "echo 1 > p1; echo a > p2; $U/paste p1 p2"
expect "join" "k v w" eval "echo 'k v' > j1; echo 'k w' > j2; $U/join j1 j2"
expect "comm" "b" eval "printf 'a\nb\n' > c1; printf 'a\nc\n' > c2; $U/comm -23 c1 c2"
expect "tee" "t t" eval "echo t | $U/tee tfile | $U/tr -d '\n'; echo -n ' '; $U/cat tfile"
expect "od -An -tx1" " 41 42" eval "printf AB | $U/od -An -tx1"
expect "expr" "6" $U/expr 2 \* 3
expect "factor" "84: 2 2 3 7" $U/factor 84
expect "test and [ ]" "yes" eval "$U/test -d d && $U/[ -f d/e/f/file ] && echo yes"
expect "env -i" "A=1" $U/env -i A=1
expect "printf" "07 x" $U/printf '%02d %s' 7 x
expect "nproc is a number" "ok" eval "[ \$($U/nproc) -ge 1 ] && echo ok"
expect "id -u" "0" $U/id -u
expect "df / (statfs)" "ok" eval "$U/df -P / >/dev/null && echo ok"
expect "sleep 0.2" "ok" eval "$U/sleep 0.2 && echo ok"
expect "timeout stops a long sleep" "124" eval "$U/timeout 0.3 $U/sleep 5; echo \$?"
expect "background sleep, kill builtin" "ok" eval "$U/sleep 5 & p=\$!; kill \$p; wait \$p 2>/dev/null; echo ok"
expect "sort -k with locale C" "a 2|b 1|" eval "printf 'b 1\na 2\n' | LC_ALL=C $U/sort -k1,1 | while read x y; do printf '%s %s|' \$x \$y; done"
expect "shred -u removes" "gone" eval "echo s > sh; $U/shred -u sh && [ ! -e sh ] && echo gone"
expect "install -m" "755" eval "$U/install -m 755 nums inst && $U/stat -c %a inst"
expect "truncate -s" "1000" eval "$U/truncate -s 1000 tr && $U/stat -c %s tr"

# --- tcc (with musl-dev): a compiler on TimeOS ---
if [ -x $U/tcc ]; then
    expect "tcc -v" "tcc version 0.9.28rc (x86_64 Linux)" $U/tcc -v
    printf '#include <stdio.h>\nint main(void) { printf("hello %%d\\n", 6 * 7); return 3; }\n' > hello.c
    expect "tcc compiles and links hello.c (static)" "" $U/tcc -static -o hello hello.c
    expect "hello runs, prints and exits 3" "hello 42 rc=3" eval './hello | $U/tr -d "\\n"; echo " rc=${PIPESTATUS[0]}"'
    printf 'int twice(int x);\n' > lib.h
    printf '#include "lib.h"\nint twice(int x) { return 2 * x; }\n' > lib.c
    printf '#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <math.h>\n#include "lib.h"\nstatic int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }\nint main(void) { int v[5] = { 5, 3, 9, 1, 7 }, i; char *p = malloc(32); qsort(v, 5, sizeof v[0], cmp); strcpy(p, "sorted"); printf("%%s", p); for (i = 0; i < 5; i++) printf(" %%d", v[i]); printf(" %%d %%.3f\\n", twice(21), sqrt(2.0)); free(p); return 0; }\n' > main.c
    expect "tcc: two files, a header, libm" "" $U/tcc -static -o prog main.c lib.c -lm
    expect "the program runs" "sorted 1 3 5 7 9 42 1.414" ./prog
    expect "tcc -c then link the objects" "sorted 1 3 5 7 9 42 1.414" eval "$U/tcc -c lib.c -o lib.o && $U/tcc -c main.c -o main.o && $U/tcc -static -o prog2 main.o lib.o -lm && ./prog2"
    printf '#include <stdio.h>\n#include <unistd.h>\n#include <sys/wait.h>\nint main(void) { int s; pid_t p = fork(); if (p == 0) _exit(5); waitpid(p, &s, 0); printf("child %%d\\n", WEXITSTATUS(s)); return 0; }\n' > fk.c
    expect "a compiled program forks and waits" "child 5" eval "$U/tcc -static -o fk fk.c && ./fk"
    expect "tcc -run" "hello 42" eval "$U/tcc -run hello.c; true"
else
    echo "PKG note: no /usr/bin/tcc, compiler checks skipped"
fi

cd /
$U/rm -rf "$T"
echo "PKG DONE pass=$pass fail=$fail"
[ "$fail" -eq 0 ]
