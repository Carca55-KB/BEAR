/*
 * ============================================================
 *  BEAR — Telecamera Rover (ESP32-CAM AI-Thinker)
 * ============================================================
 *  Collegamento:  ESP32-CAM  ──POST──►  Sito BEAR (/api/camera)
 *                                         │
 *                                    l'overlay a schermo
 *                                    intero mostra il video
 *
 *  Come funziona (OTTIMIZZATO per fluidità):
 *   1. Si connette al WiFi
 *   2. Inizializza la fotocamera OV2640
 *   3. loop()    → CATTURA i frame e li mette in coda (non blocca)
 *   4. senderTask→ INVIA i frame al sito (blocca solo lui)
 *   → cattura e invio sono SOVRAPPOSTI: la rete non ferma il video
 *
 *  UNA SOLA connessione TLS per tutto:
 *   - frame JPEG         (POST /api/camera?name=..&ip=..)
 *   - presenza dispositivo (viaggia nei query string)
 *   - livello torcia     (torna nella risposta JSON del frame)
 *   → niente heartbeat separato, niente polling LED
 *
 *  NOTA: ESP32-CAM usa quasi tutti i pin per la fotocamera:
 *  non è la scheda che pilota i motori (quella è l'altro ESP32).
 * ============================================================
 */

#include "esp_camera.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "secrets.h"   // WiFi SSID/password — file locale, NON su GitHub

// ============ CONFIGURAZIONE ============
const char* WIFI_SSID = WIFI_SSID_DEF;
const char* WIFI_PASS = WIFI_PASS_DEF;
const char* CAM_HOST  = "https://bear-me0e.onrender.com";
const char* DEVICE_NAME = "ESP32-CAM";

// intervallo cattura: la rete NON blocca più il loop, quindi
// possiamo essere aggressivi (il limite diventa la banda)
const unsigned long FRAME_MS = 120;    // ~8.3 fps di cattura

// ============ PIN OV2640 — modulo AI-Thinker ============
// VALORI COPIATI da camera_pins.h dell'esempio ufficiale
// (packages/esp32/.../CameraWebServer) — sono quelli che
// funzionano su questa scheda!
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
// NOTA: GPIO4 è il flash LED (usato dalla torcia)

// ============ TORCIA (GPIO4, PWM via LEDC) ============
#define TORCIA_GPIO       4
#define TORCIA_FREQ     5000          // PWM 5 kHz
#define TORCIA_BITS        8          // duty 0-255
#define TORCIA_RAMP_MS    15          // dissolvenza: passo ogni 15ms

unsigned long lastFrame = 0;
int frameCount = 0;
int failCount = 0;

// Torcia: target aggiornato dal senderTask (dalla risposta del server),
// attuale fatto scivolare dal loop con una dissolvenza
volatile int ledTarget = 0;
int ledCurrent = 0;
unsigned long lastLedRamp = 0;

// Coda frame: loop() cattura, senderTask invia
QueueHandle_t frameQueue = nullptr;

// Connessione HTTPS PERSISTENTE (usata SOLO dal senderTask):
// handshake TLS fatto una volta, poi riusato per tutti i frame
WiFiClientSecure camClient;
HTTPClient camHttp;
bool camHttpReady = false;
String camUrl;                        // costruita all'avvio (con IP)

// --------------------------------------------------------
//  Setup fotocamera
// --------------------------------------------------------
bool initCamera() {
  Serial.printf("PSRAM: %s (%u byte)\n",
                psramFound() ? "TROVATA" : "ASSENTE",
                (unsigned)ESP.getFreePsram());
  Serial.printf("Heap libero: %u byte\n", (unsigned)ESP.getFreeHeap());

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
  config.jpeg_quality = 12;      // più nitido (4 min .. 63 max)
  config.fb_count     = 1;
  config.jpeg_buffer_size = 0;
  config.grab_mode    = CAMERA_GRAB_WHEN_EMPTY;
  config.fb_location  = CAMERA_FB_IN_PSRAM;
  config.frame_size   = FRAMESIZE_UXGA;   // buffer grande iniziale (serve con PSRAM)

  if (psramFound()) {
    // 3 buffer: 1 in uso dal sender, 1 in coda, 1 per la camera
    // → la cattura non si ferma mai aspettando
    config.fb_count     = 3;
    config.grab_mode    = CAMERA_GRAB_LATEST;
  } else {
    config.frame_size   = FRAMESIZE_SVGA;
    config.fb_location  = CAMERA_FB_IN_DRAM;
    config.fb_count     = 1;
  }

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("Camera init failed with error 0x%x\n", err);
    return false;
  }

  // VGA 640x480: coincide con la larghezza del riquadro nel sito
  // → niente ingrandimento, immagine nitida "al vero"
  sensor_t *s = esp_camera_sensor_get();
  if (s) {
    s->set_framesize(s, FRAMESIZE_VGA);
  }
  Serial.println("Fotocamera inizializzata OK (VGA 640x480)");
  return true;
}

