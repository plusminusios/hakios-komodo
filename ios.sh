#!/bin/bash
ROOT="${HAKIOS_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)}"
# ios.sh [МИНУТ] — запустить HakiOS на телефоне самому, без Claude.
#
#   ./ios.sh          — iOS на 60 минут
#   ./ios.sh 180      — на 3 часа
#   EXTRA="applog=1 applog_name=SpringBoard,PosterBoard" ./ios.sh 30
#                     — с дополнительными boot-args (например, журналы приложений)
#
# Что делает:
#   1. поднимает раздачу IPA для TrollStore (http://192.168.7.1:8080/, папка ipa-serve/);
#   2. ждёт телефон (в Android с отладкой по USB или в fastboot) и грузит iOS
#      ТОЛЬКО через `fastboot boot` — в память, ничего не прошивается и не стирается;
#   3. за 5 минут до конца ядро само перезагрузит телефон обратно в Android.
#
# ВАЖНО: телефон всё время должен быть подключён к ПК кабелем — корневая система iOS
# (system.apfs, 2.4 ГБ) отдаётся с ПК по USB, и интернет у телефона идёт через ПК.
# Не закрывай этот терминал и не выдёргивай кабель, пока iOS работает: телефон замрёт
# (тогда — долгое нажатие питания ~15 с, он вернётся в Android).
# Остановить раньше времени: Ctrl+C здесь, потом долгое нажатие питания.
set -u
cd ${ROOT}

MIN="${1:-60}"
case "$MIN" in ''|*[!0-9]*) echo "минуты числом: ./ios.sh 60"; exit 2;; esac
[ "$MIN" -ge 10 ] || MIN=10
WATCH=$((MIN * 60))
AR=$((WATCH - 300))
ID="user-$(date +%m%d-%H%M)"

# сеть телефона: TAP hak0 + NAT (после перезагрузки ПК их нужно создать заново, от root)
if ! ip link show hak0 >/dev/null 2>&1; then
	echo ">> нет интерфейса hak0 — интернета у телефона не будет. Один раз после перезагрузки ПК:"
	echo "   sudo ip tuntap add dev hak0 mode tap user $USER && sudo ip addr add 192.168.7.1/24 dev hak0"
	echo "   sudo ip link set hak0 up && sudo nmcli dev set hak0 managed no"
	echo "   sudo sysctl -w net.ipv4.ip_forward=1"
	echo "   sudo iptables -t nat -A POSTROUTING -s 192.168.7.0/24 ! -d 192.168.7.0/24 -j MASQUERADE"
	echo "   sudo iptables -I FORWARD -s 192.168.7.0/24 -j ACCEPT; sudo iptables -I FORWARD -d 192.168.7.0/24 -j ACCEPT"
fi

# раздача IPA (только для телефона: слушает адрес USB-сети 192.168.7.1)
mkdir -p ipa-serve
if ! ss -ltn 2>/dev/null | grep -q "192.168.7.1:8080"; then
	nohup python3 -m http.server 8080 --bind 192.168.7.1 --directory ipa-serve \
		> logs-phone/ipa-serve.log 2>&1 &
	sleep 1
fi
echo ">> IPA для TrollStore («+» → Install from URL):"
for f in ipa-serve/*.ipa; do [ -e "$f" ] && echo "   http://192.168.7.1:8080/$(basename "$f")"; done

: > logs-phone/cmd.in
echo ">> жду телефон (Android с отладкой по USB или fastboot)..."
until ./platform-tools/adb devices 2>/dev/null | tail -n +2 | grep -q "device$" ||
      ./platform-tools/fastboot devices 2>/dev/null | grep -q fastboot; do
	sleep 5
done
echo ">> $(date +%T) запуск $ID на $MIN мин (лог: logs-phone/night-$ID.txt)"
HZ=60 ./nightrun.sh "$ID" "$WATCH" "$AR" "touchdrv=1 touchpmic=2${EXTRA:+ $EXTRA}"
echo ">> сеанс $ID закончен. Если телефон не вернулся в Android сам — долгое нажатие питания."
