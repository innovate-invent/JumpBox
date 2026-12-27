#!/bin/bash
# Runs inside the build container: the macOS USB channel against a stand-in for
# IOKit (usb-macos-fake.c), as an arm64 program under qemu or on arm64.
# Usage: usb-macos.sh, with the project at /src and cosmocc at /opt/cosmocc.
set -e
BIN=/opt/cosmocc/bin
cd "$(mktemp -d)"
# The linker puts the macOS backend where usb.c looks for the Linux one.
$BIN/aarch64-unknown-cosmo-cc -Os -Wall -DCHANNEL_USB_MACOS=1 -I/src/link \
  -Wl,--defsym=usb_backend_linux=usb_backend_macos -o fake \
  /src/tests/usb-macos-fake.c /src/tests/iokit-fake.c /src/link/usb.c \
  /src/link/device-id.c /src/link/iokit.c /src/link/usb-macos.c
if [ "$(uname -m)" = aarch64 ]; then run=; else run="qemu-aarch64 $BIN/ape-aarch64.elf"; fi
$run ./fake
