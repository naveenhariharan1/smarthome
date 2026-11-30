// ===========================================================
//  Smart Home: ESP32-S3  |  Sensors + VAD + Wake Word
//  Sensors : DHT22 (GPIO5), PIR (GPIO6), MQ-2 (GPIO7)
//  Mic     : MAX4466 (GPIO4 / ADC1_CH3)
//  Actuator: LED/Light (GPIO2)
// ===========================================================

// ---------- Includes ----------
#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#if __has_include("mcu_secrets.h")
  #include "mcu_secrets.h"
#endif
#ifndef MCU_TOKEN_SECRET
  #define MCU_TOKEN_SECRET ""
#endif
#include <ArduinoJson.h>
#include <DHT.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <Preferences.h>
#include <NimBLEDevice.h>
#include "esp_wifi.h"

#include "esp_adc/adc_continuous.h"
#include "driver/adc.h"
#include "driver/i2s_std.h"
#include <cstring>
#include <algorithm>
#include <cmath>

// ============================================================
//  CONFIGURATION — Wi-Fi & Server
// ============================================================
const char* WIFI_SSID     = "izhaan's A57";
const char* WIFI_PASSWORD = "123456789";
#define SERVER_HOST       "http://10.128.2.142:8000"
String g_serverHost       = SERVER_HOST;

// Set to true when microphone is wired up; false for sensor-only testing
#define ENABLE_MIC        true

// ============================================================
//  PIN MAPPING  (GPIO numbers, no Arduino-style remapping)
// ============================================================
#define MIC_GPIO        4
#define MIC_ADC_CHANNEL ADC_CHANNEL_3   // GPIO4 → ADC1_CH3

// ============================================================
//  ACTUATOR PINS & DEVICE MAPPINGS (5 Devices)
// ============================================================
#define DEVICE1_PIN       2   // Device 1: Bedroom Light (Relay 1, also status LED)
#define DEVICE2_PIN       255 // Device 2: Porch Light (Wireless ESP32-C3 Node - No Relay Pin)
#define DEVICE3_PIN       8   // Device 3: Kitchen Light (Relay 2)
#define DEVICE4_PIN       9   // Device 4: Bedroom Fan (Relay 3)
#define DEVICE5_PIN       10  // Device 5: Living Room Light (Relay 4)

struct ActuatorDevice {
  const char* id;          // "device1", "device2", etc.
  const char* name;        // "bedroom light", "porch light", etc.
  uint8_t     pin;         // GPIO number (255 if wireless)
  bool        state;       // true = ON, false = OFF
  bool        isWireless;  // true if wireless node
};

ActuatorDevice devices[5] = {
  { "device1", "bedroom light",     DEVICE1_PIN, false, false },
  { "device2", "balcony light",     DEVICE2_PIN, false, true  },
  { "device3", "kitchen light",     DEVICE3_PIN, false, false },
  { "device4", "bedroom fan",       DEVICE4_PIN, false, false },
  { "device5", "living room light", DEVICE5_PIN, false, false }
};
const int NUM_DEVICES = 5;

// --- Sensor GPIOs ---
#define DHT_PIN         1               // DHT22 Climate Sensor (GPIO 1)
#define DHT_TYPE        DHT22
#define PIR_PIN         18              // PIR Motion Sensor (GPIO 18)
#define MQ2_PIN         7
#define MQ2_ADC_CHANNEL ADC_CHANNEL_6   // GPIO7 → ADC1_CH6

// ============================================================
//  TFT DISPLAY PINS & CONFIGURATION (SPI)
// ============================================================
#define TFT_CS    14
#define TFT_DC    21
#define TFT_RST   47
#define TFT_MOSI  11
#define TFT_SCLK  12
#define TFT_MISO  13
#define TFT_LED   48

// ============================================================
//  MAX98357A I2S SPEAKER PINS
// ============================================================
#define I2S_BCLK_PIN  15
#define I2S_LRC_PIN   16
#define I2S_DOUT_PIN  17

SPIClass tftSPI(FSPI);
Adafruit_ILI9341 tft(&tftSPI, TFT_DC, TFT_CS, TFT_RST);
SemaphoreHandle_t g_tftMutex           = NULL;
String            g_voiceStatus        = "Listening for commands";
unsigned long     g_voiceStatusUntil   = 0;
bool              g_displayingAIAnswer = false;
String            g_aiAnswerText       = "";
unsigned long     g_aiAnswerTime       = 0;

void setVoiceStatus(const String &st, unsigned long durationMs = 3000) {
  g_voiceStatus = st;
  g_voiceStatusUntil = millis() + durationMs;
}

// ============================================================
//  BLE PROVISIONING SERVICE (Nordic UART Service)
// ============================================================
#define BLE_SERVICE_UUID           "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define BLE_CHARACTERISTIC_UUID_RX "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"
#define BLE_CHARACTERISTIC_UUID_TX "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"

NimBLEServer*         pBleServer             = NULL;
NimBLECharacteristic* pTxCharacteristic      = NULL;
bool                  g_bleDeviceConnected   = false;
bool                  g_pendingWiFiReconnect = false;
String                g_newWiFiSSID          = "";
String                g_newWiFiPass          = "";

void sendBleResponse(const String& msg) {
  if (pTxCharacteristic && g_bleDeviceConnected) {
    pTxCharacteristic->setValue(msg.c_str());
    pTxCharacteristic->notify();
    Serial.printf("[BLE TX] %s\n", msg.c_str());
  }
}

class BleServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo) override {
    g_bleDeviceConnected = true;
    Serial.println("[BLE] Phone connected to SmartHome BLE service!");
  }
  void onDisconnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo, int reason) override {
    g_bleDeviceConnected = false;
    Serial.println("[BLE] Phone disconnected. Restarting BLE advertising...");
    NimBLEDevice::startAdvertising();
  }
};

// Wi-Fi disconnect reason string helper
static uint8_t lastLoggedReason = 0;
const char* getWiFiDisconnectReason(uint8_t reason) {
  switch (reason) {
    case 1:   return "UNSPECIFIED";
    case 2:   return "AUTH_EXPIRE";
    case 3:   return "AUTH_LEAVE";
    case 4:   return "ASSOC_EXPIRE";
    case 5:   return "ASSOC_TOOMANY";
    case 6:   return "NOT_AUTHED";
    case 7:   return "NOT_ASSOCED";
    case 8:   return "ASSOC_LEAVE";
    case 9:   return "ASSOC_NOT_AUTHED";
    case 15:  return "4WAY_HANDSHAKE_TIMEOUT (check password)";
    case 36:  return "SIGNAL_TOO_WEAK";
    case 200: return "BEACON_TIMEOUT";
    case 201: return "NO_AP_FOUND (SSID not found or 5 GHz only)";
    case 202: return "AUTH_FAIL";
    case 203: return "ASSOC_FAIL";
    case 204: return "HANDSHAKE_TIMEOUT";
    case 205: return "CONNECTION_FAIL";
    default:  return "DISCONNECTED";
  }
}

