#!/bin/bash
ROOT="${HAKIOS_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)}"
USERLAND="${HAKIOS_USERLAND:-$ROOT/userland}"
# Unattended run: build the image (EPOCH baked now), boot it into RAM with
# onerun.sh, and let teguautoreset bring the phone back to Android afterwards.
# NOTHING is flashed: onerun.sh only ever uses `fastboot boot`.
#   ./nightrun.sh ID WATCH_SECONDS AUTORESET_SECONDS [extra boot-args]
set -u
cd ${ROOT}
ID="$1"; WATCH="$2"; AR="$3"; EXTRA="${4:-}"
RAMDISK=${USERLAND}/root-komodo.apfs \
CPUS=8 PANICRESET=30 ./build-usbroot.sh 2600 xnu-usbroot-ios \
    "tegufb_hz=${HZ:-30} teguautoreset=$AR $EXTRA" > logs-phone/build-$ID.out 2>&1 || {
	echo ">> сборка образа $ID не удалась"; tail -5 logs-phone/build-$ID.out; exit 9; }
xnu-linux/deps/llvm/bin/llvm-nm xnu-linux/out/kernel.development.tegu > logs-phone/syms-$ID.txt 2>/dev/null   # this run's own symbols, for its backtraces
grep -a ">> boot-args" logs-phone/build-$ID.out
./onerun.sh "$ID" "$WATCH"
