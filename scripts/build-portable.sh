#!/bin/bash
# Runs inside the build container: patch a copy of toybox, build the APE and
# embed a prebuilt Apple Silicon loader. Expects the project at /src and toybox
# at /toybox (both read-only), and an output directory at /out.
set -e
BIN=/opt/cosmocc/bin
cp -r /toybox /tmp/toybox
cd /tmp/toybox
for p in /src/patches/toybox/*.patch; do patch -s -p1 < "$p"; done
# JumpBox's own commands, as one more toybox directory.
mkdir toys/jumpbox
cp /src/commands/* toys/jumpbox/
. /src/scripts/cosmo-flags.sh
export CC=cosmocc HOSTCC=gcc NOSTRIP=1 LDOPTIMIZE=-Wl,--gc-sections
# DROPBEAR=1 links Dropbear in for the agent and scp commands, and the link
# layer for the agent and relay commands, which otherwise refuse to run.
if [ "$DROPBEAR" = 1 ]; then
  /src/scripts/build-dropbear.sh /tmp/dropbear-obj
  /src/scripts/build-link.sh /tmp/link-obj
  export CFLAGS="$CFLAGS -DJUMPBOX_DROPBEAR=1 -DJUMPBOX_LINK=1 -I/src/link" \
    LDFLAGS="$LDFLAGS /tmp/dropbear-obj/dropbear.o /tmp/link-obj/link.o"
fi
# CHANNEL_USB=1 and CHANNEL_HID=1 have the agent's USB bulk and HID channels,
# which it otherwise refuses.
export CFLAGS="$CFLAGS -DCHANNEL_USB=${CHANNEL_USB:-0} -DCHANNEL_HID=${CHANNEL_HID:-0}"
# ms, from the build parameter; commands/agent.c has the default.
if [ -n "$AGENT_SEARCH_INTERVAL" ]; then
  export CFLAGS="$CFLAGS -DAGENT_SEARCH_INTERVAL=$AGENT_SEARCH_INTERVAL"
fi
# The process backend, for ps and its relatives where /proc is missing.
/src/scripts/build-process.sh /tmp/process-obj
export CFLAGS="$CFLAGS -I/src/process" LDFLAGS="$LDFLAGS /tmp/process-obj/process.o"
# Network interfaces and addresses as ip asks for them, on every system.
/src/scripts/build-netlink.sh /tmp/netlink-obj
export CFLAGS="$CFLAGS -I/src/netlink" LDFLAGS="$LDFLAGS /tmp/netlink-obj/netlink.o"
# What puts the file right after the start script had to convert it.
mkdir /tmp/start-obj
(cd /tmp/start-obj && cosmocc -Os -Wall -c /src/start/restore.c)
export LDFLAGS="$LDFLAGS /tmp/start-obj/restore.o"
KCONFIG_ALLCONFIG=/src/config/portable.config scripts/genconfig.sh -n > /dev/null
OUTNAME=toybox.com CPUS=$(($(nproc) - 1)) scripts/make.sh

# Link again with our own start scripts ahead of Cosmopolitan's, which compiles
# its loader with cc on Apple Silicon and needs many tools on Linux. cosmocc
# 4.0.2 passes these same arguments to apelink, but splits extra ones on spaces.
EMBED="python3 -I /src/scripts/start/embed.py"
mkdir /tmp/loader
export ZIG_GLOBAL_CACHE_DIR=/tmp/zig-global ZIG_LOCAL_CACHE_DIR=/tmp/zig-local
/opt/zig/zig cc -target aarch64-macos.14.0 -w -O1 -s -o /tmp/loader/ape-m1 $BIN/ape-m1.c
U=generated/unstripped
$BIN/apelink -l $BIN/ape-x86_64.elf -l $BIN/ape-aarch64.elf -M $BIN/ape-m1.c \
  -S "$($EMBED scripts /src/scripts/start/macos.sh /src/scripts/start/linux.sh)" \
  -o /tmp/toybox.com $U/toybox.com.dbg $U/toybox.aarch64.elf
$EMBED loaders /tmp/toybox.com /tmp/loader/ape-m1 $BIN/ape-x86_64.elf $BIN/ape-aarch64.elf
$BIN/pecheck /tmp/toybox.com
cp /tmp/toybox.com /out/jumpbox.com
cp /tmp/loader/ape-m1 /out/ape-m1
cp $BIN/ape-m1.c /out/ape-m1.c
sha256sum /out/jumpbox.com
