#!/bin/bash
# Fetch the iPhone X device tree (34 KB) out of the iOS 16.5 IPSW on Apple's CDN and put its
# decoded form at komodo/research/d22ap.adt, where mkadt_komodo.py takes /product from.
# Touches only this PC; nothing goes to the phone.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
EMU=${HAKIOS_XNU_KERNEL:-$HERE/../emu/hackios-xnu-kernel}
[ -d "$EMU" ] || EMU=$HERE/../hackios-xnu-kernel
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
python3 "$EMU/sysimage/fetch-from-ipsw.py" Firmware/all_flash/DeviceTree.d22ap.im4p "$W/dt.im4p"
python3 "$EMU/xnuloader/im4p.py" "$W/dt.im4p" "$W/dt.lzfse"
if ! command -v lzfse >/dev/null; then
	git clone -q --depth 1 https://github.com/lzfse/lzfse "$W/lzfse"
	make -s -C "$W/lzfse" >/dev/null
	PATH=$W/lzfse/build/bin:$PATH
fi
lzfse -decode -i "$W/dt.lzfse" -o "$HERE/research/d22ap.adt"
python3 "$HERE/mkadt_komodo.py" --dump --highmem 2>/dev/null | grep -E "^ *(product|haptics) \{" || { echo "НЕТ узла /product"; exit 1; }
echo "OK: $HERE/research/d22ap.adt ($(wc -c < "$HERE/research/d22ap.adt") bytes)"
