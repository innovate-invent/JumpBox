# JumpBox

## Overview

JumpBox is a portable toolbox for working on a computer in unknown condition. It builds [toybox](https://landley.net/toybox/) with [Cosmopolitan](https://github.com/jart/cosmopolitan) as one Actually Portable Executable for x86-64 and aarch64. The remote session is not implemented yet; the build currently produces the toolbox only.

## Building

Needs `podman`, `make`, `curl` and `git`. Everything that was downloaded runs in containers.

```
git submodule update --init --depth 1
make
```

The result is `build/out/toybox.com`.

### Build Parameters

| Parameter | Default | Meaning |
|---|---|---|
| `OUT` | `build/out` | Output directory |
| `PODMAN` | `podman` | Container command |
| `COSMOCC_URL` | the GitHub release | Where to fetch cosmocc; the checksum in `checksums/` must match |
| `ZIG_URL` | ziglang.org | Where to fetch Zig, which compiles the Apple Silicon loader; the checksum must match |
| `XNOTIFY_POLL_MS` | `100` ms | Compile-time interval of `tail -f` polling, set in `CFLAGS` by `scripts/cosmo-flags.sh` |
| `COSMOCC_DIR` | none | Another cosmocc to build with, such as `build/cosmo/work/cosmocc` from `make cosmocc` |
| `COSMO_WORK` | `build/cosmo/work` | Where `make cosmocc` builds the `cosmopolitan/` submodule |

### Build Inputs

- `toybox/`: submodule, pinned. `patches/toybox/` is applied in order to a copy.
- `cosmopolitan/`: submodule, a fork of Cosmopolitan's development branch with fixes for Windows; used only through `COSMOCC_DIR`.
- `config/portable.config`: the toybox configuration.
- `checksums/`: the checksums of cosmocc (recorded by this project; no published value was found) and Zig (from ziglang.org).

## Testing

- `make test`: quick checks of the built commands.
- `make suites`: toybox's own test suites for 17 commands.
- `make feasibility`: builds a probe of operating-system facilities and a trimmed Dropbear.
- `make test-aarch64`: a few commands under qemu.

## Constraints

- Only x86-64 and aarch64. Tested on Linux; a few commands on macOS 15 (Apple Silicon).
- A first start on Linux needs a shell, `dd`, `gzip`, `mkdir`, `chmod` and `mv`. On Apple Silicon the file extracts a prebuilt, ad-hoc signed loader with `dd`, `gzip`, `mkdir`, `chmod` and `mv`; it has been tested on a hosted macOS 15 runner, with System Integrity Protection disabled.
- Windows needs version 8 or later.

## Licence

JumpBox is under the [0BSD licence](LICENSE). The built file also contains toybox (0BSD) and Cosmopolitan (ISC, with third-party parts under their own licences).