bool performWiFiConnect(const String& ssid, const String& pass, bool notifyBle) {
  Serial.printf("\n[Wi-Fi] Initiating connection to '%s' (pass len: %d)...\n", ssid.c_str(), pass.length());
  if (g_tftMutex && xSemaphoreTake(g_tftMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
    g_voiceStatus = "Connecting: " + ssid;
    xSemaphoreGive(g_tftMutex);
  }

  // 1. Forcibly reset any in-flight STA state machine to prevent "sta is connecting, cannot set config"
  WiFi.disconnect(false, false);
  WiFi.mode(WIFI_OFF);
  delay(150);

  // 2. Start STA fresh
  WiFi.mode(WIFI_STA);
  delay(100);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.setMinSecurity(WIFI_AUTH_WPA_PSK);

  // 3. Connect to target SSID
  if (pass.length() > 0) {
    WiFi.begin(ssid.c_str(), pass.c_str());
  } else {
    WiFi.begin(ssid.c_str());
  }

  // 4. Wait up to 12 seconds for initial connection
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 12000) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();

  // 5. If not connected, try alternate SSID formatting (with/without trailing space)
  if (WiFi.status() != WL_CONNECTED) {
    String altSsid = ssid;
    if (ssid.endsWith(" ")) {
      altSsid.trim(); // Try without trailing space
    } else {
      altSsid = ssid + " "; // Try with trailing space
    }
    Serial.printf("[Wi-Fi] Retrying with alternate SSID: '%s'...\n", altSsid.c_str());
    WiFi.disconnect(false, false);
    delay(150);
    if (pass.length() > 0) {
      WiFi.begin(altSsid.c_str(), pass.c_str());
    } else {
      WiFi.begin(altSsid.c_str());
    }
    start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < 10000) {
      delay(500);
      Serial.print(".");
    }
    Serial.println();

    if (WiFi.status() == WL_CONNECTED) {
      Preferences wifiPrefs;
      wifiPrefs.begin("wifi_creds", false);
      wifiPrefs.putString("ssid", altSsid);
      wifiPrefs.putString("pass", pass);
      wifiPrefs.end();
    }
  }

  if (WiFi.status() == WL_CONNECTED) {
    String msg = "Connected! IP: " + WiFi.localIP().toString() + " (RSSI: " + String(WiFi.RSSI()) + "dBm)";
    Serial.printf("[Wi-Fi] %s\n", msg.c_str());
    if (notifyBle) sendBleResponse(msg);
    if (g_tftMutex && xSemaphoreTake(g_tftMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
      g_voiceStatus = "Listening for commands";
      xSemaphoreGive(g_tftMutex);
    }
    return true;
  } else {
    String msg = "Failed to connect to '" + ssid + "' (status: " + String((int)WiFi.status()) + " - " + getWiFiDisconnectReason(lastLoggedReason) + ")";
    Serial.printf("[Wi-Fi] %s\n", msg.c_str());
    if (notifyBle) sendBleResponse(msg);
    if (g_tftMutex && xSemaphoreTake(g_tftMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
      g_voiceStatus = "Wi-Fi Failed (BLE Ready)";
      g_voiceStatusUntil = millis() + 4000;
      xSemaphoreGive(g_tftMutex);
    }
    return false;
  }
}

void checkPendingWiFiReconnect() {
  if (!g_pendingWiFiReconnect) return;
  g_pendingWiFiReconnect = false;
  performWiFiConnect(g_newWiFiSSID, g_newWiFiPass, true);
}

String normalizeServerHost(String host) {
  host.trim();
  if (host.length() == 0) return "";
  if (host.startsWith("\"") && host.endsWith("\"") && host.length() >= 2) {
    host = host.substring(1, host.length() - 1);
    host.trim();
  }
  while (host.endsWith("/")) host.remove(host.length() - 1);
  if (!host.startsWith("http://") && !host.startsWith("https://")) {
    host = "http://" + host;
  }
  int schemeEnd = host.indexOf("://");
  String afterScheme = (schemeEnd >= 0) ? host.substring(schemeEnd + 3) : host;
  if (afterScheme.indexOf(':') < 0 && afterScheme.indexOf('/') < 0) {
    host += ":8000";
  }
  return host;
}

void loadServerHost() {
  Preferences srvPrefs;
  srvPrefs.begin("server_cfg", true);
  String saved = srvPrefs.getString("host", "");
  srvPrefs.end();
  String norm = normalizeServerHost(saved);
  g_serverHost = (norm.length() > 0) ? norm : String(SERVER_HOST);
  Serial.printf("[SERVER CFG] Active SERVER_HOST: %s\n", g_serverHost.c_str());
}

bool setServerHost(const String& rawHost, bool persist = true) {
  String norm = normalizeServerHost(rawHost);
  if (norm.length() == 0) return false;
  g_serverHost = norm;
  if (persist) {
    Preferences srvPrefs;
    srvPrefs.begin("server_cfg", false);
    srvPrefs.putString("host", g_serverHost);
    srvPrefs.end();
  }
  Serial.printf("[SERVER CFG] Updated SERVER_HOST -> %s\n", g_serverHost.c_str());
  return true;
}

void handleControlCommand(String rxValue, bool fromBle) {
  rxValue.trim();
  if (rxValue.length() == 0) return;

  Serial.printf("[%s CMD] %s\n", fromBle ? "BLE" : "SERIAL", rxValue.c_str());

  auto sendResp = [fromBle](const String& msg) {
    if (fromBle) sendBleResponse(msg);
    Serial.printf("[%s RESP] %s\n", fromBle ? "BLE" : "SERIAL", msg.c_str());
  };

  if (rxValue.equalsIgnoreCase("HELP")) {
    sendResp("Commands:\nWIFI:ssid,password\nHOST:http://ip:8000\nSCAN\nSTATUS\nCLEAR\nREBOOT");
    return;
  }

  if (rxValue.startsWith("HOST:") || rxValue.startsWith("host:")) {
    String rawHost = rxValue.substring(5);
    if (setServerHost(rawHost, true)) {
      sendResp("Server host updated: " + g_serverHost);
    } else {
      sendResp("Invalid server host.");
    }
    return;
  }

  if (rxValue.equalsIgnoreCase("CLEAR") || rxValue.equalsIgnoreCase("RESET")) {
    Preferences wifiPrefs;
    wifiPrefs.begin("wifi_creds", false);
    wifiPrefs.clear();
    wifiPrefs.end();
    sendResp("Cleared stored Wi-Fi. Reconnecting to default '" + String(WIFI_SSID) + "'...");
    g_newWiFiSSID = String(WIFI_SSID);
    g_newWiFiPass = String(WIFI_PASSWORD);
    g_pendingWiFiReconnect = true;
    return;
  }

  if (rxValue.equalsIgnoreCase("STATUS")) {
    String statusMsg = "Wi-Fi: ";
    if (WiFi.status() == WL_CONNECTED) {
      statusMsg += "Connected to \"" + WiFi.SSID() + "\" (IP: " + WiFi.localIP().toString() + ", RSSI: " + String(WiFi.RSSI()) + "dBm)";
    } else {
      statusMsg += "Offline / Status: " + String((int)WiFi.status()) + " (" + getWiFiDisconnectReason(lastLoggedReason) + ")";
    }
    statusMsg += " | Server: " + g_serverHost;
    sendResp(statusMsg);
    return;
  }

  if (rxValue.equalsIgnoreCase("SCAN")) {
    sendResp("Scanning 2.4GHz Wi-Fi...");
    int n = WiFi.scanNetworks();
    String scanResult = "Found " + String(n) + " nets:\n";
    for (int i = 0; i < n && i < 10; i++) {
      scanResult += String(i + 1) + ". " + WiFi.SSID(i) + " (" + String(WiFi.RSSI(i)) + "dBm)\n";
    }
    sendResp(scanResult);
    return;
  }

  if (rxValue.equalsIgnoreCase("REBOOT")) {
    sendResp("Rebooting ESP32-S3...");
    delay(500);
    ESP.restart();
    return;
  }

  // Parse WIFI credentials
  String ssid = "";
  String pass = "";

  if (rxValue.startsWith("WIFI:") || rxValue.startsWith("wifi:")) {
    String creds = rxValue.substring(5);
    int commaIdx = creds.indexOf(',');
    if (commaIdx >= 0) {
      ssid = creds.substring(0, commaIdx);
      pass = creds.substring(commaIdx + 1);
    } else {
      ssid = creds;
      pass = "";
    }
  } else if (rxValue.startsWith("{") && rxValue.endsWith("}")) {
    StaticJsonDocument<256> doc;
    if (deserializeJson(doc, rxValue) == DeserializationError::Ok) {
      ssid = (const char*)(doc["ssid"] | "");
      pass = (const char*)(doc["pass"] | doc["password"] | "");
      String newHost = (const char*)(doc["server_host"] | doc["host"] | "");
      if (newHost.length() > 0 && setServerHost(newHost, true)) {
        sendResp("Server host updated: " + g_serverHost);
        if (ssid.length() == 0) return;
      }
    }
  } else if (rxValue.indexOf(',') > 0) {
    int commaIdx = rxValue.indexOf(',');
    ssid = rxValue.substring(0, commaIdx);
    pass = rxValue.substring(commaIdx + 1);
  }

  // Strip enclosing quotes if provided
  if (ssid.startsWith("\"") && ssid.endsWith("\"") && ssid.length() >= 2) {
    ssid = ssid.substring(1, ssid.length() - 1);
  }
  if (pass.startsWith("\"") && pass.endsWith("\"") && pass.length() >= 2) {
    pass = pass.substring(1, pass.length() - 1);
  }

  if (ssid.length() > 0) {
    Serial.printf("[PROVISION] Saving Wi-Fi: SSID='%s'\n", ssid.c_str());

    Preferences wifiPrefs;
    wifiPrefs.begin("wifi_creds", false);
    wifiPrefs.putString("ssid", ssid);
    wifiPrefs.putString("pass", pass);
    wifiPrefs.end();

    sendResp("Saved SSID: '" + ssid + "'. Connecting...");
    g_newWiFiSSID = ssid;
    g_newWiFiPass = pass;
    g_pendingWiFiReconnect = true;
  } else {
    sendResp("Format Error! Send WIFI:ssid,password");
  }
}

class BleRxCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pCharacteristic, NimBLEConnInfo& connInfo) override {
    String rxValue = String(pCharacteristic->getValue().c_str());
    handleControlCommand(rxValue, true);
  }
};

static BleServerCallbacks g_bleServerCallbacks;
static BleRxCallbacks     g_bleRxCallbacks;

void setupBLE() {
  NimBLEDevice::init("SmartHome");
  pBleServer = NimBLEDevice::createServer();
  pBleServer->setCallbacks(&g_bleServerCallbacks);

  NimBLEService* pService = pBleServer->createService(BLE_SERVICE_UUID);

  pTxCharacteristic = pService->createCharacteristic(
    BLE_CHARACTERISTIC_UUID_TX,
    NIMBLE_PROPERTY::NOTIFY
  );

  NimBLECharacteristic* pRxCharacteristic = pService->createCharacteristic(
    BLE_CHARACTERISTIC_UUID_RX,
    NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR
  );
  pRxCharacteristic->setCallbacks(&g_bleRxCallbacks);

  pService->start();

  NimBLEAdvertising* pAdvertising = NimBLEDevice::getAdvertising();
  pAdvertising->setName("SmartHome");

  NimBLEAdvertisementData advData;
  advData.setName("SmartHome");
  advData.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
  pAdvertising->setAdvertisementData(advData);

  NimBLEAdvertisementData scanData;
  scanData.setName("SmartHome");
  scanData.addServiceUUID(BLE_SERVICE_UUID);
  pAdvertising->setScanResponseData(scanData);
  pAdvertising->enableScanResponse(true);
  pAdvertising->start();

  Serial.println("[BLE] Provisioning service active & advertising as 'SmartHome' via NimBLE.");
}

// ============================================================
//  CALIBRATION / RISK THRESHOLDS
//  Change these after real-world calibration.
// ============================================================
#define TEMP_HIGH_C        35.0f   // °C  → temperature risk
#define HUMIDITY_HIGH_PCT  80.0f   // %   → humidity risk (condensation / mould)
#define MQ2_RISK_ADC       2000    // 0–4095 ADC raw → gas/smoke risk
#define PIR_RISK_STATE     1       // 1 = motion detected alert

// ============================================================
//  AUDIO / VAD SETTINGS
// ============================================================
const uint32_t SAMPLE_RATE       = 16000;
const float    MAX_RECORD_SECS   = 3.0f;
const int      NUM_SAMPLES       = (int)(SAMPLE_RATE * MAX_RECORD_SECS);
const int      WAV_HEADER_SIZE   = 44;
const int      MAX_AUDIO_BYTES   = NUM_SAMPLES * 2;
const int      WAV_SIZE          = WAV_HEADER_SIZE + MAX_AUDIO_BYTES;

const int      VAD_WINDOW_SAMPLES = 320;    // 20 ms window @ 16 kHz
const int      PRE_ROLL_SAMPLES   = 3200;   // 200 ms pre-roll buffer
const uint32_t SILENCE_END_MS     = 500;    // 500 ms silence → stop recording
const uint32_t MIN_SPEECH_MS      = 250;    // minimum valid utterance
const float    NOISE_ALPHA        = 0.05f;
const float    NOISE_MULTIPLIER   = 1.30f;  // Balanced multiplier for MAX4466 voice detection
const float    NOISE_MARGIN       = 10.0f;
const float    MIN_RMS_THRESHOLD  = 18.0f;  // Restored responsive threshold

