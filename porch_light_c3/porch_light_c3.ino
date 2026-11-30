// ============================================================
//  Smart Home: ESP32-C3 SuperMini Wireless Balcony/Porch Light
//  Controls Onboard Blue LED (GPIO 8, Active LOW)
//  + ALL External Header Pins (GPIO 0, 1, 2, 3, 4, 5, 6, 7, 10, Active HIGH)
//  Web API on Port 80 + mDNS (balconylight.local & porchlight.local)
// ============================================================

#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#if __has_include("mcu_secrets.h")
  #include "mcu_secrets.h"
#endif
#ifndef BALCONY_TOKEN_SECRET
  #define BALCONY_TOKEN_SECRET ""
#endif

// Wi-Fi Credentials
const char* WIFI_SSID_1   = "naveen ";
const char* WIFI_SSID_2   = "naveen";
const char* WIFI_PASSWORD = "123456789";

// Pin Definitions
#define ONBOARD_LED_PIN   8   // Built-in Blue LED on ESP32-C3 SuperMini (Active LOW)

// External header pins available on ESP32-C3 SuperMini
const uint8_t OUTPUT_PINS[] = { 0, 1, 2, 3, 4, 5, 6, 7, 10 };
const int NUM_OUTPUT_PINS = sizeof(OUTPUT_PINS) / sizeof(OUTPUT_PINS[0]);

bool g_lightState = false;    // false = OFF, true = ON
bool g_mdnsStarted = false;
WebServer server(80);

void applyLightState(bool state) {
  g_lightState = state;

  // Onboard blue LED is active-LOW on ESP32-C3 SuperMini
  digitalWrite(ONBOARD_LED_PIN, state ? LOW : HIGH);

  // All external header pins (pin 2, pin 4, etc.) are active-HIGH
  for (int i = 0; i < NUM_OUTPUT_PINS; i++) {
    digitalWrite(OUTPUT_PINS[i], state ? HIGH : LOW);
  }

  Serial.printf("[BALCONY LIGHT] State set to: %s (LED GPIO8=%s, External Pins=%s)\n",
                state ? "ON" : "OFF",
                state ? "LOW(ON)" : "HIGH(OFF)",
                state ? "HIGH(ON)" : "LOW(OFF)");
}

void sendJsonResponse(bool state) {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  String json = "{\"device\":\"balcony light\",\"state\":" + String(state ? "true" : "false") + ",\"ip\":\"" + WiFi.localIP().toString() + "\"}";
  server.send(200, "application/json", json);
}

bool isAuthorized() {
  const char* tok = BALCONY_TOKEN_SECRET;
  if (!tok || strlen(tok) == 0) return true;
  if (server.hasHeader("Authorization")) {
    String auth = server.header("Authorization");
    if (auth == String("Bearer ") + tok) return true;
  }
  if (server.hasHeader("X-Auth-Token") && server.header("X-Auth-Token") == String(tok)) {
    return true;
  }
  server.send(401, "application/json", "{\"error\":\"Unauthorized\"}");
  return false;
}

void handleRoot() {
  String html = "<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width, initial-scale=1'>";
  html += "<title>Wireless Balcony Light</title><style>";
  html += "body{font-family:sans-serif;text-align:center;background:#121212;color:#fff;padding-top:40px;}";
  html += ".btn{display:inline-block;padding:15px 35px;font-size:20px;border-radius:8px;text-decoration:none;margin:10px;font-weight:bold;}";
  html += ".on{background:#00c853;color:#000;}.off{background:#d50000;color:#fff;}";
  html += ".status{font-size:24px;margin:25px;color:" + String(g_lightState ? "#00e676" : "#ff5252") + ";}";
  html += "</style></head><body>";
  html += "<h1>Wireless Balcony Light</h1>";
  html += "<div class='status'>Current State: <b>" + String(g_lightState ? "ON" : "OFF") + "</b></div>";
  html += "<a href='/balcony/on' class='btn on'>TURN ON</a>";
  html += "<a href='/balcony/off' class='btn off'>TURN OFF</a>";
  html += "</body></html>";
  server.send(200, "text/html", html);
}

