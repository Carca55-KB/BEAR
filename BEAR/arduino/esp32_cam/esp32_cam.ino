/*
 * ============================================================
 *  BEAR — Telecamera Rover (ESP32-CAM AI-Thinker)
 * ============================================================
 *  Collegamento:  ESP32-CAM  ──POST──►  Sito BEAR (/api/camera)
 *                                         │
 *                                    l'overlay a schermo
 *                                    intero mostra il video
 *
 *  Come funziona:
 *   1. Si connette al WiFi
 *   2. Inizializza la fotocamera OV2640
 *   3. Ogni FRAME_MS cattura un frame JPEG e lo invia al sito
 *   4. Manda anche il heartbeat (compare come "ESP32-CAM" sul sito)
 *
 *  NOTA: ESP32-CAM usa quasi tutti i pin per la fotocamera:
 *  non è la scheda che pilota i motori (quella è l'altro ESP32).
 * ============================================================
 */

#include "esp_camera.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "secrets.h"   // WiFi SSID/password — file locale, NON su GitHub

// ============ CONFIGURAZIONE ============
const char* WIFI_SSID = WIFI_SSID_DEF;
const char* WIFI_PASS = WIFI_PASS_DEF;
const char* CAM_URL   = "https://bear-me0e.onrender.com/api/camera";
const char* HB_URL    = "https://bear-me0e.onrender.com/api/devices/heartbeat";
const char* DEVICE_NAME = "ESP32-CAM";

const unsigned long FRAME_MS   = 700;    // intervallo tra un frame e l'altro (~1.4 fps)
const unsigned long HB_INTERVAL = 5000;  // heartbeat ogni 5s

// ============ PIN OV2640 — modulo AI-Thinker ============
#define PWDN_GPIO_NUM     32
#define RESET_GPIO_NUM    -1
#define XCLK_GPIO_NUM      0
#define SIOD_GPIO_NUM     26
#define SIOC_GPIO_NUM     27
#define Y9_GPIO_NUM       35
#define Y8_GPIO_NUM       34
#define Y7_GPIO_NUM       33
#define Y6_GPIO_NUM       21
#define Y5_GPIO_NUM       19
#define Y4_GPIO_NUM       18
#define Y3_GPIO_NUM        5
#define Y2_GPIO_NUM        4
#define VSYNC_GPIO_NUM    25
#define HREF_GPIO_NUM     23
#define PCLK_GPIO_NUM     22
// NOTA: su alcune clone GPIO4 è sia LED flash sia D0 della camera:
// per sicurezza non lo tocchiamo


unsigned long lastFrame = 0;
unsigned long lastHb = 0;
int frameCount = 0;
int failCount = 0;

// --------------------------------------------------------
//  Setup fotocamera (con diagnosi e fallback)
// --------------------------------------------------------
bool initCamera() {
  // --- Diagnosi: cosa ha la scheda? ---
  Serial.printf("PSRAM: %s\n", psramFound() ? "TROVATA" : "ASSENTE");
  Serial.printf("Heap libero: %u byte\n", (unsigned)ESP.getFreeHeap());
  if (psramFound()) {
    Serial.printf("PSRAM size: %u byte\n", (unsigned)ESP.getFreePsram());
  }

  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer   = LEDC_TIMER_0;
  config.pin_d0       = Y2_GPIO_NUM;
  config.pin_d1       = Y3_GPIO_NUM;
  config.pin_d2       = Y4_GPIO_NUM;
  config.pin_d3       = Y5_GPIO_NUM;
  config.pin_d4       = Y6_GPIO_NUM;
  config.pin_d5       = Y7_GPIO_NUM;
  config.pin_d6       = Y8_GPIO_NUM;
  config.pin_d7       = Y9_GPIO_NUM;
  config.pin_xclk     = XCLK_GPIO_NUM;
  config.pin_pclk     = PCLK_GPIO_NUM;
  config.pin_vsync    = VSYNC_GPIO_NUM;
  config.pin_href     = HREF_GPIO_NUM;
  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn     = PWDN_GPIO_NUM;
  config.pin_reset    = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;
  config.fb_location  = CAMERA_FB_IN_PSRAM;
  config.grab_mode    = CAMERA_GRAB_WHEN_EMPTY;

  // 1° tentativo: impostazioni "sicure" (funzionano con PSRAM reale)
  if (psramFound()) {
    config.frame_size   = FRAMESIZE_QVGA;   // 320x240
    config.jpeg_quality = 12;
    config.fb_count     = 2;
  } else {
    config.frame_size   = FRAMESIZE_QQVGA;  // 160x120
    config.jpeg_quality = 15;
    config.fb_count     = 1;
    config.fb_location  = CAMERA_FB_IN_DRAM;
  }

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("1° tentativo fallito (0x%x) → riprovo minimale\n", err);

    // 2° tentativo: il più leggero possibile
    esp_camera_deinit();
    config.frame_size   = FRAMESIZE_QQVGA;
    config.jpeg_quality = 20;
    config.fb_count     = 1;
    config.fb_location  = CAMERA_FB_IN_DRAM;
    config.grab_mode    = CAMERA_GRAB_WHEN_EMPTY;
    err = esp_camera_init(&config);
  }

  if (err != ESP_OK) {
    Serial.printf("Errore init fotocamera: 0x%x\n", err);
    Serial.println("→ Controlla: alimentazione 5V stabile, cavo USB corto,");
    Serial.println("  cavo piatto della camera ben inserito (faccia verso il chip).");
    return false;
  }

  // Regolazioni base
  sensor_t *s = esp_camera_sensor_get();
  if (s) {
    s->set_framesize(s, FRAMESIZE_QVGA);
    s->set_brightness(s, 0);    // -2 .. 2
    s->set_contrast(s, 0);
  }
  Serial.println("Fotocamera inizializzata OK");
  return true;
}

