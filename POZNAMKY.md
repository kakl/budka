# Poznámky k projektu: stav k 21. 12. 2026

Cíl: kamera ESP32-CAM v ptačí budce na stromě, asi 20 m od okna. Video z ní se
automaticky přehrává na monitoru u Odroidu U3+, bez X. Později přibude přístup
z internetu.

## Hardware a zapojení

- **ESP32-CAM** (AI-Thinker, OV2640, 4 MB flash, PSRAM). Napájení 5 V z adaptéru.
  Napájení z USB převodníku nestačilo, ESP32 pak „zamrzalo“.
- **Programování:** převodník FT232 na `/dev/ttyUSB0` (TX→U0R, RX→U0T, GND, 5 V).
  Režim nahrávání: IO0 na GND a RST. FT232 nemá automatický reset, takže
  `pio run -t upload` se nepřipojí. Nahrávám přímo přes esptool s `--before no-reset`
  (příkaz níž).
- **IR LED** jsou připájené (vyletované z IR přisvícení kamery, typ neznámý,
  nejspíš 850 nm). Svítí trvale, bez tranzistoru. Doporučení: 2 v sérii na větev,
  každá větev s vlastním rezistorem (pro 4,5–5 V: 2× 850 nm ≈ 68–91 Ω,
  2× 940 nm ≈ 91–120 Ω). Vf LED zatím nikdo nezměřil.
- **Bílá LED (GPIO4)** je vypnutá (`led_mode 0`) a uložená v NVS. Na 80 % by se zničila.
  Případný trvalý provoz nejvýš kolem 80/255.
- Kamera má IR filtr. Pro noční IR obraz je potřeba ho odstranit nebo koupit modul
  OV2640 NoIR, ideálně širokoúhlý. Objektiv bude potřeba přeostřit na 10–15 cm.
- **Odroid U3+** (`odroidu3`, 10.1.1.230, uživatel `babaadedek`), Armbian trixie,
  jádro 6.18. Síť přes netplan a systemd-networkd, bez NetworkManageru.
  USB WiFi RTL8192EU (`wlx0013ef3f05c2`). HDMI monitor 1920×1080.

## Software

| Část | Kde |
|---|---|
| Firmware (PlatformIO, Arduino core) | `src/main.cpp`, nastavení `include/config.h` |
| Přehrávač na Odroidu | `odroid/esp32cam-viewer.sh` → `/usr/local/bin/` |
| Stavový řádek (mpv Lua) | `odroid/esp32cam-status.lua` → `/usr/local/share/esp32cam/` |
| Služba systemd | `odroid/esp32cam-viewer.service` |
| Konfigurace | `odroid/esp32cam-viewer.default` → `/etc/default/esp32cam-viewer` |
| Instalace | `odroid/install.sh` (kopie je i na Odroidu v `~/esp32cam-odroid/`) |

Podrobný návod: `README.md`.

### Firmware: co umí
- WiFi AP `ESP32CAM` / `kamera1234`, IP 192.168.4.1, kanál 6, **20 MHz**
  (na 40 MHz byly potíže s připojením), plný vysílací výkon. Výkon nesnižovat,
  kvůli 20 m na strom.
- `:81/stream` MJPEG (jen 1 divák), `/capture`, `/status` (JSON), `/led?mode=&brightness=`.
- SVGA, JPEG kvalita 12, `CAMERA_GRAB_LATEST`. Reálně ~21 fps na světle.
- **Za šera:** strop zesílení 16×, protože výchozí 2× vedlo k ~1 fps a timeoutům na Odroidu.
  Hlídání minimálních fps (`CAM_MIN_FPS 2`): pevná expozice 1200 + auto zesílení,
  návrat k auto expozici při minimálním zesílení. `fps` a `fps_guard` jsou v `/status`.
- `/control?var=&val=` ladí snímač za běhu (ukládá do NVS), `/control?var=reset` maže.
- **OTA:** `POST /update`, skript `./ota.sh` (přes Odroid, ~10 s). Rozdělení paměti
  `min_spiffs.csv` (2× app). Po kabelu jen při změně rozdělení paměti nebo když nenaběhne.
- Když se snímač nespustí („camera not supported“), WiFi běží dál a restart je po 5 min.
  Softwarový restart snímač neresetuje: před spuštěním se cyklí PWDN. Jednou pomohlo
  až odpojení napájení.
- **Hlídání:** když je připojený klient WiFi, ale 90 s nepřijde žádný HTTP požadavek
  ani neodejde snímek, ESP32 se restartuje. Vyzkoušeno, funguje.
- Restart i po 20 chybách kamery za sebou.

