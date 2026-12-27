# Serve SSH sessions with the agent over an emulated USB device, in a Linux
# machine under QEMU, and check them with OpenSSH's client from outside it.
# Usage: usb.sh [APE [VERSION]], in a container with /dev/kvm that has QEMU and
# a kernel with USB support (VERSION, default the only such one). APE defaults
# to /out/jumpbox.com, built with CHANNEL_USB=1.
tests=$(cd "$(dirname "$0")" && pwd)
ape=${1:-/out/jumpbox.com}
version=${2:-$(cd /lib/modules && ls -d */kernel/drivers/usb/host | head -1 | cut -d/ -f1)}
cd "$(mktemp -d)"
failures=0
t(){ r=$(eval "$2" 2>&1); if [ "$r" = "$3" ]; then echo "ok $1 ($SECONDS s)"; else echo "FAIL $1: got [$r] want [$3]"; tail -5 console | sed 's/^/  machine: /'; failures=$((failures + 1)); fi; }

# The machine: a shell, a few tools with their libraries, and USB's modules.
mkdir -p root/{bin,dev,proc,sys,tmp,keys,etc,root,lib/modules}
cp "$ape" root/jumpbox.com; cp "$ape" jumpbox; chmod +x root/jumpbox.com jumpbox
for p in bash sh mount cat sleep sha256sum head insmod uname; do
  f=$(readlink -f "$(command -v $p)"); cp "$f" root/bin/$p
  ldd "$f" | grep -o '/[^ ]*' | while read -r l; do mkdir -p "root$(dirname "$l")"; cp -Ln "$l" "root$l"; done
done
modprobe -S "$version" -a --show-depends xhci-pci ehci-pci | awk '/^insmod/ && !seen[$2]++ {print $2}' > modules
while read -r m; do cp "$m" root/lib/modules/; echo "/lib/modules/$(basename "$m")"; done < modules > root/lib/modules/order
ssh-keygen -q -t ed25519 -N '' -f key; cp key.pub root/keys/authorized_keys
echo 'root:x:0:0:root:/root:/bin/sh' > root/etc/passwd
echo /bin/sh > root/etc/shells
cat > root/init <<'I'
#!/bin/sh
export PATH=/bin HOME=/root
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev
mkdir() { /jumpbox.com mkdir "$@"; }
mkdir -p /dev/pts; mount -t devpts devpts /dev/pts
while read -r m; do insmod $m; done < /lib/modules/order
/jumpbox.com agent -u 1209:0001; echo "alone rc=$?"
/jumpbox.com agent -u nonsense; echo "nonsense rc=$?"
# The second channel, on which nothing listens, makes the agent wait.
while :; do
  /jumpbox.com agent -k /keys -u 1209:0001 -c 127.0.0.1:1
  echo "agent rc=$?"
done
I
chmod +x root/init
(cd root && find . | cpio -o -H newc --quiet) > initrd
qemu-system-x86_64 -enable-kvm -cpu host -smp 2 -m 1G -display none -no-reboot \
  -kernel /boot/vmlinuz-$version -initrd initrd -append 'console=ttyS0 quiet panic=-1' \
  -serial file:console -device qemu-xhci -chardev socket,id=usb,path=qemu,server=on,wait=off \
  -device usb-redir,chardev=usb &
trap 'kill %1' EXIT

plug(){ python3 "$tests/usb-device.py" "$@" qemu line > device.log 2>&1 & D=$!; for i in $(seq 100); do grep -q ready device.log && break; sleep 0.1; done; }
unplug(){ kill $D 2>/dev/null; wait $D 2>/dev/null; }
# Wait until the console has PATTERN more than COUNT times.
said(){ for i in $(seq 300); do [ "$(grep -c "$1" console)" -gt "$2" ] && return; sleep 0.1; done; echo "nothing said: $1"; }
# ssh ends before its relay has, and two at once would take each other's bytes.
S="ssh -i key -o BatchMode=yes -o IdentitiesOnly=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ServerAliveInterval=5 -o ProxyCommand='flock $PWD/relay.lock $PWD/jumpbox relay -t $PWD/line 2>>relay.log' root@usb"
touch console
head -c 3000000 /dev/urandom > big; sum=$(sha256sum < big | cut -c1-64)

t usb-missing "said 'alone rc=1' 0; grep -m1 -c '1209:0001: No such device' console" 1
t usb-bad-id "said 'nonsense rc=1' 0; grep -c 'needs VID:PID' console" 1
# Plugged in while the agent waits.
sleep 1; plug
t usb-command "$S echo hi" hi
t usb-agent-exits "said 'agent rc=0' 0" ''
t usb-exit-status "$S exit 7; echo \$?" 7
t usb-input "$S sha256sum < big | cut -c1-64" "$sum"
t usb-output "$S 'head -c 3000000 /dev/zero' | sha256sum | cut -c1-64" "$(head -c 3000000 /dev/zero | sha256sum | cut -c1-64)"
t usb-both-ways "$S cat < big | sha256sum | cut -c1-64" "$sum"
s=$(date +%s%N); eval "$S 'cat > /dev/null'" < big; e=$(date +%s%N)
echo "   3 MB in at $((3000000000 / ((e - s) / 1000))) kB/s"
# One program at a time has the interface.
t usb-in-use "$S '/jumpbox.com agent -u 1209:0001 2>&1'" 'agent: 1209:0001: Device or resource busy'
# Unplugged during a session.
n=$(grep -c 'agent rc=' console)
eval "$S 'echo started; sleep 100' > started &"; C=$!
for i in $(seq 100); do [ -s started ] && break; sleep 0.1; done; unplug
t usb-unplugged "said 'agent rc=' $n" ''
kill $C 2>/dev/null; wait $C 2>/dev/null
plug
t usb-plugged-in-again "$S echo hi" hi
unplug; plug --composite
t usb-composite "$S echo hi" hi
unplug
echo "$failures failed"
[ "$failures" = 0 ]
