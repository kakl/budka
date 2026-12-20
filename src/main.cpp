// ESP32-CAM (AI-Thinker): WiFi AP + MJPEG stream
//   http://192.168.4.1/          – náhled v prohlížeči
//   http://192.168.4.1/capture   – jeden JPEG snímek
//   http://192.168.4.1:81/stream – MJPEG stream (pro mpv/ffplay)

#include <Arduino.h>
#include <atomic>
#include <WiFi.h>
#include "esp_camera.h"
#include "esp_http_server.h"
#include "driver/ledc.h"
#include <Preferences.h>
#include <Update.h>
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"
#include "config.h"

// ---- Piny AI-Thinker ESP32-CAM ----
#define PWDN_GPIO_NUM     32
#define RESET_GPIO_NUM    -1
#define XCLK_GPIO_NUM      0
#define SIOD_GPIO_NUM     26
#define SIOC_GPIO_NUM     27
#define Y9_GPIO_NUM       35
#define Y8_GPIO_NUM       34
#define Y7_GPIO_NUM       39
#define Y6_GPIO_NUM       36
#define Y5_GPIO_NUM       21
#define Y4_GPIO_NUM       19
#define Y3_GPIO_NUM       18
#define Y2_GPIO_NUM        5
#define VSYNC_GPIO_NUM    25
#define HREF_GPIO_NUM     23
#define PCLK_GPIO_NUM     22

#define LED_STATUS_PIN    33   // červená LED na zadní straně, aktivní v nule
#define LED_FLASH_PIN      4   // bílá blesková LED

#define PART_BOUNDARY "123456789000000000000987654321"
static const char *STREAM_CONTENT_TYPE =
    "multipart/x-mixed-replace;boundary=" PART_BOUNDARY;
static const char *STREAM_BOUNDARY = "\r\n--" PART_BOUNDARY "\r\n";
static const char *STREAM_PART =
    "Content-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n";

static httpd_handle_t web_httpd = nullptr;
static httpd_handle_t stream_httpd = nullptr;
static std::atomic<int> cam_errors{0};
static std::atomic<int> stream_clients{0};
// čas posledního obslouženého HTTP požadavku / odeslaného snímku (pro watchdog)
static std::atomic<uint32_t> last_activity{0};
static inline void touch() { last_activity = millis(); }
static std::atomic<uint32_t> frames_sent{0};
static float stream_fps = 0;
static bool cam_ok = false;         // snímač inicializován
static int min_fps = CAM_MIN_FPS;
static bool guard_active = false;   // hlídání fps přepnulo na pevnou expozici

// ---- Přisvětlovací LED: PWM přes LEDC timer 1 / kanál 2 (kamera používá timer 0 / kanál 0)
#define LED_LEDC_TIMER   LEDC_TIMER_1
#define LED_LEDC_CHANNEL LEDC_CHANNEL_2
static Preferences prefs;
static int led_mode = LED_MODE_DEFAULT;
static int led_brightness = LED_BRIGHTNESS_DEFAULT;

static void led_apply() {
  bool on = led_mode == 2 || (led_mode == 1 && stream_clients > 0);
  ledc_set_duty(LEDC_LOW_SPEED_MODE, LED_LEDC_CHANNEL, on ? led_brightness : 0);
  ledc_update_duty(LEDC_LOW_SPEED_MODE, LED_LEDC_CHANNEL);
}

static void led_init() {
  ledc_timer_config_t t = {};
  t.speed_mode = LEDC_LOW_SPEED_MODE;
  t.duty_resolution = LEDC_TIMER_8_BIT;
  t.timer_num = LED_LEDC_TIMER;
  t.freq_hz = 5000;
  t.clk_cfg = LEDC_AUTO_CLK;
  ledc_timer_config(&t);

  ledc_channel_config_t c = {};
  c.gpio_num = LED_FLASH_PIN;
  c.speed_mode = LEDC_LOW_SPEED_MODE;
  c.channel = LED_LEDC_CHANNEL;
  c.timer_sel = LED_LEDC_TIMER;
  c.duty = 0;
  ledc_channel_config(&c);

  prefs.begin("cam", false);
  led_mode = prefs.getInt("led_mode", LED_MODE_DEFAULT);
  led_brightness = prefs.getInt("led_bright", LED_BRIGHTNESS_DEFAULT);
  led_apply();
}