// ============================================================
//  GLOBALS
// ============================================================

// --- ADC ---
adc_continuous_handle_t adcHandle   = nullptr;
uint8_t                 wavData[WAV_SIZE];

// --- DHT sensor object (defined AFTER the macros above) ---
DHT dht(DHT_PIN, DHT_TYPE);

// --- Sensor state ---
float         g_temperature = NAN;
float         g_humidity    = NAN;
int           g_motion      = 0;        // PIR motion state (0 = clear, 1 = detected)
int           g_gasRaw      = 0;

// --- Sensor timing ---
unsigned long lastDHT   = 0;
unsigned long lastPrint = 0;

// ============================================================
//  WAV HELPERS
// ============================================================
void write16(uint8_t* p, uint16_t v) {
  p[0] = v & 0xFF;
  p[1] = (v >> 8) & 0xFF;
}

void write32(uint8_t* p, uint32_t v) {
  p[0] = v & 0xFF;
  p[1] = (v >> 8) & 0xFF;
  p[2] = (v >> 16) & 0xFF;
  p[3] = (v >> 24) & 0xFF;
}

void writeWavHeader(uint8_t* h, uint32_t audioBytes) {
  uint32_t total = WAV_HEADER_SIZE + audioBytes;
  memcpy(h,      "RIFF", 4); write32(h + 4,  total - 8);
  memcpy(h + 8,  "WAVE", 4);
  memcpy(h + 12, "fmt ", 4); write32(h + 16, 16);
  write16(h + 20, 1);                 // PCM
  write16(h + 22, 1);                 // mono
  write32(h + 24, SAMPLE_RATE);
  write32(h + 28, SAMPLE_RATE * 2);  // byte rate
  write16(h + 32, 2);                 // block align
  write16(h + 34, 16);                // 16-bit
  memcpy(h + 36, "data", 4); write32(h + 40, audioBytes);
}

uint32_t readWavDataSize() {
  return (uint32_t)wavData[40]
       | ((uint32_t)wavData[41] << 8)
       | ((uint32_t)wavData[42] << 16)
       | ((uint32_t)wavData[43] << 24);
}

// ============================================================
//  ADC CONTINUOUS  (mic on GPIO4 / ADC1_CH3)
// ============================================================
bool setupADC() {
  adc_continuous_handle_cfg_t hcfg = {};
  hcfg.max_store_buf_size = 2048;
  hcfg.conv_frame_size    = 256;
  hcfg.flags.flush_pool   = 1;

  if (adc_continuous_new_handle(&hcfg, &adcHandle) != ESP_OK) {
    Serial.println("[ADC ERROR] adc_continuous_new_handle failed");
    return false;
  }

  adc_digi_pattern_config_t pat[2] = {};
  pat[0].atten     = ADC_ATTEN_DB_12;
  pat[0].channel   = MIC_ADC_CHANNEL;
  pat[0].unit      = ADC_UNIT_1;
  pat[0].bit_width = ADC_BITWIDTH_12;

  pat[1].atten     = ADC_ATTEN_DB_12;
  pat[1].channel   = MQ2_ADC_CHANNEL;
  pat[1].unit      = ADC_UNIT_1;
  pat[1].bit_width = ADC_BITWIDTH_12;

  adc_continuous_config_t cfg = {};
  cfg.sample_freq_hz = SAMPLE_RATE * 2;
  cfg.conv_mode      = ADC_CONV_SINGLE_UNIT_1;
  cfg.format         = ADC_DIGI_OUTPUT_FORMAT_TYPE2;
  cfg.pattern_num    = 2;
  cfg.adc_pattern    = pat;

  if (adc_continuous_config(adcHandle, &cfg) != ESP_OK) {
    Serial.println("[ADC ERROR] adc_continuous_config failed");
    return false;
  }
  if (adc_continuous_start(adcHandle) != ESP_OK) {
    Serial.println("[ADC ERROR] adc_continuous_start failed");
    return false;
  }
  return true;
}

bool readAdcSample(uint16_t &sample, uint32_t timeoutMs) {
  static uint8_t  adcBuf[1024];
  static uint32_t bufBytes = 0;
  static uint32_t bufPos   = 0;

  while (true) {
    if (bufPos + sizeof(adc_digi_output_data_t) <= bufBytes) {
      adc_digi_output_data_t *item = (adc_digi_output_data_t *)(adcBuf + bufPos);
      bufPos += sizeof(adc_digi_output_data_t);
      if (item->type2.channel == MIC_ADC_CHANNEL) {
        sample = item->type2.data;
        return true;
      } else if (item->type2.channel == MQ2_ADC_CHANNEL) {
        g_gasRaw = item->type2.data;
      }
      continue;
    }
    bufPos = bufBytes = 0;
    esp_err_t err = adc_continuous_read(adcHandle, adcBuf, sizeof(adcBuf), &bufBytes, timeoutMs);
    if (err != ESP_OK) {
      // Auto-recover from DMA buffer overflow or timeout
      adc_continuous_stop(adcHandle);
      adc_continuous_start(adcHandle);
      return false;
    }
  }
}

// ============================================================
//  I2S AUDIO PLAYBACK (MAX98357A on GPIO 15, 16, 17)
// ============================================================
i2s_chan_handle_t tx_chan = NULL;

bool setupI2S() {
  i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  chan_cfg.dma_desc_num = 8;
  chan_cfg.dma_frame_num = 512;
  if (i2s_new_channel(&chan_cfg, &tx_chan, NULL) != ESP_OK) {
    Serial.println("[I2S ERROR] i2s_new_channel failed");
    return false;
  }

  i2s_std_config_t std_cfg = {
    .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(16000),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED,
      .bclk = (gpio_num_t)I2S_BCLK_PIN,
      .ws   = (gpio_num_t)I2S_LRC_PIN,
      .dout = (gpio_num_t)I2S_DOUT_PIN,
      .din  = I2S_GPIO_UNUSED,
      .invert_flags = {
        .mclk_inv = false,
        .bclk_inv = false,
        .ws_inv   = false,
      },
    },
  };

  if (i2s_channel_init_std_mode(tx_chan, &std_cfg) != ESP_OK) {
    Serial.println("[I2S ERROR] i2s_channel_init_std_mode failed");
    return false;
  }
  if (i2s_channel_enable(tx_chan) != ESP_OK) {
    Serial.println("[I2S ERROR] i2s_channel_enable failed");
    return false;
  }
  Serial.println("[INIT] I2S MAX98357A speaker ready (16kHz Stereo on pins 15, 16, 17).");
  return true;
}

void playAudioUrl(const char* urlPath) {
  if (!tx_chan || !urlPath || strlen(urlPath) == 0) return;
  String fullUrl = g_serverHost + urlPath;
  Serial.printf("[AUDIO] Streaming: %s\n", fullUrl.c_str());
  HTTPClient audioHttp;
  audioHttp.begin(fullUrl);
  audioHttp.setTimeout(5000);
  int code = audioHttp.GET();
  if (code == 200) {
    WiFiClient *stream = audioHttp.getStreamPtr();
    // Skip 44-byte WAV header
    uint8_t header[44];
    int headerRead = 0;
    while (headerRead < 44 && (stream->connected() || stream->available())) {
      if (stream->available()) {
        header[headerRead++] = stream->read();
      } else {
        delay(1);
      }
    }

    // Pre-buffer 16384 bytes (~0.25s) before starting playback to prevent underruns
    unsigned long waitStart = millis();
    while (stream->available() < 16384 && stream->connected() && millis() - waitStart < 400) {
      delay(5);
    }

    // Read in strict 4-byte aligned blocks (16-bit stereo = 4 bytes per frame)
    uint8_t pcmBuf[2048]; // 2048 bytes = 512 stereo frames
    size_t bytes_written = 0;
    g_voiceStatus = "Speaking...";
    while (stream->connected() || stream->available()) {
      int avail = stream->available();
      if (avail >= 4) {
        // Read strictly in multiples of 4 bytes!
        int toRead = min(avail, (int)sizeof(pcmBuf));
        toRead -= (toRead % 4); // Always align to 4-byte stereo frame boundary!
        int readBytes = stream->readBytes(pcmBuf, toRead);
        if (readBytes > 0) {
          i2s_channel_write(tx_chan, pcmBuf, readBytes, &bytes_written, portMAX_DELAY);
        }
      } else {
        delay(1);
      }
    }
    Serial.println("[AUDIO] Playback finished.");
    delay(250); // Pause so MAX4466 microphone does not pick up trailing room echo
  } else {
    Serial.printf("[AUDIO ERROR] HTTP GET returned code %d\n", code);
  }
  audioHttp.end();
}

// ============================================================
//  SENSOR READING  (executed on Core 0 in background task)
// ============================================================
void readSensors() {
  unsigned long now = millis();
#if !ENABLE_MIC
  // Sensor-only mode: read MQ-2 directly while the microphone ADC is disabled.
  g_gasRaw = analogRead(MQ2_PIN);
#endif

  // 1. PIR Motion Sensor (every 80 ms with 2-sample debounce filter)
  static unsigned long lastPIR = 0;
  if (now - lastPIR >= 80) {
    lastPIR = now;
    static int pirDebounce = 0;
    int raw = digitalRead(PIR_PIN);
    if (raw == HIGH) {
      pirDebounce++;
      if (pirDebounce >= 2) g_motion = 1;
    } else {
      pirDebounce = 0;
      g_motion = 0;
    }
  }

  // 2. DHT22: read temperature and humidity every 2.5 s
  if (now - lastDHT >= 2500) {
    lastDHT = now;
    float t = dht.readTemperature();
    float h = dht.readHumidity();
    if (!isnan(t) && !isnan(h)) {
      g_temperature = t;
      g_humidity    = h;
    }
  }
}

