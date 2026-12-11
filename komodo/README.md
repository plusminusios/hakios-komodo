# HackiOS / XNU порт на Pixel 9 Pro XL (komodo)

Цель: загрузить Apple Darwin/XNU + userland iOS 16 (iPhone X) на Pixel 9 Pro XL
(`komodo` / board `zumapro` / SoC **Google Tensor G4**).

## База и почему именно она
Оригинальный **oosexgang/hakios** рассчитан на Qualcomm (UEFI Mu-Silicium +
Adreno Metal) — на Tensor (Exynos-наследие) не ложится. Реальная линия портов
XNU на Tensor:

```
dipa-studio/ios-sweet      (SM7150, база)
   └─ PixeliOS / ios-bluejay  (Pixel 6a, Tensor G1) — РАБОТАЕТ: iOS16 lockscreen+touch
   └─ hackios-shiba-lab       (Pixel 8,  Tensor G3)
   └─ LeR33/ios-tegu          (Pixel 9a, Tensor G4 / zumapro) — ТОТ ЖЕ SoC, что komodo
```

**komodo (Pixel 9 Pro XL) и tegu (Pixel 9a) — один и тот же SoC (zumapro).**
Поэтому порт под komodo — это адаптация ios-tegu на уровне устройства, а не порт
с нуля.

**Текущее состояние (декабрь 2026):** iOS 16.5 загружается до SpringBoard поверх
корня, приходящего по USB; работают экран 1344×2992 @ 60 Гц, тач Synaptics,
8 ядер и USB-консоль. Заезд держится до ~10 минут и сам возвращает телефон в
Android. Открыты UFS (постоянная память) и Mali GPU. Подробности — в
[`../STATUS-komodo.md`](../STATUS-komodo.md), установка — в
[`../INSTALL.ru.md`](../INSTALL.ru.md).

## Карта железа komodo — ПРОВЕРЕНО на живом устройстве (2026-11-01)

| Блок | Значение | Источник | tegu |
|---|---|---|---|
| root compatible | `google,zuma` / `google,zumapro` | DTB / live | = |
| DRAM base | `0x80000000` | /memory | = |
| RAM всего | **16 GiB** (15925484 kB) | /proc/meminfo | 8 GiB |
| GICD / GICR | `0x10400000`(0x10000) / `0x10440000`(0x200000) | /proc/iomem | = |
| UFS | `samsung,exynos-ufs@13200000` (reg 0x200) | /proc/iomem | = |
| USB dwc3 | `0x11210000` | /proc/iomem | = |
| Console UART | `samsung,exynos-uart@10870000` (не выведен наружу) | DTB/cmdline | = |
| arch timer | **24.576 MHz**, vtimer PPI14→INTID 30 | DTB | = |
| ramoops | `0xfd3ff000` (console 2M + pmsg 2M) | DTB | = |
| CPUs | 8 online (DT 9 узлов 0x0..0x800); 4×A520 + 3×A720 + 1×X4 | DTB | 8 |
| **Панель (native)** | **1344 × 2992**, ~487 dpi, stride 5376 | dumpsys | 1080×2406 |
| Панель (тек. режим) | 1008 × 2244 (даунскейл 0.75×) | dumpsys | — |
| Bootloader fb | `/reserved-memory/vframe` = shared-dma-pool (CMA 512M) → **runtime-адрес** | device-tree | runtime |
| DECON/DPU | `0x19470000` (sysmmu 0x19840000, s2mpu 0x19870000) | iomem | = |

Вывод сверки: под komodo из всего набора отличаются только **панель (1344×2992),
stride, объём RAM, display dpi**. GIC/UFS/timer/USB/ramoops/UART/PSCI совпадают с
tegu байт-в-байт → переносится напрямую.

## Что сделано здесь (офлайн, проверяемо)

- **`mkadt_komodo.py`** — самодостаточный генератор Apple Device Tree (ADT) под
  komodo. Свой сериализатор ADT (без внешнего кода). Вшиты все проверенные
  значения komodo + панель 1344×2992 + identity iPhone10,3/D22AP (userland iOS
  как в ios-sweet). Прогон:
  ```
  python3 -I mkadt_komodo.py komodo.adt --dump   # komodo
  python3 -I mkadt_komodo.py qemu.adt --qemu      # для QEMU-smoke
  python3 -I mkadt_komodo.py high.adt --highmem   # верхний банк DDR
  ```
  Офлайн-проверено: ADT=9916 байт, round-trip (сериализация→парсинг) совпадает;
  fbcon 0x540×0xbb0=1344×2992, GIC/UFS/timebase/8×CPU верны.
- **`komodo.adt`** — сгенерированный бинарь ADT (текущая версия).
- **`research/`** — сюда положить `d22ap.adt` (реальное DeviceTree iPhone X
  16.7.16 из IPSW) чтобы заполнить узел `/product` для MobileGestalt.

Наработки из `../phase3/` (fdt.c — проверен офлайн на komodo DTB, gic/timer/psci/
smp/vectors) переиспользуются как платформенный слой shim.

## Дорожная карта (milestones ios-tegu, адаптировано)

- [x] M0  Карта железа komodo (проверена на устройстве)
- [x] M1a ADT-генератор под komodo (офлайн-проверен)
- [x] M1b Собрать XNU xnu-8796 + 81 патч, адаптированных под komodo
       (сборка на Linux без macOS, `../xnu-linux/run-build.sh`)
- [x] M2  shim грузится на komodo через `fastboot boot`, framebuffer-консоль
- [x] M3  XNU до userspace: PSCI + GICv3 + timer, 8 ядер
- [x] M4  framebuffer 1344×2992 @ 60 Гц стабилен
- [x] M5a iOS 16.5 userland + SpringBoard поверх корня по USB (RAM-only)
- [ ] M5b UFS + собственный корень (постоянная установка) — **главный блокер**
- [x] M6a тач S3908TG + кнопки + SpringBoard
- [ ] M6b Mali-G715 / Metal / GLES — GPU не стартует (S2MPU/PPCFW)

## Ограничения (честно)
- Нет отладочного кабеля (SuzyQ/SBU) — у пользователя обычный USB-C. Канал
  обратной связи — USB-консоль (`push-root.py`) и framebuffer; UART наружу не
  выведен (console=ttynull).
- Пока не работает UFS: корень iOS приходит с ПК по USB, постоянной установки и
  сохранения данных между перезагрузками нет. Запись root-образа в userdata
  (когда UFS заработает) сотрёт Android — только с явного согласия.
- GPU/Mali не поднят: интерфейс рисуется на CPU, Metal/GLES недоступны.
- Сборка XNU теперь воспроизводится на Linux без macOS (`../xnu-linux/run-build.sh`),
  macOS/CI больше не нужны.
