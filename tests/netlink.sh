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
build() { "$@" || { echo "FAIL build: $*"; failures=$((failures + 1)); return 1; }; }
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

CC="$BIN/$(uname -m)-unknown-cosmo-cc -Os -Wall -I/src/netlink -I/src/sysctl"
SRCS="/src/netlink/*.c /src/sysctl/*.c"
build $CC -o compare /src/tests/netlink.c $SRCS && run ./compare
build $CC -o routes /src/tests/netlink-routes.c $SRCS && run ./routes
# Cosmopolitan's own names for the systems are macros, so another system is
# chosen by the preprocessor, for this file alone.
build $CC -include cosmo.h -include /src/tests/netlink-elsewhere.h -c -o netlink.o /src/netlink/netlink.c &&
  build $CC -o split /src/tests/netlink-split.c netlink.o $(ls $SRCS | grep -v /netlink.c) && run ./split

check ip-address "$($T ip addr show dev jb0 | grep "inet.*[^k]$" | grep -v fe80)" \
"    inet 169.254.7.1/16 scope link jb0
    inet 10.7.0.1/24 brd 10.7.0.255 scope global jb0
    inet 10.7.0.2/24 scope global jb0
    inet6 fd00::7/64 scope global"
check ip-link "$($T ip link show jb0 | sed 's/ qdisc.*//; s/ether.*/ether/')" \
"2: jb0: <UP,BROADCAST,RUNNING,NOARP,LOWER_UP> mtu 1400
    link/ether"
check ip-link-parent "$($T ip link show jb5 | awk 'NR == 1 {print $2}')" jb5@jb0:
check ip-statistics-long "$($T ip -statistics link show lo | grep -c '[RT]X: bytes')" 2
check ip-options-end "$($T ip -o -- link show lo | grep -c '^1: lo:')" 1
check ip-family "$($T ip -4 addr | grep -c inet6)" 0
check ip-scope "$($T ip addr show scope link | grep -c 'inet 169.254.7.1/16')" 1
check ip-to-prefix "$($T ip addr show to 10.7.0.0/24 | grep -c 'inet ')" 2
check ip-label "$($T ip addr show label 'jb*' | grep -c '^[0-9]')" 1
check ip-to "$($T ip addr show to 10.7.0.2 | grep -c 'inet ')" 1
check ip-oneline "$($T ip -o -4 addr show dev lo | cut -d'\' -f1)" "1: lo    inet 127.0.0.1/8 scope host lo"
check ip-no-nul "$($T ip -o addr | tr -dc '\0' | wc -c)" 0
check ip-statistics "$($T ip -s link show lo | grep -c '[RT]X: bytes')" 2
check ip-missing "$($T ip addr show nosuch 2>&1)" "ip: can't find device 'nosuch'"
$T ip route add 10.9.0.0/16 via 10.7.0.9
$T ip route add default via 10.7.0.8
check ip-route "$($T ip route | tr -s ' ' | sed 's/ $//' | sort)" \
"10.7.0.0/24 dev jb0 proto kernel scope link src 10.7.0.1
10.9.0.0/16 via 10.7.0.9 dev jb0
169.254.0.0/16 dev jb0 proto kernel scope link src 169.254.7.1
default via 10.7.0.8 dev jb0"
check ip-route-get "$($T ip route get 10.9.1.1 | tr -s ' ' | cut -d' ' -f1-5)" "10.9.1.1 via 10.7.0.9 dev jb0"
routes() { $T ip "$@" 2>&1 | sed 's/ $//'; }
check ip-route-protocol "$(routes route show table local protocol kernel | grep -c '^local 10.7.0.1 dev jb0 scope host')" 1
check ip-route-default "$(routes route show default)" "default via 10.7.0.8 dev jb0"
check ip-route-root "$(routes route show to root 10.8.0.0/15)" "10.9.0.0/16 via 10.7.0.9 dev jb0"
check ip-route-match "$(routes route show match 10.9.1.1)" \
"default via 10.7.0.8 dev jb0
10.9.0.0/16 via 10.7.0.9 dev jb0"
check ip-route-exists "$(routes route add 10.9.0.0/16 via 10.7.0.8; $T ip route add 10.9.0.0/16 via 10.7.0.8 2> /dev/null; echo $?)" \
"ip: RTNETLINK answers: File exists
1"
$T ip route change 10.9.0.0/16 via 10.7.0.7
check ip-route-change "$(routes route show 10.9.0.0/16)" "10.9.0.0/16 via 10.7.0.7 dev jb0"
$T ip route flush 10.9.0.0/16
check ip-route-flush "$(routes route | cut -d' ' -f1 | sort | tr '\n' ' ')" "10.7.0.0/24 169.254.0.0/16 default "
$T ip route flush default
check ip-route-flush-default "$(routes route | cut -d' ' -f1 | sort | tr '\n' ' ')" "10.7.0.0/24 169.254.0.0/16 "
$T ip route add via 10.7.0.8 default
check ip-route-order "$(routes route show default)" "default via 10.7.0.8 dev jb0"
# A table's number over 255 doesn't fit the request's own field.
for table in 100 1000; do
  $T ip route add 10.9.0.0/16 dev jb0 scope link table $table
  check ip-route-table-$table "$(routes route show table $table; routes route show table all | grep '^10.9')" \
