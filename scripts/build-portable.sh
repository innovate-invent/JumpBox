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
# The process backend, for ps and its relatives where /proc is missing.
/src/scripts/build-process.sh /tmp/process-obj
export CFLAGS="$CFLAGS -I/src/process" LDFLAGS="$LDFLAGS /tmp/process-obj/process.o"
KCONFIG_ALLCONFIG=/src/config/portable.config scripts/genconfig.sh -n > /dev/null
OUTNAME=toybox.com CPUS=$(($(nproc) - 1)) scripts/make.sh

# Cosmopolitan's stub compiles its loader with cc on Apple Silicon. Link again
# with a stub that extracts a compiled one. cosmocc 4.0.2 passes these same
# arguments to apelink, but splits extra ones on spaces.
mkdir /tmp/loader
export ZIG_GLOBAL_CACHE_DIR=/tmp/zig-global ZIG_LOCAL_CACHE_DIR=/tmp/zig-local
/opt/zig/zig cc -target aarch64-macos.14.0 -w -O1 -s -o /tmp/loader/ape-m1 $BIN/ape-m1.c
U=generated/unstripped
$BIN/apelink -l $BIN/ape-x86_64.elf -l $BIN/ape-aarch64.elf -M $BIN/ape-m1.c \
  -S "$(cat /src/scripts/macos-loader/stub.sh)" \
  -o /tmp/toybox.com $U/toybox.com.dbg $U/toybox.aarch64.elf
python3 -I /src/scripts/macos-loader/embed.py /tmp/toybox.com /tmp/loader/ape-m1
$BIN/pecheck /tmp/toybox.com
cp /tmp/toybox.com /out/jumpbox.com
cp /tmp/loader/ape-m1 /out/ape-m1
cp $BIN/ape-m1.c /out/ape-m1.c
sha256sum /out/jumpbox.com
