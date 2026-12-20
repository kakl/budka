#!/bin/bash
# Přeloží firmware a nahraje ho do ESP32-CAM přes WiFi (přes Odroid, který je
# připojený k AP kamery). Použití: ./ota.sh   (ODROID=uzivatel@host ./ota.sh)
set -e
cd "$(dirname "$0")"
ODROID="${ODROID:-babaadedek@10.1.1.230}"
CAM="${CAM:-http://192.168.4.1}"

~/.platformio/penv/bin/pio run
BIN=.pio/build/esp32cam/firmware.bin
echo "== Kopíruji $(stat -c %s "$BIN") B na $ODROID"
scp -q "$BIN" "$ODROID:/tmp/esp32cam-firmware.bin"
echo "== Nahrávám do kamery"
# Stream na chvíli zastavíme, aby měl přenos celé WiFi pásmo (služba se sama obnoví)
ssh -t "$ODROID" "sudo systemctl stop esp32cam-viewer; \
  curl -sS --max-time 180 -H 'Content-Type: application/octet-stream' \
    --data-binary @/tmp/esp32cam-firmware.bin $CAM/update; \
  sleep 15; curl -s --max-time 10 $CAM/status; echo; \
  sudo systemctl start esp32cam-viewer"
