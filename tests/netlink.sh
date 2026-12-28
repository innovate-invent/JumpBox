#!/bin/bash
# Runs inside the build container on Linux, with a network namespace of its
# own and CAP_NET_ADMIN: compare JumpBox's netlink answers with the kernel's,
# then check what ip shows and changes.
# Usage: netlink.sh [APE], with the project at /src and cosmocc at /opt/cosmocc.
ape=$(realpath "${1:-/out/jumpbox.com}")
BIN=/opt/cosmocc/bin
cd "$(mktemp -d)" || exit
cp "$ape" jumpbox; T="sh ./jumpbox"
failures=0
check() {
  if [ "$2" = "$3" ]; then echo "ok $1"; else echo "FAIL $1: got [$2] want [$3]"; failures=$((failures + 1)); fi
}
run() { "$@" > run.log 2>&1 || failures=$((failures + 1)); cat run.log; }

# Interfaces and addresses of every kind the answers tell apart.
$T ip link set lo up
$T ip link add name jb0 type dummy
$T ip link set jb0 up
$T ip link set jb0 mtu 1400
$T ip addr add 10.7.0.1/24 broadcast 10.7.0.255 dev jb0
$T ip addr add 10.7.0.2/24 dev jb0
$T ip addr add 169.254.7.1/16 scope link dev jb0
$T ip addr add fd00::7/64 dev jb0
$T ip link add link jb0 name jb5 type vlan id 5
sleep 2 # s, until IPv6 has checked the addresses for duplicates

CC="$BIN/$(uname -m)-unknown-cosmo-cc -Os -Wall -I/src/netlink"
$CC -o compare /src/tests/netlink.c /src/netlink/*.c && run ./compare
# Cosmopolitan's own names for the systems are macros, so another system is
# chosen by the preprocessor, for this file alone.
$CC -include cosmo.h -include /src/tests/netlink-elsewhere.h -c -o netlink.o /src/netlink/netlink.c &&
  $CC -o split /src/tests/netlink-split.c netlink.o /src/netlink/answer.c && run ./split

check ip-address "$($T ip addr show dev jb0 | grep "inet.*[^k]$" | grep -v fe80)" \
"    inet 169.254.7.1/16 scope link jb0
    inet 10.7.0.1/24 brd 10.7.0.255 scope global jb0
    inet 10.7.0.2/24 scope global jb0
    inet6 fd00::7/64 scope global"
check ip-link "$($T ip link show jb0 | sed 's/ qdisc.*//; s/ether.*/ether/')" \
"2: jb0: <UP,BROADCAST,RUNNING,NOARP,LOWER_UP> mtu 1400
    link/ether"
check ip-link-parent "$($T ip link show jb5 | awk 'NR == 1 {print $2}')" jb5@jb0:
check ip-family "$($T ip -4 addr | grep -c inet6)" 0
check ip-scope "$($T ip addr show scope link | grep -c 'inet 169.254.7.1/16')" 1
check ip-label "$($T ip addr show label 'jb*' | grep -c '^[0-9]')" 1
check ip-to "$($T ip addr show to 10.7.0.2 | grep -c 'inet ')" 1
check ip-oneline "$($T ip -o -4 addr show dev lo | cut -d'\' -f1)" "1: lo    inet 127.0.0.1/8 scope host lo"
check ip-no-nul "$($T ip -o addr | tr -dc '\0' | wc -c)" 0
check ip-statistics "$($T ip -s link show lo | grep -c '[RT]X: bytes')" 2
check ip-missing "$($T ip addr show nosuch 2>&1)" "ip: can't find device 'nosuch'"
$T ip route add 10.9.0.0/16 via 10.7.0.9
$T ip route add default via 10.7.0.8
check ip-route "$($T ip route | tr -s ' ' | sed 's/ $//' | sort)" \
"10.7.0.0/24 dev jb0 src 10.7.0.1
10.9.0.0/16 via 10.7.0.9 dev jb0
169.254.0.0/16 dev jb0 src 169.254.7.1
default via 10.7.0.8 dev jb0"
check ip-route-get "$($T ip route get 10.9.1.1 | tr -s ' ' | cut -d' ' -f1-5)" "10.9.1.1/32 via 10.7.0.9 dev jb0"
check ip-rule "$($T ip rule | wc -l)" 3
$T ip addr del 169.254.7.1/16 dev jb0
check ip-address-deleted "$($T ip addr | grep -c 169.254)" 0
$T ip addr flush dev jb0
check ip-address-flushed "$($T ip -4 addr show dev jb0)" ""
$T ip link delete jb0
check ip-link-deleted "$($T ip link | grep -c '^[0-9]')" 1
echo "$failures failed"
[ "$failures" = 0 ]
