#!/bin/bash
ROOT="${HAKIOS_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)}"
USERLAND="${HAKIOS_USERLAND:-$ROOT/userland}"
# Загрузить ядро, которое ждёт корень по USB, и сразу залить образ.
# НИЧЕГО не прошивается: всё живёт в оперативке.
#
#   ./boot-usbroot.sh small            тест канала (32 МиБ случайных данных)
#   ./boot-usbroot.sh ios              НАСТОЯЩАЯ iOS (это то, что нужно)
#   ./boot-usbroot.sh full             только тест канала большим объёмом
#   ./boot-usbroot.sh <режим> <файл>   свой образ
#
# Раскладка образов по устройствам ЖЁСТКАЯ -- так устроен их userland:
#   md0 = system.apfs (2.3 ГБ, приходит по USB)  -- корень; /sbin/launchd в нём это их
#         stage0 (настоящий iOS-launchd лежит рядом как /sbin/launchd.ios)
#   md1 = root.apfs (6 МБ, вложен в загрузочный образ) -- монтируется на /redwood,
#         несёт init, etc/rc и задания launchd
# Поэтому режим full (без md1) до iOS дойти НЕ МОЖЕТ: stage0 первым делом монтирует
# /dev/md1 и без него напечатает "stage0: cannot mount /dev/md1" и остановится.
# Это именно та пара, которой их QEMU-стенд доходит до домашнего экрана.
#
# Телефон должен быть в fastboot: ./platform-tools/adb reboot bootloader
# или выключить и зажать Питание + Громкость-вниз.
set -u
FB=$ROOT/platform-tools/fastboot
OUT=$ROOT/xnu-linux/out
SYS=${USERLAND}/system.apfs

RD=${USERLAND}/root.apfs

MODE="${1:-small}"
case "$MODE" in
  small) IMG=xnu-usbroot-small; MB=64; EMBED=
         PAYLOAD="${2:-$ROOT/testimg-32m.bin}"
         [ -f "$PAYLOAD" ] || { echo ">> делаю тестовый образ 32 МиБ"; head -c 33554432 /dev/urandom > "$PAYLOAD"; } ;;
  full)  # только пропускная способность канала: md1 нет, до iOS не дойдёт
         IMG=xnu-usbroot; MB=2600; EMBED=
         PAYLOAD="${2:-$SYS}" ;;
  ios)   # боевой: root.apfs вложен в образ как md1, по USB идёт система -> md0 (корень)
         IMG=xnu-usbroot-ios; MB=2600; EMBED=$RD
         PAYLOAD="${2:-$SYS}" ;;
  *) echo "usage: $0 [small|full|ios] [файл]"; exit 2;;
esac
[ -f "$PAYLOAD" ] || { echo "нет файла: $PAYLOAD"; exit 1; }

echo ">> режим: $MODE, образ: $PAYLOAD ($(du -h "$PAYLOAD" | cut -f1))"

# Пересобрать образ ЗДЕСЬ, из текущего ядра -- как это делают touch-drv.sh и
# probe-touch.sh. Раньше этот скрипт грузил то, что лежало в out/, и один заход
# на телефоне был потрачен на образ, собранный до правки: build-usbroot.sh без
# аргументов катает только xnu-usbroot, а small и ios остаются старыми. Разница
# не видна ни на экране телефона, ни в логе -- видна только по времени файла,
# когда уже поздно. Поэтому сборка больше не отдельный шаг, который можно забыть.
[ -f "$OUT/kernel.development.tegu" ] || { echo "нет ядра: $OUT/kernel.development.tegu (./xnu-linux/run-build.sh --from 6)"; exit 1; }
echo ">> собираю $IMG из ядра от $(date -r "$OUT/kernel.development.tegu" '+%d.%m %H:%M') ..."
if [ -n "$EMBED" ]; then
  [ -f "$EMBED" ] || { echo "нет $EMBED (нужен как md1)"; exit 1; }
  RAMDISK="$EMBED" "$ROOT/build-usbroot.sh" "$MB" "$IMG" >/dev/null || { echo "сборка образа не удалась"; exit 1; }