// ============================================================
//  RISK ASSESSMENT  (simple threshold logic)
//  Returns: riskHigh (true/false), fills riskReason string
// ============================================================
bool assessRisk(String &riskReason) {
  bool riskHigh = false;
  riskReason = "";

  if (!isnan(g_temperature) && g_temperature > TEMP_HIGH_C) {
    riskHigh = true; riskReason += "HIGH_TEMP ";
  }
  if (!isnan(g_humidity) && g_humidity > HUMIDITY_HIGH_PCT) {
    riskHigh = true; riskReason += "HIGH_HUMIDITY ";
  }
  if (g_gasRaw > MQ2_RISK_ADC) {
    riskHigh = true; riskReason += "GAS/SMOKE ";
  }
  if (g_motion == PIR_RISK_STATE) {
    riskHigh = true; riskReason += "MOTION_DETECTED ";
  }

  if (!riskHigh) riskReason = "ALL_CLEAR";
  return riskHigh;
}

// ============================================================
//  SENSOR PRINT  (once per second)
// ============================================================
void printSensors() {
  unsigned long now = millis();
  if (now - lastPrint < 1000) return;
  lastPrint = now;

  String riskReason;
  bool riskHigh = assessRisk(riskReason);

  Serial.println("\n---------- SENSOR DATA ----------");
  if (isnan(g_temperature) || isnan(g_humidity)) {
    Serial.println("DHT22      : NOT DETECTED (check GPIO1 wiring)");
  } else {
    Serial.printf("Temperature: %.1f C  (risk > %.0f C)\n",   g_temperature, TEMP_HIGH_C);
    Serial.printf("Humidity   : %.1f %%  (risk > %.0f %%)\n", g_humidity,    HUMIDITY_HIGH_PCT);
  }
  Serial.printf("PIR Motion : %s (GPIO%d)\n", g_motion ? "MOTION DETECTED" : "CLEAR", PIR_PIN);
  Serial.printf("MQ-2 ADC   : %d / 4095  (risk > %d)\n", g_gasRaw, MQ2_RISK_ADC);
  Serial.printf("Risk       : %s  [%s]\n", riskHigh ? "HIGH" : "LOW", riskReason.c_str());
  Serial.println("---------------------------------");
}

// ============================================================
//  TFT DISPLAY UI FUNCTIONS (Zero-Flicker Partial Redraw)
// ============================================================
void drawStaticUI() {
  if (g_tftMutex && xSemaphoreTake(g_tftMutex, pdMS_TO_TICKS(500)) != pdTRUE) return;

  tft.fillScreen(ILI9341_BLACK);

  // Top Title Bar (Navy Blue)
  tft.fillRect(0, 0, 320, 30, ILI9341_NAVY);
  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(8, 7);
  tft.print("SMART HOME");

  // Top Right Info Pill
  tft.fillRoundRect(200, 4, 114, 22, 4, ILI9341_DARKCYAN);
  tft.drawRoundRect(200, 4, 114, 22, 4, ILI9341_CYAN);
  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(1);
  tft.setCursor(212, 11);
  tft.print("SYSTEM READY");

  // Environmental Sensors Card (Left: x=8, y=34, w=150, h=152)
  tft.drawRoundRect(8, 34, 150, 152, 6, ILI9341_CYAN);
  tft.fillRect(14, 28, 95, 12, ILI9341_BLACK);
  tft.setTextColor(ILI9341_CYAN);
  tft.setTextSize(1);
  tft.setCursor(18, 30);
  tft.print("ENVIRONMENT");

  // Left static labels
  tft.setTextColor(ILI9341_LIGHTGREY);
  tft.setCursor(14, 46);  tft.print("TEMPERATURE:");
  tft.setCursor(14, 78);  tft.print("HUMIDITY:");
  tft.setCursor(14, 110); tft.print("AIR / GAS ADC:");
  tft.setCursor(14, 142); tft.print("PIR MOTION SENSOR:");

  // Actuator Devices Card (Right: x=162, y=34, w=150, h=152)
  tft.drawRoundRect(162, 34, 150, 152, 6, ILI9341_MAGENTA);
  tft.fillRect(168, 28, 85, 12, ILI9341_BLACK);
  tft.setTextColor(ILI9341_MAGENTA);
  tft.setTextSize(1);
  tft.setCursor(172, 30);
  tft.print("ACTUATORS");

  // Right static labels dynamically rendered from devices[i].name
  const int yPositions[5] = {48, 74, 100, 126, 152};
  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(1);
  for (int i = 0; i < NUM_DEVICES; i++) {
    tft.setCursor(170, yPositions[i]);
    char buf[22];
    snprintf(buf, sizeof(buf), "%d. %-10.10s:", i + 1, devices[i].name);
    tft.print(buf);
  }

  // Voice Assistant hint on actuators card
  tft.fillRoundRect(166, 168, 142, 14, 3, ILI9341_NAVY);
  tft.setTextColor(ILI9341_CYAN);
  tft.setTextSize(1);
  tft.setCursor(172, 171);
  tft.print("VOICE COMMAND READY");

  // Bottom Status Bar (x=8, y=190, w=304, h=44)
  tft.drawRoundRect(8, 190, 304, 44, 6, ILI9341_DARKGREY);

  if (g_tftMutex) xSemaphoreGive(g_tftMutex);
}

