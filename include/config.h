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

// Kolik po sobě jdoucích chyb kamery vede k restartu ESP32
#define CAM_MAX_ERRORS   20

// ---- Přisvětlovací LED (GPIO4) ----
// Režim: 0 = vypnuto, 1 = svítí jen když běží stream, 2 = svítí trvale
#define LED_MODE_DEFAULT        0
// Jas 0-255 (PWM). LED je velmi silná a hřeje, trvale max. ~80 (~30 %),
// vyšší jas ji při dlouhém svícení zničí.
#define LED_BRIGHTNESS_DEFAULT  40    // ~15 %
