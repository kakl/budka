#pragma once

// ---- WiFi přístupový bod (AP), který vytvoří ESP32-CAM ----
#define AP_SSID      "ESP32CAM"
#define AP_PASSWORD  "kamera1234"     // min. 8 znaků
#define AP_CHANNEL   6
#define AP_MAX_CONN  2

// Restart ESP32, když je připojený klient, ale tolik sekund nepřišel žádný HTTP
// požadavek ani neodešel snímek (Odroid se ptá každé 2 s, při streamu průběžně)
#define AP_IDLE_RESTART_S 90

// Pevná adresa kamery v její síti (Odroid dostane adresu z DHCP 192.168.4.x)
#define AP_IP        192, 168, 4, 1
#define AP_MASK      255, 255, 255, 0

// ---- Kamera ----
// FRAMESIZE_VGA (640x480), FRAMESIZE_SVGA (800x600), FRAMESIZE_XGA (1024x768),
// FRAMESIZE_HD (1280x720)
#define CAM_FRAMESIZE    FRAMESIZE_SVGA
#define CAM_JPEG_QUALITY 12           // 0-63, nižší = lepší kvalita, větší data
#define CAM_FB_COUNT     2
#define CAM_VFLIP        0            // 1 = otočit obraz svisle
#define CAM_HMIRROR      0            // 1 = zrcadlit vodorovně

// Strop zesílení: 0=2x 1=4x 2=8x 3=16x 4=32x 5=64x 6=128x
// Výchozí 2x knihovny nutí snímač při slabším světle prodlužovat expozici až na ~1 fps;
// vyšší strop = vyšší fps za šera, ale zrnitější obraz. Lze měnit za běhu přes /control.
#define CAM_GAINCEILING  3

// Hlídání minimální snímkové frekvence: když stream klesne pod CAM_MIN_FPS (auto expozice
// za šera), přepne se na pevnou expozici CAM_GUARD_AEC (max. 1200) + automatické zesílení;
// zpět na auto expozici, až je zesílení minimální. 0 = vypnuto. Za běhu: /control?var=min_fps
#define CAM_MIN_FPS      2
#define CAM_GUARD_AEC    1200

// Když se snímač nepodaří inicializovat, WiFi běží dál a ESP32 se restartuje až po
// této době (s), aby šlo zjistit stav přes /status a nahrát firmware přes /update
#define CAM_FAIL_RESTART_S 300

// Kolik po sobě jdoucích chyb kamery vede k restartu ESP32
#define CAM_MAX_ERRORS   20

// ---- Přisvětlovací LED (GPIO4) ----
// Režim: 0 = vypnuto, 1 = svítí jen když běží stream, 2 = svítí trvale
#define LED_MODE_DEFAULT        0
// Jas 0-255 (PWM). LED je velmi silná a hřeje, trvale max. ~80 (~30 %),
// vyšší jas ji při dlouhém svícení zničí.
#define LED_BRIGHTNESS_DEFAULT  40    // ~15 %
