#!/bin/bash
# Runs on an Apple Silicon Mac: start the APE with no C compiler on PATH.
# Usage: macos.sh DIR, where DIR holds jumpbox.com, ape-m1 and ape-m1.c.
out=$(cd "$1" && pwd)
src=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
failures=0
check() {
  if [ "$2" = "$3" ]; then echo "ok $1"; else echo "FAIL $1: got [$2] want [$3]"; failures=$((failures + 1)); fi
}
sw_vers; uname -m; csrutil status; shasum -a 256 "$out"/*
chmod 755 "$out/jumpbox.com" "$out/ape-m1"
mkdir "$work/bin"
for c in sh bash dd gzip mkdir chmod mv uname cat; do ln -s "$(command -v $c)" "$work/bin/$c"; done
# Run with a bare environment: $1 is the home directory, the rest the command.
bare() { home=$1; shift; mkdir -p "$home"; env -i PATH="$work/bin" HOME="$home" TMPDIR="$home/" "$@" 2>&1; }

check no-cc "$(bare "$work/h0" sh -c 'type cc >/dev/null 2>&1 && echo yes || echo no')" no
codesign -dvv "$out/ape-m1" 2>&1
check loader-signature "$(codesign -v "$out/ape-m1" 2>&1 && echo valid)" valid
# The loader on its own, then compiled here by Apple's clang for comparison.
check zig-loader "$(bare "$work/h1" "$out/ape-m1" "$out/jumpbox.com" echo hi)" hi
cc -w -O -o "$work/apple-m1" "$out/ape-m1.c"
check apple-loader "$(bare "$work/h2" "$work/apple-m1" "$out/jumpbox.com" echo hi)" hi
# The whole file, extracting its loader.
for s in sh bash; do check "start-$s" "$(bare "$work/h-$s" $s "$out/jumpbox.com" echo hi)" hi; done
check direct "$(bare "$work/h3" bash -c '"$0" echo hi' "$out/jumpbox.com")" hi
check cached "$(bare "$work/h3" bash -c '"$0" echo again' "$out/jumpbox.com")" again
check direct-zsh "$(bare "$work/h4" /bin/zsh -c '"$0" echo hi' "$out/jumpbox.com")" hi
cmp "$work/h3/.ape-1.10" "$out/ape-m1"; check extracted "$?" 0
# As a browser download would be.
cp "$out/jumpbox.com" "$work/jumpbox"; xattr -w com.apple.quarantine '0081;00000000;Test;' "$work/jumpbox"
check quarantined "$(bare "$work/h5" bash "$work/jumpbox" echo hi)" hi
T="$work/h3/.ape-1.10 $out/jumpbox.com"
check sha256 "$($T sha256sum "$out/ape-m1.c" | cut -c1-64)" "$(shasum -a 256 "$out/ape-m1.c" | cut -c1-64)"
check timezone "$(TZ=Europe/Berlin $T date -d @0 +%Z 2>&1)" CET
cd "$work"; check mkfifo "$($T mkfifo pp 2>&1; [ -p pp ] && echo fifo)" fifo
echo a > tf; ($T tail -f tf > tail.out 2>&1 & p=$!; sleep 1; echo b >> tf; sleep 1; kill $p)
check tail-f "$(tr '\n' ' ' < tail.out)" "a b "
check tar "$($T tar cf x.tar tf 2>&1 && $T tar tf x.tar 2>&1)" tf
echo a > xa; xattr -w user.jumpbox kept xa
check cp-xattr "$($T cp --preserve=xattr xa xb 2>&1; xattr -p user.jumpbox xb 2>&1)" kept
# Names macOS allows, then malformed UTF-8, which it doesn't.
mkdir odd; for n in $'a\nb' $'a\001b' a. 'a '; do $T touch "odd/$n" 2>&1; $T mkdir "odd/d$n" 2>&1; done
check odd-names "$(ls odd | od -c | md5)" "$(mkdir odd2; for n in $'a\nb' $'a\001b' a. 'a '; do touch "odd2/$n"; mkdir "odd2/d$n"; done; ls odd2 | od -c | md5)"
check bad-utf8 "$($T touch $'odd/a\377' 2>/dev/null; echo $?)" 1
# Commands that read system information.
check gzip "$(echo hi | $T gzip | gzip -d)" hi
check hostname "$($T hostname 2>&1)" "$(hostname)"
check uptime "$($T uptime 2>&1 | grep -c ' up .*load average')" 1
check free "$($T free 2>&1 | grep -c '^Mem:')" 1
check getconf "$($T getconf PAGESIZE 2>&1)" "$(getconf PAGESIZE)"
check w "$($T w 2>&1 | head -1 | cut -c1-4)" USER
# The mount table, which Cosmopolitan builds from getfsstat() on macOS.
check df "$($T df / 2>&1 | tail -1 | awk '{print $NF}')" /
check df-all "$($T df 2>&1 | grep -c ' /$')" 1
# The Data volume shares its device number with /, so look for both.
check df-data "$($T df /System/Volumes/Data 2>&1 | tail -1 | awk '{print $NF}')" /System/Volumes/Data
check mount "$($T mount 2>&1 | grep -c ' on / type apfs')" 1
check mount-refused "$($T mount -t apfs /dev/none /none 2>&1)" "mount: only for Linux: use this system's own command"
check umount-refused "$($T umount /none 2>&1)" "umount: only for Linux: use this system's own command"
# When df can't find the root, show the mount table and each mount's device
# number and filesystem ID, to tell the two apart.
if ! $T df 2>&1 | grep -q ' /$'; then
  echo "--- jumpbox df -a"; $T df -a 2>&1
  echo "--- system df -a"; df -a 2>&1
  echo "--- devices (jumpbox stat, system stat)"
  for m in / /System/Volumes/Data; do
    echo "$m $($T stat -c '%d %D' "$m" 2>&1) $(stat -f '%d %r' "$m" 2>&1) fsid $($T stat -fc %i "$m" 2>&1)"
  done
fi
# The USB and HID channels, built in with CHANNEL_USB_MACOS=1 and
# CHANNEL_HID_MACOS=1: their declarations against Apple's headers, then loading
# IOKit and finding no such device.
check usb-layout "$(cc -fsyntax-only -I"$src/link" "$src/tests/usb-macos-layout.c" 2>&1)" ""
check hid-layout "$(cc -fsyntax-only -I"$src/link" "$src/tests/hid-macos-layout.c" 2>&1)" ""
check usb-missing "$($T agent -u 1209:0001 2>&1; echo $?)" "agent: 1209:0001: No such device
1"
check hid-missing "$($T agent -H 1209:0001 2>&1; echo $?)" "agent: 1209:0001: No such device
1"
# Network interfaces and addresses, which JumpBox's netlink answers give.
check ip-names "$($T ip -o link 2>&1 | awk '{sub(/:$/, "", $2); print $2}' | sort)" "$(ifconfig -l | tr ' ' '\n' | sort)"
check ip-ipv4 "$($T ip -4 addr 2>&1 | awk '$1 == "inet" {sub(/\/.*/, "", $2); print $2}' | sort)" "$(ifconfig | awk '$1 == "inet" {print $2}' | sort)"
check ip-ipv6 "$($T ip -6 addr 2>&1 | awk '$1 == "inet6" {print $2}' | sort)" "$(ifconfig | awk '$1 == "inet6" {sub(/%.*/, "", $2); print $2"/"$4}' | sort)"
check ip-loopback "$($T ip -4 addr show lo0 2>&1 | awk '$1 == "inet" {print $2}')" 127.0.0.1/8
check ip-mtu "$($T ip link show lo0 2>&1 | awk 'NR == 1 {print $5}')" "$(ifconfig lo0 | awk 'NR == 1 {print $NF}')"
check ip-hardware "$($T ip link show en0 2>&1 | awk '$1 == "link/ether" {print $2}')" "$(ifconfig en0 | awk '$1 == "ether" {print $2}')"
check ip-statistics "$($T ip -s link show lo0 2>&1 | awk '/RX:/ {getline; print ($1 > 0)}')" 1
check ip-refused "$($T ip link set lo0 down 2>&1)" "ip: only for Linux: use this system's own command"
check ip-route-layout "$(cc -fsyntax-only -I"$src/netlink" "$src/tests/netlink-macos-layout.c" 2>&1)" ""
check ip-route-default "$($T ip -4 route show default 2>&1 | awk '{print $3, $5}')" "$(route -n get default | awk '/gateway:/ {g = $2} /interface:/ {print g, $2}')"
network=$(python3 -c 'import ipaddress, sys; print(ipaddress.ip_interface("/".join(sys.argv[1:])).network)' "$(ipconfig getifaddr en0)" "$(ipconfig getoption en0 subnet_mask)")
check ip-route-network "$($T ip -4 route 2>&1 | grep -c "^$network dev en0 scope link")" 1
check ip-route-local "$($T ip route show table local 2>&1 | grep -c "^local $(ipconfig getifaddr en0) ")" 1
check ip-route-get-refused "$($T ip route get 1.1.1.1 2>&1 | grep -c 'RTNETLINK answers: .*upported')" 1
# Processes, which JumpBox's process backend lists on macOS.
/bin/sleep 300 & S=$!
check ps "$($T ps -o pid= -p $S 2>&1 | tr -d ' ')" $S
check ps-cmdline "$($T ps -o cmdline= -p $S 2>&1 | sed 's/ *$//')" "/bin/sleep 300"
check ps-ppid "$($T ps -o ppid= -p $S 2>&1 | tr -d ' ')" $$
check ps-user "$($T ps -o user= -p $S 2>&1 | tr -d ' ')" "$(id -un)"
# proc_info's sizes, as a raw system call: a sleep has some memory resident.
check ps-rss "$($T ps -o rss= -p $S 2>&1 | awk '{print ($1 > 0)}')" 1
# Time units: a shell that spins for 3 s shows 1 to 4 s of CPU.
bash -c 'while :; do :; done' & B=$!; sleep 3
ours=$($T ps -o time= -p $B 2>&1 | awk -F: '{print $NF+0}'); kill $B
check ps-time "$(awk -v t="$ours" 'BEGIN {print (t >= 1 && t <= 4)}')" 1
check ps-all "$($T ps -A -o pid=,comm= 2>&1 | grep -c '^ *1 launchd')" 1
check pidof "$($T pidof sleep 2>&1 | grep -cw $S)" 1
# The system's accounts, which /etc/passwd lists.
check id-account "$($T id -u _www 2>&1)" "$(id -u _www)"
check id-nobody "$($T id -u nobody 2>&1)" "$(id -u nobody)"
check id-self "$($T id -un 2>&1)" "$(id -un)"
W=$(ps -A -o pid=,user= | awk '$2 ~ /^_/ {print $1; exit}')
check ps-account "$($T ps -o user= -p "$W" 2>&1 | cut -c1 | tr -d ' ')" _
check pgrep "$($T pgrep sleep 2>&1 | grep -cx $S)" 1
check pwdx "$($T pwdx $S 2>&1)" "$S: $(pwd -P)"
$T killall sleep; wait $S; check killall "$?" 143
echo "$failures failed"
[ "$failures" = 0 ]
