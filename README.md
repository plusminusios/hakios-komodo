# hakios-komodo

*English · [Русский](README.ru.md)*

A work-in-progress port of Apple's XNU / Darwin kernel and the iOS 16.5 userland
to the **Google Pixel 9 Pro XL** (codename **komodo**, board **zumapro**, SoC
**Google Tensor G4**).

The kernel is Apple's open source `xnu-8796.141.3`. The userland is an unmodified
iPhone X (D22AP) iOS 16.5 system image, streamed from a PC at boot. The project
continues the ios-tegu / ios-sweet / HakiOS line of Tensor ports and reuses the
`MACHINE_CONFIG=TEGU` machine slot, because komodo is the same SoC family as the
Pixel 9a ("tegu").

Everything is loaded into RAM with `fastboot boot`. **Nothing is flashed or
erased**, and the installed Android system is left untouched.

> **Status, December 2026.** The phone boots the iOS 16.5 userland all the way to
> **SpringBoard**, with a live 1344×2992 display at 60 Hz and working touch input,
> and runs for up to ~10 minutes per boot before returning to Android on its own.
> The two large pieces still missing are the **UFS driver** (the root filesystem
> must be streamed over USB from a PC on every boot) and the **Mali GPU driver**
> (the UI is rendered on the CPU). See [STATUS-komodo.md](STATUS-komodo.md) for
> the full technical report.

| Area | State |
| --- | --- |
| XNU build on Linux (no macOS) | works |
| Shim, ABL hand-off, 8 CPUs | works |
| iOS 16.5 userland, `launchd`, SpringBoard | works (over USB root) |
| Display 1344×2992 @ 60 Hz | works |
| Synaptics touch + side buttons | works |
| USB gadget, console, CDC-ECM network | works |
| UFS (persistent storage) | **not working** — link recovery is the main open problem |
| Mali-G715 GPU / Metal / GLES | **not working** — CSF firmware does not start |
| Wi-Fi, cellular, camera, audio, battery | no drivers yet |

## What works

- **macOS-free kernel build.** LLVM 18.1.8, theos cctools `ld64` and the macOS
  13.3 SDK build a complete `kernel.development.tegu` (Mach-O arm64 PIE) on Linux
  in about two minutes.
- **Boot chain.** An arm64 `Image` shim (header flags `0xa`, AVB footer required by
  the komodo ABL) drops from EL2 to EL1, installs the identity map, publishes the
  framebuffer console, loads the embedded `KOMOXNU` payload and enters XNU.
- **Symmetric multiprocessing.** All eight cores are started through PSCI
  (`cpus=8`); the scheduler, timers and IPIs run normally.
- **Display.** AppleCLCD drives the native 1344×2992 panel at 60 Hz. The
  framebuffer is taken from the live device tree / `boot_args`; the compositor
  completed more than 2000 swaps in a single run.
- **Touch.** The Synaptics S3908TG controller on Samsung USI SPI is brought up by
  `komodo_tcm.c` (firmware already resident, 128-byte reports), exposed as
  `/dev/hakios-touch`, and delivered through `TeguHID` to IOHIDEventService.
  Side buttons are handled by `komodo_keys.c`.
- **iOS userland.** `init`, `launchd` and `backboardd` run; SpringBoard creates and
  composites its scene; application processes are spawned on demand.
- **USB.** The phone re-enumerates as a vendor-class device (`1209:0002`) after
  `fastboot boot`, carries the kernel console back to the host on endpoint `0x81`,
  and exposes a CDC-ECM network interface.
- **Self-terminating runs.** `teguautoreset=N` reboots the phone back to Android
  through PSCI after N seconds, so an unattended run does not need a person.
  Observed run times are 6.5–10.5 minutes; earlier ~30-second resets were seen only
  with `cpus=1` and have not reproduced with `cpus=8`. The exact cause was never
  proven, so this is an observation, not a diagnosis.

## How the boot works

```text
ABL  --fastboot boot-->  shim (EL2 -> EL1, fb console, FDT)
                             |
                             +-- embedded KOMOXNU payload --> XNU
                                                             |
host --USB 1209:0002--> push-root.py --> /dev/md0 (system.apfs, root)
                                          /dev/md1 (root.apfs, embedded in the image)
```

The image layout is fixed by the userland: **`md0` is the root** (`system.apfs`,
~2.5 GB, streamed over USB) and **`md1`** is a small support image (`root.apfs`,
~6 MB, embedded in the boot image and mounted on `/redwood`). Booting without
`md1` stops in `stage0` with `cannot mount /dev/md1`.

## What is missing

### UFS

The storage controller is a Samsung Exynos UFS host (UFSHCI 3.0). The bootloader
leaves the UniPro link hibernating or in a fatal power state: `PA_PWRMode` reads
`0x11` but `DME_PEER_GET` fails (`res 0xa`) and `UPMCRS` is `5`
(`PWR_FATAL_ERROR`). The gs101 PHY hibernate-exit sequence from mainline Linux was
ported, but writes to the PHY PMA block (`0x13204000`) do not latch while reads
succeed. PHY power isolation lives in the TrustZone-owned PMU and is not writable
from EL1.

Until this is solved the system cannot mount its own storage, so the root is
streamed over USB on every boot and nothing persists. Full analysis and the list of
already-excluded hypotheses are in [STATUS-komodo.md](STATUS-komodo.md).

### GPU