static camera_fb_t *grab_frame() {
  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) {
    if (++cam_errors >= CAM_MAX_ERRORS) {
      Serial.println("Kamera opakovaně selhává, restartuji...");
      delay(100);
      ESP.restart();
    }
    return nullptr;
  }
  cam_errors = 0;
  return fb;
}

static esp_err_t index_handler(httpd_req_t *req) {
  touch();
  static const char html[] =
      "<!DOCTYPE html><html><head><meta charset='utf-8'>"
      "<meta name='viewport' content='width=device-width,initial-scale=1'>"
      "<title>ESP32-CAM</title>"
      "<style>body{margin:0;background:#000;display:flex;justify-content:center;"
      "align-items:center;height:100vh}img{max-width:100%;max-height:100%}</style>"
      "</head><body><img id='s'><script>"
      "document.getElementById('s').src='http://'+location.hostname+':81/stream';"
      "</script></body></html>";
  httpd_resp_set_type(req, "text/html");
  return httpd_resp_send(req, html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t capture_handler(httpd_req_t *req) {
  touch();
  if (!cam_ok) {
    httpd_resp_set_status(req, "503 Service Unavailable");
    return httpd_resp_sendstr(req, "kamera neinicializovana\n");
  }
  camera_fb_t *fb = grab_frame();
  if (!fb) {
    httpd_resp_send_500(req);
    return ESP_FAIL;
  }
  httpd_resp_set_type(req, "image/jpeg");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  esp_err_t res = httpd_resp_send(req, (const char *)fb->buf, fb->len);
  esp_camera_fb_return(fb);
  return res;
}

static esp_err_t send_status(httpd_req_t *req) {
  touch();
  char buf[440];
  if (!cam_ok) {
    snprintf(buf, sizeof(buf),
             "{\"uptime\":%lu,\"heap\":%u,\"camera\":\"CHYBA\",\"wifi_stations\":%d}\n",
             (unsigned long)(millis() / 1000), (unsigned)ESP.getFreeHeap(), WiFi.softAPgetStationNum());
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
  }
  sensor_t *s = esp_camera_sensor_get();
  snprintf(buf, sizeof(buf),
           "{\"uptime\":%lu,\"heap\":%u,\"psram\":%u,\"stream_clients\":%d,"
           "\"wifi_stations\":%d,\"fps\":%.1f,\"min_fps\":%d,\"fps_guard\":%d,\"gain_reg\":%d,\"led_mode\":%d,\"led_brightness\":%d,"
           "\"gainceiling\":%d,\"aec\":%d,\"aec2\":%d,\"aec_value\":%d,\"ae_level\":%d,"
           "\"agc\":%d,\"agc_gain\":%d,\"brightness\":%d,\"contrast\":%d,"
           "\"saturation\":%d,\"quality\":%d,\"vflip\":%d,\"hmirror\":%d}\n",
           (unsigned long)(millis() / 1000), (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(),
           stream_clients.load(), WiFi.softAPgetStationNum(), stream_fps, min_fps, guard_active ? 1 : 0,
           s->get_reg(s, 0x100, 0xFF), led_mode, led_brightness,
           s->status.gainceiling, s->status.aec, s->status.aec2, s->status.aec_value,
           s->status.ae_level, s->status.agc, s->status.agc_gain, s->status.brightness,
           s->status.contrast, s->status.saturation, s->status.quality, s->status.vflip,
           s->status.hmirror);
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t status_handler(httpd_req_t *req) { return send_status(req); }

// /led?mode=0|1|2&brightness=0..255  (parametry jsou volitelné, nastavení se uloží)
static esp_err_t led_handler(httpd_req_t *req) {
  char query[64], val[8];
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
    if (httpd_query_key_value(query, "mode", val, sizeof(val)) == ESP_OK) {
      int m = atoi(val);
      if (m >= 0 && m <= 2) led_mode = m;
    }
    if (httpd_query_key_value(query, "brightness", val, sizeof(val)) == ESP_OK) {
      led_brightness = constrain(atoi(val), 0, 255);
    }
    prefs.putInt("led_mode", led_mode);
    prefs.putInt("led_bright", led_brightness);
    led_apply();
  }
  return send_status(req);
}

// ---- Nastavení snímače za běhu: /control?var=<název>&val=<číslo>, ukládá se do NVS
struct CamCtl {
  const char *name;
  int (*apply)(sensor_t *, int);
};
static const CamCtl cam_ctls[] = {
  {"gainceiling", [](sensor_t *s, int v) { return s->set_gainceiling(s, (gainceiling_t)constrain(v, 0, 6)); }},
  {"aec",         [](sensor_t *s, int v) { return s->set_exposure_ctrl(s, v); }},
  {"aec2",        [](sensor_t *s, int v) { return s->set_aec2(s, v); }},
  {"aec_value",   [](sensor_t *s, int v) { return s->set_aec_value(s, constrain(v, 0, 1200)); }},
  {"ae_level",    [](sensor_t *s, int v) { return s->set_ae_level(s, constrain(v, -2, 2)); }},
  {"agc",         [](sensor_t *s, int v) { return s->set_gain_ctrl(s, v); }},
  {"agc_gain",    [](sensor_t *s, int v) { return s->set_agc_gain(s, constrain(v, 0, 30)); }},
  {"brightness",  [](sensor_t *s, int v) { return s->set_brightness(s, constrain(v, -2, 2)); }},
  {"contrast",    [](sensor_t *s, int v) { return s->set_contrast(s, constrain(v, -2, 2)); }},
  {"saturation",  [](sensor_t *s, int v) { return s->set_saturation(s, constrain(v, -2, 2)); }},
  {"quality",     [](sensor_t *s, int v) { return s->set_quality(s, constrain(v, 4, 63)); }},
  {"vflip",       [](sensor_t *s, int v) { return s->set_vflip(s, v); }},
  {"hmirror",     [](sensor_t *s, int v) { return s->set_hmirror(s, v); }},
};

// uložená nastavení snímače (klíč "c_<název>") aplikovat po startu
static void cam_apply_saved() {
  sensor_t *s = esp_camera_sensor_get();
  min_fps = prefs.getInt("min_fps", CAM_MIN_FPS);
  for (const auto &c : cam_ctls) {
    String key = String("c_") + c.name;
    key = key.substring(0, 15);
    if (prefs.isKey(key.c_str())) c.apply(s, prefs.getInt(key.c_str()));
  }
}

static esp_err_t control_handler(httpd_req_t *req) {
  touch();
  if (!cam_ok) {
    httpd_resp_set_status(req, "503 Service Unavailable");
    return httpd_resp_sendstr(req, "kamera neinicializovana\n");
  }
  char query[96], var[24], val[12];
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
      httpd_query_key_value(query, "var", var, sizeof(var)) != ESP_OK) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "pouziti: /control?var=gainceiling&val=3 nebo /control?var=reset");
    return ESP_FAIL;
  }
  if (strcmp(var, "min_fps") == 0 && httpd_query_key_value(query, "val", val, sizeof(val)) == ESP_OK) {
    min_fps = constrain(atoi(val), 0, 25);
    prefs.putInt("min_fps", min_fps);
    return send_status(req);
  }
  if (strcmp(var, "reset") == 0) {   // smazat uložená nastavení snímače, platí po restartu
    prefs.remove("min_fps");
    for (const auto &c : cam_ctls) {
      String key = (String("c_") + c.name).substring(0, 15);
      prefs.remove(key.c_str());
    }
    return send_status(req);
  }
  if (httpd_query_key_value(query, "val", val, sizeof(val)) != ESP_OK) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "chybi val");
    return ESP_FAIL;
  }
  int v = atoi(val);
  for (const auto &c : cam_ctls) {
    if (strcmp(var, c.name) == 0) {
      if (c.apply(esp_camera_sensor_get(), v) != 0) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
      }
      prefs.putInt((String("c_") + c.name).substring(0, 15).c_str(), v);
      if (strcmp(c.name, "aec") == 0 || strcmp(c.name, "aec_value") == 0) guard_active = false;
      return send_status(req);
    }
  }
  httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "neznama promenna");
  return ESP_FAIL;
}

