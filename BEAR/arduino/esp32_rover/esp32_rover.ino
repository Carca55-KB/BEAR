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

// ============ CONFIGURAZIONE — DA COMPILARE ============
const char* WIFI_SSID = "NOME_RETE_WIFI";      // <-- il tuo WiFi
const char* WIFI_PASS = "PASSWORD_WIFI";       // <-- la tua password
const char* API_URL   = "https://bear-me0e.onrender.com/api/motors";

// ============ PIN DRIVER MOTORI (L298N) ============
// Motore sinistro
const int IN1 = 26;   // avanti/indietro motore sinistro
const int IN2 = 27;
// Motore destro
const int IN3 = 32;   // avanti/indietro motore destro
const int IN4 = 33;
// Abilitazione motori (PWM) — collegare a 5V sul L298N oppure a pin PWM
const int ENA = 25;
const int ENB = 14;

// ============ COSTANTI ============
const unsigned long POLL_INTERVAL = 300;     // ms tra una lettura e l'altra
const unsigned long STOP_TIMEOUT  = 2000;    // ms senza comandi -> STOP di sicurezza

unsigned long lastPoll   = 0;
unsigned long lastCmdMs  = 0;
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
//  SETUP
// --------------------------------------------------------
void setup() {
  Serial.begin(115200);
  Serial.println("\nBEAR Rover — avvio...");

  pinMode(IN1, OUTPUT); pinMode(IN2, OUTPUT);
  pinMode(IN3, OUTPUT); pinMode(IN4, OUTPUT);
  pinMode(ENA, OUTPUT); pinMode(ENB, OUTPUT);
  digitalWrite(ENA, HIGH);   // motore sinistro sempre abilitato (velocità piena)
  digitalWrite(ENB, HIGH);   // motore destro sempre abilitato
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

  // Sicurezza: nessun comando da troppo tempo -> STOP
  if (millis() - lastCmdMs > STOP_TIMEOUT && currentDir != "STOP") {
    applyCommand("STOP");
    Serial.println("Timeout sicurezza -> STOP");
  }
}