"10.9.0.0/16 dev jb0 scope link
10.9.0.0/16 dev jb0 table $table scope link"
  $T ip route flush table $table
  check ip-route-table-$table-flushed "$(routes route show table $table)" ""
done
$T ip -6 route add default dev jb0
check ip-route-family "$(routes -6 route show default)" "default dev jb0 metric 1024"
check ip-rule "$($T ip rule | wc -l)" 3
$T ip rule add from 10.7.0.0/24 to 10.8.0.0/16 table 1000 pref 7
$T ip rule add from 10.7.0.1 realms 3/4 table 100 pref 8
$T ip rule add from 10.7.0.1 type prohibit pref 9
check ip-rule-add "$(routes rule | sed -n 2,4p)" \
"7:	from 10.7.0.0/24 to 10.8.0.0/16 lookup 1000
8:	from 10.7.0.1 lookup 100 realms 3/4
9:	from 10.7.0.1 prohibit"
$T ip rule del pref 7; $T ip rule del pref 8; $T ip rule del pref 9
check ip-rule-deleted "$($T ip rule | wc -l)" 3
$T ip link add dev jb1 address 02:00:00:00:00:01 type dummy
$T ip link set dev jb1 mtu 1300 txqueuelen 50 up
check ip-link-set "$($T ip -o link show jb1 | grep -o 'mtu [0-9]*\|qlen [0-9]*\|<UP\|ether [0-9a-f:]*' | tr '\n' ' ')" \
  "<UP mtu 1300 qlen 50 ether 02:00:00:00:00:01 "
check ip-link-garbage "$($T ip link add jb8 type dummy id 5 2>&1)" "ip: unknown option 'id' of type dummy"
$T ip link add type dummy
check ip-link-unnamed "$($T ip link show dummy0 | grep -c dummy0:)" 1
$T ip link add link jb0 name jb6 type vlan protocol 802.1ad id 6
check ip-link-vlan "$($T ip link show jb6 | awk 'NR == 1 {print $2}')" jb6@jb0:
$T ip addr add 10.8.0.1/24 dev jb1; $T ip addr add 10.8.0.2/24 dev jb1
check ip-address-exists "$($T ip addr add 10.8.0.1/24 dev jb1 2>&1)" "ip: RTNETLINK answers: File exists"
$T ip link delete dev jb6; $T ip link delete dummy0

# Tunnels need modules of the kernel, which a container can't load.
if $T ip tunnel add jt0 mode gre remote 10.7.0.9 local 10.7.0.1 key 5 ttl 9 2> /dev/null; then
  $T ip tunnel change jt0 remote 10.7.0.8
  check ip-tunnel "$($T ip tunnel show jt0 | tr -s ' ')" "jt0: gre/ip remote 10.7.0.8 local 10.7.0.1 ttl 9 key 5"
  $T ip tunnel del jt0
else echo "skip ip-tunnel: no tunnels here"; fi

# An interface whose lower one is in another namespace, as in a container.
if unshare -n true 2> /dev/null; then
  unshare -n sleep 60 & other=$!
  sleep 0.5 # s, until it has its namespace
  $T ip link add link jb0 name jb7 type vlan id 7
  python3 /src/tests/netlink-move.py jb7 $other
  check ip-link-elsewhere "$(nsenter -t $other -n $T ip link | awk '/^[0-9]/ {sub(/if[0-9]+/, "ifN"); print $2}' | tr '\n' ' ')" "lo: jb7@ifN: "
  kill $other
else echo "skip ip-link-elsewhere: no namespaces here"; fi
$T ip addr del 169.254.7.1/16 dev jb0
check ip-address-deleted "$($T ip addr | grep -c 169.254)" 0
# Both interfaces' addresses, some of them secondary to others.
$T ip addr flush scope global
check ip-address-flushed-all "$($T ip -4 addr show scope global)" ""
$T ip link delete jb1
$T ip addr add 10.7.0.1/24 dev jb0
$T ip addr flush dev jb0
check ip-address-flushed "$($T ip -4 addr show dev jb0)" ""
$T ip link delete jb0
check ip-link-deleted "$($T ip link | grep -c '^[0-9]')" 1
echo "$failures failed"
[ "$failures" = 0 ]