void setup() {
  Serial.begin(115200);

  // Configure Onboard LED
  pinMode(ONBOARD_LED_PIN, OUTPUT);

  // Configure all external pins as OUTPUT
  for (int i = 0; i < NUM_OUTPUT_PINS; i++) {
    pinMode(OUTPUT_PINS[i], OUTPUT);
  }

  // Startup visual confirmation: 3 quick blinks on ALL pins + onboard LED
  for (int i = 0; i < 3; i++) {
    digitalWrite(ONBOARD_LED_PIN, LOW);   // ON
    for (int p = 0; p < NUM_OUTPUT_PINS; p++) digitalWrite(OUTPUT_PINS[p], HIGH);
    delay(120);
    digitalWrite(ONBOARD_LED_PIN, HIGH);  // OFF
    for (int p = 0; p < NUM_OUTPUT_PINS; p++) digitalWrite(OUTPUT_PINS[p], LOW);
    delay(120);
  }

  applyLightState(false); // Default to OFF

  Serial.println("\n==================================================");
  Serial.println("  ESP32-C3 SuperMini Wireless Balcony Light Node  ");
  Serial.println("==================================================");

  // Connect to Wi-Fi with WPA2/WPA3 support
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.setMinSecurity(WIFI_AUTH_WPA_PSK);

  Serial.printf("[Wi-Fi] Attempting connection to \"%s\"...\n", WIFI_SSID_1);
  WiFi.begin(WIFI_SSID_1, WIFI_PASSWORD);

  int retries = 0;
  while (WiFi.status() != WL_CONNECTED && retries < 25) {
    delay(300);
    Serial.print(".");
    retries++;
  }
  Serial.println();

  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("[Wi-Fi] Retrying without trailing space: \"%s\"...\n", WIFI_SSID_2);
    WiFi.disconnect();
    delay(100);
    WiFi.begin(WIFI_SSID_2, WIFI_PASSWORD);
    retries = 0;
    while (WiFi.status() != WL_CONNECTED && retries < 25) {
      delay(300);
      Serial.print(".");
      retries++;
    }
    Serial.println();
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println(">>> Wi-Fi Connected! <<<");
    Serial.printf("  SSID      : %s\n", WiFi.SSID().c_str());
    Serial.printf("  IP Address: %s\n", WiFi.localIP().toString().c_str());
    Serial.printf("  RSSI      : %d dBm\n", WiFi.RSSI());

    if (MDNS.begin("balconylight")) {
      MDNS.addService("http", "tcp", 80);
      g_mdnsStarted = true;
      Serial.println("  mDNS URL  : http://balconylight.local");
    }
    MDNS.begin("porchlight");
  } else {
    Serial.println("[Wi-Fi] Not connected yet. Will auto-reconnect in background.");
  }

  // REST API Endpoints (supports both /balcony/... and /porch/... and /on /off)
  const char* headerKeys[] = {"Authorization", "X-Auth-Token"};
  server.collectHeaders(headerKeys, 2);
  server.on("/", handleRoot);

  auto handleOn = []() {
    if (!isAuthorized()) return;
    applyLightState(true);
    sendJsonResponse(true);
  };
  auto handleOff = []() {
    if (!isAuthorized()) return;
    applyLightState(false);
    sendJsonResponse(false);
  };
  auto handleToggle = []() {
    if (!isAuthorized()) return;
    applyLightState(!g_lightState);
    sendJsonResponse(g_lightState);
  };

  server.on("/balcony/on", handleOn);
  server.on("/balcony/off", handleOff);
  server.on("/balcony/toggle", handleToggle);

  server.on("/porch/on", handleOn);
  server.on("/porch/off", handleOff);
  server.on("/porch/toggle", handleToggle);

  server.on("/on", handleOn);
  server.on("/off", handleOff);
  server.on("/toggle", handleToggle);

  server.on("/status", []() {
    if (!isAuthorized()) return;
    sendJsonResponse(g_lightState);
  });

  server.begin();
  Serial.println("[SERVER] HTTP Web Server running on Port 80.");
}

void loop() {
  server.handleClient();

  // Background Wi-Fi check & mDNS setup
  static unsigned long lastWifiCheck = 0;
  if (millis() - lastWifiCheck > 3000) {
    lastWifiCheck = millis();
    if (WiFi.status() == WL_CONNECTED) {
      if (!g_mdnsStarted) {
        if (MDNS.begin("balconylight")) {
          MDNS.addService("http", "tcp", 80);
          g_mdnsStarted = true;
          Serial.println(">>> Wi-Fi Connected in Background! <<<");
          Serial.printf("  IP Address: %s\n", WiFi.localIP().toString().c_str());
          Serial.println("  mDNS URL  : http://balconylight.local");
        }
        MDNS.begin("porchlight");
      }
    } else {
      g_mdnsStarted = false;
      WiFi.reconnect();
    }
  }

  // Handle Serial Commands (e.g. from PC USB testing)
  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    cmd.trim();
    cmd.toUpperCase();
    if (cmd == "ON") {
      applyLightState(true);
    } else if (cmd == "OFF") {
      applyLightState(false);
    } else if (cmd == "TOGGLE") {
      applyLightState(!g_lightState);
    } else if (cmd == "STATUS") {
      Serial.printf("[STATUS] Light: %s | Wi-Fi: %s | IP: %s\n",
                    g_lightState ? "ON" : "OFF",
                    WiFi.status() == WL_CONNECTED ? "Connected" : "Disconnected",
                    WiFi.localIP().toString().c_str());
    }
  }

  delay(2);
}