// --------------------------------------------------------
//  Invia un frame JPEG al sito
// --------------------------------------------------------
void sendFrame() {
  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) {
    Serial.println("Frame non disponibile!");
    failCount++;
    return;
  }

  if (WiFi.status() != WL_CONNECTED) {
    esp_camera_fb_return(fb);
    return;
  }

  WiFiClientSecure client;
  client.setInsecure();          // accetta il certificato HTTPS di Render

  HTTPClient http;
  if (http.begin(client, CAM_URL)) {
    http.addHeader("Content-Type", "image/jpeg");
    int code = http.POST(fb->buf, fb->len);   // invia i byte grezzi JPEG
    if (code == 200 || code == 201) {
      frameCount++;
      if (frameCount % 10 == 0) {
        Serial.printf("Frame inviati: %d (%d bytes)\n", frameCount, fb->len);
      }
    } else {
      Serial.printf("Errore invio frame: %d\n", code);
      failCount++;
    }
    http.end();
  }
  esp_camera_fb_return(fb);   // SEMPRE restituire il buffer!
}

// --------------------------------------------------------
//  Heartbeat: annuncia che la telecamera è viva
// --------------------------------------------------------
void sendHeartbeat() {
  if (WiFi.status() != WL_CONNECTED) return;

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient http;
  if (!http.begin(client, HB_URL)) return;
  http.addHeader("Content-Type", "application/json");

  String body = "{\"name\":\"" + String(DEVICE_NAME) +
                "\",\"ip\":\"" + WiFi.localIP().toString() + "\"}";
  http.POST(body);
  http.end();
}

// --------------------------------------------------------
//  SETUP
// --------------------------------------------------------
void setup() {
  Serial.begin(115200);
  Serial.println("\nBEAR ESP32-CAM — avvio...");

  // (niente LED: su ESP32-CAM i pin LED sono usati dalla fotocamera)

  // WiFi
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("Connessione WiFi");
  unsigned long t = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t < 20000) {
    delay(500);
    Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("\nConnesso! IP: ");
    Serial.println(WiFi.localIP());
  } else {
    Serial.println("\nWiFi non connesso!");
  }

  // Fotocamera
  if (initCamera()) {
    Serial.println("Fotocamera pronta.");
  } else {
    Serial.println("FALLITO init fotocamera!");
  }

  sendHeartbeat();
  lastHb = millis();
}

// --------------------------------------------------------
//  LOOP
// --------------------------------------------------------
void loop() {
  // Riconnessione WiFi
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    delay(5000);
    return;
  }

  // Invio frame periodico
  if (millis() - lastFrame >= FRAME_MS) {
    lastFrame = millis();
    sendFrame();
  }

  // Heartbeat
  if (millis() - lastHb >= HB_INTERVAL) {
    lastHb = millis();
    sendHeartbeat();
  }
}
