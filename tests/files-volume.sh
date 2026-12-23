#!/bin/bash
# Serve SSH sessions over a file pair on a mounted FAT volume whose storage
# changes underneath the system, as a device's does: the agent sees the files
# through the mount, and relay reaches them through volume-bridge.py, which
# reads and writes the volume's image. On Linux or macOS; needs root or sudo
# on Linux, to mount.
# Usage: files-volume.sh [APE]. APE defaults to /out/jumpbox.com.
tests=$(cd "$(dirname "$0")" && pwd)
ape=$(cd "$(dirname "${1:-/out/jumpbox.com}")" && pwd)/$(basename "${1:-/out/jumpbox.com}")
cd "$(mktemp -d)" && cd "$(pwd -P)"
cp "$ape" jumpbox; T="$PWD/jumpbox"
sudo=; [ "$(id -u)" = 0 ] || sudo=sudo
failures=0
t(){ r=$(eval "$2" 2>&1); if [ "$r" = "$3" ]; then echo "ok $1"; else echo "FAIL $1: got [$r] want [$3]"; sed 's/^/  agent: /' agent.log; sed 's/^/  bridge: /' bridge.log; failures=$((failures + 1)); fi; }
sum(){ if command -v sha256sum >/dev/null; then sha256sum "$@"; else shasum -a 256 "$@"; fi | cut -c1-64; }
# macOS has no timeout command.
limit(){ perl -e 'alarm shift; exec @ARGV' "$@"; }

# Mounted afresh for each session, so the files start out uncached.
mount_volume(){
  if [ "$(uname)" = Darwin ]; then
    disk=$(hdiutil attach -nobrowse -imagekey diskimage-class=CRawDiskImage -mountpoint "$PWD/mnt" vol.img | awk 'NR==1 {print $1}')
  else $sudo mount -t vfat -o loop,uid=$(id -u),gid=$(id -g) vol.img mnt; fi
}
unmount_volume(){ if [ "$(uname)" = Darwin ]; then hdiutil detach -quiet "$disk"; else $sudo umount mnt; fi; }

mkdir mnt
# 32 MiB, sparse.
dd if=/dev/zero of=vol.img bs=1048576 count=0 seek=32 2>/dev/null
if [ "$(uname)" = Darwin ]; then
  d=$(hdiutil attach -nomount -imagekey diskimage-class=CRawDiskImage vol.img | awk 'NR==1 {print $1}')
  newfs_msdos -F 16 "$d" >/dev/null; hdiutil detach -quiet "$d"
else PATH=$PATH:/usr/sbin:/sbin mkfs.vfat vol.img >/dev/null; fi

ssh-keygen -q -t ed25519 -N '' -f key
mkdir keys; cp key.pub keys/authorized_keys
# The pair is named as the agent finds it by itself.
IN=jumpbox.to-agent OUT=jumpbox.from-agent
# The device's own copies, which relay uses. Not beside the program, where
# agent -a would find them and answer relay without the volume.
mkdir device
S="limit 60 ssh -i key -o BatchMode=yes -o IdentitiesOnly=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ProxyCommand='$T relay -o timeout=15 -r device/$OUT -w device/$IN 2>>relay.log' $(id -un)@volume"
head -c 200000 /dev/urandom > small

# A new pair of files, the device's side running, and the agent, started by
# the arguments.
session(){
  mount_volume
  # A header and the default 64 slots.
  for f in $IN $OUT; do python3 "$tests/volume-bridge.py" fill mnt/$f 65; cp mnt/$f device/$f; done
  unmount_volume; mount_volume
  # An earlier reader leaves the files cached.
  cat mnt/$IN mnt/$OUT > /dev/null
  python3 "$tests/volume-bridge.py" run vol.img device/$OUT device/$IN > bridge.log 2>&1 & B=$!
  for i in $(seq 50); do grep -q ready bridge.log && break; sleep 0.1; done
  "$@" -o timeout=15 -k keys 2>agent.log & A=$!
  # Let the agent read relay's file before relay writes it.
  sleep 1
}
finish(){ kill $A 2>/dev/null; wait $A; kill $B || sed 's/^/  bridge ended early: /' bridge.log; wait $B 2>/dev/null; unmount_volume; }

NAMED="-r mnt/$IN -w mnt/$OUT"
session $T agent $NAMED; t volume-command "$S echo hi" hi; finish
session $T agent $NAMED; t volume-input "$S jumpbox sha256sum < small | cut -c1-64" "$(sum small)"; finish
session $T agent -a; t volume-found "$S echo hi" hi
t volume-found-serving "grep -c 'serving .*mnt/$IN' agent.log" 1; finish
# Where uncached access is refused, the files go through the cache: refuse the
# first try to open each, which asks for O_DIRECT.
if command -v strace >/dev/null; then
  session strace -f -qq -o strace.log -P mnt/$IN -P mnt/$OUT -e trace=openat -e inject=openat:error=EINVAL:when=1+2 sh $T agent $NAMED
  t volume-cached "$S jumpbox sha256sum < small | cut -c1-64" "$(sum small)"
  t volume-cached-warned "grep -c 'file pair is cached' agent.log" 1; finish
else echo "skip volume-cached: no strace"; fi
echo "$failures failed"
[ $failures = 0 ]
