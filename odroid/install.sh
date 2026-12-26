#!/bin/bash
# Instalace na Odroid (Armbian). Spusťte jako root:  sudo ./install.sh [wifi_rozhrani]
set -e
cd "$(dirname "$0")"

SSID="ESP32CAM"
PSK="kamera1234"     # musí odpovídat include/config.h ve firmwaru

[ "$(id -u)" -eq 0 ] || { echo "Spusťte přes sudo"; exit 1; }

echo "== Instaluji balíčky (mpv, curl)"
apt-get update
apt-get install -y --no-install-recommends mpv curl wpasupplicant iw iputils-ping

echo "== Kopíruji soubory"
install -m 755 esp32cam-viewer.sh /usr/local/bin/esp32cam-viewer.sh
install -D -m 644 esp32cam-status.lua /usr/local/share/esp32cam/esp32cam-status.lua
[ -f /etc/default/esp32cam-viewer ] || install -m 644 esp32cam-viewer.default /etc/default/esp32cam-viewer
# starší konfigurace kontrolovala kameru přes /capture, který čeká na celý snímek
sed -i 's|^CHECK_URL="http://192.168.4.1/capture"$|CHECK_URL="http://192.168.4.1/status"|' /etc/default/esp32cam-viewer
install -m 644 esp32cam-viewer.service /etc/systemd/system/esp32cam-viewer.service

echo "== Ovladač USB WiFi"
# RTL8192EU: Armbian má dva ovladače. Realtek 8192eu při opakovaném připojování
# vypisuje varování jádra a zasekává se; rtl8xxxu z jádra (s AP kamery na 20 MHz)
# se po restartu kamery připojí do 2 s. Zakážeme 8192eu, aby se vždy použil rtl8xxxu.
if lsusb | grep -qi "0bda:818b"; then
    printf "# USB WiFi RTL8192EU ke kameře: ovladač rtl8xxxu z jádra\nblacklist 8192eu\n" \
        > /etc/modprobe.d/esp32cam-wifi.conf
    if lsmod | grep -q "^8192eu"; then
        modprobe -r 8192eu || true
        modprobe rtl8xxxu
        sleep 5
    fi
    echo "   RTL8192EU: používám ovladač rtl8xxxu"
fi

echo "== WiFi připojení ke kameře"
IFACE="$1"
if [ -z "$IFACE" ]; then
    IFACE=$(ls /sys/class/net | while read -r i; do [ -d "/sys/class/net/$i/wireless" ] && echo "$i"; done | head -1)
fi
if [ -z "$IFACE" ]; then
    echo "!! Nenašel jsem WiFi rozhraní - je USB WiFi zapojena? Síť nastavte ručně (README)."
elif command -v nmcli >/dev/null; then
    echo "   rozhraní: $IFACE (NetworkManager)"
    nmcli connection delete esp32cam >/dev/null 2>&1 || true
    nmcli connection add type wifi ifname "$IFACE" con-name esp32cam ssid "$SSID" \
        wifi-sec.key-mgmt wpa-psk wifi-sec.psk "$PSK" \
        ipv4.method auto ipv4.never-default yes ipv6.method ignore \
        connection.autoconnect yes connection.autoconnect-retries 0 \
        802-11-wireless.powersave 2
    nmcli connection up esp32cam || echo "   (kamera zatím neběží, připojí se automaticky)"
elif command -v netplan >/dev/null; then
    echo "   rozhraní: $IFACE (netplan / systemd-networkd)"
    cat > /etc/netplan/20-esp32cam.yaml <<NETPLAN
# WiFi připojení k ESP32-CAM (vytvořil esp32cam install.sh)
network:
  version: 2
  renderer: networkd
  wifis:
    $IFACE:
      dhcp4: yes
      dhcp6: no
      optional: true            # start systému nečeká na kameru
      dhcp4-overrides:
        use-routes: false       # výchozí brána zůstává na ethernetu
        use-dns: false
      access-points:
        "$SSID":
          password: "$PSK"
NETPLAN
    chmod 600 /etc/netplan/20-esp32cam.yaml
    netplan generate
    netplan apply
else
    echo "!! NetworkManager ani netplan nejsou k dispozici - síť nastavte ručně (README, ifupdown)."
fi

echo "== Zapínám službu"
systemctl daemon-reload
systemctl enable esp32cam-viewer.service
systemctl restart esp32cam-viewer.service
echo "Hotovo. Log: journalctl -fu esp32cam-viewer"
