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

**Nahrání přes WiFi (OTA):** `./ota.sh`. Skript firmware přeloží, zkopíruje na Odroid a ten ho pošle kameře (`POST /update`, trvá asi 10 s). Po kabelu je potřeba nahrávat jen při změně rozdělení paměti (`partitions`) nebo když firmware nenaběhne. Pozor: dokud běží zachytávání sériové linky, nahrání po kabelu selže („multiple access on port“).

Adresy:
- `http://192.168.4.1/`: náhled v prohlížeči
- `http://192.168.4.1/capture`: jeden snímek JPEG
- `http://192.168.4.1:81/stream`: stream MJPEG (vždy jen 1 divák)
- `http://192.168.4.1/status`: stav v JSON (doba běhu, paměť, počet diváků, LED)
- `http://192.168.4.1/control?var=<název>&val=<číslo>`: nastavení snímače za běhu, ukládá se. Názvy: `gainceiling` (0=2× … 6=128×), `aec`, `aec2`, `aec_value` (0–1200), `ae_level`, `agc`, `agc_gain`, `brightness`, `contrast`, `saturation`, `quality`, `vflip`, `hmirror`, `min_fps`. Uložená nastavení smaže `var=reset`.
- `POST http://192.168.4.1/update`: nahrání firmwaru přes WiFi
- `http://192.168.4.1/led?mode=0|1|2&brightness=0..255`: bílá LED (0 vypnuto, 1 svítí při streamu, 2 svítí trvale). Nastavení se uloží. Jas nad ~80 LED při dlouhém svícení zničí.

Za šera: strop zesílení je 16× (výchozí 2× z knihovny vedlo k ~1 fps). Hlídání minimálních fps: když stream dvakrát po sobě klesne pod 2 fps, přepne se na pevnou expozici 1200 a automatické zesílení (~15–20 fps, tmavší a zrnitější obraz). Automatická expozice se vrátí, když je zesílení 30 s minimální. Když se snímač nepodaří spustit, WiFi a `/status`/`/update` běží dál a restart přijde po 5 min. Softwarový restart snímač neresetuje, proto se před spuštěním vypíná a zapíná přes PWDN.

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

Obnova spojení: dostupnost se kontroluje přes `/status`. Dokud kamera odpovídá aspoň na ping, WiFi se neshazuje (jen když HTTP nejde déle než 180 s, načte se znovu ovladač). Když neodpovídá vůbec, po 20 s se WiFi jednou znovu připojí, po dalších 20 s se znovu načte ovladač a pak vždy po 180 s. Časy se nastavují v `/etc/default/esp32cam-viewer` (`REASSOC_AFTER`, `RELOAD_AFTER`, `RELOAD_INTERVAL`).

Přehrávač standardně nic neloguje, aby se neopotřebovávala SD karta. Pro ladění výpadků nastavte v `/etc/default/esp32cam-viewer` `DEBUG_LOG="yes"` a službu restartujte.

Nastavení přehrávače je v `/etc/default/esp32cam-viewer`. Výchozí je výstup přes GPU (`MPV_VO="gpu"`, ~20 % CPU). Kdyby nefungoval, nastavte `MPV_VO="drm"` (počítá procesor, ~270 % CPU).

```bash
journalctl -fu esp32cam-viewer      # log (podrobnosti jen s DEBUG_LOG="yes")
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
