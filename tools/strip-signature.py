"""Removes the code signature from a Windows .exe, so it can be compared with a build of your own.
Usage: python3 tools/strip-signature.py IsleCompanion.exe unsigned.exe
Clears the certificate table entry, cuts the file where the signature starts and writes the PE checksum again.
Prints the build time stored in the file (seconds since 1970); build with SOURCE_DATE_EPOCH set to it."""
import struct, sys

data = bytearray(open(sys.argv[1], 'rb').read())
pe = struct.unpack_from('<I', data, 0x3c)[0]
assert data[pe:pe + 4] == b'PE\0\0'
stamp = struct.unpack_from('<I', data, pe + 8)[0]
opt = pe + 24
magic = struct.unpack_from('<H', data, opt)[0]
dd = opt + (112 if magic == 0x20b else 96)
cert = dd + 4 * 8
off, size = struct.unpack_from('<II', data, cert)
if off:
    assert off + size == len(data), 'signature is not at the end of the file'
    del data[off:]
    struct.pack_into('<II', data, cert, 0, 0)
ck = opt + 64
struct.pack_into('<I', data, ck, 0)
total = 0
for i in range(0, len(data) - len(data) % 2, 2):
    total += struct.unpack_from('<H', data, i)[0]
    total = (total & 0xffff) + (total >> 16)
if len(data) % 2:
    total += data[-1]
    total = (total & 0xffff) + (total >> 16)
total = (total & 0xffff) + (total >> 16)
struct.pack_into('<I', data, ck, total + len(data))
open(sys.argv[2], 'wb').write(data)
print(stamp)