void updateActuatorLabel(int idx) {
  if (idx < 0 || idx >= NUM_DEVICES) return;
  const int yPositions[5] = {48, 74, 100, 126, 152};
  if (g_tftMutex && xSemaphoreTake(g_tftMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
    tft.fillRect(168, yPositions[idx], 90, 12, ILI9341_BLACK);
    tft.setCursor(170, yPositions[idx]);
    tft.setTextColor(ILI9341_WHITE, ILI9341_BLACK);
    tft.setTextSize(1);
    char buf[22];
    snprintf(buf, sizeof(buf), "%d. %-10.10s:", idx + 1, devices[idx].name);
    tft.print(buf);
    xSemaphoreGive(g_tftMutex);
  }
}

void updateDynamicUI(bool forceRepaint = false) {
  static float  lastT = -999.0f;
  static float  lastH = -999.0f;
  static int    lastG = -999;
  static int    lastM = -1;
  static int    lastStates[5] = {-1, -1, -1, -1, -1};
  static String lastVoice = "";
  static String lastRisk = "";
  static unsigned long lastForce = 0;
  static bool   firstRun = true;

  unsigned long now = millis();
  bool force = forceRepaint || firstRun || (now - lastForce >= 3000);
  if (force) {
    lastForce = now;
    firstRun = false;
  }

  // 1. Temperature slot (x=14, y=57, text size 2)
  if (force || fabs(g_temperature - lastT) >= 0.3f || (isnan(g_temperature) != isnan(lastT))) {
    lastT = g_temperature;
    tft.setTextSize(2);
    tft.setCursor(14, 57);
    if (isnan(g_temperature)) {
      tft.setTextColor(ILI9341_ORANGE, ILI9341_BLACK);
      tft.print("NO DHT  ");
    } else {
      tft.setTextColor(g_temperature > TEMP_HIGH_C ? ILI9341_RED : ILI9341_GREEN, ILI9341_BLACK);
      tft.printf("%4.1f C ", g_temperature);
    }
  }

  // 2. Humidity slot (x=14, y=89, text size 2)
  if (force || fabs(g_humidity - lastH) >= 1.0f || (isnan(g_humidity) != isnan(lastH))) {
    lastH = g_humidity;
    tft.setTextSize(2);
    tft.setCursor(14, 89);
    if (isnan(g_humidity)) {
      tft.setTextColor(ILI9341_ORANGE, ILI9341_BLACK);
      tft.print("NO DHT  ");
    } else {
      tft.setTextColor(g_humidity > HUMIDITY_HIGH_PCT ? ILI9341_RED : ILI9341_YELLOW, ILI9341_BLACK);
      tft.printf("%4.1f %% ", g_humidity);
    }
  }

  // 3. Gas ADC slot (x=14, y=121, text size 2)
  if (force || abs(g_gasRaw - lastG) >= 30 || ((g_gasRaw > MQ2_RISK_ADC) != (lastG > MQ2_RISK_ADC))) {
    lastG = g_gasRaw;
    tft.setTextSize(2);
    tft.setCursor(14, 121);
    if (g_gasRaw > MQ2_RISK_ADC) {
      tft.setTextColor(ILI9341_RED, ILI9341_BLACK);
      tft.printf("%4d RISK", g_gasRaw);
    } else {
      tft.setTextColor(ILI9341_GREEN, ILI9341_BLACK);
      tft.printf("%4d SAFE", g_gasRaw);
    }
  }

  // 4. PIR Motion slot (x=14, y=153, text size 2)
  if (force || g_motion != lastM) {
    lastM = g_motion;
    tft.setTextSize(2);
    tft.setCursor(14, 153);
    if (g_motion == 1) {
      tft.setTextColor(ILI9341_RED, ILI9341_BLACK);
      tft.print("DETECTED!  ");
    } else {
      tft.setTextColor(ILI9341_GREEN, ILI9341_BLACK);
      tft.print("ALL CLEAR  ");
    }
  }

  // 5. Actuator State slots (x=262, text size 1)
  const int yPositions[5] = {48, 74, 100, 126, 152};
  for (int i = 0; i < NUM_DEVICES; i++) {
    int curState = devices[i].state ? 1 : 0;
    if (force || curState != lastStates[i]) {
      lastStates[i] = curState;
      tft.setTextSize(1);
      tft.setCursor(262, yPositions[i]);
      if (devices[i].state) {
        tft.setTextColor(ILI9341_GREEN, ILI9341_BLACK);
        tft.print("ON ");
      } else {
        tft.setTextColor(ILI9341_RED, ILI9341_BLACK);
        tft.print("OFF");
      }
    }
  }

  // 6. Bottom Bar: AI Answer Display (Multi-line Yellow) or Standard Status
  static bool wasAIAnswer = false;
  if (g_displayingAIAnswer) {
    if (millis() - g_aiAnswerTime > 6000) {
      g_displayingAIAnswer = false;
    }
  }

  if (g_displayingAIAnswer) {
    wasAIAnswer = true;
    tft.setTextSize(1);
    tft.setTextColor(ILI9341_YELLOW, ILI9341_BLACK);
    
    // Line 1 (y=195)
    tft.setCursor(14, 195);
    String l1 = "AI: " + g_aiAnswerText.substring(0, 44);
    char b1[52];
    snprintf(b1, sizeof(b1), "%-48.48s", l1.c_str());
    tft.print(b1);
    
    // Line 2 (y=207)
    tft.setCursor(14, 207);
    String l2 = (g_aiAnswerText.length() > 44) ? g_aiAnswerText.substring(44, 92) : "";
    char b2[52];
    snprintf(b2, sizeof(b2), "%-48.48s", l2.c_str());
    tft.print(b2);

    // Line 3 (y=219)
    tft.setCursor(14, 219);
    String l3 = (g_aiAnswerText.length() > 92) ? g_aiAnswerText.substring(92, 140) : "";
    char b3[52];
    snprintf(b3, sizeof(b3), "%-48.48s", l3.c_str());
    tft.print(b3);
    return;
  } else if (wasAIAnswer) {
    wasAIAnswer = false;
    tft.fillRect(9, 191, 302, 42, ILI9341_BLACK);
    lastVoice = "";
    lastRisk = "";
  }

  // Auto-reset temporary voice status back to listening after timeout
  if (g_voiceStatusUntil > 0 && millis() > g_voiceStatusUntil) {
    g_voiceStatusUntil = 0;
    if (!g_displayingAIAnswer) {
      g_voiceStatus = "Listening for commands";
    }
  }

  // Standard Bottom Bar Line 1: Voice Assistant Status (y=198)
  if (force || g_voiceStatus != lastVoice) {
    lastVoice = g_voiceStatus;
    tft.setTextSize(1);
    tft.setTextColor(ILI9341_CYAN, ILI9341_BLACK);
    tft.setCursor(14, 198);
    char vBuf[50];
    snprintf(vBuf, sizeof(vBuf), "VOICE: %-38.38s", g_voiceStatus.c_str());
    tft.print(vBuf);
  }

  // Standard Bottom Bar Line 2: System / Motion Alert Status (y=214)
  String riskReason;
  bool isRisk = assessRisk(riskReason);
  if (force || riskReason != lastRisk) {
    lastRisk = riskReason;
    tft.setTextSize(1);
    tft.setCursor(14, 214);
    char rBuf[50];
    if (g_motion == 1) {
      tft.setTextColor(ILI9341_RED, ILI9341_BLACK);
      snprintf(rBuf, sizeof(rBuf), "ALERT: MOTION DETECTED!              ");
      tft.print(rBuf);
    } else if (isRisk) {
      tft.setTextColor(ILI9341_RED, ILI9341_BLACK);
      snprintf(rBuf, sizeof(rBuf), "ALERT: %-30.30s", riskReason.c_str());
      tft.print(rBuf);
    } else {
      tft.setTextColor(ILI9341_GREEN, ILI9341_BLACK);
      tft.print("STATUS: ALL SYSTEMS CLEAR [NORMAL]        ");
    }
  }
}

// Background FreeRTOS task running sensors on Core 0
// ============================================================
//  CENTRALIZED WIRED EXECUTION + AUTHENTICATED WS (/ws/mcu) + /telemetry
// ============================================================
WebServer s3Server(80);
WiFiClient mcuWsClient;
bool g_s3ServerStarted = false;
bool g_mcuWsConnected = false;
volatile bool g_telemetryDirty = false;

bool executeWiredDevice(int idx, bool turnOn, bool &confirmedOut) {
  if (idx < 0 || idx >= NUM_DEVICES) return false;
  if (devices[idx].isWireless || devices[idx].pin == 255) return false;
  digitalWrite(devices[idx].pin, turnOn ? HIGH : LOW);
  delayMicroseconds(50);
  int readBack = digitalRead(devices[idx].pin);
  confirmedOut = (readBack == HIGH);
  if (confirmedOut != turnOn) return false;
  devices[idx].state = confirmedOut;
  setVoiceStatus(String(devices[idx].name) + " -> " + (confirmedOut ? "ON" : "OFF"), 2500);
  g_telemetryDirty = true;
  Serial.printf("[WIRED EXEC] %s (GPIO %d) -> %s (confirmed)\n",
                devices[idx].id, devices[idx].pin, confirmedOut ? "ON" : "OFF");
  return true;
}

int findWiredDeviceIndex(const char* devId) {
  if (!devId) return -1;
  for (int i = 0; i < NUM_DEVICES; i++) {
    if (strcasecmp(devId, devices[i].id) == 0 && !devices[i].isWireless && devices[i].pin != 255) {
      return i;
    }
  }
  return -1;
}

void wsSendTextFrame(WiFiClient &client, const String &payload, uint8_t opcode = 0x81) {
  if (!client.connected()) return;
  size_t len = payload.length();
  uint8_t header[10];
  size_t hlen = 2;
  header[0] = opcode;
  if (len <= 125) {
    header[1] = 0x80 | (uint8_t)len;
  } else if (len <= 65535) {
    header[1] = 0x80 | 126;
    header[2] = (len >> 8) & 0xFF;
    header[3] = len & 0xFF;
    hlen = 4;
  } else {
    return;
  }
  uint8_t mask[4] = {
    (uint8_t)(esp_random() & 0xFF),
    (uint8_t)(esp_random() & 0xFF),
    (uint8_t)(esp_random() & 0xFF),
    (uint8_t)(esp_random() & 0xFF)
  };
  client.write(header, hlen);
  client.write(mask, 4);
  const uint8_t *raw = (const uint8_t *)payload.c_str();
  uint8_t buf[256];
  size_t pos = 0;
  while (pos < len) {
    size_t chunk = min((size_t)sizeof(buf), len - pos);
    for (size_t i = 0; i < chunk; i++) {
      buf[i] = raw[pos + i] ^ mask[(pos + i) & 3];
    }
    client.write(buf, chunk);
    pos += chunk;
  }
}

void parseServerHostPort(String &hostOut, uint16_t &portOut) {
  String s = g_serverHost;
  s.replace("http://", "");
  s.replace("https://", "");
  int slash = s.indexOf('/');
  if (slash >= 0) s = s.substring(0, slash);
  int colon = s.indexOf(':');
  if (colon >= 0) {
    hostOut = s.substring(0, colon);
    portOut = (uint16_t)s.substring(colon + 1).toInt();
  } else {
    hostOut = s;
    portOut = 80;
  }
}

bool connectMcuWebSocket() {
  if (WiFi.status() != WL_CONNECTED) return false;
  if (strlen(MCU_TOKEN_SECRET) == 0) return false;
  String host;
  uint16_t port = 8000;
  parseServerHostPort(host, port);
  mcuWsClient.stop();
  if (!mcuWsClient.connect(host.c_str(), port, 1500)) {
    return false;
  }
  String req = String("GET /ws/mcu HTTP/1.1\r\n") +
               "Host: " + host + ":" + String(port) + "\r\n" +
               "Upgrade: websocket\r\n" +
               "Connection: Upgrade\r\n" +
               "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n" +
               "Sec-WebSocket-Version: 13\r\n" +
               "Authorization: Bearer " + String(MCU_TOKEN_SECRET) + "\r\n\r\n";
  mcuWsClient.print(req);
  unsigned long t0 = millis();
  String statusLine = "";
  while (millis() - t0 < 1500) {
    if (mcuWsClient.available()) {
      statusLine = mcuWsClient.readStringUntil('\n');
      break;
    }
    delay(5);
  }
  if (statusLine.indexOf("101") < 0) {
    mcuWsClient.stop();
    return false;
  }
  while (mcuWsClient.available()) {
    String hdr = mcuWsClient.readStringUntil('\n');
    if (hdr == "\r" || hdr.length() == 0) break;
  }
  g_mcuWsConnected = true;
  g_telemetryDirty = true;
  Serial.println("[MCU WS] Connected to /ws/mcu!");
  return true;
}

void handleMcuWsIncoming() {
  if (!g_mcuWsConnected) return;
  if (!mcuWsClient.connected()) {
    g_mcuWsConnected = false;
    mcuWsClient.stop();
    return;
  }
  while (mcuWsClient.available() >= 2) {
    uint8_t b0 = mcuWsClient.read();
    uint8_t b1 = mcuWsClient.read();
    uint8_t opcode = b0 & 0x0F;
    bool masked = (b1 & 0x80) != 0;
    uint64_t len = b1 & 0x7F;
    if (len == 126) {
      while (mcuWsClient.available() < 2) delay(1);
      len = ((uint16_t)mcuWsClient.read() << 8) | mcuWsClient.read();
    } else if (len == 127) {
      mcuWsClient.stop();
      g_mcuWsConnected = false;
      return;
    }
    uint8_t mask[4] = {0, 0, 0, 0};
    if (masked) {
      while (mcuWsClient.available() < 4) delay(1);
      mcuWsClient.readBytes(mask, 4);
    }
    if (len > 4096) {
      mcuWsClient.stop();
      g_mcuWsConnected = false;
      return;
    }
    String msg = "";
    msg.reserve((unsigned int)len);
    for (uint64_t i = 0; i < len; i++) {
      unsigned long wt = millis();
      while (!mcuWsClient.available() && millis() - wt < 500) delay(1);
      if (!mcuWsClient.available()) break;
      uint8_t c = mcuWsClient.read();
      if (masked) c ^= mask[i & 3];
      msg += (char)c;
    }
    if (opcode == 0x08) {
      mcuWsClient.stop();
      g_mcuWsConnected = false;
      return;
    } else if (opcode == 0x09) {
      wsSendTextFrame(mcuWsClient, msg, 0x8A); // Pong
      continue;
    } else if (opcode != 0x01) {
      continue;
    }

    JsonDocument doc;
    if (deserializeJson(doc, msg)) continue;
    if (strcmp(doc["type"] | "", "command") == 0) {
      const char* reqId  = doc["request_id"]    | "";
      const char* devId  = doc["target_device"] | "";
      const char* action = doc["action"]        | "";
      int idx = findWiredDeviceIndex(devId);
      bool validAct = (strcmp(action, "on") == 0 || strcmp(action, "off") == 0 ||
                       strcmp(action, "turn_on") == 0 || strcmp(action, "turn_off") == 0);
      bool turnOn = (strcmp(action, "on") == 0 || strcmp(action, "turn_on") == 0);

      JsonDocument ack;
      ack["type"] = "result";
      ack["request_id"] = reqId;
      bool confirmed = false;
      if (idx >= 0 && validAct && executeWiredDevice(idx, turnOn, confirmed)) {
        ack["ok"] = true;
        ack["state"] = confirmed;
      } else {
        ack["ok"] = false;
        ack["error"] = "Invalid device or execution mismatch";
      }
      String out;
      serializeJson(ack, out);
      wsSendTextFrame(mcuWsClient, out);
    }
  }
}

void setupS3HttpServer() {
  if (g_s3ServerStarted) return;
  s3Server.on("/status", []() {
    JsonDocument doc;
    doc["status"] = "online";
    doc["hub_ip"] = WiFi.localIP().toString();
    doc["server_host"] = g_serverHost;
    doc["motion"] = (g_motion == 1);
    JsonObject devs = doc["devices"].to<JsonObject>();
    for (int i = 0; i < NUM_DEVICES; i++) {
      if (!devices[i].isWireless) devs[devices[i].id] = devices[i].state;
    }
    String out;
    serializeJson(doc, out);
    s3Server.send(200, "application/json", out);
  });

  s3Server.on("/actuate", []() {
    String dev = s3Server.arg("device");
    String act = s3Server.arg("action");
    int idx = findWiredDeviceIndex(dev.c_str());
    bool validAct = (act == "on" || act == "off" || act == "turn_on" || act == "turn_off");
    bool turnOn = (act == "on" || act == "turn_on");
    bool confirmed = false;
    if (idx >= 0 && validAct && executeWiredDevice(idx, turnOn, confirmed)) {
      s3Server.send(200, "application/json", String("{\"ok\":true,\"state\":") + (confirmed ? "true" : "false") + "}");
    } else {
      s3Server.send(404, "application/json", "{\"ok\":false,\"error\":\"invalid wired device or action\"}");
    }
  });

  s3Server.on("/config", []() {
    String rawHost = s3Server.arg("host");
    if (rawHost.length() == 0) rawHost = s3Server.arg("server_host");
    if (rawHost.length() == 0 && s3Server.hasArg("plain")) {
      JsonDocument doc;
      if (deserializeJson(doc, s3Server.arg("plain")) == DeserializationError::Ok) {
        rawHost = (const char*)(doc["server_host"] | doc["host"] | "");
      }
    }
    if (rawHost.length() > 0 && setServerHost(rawHost, true)) {
      mcuWsClient.stop();
      g_mcuWsConnected = false;
      s3Server.send(200, "application/json", String("{\"ok\":true,\"server_host\":\"") + g_serverHost + "\"}");
    } else if (rawHost.length() == 0) {
      s3Server.send(200, "application/json", String("{\"ok\":true,\"server_host\":\"") + g_serverHost + "\"}");
    } else {
      s3Server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid server_host\"}");
    }
  });

  s3Server.begin();
  g_s3ServerStarted = true;
  Serial.println("[HTTP SERVER] S3 /actuate, /status & /config listening on Port 80.");
}