// --------------------------------------------------------
//  Connessione al sito (solo senderTask la usa)
// --------------------------------------------------------
bool ensureCamHttp() {
  if (WiFi.status() != WL_CONNECTED) {
    camHttpReady = false;
    return false;
  }
  if (camHttpReady) return true;

  // URL con nome/IP: il server aggiorna la lista dispositivi
  // da qui → niente heartbeat separato
  camUrl = String(CAM_HOST) + "/api/camera?name=" + DEVICE_NAME +
           "&ip=" + WiFi.localIP().toString();

  camClient.setInsecure();            // accetta il certificato di Render
  if (!camHttp.begin(camClient, camUrl)) return false;
  camHttp.addHeader("Content-Type", "image/jpeg");
  camHttp.setConnectTimeout(5000);
  camHttp.setTimeout(5000);
  camHttpReady = true;
  Serial.println("Connessione camera aperta (TLS ok)");
  return true;
}

// --------------------------------------------------------
//  SENDER TASK: invia i frame senza bloccare la cattura
// --------------------------------------------------------
void senderTask(void*) {
  camera_fb_t *fb = nullptr;

  for (;;) {
    // Aspetta un frame dalla coda (si blocca solo lui)
    if (xQueueReceive(frameQueue, &fb, portMAX_DELAY) != pdTRUE || fb == nullptr) {
      continue;
    }

    if (!ensureCamHttp()) {
      esp_camera_fb_return(fb);
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }

    int code = camHttp.POST(fb->buf, fb->len);   // byte grezzi JPEG
    if (code == 200 || code == 201) {
      // La risposta contiene il livello torcia aggiornato:
      // {"ok":true,"bytes":123,"led":64}
      String resp = camHttp.getString();
      int i = resp.indexOf("\"led\"");
      if (i >= 0) {
        i = resp.indexOf(':', i);
        if (i >= 0) {
          int lvl = resp.substring(i + 1).toInt();
          if (lvl < 0) lvl = 0;
          if (lvl > 255) lvl = 255;
          ledTarget = lvl;
        }
      }
      frameCount++;
      if (frameCount % 30 == 0) {
        Serial.printf("Frame inviati: %d (%d bytes)\n", frameCount, fb->len);
      }
    } else {
      // Connessione rotta: la riapriamo al prossimo frame
      Serial.printf("Errore invio frame: %d → riconnessione\n", code);
      camHttp.end();
      camHttpReady = false;
      failCount++;
    }
    esp_camera_fb_return(fb);   // SEMPRE restituire il buffer!
    fb = nullptr;
  }
}

// --------------------------------------------------------
//  SETUP
// --------------------------------------------------------
void setup() {
  Serial.begin(115200);
  // Debug spento: la libreria camera loggherebbe ogni frame
  Serial.setDebugOutput(false);
  Serial.println("\nBEAR ESP32-CAM — avvio...");

  // 1) PRIMA la fotocamera (heap pulito, prima del WiFi)
  if (initCamera()) {
    sensor_t *s = esp_camera_sensor_get();
    if (s) {
      Serial.printf("Sensore PID: 0x%x (0x26=OV2640, 0x30=OV3660)\n",
                    (unsigned)s->id.PID);
    }
  } else {
    Serial.println("FALLITO init fotocamera!");
  }

  // 2) POI il WiFi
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
    WiFi.setSleep(false);        // niente sleep = frame più regolari
  } else {
    Serial.println("\nWiFi non connesso!");
  }

  // 3) Coda + task di invio (la cattura non bloccherà più)
  frameQueue = xQueueCreate(1, sizeof(camera_fb_t*));
  xTaskCreate(senderTask, "sender", 12288, nullptr, 2, nullptr);

  // 4) Torcia: PWM sul pin del flash LED
  if (ledcAttach(TORCIA_GPIO, TORCIA_FREQ, TORCIA_BITS)) {
    ledcWrite(TORCIA_GPIO, 0);      // spenta all'avvio
    Serial.println("Torcia pronta (GPIO4).");
  } else {
    Serial.println("ATTENZIONE: PWM torcia non inizializzato.");
  }

  Serial.println("Pronto: cattura + invio asincrono.");
}

// --------------------------------------------------------
//  LOOP — solo cattura + dissolvenza torcia (mai bloccante)
// --------------------------------------------------------
void loop() {
  // Riconnessione WiFi
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    delay(5000);
    return;
  }

  // Cattura frame e lo mette in coda (non aspetta la rete!)
  if (millis() - lastFrame >= FRAME_MS) {
    lastFrame = millis();
    camera_fb_t *fb = esp_camera_fb_get();
    if (fb) {
      camera_fb_t *old = nullptr;
      // Coda piena → scarta il PIÙ VECCHIO (prevale il frame nuovo:
      // così se la rete rallenta il video resta reale, senza ritardo)
      if (xQueueReceive(frameQueue, &old, 0) == pdTRUE && old) {
        esp_camera_fb_return(old);
      }
      xQueueSend(frameQueue, &fb, 0);
    }
    // se fb == NULL: la camera non ha ancora un frame pronto, riprova
  }

  // Dissolvenza torcia verso il livello voluto dal sito
  if (ledCurrent != ledTarget && millis() - lastLedRamp >= TORCIA_RAMP_MS) {
    lastLedRamp = millis();
    int diff = (int)ledTarget - ledCurrent;
    int step = abs(diff) / 4;               // avvicinamento proporzionale
    if (step < 1) step = 1;                 // almeno 1 → mai bloccato
    ledCurrent += (diff > 0) ? step : -step;
    ledcWrite(TORCIA_GPIO, ledCurrent);
  }
}
