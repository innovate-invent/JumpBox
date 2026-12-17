#!/bin/bash
# Runs inside the build container: patch a copy of the Dropbear submodule and
# combine its server and scp into one relocatable object per architecture,
# with every global symbol but the entry points made local, so none clashes
# with toybox's. Writes $1/dropbear.o and $1/.aarch64/dropbear.o, the layout
# cosmocc links as one fat object. Expects the project at /src and Dropbear
# at /dropbear.
set -e
OUT=$1
BIN=/opt/cosmocc/bin
# Entry points the JumpBox commands call. scp_main() is renamed, because
# toybox names the scp command's function the same.
KEEP="dropbear_main dropbear_scp_main"
rm -rf /tmp/dropbear
cp -r /dropbear /tmp/dropbear
cd /tmp/dropbear
for p in /src/patches/dropbear/*.patch; do patch -s -p1 < "$p"; done
cp /src/config/dropbear.h localoptions.h
export CC=cosmocc AR=cosmoar RANLIB=true CFLAGS="-Os -ffunction-sections -fdata-sections"
./configure --host=x86_64-linux --disable-zlib --disable-wtmp --disable-lastlog --disable-utmp \
  --disable-utmpx --disable-wtmpx --disable-harden --enable-bundled-libtom --disable-pam \
  --disable-shadow > /tmp/dropbear-configure.log 2>&1 || { tail -30 /tmp/dropbear-configure.log; exit 1; }
make -j$(($(nproc) - 1)) MULTI=1 PROGRAMS="dropbear scp" dropbearmulti > /tmp/dropbear-make.log 2>&1 \
  || { tail -30 /tmp/dropbear-make.log; exit 1; }
# The objects and libraries dropbearmulti was linked from, without dbmulti.o,
# which holds main().
printf 'print:\n\t@echo $(filter-out %%/dbmulti.o,$(MULTIOBJS)) $(LIBTOM_LIBS)\n' > /tmp/print.mk
INPUTS=$(make -s -f Makefile -f /tmp/print.mk MULTI=1 PROGRAMS="dropbear scp" print)
mkdir -p "$OUT/.aarch64"
KEEPARGS=$(for s in $KEEP; do printf -- '--keep-global-symbol=%s ' $s; done)
for arch in x86_64 aarch64; do
  if [ $arch = x86_64 ]; then
    o="$OUT/dropbear.o"; files=$INPUTS
  else
    o="$OUT/.aarch64/dropbear.o"
    files=$(for f in $INPUTS; do echo "$(dirname $f)/.aarch64/$(basename $f)"; done)
  fi
  # ld -r takes from the libtom archives only the members that are needed.
  $BIN/$arch-linux-cosmo-ld -r -o "$o" $files
  $BIN/$arch-linux-cosmo-objcopy --redefine-sym scp_main=dropbear_scp_main "$o"
  $BIN/$arch-linux-cosmo-objcopy $KEEPARGS "$o"
done
echo "dropbear objects: $(stat -c %s "$OUT/dropbear.o" "$OUT/.aarch64/dropbear.o" | xargs)"
