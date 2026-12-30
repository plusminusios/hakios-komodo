# Installation and first run

*English · [Русский](INSTALL.ru.md)*

This guide gets `hakios-komodo` running on a Pixel 9 Pro XL **without flashing
anything**. Every image is loaded into RAM with `fastboot boot`; a normal reboot
returns the phone to the Android installation that is already there.

There are two levels:

| Level | What you get | What you need |
| --- | --- | --- |
| **1. Kernel and diagnostics** | XNU boots, framebuffer console, USB console, CPU/display/touch probes | this repository + Android platform-tools |
| **2. Full iOS userland** | `init`, `launchd`, `backboardd`, SpringBoard, touch | additionally the iOS 16.5 APFS images (not distributed here) |

Read [Safety](#safety) before the first boot.

---

## 1. Requirements

### Phone

- Google Pixel 9 Pro XL (`komodo`).
- Bootloader unlocked. Unlocking wipes the phone — do this before you have data
  you care about, and follow Google's official procedure.
- USB-C **data** cable. Charge-only cables are the most common cause of a failed
  first run.
- Android still installed and bootable. This port never removes it.

### Host

- x86_64 Linux (the build is tested on Arch; any modern distribution works).
- At least 40 GB free disk for a clean kernel build, 8 GB RAM and 4+ cores
  recommended. Allow more space for the optional iOS userland images.
- For the kernel build: `bash`, `git`, `curl`, `xz`, `tar`, `make`, `gcc`,
  `clang`, `clang++`, `flex`, `bison`, `m4`, `perl`, `python3`, `autoconf`, and
  `automake`. The script also uses `file` and standard archive/ELF utilities.
- For USB streaming: `libusb-1.0` at runtime. For the optional offline shim test:
  `aarch64-linux-gnu-gcc`, its binutils, and `xxd`.
- Android platform-tools (`adb`, `fastboot`). Put them in `platform-tools/` at the
  repository root, or make `adb`/`fastboot` available in `PATH` and adjust the
  scripts.
- For level 2: enough disk for the unpacked iOS 16.5 IPSW and the userland build
  (another ~30–50 GB).

The XNU build downloads LLVM 18.1.8, the theos cctools and the macOS 13.3 SDK on
first use (~1.5 GB).

On Arch, a typical dependency install is:

```bash
sudo pacman -S --needed base-devel git curl xz tar clang flex bison m4 perl \
  python autoconf automake libusb android-tools
# Optional offline shim test:
sudo pacman -S --needed aarch64-linux-gnu-gcc xxd
```

On Debian/Ubuntu, install the equivalent build packages and Android Platform-Tools
from your distribution or Google's official download page. The cross-compiler is
usually `gcc-aarch64-linux-gnu`; `xxd` may be provided by `xxd` or `vim-common`.
Package names can vary by release.

---

## 2. Get the sources and create the layout

```bash
git clone https://github.com/plusminusios/hakios-komodo.git
cd hakios-komodo
```

The scripts expect this layout:

```text
hakios-komodo/
├── platform-tools/        adb, fastboot              (not tracked)
├── userland/              system.apfs, root.apfs, root-komodo.apfs   (not tracked)
├── xnu-linux/out/         kernel.development.tegu and RAM images     (not tracked)
├── logs-phone/            console logs                              (not tracked)
└── ...                    tracked sources and scripts
```

Install Google's Android Platform-Tools from
<https://developer.android.com/tools/releases/platform-tools>, then extract
`adb` and `fastboot` into `platform-tools/`. Alternatively, install your
distribution's `adb`/`fastboot` package and create the symlinks shown below.

Create the runtime directories and place the two locally prepared APFS images
there before a full iOS boot:

```bash
mkdir -p platform-tools userland logs-phone ipa-serve
# Copy adb and fastboot into platform-tools/, or symlink binaries from PATH.
# Copy the legally prepared system.apfs and root.apfs into userland/.
test -s userland/system.apfs && test -s userland/root.apfs
```

The kernel-only smoke test does not need APFS images. The full iOS run does; the
repository cannot build them from the IPSW by itself, and the legally obtained
userland preparation uses the separate HakiOS/HeliumStudio pipeline described
below.

Optional environment overrides, if you keep things elsewhere:

| Variable | Default | Meaning |
| --- | --- | --- |
| `HAKIOS_ROOT` | directory of the script | repository root |
| `HAKIOS_USERLAND` | `$HAKIOS_ROOT/userland` | directory with the APFS images |
| `RAMDISK` | `$HAKIOS_USERLAND/root.apfs` | image embedded as `md1` (`none` to omit) |
| `CPUS` | `1` in `build-usbroot.sh`, `8` in `nightrun.sh` | cores started by XNU |
| `EPOCH` | current time | wall clock baked into `boot_args` |
| `PANICRESET` | `600` | seconds a panic stays on screen before PSCI reset |

`adb` and `fastboot` are expected at `platform-tools/` in the repository. If
they are already in `PATH`, create symlinks:

```bash
mkdir -p platform-tools
ln -s "$(command -v adb)" platform-tools/adb
ln -s "$(command -v fastboot)" platform-tools/fastboot
```

Check the checkout and shell scripts before building:

```bash
git status --short
for f in ./*.sh komodo/*.sh komodo/tools/*.sh xnu-linux/*.sh xnu-linux/linux/*.sh; do
  [ -f "$f" ] || continue
  bash -n "$f" || exit
done
./komodo/shim/test.sh
```

The shim test is optional and requires the AArch64 cross compiler, matching
binutils and `xxd`; skip its last line if those optional tools are not installed.

The helper scripts print their progress in Russian; the commands and arguments are
documented here.

---

## 3. Build the kernel

```bash
./xnu-linux/run-build.sh
```

The script is idempotent and logs every step to `xnu-linux/logs/`:

1. toolchain (LLVM 18, `ld64`, macOS SDK),
2. XNU `xnu-8796.141.3` + tegu stage scripts + the 81 tegu patches + the komodo
   `008x..` patches,
3. host tools and headers,
4. kernel link,
5. packaging.

Result:

```text
xnu-linux/out/kernel.development.tegu
```

To re-link only after a driver change:

```bash
./xnu-linux/run-build.sh --from 6
```

If a step fails, read the log named in the error message. The build does not
silently fall back to a prebuilt kernel.

---

## 4. Make a RAM image

A boot image is the shim with the kernel payload embedded. It can also embed the
small `md1` support image.

### Level 1 — diagnostics, no iOS images needed

```bash
RAMDISK=none ./build-usbroot.sh 64 xnu-diag
```

This produces `xnu-linux/out/xnu-diag-stocklike.img`. `RAMDISK=none` means "no
`md1`", which is correct for probes; a full iOS boot needs it (see below).

### Level 2 — iOS boot image

Put the images in `userland/` first:

```text
userland/system.apfs        ~2.5 GB   root filesystem, sent over USB as md0
userland/root.apfs          ~6 MB     support image, embedded as md1
userland/root-komodo.apfs   ~30 MB    repacked root used by the unattended scripts
```

Then:

```bash
./build-usbroot.sh 2600 xnu-usbroot-ios
```

- `2600` is the RAM buffer reserved for the incoming `md0` image, in MiB.
- `RAMDISK` defaults to `userland/root.apfs`; a missing file is refused
  immediately, before the phone is rebooted.
- Extra boot arguments can be passed as the third argument.

The same image is rebuilt automatically by `boot-usbroot.sh`, `touch-drv.sh` and
`nightrun.sh`, so you normally do not call `build-usbroot.sh` by hand.

### About the APFS images

They are **not** in this repository and cannot be redistributed here. They are
produced from a legally obtained iOS 16.5 (`20F66`) IPSW with the HakiOS /
HeliumStudio userland pipeline
([`HeliumStudio-Dev/hackios-xnu-kernel`](https://github.com/HeliumStudio-Dev/hackios-xnu-kernel)),
then adapted for komodo. The port keeps its changes to that root tree in
`komodo/tools/`; `repack-root.sh` documents the repack, and expects:

- `work/rootgl/redwood` — the extracted userland root tree,
- a previous `userland/root-komodo.apfs` — used as the source of volume UUIDs,
- `hackios-xnu-kernel/tools/apfs/mkapfs.py` — the APFS writer.

Set `HAKIOS_XNU_KERNEL` to the HeliumStudio checkout:

```bash
HAKIOS_XNU_KERNEL=/path/to/hackios-xnu-kernel ./komodo/tools/repack-root.sh
```

If you only want to boot the port, use the images supplied by the port author.
Do not flash them; they are streamed into RAM.

---

## 5. Host USB permissions

The phone re-enumerates after `fastboot boot` as a vendor-class USB device with
VID:PID `1209:0002`. `push-root.py` claims interface 0 through libusb. Without a
udev rule this fails with `claim interface 0: Access denied` — after the phone has
already left Android, which costs a whole reboot.

Install the rule once:

```bash
sudo cp 99-hakios-usbroot.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
sudo udevadm trigger
```

Alternatively run `push-root.py` with `sudo`, but the rule is the better fix.

No Python packages are required: `push-root.py` uses the standard library and
loads `libusb-1.0` through `ctypes`. Install your distribution's `libusb` package
if it is missing.

---

## 6. Phone networking (optional, needed for iOS)

iOS expects a network. The kernel exposes a CDC-ECM interface over the same USB
cable; the host side is a TAP device `hak0` at `192.168.7.1/24` with NAT.

```bash
sudo ./net-setup.sh
ip addr show hak0
```

The phone should receive an address in `192.168.7.0/24`. This is not required for
kernel-only diagnostics.

`ios.sh` also serves IPAs to TrollStore from `ipa-serve/` on
`http://192.168.7.1:8080/`.

---

## 7. Boot

### Enter fastboot

```bash
./platform-tools/adb devices
./platform-tools/adb reboot bootloader
./platform-tools/fastboot devices
```

Or power off and hold **Power + Volume Down**.

### Level 1 — kernel / channel test

```bash
./boot-usbroot.sh small
```

This builds a 64 MiB RAM image, boots it, waits for `1209:0002`, then streams a
32 MiB random image and saves the kernel console to `logs-phone/usbroot-small-*.txt`.
It proves the whole USB path without any APFS image.

On the phone screen you should see the shim banner, then
`TEGU USBROOT: waiting for the host`, then console output.

### Level 2 — full iOS

```bash
./boot-usbroot.sh ios
```

This embeds `userland/root.apfs` as `md1`, boots, streams
`userland/system.apfs` as `md0`, and keeps reading the console until you press
Ctrl-C. A complete boot reaches SpringBoard after a few minutes (the 2.5 GB push
is a large part of it).

### Unattended iOS run

```bash
./ios.sh 60
```

`ios.sh` is the user-facing wrapper: it starts the IPA server, waits for the phone
(in Android or fastboot), builds an image with touch enabled, boots it, streams
the root, and lets `teguautoreset` return the phone to Android near the end of the
requested number of minutes. It requires `userland/system.apfs` and
`userland/root.apfs`, plus working USB permissions. Keep the cable connected for
the whole session. It uses `fastboot boot`; it does not flash or erase the phone.

`nightrun.sh` and `nightwatch.sh` are the lower-level unattended wrappers used for
long investigations.

### Console

The kernel console is streamed back over USB into `logs-phone/*.txt`. You do not
need to photograph the screen. `analyze-run.py` summarises the last run:

```bash
python3 -I analyze-run.py
python3 -I analyze-run.py logs-phone/night-user-1115-2157.txt
```

`test-logsink.py` verifies the console collector against a fake USB bus and does
not need a phone:

```bash
python3 -I test-logsink.py
```

---

## 8. Touch

Touch is part of the normal iOS image (`touchdrv=1 touchpmic=2`). To diagnose the
controller without booting iOS:

```bash
./probe-touch.sh          # read-only register probe, nothing is written
./touch-drv.sh id         # ask the controller to identify itself
./touch-drv.sh full       # full iOS with touch
```

The only PMIC writes in the project are the two rail-enable bits in
`touch-drv.sh` (S2MPG14 LDO25M and LDO4M, register bits `0x2E`/`0x43`, mask
`0x80`). If identification returns "no 0xa5 marker", retry from a cold start: the
touch SPI bus is shared with the always-on AOC and a warm reboot from Android can
leave the AOC owning it.

---

## 9. Troubleshooting

| Symptom | Cause / fix |
| --- | --- |
| `claim interface 0: Access denied` | udev rule not installed; see step 5. |
| Phone never appears as `1209:0002` | Cable/hub, or the kernel did not reach the USB hook. Check `logs-phone/usbbus-*.txt`: if the bus is silent, it is wiring/PHY; if something appears, it is the kernel. |
| `fastboot boot` returns OKAY but the phone stays in fastboot | Retry after `fastboot reboot bootloader`. `onerun.sh` does this automatically. |
| `stage0: cannot mount /dev/md1` | The boot image has no embedded `root.apfs`. Rebuild without `RAMDISK=none`. |
| `FATAL KEYBAG ERROR` / recovery boot | Wrong root image pairing or a missing `md1`; check the `md0`/`md1` layout above. |
| Everything is dated 1970 | No RTC driver; pass `epoch=` (the scripts bake the current time). |
| Log stops at `TEGU USBROOT: waiting for the host` | Host never pushed. Run `push-root.py --wait --log-only` to test reading the console only. |
| `init` exits, `launchd.ios` is SIGKILLed, panic | `unentitled_ios_sim_launch=1` missing from boot-args; the helper scripts add it. |
| Phone appears hung | Hold **Power** for ~15 seconds. It reboots to Android; nothing was written. |
| Run ends after a few minutes | Expected. This is a RAM-only bring-up; `teguautoreset` returns to Android. |

More detail, including the UFS and GPU investigations, is in
[STATUS-komodo.md](STATUS-komodo.md).

---

## 10. Safety

- The only fastboot command used is `fastboot boot`. Do not run `flash`, `erase`,
  `format`, `set_active` or `fastboot -w` with these images.
- Never boot with `tegubattery=1`.
- Do not write the PMIC beyond the documented touch rail bits.
- Do not touch the GPU S2MPU at `0x1EE70000`; it belongs to EL2 (pKVM).
- Test on the physical phone only with the owner's explicit permission.
- Removing the cable during a run hangs the phone; hold Power for ~15 seconds to
  recover. Android and its data are unaffected.

If you ever want a clean state, simply reboot: the RAM is cleared, and the phone
boots Android normally.