// ---- Nahrání firmwaru přes WiFi:  curl --data-binary @firmware.bin http://192.168.4.1/update
static esp_err_t update_handler(httpd_req_t *req) {
  touch();
  size_t total = req->content_len;
  if (total == 0 || !Update.begin(total)) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Update.begin selhal (prazdna data nebo prilis velky soubor)");
    return ESP_FAIL;
  }
  Serial.printf("OTA: přijímám %u B\n", (unsigned)total);
  static char buf[4096];
  size_t received = 0;
  while (received < total) {
    int r = httpd_req_recv(req, buf, sizeof(buf));
    if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
    if (r <= 0) {
      Update.abort();
      Serial.println("OTA: přenos přerušen");
      return ESP_FAIL;
    }
    if (Update.write((uint8_t *)buf, r) != (size_t)r) {
      Update.abort();
      httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "zapis do flash selhal");
      return ESP_FAIL;
    }
    received += r;
    touch();
  }
  if (!Update.end(true)) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, Update.errorString());
    return ESP_FAIL;
  }
  httpd_resp_sendstr(req, "OK, restartuji\n");
  Serial.println("OTA: hotovo, restartuji");
  delay(500);
  ESP.restart();
  return ESP_OK;
}

static esp_err_t stream_handler(httpd_req_t *req) {
  if (!cam_ok) {
    httpd_resp_set_status(req, "503 Service Unavailable");
    return httpd_resp_sendstr(req, "kamera neinicializovana\n");
  }
  esp_err_t res = httpd_resp_set_type(req, STREAM_CONTENT_TYPE);
  if (res != ESP_OK) return res;
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");

  char part_buf[64];
  Serial.println("Stream: klient připojen");
  stream_clients++;
  led_apply();
  digitalWrite(LED_STATUS_PIN, LOW);

  while (true) {
    camera_fb_t *fb = grab_frame();
    if (!fb) {
      delay(10);
      continue;
    }
    size_t hlen = snprintf(part_buf, sizeof(part_buf), STREAM_PART, fb->len);
    res = httpd_resp_send_chunk(req, STREAM_BOUNDARY, strlen(STREAM_BOUNDARY));
    if (res == ESP_OK) res = httpd_resp_send_chunk(req, part_buf, hlen);
    if (res == ESP_OK)
      res = httpd_resp_send_chunk(req, (const char *)fb->buf, fb->len);
    esp_camera_fb_return(fb);
    if (res != ESP_OK) break;
    touch();
    frames_sent++;
  }

  Serial.printf("Stream: klient odpojen (%s)\n", esp_err_to_name(res));
  stream_clients--;
  led_apply();
  if (stream_clients == 0) digitalWrite(LED_STATUS_PIN, HIGH);
  return res;
}

