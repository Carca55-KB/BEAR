/*
 * ============================================================
 *  BEAR — Rover Controller (ESP32)
 * ============================================================
 *  Collegamento:  Sito BEAR  ->  API /api/motors  ->  ESP32  ->  Motori
 *
 *  Come funziona:
 *   1. L'ESP32 si connette al WiFi
 *   2. Ogni 300 ms legge l'ultimo comando dal sito (GET /api/motors)
 *   3. Imposta i pin IN1..IN4 del driver motori (L298N) a HIGH/LOW
 *
 *  COMANDI: AVANTI / INDIETRO / SINISTRA / DESTRA / STOP
 *
 *  Sicurezza: se per 2 secondi non arriva nessun comando valido,
 *  i motori si fermano da soli.
 * ============================================================
 */

#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "secrets.h" 

// ============ CONFIGURAZIONE ============
// SSID e password arrivano da secrets.h (file locale, non su GitHub)
const char* WIFI_SSID = WIFI_SSID_DEF;
const char* WIFI_PASS = WIFI_PASS_DEF;
const char* API_URL   = "https://bear-me0e.onrender.com/api/motors";
const char* HB_URL    = "https://bear-me0e.onrender.com/api/devices/heartbeat";
const char* DEVICE_NAME = "ESP32-rover";       // nome mostrato sul sito

// ============ PIN DRIVER MOTORI (L298N) ============
// Motore sinistro
const int IN1 = 18;   // avanti/indietro motore sinistro
const int IN2 = 5;
// Motore destro
const int IN3 = 17;   // avanti/indietro motore destro
const int IN4 = 16;

// ============ COSTANTI ============
const unsigned long POLL_INTERVAL = 300;     // ms tra una lettura e l'altra
const unsigned long STOP_TIMEOUT  = 2000;    // ms senza comandi -> STOP di sicurezza
const unsigned long HB_INTERVAL   = 5000;    // ms tra un heartbeat e l'altro

unsigned long lastPoll   = 0;
unsigned long lastCmdMs  = 0;
unsigned long lastHb     = 0;
String currentDir = "STOP";

// --------------------------------------------------------
//  Applica un comando ai pin dei motori (HIGH / LOW)
// --------------------------------------------------------
void applyCommand(const String& dir) {
  if (dir == "AVANTI") {
    digitalWrite(IN1, HIGH); digitalWrite(IN2, LOW);
    digitalWrite(IN3, HIGH); digitalWrite(IN4, LOW);
  } else if (dir == "INDIETRO") {
    digitalWrite(IN1, LOW);  digitalWrite(IN2, HIGH);
    digitalWrite(IN3, LOW);  digitalWrite(IN4, HIGH);
  } else if (dir == "SINISTRA") {   // sinistro indietro, destro avanti
    digitalWrite(IN1, LOW);  digitalWrite(IN2, HIGH);
    digitalWrite(IN3, HIGH); digitalWrite(IN4, LOW);
  } else if (dir == "DESTRA") {     // sinistro avanti, destro indietro
    digitalWrite(IN1, HIGH); digitalWrite(IN2, LOW);
    digitalWrite(IN3, LOW);  digitalWrite(IN4, HIGH);
  } else {                          // STOP
    digitalWrite(IN1, LOW);  digitalWrite(IN2, LOW);
    digitalWrite(IN3, LOW);  digitalWrite(IN4, LOW);
  }
  currentDir = dir;
  Serial.print("Comando: ");
  Serial.println(dir);
}

// --------------------------------------------------------
//  Lettura comando dal sito (API)
// --------------------------------------------------------
void pollServer() {
  if (WiFi.status() != WL_CONNECTED) {
    applyCommand("STOP");   // senza WiFi, motori fermi
    return;
  }

  WiFiClientSecure client;
  client.setInsecure();     // accetta il certificato HTTPS di Render

  HTTPClient http;
  http.setTimeout(3000);
  if (!http.begin(client, API_URL)) return;

  int code = http.GET();
  if (code == 200) {
    String payload = http.getString();
    // Payload: {"direction":"AVANTI","created_at":"..."}
    int i = payload.indexOf("\"direction\"");
    if (i != -1) {
      int q1 = payload.indexOf('"', payload.indexOf(':', i) + 1);
      int q2 = payload.indexOf('"', q1 + 1);
      if (q1 != -1 && q2 != -1) {
        String dir = payload.substring(q1 + 1, q2);
        if (dir != currentDir) applyCommand(dir);
        lastCmdMs = millis();   // comando ricevuto, reset del timeout
      }
    }
  } else {
    Serial.print("HTTP error: ");
    Serial.println(code);
  }
  http.end();
}

// --------------------------------------------------------
//  Heartbeat: annuncia al sito che è vivo (e l'IP)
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
  Serial.begin(9600);
  Serial.println("\nBEAR Rover — avvio...");

  pinMode(IN1, OUTPUT); pinMode(IN2, OUTPUT);
  pinMode(IN3, OUTPUT); pinMode(IN4, OUTPUT);
  applyCommand("STOP");

  // Connessione WiFi (massimo 20 secondi, poi riprova in loop)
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
    Serial.println("\nWiFi non connesso, riprovo nel loop...");
  }

  lastCmdMs = millis();
}

// --------------------------------------------------------
//  LOOP
// --------------------------------------------------------
void loop() {
  // Riconnessione WiFi automatica
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    delay(5000);
    applyCommand("STOP");
    return;
  }

  // Lettura periodica del comando dal sito
  if (millis() - lastPoll >= POLL_INTERVAL) {
    lastPoll = millis();
    pollServer();
  }

  // Heartbeat periodico
  if (millis() - lastHb >= HB_INTERVAL) {
    lastHb = millis();
    sendHeartbeat();
  }

  // Sicurezza: nessun comando da troppo tempo -> STOP
  if (millis() - lastCmdMs > STOP_TIMEOUT && currentDir != "STOP") {
    applyCommand("STOP");
    Serial.println("Timeout sicurezza -> STOP");
  }
}