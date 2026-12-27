#!/bin/bash
# Runs inside the build container: the macOS HID channel against a stand-in for
# IOKit (hid-macos-fake.c), as an arm64 program under qemu or on arm64.
# Usage: hid-macos.sh, with the project at /src and cosmocc at /opt/cosmocc.
set -e
BIN=/opt/cosmocc/bin
cd "$(mktemp -d)"
# The linker puts the macOS backend where hid.c looks for the Linux one.
$BIN/aarch64-unknown-cosmo-cc -Os -Wall -DCHANNEL_HID_MACOS=1 -I/src/link \
  -Wl,--defsym=hid_backend_linux=hid_backend_macos -o fake \
  /src/tests/hid-macos-fake.c /src/tests/iokit-fake.c /src/link/hid.c \
  /src/link/device-id.c /src/link/iokit.c /src/link/hid-macos.c
if [ "$(uname -m)" = aarch64 ]; then run=; else run="qemu-aarch64 $BIN/ape-aarch64.elf"; fi
$run ./fake