else
  RAMDISK=none "$ROOT/build-usbroot.sh" "$MB" "$IMG" >/dev/null || { echo "сборка образа не удалась"; exit 1; }
fi

# Права на 1209:0002 проверяем ДО перезагрузки телефона. Иначе заливка упадёт
# на "claim interface 0: Access denied" уже после того, как телефон ушёл в
# наше ядро, и выяснение этого стоит целого захода.
if [ ! -f /etc/udev/rules.d/99-hakios-usbroot.rules ]; then
  echo ">> ВНИМАНИЕ: правило udev для 1209:0002 не установлено."
  echo ">> Без него заливка упадёт на правах. Один раз:"
  echo ">>     sudo cp $ROOT/99-hakios-usbroot.rules /etc/udev/rules.d/"
  echo ">>     sudo udevadm control --reload-rules"
  echo ">> (либо запускай push-root.py через sudo)"
  printf ">> продолжить всё равно? [y/N] "
  read -r ans
  case "$ans" in y|Y|д|Д) ;; *) echo "остановился"; exit 1 ;; esac
fi

DEV="$("$FB" devices 2>/dev/null)"
[ -n "$DEV" ] || { echo "телефон не в fastboot: подключи и ./platform-tools/adb reboot bootloader"; exit 1; }
echo "$DEV"
echo ">> boot $IMG-stocklike.img ..."
"$FB" boot "$OUT/$IMG-stocklike.img" || { echo "fastboot boot не удался"; exit 1; }

# Наблюдатель за шиной USB на стороне ХОСТА.
# Это третий заход, на котором нужен ответ "видит ли компьютер хоть что-нибудь",
# и каждый раз он терялся: dmesg просят root и его забывают запустить заранее.
# /sys/bus/usb/devices читается без прав вообще, так что просто смотрим сами.
# Ответ различает два несовместимых мира:
#   тишина  -> до разъёма не доходит ничего: репитер eUSB, PHY или мультиплексор
#              Type-C. Дальше копать в DWC3 бессмысленно.
#   что-то появилось (пусть с ошибкой дескриптора) -> провод живой, виноваты мы.
usb_snapshot() {
  for d in /sys/bus/usb/devices/*/idVendor; do
    [ -r "$d" ] || continue
    dir=$(dirname "$d")
    echo "$(basename "$dir") $(cat "$d" 2>/dev/null):$(cat "$dir/idProduct" 2>/dev/null)"
  done | sort
}
BUSLOG="$ROOT/logs-phone/usbbus-$(date +%H%M%S).txt"
mkdir -p "$ROOT/logs-phone"
(
  prev="$(usb_snapshot)"
  echo "=== шина на старте ==="; echo "$prev"
  for _ in $(seq 1 240); do
    sleep 0.5
    cur="$(usb_snapshot)"
    if [ "$cur" != "$prev" ]; then
      echo "=== $(date +%H:%M:%S) шина изменилась ==="
      diff <(echo "$prev") <(echo "$cur") | sed -n 's/^[<>]/&/p'
      prev="$cur"
    fi
  done
) > "$BUSLOG" 2>&1 &
WATCH=$!
trap 'kill $WATCH 2>/dev/null' EXIT
echo ">> слежу за шиной USB хоста -> $BUSLOG"

LOG="$ROOT/logs-phone/usbroot-$MODE-$(date +%H%M%S).txt"
mkdir -p "$ROOT/logs-phone"
echo ">> ждём, пока телефон поднимется как USB-устройство 1209:0002, и льём образ"
echo ">> (на экране телефона должно быть 'TEGU USBROOT: waiting for the host')"
echo ">> консоль ядра придёт сюда текстом и ляжет в $LOG"
echo ">> ПОСЛЕ заливки чтение НЕ прекращается: монтирование контейнера, stage0,"
echo ">> launchd и SpringBoard печатаются уже потом. Выход -- Ctrl-C, лог к тому"
echo ">> моменту уже целиком на диске."
python3 "$ROOT/push-root.py" --wait --log "$LOG" "$PAYLOAD"
RC=$?
kill $WATCH 2>/dev/null
echo
echo ">> что видел компьютер на шине USB за это время:"
cat "$BUSLOG"
exit $RC