static void start_servers() {
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = 80;
  config.ctrl_port = 32768;
  config.lru_purge_enable = true;
  config.recv_wait_timeout = 15;   // OTA přes pomalejší WiFi
  config.max_uri_handlers = 12;

  httpd_uri_t index_uri = {"/", HTTP_GET, index_handler, nullptr};
  httpd_uri_t capture_uri = {"/capture", HTTP_GET, capture_handler, nullptr};
  httpd_uri_t status_uri = {"/status", HTTP_GET, status_handler, nullptr};
  httpd_uri_t led_uri = {"/led", HTTP_GET, led_handler, nullptr};
  httpd_uri_t control_uri = {"/control", HTTP_GET, control_handler, nullptr};
  httpd_uri_t update_uri = {"/update", HTTP_POST, update_handler, nullptr};
  if (httpd_start(&web_httpd, &config) == ESP_OK) {
    httpd_register_uri_handler(web_httpd, &index_uri);
    httpd_register_uri_handler(web_httpd, &capture_uri);
    httpd_register_uri_handler(web_httpd, &status_uri);
    httpd_register_uri_handler(web_httpd, &led_uri);
    httpd_register_uri_handler(web_httpd, &control_uri);
    httpd_register_uri_handler(web_httpd, &update_uri);
  }

  config.server_port = 81;
  config.ctrl_port = 32769;
  httpd_uri_t stream_uri = {"/stream", HTTP_GET, stream_handler, nullptr};
  if (httpd_start(&stream_httpd, &config) == ESP_OK) {
    httpd_register_uri_handler(stream_httpd, &stream_uri);
  }
}

