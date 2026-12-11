#!/bin/bash
ROOT="${HAKIOS_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)}"
USERLAND="${HAKIOS_USERLAND:-$ROOT/userland}"
# Драйвер тача komodo (Synaptics S3908TG на USI20/SPI): запуск на железе.
#
#   ./touch-drv.sh id        ДИАГНОСТИКА: поднять шину и спросить контроллер, кто он.
#                            Корень по USB не нужен, образ не прошивается. Начинать с этого.
#                            Питания контроллера при этом ТОЛЬКО ЧИТАЮТСЯ и печатаются.
#   ./touch-drv.sh rails     то же, но ещё и ВКЛЮЧИТЬ два питания контроллера
#                            (S2MPG14 LDO25M и LDO4M через ACPM). Единственная
#                            запись в PMIC во всём проекте: бит 7 двух регистров,
#                            0x2E и 0x43, под маской 0x80. Больше ничего.
#   ./touch-drv.sh noclk     то же, но НЕ трогать тактирование и режим USI
#                            (если зонд показал, что ABL уже оставил SPI)
#   ./touch-drv.sh slow      то же, но SCK 1.5 МГц вместо 6.1 (если 6 МГц окажется много)
#   ./touch-drv.sh noreset   то же, но не дёргать пин RESET
#   ./touch-drv.sh full      БОЕВОЙ: настоящая iOS по USB + живой тач
#
# Ничего не прошивается и не стирается ни в одном режиме: ядро живёт в оперативке,
# выключение питания возвращает обычный Android.
#
# Единственные регистры, в которые драйвер пишет, -- гейты тактирования CMU_HSI0,
# мультиплексор и делитель, слово режима USI, сам блок SPI и два пина GPIO.
# Ни флеш, ни fuse, ни PMIC, ни разделы он не трогает.
#
# ПОРЯДОК НА УТРО
#   1. ./probe-touch.sh      (только чтение; скажет, затактован ли блок и в каком он режиме)
#   2. ./touch-drv.sh id     (ответит, жив ли контроллер, и покажет состояние питаний)
#   3. ./touch-drv.sh rails  (ТОЛЬКО если шаг 2 напечатал, что питания OFF)
#   4. ./touch-drv.sh full   (когда identify сказал "mode 0x01 is application firmware")
#
# ЕСЛИ ШАГ 2 НЕ ПОЛУЧИЛ ОТВЕТА и питания показаны как ON -- смотри список причин,
# который печатает само ядро (скорость SCK, режим USI, арбитраж шины с AOC).
#
# ЕСЛИ ACPM ВООБЩЕ НЕ ОТВЕТИЛ (строки "KOMODO PMIC: ... giving up") -- есть обходной
# путь, который ничего не требует от нас: дать включить питания андроиду, а потом
# перезагрузиться в fastboot, НЕ снимая питание:
#       ./platform-tools/adb reboot bootloader     <- из загруженного Android
#       ./touch-drv.sh id
# PMIC при тёплой перезагрузке свои регистры не сбрасывает.
#
# НО У ЭТОГО ПУТИ ЕСТЬ ЦЕНА. В device tree платы
# (kernel/devices/google/caimito, dts/zuma-caimito-common-touch.dtsi) стоит
#       tbn { compatible = "touch_bus_negotiator"; tbn,mode = <2>; }
# а mode 2 = TBN_MODE_AOC_CHANNEL: SPI-шина тача РАЗДЕЛЯЕТСЯ между AP и AOC,
# всегда-включённым сопроцессором, и при выключенном экране шину забирает AOC.
# После тёплой перезагрузки из Android AOC уже работал и может ею владеть.
# Два мастера на SPI дают мусор, а симптом будет ровно "нет маркера 0xa5" --
# неотличимо от неправильной настройки USI.
#
# Поэтому: если id даёт "нет маркера 0xa5", НЕ надо крутить touchspeed и
# тайминги. Надо повторить с ХОЛОДНОГО старта (выключить, Питание +
# Громкость-вниз) и с touchpmic=2, потому что там сервис тача в AOC
# гарантированно не запускался. Один заход, и он различает две причины.
#
# Телефон в fastboot: ./platform-tools/adb reboot bootloader
# или выключить и зажать Питание + Громкость-вниз.
set -u
FB=$ROOT/platform-tools/fastboot
OUT=$ROOT/xnu-linux/out
SYS=${USERLAND}/system.apfs
RD=${USERLAND}/root.apfs