The Mali-G715 (Valhall, CSF) is identified correctly (`GPU_ID 0xb8a21030`,
7 shader cores, firmware r51p0 embedded as `komodo_mali_fw.h`), and the power
domains are already on. The shim now opens the GPU S2MPU with the V9 sequence used
by the stock Pixel driver (`CONTEXT_CFG_VALID_VID`, `PROT_EN_PER_VID_SET`,
invalidation barrier), but the CSF MCU still does not answer; the remaining
suspects are the S2MPU mapping and the `PPCFW` EL3 call. Details and the run plan
are in [komodo/gpu-handoff/](komodo/gpu-handoff/).

### Everything else

Wi-Fi, cellular, camera, audio and battery reporting have no komodo driver yet.
The `komodo_audio.c` / `komodo_vibro.c` sources exist but are not part of the
verified boot path and should be treated as work in progress.

## Repository layout

Only source is tracked. Toolchains, kernel build output, APFS images, logs and
Android platform-tools are ignored and must be provided locally; see
[INSTALL.md](INSTALL.md).

| Path | Contents |
| --- | --- |
| `xnu-linux/run-build.sh`, `xnu-linux/linux/` | macOS-free XNU build (LLVM 18, ld64, SDK 13.3) |
| `xnu-linux/patches-src/`, `komodo/ci/*.patch` | patch series (tegu base + komodo `008x..`) |
| `komodo/shim/` | boot shim (EL2→EL1, embedded payload), `komodo-base.dtb` |
| `komodo/*.py` | `mkxnuboot`, `mkadt`, `mkpayload` |
| `komodo/ci/tegu_ufs.c` | current UFS driver (active work) |
| `komodo/gpu-handoff/` | Mali/S2MPU findings and the MCU run plan |
| `komodo/research/`, `HARDWARE-MAP-komodo.md` | komodo hardware reverse-engineering notes |
| `push-root.py` | streams the root image over USB and captures the console |
| `build-usbroot.sh`, `boot-usbroot.sh`, `ios.sh` | image build and boot helpers |
| `onerun.sh`, `nightrun.sh`, `nightwatch.sh` | unattended run wrappers |
| `analyze-run.py`, `test-logsink.py` | log/console diagnostics |
| `boot-ufs.sh`, `build-ufs.sh` | UFS test images |

## Building and running

### Fast path

For a full iOS boot you need a Pixel 9 Pro XL with an unlocked
bootloader, Linux x86_64, Android `adb`/`fastboot`, and the two locally supplied
APFS images (`userland/system.apfs` and `userland/root.apfs`). Those images are
not included or redistributed. With them in place, the end-to-end launcher is:

```bash
git clone https://github.com/plusminusios/hakios-komodo.git
cd hakios-komodo
./xnu-linux/run-build.sh                 # first build downloads its toolchain
sudo install -Dm644 99-hakios-usbroot.rules /etc/udev/rules.d/99-hakios-usbroot.rules
sudo udevadm control --reload-rules
sudo udevadm trigger
sudo ./net-setup.sh                      # optional; needed for iOS networking
./ios.sh 60                              # fastboot boot only; keeps USB connected
```

Before running `ios.sh`, place the two APFS files in `userland/` and put Android
Platform-Tools in `platform-tools/`; the images are not generated by this
repository. Their preparation and all host prerequisites are covered in
**[INSTALL.md](INSTALL.md)**. The optional offline shim test is
`./komodo/shim/test.sh` (requires the AArch64 cross compiler and `xxd`).

## Safety

This port is developed on a phone that is also someone's daily device, so the
rules are strict:

- only `fastboot boot` — never `flash`, `erase`, `format` or `set_active`;
- never boot with `tegubattery=1`;
- do not write to the PMIC (the single exception in the touch path is the two
  rail-enable bits documented in `touch-drv.sh`);
- do not touch the GPU S2MPU at `0x1EE70000` — it is owned by EL2 (pKVM), and the
  read at `+4` raises a synchronous external abort;
- run on the physical phone only with the owner's explicit permission;
- to leave a hung session, hold Power for ~15 seconds; the phone returns to Android.

## Contributing

The highest-value problems right now:

1. **UFS link recovery.** Explain why PMA writes (`0x13204000`) do not latch, or
   implement a full cold bring-up (HCE reset, gs101 PMA `CFG_PRE_INIT`,
   `DME_LINKSTARTUP`, power-mode change) instead of resuming the bootloader's
   hibernation.
2. **Mali CSF start.** Get the MCU to answer under the V9 S2MPU mapping, then port
   the panthor buffer/VM/queue model. `komodo/gpu-handoff/MALI-RUNPLAN.md` lists
   the exact images and the order to try.
3. **Power/thermal and audio.** The drivers exist but are unverified; bring them
   into the normal boot path with evidence from a run log.

Access to a Tensor UFS PHY reference, the downstream Google `ufs-exynos` /
`ufs-cal-if` sources for zumapro, or the Pixel Mali `pixel_gpu_power.c` behaviour
around `PPCFW` would help considerably.

## Credits and license

XNU is licensed under APSL 2.0 (Apple). The macOS-free build harness is based on
ios-sweet-linux (APSL 2.0). The iOS userland pipeline comes from the HakiOS /
HeliumStudio `hackios-xnu-kernel` project and the ios-tegu port; those components
keep their own licenses and are not redistributed here. Patches, scripts and
drivers in this repository are provided for research purposes.
