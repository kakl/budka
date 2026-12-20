# ESP32-CAM → Odroid U3+ (Armbian): video na monitoru bez X

```
ESP32-CAM (WiFi AP "ESP32CAM", 192.168.4.1)  ~~~WiFi~~~  USB WiFi ── Odroid ── HDMI monitor
   MJPEG http://192.168.4.1:81/stream                         mpv --vo=gpu (DRM)
```

## 1. Firmware ESP32-CAM

Nastavení (SSID, heslo, rozlišení, kvalita, otočení obrazu): `include/config.h`.

```bash
~/.platformio/penv/bin/pio run                    # překlad
~/.platformio/penv/bin/pio run -t upload          # nahrání (IO0 na GND, reset)
~/.platformio/penv/bin/pio device monitor         # sériový výpis (IO0 odpojit, reset)
```

Hotový binární soubor: `.pio/build/esp32cam/firmware.bin`.

Adresy:
- `http://192.168.4.1/`: náhled v prohlížeči
- `http://192.168.4.1/capture`: jeden snímek JPEG
- `http://192.168.4.1:81/stream`: stream MJPEG (vždy jen 1 divák)
- `http://192.168.4.1/status`: stav v JSON (doba běhu, paměť, počet diváků, LED)
- `http://192.168.4.1/led?mode=0|1|2&brightness=0..255`: bílá LED (0 vypnuto, 1 svítí při streamu, 2 svítí trvale). Nastavení se uloží. Jas nad ~80 LED při dlouhém svícení zničí.

AP vysílá v kanálu 20 MHz, je to odolnější proti rušení a má větší dosah. Hlídání na straně kamery: když je připojený klient WiFi, ale 90 s nepřijde žádný HTTP požadavek ani neodejde snímek, ESP32 se restartuje (`AP_IDLE_RESTART_S`).

Červená LED na zadní straně svítí, když je připojený divák streamu.

## 2. Odroid

Zkopírujte adresář `odroid/` na Odroid, zapojte USB WiFi a spusťte:

```bash
sudo ./install.sh            # nebo: sudo ./install.sh wlan0
```

Skript:
- nainstaluje `mpv` a `curl`,
- u USB WiFi RTL8192EU zakáže ovladač Realtek `8192eu`, aby se použil `rtl8xxxu` z jádra (8192eu se po výpadku zasekával). Ovladač `rtl8xxxu` hlásí sílu signálu nespolehlivě, často 0 dBm.
- přes NetworkManager vytvoří WiFi připojení `esp32cam`; nenastaví ho jako výchozí bránu, takže ethernet a internet zůstanou,
- nainstaluje a zapne službu `esp32cam-viewer`, která po startu zobrazí stream přes celou obrazovku na `tty1`. Když kamera vypadne, ukáže hlášku „Čekám na kameru…“ a připojí se znovu.

Nastavení přehrávače je v `/etc/default/esp32cam-viewer`. Výchozí je výstup přes GPU (`MPV_VO="gpu"`, ~20 % CPU). Kdyby nefungoval, nastavte `MPV_VO="drm"` (počítá procesor, ~270 % CPU).

```bash
journalctl -fu esp32cam-viewer      # log
sudo systemctl restart esp32cam-viewer
```

Přihlášení zůstává na `tty2` (Ctrl+Alt+F2) a přes SSH.

### Bez NetworkManageru (ifupdown)

`/etc/network/interfaces.d/esp32cam`:
```
allow-hotplug wlan0
iface wlan0 inet dhcp
    wpa-ssid ESP32CAM
    wpa-psk  kamera1234
```

## Tipy
- Napájení ESP32-CAM: stabilních 5 V s rezervou alespoň 500 mA. Slabý zdroj způsobuje restarty a výpadky streamu.
- Přenos mezi kamerou a Odroidem se nešifruje jinak než WPA2 heslem z `config.h`. Heslo změňte ve firmwaru i v `install.sh`.