static bool init_camera() {
  // Softwarový restart ESP32 snímač neresetuje: vypnout a zapnout ho přes PWDN
  pinMode(PWDN_GPIO_NUM, OUTPUT);
  digitalWrite(PWDN_GPIO_NUM, HIGH);
  delay(200);
  digitalWrite(PWDN_GPIO_NUM, LOW);
  delay(200);

  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_0;
  c.ledc_timer = LEDC_TIMER_0;
  c.pin_d0 = Y2_GPIO_NUM;
  c.pin_d1 = Y3_GPIO_NUM;
  c.pin_d2 = Y4_GPIO_NUM;
  c.pin_d3 = Y5_GPIO_NUM;
  c.pin_d4 = Y6_GPIO_NUM;
  c.pin_d5 = Y7_GPIO_NUM;
  c.pin_d6 = Y8_GPIO_NUM;
  c.pin_d7 = Y9_GPIO_NUM;
  c.pin_xclk = XCLK_GPIO_NUM;
  c.pin_pclk = PCLK_GPIO_NUM;
  c.pin_vsync = VSYNC_GPIO_NUM;
  c.pin_href = HREF_GPIO_NUM;
  c.pin_sccb_sda = SIOD_GPIO_NUM;
  c.pin_sccb_scl = SIOC_GPIO_NUM;
  c.pin_pwdn = PWDN_GPIO_NUM;
  c.pin_reset = RESET_GPIO_NUM;
  c.xclk_freq_hz = 20000000;
  c.pixel_format = PIXFORMAT_JPEG;
  c.frame_size = CAM_FRAMESIZE;
  c.jpeg_quality = CAM_JPEG_QUALITY;
  c.fb_count = CAM_FB_COUNT;
  c.fb_location = CAMERA_FB_IN_PSRAM;
  c.grab_mode = CAMERA_GRAB_LATEST;   // vždy nejčerstvější snímek = nízké zpoždění

  if (!psramFound()) {
    Serial.println("PSRAM nenalezena, snižuji rozlišení na VGA");
    c.frame_size = FRAMESIZE_VGA;
    c.fb_count = 1;
    c.fb_location = CAMERA_FB_IN_DRAM;
    c.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
  }

  esp_err_t err = esp_camera_init(&c);
  if (err != ESP_OK) {
    Serial.printf("Chyba inicializace kamery 0x%x\n", err);
    return false;
  }
  sensor_t *s = esp_camera_sensor_get();
  s->set_vflip(s, CAM_VFLIP);
  s->set_hmirror(s, CAM_HMIRROR);
  s->set_gainceiling(s, (gainceiling_t)CAM_GAINCEILING);
  return true;
}

