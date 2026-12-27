# Serve SSH sessions with the agent over a USB gadget of the kernel's own, whose
# endpoint files `relay -s` uses, both in one Linux machine under QEMU: the
# dummy_hcd module joins its device side to its host side.
# Usage: usb-gadget.sh [--hid] [APE [VERSION]], in the same container as usb.sh,
# with python3 and OpenSSH's client. --hid does it with the kernel's HID gadget
# and its one device file.
tests=$(cd "$(dirname "$0")" && pwd)
# Bytes to carry each way, and both ways at once.
hid= size=3000000 even=262144
[ "$1" != --hid ] || { shift; hid=1 size=100000 even=32768; }
ape=${1:-/out/jumpbox.com}
version=${2:-$(cd /lib/modules && ls -d */kernel/drivers/usb/gadget | head -1 | cut -d/ -f1)}
cd "$(mktemp -d)"
. "$tests/usb-machine.sh"
machine_files "$ape" "$version" sha256sum uname ssh ln grep cut date
machine_modules "$version" dummy_hcd ${hid:+usb_f_hid usbhid hid-generic} $([ "$hid" ] || echo usb_f_fs)
[ -z "$hid" ] || : > root/hid
# What FunctionFS wants on ep0, one write each: descriptors for full and high
# speed (struct usb_functionfs_descs_head_v2 in linux/usb/functionfs.h), of a
# vendor-specific interface with a bulk endpoint in, ep1, and one out, ep2;
# then no strings.
python3 - <<'P'
import struct
def speed(packet):
    return (struct.pack("<BBBBBBBBB", 9, 4, 0, 0, 2, 0xff, 0, 0, 0)
            + struct.pack("<BBBBHB", 7, 5, 0x81, 2, packet, 0)
            + struct.pack("<BBBBHB", 7, 5, 0x02, 2, packet, 0))
body = struct.pack("<II", 3, 3) + speed(64) + speed(512)
open("root/descriptors", "wb").write(struct.pack("<III", 3, 12 + len(body), 1 | 2) + body)
open("root/strings", "wb").write(struct.pack("<IIII", 2, 16, 0, 0))
# The HID gadget's report descriptor: a vendor-defined usage page, and 64 bytes
# each way without report numbers.
open("root/reports", "wb").write(bytes.fromhex(
    "0600ff 0901 a101 1500 26ff00 7508 9540 0901 8102 0902 9102 c0"))
P
cp key root/key
head -c $size /dev/urandom > root/big; head -c $even /dev/urandom > root/even
echo $size > root/size
machine_init <<'I'
failures=0
t(){ r=$(eval "$2" 2>&1); if [ "$r" = "$3" ]; then echo "ok $1"; else echo "FAIL $1: got [$r] want [$3]"; cat /agent.log /relay.log; failures=$((failures + 1)); fi; }
mount -t configfs configfs /sys/kernel/config
g=/sys/kernel/config/usb_gadget/g
mkdir -p $g/configs/c.1
echo 0x1209 > $g/idVendor; echo 0x0001 > $g/idProduct
if [ -e /hid ]; then
  name=hid-gadget o=-H files='-r /dev/hidg0 -w /dev/hidg0'
  f=$g/functions/hid.jumpbox
  mkdir $f
  echo 64 > $f/report_length; cat /reports > $f/report_desc
  ln -s $f $g/configs/c.1
else
  name=gadget o=-u files='-r /ffs/ep2 -w /ffs/ep1'
  mkdir -p $g/functions/ffs.jumpbox /ffs
  ln -s $g/functions/ffs.jumpbox $g/configs/c.1
  mount -t functionfs jumpbox /ffs
  exec 3<> /ffs/ep0
  cat /descriptors >&3; cat /strings >&3
