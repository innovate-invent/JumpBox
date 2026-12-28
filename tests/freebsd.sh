#!/bin/sh
# Runs on FreeBSD: start the APE and compare what it lists with the system's
# own tools. Usage: freebsd.sh APE. The comparison of record layouts needs a
# C compiler and this file's directory beside process/, and is otherwise
# skipped.
ape=$(realpath "$1")
src=$(realpath "$(dirname "$0")/..")
work=$(mktemp -d)
failures=0
check() {
  if [ "$2" = "$3" ]; then echo "ok $1"; else echo "FAIL $1: got [$2] want [$3]"; failures=$((failures + 1)); fi
}
uname -a
cd "$work" || exit
cp "$ape" jumpbox; chmod 755 jumpbox; T=$work/jumpbox
check start "$($T echo hi 2>&1)" hi
if command -v cc >/dev/null; then
  check process-layout "$(cc -fsyntax-only -I"$src/process" "$src/tests/process-freebsd-layout.c" 2>&1)" ""
else echo "skip process-layout: no C compiler"; fi
# The mount table, which Cosmopolitan builds from getfsstat().
check df "$($T df / 2>&1 | tail -1 | awk '{print $NF}')" /
check mount "$($T mount 2>&1 | awk '{print $1, $3, $5}' | sort)" "$(mount -p | awk '{print $1, $2, $3}' | sort)"
check mount-refused "$($T mount -t ufs /dev/none /none 2>&1)" "mount: only for Linux: use this system's own command"
echo a > xa; check cp-no-attributes "$($T cp --preserve=all xa xb 2>&1; cat xb)" a
# Network interfaces and addresses, from the kernel's netlink.
check ip-names "$($T ip -o link 2>&1 | awk '{sub(/:$/, "", $2); print $2}' | sort)" "$(ifconfig -l | tr ' ' '\n' | sort)"
check ip-ipv4 "$($T ip -4 addr 2>&1 | awk '$1 == "inet" {sub(/\/.*/, "", $2); print $2}' | sort)" "$(ifconfig | awk '$1 == "inet" {print $2}' | sort)"
check ip-ipv6 "$($T ip -6 addr 2>&1 | awk '$1 == "inet6" {print $2}' | sort)" "$(ifconfig | awk '$1 == "inet6" {sub(/%.*/, "", $2); print $2"/"$4}' | sort)"
check ip-mtu "$($T ip link show lo0 2>&1 | awk 'NR == 1 {print $5}')" "$(ifconfig lo0 | awk 'NR == 1 {print $NF}')"
check ip-type "$($T ip link show lo0 2>&1 | grep -c link/loopback)" 1
check ip-route "$($T ip route 2>&1 | awk '$1 == "default" {print $3}')" "$(route -n get default 2>/dev/null | awk '$1 == "gateway:" {print $2}')"
check ip-refused "$($T ip link set lo0 down 2>&1)" "ip: only for Linux: use this system's own command"
# Processes, which JumpBox's process backend lists.
mkdir "a directory"; cd "a directory" || exit
/bin/sleep 300 & S=$!
cd "$work" || exit
field() { $T ps -o "$1=" -p "$2" 2>&1 | sed 's/^ *//; s/ *$//'; }
check ps "$(field pid $S)" $S
check ps-ppid "$(field ppid $S)" $$
check ps-user "$(field user $S)" "$(id -un)"
check ps-comm "$(field comm $S)" sleep
check ps-cmdline "$(field cmdline $S)" "/bin/sleep 300"
check ps-state "$(field s $S)" S
check ps-sizes "$(field vsz $S) $(field rss $S)" "$(ps -o vsz= -o rss= -p $S | awk '{print $1, $2}')"
check ps-start "$($T ps -o stime= -p $S 2>&1 | grep -c "$(ps -o lstart= -p $S | awk '{print substr($4, 1, 5)}')")" 1
check pidof "$($T pidof sleep 2>&1 | tr ' ' '\n' | grep -cx $S)" 1
check pgrep "$($T pgrep -f 'sleep 300' 2>&1 | grep -cx $S)" 1
check pwdx "$($T pwdx $S 2>&1)" "$S: $work/a directory"
nice -n 7 /bin/sleep 301 & N=$!; sleep 1
check ps-nice "$(field ni $N)" 7
kill -STOP $N; sleep 1; check ps-stopped "$(field s $N)" T; kill -CONT $N; kill $N
# The kernel cuts names to 19 bytes.
L=a-name-longer-than-nineteen-bytes; cp /bin/sleep $L; ./$L 302 & N=$!; sleep 1
check ps-long-name "$(field comm $N)" $L; kill $N
# Time units: a shell that spins for 3 s shows 1 to 4 s of CPU.
sh -c 'while :; do :; done' & B=$!; sleep 3; ours=$($T ps -o time= -p $B 2>&1 | awk -F: '{print $NF+0}'); kill $B
check ps-time "$(awk -v t="$ours" 'BEGIN {print (t >= 1 && t <= 4)}')" 1
# Every process both see: programs start and end between the two listings.
$T ps -A -o pid=,ppid=,uid=,comm= > ours 2>&1; ps -axww -o pid= -o ppid= -o uid= -o ucomm= > theirs
check ps-all "$(awk '$3 == "" || $4 == "" {next} NR == FNR {a[$1] = $2" "$3; next} $1 in a {n++; if (a[$1] != $2" "$3) bad++} END {print (n > 10), bad+0}' theirs ours)" "1 0"
check ps-init "$(field comm 1)" init
if [ "$(id -u)" = 0 ]; then
  check ps-account "$(su -m nobody -c '/bin/sleep 303 & echo $!' | { read -r P; field user "$P"; })" nobody
fi
$T killall sleep; (sleep 5; kill -9 $S 2>/dev/null) & wait $S; check killall "$?" 143
# Sessions served by the agent, without and with a terminal.
mkdir keys; ssh-keygen -q -t ed25519 -N "" -f key; cp key.pub keys/authorized_keys
session() {
  timeout 20 ssh "$1" -i key -o IdentitiesOnly=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
    -o LogLevel=ERROR -o "ProxyCommand=$T agent -k $work/keys 2>/dev/null" x "$2" 2>/dev/null </dev/null | tr -d '\r'
}
check session "$(session -T 'uname -s; tty')" "FreeBSD
not a tty"
check session-terminal "$(session -tt '[ -c "$(tty)" ] && test -t 0 && echo terminal')" terminal
check tty-name "$(session -tt "$T tty | cut -c1-9")" /dev/pts/
check tty-not "$($T tty < /dev/null)" "not a tty"
echo "$failures failed"
rm -r "$work"
[ "$failures" = 0 ]
