#!/bin/bash
# Runs inside the build container: build Cosmopolitan's library, headers and
# linking tools from the submodule, over the compilers of a released cosmocc.
# Only the default mode is built. Expects the project at /src, downloads at
# /downloads, and a directory for the source and objects at /work, which holds
# the result in /work/cosmocc.
set -e
BOOT=3.9.2 # bootstrap version named in Cosmopolitan's Makefile
# Copy only files newer than the copy, keeping their times, so that make
# rebuilds what changed. git gives every file it rewrites the current time,
# including when the submodule moves to an older commit.
mkdir -p /work/src
cp -a -u /src/cosmopolitan/. /work/src/
if [ ! -d /work/src/.cosmocc/$BOOT ]; then
  mkdir -p /work/src/.cosmocc/$BOOT
  (cd /work/src/.cosmocc/$BOOT && unzip -q /downloads/cosmocc-$BOOT.zip && cd .. && ln -sfn $BOOT current)
fi
cd /work/src
MAKE=.cosmocc/current/bin/make
J=-j$(($(nproc) - 1))
TOOLS="assimilate march-native mktemper fixupobj zipcopy apelink pecheck mkdeps zipobj ar objbincopy resymbol tlscc"
COMMON="libc/crt/crt.o libc/crt/crtfastmath.o ape/ape.elf cosmopolitan.a"
X86="$COMMON ape/ape.lds ape/ape.macho ape/ape.o ape/ape-copy-self.o ape/ape-no-modify-self.o"
ARM="$COMMON ape/aarch64.lds"
for t in $TOOLS; do X86="$X86 tool/build/$t.dbg"; ARM="$ARM tool/build/$t.dbg"; done
$MAKE $J m=x86_64 o/cosmocc.h.txt $(printf 'o/x86_64/%s ' $X86)
$MAKE $J m=aarch64 $(printf 'o/aarch64/%s ' $ARM)

# As tool/cosmocc/package.sh does, for the default mode.
OUT=/work/cosmocc
[ -d $OUT ] || cp -r /opt/cosmocc $OUT
cp -R libc/isystem/* $OUT/include/
cp libc/integral/* $OUT/include/libc/integral/
for x in $(cat o/cosmocc.h.txt); do mkdir -p $OUT/include/${x%/*}; cp -f $x $OUT/include/${x%/*}/; done
for a in x86_64 aarch64; do
  L=$OUT/$a-linux-cosmo/lib
  cp -f o/$a/libc/crt/crt.o o/$a/libc/crt/crtfastmath.o $L/
  cp -f o/$a/cosmopolitan.a $L/libcosmo.a
done
cp -f o/x86_64/ape/ape.o o/x86_64/ape/ape.lds o/x86_64/ape/ape-no-modify-self.o $OUT/x86_64-linux-cosmo/lib/
cp -f o/aarch64/ape/aarch64.lds $OUT/aarch64-linux-cosmo/lib/
cp -f ape/ape-m1.c $OUT/bin/
cp -af tool/cosmocc/bin/* $OUT/bin/
cp -f o/x86_64/ape/ape.elf $OUT/bin/ape-x86_64.elf
cp -f o/x86_64/ape/ape.macho $OUT/bin/ape-x86_64.macho
cp -f o/aarch64/ape/ape.elf $OUT/bin/ape-aarch64.elf
for x in $TOOLS; do
  .cosmocc/current/bin/ape-x86_64.elf .cosmocc/current/bin/apelink -l o/x86_64/ape/ape.elf \
    -l o/aarch64/ape/ape.elf -M ape/ape-m1.c -o $OUT/bin/$x o/x86_64/tool/build/$x.dbg o/aarch64/tool/build/$x.dbg
done
mv -f $OUT/bin/ar $OUT/bin/ar.ape
echo built
