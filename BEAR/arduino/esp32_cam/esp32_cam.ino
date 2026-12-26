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
const char* LED_URL   = "https://bear-me0e.onrender.com/api/camera/led";
const char* HB_URL    = "https://bear-me0e.onrender.com/api/devices/heartbeat";
const char* DEVICE_NAME = "ESP32-CAM";

const unsigned long FRAME_MS   = 250;    // intervallo tra un frame e l'altro (~4 fps)
const unsigned long HB_INTERVAL = 5000;  // heartbeat ogni 5s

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
// NOTA: su alcune clone GPIO4 è sia LED flash sia D0 della camera:
// per sicurezza non lo tocchiamo


unsigned long lastFrame = 0;
unsigned long lastHb = 0;
int frameCount = 0;
int failCount = 0;

// --------------------------------------------------------
//  Diagnostica: quanto ci vuole per il PRIMO frame?
// --------------------------------------------------------
void printMemDiag(const char* fase) {
  Serial.printf("[mem] %s → heap: %u, PSRAM libera: %u\n",
                fase, (unsigned)ESP.getFreeHeap(),
                (unsigned)ESP.getFreePsram());
}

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
  config.jpeg_quality = 12;
  config.fb_count     = 1;
  config.jpeg_buffer_size = 0;
  config.grab_mode    = CAMERA_GRAB_WHEN_EMPTY;
  config.fb_location  = CAMERA_FB_IN_PSRAM;
  config.frame_size   = FRAMESIZE_UXGA;   // buffer grande iniziale (serve con PSRAM)

  // Se c'è la PSRAM: JPEG con 2 buffer
  // jpeg_quality: 4 (nitido, pesante) .. 63 (compresso, leggero)
  if (psramFound()) {
    config.jpeg_quality = 30;      // molto compresso = veloce, immagine "a scacchi"
    config.fb_count     = 2;
    config.grab_mode    = CAMERA_GRAB_LATEST;
  } else {
    config.frame_size   = FRAMESIZE_SVGA;
    config.fb_location  = CAMERA_FB_IN_DRAM;
  }

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("Camera init failed with error 0x%x\n", err);
    return false;
  }

  // Regolazioni base (come l'esempio ufficiale: solo framesize)
  sensor_t *s = esp_camera_sensor_get();
  if (s) {
    s->set_framesize(s, FRAMESIZE_QVGA);   // riduci dopo l'init (come l'esempio ufficiale)
  }
  printMemDiag("dopo init camera");
  Serial.println("Fotocamera inizializzata OK");
  return true;
}

// --------------------------------------------------------
//  Invia un frame JPEG al sito
// --------------------------------------------------------
unsigned long firstFrameAt = 0;      // quando è arrivato il 1° frame
int noFrameCount = 0;                // tentativi falliti
unsigned long lastDiag = 0;

// Connessione HTTPS PERSISTENTE: l'handshake TLS (costosissimo,
// 1-2s su ESP32) viene fatto una volta sola e poi riusato
// per tutti i frame successivi (keep-alive)
WiFiClientSecure camClient;
HTTPClient camHttp;
bool camHttpReady = false;

bool ensureCamHttp() {
  if (WiFi.status() != WL_CONNECTED) {
    camHttpReady = false;
    return false;
  }
  if (camHttpReady) return true;

  camClient.setInsecure();          // accetta il certificato di Render
  if (!camHttp.begin(camClient, CAM_URL)) return false;
  camHttp.addHeader("Content-Type", "image/jpeg");
  camHttp.setConnectTimeout(5000);
  camHttp.setTimeout(5000);
  camHttpReady = true;
  Serial.println("Connessione camera aperta (TLS ok)");
  return true;
}

