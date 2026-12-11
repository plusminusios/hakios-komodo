#!/bin/bash
ROOT="${HAKIOS_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)}"
USERLAND="${HAKIOS_USERLAND:-$ROOT/userland}"
# onerun.sh [ID] [SECONDS]
#
# One unattended hardware run: find the phone whatever state it is in, boot the
# current iOS image IN RAM, push the root over USB, save the console, print a
# verdict. Then leave the phone able to come back on its own.
#
# NOTHING IS EVER FLASHED OR ERASED. The only fastboot command used is
# `fastboot boot`, which loads into RAM and is forgotten on the next reboot.
#
# Written for running while nobody is watching the phone, so every step has a
# timeout and the ones that are known to fail transiently are retried:
# `fastboot boot` dies with "reap_urb ... Protocol error" now and then right
# after the phone has re-enumerated, and that is not a kernel problem.
set -u

cd ${ROOT}

ID="${1:-$(date +%H%M%S)}"
WATCH="${2:-240}"               # how long to keep reading the console after the push
FB=./platform-tools/fastboot
ADB=./platform-tools/adb
IMG="${IMG:-xnu-linux/out/xnu-usbroot-ios-stocklike.img}"   # IMG=... ./onerun.sh to boot another RAM image
ROOTIMG="${ROOTIMG:-$USERLAND/system.apfs}"
LOG=logs-phone/night-$ID.txt

mkdir -p logs-phone

say() { echo ">> $*"; }

# Prints fastboot | adb | nothing. Nudges Android into the bootloader itself.
#
# Its stdout IS the return value (`state=$(find_phone ...)`), so everything said
# along the way has to go to stderr. It did not, and that silently cost every run
# that began with the phone in Android: the "перевожу в fastboot" line landed in
# $state next to "fastboot", so `[ "$state" != "fastboot" ]` was always true and
# the run was reported as "телефон не появился за 5 минут -- заезд пропущен"
# although the phone had in fact just arrived in the bootloader.
find_phone() {
        local tries="$1" i
        for ((i = 0; i < tries; i++)); do
                if [ -n "$(timeout 8 $FB devices 2>/dev/null)" ]; then
                        echo fastboot; return 0
                fi
                if timeout 8 $ADB devices 2>/dev/null | tail -n +2 | grep -q "device$"; then
                        say "телефон в Android, перевожу в fastboot" >&2
                        timeout 20 $ADB reboot bootloader >/dev/null 2>&1
                        sleep 5
                        continue
                fi
                sleep 2
        done
        echo ""
}

[ -f "$IMG" ] || { say "нет образа $IMG"; exit 2; }
[ -f "$ROOTIMG" ] || { say "нет корня $ROOTIMG"; exit 2; }

say "заезд $ID, ядро $(date -r xnu-linux/out/kernel.development.tegu '+%H:%M:%S'), образ $(date -r "$IMG" '+%H:%M:%S')"

state=$(find_phone 150 | tail -1)
if [ "$state" != "fastboot" ]; then
        say "телефон не появился за 5 минут -- заезд пропущен, НИЧЕГО не сделано"
        exit 3
fi
say "fastboot на связи"
# 14.11 m49-m50: a phone that reached fastboot by the long press out of a hung iOS answers
# `fastboot boot` OKAY and then stays in fastboot; after a fresh `fastboot reboot bootloader`
# the same image boots. So the bootloader is always restarted first (nothing is flashed).
$FB reboot bootloader 2>&1 | sed 's/^/   /'
sleep 8
state=$(find_phone 60 | tail -1)
[ "$state" = "fastboot" ] || { say "после перезапуска загрузчика телефон не вернулся в fastboot -- заезд пропущен"; exit 3; }
say "загрузчик перезапущен"

# `fastboot boot` sends 64 MiB; a USB hiccup here costs a retry, not a run.
booted=0
for attempt in 1 2 3 4; do
        if timeout 180 $FB boot "$IMG" 2>&1 | sed 's/^/   /'; then
                booted=1; break
        fi
        say "попытка $attempt не удалась (сбой шины), жду телефон снова"
        state=$(find_phone 90 | tail -1)
        [ "$state" = "fastboot" ] || { say "телефон ушёл с шины"; break; }
done
[ "$booted" = 1 ] || { say "загрузить образ не удалось -- НИЧЕГО не прошито"; exit 4; }

say "образ загружен в ОЗУ, отдаю корень и слушаю консоль ${WATCH}s"
timeout "$WATCH" python3 push-root.py --wait --log "$LOG" "$ROOTIMG" 2>&1 | sed 's/^/   /'

echo
say "=== итог заезда $ID (лог: $LOG) ==="
if [ ! -s "$LOG" ]; then
        say "консоль пуста: телефон не отозвался"
        exit 5
fi

grep -aqE "init: process 1" "$LOG" && say "userland запустился"
last_ok=$(grep -aoE "\[ ok \] .*" "$LOG" | tail -1)
[ -n "$last_ok" ] && say "последняя пройденная проверка: $last_ok"
fails=$(grep -acE "\[fail\]|\[FAIL\]" "$LOG" || true)
[ "${fails:-0}" != 0 ] && { say "отказов проверок: $fails"; grep -aE "\[fail\]|\[FAIL\]" "$LOG" | tail -5 | sed 's/^/   /'; }
# Не "panic" где угодно: PanicBase, PanicOnCrash и panicreset= встречаются в каждом
# здоровом заезде, и из-за них m17 был объявлен паникой, которой не было.
if grep -aqE "panic\(|Kernel data abort|Panic Caller|panic_|Debugger message" "$LOG"; then
        say "ПАНИКА (пришла по USB, экран фотографировать не нужно):"
        grep -aE -A 4 "panic\(|Kernel data abort|Panic Caller" "$LOG" | tail -30 | sed 's/^/   /'
else
        say "паники в логе нет"
fi
grep -aqE "SpringBoard" "$LOG" && say "*** SPRINGBOARD УПОМЯНУТ В ЛОГЕ ***"
say "строк в логе: $(wc -l < "$LOG")"
