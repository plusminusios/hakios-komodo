#!/bin/bash
# repack-root.sh: rebuild userland/root-komodo.apfs from work/rootgl/redwood.
#
# The root tree is the userland extracted from the HackiOS/HeliumStudio build.
# The old root-komodo.apfs is used only as the source of the APFS container and
# volume UUIDs, so that the system keeps seeing the same volumes.
#
# Expected layout (override with HAKIOS_ROOT / HAKIOS_USERLAND / HAKIOS_XNU_KERNEL):
#   work/rootgl/redwood/                     the userland root tree
#   userland/root-komodo.apfs                current image (kept as .prev)
#   userland/root-komodo-before-swr.apfs     reference image for the UUIDs
#   hackios-xnu-kernel/tools/apfs/mkapfs.py  the APFS writer
set -e
ROOT="${HAKIOS_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
USERLAND="${HAKIOS_USERLAND:-$ROOT/userland}"
UPSTREAM="${HAKIOS_XNU_KERNEL:-$ROOT/hackios-xnu-kernel}"
T=$ROOT/komodo/tools; A=$UPSTREAM/tools/apfs; U=$USERLAND; W=$ROOT/work
cd "$ROOT"

for f in "$W"/rootgl/redwood/lib/*.dylib; do
	"$ROOT/xnu-linux/deps/llvm/bin/llvm-objdump" --macho --private-headers "$f" |
		grep -A4 LC_BUILD_VERSION | grep -q "platform ios" || { echo "NOT iOS: $f"; exit 1; }
done

rm -f "$W/root-new.apfs"
nice python3 "$A/mkapfs.py" -z --plain fw -o "$W/root-new.apfs" redwood="$W/rootgl/redwood" > "$W/mkapfs.log" 2>&1
python3 "$T/uuidfix.py" "$U/root-komodo-before-swr.apfs" "$W/root-new.apfs" "$A"
rm -rf "$W/verify"
python3 "$T/apfs_extract.py" "$W/root-new.apfs" "$W/verify" "$A" 2>/dev/null
diff -rq --no-dereference "$W/rootgl/redwood" "$W/verify" && echo "tree verified"

cp "$U/root-komodo.apfs" "$U/root-komodo.apfs.prev"
cp "$W/root-new.apfs" "$U/root-komodo.apfs"
echo installed
