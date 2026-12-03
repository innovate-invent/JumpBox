#!/bin/bash
# Runs inside the build container: build the probe and Dropbear's server.
# Expects the project at /src, downloads at /downloads and output at /out.
set -e
cosmocc -Os -mcosmo -w -o /out/probe.com /src/tests/feasibility/probe.c
cosmocc -Os -w -o /out/minishell.com /src/tests/feasibility/minishell.c
cosmocc -Os -w -o /out/pipeprobe.com /src/tests/feasibility/pipeprobe.c
mkdir /tmp/dropbear
tar -xjf /downloads/dropbear-2026.94.tar.bz2 -C /tmp/dropbear --strip-components=1
cd /tmp/dropbear
cp /src/tests/feasibility/localoptions.h .
# For this experiment only: accept a shell that isn't in /etc/shells, and log
# authorized_keys permissions without refusing them. Neither exists on Windows.
grep -q 'setusershell();' src/svr-auth.c
sed -i 's/^\tsetusershell();/\tgoto goodshell;/' src/svr-auth.c
grep -q 'failure perms/owner' src/svr-authpubkey.c
sed -i '/failure perms\/owner/{n;s/return DROPBEAR_FAILURE;/return DROPBEAR_SUCCESS;/}' src/svr-authpubkey.c
# Single-user mode keeps every session as the user who started the server.
# Dropbear normally allows it only on kernels without multiple users.
grep -q 'ret == -1 && errno == ENOSYS' src/common-session.c
sed -i 's/if (!(ret == -1 \&\& errno == ENOSYS))/if (0)/' src/common-session.c
export CC=cosmocc AR=cosmoar RANLIB=true CFLAGS="-Os -ffunction-sections -fdata-sections" LDFLAGS="-Wl,--gc-sections"
./configure --host=x86_64-linux --disable-zlib --disable-wtmp --disable-lastlog --disable-utmp \
  --disable-utmpx --disable-wtmpx --disable-harden --enable-bundled-libtom --disable-pam --disable-shadow > /tmp/configure.log 2>&1
make -j$(($(nproc) - 1)) PROGRAMS="dropbear dropbearkey" > /tmp/make.log 2>&1 || { tail -30 /tmp/make.log; exit 1; }
cp dropbear /out/dropbear.com
cp dropbearkey /out/dropbearkey.com
