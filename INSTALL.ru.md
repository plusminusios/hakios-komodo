# Установка и первый запуск

*[English](INSTALL.md) · Русский*

Эта инструкция запускает `hakios-komodo` на Pixel 9 Pro XL, **ничего не прошивая**.
Каждый образ загружается в оперативную память через `fastboot boot`; обычная
перезагрузка возвращает телефон в уже установленный Android.

Есть два уровня:

| Уровень | Что получится | Что нужно |
| --- | --- | --- |
| **1. Ядро и диагностика** | XNU грузится, framebuffer-консоль, USB-консоль, проверки CPU/дисплея/тача | этот репозиторий + Android platform-tools |
| **2. Полное окружение iOS** | `init`, `launchd`, `backboardd`, SpringBoard, тач | дополнительно образы APFS iOS 16.5 (здесь не распространяются) |

Перед первым запуском прочитайте [раздел о безопасности](#10-безопасность).

---

## 1. Требования

### Телефон

- Google Pixel 9 Pro XL (`komodo`).
- Разблокированный загрузчик. Разблокировка стирает телефон — делайте это до
  того, как на нём появятся важные данные, и по официальной процедуре Google.
- USB-C **data**-кабель. Кабель «только для зарядки» — самая частая причина
  неудачного первого запуска.
- Android установлен и загружается. Этот порт его не удаляет.

### Компьютер

- Linux x86_64 (сборка проверена на Arch; подойдёт любой современный дистрибутив).
- Не менее 40 ГБ свободного места для чистой сборки ядра, 8 ГБ RAM и желательно
  4+ ядра. Для необязательных образов iOS потребуется дополнительное место.
- Для сборки ядра: `bash`, `git`, `curl`, `xz`, `tar`, `make`, `gcc`, `clang`,
  `clang++`, `flex`, `bison`, `m4`, `perl`, `python3`, `autoconf` и `automake`.
  Скрипт также использует `file` и стандартные утилиты для архивов/ELF.
- Для передачи по USB нужна runtime-библиотека `libusb-1.0`. Для необязательной
  офлайн-проверки шима нужны `aarch64-linux-gnu-gcc`, binutils и `xxd`.
- Android platform-tools (`adb`, `fastboot`). Положите их в `platform-tools/` в
  корне репозитория или добавьте `adb`/`fastboot` в `PATH` и поправьте скрипты.
- Для уровня 2: ещё место под распакованный IPSW iOS 16.5 и сборку userland
  (ещё ~30–50 ГБ).

При первой сборке скачиваются LLVM 18.1.8, cctools из theos и macOS SDK 13.3
(~1.5 ГБ).

Для Arch типичный набор пакетов:

```bash
sudo pacman -S --needed base-devel git curl xz tar clang flex bison m4 perl \
  python autoconf automake libusb android-tools
# Необязательная офлайн-проверка шима:
sudo pacman -S --needed aarch64-linux-gnu-gcc xxd
```

Для Debian/Ubuntu установите эквивалентные пакеты и Android Platform-Tools из
репозитория дистрибутива либо с официальной страницы Google. Cross-compiler
обычно называется `gcc-aarch64-linux-gnu`, а `xxd` может входить в `xxd` или
`vim-common`. Названия зависят от выпуска дистрибутива.

---

## 2. Исходники и раскладка

```bash
git clone https://github.com/plusminusios/hakios-komodo.git
cd hakios-komodo
```

Скрипты ожидают такую раскладку:

```text
hakios-komodo/
├── platform-tools/        adb, fastboot              (не отслеживается)
├── userland/              system.apfs, root.apfs, root-komodo.apfs   (не отслеживается)
├── xnu-linux/out/         kernel.development.tegu и RAM-образы        (не отслеживается)
├── logs-phone/            логи консоли                                (не отслеживается)
└── ...                    исходники и скрипты
```

Скачайте Android Platform-Tools с официальной страницы Google
<https://developer.android.com/tools/releases/platform-tools> и распакуйте
`adb` и `fastboot` в `platform-tools/`. Также можно поставить пакет
`adb`/`fastboot` из дистрибутива и создать симлинки, как показано ниже.

Создайте каталоги для запуска и до полной загрузки iOS положите туда два
локально подготовленных образа APFS:

```bash
mkdir -p platform-tools userland logs-phone ipa-serve
# Скопируйте adb и fastboot в platform-tools/ или сделайте симлинки из PATH.
# Скопируйте легально подготовленные system.apfs и root.apfs в userland/.
test -s userland/system.apfs && test -s userland/root.apfs
```

Для smoke-теста ядра образы APFS не нужны. Полная загрузка iOS без них не
возможна: сам репозиторий не собирает их из IPSW; подготовка легально полученного
userland описана ниже и использует отдельный пайплайн HakiOS/HeliumStudio.

Если что-то лежит в другом месте, есть переменные окружения:

| Переменная | По умолчанию | Смысл |
| --- | --- | --- |
| `HAKIOS_ROOT` | каталог скрипта | корень репозитория |
| `HAKIOS_USERLAND` | `$HAKIOS_ROOT/userland` | каталог с образами APFS |
| `RAMDISK` | `$HAKIOS_USERLAND/root.apfs` | образ, вшиваемый как `md1` (`none` — не вшивать) |
| `CPUS` | `1` в `build-usbroot.sh`, `8` в `nightrun.sh` | сколько ядер запускает XNU |
| `EPOCH` | текущее время | время, записываемое в `boot_args` |
| `PANICRESET` | `600` | сколько секунд паника висит на экране до PSCI-сброса |

`adb` и `fastboot` ожидаются в `platform-tools/` в корне репозитория. Если они
уже есть в `PATH`, создайте симлинки:

```bash
mkdir -p platform-tools
ln -s "$(command -v adb)" platform-tools/adb
ln -s "$(command -v fastboot)" platform-tools/fastboot
```

Проверьте checkout и синтаксис скриптов до сборки:

```bash
git status --short
for f in ./*.sh komodo/*.sh komodo/tools/*.sh xnu-linux/*.sh xnu-linux/linux/*.sh; do
  [ -f "$f" ] || continue
  bash -n "$f" || exit
done
./komodo/shim/test.sh
```

Тест шима необязательный; ему нужны AArch64 cross-compiler, соответствующие
binutils и `xxd`. Если эти необязательные инструменты не установлены, пропустите
последнюю строку.

---

## 3. Сборка ядра

```bash
./xnu-linux/run-build.sh
```

Скрипт идемпотентен, каждый шаг пишет лог в `xnu-linux/logs/`:

1. тулчейн (LLVM 18, `ld64`, macOS SDK),
2. XNU `xnu-8796.141.3` + stage-скрипты tegu + 81 патч tegu + патчи komodo
   `008x..`,
3. host-инструменты и заголовки,
4. линковка ядра,
5. упаковка.

Результат:

```text
xnu-linux/out/kernel.development.tegu
```

Перелинковать только после правки драйвера:

```bash
./xnu-linux/run-build.sh --from 6
```

Если шаг упал, читайте лог, указанный в сообщении об ошибке: сборка не
подменяет результат заранее собранным ядром.

---

## 4. Сборка RAM-образа

Загрузочный образ — это шим со вшитым payload ядра. В него же можно вшить
маленький образ `md1`.

### Уровень 1 — диагностика, образы iOS не нужны

```bash
RAMDISK=none ./build-usbroot.sh 64 xnu-diag
```

Получится `xnu-linux/out/xnu-diag-stocklike.img`. `RAMDISK=none` означает «без
`md1`», что правильно для проб; для полной iOS он нужен (см. ниже).

### Уровень 2 — образ с iOS

Сначала положите образы в `userland/`:

```text
userland/system.apfs        ~2.5 ГБ   корневая ФС, уходит по USB как md0
userland/root.apfs          ~6 МБ     вспомогательный образ, вшивается как md1
userland/root-komodo.apfs   ~30 МБ    перепакованный root для автоскриптов
```

Затем:

```bash
./build-usbroot.sh 2600 xnu-usbroot-ios
```

- `2600` — буфер RAM под входящий `md0`, в МиБ.
- `RAMDISK` по умолчанию указывает на `userland/root.apfs`; отсутствие файла
  обнаруживается сразу, до перезагрузки телефона.
- Дополнительные boot-args передаются третьим аргументом.

Тот же образ автоматически пересобирают `boot-usbroot.sh`, `touch-drv.sh` и
`nightrun.sh`, поэтому вручную `build-usbroot.sh` обычно не нужен.

### Об образах APFS

Их **нет** в репозитории и их нельзя здесь распространять. Они получаются из
легально приобретённого IPSW iOS 16.5 (`20F66`) пайплайном HakiOS / HeliumStudio
([`HeliumStudio-Dev/hackios-xnu-kernel`](https://github.com/HeliumStudio-Dev/hackios-xnu-kernel))
и затем адаптируются под komodo. Изменения порта в корневом дереве лежат в
`komodo/tools/`; `repack-root.sh` описывает перепаковку и ожидает:

- `work/rootgl/redwood` — распакованное дерево userland,
- предыдущий `userland/root-komodo.apfs` — источник UUID томов,
- `hackios-xnu-kernel/tools/apfs/mkapfs.py` — запись APFS.

Укажите путь к чекауту HeliumStudio:

```bash
HAKIOS_XNU_KERNEL=/path/to/hackios-xnu-kernel ./komodo/tools/repack-root.sh
```

Если нужен только запуск порта, используйте образы, подготовленные автором
порта. Не прошивайте их: они заливаются в RAM.

---

## 5. Права USB на хосте

После `fastboot boot` телефон перечисляется как vendor-class USB-устройство с
VID:PID `1209:0002`. `push-root.py` захватывает интерфейс 0 через libusb. Без
udev-правила это падает с `claim interface 0: Access denied` — уже после того,
как телефон ушёл из Android, что стоит целой перезагрузки.

Установите правило один раз:

```bash
sudo cp 99-hakios-usbroot.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
sudo udevadm trigger
```

Альтернатива — запускать `push-root.py` через `sudo`, но правило лучше.

Python-пакеты не нужны: `push-root.py` использует стандартную библиотеку и
загружает `libusb-1.0` через `ctypes`. Поставьте пакет `libusb` из дистрибутива,
если его нет.

---

## 6. Сеть телефона (необязательно, нужна для iOS)

iOS ожидает сеть. Ядро поднимает CDC-ECM поверх того же USB-кабеля; на хосте это
TAP-устройство `hak0` с адресом `192.168.7.1/24` и NAT.

```bash
sudo ./net-setup.sh
ip addr show hak0
```

Телефон должен получить адрес из `192.168.7.0/24`. Для диагностики ядра это не
обязательно.

`ios.sh` ещё и раздаёт IPA для TrollStore из `ipa-serve/` по адресу
`http://192.168.7.1:8080/`.

---

## 7. Запуск

### Войти в fastboot

```bash
./platform-tools/adb devices
./platform-tools/adb reboot bootloader
./platform-tools/fastboot devices
```

Либо выключите телефон и зажмите **Питание + Громкость-вниз**.

### Уровень 1 — ядро / проверка канала

```bash
./boot-usbroot.sh small
```

Соберёт 64-МиБ RAM-образ, загрузит его, дождётся `1209:0002`, зальёт 32 МиБ
случайных данных и сохранит консоль ядра в `logs-phone/usbroot-small-*.txt`. Это
проверяет весь USB-путь без образов APFS.

На экране телефона должны появиться баннер шима, затем
`TEGU USBROOT: waiting for the host`, затем вывод консоли.

### Уровень 2 — полная iOS

```bash
./boot-usbroot.sh ios
```

Вшивает `userland/root.apfs` как `md1`, загружается, заливает
`userland/system.apfs` как `md0` и продолжает читать консоль до Ctrl-C. Полная
загрузка до SpringBoard занимает несколько минут (большая часть — заливка
2.5 ГБ).

### Автоматический заезд iOS

```bash
./ios.sh 60
```

`ios.sh` — пользовательская обёртка: поднимает IPA-сервер, ждёт телефон (в
Android или fastboot), собирает образ с тачем, загружает его, заливает корень и
даёт `teguautoreset` вернуть телефон в Android ближе к концу заданного времени.
Нужны `userland/system.apfs`, `userland/root.apfs` и настроенные права USB.
Скрипт использует только `fastboot boot`, ничего не прошивает и не стирает.
Кабель должен быть подключён всю сессию.

`nightrun.sh` и `nightwatch.sh` — низкоуровневые обёртки для длинных
исследовательских заездов.

### Консоль

Консоль ядра приходит по USB в `logs-phone/*.txt`; фотографировать экран не
нужно. Последний заезд разбирает `analyze-run.py`:

```bash
python3 -I analyze-run.py
python3 -I analyze-run.py logs-phone/night-user-1115-2157.txt
```

`test-logsink.py` проверяет приёмник консоли на поддельной шине USB и телефон не
требует:

```bash
python3 -I test-logsink.py
```

---

## 8. Тач

Тач входит в обычный iOS-образ (`touchdrv=1 touchpmic=2`). Диагностика
контроллера без загрузки iOS:

```bash
./probe-touch.sh          # только чтение регистров, ничего не пишется
./touch-drv.sh id         # попросить контроллер представиться
./touch-drv.sh full       # полная iOS с тачем
```

Единственные записи в PMIC во всём проекте — два бита включения питания в
`touch-drv.sh` (S2MPG14 LDO25M и LDO4M, биты регистров `0x2E`/`0x43`, маска
`0x80`). Если идентификация вернула «нет маркера 0xa5», повторите с холодного
старта: SPI-шина тача делится с всегда-включённым AOC, и тёплая перезагрузка из
Android может оставить шину за AOC.

---

## 9. Диагностика

| Симптом | Причина / решение |
| --- | --- |
| `claim interface 0: Access denied` | не установлено udev-правило; см. шаг 5. |
| Телефон не появляется как `1209:0002` | кабель/хаб или ядро не дошло до USB. Смотрите `logs-phone/usbbus-*.txt`: тишина на шине — это провод/PHY, появилось устройство — проблема в ядре. |
| `fastboot boot` вернул OKAY, но телефон остался в fastboot | Повторите после `fastboot reboot bootloader`. `onerun.sh` делает это сам. |
| `stage0: cannot mount /dev/md1` | В образе нет вшитого `root.apfs`. Пересоберите без `RAMDISK=none`. |
| `FATAL KEYBAG ERROR` / загрузка в recovery | Неправильная пара корневых образов или отсутствует `md1`; проверьте раскладку `md0`/`md1`. |
| Все даты 1970 года | Нет RTC-драйвера; передайте `epoch=` (скрипты подставляют текущее время). |
| Лог стоит на `TEGU USBROOT: waiting for the host` | Хост не залил образ. Проверьте чтение консоли: `push-root.py --wait --log-only`. |
| `init` падает, `launchd.ios` получает SIGKILL, паника | В boot-args нет `unentitled_ios_sim_launch=1`; вспомогательные скрипты его добавляют. |
| Телефон выглядит зависшим | Удерживайте **Питание** ~15 секунд. Он перезагрузится в Android; ничего не записано. |
| Заезд кончается через несколько минут | Так и задумано. Это RAM-only bring-up; `teguautoreset` возвращает в Android. |

Подробности, включая исследования UFS и GPU, — в
[STATUS-komodo.md](STATUS-komodo.md).

---

## 10. Безопасность

- Единственная используемая fastboot-команда — `fastboot boot`. Не выполняйте
  `flash`, `erase`, `format`, `set_active` или `fastboot -w` с этими образами.
- Никогда не загружайтесь с `tegubattery=1`.
- Не пишите в PMIC, кроме документированных битов питания тача.
- Не трогайте S2MPU GPU по `0x1EE70000`; им владеет EL2 (pKVM).
- Проверяйте на живом телефоне только с явного разрешения владельца.
- Отключение кабеля во время заезда вешает телефон; удерживайте питание ~15
  секунд. Android и его данные не пострадают.

Чтобы вернуть чистое состояние, достаточно перезагрузиться: оперативная память
очищается, телефон штатно грузит Android.
