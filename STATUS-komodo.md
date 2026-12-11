# HackiOS / Darwin XNU → Pixel 9 Pro XL (komodo) — статус порта

Порт ядра **Apple XNU/Darwin (iOS 16.5, xnu-8796.141.3)** и пользовательского
окружения iOS 16.5 на физический **Pixel 9 Pro XL** (codename **komodo**, плата
**zumapro**, SoC **Google Tensor G4**).

База — линия ios-tegu / ios-sweet / HakiOS; переиспользуется слот
`MACHINE_CONFIG=TEGU`, потому что komodo и Pixel 9a («tegu») — один и тот же SoC.
Все проверки выполняются **только в оперативной памяти** через `fastboot boot`:
**ничего не прошивается и не стирается**, штатный Android остаётся на месте.

Инструкция по сборке и запуску — [INSTALL.ru.md](INSTALL.ru.md) (English:
[INSTALL.md](INSTALL.md)).

---

## Кратко, декабрь 2026

Система загружается не до «PID 1», а до **SpringBoard**: работает композитор,
экран живой, тач живой, приложения запускаются по запросу. Один заезд держится
**до ~10 минут** и сам возвращает телефон в Android. Это всё ещё RAM-only: корень
приходит с ПК по USB, а не с внутренней памяти.

| Область | Состояние |
|---|---|
| Сборка XNU на Linux без macOS | ✅ работает |
| Shim, передача из ABL, 8 ядер (PSCI) | ✅ работает |
| Дисплей 1344×2992 @ 60 Гц | ✅ работает |
| Тач Synaptics S3908TG + боковые кнопки | ✅ работает |
| USB-гаджет, консоль, CDC-ECM сеть | ✅ работает |
| `init`, `launchd`, `backboardd`, SpringBoard | ✅ работает (корень по USB) |
| UFS (постоянная память) | ⛔ не работает — главный блокер |
| Mali-G715 / Metal / GLES | ⛔ не работает — CSF MCU не стартует |
| Wi-Fi, сотовая связь, камера, аудио, батарея | ⛔ драйверов нет |

---

## ✅ Что работает (проверено на железе)

### Сборка

XNU собирается на Linux без macOS: LLVM 18.1.8, theos cctools (`ld64`), macOS SDK
13.3. Полное ядро `kernel.development.tegu` (Mach-O arm64 PIE) собирается примерно
за две минуты. Тулчейн скачивается `xnu-linux/run-build.sh`, сборка идемпотентна,
логи по шагам лежат в `xnu-linux/logs/`.

### Загрузка

arm64 `Image`-шим (флаги заголовка `0xa`, AVB-footer, которого требует ABL komodo)
спускается с EL2 на EL1, строит identity-map, поднимает framebuffer-консоль,
разбирает живой FDT, грузит вшитый payload `KOMOXNU` и входит в XNU. Payload
вшит в образ, поэтому не зависит от того, как ABL разложил ramdisk.

### SMP и время

`cpus=8` — все восемь ядер (4×A520, 3×A720, 1×X4) поднимаются через PSCI
`CPU_ON`. Тики планировщика идут ровно, консоль продолжает работать на всех
ядрах. RTC-драйвера нет, поэтому `epoch=` передаётся в boot-args; без него вся
система живёт в 1970 году и проверка сертификатов ломается с первой секунды.

### Дисплей

AppleCLCD: панель **1344×2992**, stride 5376, базовый адрес из `boot_args` / DPU,
60 Гц. Кадры пишет отдельный поток; в заезде
`logs-phone/night-user-1115-2157.txt` счётчик дошёл до **2000 swaps**, среднее
время кадра ~1.8 мс, худшее ~5.4 мс. Для iOS поверхность объявляется как
1125×2436 (iPhone X), картинка 1382×2992 обрезается по 19 колонок с каждой
стороны. Ускорения нет: кадры рисует CPU.

### Тач и кнопки

`komodo_tcm.c` поднимает **Synaptics S3908TG** на Samsung USI SPI:

- проверяется версия и режим, читается part `S3908GA1B0-15.0`;
- прошивка контроллера уже на месте (host-download не нужен);
- включаются 128-байтные отчёты;
- сэмплы уходят в `/dev/hakios-touch` (major 19, очередь 512), оттуда — в
  `TeguHID` и `IOHIDEventService`.

`komodo_keys.c` обрабатывает боковые кнопки (в логах видны `power up/down`).
Единственная запись в PMIC во всём проекте — включение двух рельсов тача
(S2MPG14 LDO25M и LDO4M) через ACPM, бит 7 регистров `0x2E`/`0x43`.

### USB, консоль и сеть

После `fastboot boot` телефон перечисляется как vendor-class устройство
**1209:0002**. `push-root.py` (стандартная библиотека Python + `libusb` через
`ctypes`) заливает образ в `md0` и одновременно читает консоль ядра с endpoint
`0x81`; фотографировать экран больше не нужно. Там же поднимается CDC-ECM:
на хосте TAP `hak0` `192.168.7.1/24` с NAT (`net-setup.sh`).

### Пользовательское окружение

`init` проходит свои проверки, `launchd` запускает демоны, `backboardd` создаёт
поверхности, **SpringBoard** композитит сцену, по запросу стартуют приложения.
В логе заезда видны `SpringBoard create ...`, `TEGU FB: 2000 swaps`, запуск
`Preferences`, `Sileo` и других процессов.

### Длительность заезда

Наблюдённые времена: `up 397.037 s` (`night-user-1115-2157.txt`),
`up 629.811 s` (`night-user-1115-0004.txt`). Завершает заезд `teguautoreset=N`:
ядро через PSCI делает `SYSTEM_RESET`, и телефон возвращается в Android.

Ранее, при `cpus=1`, наблюдались сбросы примерно через 30 секунд. С `cpus=8`
(заезды с 15.11) они не воспроизводятся. **Причина не доказана** — это
наблюдение, а не диагноз; не стоит ссылаться на «известный 30-секундный баг».

---

## Как устроена загрузка

```text
ABL --fastboot boot--> shim (EL2→EL1, framebuffer, FDT)
                          └─ KOMOXNU payload → XNU
                                                │
хост --USB 1209:0002--> push-root.py --> /dev/md0 (system.apfs, корень)
                                         /dev/md1 (root.apfs, вшит в образ)
```

Раскладка жёсткая, её задаёт userland:

- **`md0`** — `system.apfs` (~2.5 ГБ), настоящий корень; приходит по USB;
- **`md1`** — `root.apfs` (~6 МБ), монтируется на `/redwood`; вшивается в
  загрузочный образ.

Без `md1` `stage0` печатает `cannot mount /dev/md1` и останавливает машину. Без
`md0` (без заливки) система ждёт хост в `TEGU USBROOT: waiting for the host`.

Основные boot-args (их собирает `build-usbroot.sh`):

```text
debug=0xc serial=3 cpus=8 keepsyms=1 -enable_kprintf_spam -noprogress
wdt=-1 panicreset=30 rd=md0 usbroot=1 usbrootmb=2600 epoch=<now>
unentitled_ios_sim_launch=1 island=0 tegufb_hz=60 teguautoreset=<sec>
touchdrv=1 touchpmic=2
```

`rd=md0 usbroot=1` (а не `rd=usbroot0`) выбран намеренно: userland читает
`kern.bootargs` и по `md<N>` выбирает двухстадийную схему загрузки без fsck,
mount-phase-1 и keybag. `unentitled_ios_sim_launch=1` обязателен, иначе `init`
не может запустить `launchd.ios` и паникует с `CS_KILLED`.

---

## ⛔ Блокер №1: UFS (внутренняя память)

Хост — **Samsung Exynos UFS (UFSHCI 3.0)**. При передаче управления ABL
оставляет UniPro-линк в hibernate / фатальном состоянии питания:

- на handoff: `HCS` DP=1 (устройство на месте), `PA_PWRMode = 0x11` (HS, 2 линии),
  но `DME_PEER_GET` к устройству даёт `res 0xa`;
- `UPMCRS = 5` (`PWR_FATAL_ERROR`), transfer-реквесты не завершаются (`OCS 0xf`).

**Уже исключено (проверено):** DMA/S2MPU-фенсинг, MCQ, auto-hibernate (`AHIT=0`),
ACG/клоки (`CLKSTOP=0`), `UTRLLCLR`, FMP (`UFSPR_SECURE` — secure world),
CMU-клок, голый `DME_HIBER_EXIT` (даёт `UPMCRS=5`).

**Портирована** вендорная последовательность выхода из H8 из mainline Linux
(`ufs-exynos.c` + `phy-gs101-ufs.c`): `phy_notify_state(HIBERN8_EXIT)` =
PMA-записи `tensor_gs101_pre_h8_exit` + CDR-lock перед UIC-командой. **Не
помогло**, и обнаружено главное: **записи в PMA не применяются** — чтение идёт,
запись не остаётся.

Адрес PMA: mainline gs101 `phy@14704000` = `hci+0x4000`; для komodo
(`hci 0x13200000`) это **`0x13204000`**, а не `0x13208000`. Регистры адресуются
`(index << 2)`, TRSV повторяется каждые `0x200` index на линию.

### UFS-регистры komodo (из DT + Linux)

```text
ufs@13200000:  hci 0x13200000/0x200 | vs_hci 0x13201100/0x2000
               unipro 0x13280000/0x8000 | ufsp 0x132a0000/0xa014
               phy-pma 0x13204000/0x4000 (real 0x3000)  (+0x13208000/0x804)
sysreg_ufs 0x13020000 (iocc off 0x710, mask 3 val 3)
PMU (gs101) 0x15460000 ; ufs-phy-iso off 0x3ec0 bit0 (secure)
CAP 0x1383ff1f (32 UTR, 64-bit, auto-H8, crypto) ; VER 0x300 ; HCMID 0x106
```

### Открытый вопрос

Почему записи в PMA (`0x13204000`) не стикаются?

- APB-клок PHY включён (чтения идут). Изоляция PHY в PMU (`0x15463EC0`, bit0)
  из EL1 недоступна — прямой доступ даёт SError (TrustZone); ABL её уже снял.
- Гипотезы: нужен PHY-ref-clock / спец-enable для латча записей; либо путь через
  secure monitor (SMC); либо правильный путь — **полный HCE-reset + холодная
  калибровка PMA (gs101 `CFG_PRE_INIT`, ~60 записей) + `DME_LINKSTARTUP` + смена
  power-mode**, а не выход из H8.

Пока это не решено, корень каждый раз приходит по USB, и ничего не сохраняется
между перезагрузками.

---

## ⛔ Блокер №2: GPU (Mali-G715, CSF)

GPU определён правильно: **Mali-G715** (Valhall, arch 11), 7 шейдерных ядер,
`GPU_ID 0xb8a21030`, прошивка CSF r51p0 лежит в `komodo_mali_fw.h`. Домены
питания `pd-g3d` и `pd-embedded_g3d` уже включены (`CONFIG=1 STATUS=1`).

Шим открывает S2MPU GPU по **V9-последовательности** стокового драйвера Pixel
(`CONTEXT_CFG_VALID_VID`, `PROT_EN_PER_VID_SET`, барьер инвалидации). В логе:

```text
S2MPU g3d (V9 sequence): VERSION 90000000 NUM_CONTEXT 8 CTX_CFG fedcba98
                         PROT_EN 00000000 MPT[0,0] 00000006  -> RW entry landed
```

RW-запись в MPT легла, но `PROT_EN` остался нулём, и **MCU не отвечает**. Дальше
ядро читает `MMU RAWSTAT 0x00010000` и `FAULTSTATUS 0`. Главные подозреваемые:
S2MPU-маппинг и вызов `PPCFW_RESTORE` через EL3 (в логе
`PROTECTION_SET ret ffffffff`, `PPCFW_RESTORE ret ffffffff` — вызов не прошёл).
План следующих заездов и точный порядок образов —
[`komodo/gpu-handoff/MALI-RUNPLAN.md`](komodo/gpu-handoff/MALI-RUNPLAN.md).

