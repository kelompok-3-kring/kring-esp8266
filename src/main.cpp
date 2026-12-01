#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClientSecure.h>
#include <DHT.h>
#include <ArduinoJson.h>

// --- 1. KONFIGURASI PIN NODEMCU ESP8266 ---
#define TRIG_PIN D1
#define ECHO_PIN D2
#define DHT_PIN D5
#define RELAY_PIN D6

#define LED_R D7
#define LED_G D0
#define LED_B D3

#define DHT_TYPE DHT22

// --- 2. KONFIGURASI WIFI & ENDPOINT AZURE (HTTPS) ---
const char* ssid = "[SSID WIFI HOTSPOT/ACCESS POINT]";
const char* password = "[PASSWORD WIFI HOTSPOT/ACCESS POINT]";
const char* api_url = "https://kring-ckhyedahhsd8bfbk.indonesiacentral-01.azurewebsites.net/api/iot/telemetry";

// Identitas Station & Token (Samakan dengan Environment Variables di Azure jika diisi)
const char* station_code = "station-01";
const char* iot_token = ""; // Isi jika MQTT_API_TOKEN di Azure App Settings diisi
const char* firmware_version = "v1.4.2-esp8266-azure";

DHT dht(DHT_PIN, DHT_TYPE);
unsigned long syncIntervalMs = 2500;

float getDistance();
void setLEDColor(bool r, bool g, bool b);
void syncWithServer(float temperature, float humidity, float distance);

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("\n=== SYSTEM BOOTING (AZURE CLOUD MODE) ===");

  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  pinMode(RELAY_PIN, OUTPUT);
  pinMode(LED_R, OUTPUT);
  pinMode(LED_G, OUTPUT);
  pinMode(LED_B, OUTPUT);

  digitalWrite(RELAY_PIN, LOW);
  setLEDColor(LOW, LOW, HIGH); // Biru = Standby awal

  dht.begin();

  Serial.println("\nMenghubungkan ke WiFi...");
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\n[SUKSES] Terhubung ke WiFi!");
  Serial.print("IP NodeMCU: ");
  Serial.println(WiFi.localIP());
}

void loop() {
  float distance = getDistance();
  float humidity = dht.readHumidity();
  float temperature = dht.readTemperature();

  if (isnan(humidity) || isnan(temperature)) {
    Serial.println("ERROR: Gagal membaca DHT22! Cek kabel D5 / 3V3.");
    setLEDColor(HIGH, LOW, HIGH); // Ungu = Sensor Error
    delay(2500);
    return;
  }

  if (distance < 0 || distance > 400) {
    distance = 100.0;
  }

  Serial.printf("Jarak: %.1f cm | Suhu: %.1f C | Kelembapan: %.1f %%\n", distance, temperature, humidity);

  // Kirim telemetri & terima perintah relay/LED dari Azure
  syncWithServer(temperature, humidity, distance);

  Serial.println("-----------------------------------");
  delay(syncIntervalMs);
}

float getDistance() {
  float sum = 0;
  int validCount = 0;

  for (int i = 0; i < 3; i++) {
    digitalWrite(TRIG_PIN, LOW);
    delayMicroseconds(5);
    digitalWrite(TRIG_PIN, HIGH);
    delayMicroseconds(10);
    digitalWrite(TRIG_PIN, LOW);

    long duration = pulseIn(ECHO_PIN, HIGH, 30000);
    if (duration > 0) {
      float d = (duration * 0.0343) / 2.0;
      if (d >= 2.0 && d <= 400.0) {
        sum += d;
        validCount++;
      }
    }
    delay(15);
  }

  if (validCount == 0) return 100.0;
  return sum / validCount;
}

void setLEDColor(bool r, bool g, bool b) {
  digitalWrite(LED_R, r);
  digitalWrite(LED_G, g);
  digitalWrite(LED_B, b);
}

void syncWithServer(float temperature, float humidity, float distance) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("--> [API Gagal] WiFi terputus! Mencoba menyambung ulang...");
    WiFi.reconnect();
    return;
  }

  WiFiClientSecure client;
  client.setInsecure(); // Wajib untuk koneksi HTTPS Azure pada ESP8266 (hemat RAM)

  HTTPClient http;
  http.setTimeout(10000); // Timeout 10 detik (antisipasi cold start Azure)
  http.begin(client, api_url);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Accept", "application/json");

  if (strlen(iot_token) > 0) {
    http.addHeader("X-IoT-Token", iot_token);
  }

  String jsonPayload = "{"
    "\"station_code\": \"" + String(station_code) + "\","
    "\"humidity\": " + String(humidity, 2) + ","
    "\"temperature\": " + String(temperature, 2) + ","
    "\"distance_cm\": " + String(distance, 2) + ","
    "\"wifi_ssid\": \"" + String(ssid) + "\","
    "\"wifi_rssi\": " + String(WiFi.RSSI()) + ","
    "\"firmware_version\": \"" + String(firmware_version) + "\""
  "}";

  int httpResponseCode = http.POST(jsonPayload);

  if (httpResponseCode > 0) {
    String response = http.getString();
    Serial.printf("--> [Azure API] HTTP %d\n", httpResponseCode);

    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, response);
    if (!error) {
      const char* relayCmd = doc["commands"]["relay_fan"];
      const char* ledMode = doc["commands"]["led_mode"];
      int intervalSec = doc["commands"]["interval_seconds"] | 2;

      if (intervalSec >= 1 && intervalSec <= 60) {
        syncIntervalMs = (unsigned long)intervalSec * 1000UL;
      }

      if (relayCmd != nullptr) {
        if (strcmp(relayCmd, "ON") == 0) {
          digitalWrite(RELAY_PIN, HIGH);
          Serial.println("--> [Server Command] Kipas ON!");
        } else {
          digitalWrite(RELAY_PIN, LOW);
          Serial.println("--> [Server Command] Kipas OFF");
        }
      }

      if (ledMode != nullptr) {
        if (strcmp(ledMode, "red_blinking") == 0 || strcmp(ledMode, "drying") == 0) {
          setLEDColor(HIGH, LOW, LOW); // Merah = Mengeringkan
        } else if (strcmp(ledMode, "green_solid") == 0 || strcmp(ledMode, "completed") == 0) {
          setLEDColor(LOW, HIGH, LOW); // Hijau = Kering / Selesai
        } else {
          setLEDColor(LOW, LOW, HIGH); // Biru = Standby
        }
      }
    }
  } else {
    Serial.printf("--> [Azure API Gagal] Error: %s\n", http.errorToString(httpResponseCode).c_str());
  }

  http.end();
}