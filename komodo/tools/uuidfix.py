#!/usr/bin/env python3
"""uuidfix.py ORIG NEW APFSDIR: put ORIG's container and volume UUIDs into NEW (blocks 0 and 2:
nx_uuid at 72; block 63: apfs_vol_uuid at 240) and redo those blocks' Fletcher-64 checksums."""
import sys, struct
sys.path.insert(0, sys.argv[3]); import apfs
o = open(sys.argv[1], 'rb').read(); n = bytearray(open(sys.argv[2], 'rb').read())
BS = 4096
def fix(blk, off):
    n[blk*BS+off:blk*BS+off+16] = o[blk*BS+off:blk*BS+off+16]
    b = bytes(n[blk*BS:(blk+1)*BS])
    n[blk*BS:blk*BS+8] = struct.pack('<Q', apfs._make_fletcher64()(b[8:])) if callable(apfs._make_fletcher64()) else b[:8]
for blk, off in ((0, 72), (2, 72), (63, 240)):
    fix(blk, off)
    assert apfs.checksum_ok(bytes(n[blk*BS:(blk+1)*BS])), blk
open(sys.argv[2], 'wb').write(n)
print('uuids copied, checksums ok')
