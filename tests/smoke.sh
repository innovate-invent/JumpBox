# Usage: smoke.sh [APE], by default /out/jumpbox.com as the test container has
# it. Runs each check in a new directory and exits non-zero if any fails.
ape=$(cd "$(dirname "${1:-/out/jumpbox.com}")" && pwd)/$(basename "${1:-/out/jumpbox.com}")
cd "$(mktemp -d)"; cp "$ape" jumpbox; T=$PWD/jumpbox; file $T
$T | wc -w; $T
echo "--- tests"
failures=0
t(){ r=$(eval "$2" 2>&1); if [ "$r" = "$3" ]; then echo "ok $1"; else echo "FAIL $1: got [$r] want [$3]"; failures=$((failures + 1)); fi; }
mkdir d; printf 'b\na\nc\n' > d/f; ln -s f d/l
t cat "$T cat d/f | head -1" b
t sort "$T sort d/f | tr '\n' ' '" "a b c "
t sed "echo hello | $T sed 's/l*o/X/'" heX
t grep "$T grep -c a d/f" 1
t find "$T find d -name f" d/f
t ls "$T ls d | tr '\n' ' '" "f l "
t stat "$T stat -c %s d/f" 6
t readlink "$T readlink d/l" f
t sha256 "$T sha256sum d/f | cut -c1-64" "$(sha256sum d/f | cut -c1-64)"
t md5 "$T md5sum d/f | cut -c1-32" "$(md5sum d/f | cut -c1-32)"
t cp "$T cp -a d e && cmp d/f e/f && echo y" y
t tar "$T tar cf x.tar d && tar tf x.tar | wc -l" 3
t untar "mkdir u; $T tar xf x.tar -C u && cat u/d/f | head -1" b
t tgz "$T tar czf x.tgz d && tar tzf x.tgz | wc -l" 3
t gzip "echo hi | $T gzip | gzip -d" hi
t gunzip "echo hi | gzip | $T gzip -d" hi
t hostname "$T hostname" "$(hostname)"
t hostname-set "$T hostname x 2>&1; echo \$?" "hostname: setting the name isn't supported
1"
t uptime "$T uptime | grep -c ' up .*load average'" 1
t free "$T free | grep -c '^Mem:'" 1
t getconf "$T getconf PAGESIZE" "$(getconf PAGESIZE)"
t getconf-cs "$T getconf PATH | grep -c /bin" 1
t w "$T w | head -1 | cut -c1-4" USER
t df "$T df / | tail -1 | awk '{print \$NF}'" /
# toybox and coreutils hide different pseudo filesystems, so count only the
# root filesystem's row rather than comparing the two listings.
t df-all "$T df | awk '\$NF == \"/\"' | wc -l" 1
# Network addresses, from the kernel; netlink.sh has the rest.
t ip "$T ip addr show dev lo | grep -c ' 127.0.0.1/8 '" 1
t ip-link "$T ip link show lo | grep -c 'link/loopback'" 1
# Processes, from /proc on Linux.
sleep 60 & S=$!
t ps "$T ps -o pid= -p $S | tr -d ' '" $S
t pidof "$T pidof sleep | grep -cw $S" 1
t pgrep "$T pgrep -x sleep | grep -cx $S" 1
t pwdx "$T pwdx $$" "$$: $PWD"
# A killed child stays a zombie until waited for, so wait here, not in t.
$T killall sleep; wait $S; t killall "echo $?" 143
t xargs "echo a b | $T xargs -n1 echo | wc -l" 2
t date "$T date -u -d @0 +%Y" 1970
t mv "$T mv e g && ls -d g" g
t rm "$T rm -r g && [ ! -e g ] && echo y" y
t timeout "$T timeout 1 sleep 5; echo \$?" 124
t kill "$T kill -l | wc -l | grep -q . && echo y" y
t patch "printf '%s\n' '--- d/f' '+++ d/f' '@@ -1,3 +1,3 @@' '-b' '+B' ' a' ' c' | $T patch -p0 >/dev/null; head -1 d/f" B
t tail "$T tail -n1 d/f" c
t env "X=1 $T printenv X" 1
ln -s $T wc; t argv0 "printf 'a\n' | ./wc -l" 1
cp $T echo.com; t argv0com "./echo.com hi" hi
t split "$T seq 5 | $T split -l2 - s && ls s* | wc -l" 3
# mkfifo, device nodes, dispatch, timezones, tail -f
t mkfifo "$T mkfifo -m 600 pp && $T stat -c '%F %a' pp" "FIFO (named pipe) 600"
t fifoio "(echo via > pp &) ; $T cat pp" via
t cpfifo "$T cp -a pp pq && $T test -p pq && echo y" y
t tarfifo "$T tar cf pf.tar pp && mkdir pd && $T tar xf pf.tar -C pd && $T test -p pd/pp && echo y" y
cp $T echo.exe; t argv0exe "./echo.exe hi" hi
cp $T ECHO.COM; t selfcom "cp $T jumpbox.com; ./jumpbox.com echo hi" hi
t unknown "$T nosuch.com 2>&1 | grep -c '^jumpbox: Unknown'" 1
cp $T toybox-1.com; t toybox-name "./toybox-1.com echo hi" hi
t berlin "TZ=Europe/Berlin $T date -d @0 +%Z" CET
t kolkata "TZ=Asia/Kolkata $T date -d @0 +%H:%M" 05:30
# Names any bytes can make up: newline, control character, trailing dot and space, malformed UTF-8
odd(){ mkdir o; for n in $'a\nb' $'a\001b' a. 'a ' $'a\377'; do $T touch "o/$n" && $T mkdir "o/d$n" && $T touch m && $T mv m "o/m$n"; done; }
t oddnames "odd; $T cp -a o p && $T tar cf o.tar o && mkdir q && $T tar xf o.tar -C q && diff -r o p && diff -r o q/o && ls -A o -b | wc -l" 15
t date-percent "$T date -u -d @0 +%Y%" 1970%
t date-epoch "$T date -u -D %s -d 1234567890 +%F" 2009-02-13
# Matching goes on after a NUL, which tar --transform's names rely on.
t sed-nul "printf 'one\0two' | $T sed s/t/x/ | od -An -c | tr -d ' \n'" 'one\0xwo'
t tar-xform "mkdir -p x1/x2 && $T tar c --xform 's#^.+/##x' x1/x2 | $T tar t" x2/
# Standard input can be followed: a pipe to its end, a file as it grows.
t tail-pipe "printf 'a\nb\n' | timeout 5 $T tail -f -n1; echo \$?" "b
0"
echo one > grows; (sleep .5; echo two >> grows) &
t tail-stdin "timeout 2 $T tail -f < grows" "one
two"
# Extended attributes, where this directory's filesystem keeps them.
if python3 -c 'import os; os.setxattr("d/f", "user.jumpbox", b"kept")' 2>/dev/null; then
  t cp-xattr "$T cp --preserve=xattr d/f xa && python3 -c 'import os; print(os.getxattr(\"xa\", \"user.jumpbox\").decode())'" kept
  t cp-no-xattr "$T cp d/f xb && python3 -c 'import os; print(os.listxattr(\"xb\"))'" "[]"
else echo "skip cp-xattr: no user attributes here"; fi
t mount "$T mount | grep -c ' on / type '" 1
# run: a command line with the system's interpreter, or a program directly.
t run-c "$T run -c 'echo \"a  b\"; exit 3'; echo \$?" "a  b
3"
t run-program "$T run printf '%s-' x 'y z'" "x-y z-"
t run-multiplexer-c "$T -c 'echo hi'" hi
# With neither, the interpreter reads commands from standard input; a login
# shell's name, starting with "-", runs it too. An APE started by execve() on
# Linux runs through its shell script header, which starts it again by its
# path, so the name comes from a link (./-jumpbox, as $0 must not start with -).
t run-interpreter "printf 'echo \$((6*7))\\nexit 4\\n' | $T run; echo \$?" "42
4"
t run-multiplexer-login "ln -s $T ./-jumpbox && echo 'echo hi' | ./-jumpbox" hi
# pty is for Windows' pseudoconsole; elsewhere it refuses.
t pty-refused "$T pty true 2>&1 | grep -c pseudoconsole; $T pty true 2>/dev/null; echo \$?" "1
1"
echo "$failures failed"
[ "$failures" = 0 ]
