# JumpBox

## Overview

JumpBox is a portable toolbox for working on a computer in unknown condition. It builds [toybox](https://landley.net/toybox/) with [Cosmopolitan](https://github.com/jart/cosmopolitan) as one Actually Portable Executable for x86-64 and aarch64. Its `agent` command serves an SSH session with an embedded [Dropbear](https://matt.ucc.asn.au/dropbear/dropbear.html), so an operator can use the toolbox remotely. The agent has been tested on Linux (x86-64, and aarch64 under qemu), Windows Server 2025 and macOS 15 on Apple Silicon.

## Building

Needs `podman`, `make`, `curl` and `git`. Everything that was downloaded runs in containers.

```
git submodule update --init --depth 1
make
```

The result is `build/out/jumpbox.com`. The first build compiles Cosmopolitan from the `cosmopolitan/` submodule, which takes several minutes; later builds recompile only what changed in it. A file deleted from the submodule stays in `COSMO_WORK` until that directory is removed.

### Build Parameters

| Parameter | Default | Meaning |
|---|---|---|
| `OUT` | `build/out` | Output directory |
| `PODMAN` | `podman` | Container command |
| `COSMOCC_SOURCE` | `submodule` | `submodule` builds Cosmopolitan from `cosmopolitan/` with the compilers of the released cosmocc; `release` builds with the released cosmocc 4.0.2 as it is |
| `COSMOCC_URL` | the GitHub release | Where to fetch cosmocc 4.0.2; the checksum in `checksums/` must match |
| `BOOT_URL` | the GitHub release | Where to fetch cosmocc 3.9.2, which Cosmopolitan's own build uses as its bootstrap; the checksum must match |
| `ZIG_URL` | ziglang.org | Where to fetch Zig, which compiles the Apple Silicon loader; the checksum must match |
| `XNOTIFY_POLL_MS` | `100` ms | Compile-time interval of `tail -f` polling, set in `CFLAGS` by `scripts/cosmo-flags.sh` |
| `COSMOCC_DIR` | none | Another cosmocc to build with, in place of `COSMOCC_SOURCE` |
| `COSMO_WORK` | `build/cosmo/work` | Where the `cosmopolitan/` submodule is copied and built; the result is `COSMO_WORK/cosmocc` |
| `DROPBEAR` | `1` | `1` links Dropbear in for the `agent` and `scp` commands, and the link layer for `agent` and `relay`; `0` leaves them out, and those commands refuse to run |
| `CHANNEL_USB` | `1` | `1` builds in the agent's USB bulk channel (`-u`) for Linux and Windows; `0` leaves it out, and `-u` is refused |
| `CHANNEL_USB_MACOS` | `0` | `1` also builds that channel in for Apple Silicon Macs, where it is experimental: it has been tested against a stand-in for IOKit, never with a device. Needs `CHANNEL_USB=1`; `0` leaves it out, and `-u` is refused there |
| `CHANNEL_HID` | `1` | `1` builds in the agent's HID channel (`-H`) for Linux and Windows; `0` leaves it out, and `-H` is refused |
| `CHANNEL_HID_MACOS` | `0` | `1` also builds that channel in for Apple Silicon Macs, where it is experimental: it has been tested against a stand-in for IOKit, never with a device. Needs `CHANNEL_HID=1`; `0` leaves it out, and `-H` is refused there |
| `AGENT_SEARCH_INTERVAL` | `2000` ms | How often an agent waiting on several channels looks for new ones and retries those that failed; 1 to 999999999 |
| `TOYBOX_DIR` | `toybox` | Checkout of toybox to build from; it must hold `main.c` and `scripts/make.sh`, and have the changes of the fork's `jumpbox` branch |
| `DROPBEAR_DIR` | `dropbear` | Checkout of Dropbear to build the SSH server from, with `DROPBEAR=1`; it must hold `configure` and `src/svr-main.c` |
| `KCP_DIR` | `kcp` | Checkout of KCP to build the link layer with; it must hold `ikcp.c` and `ikcp.h` |
| `COBS_DIR` | `cobs-c` | Checkout of cobs-c to build the link layer with; it must hold `cobs.c` and `cobs.h` |

### Build Inputs

- `toybox/`: submodule, pinned, from the `jumpbox` branch of [a fork](https://github.com/innovate-invent/toybox/tree/jumpbox) of [toybox's repository on Codeberg](https://codeberg.org/landley/toybox). JumpBox's changes are the commits on top of the fork's `master`, which is Codeberg's, unchanged.
- `cosmopolitan/`: submodule, a fork of Cosmopolitan's development branch with fixes for Windows, built by `make cosmocc`.
- `dropbear/`: submodule, pinned to a Dropbear release. `patches/dropbear/` is applied in order to a copy, and `config/dropbear.h` is its build configuration.
- `kcp/` and `cobs-c/`: submodules, pinned. With `link/`, the link layer for serial lines and file pairs, they are built into one object by `scripts/build-link.sh`.
- `commands/`: JumpBox's own toybox commands, copied into the toybox build.
- `config/portable.config`: the toybox configuration.
- `checksums/`: the checksums of cosmocc 4.0.2 (recorded by this project; no published value was found), cosmocc 3.9.2 (from Cosmopolitan's Makefile) and Zig (from ziglang.org).

## Starting on Linux

`jumpbox.com` holds programs for several systems, so a shell script at its start first unpacks a small loader. What it needs depends on the machine:

1. **Usually:** it saves the loader as `.ape-1.10` in `TMPDIR`, or else the home directory, with `chmod` and either `dd` or `tail` and `head`. Later starts use that file. Without `chmod` it uses `cp`.
2. **If that directory can't hold programs:** it tries `XDG_RUNTIME_DIR`, `/dev/shm`, `/tmp`, `/var/tmp`, `/run`, the file's own directory and the current one, and deletes the loader once it runs.
3. **If nothing else works,** as when all tools or the C library are missing: it changes `jumpbox.com` itself into a program for this machine, starts it, and changes it back at once. The file must be writable. If it can't be changed back it says so, and the file runs only on this kind of machine until a later start there restores it. This also saves the loader in the first directory, or beside the file, if either allows programs.

It can't start where neither the file nor any directory can be written, or where `jumpbox.com` lies on a volume that forbids programs and the tools are missing. With the C library missing, start it from `bash`: `dash` and BusyBox need the library to run any script.

A program that starts `jumpbox.com` without a shell, such as Python's `subprocess`, gets `ENOEXEC`; run it as `sh jumpbox.com COMMAND`.

`jumpbox.com --assimilate` turns the file into a program for this kind of machine for good. `jumpbox.com --unassimilate`, run on a machine of that kind, makes the file portable again; it needs write access to the file or its directory.

## Remote Sessions

`jumpbox.com agent` serves one SSH session and exits. The session runs as the user who started the agent, whatever login name the client gives; only public-key login is accepted, with Ed25519 keys. A host key is generated for each run and kept in memory.

`ssh machine` with no command starts an interactive login shell on a terminal; `ssh -T machine` starts the same shell without one, reading commands from standard input. On Windows the terminal is a pseudoconsole that the binary's own `pty` command makes (Windows 10 1809 or Server 2019 and later), with the window size following the client's. A session gets the agent's environment, with the directory holding the binary first in `PATH`, so `jumpbox.com ls` works there. Commands run in the login shell; on Windows, which has none, in PowerShell, or where PowerShell is missing in `%ComSpec%` (`cmd.exe`) through `run -c` (see "Running Programs"). `-s SHELL` chooses another shell, which is run as `SHELL -c COMMAND`, so `cmd.exe` itself can't be given.

```
jumpbox.com agent -l 2222             # listen on 127.0.0.1:2222 for one connection
jumpbox.com agent -l 0.0.0.0:2222     # listen on every address
jumpbox.com agent -c support.example:2222   # connect out to the operator
jumpbox.com agent                     # standard input and output
jumpbox.com agent -t /dev/ttyACM0     # a serial line, at 115200 bit/s unless -b BAUD
jumpbox.com agent -t COM3             # a serial line on Windows
jumpbox.com agent -r in -w out        # a pair of files: read in, write out
jumpbox.com agent -u 1209:0001        # a USB device's bulk endpoints, by vendor and product ID
jumpbox.com agent -H 1209:0001        # a USB HID device's reports: slower, but no driver
jumpbox.com agent -c support.example:2222 -t COM3   # whichever is answered first
jumpbox.com agent -a                  # whatever the machine offers
```

### Several Channels

`-l`, `-c`, `-t`, `-u`, `-H` and `-r` with `-w` may be repeated and mixed. The agent then waits on all of them and serves the first on which an operator answers: a connection on TCP, or a valid packet from `relay` on a serial line, file pair or USB device. It sends nothing on a serial line or USB device before that. A channel that fails is tried again every 2 s (the build parameter `AGENT_SEARCH_INTERVAL`), so a device may be plugged in later. With only one channel, failing to open it ends the agent.

`-a` adds what the machine offers, now or later:

- Serial ports on USB devices. Built-in ports are left out; name one with `-t`.
- File pairs named `jumpbox.to-agent` (which the agent reads) and `jumpbox.from-agent` (which it writes), in the directory holding the program, then at the root of each mounted volume. Volumes on a network are left out. Both files must exist.

`-a` reads from every USB serial port, so it takes data meant for another program that has one open, and opening a port resets some devices, such as many Arduino boards.

### Vanished Peers

The agent ends once the session's channel has closed, without waiting for the client to disconnect, and waits at most 2 s for the client's side of the close (the Dropbear build-time constant `DROPBEAR_SVR_EXIT_WITH_LAST_CHANNEL_WAIT`). On Windows that matters for every `ssh` session over `relay`: Windows' OpenSSH ends its ProxyCommand with `TerminateProcess()` before `relay` has passed on its close. It also means a client sharing one connection between sessions (OpenSSH's `ControlMaster`) loses it when the first session ends.

An operator can also vanish while a session is still open: a pulled cable or a killed `ssh`. So the agent asks a quiet client for a reply every `-K SECONDS` (default 30, the build-time constant `AGENT_KEEPALIVE`; `0` turns it off) and ends the session after 3 go unanswered. Over a serial line or file pair the link layer's `timeout` (below) also ends it once a request has gone unacknowledged that long. With the defaults the agent is gone at most 90 s after it last heard from the operator: the keepalive goes out within 30 s, and both the link's 60 s timeout and Dropbear's 3 × 30 s end it 90 s after that last packet.

The link layer only times out while it has something waiting to be acknowledged, so on the operator's side give `ssh` `-o ServerAliveInterval=30`; an idle `ssh` then sends requests too, and `relay` ends when the agent has vanished.

### Serial Lines and File Pairs

A serial line may drop or corrupt bytes, and a file pair carries fixed-size slots, so over these the session runs through a link layer: [KCP](https://github.com/skywind3000/kcp) retransmits what is lost, and every packet carries a CRC32. On a serial line each packet is [COBS](https://github.com/cmcqueen/cobs-c)-encoded and ends with a zero byte, so the receiver finds the next packet after noise. Lines run raw at 8N1 with no flow control; on Windows a COM port is read every `poll` ms, and a speed its driver can't do is refused. `-o KEY=VALUE`, repeatable, tunes it on both the agent and `relay`:

| Key | Default | Meaning |
|---|---|---|
| `mtu` | 512 | Largest KCP segment in bytes, 50 or more. On a noisy line, a smaller one loses less to each error: at one byte in 1,000 damaged, 512-byte frames mostly fail, and 128-byte ones carry a session. |
| `window` | 32 | Segments in flight each way |
| `interval` | 10 | KCP's update interval, ms |
| `slots` | 64 | File pair: slots in each file |
| `slot-size` | 4096 | File pair: bytes in each slot, a multiple of 512 and at least `mtu` plus 17. Use a multiple of the storage's sector size, which is 4096 on some drives. |
| `poll` | 10 | File pair; COM port on Windows; USB and HID device on Windows and macOS: ms between reads |
| `timeout` | 60 | Seconds the other side may stay silent while something sent waits for its acknowledgement, after which the link ends; `0` leaves only KCP's own limit of 20 transmissions of a segment |
| `lock-wait` | 5 | File pair and `relay -s`: seconds to wait for another program that is using the same file, such as the last session's, to finish; `0` doesn't wait |

The defaults are the build-time constants `LINKLAYER_MTU`, `LINKLAYER_WINDOW`, `LINKLAYER_INTERVAL`, `LINKLAYER_SLOTS`, `LINKLAYER_SLOT_SIZE`, `LINKLAYER_POLL`, `LINKLAYER_TIMEOUT` and `LINKLAYER_LOCK_WAIT`. Both sides must be given the same `slots` and `slot-size`; an agent whose files' layout differs from its peer's stops with a protocol error.

Each file of a pair holds a header and a ring of slots, and is created at its full size if missing; an existing file large enough is used as it is, so it can be preallocated on storage both sides reach. Each side reads the other's file only once that side has seen its own, so files left by an earlier run are never taken for a new one. Each side also locks the file it writes until it ends (`fcntl()`, on a byte past the data), so a session that is finishing can't write over the next one's, and a second agent or `relay` on the same file stops with "Device or resource busy" once `lock-wait` has passed. An agent waiting on several channels tries the file again every 2 s instead. On storage that doesn't support locks there is no such protection. The files are read and written past the system's cache (`O_DIRECT`, `F_NOCACHE` on macOS), so the storage can be a volume that another device changes, such as a USB drive a device presents. For that, create both files at their full size, (`slots` + 1) × `slot-size` bytes, and fill them before the volume is attached: a system doesn't notice files or space that another device adds to a volume it has mounted. Where the system or filesystem can't leave its cache out, the agent and `relay` say so, flush every write and ask the system to drop its copy before each read. A system may ignore that, and network and FUSE filesystems may have caches of their own. Keep `timeout` well above 20 s on such a volume: Windows waits about that long before it retries a command a USB drive has lost.

### USB Devices

`-u VID:PID`, with a USB device's vendor and product IDs in hexadecimal, serves the session over the device's first vendor-specific interface (class `ff`) that has a bulk endpoint each way, on Linux and Windows, and on Apple Silicon Macs in builds with `CHANNEL_USB_MACOS=1`. The interface may be one of several on the device. The endpoints carry the same framed bytes as a serial line, so whatever passes them on unchanged to a terminal or serial line there lets `relay -t` be the operator's side; on the device itself, `relay -s` uses the endpoint files. The device may send transfers of any length: the agent reads one packet at a time, and ends its own transfers with a short or empty packet. `-o` sets the link layer as for serial lines.

`-a` doesn't use USB devices this way. While the agent waits on one, no other program can open its interface; if another program or a driver has it, the agent says "Device or resource busy".

- **Linux** needs write access to the device's file under `/dev/bus/usb`, which usually means root or a udev rule, and `/sys`. An interface that a kernel driver uses can't be taken.
- **Windows** needs its own WinUSB driver on the interface. The device can ask for it with [Microsoft OS descriptors](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/automatic-installation-of-winusb), naming a `DeviceInterfaceGUIDs` value of its choice, so nothing has to be installed; the agent finds the GUID by itself.
- **macOS,** in builds with `CHANNEL_USB_MACOS=1`, needs an Apple Silicon Mac and nothing installed. Give the device itself class and subclass `00`, or `ef`, `02` and `01` if it groups interfaces, and only the interface class `ff`. macOS often [doesn't configure a device](https://developer.apple.com/library/archive/documentation/DeviceDrivers/Conceptual/USBBook/USBDeviceInterfaces/USBDevInterfaces.html) that is itself vendor-specific, and the agent then says "No such device".
- Other systems, Intel Macs included, refuse with "Function not implemented".

### USB HID Devices

`-H VID:PID` serves the session over a USB HID device, on Linux and Windows, and on Apple Silicon Macs in builds with `CHANNEL_HID_MACOS=1`. No driver has to be installed or asked for, but it is slow: a device with 64-byte reports every ms carries at most 64 kB/s each way. The agent uses the device's first HID interface that has:

- a vendor-defined usage page (`ff00` or above), so keyboards and mice are never touched;
- an input and an output report, of up to 4,096 bytes each;
- no report IDs.

The reports carry the same framed bytes as a serial line, one after another. The device must send every report at its full size, as Linux and Windows drop shorter ones. A report that the data doesn't fill is filled up with zeros, and only after a zero byte, which ends a frame. A lost report is sent again by the link layer. On a Linux USB gadget, `relay -s` does this with the HID function's file (see "Relay on Byte Streams").

- **Linux** needs read and write access to the device's `/dev/hidrawN`, which usually means root or a udev rule, and `/sys`. A second agent on the device says "Device or resource busy", but other programs can still open it, and what they send would reach the operator's side.
- **Windows** lets no other program open the interface while the agent has it.
- **macOS,** in builds with `CHANNEL_HID_MACOS=1`, needs an Apple Silicon Mac, and the agent to run as root or as a user who is logged in at the Mac; otherwise it says "Permission denied". While the agent has the interface, other programs get none of its reports.
- Other systems, Intel Macs included, refuse with "Function not implemented".

`-a` doesn't look for HID devices.

### Relay on Byte Streams

`relay -s -r FILE -w FILE` is the operator's side of the same framed bytes on two files that are byte streams, and exist already, instead of a file pair: named pipes, or the files of a Linux USB gadget, whether FunctionFS's endpoints or a HID function's. It runs on the device, whose own scripts set the gadget up: a vendor-specific interface with a bulk endpoint each way. `-r` is the endpoint the host writes (OUT) and `-w` the one it reads (IN); the files are numbered in the order of the descriptors, so with IN first:

```
ssh -o ServerAliveInterval=30 -o ProxyCommand='jumpbox.com relay -s -r /dev/ffs/ep2 -w /dev/ffs/ep1' USER@x
```

A gadget's HID function has one file for both ways, which exists once the gadget is bound to its controller. Give the function a report descriptor with a vendor-defined usage page and no report IDs:

```
ssh -o ServerAliveInterval=30 -o ProxyCommand='jumpbox.com relay -s -r /dev/hidg0 -w /dev/hidg0' USER@x
```

`relay` may start before the host has set the device up, and ends with "Cannot send after transport endpoint shutdown" when the device is unplugged. The file it reads is locked (`flock()`) until it ends, so a session started at once waits up to `lock-wait` for the last one to finish. macOS has no such locks for named pipes: wait there until the last `relay` has ended. Windows refuses `-s` with "Function not implemented".

### Running Programs

`jumpbox.com run` starts a program the same way on every system and exits with its exit status:

```
jumpbox.com run -c 'LINE'          # LINE with /bin/sh -c, or on Windows %ComSpec% /d /s /c
jumpbox.com run PROGRAM ARG...     # PROGRAM directly, searched for in PATH
jumpbox.com run                    # the interpreter, reading commands: /bin/sh, or %ComSpec% /d
```

On Windows, `-c` hands LINE to `cmd.exe` unchanged, quotes included. The binary run as `jumpbox.com -c LINE` does the same as `run -c LINE`, and run as a login shell (a name starting with `-` and no arguments) does the same as `run`, so it can be given wherever a shell is expected. On Linux and macOS an APE started by `execve()` restarts itself through its shell script header by its path, so a login shell's name doesn't reach it there; the session shell on those systems is the user's own.

On Windows, `jumpbox.com pty [-a NAME] [-s COLSxROWS] [-r FD] PROGRAM ARG...` runs PROGRAM in a new pseudoconsole, passing standard input to it and its output, escape sequences included, to standard output, and exits with its exit status. `-a` gives PROGRAM NAME as its `argv[0]`, as a login shell gets `-sh`, PROGRAM still being found by its path or in `PATH`. `-r` reads size changes from descriptor FD as `COLS ROWS` lines. The agent's sessions use it for their terminal; on other systems it refuses, as the SSH server gives sessions a terminal there.

### Authorised Keys

The agent reads `authorized_keys` from the directory given with `-k`, by default `/zip/jumpbox`: the file's own zip. To add the operator's key without rebuilding, add it to the zip, with the file named so that it ends in `.com` (`zip` would otherwise write a separate `.zip` file):

```
mkdir -p keys/jumpbox && cp operator.pub keys/jumpbox/authorized_keys
(cd keys && zip -r ../jumpbox.com jumpbox)
```

The file's name must start with `jumpbox` or `toybox`, or name a command, since that is how it chooses what to run.

### Operator Side

- **Listening agent:** `ssh -p 2222 USER@HOST`.
- **Agent on standard input and output:** `ssh -o ProxyCommand='CHANNEL jumpbox.com agent' USER@x`, where `CHANNEL` carries the bytes, such as another `ssh` or a serial tool.
- **Agent on a serial line or file pair:** `ssh -o ProxyCommand='jumpbox.com relay -t /dev/ttyUSB0' USER@x`, or `relay -r out -w in` for a file pair, with the agent's files swapped and the same `-o` settings. On a USB gadget, `relay -s` (see "Relay on Byte Streams"). `relay` carries its standard input and output through the link layer until either side closes.
- **Agent connecting out:** accept the connection and run the client over it, for example `ssh -o ProxyCommand='nc -l -p 2222' USER@x`.
- **Files:** Dropbear has no SFTP server, so use `scp -O` with OpenSSH, or `tar` over a session. The agent runs its own `scp` for these, so the machine needs none. A remote path is not expanded by a shell: quote one with spaces (`USER@x:'dir/a b'`), and give globs and `~` only where the machine has an `scp` of its own.

## Testing

- `make test`: quick checks of the built commands, and SSH sessions served by the agent over each channel, checked with OpenSSH's client. Serial lines are simulated, clean and noisy, by `tests/serial-line.py`, which joins two pseudo-terminals.
- `tests/start.sh [APE [IMAGE [SHELL]]]` starts the file in Linux containers that lack tools, the C library or usable directories. It needs `podman` or `docker`, and is part of `make test`.
- `tests/netlink.sh [APE]` runs `ip` on interfaces it creates, and compares JumpBox's own netlink answers with the Linux kernel's. It needs cosmocc and a network namespace of its own with `CAP_NET_ADMIN`, and with `CAP_SYS_ADMIN` also checks an interface whose lower one is in another namespace. It is part of `make test`. The checks of `ip tunnel` are skipped where the kernel's tunnel modules aren't loaded.
- `make suites`: toybox's own test suites for 17 commands.
- `make feasibility`: builds a probe of operating-system facilities and a trimmed Dropbear.
- `make test-aarch64`: a few commands, and the SSH session checks, under qemu.
- `tests/smoke.sh [APE]` runs the quick checks on Linux against any build.
- `tests/ssh.sh [APE [LAUNCHER...]]` runs the SSH session checks on Linux or macOS against any build, started directly or through a launcher such as `qemu-aarch64 ape-aarch64.elf`.
- `tests/freebsd.sh APE`, on a FreeBSD machine, compares the mounts, network addresses and processes JumpBox lists with the system's own tools, and runs sessions with and without a terminal. Copy `process/` and `tests/` there too for the comparison with FreeBSD's headers.
- `tests/files-volume.sh [APE]` runs sessions over a file pair on a mounted FAT volume whose image `tests/volume-bridge.py` changes underneath, as a device would. It mounts the volume, so on Linux it needs root or `sudo`; it also runs on macOS. With `strace` installed it also checks the case where the cache can't be left out.
- `tests/usb.sh [APE [VERSION]]` starts a small Linux machine under QEMU and runs sessions over a USB device that `tests/usb-device.py` plays through QEMU's USB redirection, alone and as one of several interfaces, with unplugging. It needs `/dev/kvm`, QEMU and a kernel with USB support. With `--hid` first, the device is a HID one, which also loses reports. The script can play the same devices for a Windows machine.
- `tests/usb-gadget.sh [APE [VERSION]]` does the same with a real gadget in place of the script, on the kernel's `dummy_hcd` and FunctionFS modules, with the agent and `relay -s` in one machine; `--hid` uses the kernel's HID gadget instead.
- `tests/usb-macos.sh` and `tests/hid-macos.sh` run the macOS USB and HID channels on Linux as arm64 programs, against the stand-ins for IOKit in `tests/usb-macos-fake.c` and `tests/hid-macos-fake.c`; they are part of `make test`. `tests/usb-macos-layout.c` and `tests/hid-macos-layout.c` compare the channels' declarations with Apple's headers on a Mac, as part of `tests/macos.sh`, which also looks for devices that aren't there and so needs a build with `CHANNEL_USB_MACOS=1` and `CHANNEL_HID_MACOS=1`.
- The Systems workflow runs the Linux checks on x86-64 and aarch64, and the Windows and macOS checks, on GitHub's hosted runners on every push to `main`. Run by hand with `compare`, it also builds with the released cosmocc and with an unmodified Cosmopolitan commit (`base_commit`), to show which failures the fork's fixes cause or cure.

## Constraints

- Only x86-64 and aarch64. Tested on Linux; a few commands on macOS 15 (Apple Silicon) and FreeBSD 15.2 (x86-64).
- Linux needs a shell to start the file; see [Starting on Linux](#starting-on-linux). On Apple Silicon the file extracts a prebuilt, ad-hoc signed loader with `dd`, `gzip`, `mkdir`, `chmod` and `mv`; it has been tested on a hosted macOS 15 runner, with System Integrity Protection disabled.
- Windows needs version 8 or later.
- `hostname` prints the machine's name but can't set it: Cosmopolitan provides no `sethostname()`.
- `df` and `mount` list mounts on Linux, macOS, FreeBSD, OpenBSD and Windows (one per drive, as `/c`); NetBSD isn't supported. Mounting and unmounting (`mount DEVICE DIR`, `umount`) work only on Linux and are refused elsewhere; `UUID=` and `LABEL=` devices and image files need the machine's own `blkid` and `losetup`.
- `ip` shows network interfaces and addresses (`ip addr`, `ip link`) on Linux, macOS, Windows and FreeBSD 13.2 or later. Routes are listed there too (`ip route`); on macOS those that count only for programs bound to one interface are left out, and on Windows the metric is the route's and the interface's together, as `route print` shows it. `ip route get` works only on Linux and FreeBSD. Changing settings, and `ip rule` and `ip tunnel`, work only on Linux. OpenBSD and NetBSD aren't supported. On Windows an adapter's name is shortened to 15 bytes with `_` for spaces, which is the name to give `ip`; the full name is shown as its `alias`. macOS doesn't say whether a cable is connected, so an interface that is up has the state `UNKNOWN`.
- `cp --preserve=xattr`, `mv` and `tar --selinux` keep extended attributes on Linux and macOS only.
- `ps`, `pgrep`, `pkill`, `pidof` and `killall` work on Linux, macOS, Windows and FreeBSD; elsewhere they refuse. On macOS only root sees other users' command lines, sizes, CPU times and working directories (`pwdx`), and users other than the current one and the system's own accounts show as numbers. On Windows the command line needs Windows 8.1 or later, processes whose owner can't be read show `?` as their user, `killall` and `pkill` end processes outright, and `pwdx` refuses. Windows gives `id` no groups but the current user's own. `top` is Linux-only.

## Licence

JumpBox is under the [0BSD licence](LICENSE). The built file also contains toybox (0BSD), Cosmopolitan (ISC, with third-party parts under their own licences) and Dropbear (MIT-style, with parts under their own licences; see `dropbear/LICENSE`).