void pushTelemetryToServer() {
  if (WiFi.status() != WL_CONNECTED) return;
  static unsigned long lastPushMs = 0;
  static unsigned long lastWsTryMs = 0;
  static int lastMotion = -1;
  static bool lastStates[5] = {false, false, false, false, false};

  unsigned long now = millis();
  if (!g_mcuWsConnected && (now - lastWsTryMs >= 4000)) {
    lastWsTryMs = now;
    connectMcuWebSocket();
  }

  bool changed = g_telemetryDirty || (g_motion != lastMotion);
  for (int i = 0; i < NUM_DEVICES; i++) {
    if (!devices[i].isWireless && devices[i].state != lastStates[i]) changed = true;
  }
  if (!changed && (now - lastPushMs < 5000)) return;

  lastPushMs = now;
  lastMotion = g_motion;
  for (int i = 0; i < NUM_DEVICES; i++) lastStates[i] = devices[i].state;
  g_telemetryDirty = false;

  if (g_mcuWsConnected && mcuWsClient.connected()) {
    JsonDocument doc;
    doc["type"] = "telemetry";
    doc["hub_ip"] = WiFi.localIP().toString();
    doc["firmware_version"] = "v4.0-s3";
    JsonObject sens = doc["sensors"].to<JsonObject>();
    if (!isnan(g_temperature)) sens["temperature"] = g_temperature;
    if (!isnan(g_humidity))    sens["humidity"]    = g_humidity;
    sens["gas"]    = (float)g_gasRaw;
    sens["motion"] = (g_motion == 1);
    JsonObject devs = doc["actuators"].to<JsonObject>();
    for (int i = 0; i < NUM_DEVICES; i++) {
      if (!devices[i].isWireless) devs[devices[i].id] = devices[i].state;
    }
    String out;
    serializeJson(doc, out);
    wsSendTextFrame(mcuWsClient, out);
    return;
  }

  JsonDocument doc;
  if (!isnan(g_temperature)) doc["temperature"] = g_temperature;
  if (!isnan(g_humidity))    doc["humidity"]    = g_humidity;
  doc["gas"]    = (float)g_gasRaw;
  doc["motion"] = (g_motion == 1);
  doc["hub_ip"] = WiFi.localIP().toString();
  doc["firmware_version"] = "v4.0-s3";
  JsonObject devs = doc["devices"].to<JsonObject>();
  for (int i = 0; i < NUM_DEVICES; i++) {
    if (!devices[i].isWireless) devs[devices[i].id] = devices[i].state;
  }

  String body;
  serializeJson(doc, body);
  HTTPClient http;
  String telUrl = g_serverHost + "/telemetry";
  if (http.begin(telUrl)) {
    http.setTimeout(1500);
    http.addHeader("Content-Type", "application/json");
    http.POST(body);
    http.end();
  }
}

