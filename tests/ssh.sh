# Runs in the test container: serve SSH sessions with the agent over each
# channel and check them with OpenSSH's client. Expects the APE in /out, built
# with DROPBEAR=1.
cd "$(mktemp -d)"
cp /out/toybox.com toybox; T=$PWD/toybox
t(){ r=$(eval "$2" 2>&1); [ "$r" = "$3" ] && echo "ok $1" || echo "FAIL $1: got [$r] want [$3]"; }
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
  local hex=$(printf '%04X' $PORT)
  for i in $(seq 50); do grep -q ":$hex 00000000:0000 0A" /proc/net/tcp && break; sleep 0.1; done
}

listen $T agent -k keys
t tcp-command "$S -p $PORT $USER@127.0.0.1 echo hi" hi
listen $T agent -k keys
t tcp-exit-status "$S -p $PORT $USER@127.0.0.1 exit 7; echo \$?" 7
listen $T agent -k keys
t tcp-input "$S -p $PORT $USER@127.0.0.1 sha256sum < big | cut -c1-64" "$(sha256sum big | cut -c1-64)"
listen $T agent -k keys
t tcp-wrong-key "ssh -i other $O -p $PORT $USER@127.0.0.1 echo hi >/dev/null 2>&1; echo \$?" 255
wait

P="-o ProxyCommand='$T agent -k keys 2>>agent.log'"
t stdio-command "$S $P $USER@stdio echo hi" hi
t stdio-input "$S $P $USER@stdio sha256sum < big | cut -c1-64" "$(sha256sum big | cut -c1-64)"
t stdio-agent-exits "$S $P $USER@stdio true; pgrep -f 'agent -k keys' | wc -l" 0

# Dialling out: the operator listens, and the agent connects to it.
PORT=$((PORT+1))
# The agent tries until the operator's side is listening.
t dial-out "( for i in \$(seq 50); do $T agent -k keys -c 127.0.0.1:$PORT 2>>agent.log && break; sleep 0.2; done ) & $S -o ProxyCommand='$T nc -s 127.0.0.1 -p $PORT -l' $USER@dial echo hi" hi
wait

# The key stored inside the file is the default.
# toybox picks the command from the file's name, which may start with "toybox"
# and end in .com; zip would add .zip to a name without an extension.
cp $T toybox-keyed.com; mkdir -p z/jumpbox; cp key.pub z/jumpbox/authorized_keys
(cd z && zip -qr ../toybox-keyed.com jumpbox)
t embedded-key "$S -o ProxyCommand='$PWD/toybox-keyed.com agent 2>>agent.log' $USER@zip echo hi" hi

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
t run-by-name "$S $P $USER@stdio toybox echo hi" hi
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

t refused-without-keys "$S -o ProxyCommand='$T agent -k nowhere 2>>agent.log' $USER@x echo hi >/dev/null 2>&1; echo \$?" 255
echo "--- agent log"; tail -5 agent.log
