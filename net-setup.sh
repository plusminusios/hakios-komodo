#!/bin/sh
ROOT="${HAKIOS_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)}"
# Интернет для телефона через компьютер (HakiOS, push-root.py -> TAP hak0).
# Запускать от root: sudo sh net-setup.sh   (или pkexec sh net-setup.sh)
# Действует до перезагрузки компьютера; повторный запуск ничего не ломает.
set -u
U=${SUDO_USER:-${PKEXEC_UID:+$(id -nu "$PKEXEC_UID")}}
U=${U:-$(id -un)}
ip link show hak0 >/dev/null 2>&1 || ip tuntap add dev hak0 mode tap user "$U"
ip addr replace 192.168.7.1/24 dev hak0
ip link set hak0 up
nmcli dev set hak0 managed no 2>/dev/null || true
sysctl -qw net.ipv4.ip_forward=1
iptables -t nat -C POSTROUTING -s 192.168.7.0/24 ! -d 192.168.7.0/24 -j MASQUERADE 2>/dev/null ||
	iptables -t nat -A POSTROUTING -s 192.168.7.0/24 ! -d 192.168.7.0/24 -j MASQUERADE
iptables -C FORWARD -s 192.168.7.0/24 -j ACCEPT 2>/dev/null || iptables -I FORWARD -s 192.168.7.0/24 -j ACCEPT
iptables -C FORWARD -d 192.168.7.0/24 -j ACCEPT 2>/dev/null || iptables -I FORWARD -d 192.168.7.0/24 -j ACCEPT
echo "готово:"; ip -br addr show hak0
