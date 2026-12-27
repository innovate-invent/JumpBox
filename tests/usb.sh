# Serve SSH sessions with the agent over an emulated USB device, in a Linux
# machine under QEMU, and check them with OpenSSH's client from outside it.
# Usage: usb.sh [--hid] [APE [VERSION]], in a container with /dev/kvm that has QEMU and
# a kernel with USB support (VERSION, default the only such one). APE defaults
# to /out/jumpbox.com, built with CHANNEL_USB=1. With --hid the device is a HID
# one, for a build with CHANNEL_HID=1.
tests=$(cd "$(dirname "$0")" && pwd)
# The agent's option, what the checks are called, the bytes they carry, about
# 50 kB/s being what reports of 64 bytes each ms allow, and what a device with
# several interfaces has.
o=-u name=usb size=3000000 hid=
[ "$1" != --hid ] || { shift; o=-H name=hid size=200000 hid=--hid; }
ape=${1:-/out/jumpbox.com}
version=${2:-$(cd /lib/modules && ls -d */kernel/drivers/usb/host | head -1 | cut -d/ -f1)}
cd "$(mktemp -d)"
failures=0
t(){ r=$(eval "$2" 2>&1); if [ "$r" = "$3" ]; then echo "ok $1 ($SECONDS s)"; else echo "FAIL $1: got [$r] want [$3]"; tail -5 console | sed 's/^/  machine: /'; failures=$((failures + 1)); fi; }

. "$tests/usb-machine.sh"
cp "$ape" jumpbox; chmod +x jumpbox
machine_files "$ape" "$version" sha256sum uname
machine_modules "$version" xhci-pci ehci-pci ${hid:+usbhid hid-generic}
echo "$o" > root/option
machine_init <<'I'
o=$(cat /option)
/jumpbox.com agent $o 1209:0001; echo "alone rc=$?"
/jumpbox.com agent $o nonsense; echo "nonsense rc=$?"
# The second channel, on which nothing listens, makes the agent wait.
while :; do
  /jumpbox.com agent -k /keys $o 1209:0001 -c 127.0.0.1:1
  echo "agent rc=$?"
done
I
machine_run $version -device qemu-xhci -chardev socket,id=usb,path=qemu,server=on,wait=off \
  -device usb-redir,chardev=usb &
trap 'kill $(jobs -p)' EXIT

plug(){ python3 "$tests/usb-device.py" $hid "$@" qemu line > device.log 2>&1 & D=$!; for i in $(seq 100); do grep -q ready device.log && break; sleep 0.1; done; }
unplug(){ kill $D 2>/dev/null; wait $D 2>/dev/null; }
# Wait until the console has PATTERN more than COUNT times.
said(){ for i in $(seq 300); do [ "$(grep -c "$1" console)" -gt "$2" ] && return; sleep 0.1; done; echo "nothing said: $1"; }
# ssh ends before its relay has, and two at once would take each other's bytes.
S="ssh -i key -o BatchMode=yes -o IdentitiesOnly=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ServerAliveInterval=5 -o ProxyCommand='flock $PWD/relay.lock $PWD/jumpbox relay -t $PWD/line 2>>relay.log' root@usb"
touch console
head -c $size /dev/urandom > big; sum=$(sha256sum < big | cut -c1-64)

t $name-missing "said 'alone rc=1' 0; grep -m1 -c '1209:0001: No such device' console" 1
t $name-bad-id "said 'nonsense rc=1' 0; grep -c 'needs VID:PID' console" 1
# Plugged in while the agent waits.
sleep 1; plug
t $name-command "$S echo hi" hi
t $name-agent-exits "said 'agent rc=0' 0" ''
t $name-exit-status "$S exit 7; echo \$?" 7
t $name-input "$S sha256sum < big | cut -c1-64" "$sum"
t $name-output "$S 'head -c $size /dev/zero' | sha256sum | cut -c1-64" "$(head -c $size /dev/zero | sha256sum | cut -c1-64)"
t $name-both-ways "$S cat < big | sha256sum | cut -c1-64" "$sum"
s=$(date +%s%N); eval "$S 'cat > /dev/null'" < big; e=$(date +%s%N)
echo "   $size bytes in at $((size * 1000 / ((e - s) / 1000))) kB/s"
s=$(date +%s%N); eval "$S 'head -c $size /dev/zero'" > /dev/null; e=$(date +%s%N)
echo "   $size bytes out at $((size * 1000 / ((e - s) / 1000))) kB/s"
# One program at a time has the interface.
t $name-in-use "$S '/jumpbox.com agent $o 1209:0001 2>&1'" 'agent: 1209:0001: Device or resource busy'
# Unplugged during a session.
n=$(grep -c 'agent rc=' console)
eval "$S 'echo started; sleep 100' > started &"; C=$!
for i in $(seq 100); do [ -s started ] && break; sleep 0.1; done; unplug
t $name-unplugged "said 'agent rc=' $n" ''
kill $C 2>/dev/null; wait $C 2>/dev/null
plug
t $name-plugged-in-again "$S echo hi" hi
unplug; plug --composite
t $name-composite "$S echo hi" hi
unplug
if [ "$hid" ]; then
  plug --drop 50
  t hid-lost-reports "$S cat < big | cmp - big; $S 'head -c 50000 /dev/zero' | wc -c" 50000
  unplug
fi
echo "$failures failed"
[ "$failures" = 0 ]
