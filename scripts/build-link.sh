#!/bin/bash
# Runs inside the build container: compile the link layer (/src/link) with KCP
# (/kcp) and cobs-c (/cobs) into one relocatable object per architecture, with
# every global symbol but the link layer's own (linklayer_*, channel_*) made
# local. Writes $1/link.o and $1/.aarch64/link.o, the layout cosmocc links as
# one fat object.
set -e
OUT=$1
BIN=/opt/cosmocc/bin
WORK=/tmp/link-build
rm -rf "$WORK"; mkdir -p "$WORK" "$OUT/.aarch64"
cd "$WORK"
SRCS="$(ls /src/link/*.c)"
# A channel left out of the build has none of its code compiled.
[ "$CHANNEL_USB" = 1 ] || SRCS=$(echo "$SRCS" | grep -v '/usb[^/]*$')
[ "$CHANNEL_USB_MACOS" = 1 ] || SRCS=$(echo "$SRCS" | grep -v '/usb-macos[^/]*$')
[ "$CHANNEL_HID" = 1 ] || SRCS=$(echo "$SRCS" | grep -v '/hid[^/]*$')
[ "$CHANNEL_HID_MACOS" = 1 ] || SRCS=$(echo "$SRCS" | grep -v '/hid-macos[^/]*$')
[ "$CHANNEL_USB_MACOS" = 1 ] || [ "$CHANNEL_HID_MACOS" = 1 ] || SRCS=$(echo "$SRCS" | grep -v '/iokit[^/]*$')
SRCS="$SRCS /kcp/ikcp.c /cobs/cobs.c"
for f in $SRCS; do
  cosmocc -Os -Wall -ffunction-sections -fdata-sections -I/src/link -I/kcp -I/cobs \
    -DCHANNEL_USB_MACOS=${CHANNEL_USB_MACOS:-0} -DCHANNEL_HID_MACOS=${CHANNEL_HID_MACOS:-0} \
    -c "$f" -o "$(basename "${f%.c}").o"
done
OBJS=$(for f in $SRCS; do echo "$(basename "${f%.c}").o"; done)
for arch in x86_64 aarch64; do
  if [ $arch = x86_64 ]; then
    o="$OUT/link.o"; files=$OBJS
  else
    o="$OUT/.aarch64/link.o"; files=$(for f in $OBJS; do echo ".aarch64/$f"; done)
  fi
  $BIN/$arch-linux-cosmo-ld -r -o "$o" $files
  $BIN/$arch-linux-cosmo-objcopy -w --keep-global-symbol='linklayer_*' --keep-global-symbol='channel_*' "$o"
done
echo "link objects: $(stat -c %s "$OUT/link.o" "$OUT/.aarch64/link.o" | xargs)"
