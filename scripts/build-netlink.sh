#!/bin/bash
# Runs inside the build container: compile the netlink interface (/src/netlink)
# into one relocatable object per architecture, with every global symbol but
# its own (netlink_*) made local. Writes $1/netlink.o and
# $1/.aarch64/netlink.o, the layout cosmocc links as one fat object.
set -e
OUT=$1
BIN=/opt/cosmocc/bin
WORK=/tmp/netlink-build
rm -rf "$WORK"; mkdir -p "$WORK" "$OUT/.aarch64"
cd "$WORK"
SRCS=$(ls /src/netlink/*.c /src/sysctl/*.c)
for f in $SRCS; do
  cosmocc -Os -Wall -ffunction-sections -fdata-sections -I/src/netlink -I/src/sysctl \
    -c "$f" -o "$(basename "${f%.c}").o"
done
OBJS=$(for f in $SRCS; do echo "$(basename "${f%.c}").o"; done)
for arch in x86_64 aarch64; do
  if [ $arch = x86_64 ]; then
    o="$OUT/netlink.o"; files=$OBJS
  else
    o="$OUT/.aarch64/netlink.o"; files=$(for f in $OBJS; do echo ".aarch64/$f"; done)
  fi
  $BIN/$arch-linux-cosmo-ld -r -o "$o" $files
  $BIN/$arch-linux-cosmo-objcopy -w --keep-global-symbol='netlink_*' "$o"
done
echo "netlink objects: $(stat -c %s "$OUT/netlink.o" "$OUT/.aarch64/netlink.o" | xargs)"
