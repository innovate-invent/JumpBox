# Serve SSH sessions with the agent over each channel and check them with
# OpenSSH's client, on Linux (the test container) or macOS.
# Usage: ssh.sh [APE [LAUNCHER...]]. APE defaults to /out/jumpbox.com, built
# with DROPBEAR=1; LAUNCHER, such as `qemu-aarch64 ape-aarch64.elf`, runs it.
tests=$(cd "$(dirname "$0")" && pwd)
ape=$(cd "$(dirname "${1:-/out/jumpbox.com}")" && pwd)/$(basename "${1:-/out/jumpbox.com}")
shift
# The launcher is named by full path: some checks clear PATH before it runs.
launch=; [ $# -gt 0 ] && { launch="$(command -v "$1") ${*:2} "; }
# The agent reports its directory with symbolic links resolved (macOS's
# temporary directories are under one), so work under the resolved path.
cd "$(mktemp -d)" && cd "$(pwd -P)"
cp "$ape" jumpbox; T="$launch$PWD/jumpbox"
echo "machine: $($T uname -sm)"
failures=0
# A failure shows what the agent logged since the check started.
t(){ l=$(cat agent.log 2>/dev/null | wc -l); r=$(eval "$2" 2>&1); if [ "$r" = "$3" ]; then echo "ok $1"; else echo "FAIL $1: got [$r] want [$3]"; tail -n +$((l + 1)) agent.log 2>/dev/null | sed 's/^/  agent: /'; failures=$((failures + 1)); fi; }
# macOS has shasum but, before macOS 15, no sha256sum.
sum(){ if command -v sha256sum >/dev/null; then sha256sum "$@"; else shasum -a 256 "$@"; fi | cut -c1-64; }
# Each listening test gets its own port.
PORT=2300

ssh-keygen -q -t ed25519 -N '' -f key
ssh-keygen -q -t ed25519 -N '' -f other
mkdir keys; cp key.pub keys/authorized_keys
USER=$(id -un)
O="-o BatchMode=yes -o IdentitiesOnly=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR"
S="ssh -i key $O"
head -c 3000000 /dev/urandom > big

# Start an agent listening on a new port, and wait until the port is open.
listen(){
  PORT=$((PORT+1))
  "$@" -l 127.0.0.1:$PORT 2>>agent.log &
  # Without connecting: the agent serves one connection and exits.
  local hex=$(printf '%04X' $PORT)
  for i in $(seq 50); do
    if [ -e /proc/net/tcp ]; then grep -q ":$hex 00000000:0000 0A" /proc/net/tcp && break
    else lsof -nP -iTCP:$PORT -sTCP:LISTEN >/dev/null && break; fi
    sleep 0.1
  done
}

listen $T agent -k keys
t tcp-command "$S -p $PORT $USER@127.0.0.1 echo hi" hi
listen $T agent -k keys
t tcp-exit-status "$S -p $PORT $USER@127.0.0.1 exit 7; echo \$?" 7
listen $T agent -k keys
t tcp-input "$S -p $PORT $USER@127.0.0.1 jumpbox sha256sum < big | cut -c1-64" "$(sum big)"
listen $T agent -k keys
t tcp-wrong-key "ssh -i other $O -p $PORT $USER@127.0.0.1 echo hi >/dev/null 2>&1; echo \$?" 255
wait

P="-o ProxyCommand='$T agent -k keys 2>>agent.log'"
t stdio-command "$S $P $USER@stdio echo hi" hi
t stdio-input "$S $P $USER@stdio jumpbox sha256sum < big | cut -c1-64" "$(sum big)"
t stdio-agent-exits "$S $P $USER@stdio true; pgrep -f 'agent -k keys' | grep -c ." 0

# Terminals: -tt asks for one with no terminal here. Output comes through
# the terminal, with CR LF line ends, and an interactive shell echoes its
# input, so checks look for what only the shell's output holds.
nocr(){ tr -d '\r'; }
# The terminal's name differs by system (/dev/pts/0, /dev/ttys001); toybox's
# tty checks Cosmopolitan's ttyname() gives it, not /dev/tty.
t term-command "TERM=xterm-256color $S -tt $P $USER@term 'jumpbox tty | grep -c \"^/dev/.*[0-9]\\\$\"; echo \$TERM' </dev/null | nocr" "$(printf '1\nxterm-256color')"
# Input that ends before the command has written anything leaves its
# output to come through the terminal.
t term-input-ends "$S -tt $P $USER@term 'sleep 1; echo late' </dev/null | nocr" late
# The prompt comes before the output, on its line.
t term-shell "printf 'echo shell-\$((6*7))\\nexit 3\\n' | $S -tt $P $USER@term | nocr | grep -c 'shell-42'; echo \${PIPESTATUS[1]}" "$(printf '1\n3')"
t term-agent-exits "pgrep -f 'agent -k keys' | grep -c ." 0

# Dialling out: the operator listens, and the agent connects to it.
PORT=$((PORT+1))
# The agent tries until the operator's side is listening.
t dial-out "( for i in \$(seq 50); do $T agent -k keys -c 127.0.0.1:$PORT 2>>agent.log && break; sleep 0.2; done ) & $S -o ProxyCommand='$T nc -s 127.0.0.1 -p $PORT -l' $USER@dial echo hi" hi
wait

# The key stored inside the file is the default.
# The command comes from the file's name, which may start with "jumpbox"
# and end in .com; zip would add .zip to a name without an extension.
cp jumpbox jumpbox-keyed.com; mkdir -p z/jumpbox; cp key.pub z/jumpbox/authorized_keys
(cd z && zip -qr ../jumpbox-keyed.com jumpbox)
t embedded-key "$S -o ProxyCommand='$launch$PWD/jumpbox-keyed.com agent 2>>agent.log' $USER@zip echo hi" hi

# The host key is new for each run and never written to disk.
hk(){
  ssh -i key -o BatchMode=yes -o IdentitiesOnly=yes -o LogLevel=ERROR -o UserKnownHostsFile=kh$1 \
    -o StrictHostKeyChecking=accept-new -o ProxyCommand="$T agent -k keys 2>>agent.log" $USER@hk true
  cut -d' ' -f3 kh$1
}
t host-key-per-run "[ \"\$(hk 1)\" != \"\$(hk 2)\" ] && echo differ" differ
t host-key-not-written "ls /etc/dropbear ~/.ssh/id_dropbear 2>&1 | grep -vc 'No such'" 0

# Sessions: any login name, the agent's environment with its directory first
# in PATH, and the shell the agent names.
t any-login-name "$S $P nosuchuser@stdio echo hi" hi
t login-name-logged "grep -c \"Login name 'nosuchuser' taken as '$USER'\" agent.log" 1
t path-first "$S $P $USER@stdio 'echo \$PATH' | cut -d: -f1" "$PWD"
t run-by-name "$S $P $USER@stdio jumpbox echo hi" hi
t environment-kept "$S -o ProxyCommand='env JUMPBOX_TEST=kept $T agent -k keys 2>>agent.log' $USER@env 'echo \$JUMPBOX_TEST'" kept
printf '#!/bin/sh\necho shell "$@"\n' > myshell; chmod +x myshell
t shell-option "$S -o ProxyCommand='$T agent -k keys -s $PWD/myshell 2>>agent.log' $USER@sh echo hi" "shell -c echo hi"

# scp -O runs the agent's own scp, here with no other scp in PATH.
C="scp -O -q -i key $O -o ProxyCommand='env PATH=/nowhere $T agent -k keys 2>>agent.log'"
t scp-upload "$C big $USER@scp:$PWD/up && cmp big up && echo same" same
t scp-download "$C $USER@scp:$PWD/big down && cmp big down && echo same" same
# A command with shell syntax goes to the shell, which finds no scp here.
t scp-shell-syntax "$S -o ProxyCommand='env PATH=/nowhere $T agent -k keys 2>>agent.log' $USER@scp 'scp -t . </dev/null; echo \$?' 2>/dev/null" 127
t scp-quoted-path "$C big \"$USER@scp:'$PWD/a b'\" && cmp big 'a b' && echo same" same

# The agent ends with the session's channel (-X), without waiting for the
# client to disconnect: here OpenSSH's connection sharing keeps it connected.
# The keepalive is off, so only that can end it.
CM="-o ControlMaster=yes -o ControlPath=$PWD/cm -o ControlPersist=60"
t last-channel-ends-agent "$S $CM -o ProxyCommand='$T agent -k keys -K 0 2>>agent.log' $USER@cm echo hi; for i in \$(seq 50); do pgrep -f 'agent -k keys -K 0' >/dev/null || { echo gone; break; }; sleep 0.1; done" "hi
gone"
ssh -O exit -o ControlPath=$PWD/cm cm 2>/dev/null

# Serial lines and file pairs, through the link layer, with relay on the
# client's side. serial-line.py stands in for a serial line, noisy if asked.
R="$S -o ProxyCommand='$T relay"
head -c 200000 /dev/urandom > small
gone(){ for i in $(seq 150); do kill -0 $1 2>/dev/null || { echo gone; return; }; sleep 0.1; done; echo running; }
# Wait for an agent whose session is over, and return its exit status. One that
# lost its session would wait for another for ever.
ends(){ [ "$(gone $1)" = gone ] || { echo "FAIL agent still running 15 s after its session"; failures=$((failures + 1)); kill -9 $1; }; wait $1; }
files(){ $T agent -k keys -r m2a -w a2m "$@" 2>>agent.log & A=$!; }
files; t files-command "$R -r a2m -w m2a 2>>relay.log' $USER@files echo hi" hi
ends $A; rc=$?; t files-agent-exits "echo $rc" 0
files; t files-input "$R -r a2m -w m2a 2>>relay.log' $USER@files jumpbox sha256sum < big | cut -c1-64" "$(sum big)"
ends $A
files; t files-exit-status "$R -r a2m -w m2a 2>>relay.log' $USER@files exit 7; echo \$?" 7
ends $A
files -o slots=8; t files-slots-differ "$R -r a2m -w m2a' $USER@files echo hi 2>&1 | grep -c 'Protocol error'" 1
ends $A
# One program at a time writes a file: another says so, or waits its turn.
files; for i in $(seq 50); do [ -s a2m ] && break; sleep 0.1; done; sleep 0.5; B=$A
t files-in-use "$T agent -k keys -r m2a -w a2m -o lock-wait=1 2>&1 | grep -c 'a2m: .*busy'" 1
files -o lock-wait=10; sleep 0.5; kill $B; wait $B 2>/dev/null
t files-waits-for-lock "$R -r a2m -w m2a 2>>relay.log' $USER@files echo hi" hi
ends $A
# A side that vanishes mid-session, killed outright as Windows' ssh kills its
# ProxyCommand: the other side must notice within seconds, with short
# keepalive and timeout settings. logins waits for one more login than now.
logins(){ n=$(grep -c 'auth succeeded' agent.log); for i in $(seq 100); do [ "$(grep -c 'auth succeeded' agent.log)" -gt "$n" ] && break; sleep 0.1; done; }
n=$(grep -c 'auth succeeded' agent.log)
files -K 1 -o timeout=3
eval "$R -r a2m -w m2a 2>>relay.log' $USER@files sleep 100 &"; C=$!
logins; pkill -9 -f 'relay -r a2m'; kill -9 $C
t files-operator-vanishes "gone $A" gone
wait $A 2>/dev/null
# ServerAliveCountMax keeps ssh from giving up itself, so only relay's
# timeout can end the session.
files
eval "$R -o timeout=3 -r a2m -w m2a 2>>relay.log' -o ServerAliveInterval=1 -o ServerAliveCountMax=1000 $USER@files sleep 100 &"; C=$!
logins; pkill -9 -f 'agent -k keys -r m2a'
t files-agent-vanishes "gone $C" gone
wait $C $A 2>/dev/null
rm -f m2a a2m

# Several channels: the first an operator answers on carries the session, and
# failed ones are tried again. Nothing listens on the first port.
several(){ $T agent -k keys -c 127.0.0.1:1 -r m2a -w a2m -t $PWD/tty-a "$@" 2>several.log & A=$!; }
PORT=$((PORT+1)); several -l 127.0.0.1:$PORT
t several-files "$R -r a2m -w m2a 2>>relay.log' $USER@files echo hi" hi
ends $A; t several-agent-exits "echo $?" 0
t several-serving "grep -c 'serving m2a' several.log" 1
PORT=$((PORT+1)); several -l 127.0.0.1:$PORT
for i in $(seq 50); do grep -q "waiting on 127.0.0.1:$PORT" several.log && break; sleep 0.1; done
t several-listen "$S -p $PORT $USER@127.0.0.1 echo hi" hi
ends $A
# An operator who starts listening after the agent has failed to connect.
PORT=$((PORT+1)); $T agent -k keys -c 127.0.0.1:$PORT -c 127.0.0.1:1 2>several.log & A=$!
for i in $(seq 50); do grep -q "127.0.0.1:$PORT: Connection refused" several.log && break; sleep 0.1; done
t several-connect-later "$S -o ProxyCommand='$T nc -W 30 -s 127.0.0.1 -p $PORT -l' $USER@dial echo hi" hi
kill $A 2>/dev/null; wait $A
# -a finds a file pair beside the program, put there after the agent started.
$T agent -k keys -a 2>several.log & A=$!
sleep 1; dd if=/dev/zero of=jumpbox.to-agent bs=4096 count=65 2>/dev/null; cp jumpbox.to-agent jumpbox.from-agent
t find-files "$R -r jumpbox.from-agent -w jumpbox.to-agent 2>>relay.log' $USER@files echo hi" hi
ends $A
t find-files-serving "grep -c 'serving .*/jumpbox.to-agent' several.log" 1
rm -f m2a a2m jumpbox.to-agent jumpbox.from-agent

line(){ python3 "$tests/serial-line.py" $PWD/tty-a $PWD/tty-r "$@" & L=$!; for i in $(seq 50); do [ -e tty-r ] && break; sleep 0.1; done; }
serial(){ $T agent -k keys -t $PWD/tty-a "$@" 2>>agent.log & A=$!; }
line; serial
t serial-command "$R -t $PWD/tty-r 2>>relay.log' $USER@serial echo hi" hi
ends $A; rc=$?; t serial-agent-exits "echo $rc" 0
serial; t serial-input "$R -t $PWD/tty-r 2>>relay.log' $USER@serial jumpbox sha256sum < big | cut -c1-64" "$(sum big)"
ends $A; kill $L; wait $L 2>/dev/null; rm -f tty-a tty-r
# Byte streams: named pipes, whose other ends are joined to the line. Each
# session starts while the last one's relay may still be finishing.
line; mkfifo to-relay from-relay
cat tty-r 1<> to-relay & C1=$!; cat 0<> from-relay > tty-r & C2=$!
SR="$R -s -r to-relay -w from-relay 2>>relay.log' $USER@streams"
serial -K 2 -o timeout=5
t streams-command "$SR echo hi" hi
ends $A; rc=$?; t streams-agent-exits "echo $rc" 0
serial; t streams-input "$SR jumpbox sha256sum < big | cut -c1-64" "$(sum big)"
ends $A
serial; t streams-output "$SR cat $PWD/big | cat > back; sum back" "$(sum big)"
ends $A
serial; t streams-exit-status "$SR exit 7; echo \$?" 7
ends $A
# One program at a time reads a stream, except on macOS, whose kernel has no locks
# for named pipes (fifo_advlock() in XNU's bsd/miscfs/fifofs/fifo_vnops.c).
if [ "$(uname)" != Darwin ]; then
$T relay -s -r to-relay -w from-relay < <(sleep 3) >/dev/null 2>&1 & B=$!; sleep 0.5
t streams-in-use "$T relay -s -r to-relay -w from-relay -o lock-wait=1 </dev/null 2>&1 | grep -c 'to-relay, from-relay: .*busy'" 1
kill $B; wait $B 2>/dev/null
fi
t streams-missing "$T relay -s -r nowhere -w from-relay </dev/null 2>&1 | grep -c 'No such file'" 1
kill $C1 $C2 $L; wait $C1 $C2 $L 2>/dev/null; rm -f tty-a tty-r to-relay from-relay back
# A serial device among several channels, which appears after the agent starts.
several -t $PWD/tty-none; sleep 1; line
t several-serial "$R -t $PWD/tty-r 2>>relay.log' $USER@serial echo hi" hi
ends $A; kill $L; wait $L 2>/dev/null; rm -f tty-a tty-r
# One byte in 1,000 lost and another corrupted: two-thirds of 512-byte frames
# would be damaged, so the MTU is smaller.
line 0.001 0.001; serial -o mtu=128
t serial-noisy-input "$R -o mtu=128 -t $PWD/tty-r 2>>relay.log' $USER@serial jumpbox sha256sum < small | cut -c1-64" "$(sum small)"
ends $A; kill $L; wait $L 2>/dev/null
# A line slower than the agent's side: at 60,000 bytes/s what the command left
# takes longer to go than Dropbear waits before it exits.
line 0 0 1 60000; serial
t serial-slow-output "$R -t $PWD/tty-r 2>>relay.log' $USER@serial 'head -c 400000 $PWD/big' 2>/dev/null | cat > back; sum back" "$(head -c 400000 big > start; sum start)"
ends $A; kill $L; wait $L 2>/dev/null; rm -f tty-a tty-r back start

t refused-without-keys "$S -o ProxyCommand='$T agent -k nowhere 2>>agent.log' $USER@x echo hi >/dev/null 2>&1; echo \$?" 255
echo "--- agent log"; tail -5 agent.log
echo "$failures failed"
[ "$failures" = 0 ]
