#!/usr/bin/env python3
"""apfs_extract.py IMAGE OUTDIR: every directory, file (decompressed) and symlink of the
first volume, with its permission bits. Uses the project's read-only apfs.py."""
import os, sys
sys.path.insert(0, sys.argv[3])
import apfs
img, out = sys.argv[1], sys.argv[2]
c = apfs.Container(img)
v = apfs.pick_volume(c, None)
root = v.lookup("/")[0]
n = 0
for p, name, fid, dt in apfs.walk(v, root, ""):
    ino = v.inode(fid)
    dst = os.path.join(out, p.lstrip("/"))
    if ino.is_dir:
        os.makedirs(dst, exist_ok=True)
    elif ino.is_link:
        os.symlink(ino.symlink_target_bytes().decode(), dst)
    elif ino.is_reg:
        with open(dst, "wb") as f:
            f.write(ino.contents())
    else:
        raise SystemExit("unexpected file type: %s mode %o" % (p, ino.mode))
    if not ino.is_link:
        os.chmod(dst, ino.mode & 0o7777)
    n += 1
print("extracted", n, "entries", file=sys.stderr)
