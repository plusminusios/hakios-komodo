#!/bin/bash
ROOT="${HAKIOS_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)}"
# nightwatch.sh [HOURS]
#
# Wait, for hours if need be, for the phone to come back on the USB bus, then run
# one hardware run with whatever image is current. Repeats: each time the phone
# reappears (it reboots itself after a panic -- panicreset=90), another run goes.
#
# For running while nobody is at the desk. It never flashes and never erases:
# onerun.sh uses `fastboot boot` only, which loads into RAM.
#
# Every run's console is in logs-phone/night-*.txt, and a one-line verdict per run
# is appended to logs-phone/NIGHT-SUMMARY.txt, so the morning starts from a list
# rather than from a pile of logs.
set -u
cd ${ROOT}

# Hours, fractions allowed (6.4). bash arithmetic is integer-only, so the seconds
# are computed with awk and only an integer reaches $(( )).
HOURS="${1:-8}"
SECS=$(awk -v h="$HOURS" 'BEGIN { printf "%d", h * 3600 }')
case "$SECS" in ''|*[!0-9]*) echo "плохое число часов: $HOURS" >&2; exit 2;; esac
DEADLINE=$(( $(date +%s) + SECS ))
SUM=logs-phone/NIGHT-SUMMARY.txt
ADB=./platform-tools/adb
FB=./platform-tools/fastboot
n=0

mkdir -p logs-phone
echo "=== сторож пущен $(date '+%H:%M:%S'), до $(date -d "@$DEADLINE" '+%H:%M:%S') ===" >> "$SUM"

while [ "$(date +%s)" -lt "$DEADLINE" ]; do
        # Is anything there at all? Cheap check first: no device on the bus means no
        # point running fastboot/adb, which are slow when they find nothing.
        if ! lsusb 2>/dev/null | grep -qi "18d1"; then
                sleep 20
                continue
        fi

        n=$((n + 1))
        id="n$(printf '%02d' $n)-$(date +%H%M%S)"
        echo "--- заезд $id в $(date '+%H:%M:%S') ---" >> "$SUM"

        # 600 s: the push alone is ~70 s, then init's whole test suite runs, and only
        # after it does /etc/rc exec Apple's launchd. 240 s cut runs off before that.
        out=$(bash onerun.sh "$id" 600 2>&1)
        echo "$out" | tail -40 >> "$SUM"

        # A verdict line that can be read at a glance in the morning.
        log=logs-phone/night-$id.txt
        if [ -s "$log" ]; then
                {
                        printf 'ИТОГ %s: ' "$id"
                        grep -aq "init: process 1" "$log" && printf 'userland ДА; ' || printf 'userland нет; '
                        printf 'проверок ok=%s; ' "$(grep -ac '\[ ok \]' "$log" || echo 0)"
                        last=$(grep -aoE '\[ ok \] .*' "$log" | tail -1)
                        [ -n "$last" ] && printf 'последняя="%s"; ' "$last"
                        grep -aqE 'panic|Kernel data abort' "$log" && printf 'ПАНИКА; ' || printf 'без паники; '

                        # How far up the graphics stack it got. The literal word
                        # "SpringBoard" may never be printed, but these are: the drivers
                        # announce themselves, and they name the process that opens them.
                        grep -aq 'IOCoreSurfaceRoot registered' "$log" && printf 'поверхности+; '
                        grep -aq 'AppleCLCD' "$log" && printf 'экран+; '
                        fbc=$(grep -aoE 'TEGU FB: [A-Za-z0-9_.-]+ sel' "$log" | awk '{print $3}' | sort -u | tr '\n' ',')
                        [ -n "$fbc" ] && printf 'кадр.буфер открыли=%s ' "$fbc"
                        hidc=$(grep -aoE 'TEGU HID: [a-z]+ open by [A-Za-z0-9_.-]+' "$log" | awk '{print $NF}' | sort -u | tr '\n' ',')
                        [ -n "$hidc" ] && printf 'ввод открыли=%s ' "$hidc"
                        sw=$(grep -aoE 'TEGU FB: [0-9]+ swaps' "$log" | tail -1 | awk '{print $3}')
                        [ -n "$sw" ] && printf '*** РИСУЕТ: %s кадров *** ' "$sw"
                        grep -aq 'SpringBoard' "$log" && printf '*** SPRINGBOARD ***'
                        echo
                } >> "$SUM"
        else
                echo "ИТОГ $id: консоль пуста" >> "$SUM"
        fi

        # Let the phone finish rebooting before looking again, so one reboot does not
        # start two runs.
        sleep 60
done
echo "=== сторож закончил $(date '+%H:%M:%S'), заездов: $n ===" >> "$SUM"
