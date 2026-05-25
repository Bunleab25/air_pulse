#include <WiFi.h>
#include "esp_eap_client.h" // Enterprise Wi-Fi support
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>

// Wi-Fi credentials
const char* WIFI_SSID     = "@RMUTI-One";
//const char* WIFI_SSID     = "RMUTI-2520";
const char* WIFI_IDENTITY = "bunleab.ch";
const char* WIFI_USERNAME = "bunleab.ch";
const char* WIFI_PASSWORD = "Vaayuuknarak25"; 

// Google Sheets Web App URL (PASTE YOUR NEWEST URL HERE)
const char* GOOGLE_SCRIPT_URL = "https://script.google.com/macros/s/AKfycbyvMICOgInLm1wHBuOl7kDAmhLMkWkV3T1YmcPU6qZn7sW5KfC-Em7aiIYuxYkARBA51w/exec";

// Sensor & timing
const int   MQ135_PIN  = 34;           
const long  INTERVAL   = 300000;  // 5 minute (prevents Google rate-limiting)

// MQ-135 calibration
const float RL = 10.0f;   
const float RO = 23.01f; 

unsigned long previousMillis = 0;

// ══════════════════════════════════════════════════════════════
//  Sensor Math (Untouched)
// ══════════════════════════════════════════════════════════════
float estimateGas(float ratio, float a, float b) {
  return a * pow(ratio, b);
}

float calculateAQI(float co2, float nh3, float c6h6, float no2, float co) {
  float added_co2 = max(0.0f, co2 - 400.0f);
  float raw_aqi = ((0.25f * added_co2) + (0.15f * nh3) + (0.25f * c6h6)
                + (0.20f * no2) + (0.15f * co)) * 5.0f;
  
  return (raw_aqi > 500.0f) ? 500.0f : raw_aqi;
}

const char* getAirQuality(float aqi) {
  if (aqi <= 50)  return "Good";
  if (aqi <= 100) return "Moderate";
  if (aqi <= 150) return "UnhealthySensitive";
  if (aqi <= 200) return "Unhealthy";
  if (aqi <= 300) return "VeryUnhealthy";
  return "Hazardous";
}

float safef(float v) {
  return (isnan(v) || isinf(v)) ? 0.0f : v;
}

// ══════════════════════════════════════════════════════════════
//  Wi-Fi 
// ══════════════════════════════════════════════════════════════
void connectWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;

  Serial.printf("\n[WiFi] Connecting to %s", WIFI_SSID);
  
  WiFi.disconnect(true);
  WiFi.mode(WIFI_STA);

  esp_eap_client_set_identity((uint8_t *)WIFI_IDENTITY, strlen(WIFI_IDENTITY));
  esp_eap_client_set_username((uint8_t *)WIFI_USERNAME, strlen(WIFI_USERNAME));
  esp_eap_client_set_password((uint8_t *)WIFI_PASSWORD, strlen(WIFI_PASSWORD));
  esp_wifi_sta_enterprise_enable();

  WiFi.begin(WIFI_SSID);

  unsigned long t = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
    if (millis() - t > 20000) {           
      Serial.println("\n[WiFi] Timeout — will retry");
      return;
    }
  }
  Serial.printf("\n[WiFi] Connected  IP: %s\n", WiFi.localIP().toString().c_str());
}

// ══════════════════════════════════════════════════════════════
//  Read sensor & publish to Google Sheets
// ══════════════════════════════════════════════════════════════
void readAndPublish() {
  int   raw     = analogRead(MQ135_PIN);
  float voltage = raw * (3.3f / 4095.0f);
  float Rs      = (voltage > 0.01f) ? RL * (3.3f - voltage) / voltage : RL * 100;
  float ratio   = Rs / RO;

  float CO2  = safef(estimateGas(ratio, 110.47f, -2.862f)) + 400.0f;  
  float NH3  = safef(estimateGas(ratio, 102.2f,  -2.473f));
  float C6H6 = safef(estimateGas(ratio, 44.947f, -3.445f));
  float NO2  = safef(estimateGas(ratio, 74.74f,  -3.21f));
  float CO   = safef(estimateGas(ratio,  60.5f,  -2.95f));

  float AQI    = safef(calculateAQI(CO2, NH3, C6H6, NO2, CO));
  const char* quality = getAirQuality(AQI);

  Serial.printf("[SENSOR] raw=%d  v=%.3fV  Rs=%.1fkΩ  ratio=%.3f\n",
                raw, voltage, Rs, ratio);
  Serial.printf("         CO2=%.2f  NH3=%.2f  C6H6=%.3f  NO2=%.3f  CO=%.2f\n",
                CO2, NH3, C6H6, NO2, CO);
  Serial.printf("         AQI=%.2f  Quality=%s\n", AQI, quality);

  StaticJsonDocument<256> doc;
  doc["co2"]     = round(CO2  * 100) / 100.0;
  doc["nh3"]     = round(NH3  * 100) / 100.0;
  doc["c6h6"]    = round(C6H6 * 1000) / 1000.0;
  doc["no2"]     = round(NO2  * 1000) / 1000.0;
  doc["co"]      = round(CO   * 100) / 100.0;
  doc["aqi"]     = round(AQI  * 100) / 100.0;
  doc["quality"] = quality;
  doc["uptime_s"] = millis() / 1000;
  doc["rssi"]    = WiFi.RSSI();   

  String payload;
  serializeJson(doc, payload);

  // Send to Google Sheets via HTTPS
  if (WiFi.status() == WL_CONNECTED) {
    WiFiClientSecure client;
    client.setInsecure(); // Skip SSL certificate validation for simplicity

    HTTPClient http;
    http.begin(client, GOOGLE_SCRIPT_URL);
    
    // Do not follow redirects.
    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    http.addHeader("Content-Type", "text/plain"); 

    Serial.println("[HTTP] Sending to Google Sheets...");
    int httpCode = http.POST(payload);

    // Treat both 200 (OK) and 302 (Redirect) as a successful data transfer.
    if (httpCode == 200 || httpCode == 302) {
      Serial.printf("[HTTP] Success! Data sent to Google. (Response Code: %d)\n", httpCode);
    } else {
      Serial.printf("[HTTP] POST failed, error code: %d\n", httpCode);
    }
    
    http.end();
  } else {
    Serial.println("[HTTP] Wi-Fi Not connected — skipping publish");
  }
}

// ══════════════════════════════════════════════════════════════
//  Setup
// ══════════════════════════════════════════════════════════════
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== MQ-135 Google Sheets Monitor ===");

  analogSetPinAttenuation(MQ135_PIN, ADC_11db); 
  connectWiFi();

  Serial.println("[INIT] Setup complete — entering loop");
}

// ══════════════════════════════════════════════════════════════
//  Loop
// ══════════════════════════════════════════════════════════════
void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[WiFi] Lost connection — reconnecting...");
    connectWiFi();
  }

  unsigned long now = millis();
  if (now - previousMillis >= INTERVAL) {
    previousMillis = now;
    readAndPublish();
  }
}