MODE="${1:-id}"
case "$MODE" in
  id)      ARGS="touchdrv=2 touchdump=1";                     IMG=xnu-tcm; MB=64 ;;
  rails)   ARGS="touchdrv=2 touchdump=1 touchpmic=2";         IMG=xnu-tcm; MB=64 ;;
  noclk)   ARGS="touchdrv=2 touchdump=1 touchclk=0";          IMG=xnu-tcm; MB=64 ;;
  slow)    ARGS="touchdrv=2 touchdump=1 touchspeed=3";        IMG=xnu-tcm; MB=64 ;;
  noreset) ARGS="touchdrv=2 touchdump=1 touchreset=0";        IMG=xnu-tcm; MB=64 ;;
  full)    ARGS="touchdrv=1 touchpmic=2";                     IMG=xnu-tcm-ios; MB=2600 ;;
  *) echo "usage: $0 [id|rails|noclk|slow|noreset|full]"; exit 2 ;;
esac

echo ">> собираю $IMG: $ARGS"
if [ "$MODE" = full ]; then
  [ -f "$RD" ]  || { echo "нет $RD"; exit 1; }
  [ -f "$SYS" ] || { echo "нет $SYS"; exit 1; }
  RAMDISK="$RD" "$ROOT/build-usbroot.sh" "$MB" "$IMG" "$ARGS" || { echo "сборка не удалась"; exit 1; }
else
  RAMDISK=none "$ROOT/build-usbroot.sh" "$MB" "$IMG" "$ARGS" >/dev/null || { echo "сборка не удалась"; exit 1; }
fi

echo ">> телефон:"
DEV="$("$FB" devices 2>/dev/null)"
[ -n "$DEV" ] || { echo "телефон не в fastboot: подключи и ./platform-tools/adb reboot bootloader"; exit 1; }
echo "$DEV"

echo ">> boot $IMG-stocklike.img (в оперативку)"
"$FB" boot "$OUT/$IMG-stocklike.img" || { echo "fastboot boot не удался"; exit 1; }

LOG="$ROOT/logs-phone/touch-$MODE-$(date +%H%M%S).txt"
mkdir -p "$ROOT/logs-phone"

if [ "$MODE" = full ]; then
  echo ">> лью систему в md0 (на экране должно быть 'TEGU USBROOT: waiting for the host')"
  exec python3 "$ROOT/push-root.py" --wait --log "$LOG" "$SYS"
fi

# Диагностические режимы тоже поднимают загрузчик (rd=usbroot0, 64 МиБ), так что
# консоль ядра можно забрать ТЕКСТОМ по ep 0x81, а не переснимать с экрана.
echo ">> забираю лог ядра по USB -> $LOG"
echo ">> (Ctrl-C когда строки KOMODO TCM перестанут идти)"
python3 "$ROOT/push-root.py" --wait --log-only --log "$LOG"
echo
echo ">> лог сохранён: $LOG"
echo ">> интересное:"
grep -E "KOMODO TCM|KOMODO PMIC|TEGU IO" "$LOG" 2>/dev/null | head -40

cat <<'EOF'

>> Если USB не поднялся, остаётся экран. Ищи строки "KOMODO TCM:". Важные:
>>
>>   KOMODO TCM: USI20 SW_CONF was 0x... (mode N), setting SPI
>>   KOMODO TCM: USI20 SW_CONF now 0x... (mode 2, 2 = SPI)
>>        -- если второе не стало 2, запись в sysreg не прошла.
>>
>>   KOMODO TCM: CH_CFG 0x... STATUS 0x...
>>        -- БЛОК ОТВЕЧАЕТ. Если это последняя строка, значит его тактирование
>>           так и осталось закрытым и чтение подвисло.
>>
>>   KOMODO TCM: identify: version N, mode 0xNN, part "...."
>>        -- КОНТРОЛЛЕР ЖИВ. mode 0x01 = прошивка на месте, можно 'full'.
>>           mode 0x02 = host-download, прошивку надо заливать с хоста.
>>
>>   KOMODO TCM: no answer. ...
>>        -- чаще всего питания. Смотри подсказку в начале этого скрипта.
>>
>> Сфоткай всё, что начинается с "KOMODO TCM". Каждый шаг печатается ДО того,
>> как выполняется, поэтому если телефон подвиснет -- последняя строка и есть диагноз.
>> Потом просто выключи телефон долгим нажатием питания.
EOF