void setup() {
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);  // brownout reset vypnut (špičky při startu WiFi)

  Serial.begin(115200);
  Serial.println("\nESP32-CAM stream");

  pinMode(LED_STATUS_PIN, OUTPUT);
  digitalWrite(LED_STATUS_PIN, HIGH);

  led_init();

  cam_ok = init_camera();
  if (!cam_ok) {
    Serial.println("Druhý pokus o inicializaci kamery...");
    delay(1000);
    cam_ok = init_camera();
  }
  if (cam_ok) {
    cam_apply_saved();
  } else {
    // WiFi a /status, /update poběží dál; restart až za CAM_FAIL_RESTART_S
    Serial.println("Kamera nefunguje, běží jen WiFi (/status, /update)");
  }

  WiFi.mode(WIFI_AP);
  WiFi.softAPConfig(IPAddress(AP_IP), IPAddress(AP_IP), IPAddress(AP_MASK));
  WiFi.softAP(AP_SSID, AP_PASSWORD, AP_CHANNEL, 0, AP_MAX_CONN);
  WiFi.setSleep(false);
  // 20 MHz kanál: odolnější proti rušení a větší dosah než výchozích 40 MHz
  if (!WiFi.softAPbandwidth(WIFI_BW20)) Serial.println("Nelze nastavit HT20");

  Serial.printf("AP \"%s\" běží, IP %s\n", AP_SSID,
                WiFi.softAPIP().toString().c_str());
  Serial.printf("Stream: http://%s:81/stream\n",
                WiFi.softAPIP().toString().c_str());

  touch();
  start_servers();
}

// Hlídání minimální fps. OV2640 při auto expozici za šera prodlužuje snímek až na ~1 fps.
// Registr 0x100 = GAIN v bance senzoru (zesílení 1x..32x, 0x00..0xFF).
static void fps_guard() {
  static int bright_count = 0, low_count = 0;
  if (!cam_ok || min_fps <= 0 || stream_clients == 0) { low_count = 0; return; }
  sensor_t *s = esp_camera_sensor_get();
  if (!guard_active) {
    // dvě nízká měření po sobě: první interval po startu streamu bývá neúplný
    low_count = (s->status.aec && stream_fps < min_fps) ? low_count + 1 : 0;
    if (low_count >= 2) {
      low_count = 0;
      Serial.printf("FPS %.1f < %d: pevná expozice %d + auto zesílení\n", stream_fps, min_fps, CAM_GUARD_AEC);
      s->set_exposure_ctrl(s, 0);
      s->set_aec_value(s, CAM_GUARD_AEC);
      s->set_gain_ctrl(s, 1);
      guard_active = true;
      bright_count = 0;
    }
  } else {
    int gain = s->get_reg(s, 0x100, 0xFF);
    bright_count = (gain >= 0 && gain < 0x04) ? bright_count + 1 : 0;
    if (bright_count >= 6) {   // ~30 s minimálního zesílení -> dost světla
      Serial.println("Dost světla: zpět automatická expozice");
      s->set_exposure_ctrl(s, 1);
      guard_active = false;
    }
  }
}

// Watchdog: je-li připojen klient WiFi, ale přes AP_IDLE_RESTART_S nepřišel žádný
// HTTP požadavek ani neodešel snímek, WiFi/HTTP se nejspíš zasekly -> restart.
void loop() {
  static uint32_t last_frames = 0, last_ms = 0;
  delay(5000);
  uint32_t now = millis(), f = frames_sent;
  if (last_ms) stream_fps = (f - last_frames) * 1000.0f / (now - last_ms);
  last_frames = f;
  last_ms = now;
  fps_guard();
  if (!cam_ok && millis() / 1000 > CAM_FAIL_RESTART_S) {
    Serial.println("Kamera nefunguje, restartuji");
    delay(100);
    ESP.restart();
  }
  uint32_t idle = (millis() - last_activity) / 1000;
  if (WiFi.softAPgetStationNum() > 0 && idle > AP_IDLE_RESTART_S) {
    Serial.printf("Watchdog: klient připojen, ale %lu s bez provozu, restartuji\n",
                  (unsigned long)idle);
    delay(100);
    ESP.restart();
  }
}
