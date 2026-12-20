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
  char buf[200];
  snprintf(buf, sizeof(buf),
           "{\"uptime\":%lu,\"heap\":%u,\"psram\":%u,\"stream_clients\":%d,"
           "\"wifi_stations\":%d,\"led_mode\":%d,\"led_brightness\":%d}\n",
           (unsigned long)(millis() / 1000), (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(),
           stream_clients.load(), WiFi.softAPgetStationNum(), led_mode, led_brightness);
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

static esp_err_t stream_handler(httpd_req_t *req) {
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

  httpd_uri_t index_uri = {"/", HTTP_GET, index_handler, nullptr};
  httpd_uri_t capture_uri = {"/capture", HTTP_GET, capture_handler, nullptr};
  httpd_uri_t status_uri = {"/status", HTTP_GET, status_handler, nullptr};
  httpd_uri_t led_uri = {"/led", HTTP_GET, led_handler, nullptr};
  if (httpd_start(&web_httpd, &config) == ESP_OK) {
    httpd_register_uri_handler(web_httpd, &index_uri);
    httpd_register_uri_handler(web_httpd, &capture_uri);
    httpd_register_uri_handler(web_httpd, &status_uri);
    httpd_register_uri_handler(web_httpd, &led_uri);
  }

  config.server_port = 81;
  config.ctrl_port = 32769;
  httpd_uri_t stream_uri = {"/stream", HTTP_GET, stream_handler, nullptr};
  if (httpd_start(&stream_httpd, &config) == ESP_OK) {
    httpd_register_uri_handler(stream_httpd, &stream_uri);
  }
}

static bool init_camera() {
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
  return true;
}

void setup() {
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);  // brownout reset vypnut (špičky při startu WiFi)

  Serial.begin(115200);
  Serial.println("\nESP32-CAM stream");

  pinMode(LED_STATUS_PIN, OUTPUT);
  digitalWrite(LED_STATUS_PIN, HIGH);

  led_init();

  if (!init_camera()) {
    delay(2000);
    ESP.restart();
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

// Watchdog: je-li připojen klient WiFi, ale přes AP_IDLE_RESTART_S nepřišel žádný
// HTTP požadavek ani neodešel snímek, WiFi/HTTP se nejspíš zasekly -> restart.
void loop() {
  delay(5000);
  uint32_t idle = (millis() - last_activity) / 1000;
  if (WiFi.softAPgetStationNum() > 0 && idle > AP_IDLE_RESTART_S) {
    Serial.printf("Watchdog: klient připojen, ale %lu s bez provozu, restartuji\n",
                  (unsigned long)idle);
    delay(100);
    ESP.restart();
  }
}