void sensorTask(void *pvParameters) {
  while (true) {
    readSensors();
    printSensors();
    if (WiFi.status() == WL_CONNECTED) {
      if (!g_s3ServerStarted) setupS3HttpServer();
      s3Server.handleClient();
      handleMcuWsIncoming();
      pushTelemetryToServer();
    }
    if (g_tftMutex && xSemaphoreTake(g_tftMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      updateDynamicUI();
      xSemaphoreGive(g_tftMutex);
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}


// ============================================================
//  VAD — RMS calculation
// ============================================================
float calculateWindowRms(const int16_t *samples, int count, float &meanOut) {
  int64_t sum = 0;
  for (int i = 0; i < count; i++) sum += samples[i];
  meanOut = (float)sum / count;

  double sq = 0.0;
  for (int i = 0; i < count; i++) {
    double c = samples[i] - meanOut;
    sq += c * c;
  }
  return (float)sqrt(sq / count);
}

// ============================================================
//  VAD — record utterance
// ============================================================
bool recordAudioWithVAD() {
  int16_t *wavSamples = (int16_t *)(wavData + WAV_HEADER_SIZE);
  static int16_t preRoll[PRE_ROLL_SAMPLES];
  int preRollWrite = 0, preRollCount = 0;
  static int16_t window[VAD_WINDOW_SAMPLES];

  float noiseRms = 0.0f;
  bool  noiseInit = false;
  int   calibWindows = 30;
  int   aboveCount   = 0;
  int   onsetCount   = 0;

  g_voiceStatus = "Listening for commands";
  Serial.println("[VAD] Listening... Speak a wake word + command.");

  bool speechStarted = false;

  // Phase 1 — wait for speech onset
  while (!speechStarted) {
    checkPendingWiFiReconnect();
    if (Serial.available()) {
      String serLine = Serial.readStringUntil('\n');
      handleControlCommand(serLine, false);
    }
    int got = 0;
    while (got < VAD_WINDOW_SAMPLES) {
      uint16_t v;
      if (!readAdcSample(v, 1000)) {
        Serial.println("[VAD WARNING] Mic timeout during listen.");
        return false;
      }
      window[got++] = (int16_t)v;
    }

    float dcMean = 0.0f;
    float rms    = calculateWindowRms(window, VAD_WINDOW_SAMPLES, dcMean);

    if (!noiseInit) { noiseRms = rms; noiseInit = true; }
    else if (calibWindows > 0) noiseRms = 0.8f * noiseRms + 0.2f * rms;

    float threshold = max(MIN_RMS_THRESHOLD, noiseRms * NOISE_MULTIPLIER + NOISE_MARGIN);

    // Store into circular pre-roll
    for (int i = 0; i < VAD_WINDOW_SAMPLES; i++) {
      preRoll[preRollWrite] = window[i];
      preRollWrite = (preRollWrite + 1) % PRE_ROLL_SAMPLES;
      if (preRollCount < PRE_ROLL_SAMPLES) preRollCount++;
    }

    if (calibWindows > 0) {
      calibWindows--;
      if (calibWindows == 0)
        Serial.printf("[VAD READY] Baseline Noise: %.1f | Trigger Threshold: %.1f\n", noiseRms, threshold);
      continue;
    }

    // Periodic live microphone feedback every 1.5 seconds
    static unsigned long lastMicPrint = 0;
    if (millis() - lastMicPrint > 1500) {
      lastMicPrint = millis();
      Serial.printf("[VAD] Listening... Raw DC: %.0f | Mic RMS: %.1f (trigger at > %.1f)\n", dcMean, rms, threshold);
    }

    // Speech onset filter: require at least 2 consecutive windows above threshold (~40 ms).
    // Instantaneous impulse noises (claps, taps, clicks) only span 1 window and are filtered out here!
    if (rms > threshold) {
      onsetCount++;
      if (onsetCount >= 2) {
        speechStarted = true;
        g_displayingAIAnswer = false;
        g_voiceStatus = "Recording...";
        Serial.printf("[VAD TRIGGER] Speech onset detected! Window RMS: %.1f (Threshold: %.1f)\n", rms, threshold);
      }
    } else {
      onsetCount = 0;
      // Only adapt noise floor to quiet sound, avoid absorbing speech
      if (rms < noiseRms * 1.25f) {
        noiseRms = (1.0f - NOISE_ALPHA) * noiseRms + NOISE_ALPHA * rms;
      }
    }
  }

  // Phase 2 — copy pre-roll into WAV buffer
  int count  = 0;
  int oldest = (preRollCount == PRE_ROLL_SAMPLES) ? preRollWrite : 0;
  for (int i = 0; i < preRollCount && count < NUM_SAMPLES; i++)
    wavSamples[count++] = preRoll[(oldest + i) % PRE_ROLL_SAMPLES];

  uint32_t speechStartMs = millis();
  uint32_t silenceStartMs = 0;
  bool     silenceTiming  = false;
  int      lowWindows     = 0;
  int      syllablePeaks  = 0;
  int      peakConsecutive = 0;
  bool     inPeak         = false;

  float    rmsSum         = 0.0f;
  float    rmsSqSum       = 0.0f;
  int      rmsCount       = 0;
  float    maxSpeechRms   = 0.0f;
  float    minSpeechRms   = 9999.0f;

  Serial.println("[VAD RECORDING] Recording utterance...");

  // Phase 3 — record until silence or max length
  while (count < NUM_SAMPLES) {
    int got = 0;
    while (got < VAD_WINDOW_SAMPLES && count + got < NUM_SAMPLES) {
      uint16_t v;
      if (!readAdcSample(v, 1000)) {
        Serial.println("[VAD WARNING] Mic timeout during recording.");
        return false;
      }
      window[got++] = (int16_t)v;
    }
    if (got == 0) break;

    float dcMean = 0.0f;
    float rms    = calculateWindowRms(window, got, dcMean);
    float threshold = max(MIN_RMS_THRESHOLD, noiseRms * NOISE_MULTIPLIER + NOISE_MARGIN);

    // Dynamic statistical tracking across windows
    rmsSum += rms;
    rmsSqSum += rms * rms;
    rmsCount++;
    if (rms > threshold) {
      if (rms > maxSpeechRms) maxSpeechRms = rms;
      if (rms < minSpeechRms) minSpeechRms = rms;
    }

    // Syllable peak detection with strict hysteresis and duration check:
    // Requires >= 2 consecutive windows (40 ms) above peakThresh to register as a syllable.
    float peakThresh = max(MIN_RMS_THRESHOLD * 1.35f, noiseRms * 1.55f + NOISE_MARGIN);
    float dipThresh  = max(MIN_RMS_THRESHOLD * 0.90f, noiseRms * 1.15f + 5.0f);

    if (rms > peakThresh) {
      peakConsecutive++;
      if (peakConsecutive >= 2 && !inPeak) {
        inPeak = true;
        syllablePeaks++;
      }
    } else if (rms < dipThresh) {
      peakConsecutive = 0;
      inPeak = false;
    }

    for (int i = 0; i < got && count < NUM_SAMPLES; i++)
      wavSamples[count++] = window[i];

    if (rms < threshold) {
      lowWindows++;
      if (!silenceTiming) { silenceStartMs = millis(); silenceTiming = true; }
    } else {
      lowWindows = 0; silenceTiming = false;
    }

    if (silenceTiming && lowWindows >= 2 &&
        millis() - speechStartMs  >= MIN_SPEECH_MS &&
        millis() - silenceStartMs >= SILENCE_END_MS) {
      Serial.printf("[VAD SILENCE] Silence %u ms. Finalizing.\n",
                    (unsigned)(millis() - silenceStartMs));
      break;
    }
  }

  if (count < (int)(SAMPLE_RATE * 0.4f)) {
    Serial.println("[VAD REJECTED] Snippet too short (<0.4 s). Discarding noise.");
    g_voiceStatus = "Listening for commands";
    return false;
  }

  Serial.printf("[VAD SPEECH CAPTURED] Recorded %d samples (%.2f s). Transmitting to server...\n",
                count, (float)count / SAMPLE_RATE);

  // Phase 4 — DC removal + scale
  int64_t sum = 0;
  for (int i = 0; i < count; i++) sum += wavSamples[i];
  int mean = (int)(sum / count);
  for (int i = 0; i < count; i++) {
    int32_t pcm = ((int32_t)wavSamples[i] - mean) * 8;
    pcm = max((int32_t)-32768, min((int32_t)32767, pcm));
    wavSamples[i] = (int16_t)pcm;
  }

  uint32_t audioBytes = (uint32_t)count * 2;
  writeWavHeader(wavData, audioBytes);
  g_voiceStatus = "Processing...";
  Serial.printf("[VAD COMPLETE] %d samples (%.2f s), %u bytes WAV\n",
                count, (float)count / SAMPLE_RATE,
                (unsigned)(WAV_HEADER_SIZE + audioBytes));
  return true;
}

// ============================================================
//  WIRELESS NODE DISPATCH
// ============================================================
void triggerWirelessDevice(const char* devId, bool turnOn) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[WIRELESS NODE] Cannot send HTTP: Wi-Fi not connected.");
    return;
  }
  HTTPClient http;
  String url = "http://balconylight.local/balcony/" + String(turnOn ? "on" : "off");
  http.begin(url);
  http.setTimeout(800);
  int httpCode = http.GET();
  if (httpCode <= 0) {
    // Try porchlight fallback
    url = "http://porchlight.local/porch/" + String(turnOn ? "on" : "off");
    http.begin(url);
    httpCode = http.GET();
  }
  if (httpCode > 0) {
    Serial.printf("[WIRELESS NODE] Dispatched to %s -> HTTP %d\n", url.c_str(), httpCode);
  } else {
    Serial.printf("[WIRELESS NODE] %s unreachable (%s) — server.py fallback active.\n",
                  url.c_str(), http.errorToString(httpCode).c_str());
  }
  http.end();
}

// ============================================================
//  HTTP — send WAV, parse response, actuate
// ============================================================
bool sendAudioAndProcessWakeWord() {
  HTTPClient http;
  String voiceUrl = g_serverHost + "/voice";
  if (!http.begin(voiceUrl)) {
    Serial.println("[HTTP ERROR] Cannot connect to server URL.");
    return false;
  }

  http.setTimeout(15000);   // allows time for local LLM fallback
  http.addHeader("Content-Type", "audio/wav");
  g_voiceStatus = "Processing...";
  Serial.println("[HTTP] Sending WAV to server...");

  uint32_t audioBytes = readWavDataSize();
  int      httpCode   = http.POST(wavData, WAV_HEADER_SIZE + audioBytes);
  String   response   = http.getString();

  Serial.printf("[HTTP] Response code: %d\n", httpCode);

  if (httpCode < 200 || httpCode >= 300) {
    Serial.printf("[HTTP ERROR] Code: %d, Response: %s\n", httpCode, response.c_str());
    setVoiceStatus(String("Server Err (") + httpCode + ")", 3000);
    http.end(); return false;
  }

  JsonDocument doc;
  if (deserializeJson(doc, response)) {
    Serial.println("[JSON ERROR] Parse failed: " + response);
    setVoiceStatus("JSON Parse Error", 3000);
    http.end(); return false;
  }

  bool        wakeWordDetected = doc["wake_word_detected"] | false;
  const char* wakeWord         = doc["wake_word"]  | "";
  const char* transcript       = doc["transcript"] | "";
  const char* command          = doc["command"]    | "";
  const char* message          = doc["message"]    | "";

  Serial.println("\n================ SERVER RESULT ================");
  Serial.printf("Transcript : \"%s\"\n", transcript);

  if (!wakeWordDetected) {
    if (strlen(transcript) > 0) {
      setVoiceStatus(String("Heard: \"") + transcript + "\"", 3500);
    } else {
      setVoiceStatus("No speech detected", 3000);
    }
    Serial.println(">>> [WAKE WORD REJECTED] <<<");
    if (strlen(message) > 0) Serial.printf("Note: %s\n", message);
    Serial.println("Hint: start with 'Computer', 'Jarvis', or 'Alexa'.");
    Serial.println("================================================\n");
    http.end(); return false;
  }

  Serial.printf(">>> [WAKE WORD] \"%s\" <<<\n", wakeWord);
  Serial.printf("Command    : \"%s\"\n", command);

  JsonObject  result = doc["result"].as<JsonObject>();
  const char* type   = result["type"] | "unknown";

  if (strcmp(type, "wake_ack") == 0) {
    Serial.println("[ACK] Device awake!");
    // Blink Device 1 (GPIO 2 / status LED)
    digitalWrite(devices[0].pin, HIGH); delay(100);
    digitalWrite(devices[0].pin, LOW);  delay(100);
    digitalWrite(devices[0].pin, HIGH); delay(100);
    digitalWrite(devices[0].pin, LOW);
  }
  else if (strcmp(type, "server_actuated") == 0) {
    // Server already executed the command(s) via /ws/mcu or C3; only update UI and speak!
    const char* ans = result["answer"] | "Done.";
    setVoiceStatus(String(ans), 3000);
    if (g_tftMutex && xSemaphoreTake(g_tftMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
      updateDynamicUI(true);
      xSemaphoreGive(g_tftMutex);
    }
    const char* speakUrl = result["speak_url"] | "";
    if (strlen(speakUrl) > 0) {
      playAudioUrl(speakUrl);
    }
  }
  else if (strcmp(type, "actuation") == 0) {
    const char* target = result["target_device"] | "";
    const char* action = result["action"]        | "";
    int idx = findWiredDeviceIndex(target);
    bool validAct = (strcmp(action, "on") == 0 || strcmp(action, "off") == 0);
    bool turnOn = (strcmp(action, "on") == 0);
    bool confirmed = false;
    if (idx >= 0 && validAct && executeWiredDevice(idx, turnOn, confirmed)) {
      if (g_tftMutex && xSemaphoreTake(g_tftMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        updateDynamicUI(true);
        xSemaphoreGive(g_tftMutex);
      }
    } else {
      Serial.printf("[ACTUATION IGNORED] Unknown or non-wired target '%s' / action '%s'\n", target, action);
    }
    const char* speakUrl = result["speak_url"] | "";
    if (strlen(speakUrl) > 0) {
      playAudioUrl(speakUrl);
    }
  }
  else if (strcmp(type, "rename_device") == 0) {
    const char* targetDev = result["target_device"] | "";
    const char* newName   = result["new_name"]      | "";
    Serial.printf("[RENAME REQUEST] Target: %s -> '%s'\n", targetDev, newName);

    int idx = -1;
    if (strstr(targetDev, "1") != NULL) idx = 0;
    else if (strstr(targetDev, "2") != NULL) idx = 1;
    else if (strstr(targetDev, "3") != NULL) idx = 2;
    else if (strstr(targetDev, "4") != NULL) idx = 3;
    else if (strstr(targetDev, "5") != NULL) idx = 4;

    if (idx >= 0 && strlen(newName) > 0) {
      devices[idx].name = strdup(newName);
      // Save permanently to NVS
      Preferences p;
      p.begin("dev_names", false);
      String key = "name_" + String(idx);
      p.putString(key.c_str(), newName);
      p.end();

      Serial.printf("[NVS SAVED] Device %d is now '%s'\n", idx + 1, newName);
      
      // Clean partial redraw: update ONLY the renamed label row in the Actuators card!
      updateActuatorLabel(idx);

      // Brief 3-second status confirmation in bottom bar, then auto-clears
      setVoiceStatus("Renamed: " + String(newName), 3000);
      if (g_tftMutex && xSemaphoreTake(g_tftMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        updateDynamicUI(true);
        xSemaphoreGive(g_tftMutex);
      }

      // Spoken confirmation through speaker!
      const char* speakUrl = result["speak_url"] | "";
      if (strlen(speakUrl) > 0) {
        playAudioUrl(speakUrl);
      }
    }
  }
  else if (strcmp(type, "sensor_query") == 0) {
    const char* param = result["parameter"] | "";
    float       val   = result["value"]     | 0.0f;
    const char* unit  = result["unit"]      | "";
    Serial.printf("[SENSOR REPLY] %s: %.1f %s\n", param, val, unit);
  }
  else if (strcmp(type, "general_query") == 0) {
    const char* ans = result["answer"] | "No answer.";
    Serial.println("\n================ AI RESPONSE ================");
    Serial.println(ans);
    Serial.println("=============================================\n");
    g_aiAnswerText = String(ans);
    g_aiAnswerTime = millis();
    g_displayingAIAnswer = true;
    tft.fillRect(10, 192, 300, 40, ILI9341_BLACK);

    // Play AI Answer through speaker!
    const char* speakUrl = result["speak_url"] | "";
    if (strlen(speakUrl) > 0) {
      playAudioUrl(speakUrl);
    }
  }
  else {
    Serial.printf("[UNKNOWN] type: %s\n", type);
    serializeJsonPretty(result, Serial); Serial.println();
  }

  Serial.println("================================================\n");
  http.end();
  return true;
}

// ============================================================
//  Wi-Fi connection helper
// ============================================================
void connectToWiFi() {
  Serial.println("\n========================================");
  Serial.println("   Wi-Fi Diagnostics & Connection");
  Serial.println("========================================");

  // Read stored credentials from NVS Flash if available
  Preferences wifiPrefs;
  wifiPrefs.begin("wifi_creds", false);
  String savedSSID = wifiPrefs.getString("ssid", "");
  String savedPass = wifiPrefs.getString("pass", "");
  if (savedSSID == "Nila-Hostel" || savedSSID == "naveen " || savedSSID == "naveen") {
    wifiPrefs.clear();
    savedSSID = "";
    savedPass = "";
  }
  wifiPrefs.end();

  String targetSSID = (savedSSID.length() > 0) ? savedSSID : String(WIFI_SSID);
  String targetPass = (savedSSID.length() > 0) ? savedPass : String(WIFI_PASSWORD);

  if (savedSSID.length() > 0) {
    Serial.printf("[NVS FLASH] Loaded saved Wi-Fi: \"%s\" (pass len: %d)\n", targetSSID.c_str(), targetPass.length());
  } else {
    Serial.printf("[DEFAULT] Using hardcoded Wi-Fi fallback: \"%s\" (pass len: %d)\n", targetSSID.c_str(), targetPass.length());
  }

  bool ok = performWiFiConnect(targetSSID, targetPass, false);
  if (!ok && savedSSID.length() > 0 && savedSSID != String(WIFI_SSID)) {
    Serial.printf("[Wi-Fi] Saved SSID '%s' failed. Falling back to default: '%s'...\n", savedSSID.c_str(), WIFI_SSID);
    performWiFiConnect(String(WIFI_SSID), String(WIFI_PASSWORD), false);
  }
  Serial.println("========================================\n");
}

// ============================================================
//  SETUP
// ============================================================
void setup() {
  Serial.begin(115200);

  // Initialize Actuator Output pins immediately (wired relays only)
  for (int i = 0; i < NUM_DEVICES; i++) {
    if (!devices[i].isWireless && devices[i].pin != 255) {
      pinMode(devices[i].pin, OUTPUT);
      digitalWrite(devices[i].pin, LOW);
    }
  }

  // Sensor pins
  pinMode(PIR_PIN, INPUT_PULLDOWN);

  // DHT
  dht.begin();

  // Initialize CS pin to HIGH (deselected) so SPI bus doesn't collide
  pinMode(TFT_CS, OUTPUT);
  digitalWrite(TFT_CS, HIGH);

  // Mutex to protect TFT SPI transactions across multi-core FreeRTOS tasks
  g_tftMutex = xSemaphoreCreateMutex();

  // Initialize TFT Backlight (GPIO 48)
  pinMode(TFT_LED, OUTPUT);
  digitalWrite(TFT_LED, HIGH);

  // Initialize SPI bus with custom pins
  tftSPI.begin(TFT_SCLK, TFT_MISO, TFT_MOSI, TFT_CS);

  // Initialize TFT display
  tft.begin(40000000);
  tft.setRotation(3);

  // Load any persistent custom device names and server host from NVS Flash
  loadServerHost();
  Preferences devPrefs;
  devPrefs.begin("dev_names", true);
  for (int i = 0; i < NUM_DEVICES; i++) {
    String key = "name_" + String(i);
    if (devPrefs.isKey(key.c_str())) {
      String customName = devPrefs.getString(key.c_str());
      if (customName.length() > 0) {
        devices[i].name = strdup(customName.c_str());
        Serial.printf("[NVS LOAD] Device %d restored name: '%s'\n", i + 1, devices[i].name);
      }
    }
  }
  devPrefs.end();

  drawStaticUI();

  // Initial sensor read & display populate so screen is never blank
  readSensors();
  updateDynamicUI();

  // Start background sensor & UI task on Core 0 immediately
  BaseType_t taskCreated = xTaskCreatePinnedToCore(
    sensorTask,
    "SensorTask",
    8192,
    NULL,
    1,
    NULL,
    0
  );
  if (taskCreated != pdPASS) {
    Serial.println("[FATAL] Could not create SensorTask.");
  } else {
    Serial.println("[INIT] Sensor task started on Core 0.");
  }

  // Brief grace period for USB CDC serial monitor to attach
  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 1000) delay(10);

  Serial.println("\n========================================================");
  Serial.println("  Smart Home: ESP32-S3  |  Sensors + Risk Assessment   ");
  Serial.println("  Sensors  : DHT22(GPIO1) | PIR(GPIO18) | MQ-2(GPIO7) ");
  Serial.println("  Motion   : PIR Sensor on GPIO18                      ");
  Serial.println("  Actuators: 5 Configured Devices                      ");
  for (int i = 0; i < NUM_DEVICES; i++) {
    if (devices[i].isWireless) {
      Serial.printf("    - %s: \"%s\" [WIRELESS ESP32-C3 NODE]\n", devices[i].id, devices[i].name);
    } else {
      Serial.printf("    - %s: \"%s\" on GPIO %d\n", devices[i].id, devices[i].name, devices[i].pin);
    }
  }
#if ENABLE_MIC
  Serial.println("  Mic      : MAX4466 (GPIO4 / ADC1_CH3) [ENABLED]      ");
#else
  Serial.println("  Mic      : MAX4466 [DISABLED - SENSOR MODE ACTIVE]   ");
#endif
  Serial.println("========================================================");

  // 1. Initialize Wi-Fi hardware buffers & event listeners
  WiFi.persistent(false);
  WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
    uint8_t r = info.wifi_sta_disconnected.reason;
    if (r != lastLoggedReason) {
      lastLoggedReason = r;
      Serial.printf("[Wi-Fi] Disconnected (reason %d: %s)\n", r, getWiFiDisconnectReason(r));
    }
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);

  // 2. Initialize NimBLE provisioning service
  setupBLE();

#if ENABLE_MIC
  // 3. Initialize DMA-backed Audio peripherals (lean 2KB DMA buffer)
  if (!setupADC()) {
    Serial.println("[WARN] ADC setup failed - continuing without voice VAD.");
    g_voiceStatus = "Mic ADC Failed (Offline)";
  } else {
    Serial.println("[INIT] ADC ready.");
    setupI2S();
  }
#endif

  // 4. Connect to provisioned Wi-Fi or defaults
  connectToWiFi();
  if (WiFi.status() == WL_CONNECTED) {
    setupS3HttpServer();
  }
}

// ============================================================
//  LOOP — Dedicated to Real-time VAD on Core 1
// ============================================================
void loop() {
  checkPendingWiFiReconnect();

  if (Serial.available()) {
    String serLine = Serial.readStringUntil('\n');
    handleControlCommand(serLine, false);
  }

#if ENABLE_MIC
  // 1. Wi-Fi status check and automatic background reconnect
  if (WiFi.status() != WL_CONNECTED) {
    static unsigned long lastWifiReconnect = 0;
    if (millis() - lastWifiReconnect > 4000) {
      lastWifiReconnect = millis();
      Serial.printf("[Wi-Fi] Disconnected — Reconnecting to \"%s\" in background...\n", WIFI_SSID);
      WiFi.reconnect();
    }
  }

  Serial.println("--------------------------------------------------------");
  Serial.println("[VAD] Waiting for voice activity...");

  // 2. Run VAD — blocks until speech is captured or timeout
  if (!recordAudioWithVAD()) {
    delay(200);
    return;
  }

  // 3. Send to server if online; otherwise local test mode
  if (WiFi.status() == WL_CONNECTED) {
    sendAudioAndProcessWakeWord();
  } else {
    Serial.println("\n>>> [LOCAL VAD TEST PASSED] <<<");
    Serial.printf("WAV buffer ready: %u bytes.\n",
                  (unsigned)(WAV_HEADER_SIZE + readWavDataSize()));
    Serial.println("Connect to Wi-Fi hotspot to test wake-word recognition.");
    Serial.println("--------------------------------------------------------\n");
  }

  // Rapid 100 ms recovery delay — mic stays continuously ready
  delay(100);
#else
  delay(100);
#endif
}
