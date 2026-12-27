"""Prepare the start scripts, and store what they and start/restore.c need.

Usage: embed.py scripts FILE...
           Print the scripts for apelink's -S, without comments and with each
           @NAME@ widened to the room its value needs.
       embed.py loaders APE MACOS_LOADER X86_64_LOADER AARCH64_LOADER
           Store the loaders and the file's own first bytes in APE's zip, and
           fill in the names.
"""
import gzip
import re
import struct
import sys
import zipfile

HEADER = 64  # bytes of an ELF header, which --assimilate writes over the start
MARK_AT = 15  # the last padding byte of e_ident
MARK = ord('J')  # tells start/restore.c to change the file back
SCAN_MAX = 8192  # bytes in which the APE loader looks for ELF headers
WIDTH = {'SKIP': 10, 'COUNT': 6, 'HEADER': 4 * HEADER}  # characters


def widened(name):
    return f'@{name}@'.ljust(WIDTH[name.split('_')[-1]], '@')


def scripts(paths):
    for path in paths:
        for line in open(path):
            if not line.startswith('#'):
                print(re.sub(r'@(\w+)@', lambda m: widened(m[1]), line), end='')


def octal(data):
    return ''.join(f'\\{byte:03o}' for byte in data)


def assimilated_headers(start):
    """The ELF headers that Cosmopolitan's own start script writes."""
    headers = {}
    for text in re.findall(rb"printf '([^']*)' >&7", start):
        # printf keeps the low 8 bits, and apelink writes some as \\770.
        data = re.sub(rb'\\([0-7]{1,3})', lambda m: bytes([int(m[1], 8) & 255]), text)
        # e_machine, at offset 18
        machine = {62: 'X86_64', 183: 'AARCH64'}[struct.unpack('<H', data[18:20])[0]]
        if len(data) != HEADER or data[:4] != b'\x7fELF' or data[MARK_AT]:
            sys.exit('unexpected ELF header in the start script')
        headers[machine] = data[:MARK_AT] + bytes([MARK]) + data[MARK_AT + 1:]
    return headers


def converted_size(start):
    """How many of the file's first bytes --assimilate changes."""
    # On x86-64 macOS dd copies a Mach-O header there, longer than ELF's.
    copies = re.findall(rb'dd if="\$o" of="\$o" bs=1 skip=\d+ +count=(\d+)', start)
    if len(copies) != 1:
        sys.exit('no single Mach-O header copy in the start script')
    return max(HEADER, int(copies[0]))


def store(ape, entry, data):
    """Store data in the zip uncompressed, and return its offset in APE."""
    with zipfile.ZipFile(ape, 'a') as z:
        z.writestr(zipfile.ZipInfo(entry), data)  # fixed 1980 timestamp
        header = z.getinfo(entry).header_offset
    image = open(ape, 'rb').read()
    # local file header: name and extra lengths are at offset 26, data follows at 30
    name, extra = struct.unpack('<HH', image[header + 26:header + 30])
    offset = header + 30 + name + extra
    if image[offset:offset + len(data)] != data:
        sys.exit(f'{entry} not found where the zip says it is')
    return offset


def loaders(ape, macos, x86_64, aarch64):
    start = open(ape, 'rb').read(SCAN_MAX)
    if set(re.findall(rb'/\.ape-([0-9.]+)', start)) != {b'1.10'}:
        sys.exit("the start scripts' loader version differs from Cosmopolitan's")
    values = {'HEADER': octal(start[:HEADER])}
    portable = start[:converted_size(start)]
    store(ape, 'jumpbox/header', portable)
    for name, header in assimilated_headers(start).items():
        values[f'{name}_HEADER'] = octal(header)
    for name, entry, data in (
            ('MACOS', 'ape-macos-arm64.gz',
             gzip.compress(open(macos, 'rb').read(), 9, mtime=0)),
            # Uncompressed, for machines without gzip.
            ('X86_64', 'ape-x86_64.elf', open(x86_64, 'rb').read()),
            ('AARCH64', 'ape-aarch64.elf', open(aarch64, 'rb').read())):
        values[f'{name}_SKIP'] = str(store(ape, f'jumpbox/{entry}', data))
        values[f'{name}_COUNT'] = str(len(data))
    image = bytearray(open(ape, 'rb').read())
    for name, value in values.items():
        marker = widened(name).encode()
        at = image.find(marker)
        if at < 0 or image.find(marker, at + 1) >= 0 or len(value) > len(marker):
            sys.exit(f'@{name}@ missing, not unique or too narrow')
        image[at:at + len(marker)] = value.encode().ljust(len(marker))
    if image[:len(portable)] != portable:
        sys.exit('a name lies within the bytes that --assimilate changes')
    if len(assimilated_headers(bytes(image[:SCAN_MAX]))) != 2:
        sys.exit(f'the start scripts leave no room in the first {SCAN_MAX} bytes')
    open(ape, 'wb').write(image)


if sys.argv[1] == 'scripts':
    scripts(sys.argv[2:])
else:
    loaders(*sys.argv[2:])