### Odroid: co dělá
- Služba `esp32cam-viewer` spouští `mpv --vo=gpu --gpu-context=drm` na tty1
  (getty@tty1 má vypnutý).
  - GPU (lima): ~23 fps a ~18 % CPU. `--vo=drm`: jen ~6 fps a ~270 % CPU.
- Když kamera vypadne, na monitoru je „Čekám na kameru…“ a IP. Když kamera
  neodpovídá ani na ping, skript po 20 s jednou zavolá `wpa_cli reassociate`, po dalších
  20 s znovu načte ovladač WiFi a pak ho načítá každých 180 s. Dřív volal `reassociate`
  každých ~24 s dokola a `rtl8xxxu` se tím zasekl (26. 12. 2026).
- Časové limity: mpv `rw_timeout` / `network-timeout` 15 s a kontrola `/status` 5 s
  (`/status` na snímek nečeká, `/capture` ano).
- Přehrávač loguje jen s `DEBUG_LOG="yes"` v `/etc/default/esp32cam-viewer` (šetří SD kartu).
- Stavový řádek ukazuje hostname, IP ethernetu (`enu2`), signál WiFi, čas a fps.
  - fps se počítá z `time-pos` × 25: MJPEG nemá časové značky a lavf dává
    každému snímku 1/25 s. `estimated-frame-number` je pořád 0.
- WiFi ke kameře: `/etc/netplan/20-esp32cam.yaml`. Ta síť nepřebírá výchozí bránu,
  ta zůstává na ethernetu.
- **Ovladač WiFi:** používá se `rtl8xxxu` z jádra, `8192eu` je zakázaný
  v `/etc/modprobe.d/esp32cam-wifi.conf`. Důvod: `8192eu` při opakovaném
  připojování vypisuje WARNING v `cfg80211` a zasekává se. `rtl8xxxu` se (při 20 MHz)
  po restartu kamery připojí do 2 s. Slabina: hlásí signál nespolehlivě, často 0 dBm.

## Užitečné příkazy

```bash
# překlad firmwaru
~/.platformio/penv/bin/pio run

# nahrání (IO0 na GND + RST, pak IO0 odpojit + RST)
B=.pio/build/esp32cam; ~/.platformio/packages/tool-esptool/esptool --chip esp32 \
  --port /dev/ttyUSB0 --baud 115200 --before no-reset --after no-reset write-flash -z \
  --flash-mode dio --flash-freq 40m --flash-size detect \
  0x1000 $B/bootloader.bin 0x8000 $B/partitions.bin \
  0xe000 ~/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin \
  0x10000 $B/firmware.bin

# Odroid
journalctl -fu esp32cam-viewer
journalctl -fu netplan-wpa-wlx0013ef3f05c2
curl http://192.168.4.1/status
```

Nahrání po kabelu selže, když port drží jiný proces (třeba zachytávání sériové linky).
Před nahráním zkontrolovat `fuser /dev/ttyUSB0`.

Stream bere jen jednoho diváka. Pro testy na Odroidu nejdřív
`sudo systemctl stop esp32cam-viewer` a potom zase `start`.

## Otevřené body

1. **Přístup z internetu.** Uživatel zatím nevybral mezi **Tailscale** (soukromá síť,
   doporučeno) a **Cloudflare Tunnel** (https adresa a přihlášení e-mailem). Plán:
   na Odroid přidat **go2rtc** jako rozbočovač. Ten vezme z kamery jeden stream
   a rozdá ho monitoru i vzdáleným divákům. Na internet se má přenášet jen tehdy,
   když se někdo dívá. Do stavového řádku pak doplnit počet vzdálených diváků.
2. **Kamera na stromě (20 m, přes okno).** Externí anténa na ESP32-CAM (přepájet 0 Ω
   u IPEX) nebo USB WiFi s anténou u okna. Napájení přes 20 m: lépe 12 V a měnič
   na 5 V u kamery. Krabička odolná proti vlhkosti.
3. **Noční obraz.** Odstranit IR filtr nebo použít modul NoIR. Podle výsledku
   případně omezit maximální expozici ve firmwaru (vyšší fps, tmavší obraz).
4. Volitelně: pevný strop jasu bílé LED ve firmwaru, aby ji nešlo zničit přes
   `/led?brightness=`.
5. **Výpadky WiFi na větší vzdálenost.** 26. 12. 2026: blízko -19 dBm a ~23 fps, dál
   -52 až -64 dBm, výpadky až 6 s a 7,5 % ztracených pingů. Tmou to nebylo, zesílení bylo
   nízké. Nejspíš záleží na natočení antén.