fi
bind(){ echo dummy_udc.0 > $g/UDC; }
unbind(){ echo > $g/UDC; }
# Agents one after another, each for one session, with OPTIONS, in place of
# any started before, once the last is idle: killed at the end of a session, it
# would leave that session's relay asking for an answer.
: > /agent.log; : > /relay.log
agents(){
  [ -z "$agents" ] || { until tail -n 1 /agent.log | grep -q 'waiting on'; do sleep 0.1; done; sleep 0.5; kill $agents; /jumpbox.com pkill -f 'agent -k'; wait $agents; } 2>/dev/null
  while :; do /jumpbox.com agent -k /keys "$@" $o 1209:0001 -c 127.0.0.1:1 2>>/agent.log; echo "agent rc=$?" >> /agent.log; done &
  agents=$!
}
agents
# The ssh command, with OPTIONS for relay.
session(){ echo "ssh -i /key -o BatchMode=yes -o IdentitiesOnly=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ServerAliveInterval=5 -o ProxyCommand='/jumpbox.com relay -s $* $files 2>>/relay.log' root@usb"; }
S=$(session)
sum(){ sha256sum "$@" | cut -c1-64; }
big=$(sum /big); even=$(sum /even)
# The operator starts before the device is plugged in, except that a HID
# gadget's file isn't there before.
[ ! -e /hid ] || bind
( sleep 2; [ -e /hid ] || bind ) &
t $name-before-plugged-in "$S echo hi" hi
# No wait between sessions: each relay waits for the last to finish.
for i in 1 2 3 4 5; do t $name-command-$i "$S echo $i" $i; done
t $name-exit-status "$S exit 7; echo \$?" 7
t $name-agent-exits "grep 'agent rc=' /agent.log | grep -vc 'rc=0'" 0
t $name-input "$S sha256sum < /big | cut -c1-64" $big
t $name-output "$S cat /big | sum" $big
t $name-both-ways "$S cat < /even | sum" $even
# Segments whose frames mostly fill a packet of 512 bytes, so that transfers
# end in empty ones: a frame adds 5 bytes to the segment, 1 or 2 of COBS and a
# zero.
for mtu in 504 505; do
  agents -o mtu=$mtu
  t $name-mtu-$mtu "$(session -o mtu=$mtu) cat < /even | sum" $even
done
agents
# A second relay on the endpoints says so instead of taking bytes.
t $name-in-use "sleep 3 | /jumpbox.com relay -s $files > /dev/null 2>&1 & sleep 0.5; /jumpbox.com relay -s $files -o lock-wait=1 < /dev/null 2>&1 | grep -c busy" 1
size=$(cat /size)
s=$(date +%s%N); eval "$S 'cat > /dev/null'" < /big; e=$(date +%s%N)
echo "   $size bytes in at $((size * 1000 / ((e - s) / 1000))) kB/s"
s=$(date +%s%N); eval "$S 'cat /big'" > /dev/null; e=$(date +%s%N)
echo "   $size bytes out at $((size * 1000 / ((e - s) / 1000))) kB/s"
if [ ! -e /hid ]; then
# Unplugged during a session: relay says so and ends.
: > /relay.log
eval "$S 'echo started; sleep 100' > /started &"
for i in $(/jumpbox.com seq 100); do [ -s /started ] && break; sleep 0.1; done
unbind
t $name-unplugged "for i in \$(/jumpbox.com seq 100); do grep -q 'relay:' /relay.log && break; sleep 0.1; done; grep -c 'endpoint shutdown' /relay.log" 1
else
# The HID gadget's file only stops taking reports, so the agent notices.
n=$(grep -c 'agent rc=' /agent.log)
eval "$S 'echo started; sleep 100' > /started &"
for i in $(/jumpbox.com seq 100); do [ -s /started ] && break; sleep 0.1; done
unbind
t $name-unplugged "for i in \$(/jumpbox.com seq 100); do [ \$(grep -c 'agent rc=' /agent.log) -gt $n ] && break; sleep 0.1; done; [ \$(grep -c 'agent rc=' /agent.log) -gt $n ] && echo ended" ended
/jumpbox.com pkill -f 'relay -s'
fi
bind
t $name-plugged-in-again "$S echo hi" hi
echo "$failures failed"
# The kernel writes to the console past what is still waiting there.
sleep 1; echo o > /proc/sysrq-trigger; sleep 10
I
touch console
machine_run $version & Q=$!
tail -f --pid=$Q console & 
wait $Q; sleep 1.2
grep -q '^0 failed' console