Пока GPU не поднят, интерфейс рисуется программно; Metal/GLES приложениям
недоступны.

### Что ещё не проверено

- `komodo_audio.c`, `komodo_vibro.c` — исходники есть, но в проверенном пути
  загрузки они не участвуют; считать их work in progress.
- Wi-Fi (Broadcom), сотовая связь, камера, отчёт о батарее — драйверов нет.
- Запись в UFS и постоянная установка — невозможны до решения блокера №1.

---

## Репозиторий и инструменты

| Путь | Назначение |
|---|---|
| `xnu-linux/run-build.sh` | сборка XNU на Linux без macOS |
| `komodo/shim/` | шим, framebuffer-консоль, FDT, payload loader |
| `komodo/komodo.adt`, `mkadt_komodo.py` | Apple Device Tree под komodo |
| `komodo/ci/*.patch` | серия komodo поверх tegu |
| `komodo/gpu-handoff/` | отчёт и план по Mali/S2MPU |
| `push-root.py` | заливка `md0` по USB + приём консоли |
| `build-usbroot.sh` / `boot-usbroot.sh` | сборка и запуск RAM-образа |
| `ios.sh` | «человеческий» запуск iOS на N минут |
| `onerun.sh` / `nightrun.sh` / `nightwatch.sh` | автоматические заезды |
| `analyze-run.py`, `test-logsink.py` | разбор лога и проверка приёмника |
| `touch-drv.sh`, `probe-touch.sh` | диагностика тача |
| `net-setup.sh`, `99-hakios-usbroot.rules` | сеть и права USB |

Скрипты определяют корень репозитория по своему расположению; образы APFS
ожидаются в `userland/` (переопределяется `HAKIOS_USERLAND`). Подробности —
в [INSTALL.ru.md](INSTALL.ru.md).

---

## Безопасность

- Только `fastboot boot`. Никаких `flash`, `erase`, `format`, `set_active`.
- Никогда не загружаться с `tegubattery=1`.
- Не писать в PMIC, кроме двух документированных битов питания тача.
- Не трогать S2MPU GPU по `0x1EE70000` — им владеет EL2 (pKVM); чтение `+4`
  даёт синхронный external abort.
- Заезды на живом телефоне — только с явного разрешения владельца.
- Если телефон завис — удерживать питание ~15 секунд; он вернётся в Android,
  ничего не будет потеряно.

---

## Что нужно от контрибьюторов

1. **UFS.** Понять, почему PMA (`0x13204000`) не принимает записи — клок/enable
   PHY или secure-путь через SMC. Либо реализовать полный холодный bring-up
   (HCE reset + gs101 `CFG_PRE_INIT` + `LINKSTARTUP` + pwr-mode).
2. **Mali CSF.** Довести V9-настройку S2MPU и `PPCFW` до ответа MCU, затем
   перенести модель panthor (BO, VM_BIND, группы/очереди CSF, tiler heap,
   прерывания).
3. **Аудио/питание.** Ввести существующие драйверы в обычный путь загрузки и
   подтвердить логом.
4. Идеально — доступ к референсу Tensor UFS PHY или downstream-исходникам Google
   `ufs-exynos` / `ufs-cal-if` для zumapro, а также к поведению
   `pixel_gpu_power.c` вокруг `PPCFW`.

---

## Лицензия

XNU распространяется под APSL 2.0 (Apple). Обвязка сборки без macOS основана на
ios-sweet-linux (APSL 2.0). Пользовательские образы iOS и пайплайн их сборки
принадлежат проекту HakiOS / HeliumStudio и здесь не распространяются. Патчи,
скрипты и драйверы этого репозитория предоставляются в исследовательских целях.
