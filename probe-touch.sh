#!/bin/bash
ROOT="${HAKIOS_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)}"
# Зонд тача komodo: узнать, что ABL оставил включённым. ТОЛЬКО ЧТЕНИЕ регистров.
#
#   ./probe-touch.sh            все три этапа (по умолчанию)
#   ./probe-touch.sh 1          только GPIO (самое безопасное)
#   ./probe-touch.sh 2          + регистр режима USI
#   ./probe-touch.sh 3          + сам контроллер SPI (единственный, который может подвесить)
#   ./probe-touch.sh 0 0x11021000 0x40    дамп произвольного окна
#
# НИЧЕГО не прошивается и не стирается: образ живёт в оперативке, выключение
# питания возвращает обычный Android. Ни один регистр не записывается.
#
# Телефон в fastboot: ./platform-tools/adb reboot bootloader
# или выключить и зажать Питание + Громкость-вниз.
#
# Что делать: сфотографировать экран с строками "KOMODO TOUCH:" и выключить телефон
# долгим нажатием питания. Заливать по USB ничего не нужно — после зонда ядро просто
# ждёт корень, и это ожидание можно прервать выключением.
#
# Если последняя строка на экране — "USI20/SPI is NOT clocked by ABL", это не сбой,
# а ответ: блок не затактован, драйверу придётся снимать гейт самому.
set -u
FB=$ROOT/platform-tools/fastboot
OUT=$ROOT/xnu-linux/out

STAGE="${1:-3}"
PEEK="${2:-}"
PEEKLEN="${3:-0x40}"

EXTRA="touchprobe=$STAGE"
[ -n "$PEEK" ] && EXTRA="$EXTRA touchpeek=$PEEK touchpeeklen=$PEEKLEN"

echo ">> собираю образ зонда: $EXTRA"
RAMDISK=none "$ROOT/build-usbroot.sh" 64 xnu-probe "$EXTRA" >/dev/null || { echo "сборка не удалась"; exit 1; }

echo ">> телефон:"
DEV="$("$FB" devices 2>/dev/null)"
[ -n "$DEV" ] || { echo "телефон не в fastboot: подключи и ./platform-tools/adb reboot bootloader"; exit 1; }
echo "$DEV"

echo ">> boot xnu-probe-stocklike.img (в оперативку, ничего не прошивается)"
"$FB" boot "$OUT/xnu-probe-stocklike.img" || { echo "fastboot boot не удался"; exit 1; }

cat <<'EOF'

>> Готово. Теперь на экране телефона:
>>   KOMODO TOUCH: read-only probe, touchprobe=N (nothing is written)
>>   KOMODO TOUCH: reading <окно> at 0x..., N bytes ...
>>   KOMODO TOUCH: <окно> +0x000: xxxxxxxx xxxxxxxx xxxxxxxx xxxxxxxx
>>   ...
>>   KOMODO TOUCH: probe finished
>>
>> Сфоткай всё, что начинается с "KOMODO TOUCH". Каждое окно объявляется ДО чтения,
>> поэтому если телефон подвиснет, последняя строка и есть диагноз.
>> Дальше можно просто выключить телефон — ядро после зонда ждёт корень по USB,
>> и это ожидание ни к чему не обязывает.
EOF