void sendFrame() {
  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) {
    noFrameCount++;
    // Diagnosi ogni 3s: da quanto aspettiamo e quanti tentativi
    if (millis() - lastDiag >= 3000) {
      lastDiag = millis();
      Serial.printf("Nessun frame da %.1fs (tentativi: %d)\n",
                    millis() / 1000.0, noFrameCount);
    }
    return;
  }

  // Primo frame: annota il tempo trascorso dall'avvio
  if (firstFrameAt == 0) {
    firstFrameAt = millis();
    Serial.printf(">>> PRIMO FRAME dopo %.1fs: %u bytes\n",
                  firstFrameAt / 1000.0, (unsigned)fb->len);
  }

  if (!ensureCamHttp()) {
    esp_camera_fb_return(fb);
    return;
  }

  int code = camHttp.POST(fb->buf, fb->len);   // byte grezzi JPEG
  if (code == 200 || code == 201) {
    frameCount++;
    if (frameCount % 20 == 0) {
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
//  TORCIA LED (GPIO4, PWM via LEDC)
//  Fa polling di /api/camera/led: il sito imposta il livello
// --------------------------------------------------------
#define TORCIA_GPIO       4         // flash LED sulla AI-Thinker
#define TORCIA_FREQ     5000        // PWM 5 kHz
#define TORCIA_BITS        8        // duty 0-255
#define TORCIA_POLL_MS   300        // controllo intensità ogni 300ms
#define TORCIA_RAMP_MS    15        // passo di dissolvenza ogni 15ms

WiFiClientSecure ledClient;
HTTPClient ledHttp;
bool ledHttpReady = false;
unsigned long lastLedPoll = 0;
unsigned long lastLedRamp = 0;
int ledTarget = 0;                  // livello voluto dal sito
int ledCurrent = 0;                 // livello attuale (dissolvenza)

bool ensureLedHttp() {
  if (WiFi.status() != WL_CONNECTED) { ledHttpReady = false; return false; }
  if (ledHttpReady) return true;
  ledClient.setInsecure();
  if (!ledHttp.begin(ledClient, LED_URL)) return false;
  ledHttp.setTimeout(4000);
  ledHttpReady = true;
  return true;
}

void pollTorcia() {
  // --- 1) Legge il livello voluto dal sito ---
  if (millis() - lastLedPoll >= TORCIA_POLL_MS) {
    lastLedPoll = millis();
    if (ensureLedHttp()) {
      int code = ledHttp.GET();
      if (code != 200) {
        ledHttp.end();
        ledHttpReady = false;        // riapri al prossimo giro
      } else {
        String body = ledHttp.getString();
        // risposta: {"level":128}
        int i = body.indexOf("level");
        if (i >= 0) {
          i = body.indexOf(':', i);
          if (i >= 0) {
            int lvl = body.substring(i + 1).toInt();
            if (lvl < 0) lvl = 0;
            if (lvl > 255) lvl = 255;
            if (lvl != ledTarget) {
              ledTarget = lvl;
              Serial.printf("Torcia → %d/255\n", ledTarget);
            }
          }
        }
      }
    }
  }

  // --- 2) Dissolvenza graduale verso il livello voluto ---
  //    (invece di scattare: il LED "scivola" al nuovo valore)
  if (ledCurrent != ledTarget && millis() - lastLedRamp >= TORCIA_RAMP_MS) {
    lastLedRamp = millis();
    int diff = ledTarget - ledCurrent;
    int step = abs(diff) / 4;               // avvicinamento proporzionale
    if (step < 1) step = 1;                 // almeno 1 → mai bloccato
    ledCurrent += (diff > 0) ? step : -step;
    ledcWrite(TORCIA_GPIO, ledCurrent);
  }
}

// --------------------------------------------------------
//  SETUP
// --------------------------------------------------------
void setup() {
  Serial.begin(115200);
  Serial.setDebugOutput(true);   // log estesi della libreria camera
  Serial.println("\nBEAR ESP32-CAM — avvio...");

  // 1) PRIMA la fotocamera (come l'esempio ufficiale: la camera va
  //    inizializzata con l'heap pulito, prima del WiFi)
  if (initCamera()) {
    Serial.println("Fotocamera pronta.");
    sensor_t *s = esp_camera_sensor_get();
    if (s) {
      Serial.printf("Sensore PID: 0x%x (0x26=OV2640, 0x30=OV3660)\n", (unsigned)s->id.PID);
    }
    // Nessun fb_get qui: come l'esempio ufficiale, il primo frame
    // viene richiesto solo in loop (misuriamo quanto ci vuole)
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

  sendHeartbeat();
  lastHb = millis();

  // Torcia: PWM sul pin del flash LED
  if (ledcAttach(TORCIA_GPIO, TORCIA_FREQ, TORCIA_BITS)) {
    ledcWrite(TORCIA_GPIO, 0);      // spenta all'avvio
    Serial.println("Torcia pronta (GPIO4).");
  } else {
    Serial.println("ATTENZIONE: PWM torcia non inizializzato.");
  }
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

  // Torcia: controlla se il sito ha cambiato intensità
  pollTorcia();
}
