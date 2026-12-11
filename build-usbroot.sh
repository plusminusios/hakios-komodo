#!/bin/bash
ROOT="${HAKIOS_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)}"
USERLAND="${HAKIOS_USERLAND:-$ROOT/userland}"
# build-usbroot.sh [MB] [PREFIX] ["extra boot-args"]
# RAM-only image that boots and then waits for the root image over USB
# (rd=usbroot0). MB is how much RAM is reserved for the incoming image.
# Nothing is flashed; boot it with `fastboot boot`.
set -euo pipefail
MB="${1:-2600}"
PREFIX="${2:-xnu-usbroot}"
EXTRA="${3:-}"
SHIM=${ROOT}/komodo/shim
OUT=${ROOT}/xnu-linux/out
KERNEL=$OUT/kernel.development.tegu
# How long the panic stays on screen before PSCI SYSTEM_RESET. Since the panic is
# pushed to the host over USB (tegu_usb_panic_flush), there is no longer any need to
# keep it up long enough to photograph: a short value just makes runs come round faster.
PANICRESET="${PANICRESET:-600}"
# unentitled_ios_sim_launch=1 is not optional here. The kernel is built for
# PLATFORM=MacOSX (that is where ARM_LARGE_MEMORY comes from), so every exec of a
# PLATFORM_IOS binary goes through the check in process_signature() that normally
# only lets simulator binaries run if they carry
# com.apple.private.security.no-sandbox. launchd.ios does not carry it, and init
# execs it plainly (no posix_spawn attributes), so without this boot-arg the exec
# fails with EACCES, launchd.ios is SIGKILLed, and since it is process 1 the
# kernel panics: "unexpected SIGKILL of launchd.ios (CS_KILLED) ... namespace 9
# code 0xe" -- OS_REASON_EXEC / EXEC_EXIT_REASON_WRONG_PLATFORM. The same check
# also failed init's hello_dyn test (the one failure out of its 36).
# rd=md0 usbroot=1, not rd=usbroot0: the root really is md0, and this is the value
# userland reads back out of kern.bootargs. libignition picks its boot spec from it --
# md<N> gives the two-stage "ramdisk" spec (what the QEMU stand boots, skipping fsck,
# mount-phase-1, data-protection and keybag), anything else gives the 7-stage "local"
# spec, which looks for a preboot volume that does not exist and then lets launchd run
# the keybag boot task: MobileKeyBag finds no /private/var/keybags/systembag.kb, prints
# "FATAL KEYBAG ERROR: kb_load" and reboots into recovery. usbroot=1 is what now turns
# the USB root hook on (IOKitBSDInit.cpp: tegu_usb_root_wanted).
# epoch= is the wall clock, in seconds since 1970. There is no RTC driver on this
# board, so without it IOPlatformExpert::getGMTTimeOfDay() answers 0 and the whole
# system runs in 1970 -- which run m04 showed in every line it logged. To trustd and
# securityd a 1970 clock means every certificate in the system is "not yet valid", so
# trust evaluation, mobileactivationd and every piece of date arithmetic are wrong
# from the first second. The reference boot that reaches SpringBoard passes exactly
# this (epoch=1793923363 in emu/ios-console.log) and is stamped 2026 throughout.
# Read by iokit/Kernel/arm/TeguPlatformExpert.cpp (getGMTTimeOfDay).
EPOCH="${EPOCH:-$(date +%s)}"
# CPUS: how many cores XNU starts (TeguCPU.cpp, PSCI CPU_ON). cpu0 is a little
# Cortex-A520; 1-3 the other A520s, 4-6 the Cortex-A720s, 7 the Cortex-X4.
# Every run up to m28 was cpus=1, all of iOS on the slowest core.
# A secondary that does not come up panics with its reason within 5 s.
CPUS="${CPUS:-1}"
CMD="debug=0xc serial=3 cpus=$CPUS keepsyms=1 -enable_kprintf_spam -noprogress wdt=-1 panicreset=$PANICRESET rd=md0 usbroot=1 usbrootmb=$MB epoch=$EPOCH unentitled_ios_sim_launch=1 island=0 $EXTRA"
# Optional image embedded in the boot image itself (mkpayload_komodo.py --ramdisk).
# Booting a full iOS needs two images, and their slots are NOT interchangeable:
# HeliumStudio's userland hardcodes them, stage0.c mounting /dev/md1 and init.c reading
# the cryptexes from /dev/md0. So:
#   md0 = system.apfs  (2.3 GB, over USB, the root)   <- what push-root.py sends
#   md1 = root.apfs    (6 MB, embedded here)          <- RAMDISK=
# This is the pairing their QEMU stand boots to SpringBoard. The embedded image is given
# md1 by name in iokit/bsddev/IOKitBSDInit.cpp, because the ADT ramdisk is registered
# before the rd=usbroot0 hook and would otherwise take md0.
# RAMDISK is NOT optional for an iOS boot, and leaving it to the caller cost run m05:
# both images were built without it, and 2.5 minutes into the run -- after the whole 2.3 GB
# root had been pushed over USB -- stage0 said
#     stage0: cannot mount /dev/md1 on /hakios: No such file or directory
# and halted the machine ("syncing disks... Killing all processes", "CPU halted"). A required
# component that is silently absent must not be a matter of remembering an environment
# variable, so md1 now defaults to the embedded root.apfs and a missing one is refused here,
# in a second, instead of on the phone in two and a half minutes.
# Set RAMDISK=none deliberately to build an image with no md1 (kernel-only diagnostics).
RD="${RAMDISK:-${USERLAND}/root.apfs}"
if [ "$RD" = none ]; then
        RD=""
        echo ">> ВНИМАНИЕ: образ без md1 -- stage0 остановит машину, iOS так не загрузится"
elif [ ! -f "$RD" ]; then
        echo ">> нет встроенного образа md1: $RD" >&2
        echo ">> это root.apfs (~6 МиБ); без него stage0 останавливает машину" >&2
        exit 3
fi
cd "$SHIM"
rm -f payload.bin
make -s xnuboot KERNEL="$KERNEL" PREFIX="$PREFIX" CMDLINE="$CMD" ${RD:+RAMDISK="$RD"}
rm -f payload.bin
cp "$PREFIX"-raw.img "$PREFIX"-stocklike.img "$OUT"/
echo ">> built $PREFIX (${MB} MiB buffer) -> $OUT/$PREFIX-stocklike.img"
echo ">> boot-args: $CMD"
