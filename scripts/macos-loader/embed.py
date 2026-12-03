"""Store the macOS loader in the APE's zip and point the stub at it.

Usage: embed.py APE LOADER

The stub (stub.sh) is linked in with placeholder numbers, which this replaces
with the offset and length of the compressed loader.
"""
import gzip
import struct
import sys
import zipfile

ENTRY = 'jumpbox/ape-macos-arm64.gz'
SKIP, COUNT = b'1111111111', b'222222'  # placeholders in stub.sh
STUB_MAX = 8192  # bytes in which the stub must lie
ape, loader = sys.argv[1:]

data = gzip.compress(open(loader, 'rb').read(), 9, mtime=0)
with zipfile.ZipFile(ape, 'a') as z:
    z.writestr(zipfile.ZipInfo(ENTRY), data)  # stored, fixed 1980 timestamp
    header = z.getinfo(ENTRY).header_offset
image = bytearray(open(ape, 'rb').read())
# local file header: name and extra lengths are at offset 26, data follows at 30
name, extra = struct.unpack('<HH', image[header + 26:header + 30])
offset = header + 30 + name + extra
if bytes(image[offset:offset + len(data)]) != data:
    sys.exit('loader not found where the zip says it is')
for marker, value in ((SKIP, offset), (COUNT, len(data))):
    at = image.find(marker)
    if at < 0 or at > STUB_MAX or image.find(marker, at + 1) >= 0:
        sys.exit(f'placeholder {marker!r} missing or not unique')
    image[at:at + len(marker)] = str(value).encode().ljust(len(marker))
open(ape, 'wb').write(image)
