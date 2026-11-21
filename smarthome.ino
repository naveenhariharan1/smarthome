// ===========================================================
//  Smart Home: ESP32-S3  |  Sensors + VAD + Wake Word
//  Sensors : DHT22 (GPIO5), PIR (GPIO6), MQ-2 (GPIO7)
//  Mic     : MAX4466 (GPIO4 / ADC1_CH3)
//  Actuator: LED/Light (GPIO2)
// ===========================================================

// ---------- Includes ----------
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <DHT.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>

#include "esp_adc/adc_continuous.h"
#include "driver/adc.h"
#include "driver/i2s_std.h"
#include <cstring>
#include <algorithm>
#include <cmath>

// ============================================================
//  CONFIGURATION — Wi-Fi & Server
// ============================================================
const char* WIFI_SSID     = "naveen";
const char* WIFI_PASSWORD = "123456789";
const char* SERVER_URL    = "http://10.63.180.51:8000/voice";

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
#define DEVICE1_PIN       2   // Device 1: Bedroom Light (also status LED)
#define DEVICE2_PIN       1   // Device 2: Porch Light
#define DEVICE3_PIN       8   // Device 3: Kitchen Light
#define DEVICE4_PIN       9   // Device 4: Bedroom Fan
#define DEVICE5_PIN       10  // Device 5: Living Room Light

struct ActuatorDevice {
  const char* id;          // "device1", "device2", etc.
  const char* name;        // "bedroom light", "porch light", etc.
  uint8_t     pin;         // GPIO number
  bool        state;       // true = ON, false = OFF
};

ActuatorDevice devices[5] = {
  { "device1", "bedroom light",     DEVICE1_PIN, false },
  { "device2", "porch light",       DEVICE2_PIN, false },
  { "device3", "kitchen light",     DEVICE3_PIN, false },
  { "device4", "bedroom fan",       DEVICE4_PIN, false },
  { "device5", "living room light", DEVICE5_PIN, false }
};
const int NUM_DEVICES = 5;

// --- Sensor GPIOs ---
#define DHT_PIN         5
#define DHT_TYPE        DHT22
#define TRIG_PIN        6               // Ultrasonic Trigger (GPIO 6, replaces PIR)
#define ECHO_PIN        3               // Ultrasonic Echo (GPIO 3)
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
String        g_voiceStatus        = "Listening for commands";
bool          g_displayingAIAnswer = false;
String        g_aiAnswerText       = "";
unsigned long g_aiAnswerTime       = 0;

// ============================================================
//  CALIBRATION / RISK THRESHOLDS
//  Change these after real-world calibration.
// ============================================================
#define TEMP_HIGH_C        35.0f   // °C  → temperature risk
#define HUMIDITY_HIGH_PCT  80.0f   // %   → humidity risk (condensation / mould)
#define MQ2_RISK_ADC       2000    // 0–4095 ADC raw → gas/smoke risk
#define DISTANCE_RISK_CM   30      // cm  → proximity alert if distance < 30 cm

// ============================================================
//  AUDIO / VAD SETTINGS
// ============================================================
const uint32_t SAMPLE_RATE       = 16000;
const float    MAX_RECORD_SECS   = 4.0f;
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
static uint8_t          lastLoggedReason = 0;

// --- DHT sensor object (defined AFTER the macros above) ---
DHT dht(DHT_PIN, DHT_TYPE);

// --- Sensor state ---
float         g_temperature = NAN;
float         g_humidity    = NAN;
long          g_distanceCm  = -1;       // Ultrasonic distance in cm (-1 = out of range)
int           g_gasRaw      = 0;

// --- Sensor timing ---
unsigned long lastDHT   = 0;
unsigned long lastPrint = 0;

// ============================================================
//  HELPER: Wi-Fi disconnect reason string
// ============================================================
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
  hcfg.max_store_buf_size = 16384;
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
  chan_cfg.dma_frame_num = 512; // 8 * 512 = 4096 frames DMA buffer (~256 ms of buffer)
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
  String fullUrl = String("http://10.63.180.51:8000") + urlPath;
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

    // Pre-buffer 4096 bytes before starting playback to prevent underruns
    unsigned long waitStart = millis();
    while (stream->available() < 4096 && stream->connected() && millis() - waitStart < 200) {
      delay(5);
    }

    // Read in strict 4-byte aligned blocks (16-bit stereo = 4 bytes per frame)
    uint8_t pcmBuf[1024]; // 1024 bytes = 256 stereo frames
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
        delay(2);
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

  // 1. Ultrasonic Distance Measurement (every 200 ms)
  static unsigned long lastUltra = 0;
  if (now - lastUltra >= 200) {
    lastUltra = now;
    digitalWrite(TRIG_PIN, LOW);
    delayMicroseconds(2);
    digitalWrite(TRIG_PIN, HIGH);
    delayMicroseconds(10);
    digitalWrite(TRIG_PIN, LOW);

    long duration = pulseIn(ECHO_PIN, HIGH, 25000); // 25ms timeout (~4 meters max)
    if (duration > 0) {
      g_distanceCm = (long)(duration * 0.034 / 2);
    } else {
      g_distanceCm = -1; // Out of range or no echo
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
  if (g_distanceCm > 0 && g_distanceCm < DISTANCE_RISK_CM) {
    riskHigh = true; riskReason += "PROXIMITY_ALERT ";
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
    Serial.println("DHT22      : NOT DETECTED (check GPIO5 wiring)");
  } else {
    Serial.printf("Temperature: %.1f C  (risk > %.0f C)\n",   g_temperature, TEMP_HIGH_C);
    Serial.printf("Humidity   : %.1f %%  (risk > %.0f %%)\n", g_humidity,    HUMIDITY_HIGH_PCT);
  }
  if (g_distanceCm < 0) {
    Serial.println("Ultrasonic : NO ECHO / OUT OF RANGE (TRIG:GPIO6, ECHO:GPIO3)");
  } else {
    Serial.printf("Ultrasonic : %ld cm  (risk < %d cm)\n", g_distanceCm, DISTANCE_RISK_CM);
  }
  Serial.printf("MQ-2 ADC   : %d / 4095  (risk > %d)\n", g_gasRaw, MQ2_RISK_ADC);
  Serial.printf("Risk       : %s  [%s]\n", riskHigh ? "HIGH" : "LOW", riskReason.c_str());
  Serial.println("---------------------------------");
}

// ============================================================
//  TFT DISPLAY UI FUNCTIONS (Zero-Flicker Partial Redraw)
// ============================================================
void drawStaticUI() {
  tft.fillScreen(ILI9341_BLACK);

  // Top Title Bar
  tft.fillRect(0, 0, 320, 30, ILI9341_NAVY);
  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(45, 7);
  tft.print("SMART HOME SYSTEM");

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
  tft.setCursor(14, 142); tft.print("PROXIMITY (<30cm ALERT):");

  // Actuator Devices Card (Right: x=162, y=34, w=150, h=152)
  tft.drawRoundRect(162, 34, 150, 152, 6, ILI9341_MAGENTA);
  tft.fillRect(168, 28, 85, 12, ILI9341_BLACK);
  tft.setTextColor(ILI9341_MAGENTA);
  tft.setTextSize(1);
  tft.setCursor(172, 30);
  tft.print("ACTUATORS");

  // Right static labels
  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(170, 48);  tft.print("1. Bedroom Lt:");
  tft.setCursor(170, 74);  tft.print("2. Porch Lt  :");
  tft.setCursor(170, 100); tft.print("3. Kitchen Lt:");
  tft.setCursor(170, 126); tft.print("4. Bed Fan   :");
  tft.setCursor(170, 152); tft.print("5. Living Lt :");

  // Bottom Status Bar (x=8, y=190, w=304, h=44)
  tft.drawRoundRect(8, 190, 304, 44, 6, ILI9341_DARKGREY);
}

void updateDynamicUI() {
  static float  lastT = -999.0f;
  static float  lastH = -999.0f;
  static int    lastG = -999;
  static long   lastD = -999;
  static int    lastStates[5] = {-1, -1, -1, -1, -1};
  static String lastVoice = "";
  static String lastRisk = "";
  static unsigned long lastForce = 0;
  static bool   firstRun = true;

  unsigned long now = millis();
  bool force = firstRun || (now - lastForce >= 3000);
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

  // 4. Ultrasonic Proximity slot (x=14, y=153, text size 2)
  bool proximityTrigger = (g_distanceCm > 0 && g_distanceCm < DISTANCE_RISK_CM);
  bool lastProximityTrigger = (lastD > 0 && lastD < DISTANCE_RISK_CM);
  if (force || abs(g_distanceCm - lastD) >= 2 || (proximityTrigger != lastProximityTrigger)) {
    lastD = g_distanceCm;
    tft.setTextSize(2);
    tft.setCursor(14, 153);
    if (proximityTrigger) {
      tft.setTextColor(ILI9341_RED, ILI9341_BLACK);
      tft.printf("%2ldcm ALERT!", g_distanceCm);
    } else if (g_distanceCm >= DISTANCE_RISK_CM) {
      tft.setTextColor(ILI9341_GREEN, ILI9341_BLACK);
      tft.printf("%3ldcm OK   ", g_distanceCm);
    } else {
      tft.setTextColor(ILI9341_GREEN, ILI9341_BLACK);
      tft.print("CLEAR (>3m) ");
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
    // Automatically return to voice screen after 6 seconds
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

  // Standard Bottom Bar Line 2: System / Proximity Alert Status (y=214)
  String riskReason;
  bool isRisk = assessRisk(riskReason);
  if (force || riskReason != lastRisk) {
    lastRisk = riskReason;
    tft.setTextSize(1);
    tft.setCursor(14, 214);
    char rBuf[50];
    if (proximityTrigger) {
      tft.setTextColor(ILI9341_RED, ILI9341_BLACK);
      snprintf(rBuf, sizeof(rBuf), "ALERT: OBJECT DETECTED NEARBY (<%dcm)!", DISTANCE_RISK_CM);
    } else if (isRisk) {
      tft.setTextColor(ILI9341_RED, ILI9341_BLACK);
      snprintf(rBuf, sizeof(rBuf), "ALERT: %-38.38s", riskReason.c_str());
    } else {
      tft.setTextColor(ILI9341_GREEN, ILI9341_BLACK);
      snprintf(rBuf, sizeof(rBuf), "STATUS: ALL SYSTEMS CLEAR [NORMAL]        ");
    }
    tft.print(rBuf);
  }
}

// Background FreeRTOS task running sensors on Core 0
void sensorTask(void *pvParameters) {
  while (true) {
    readSensors();
    printSensors();
    updateDynamicUI();
    vTaskDelay(pdMS_TO_TICKS(150));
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

  g_voiceStatus = "Listening for commands";
  Serial.println("[VAD] Listening... Speak a wake word + command.");

  bool speechStarted = false;

  // Phase 1 — wait for speech onset
  while (!speechStarted) {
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
      Serial.printf("[VAD] Listening... Current mic RMS: %.1f (trigger at > %.1f)\n", rms, threshold);
    }

    if (rms > threshold) {
      speechStarted = true;
      g_displayingAIAnswer = false;
      g_voiceStatus = "Recording...";
      Serial.printf("[VAD TRIGGER] Speech detected! Window RMS: %.1f (Threshold: %.1f)\n", rms, threshold);
    } else {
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
  bool     inPeak         = false;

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

    // Syllable peak detection: track natural phonetic energy transitions
    float peakThresh = max(MIN_RMS_THRESHOLD * 1.15f, noiseRms * 1.35f + NOISE_MARGIN);
    float dipThresh  = max(MIN_RMS_THRESHOLD * 0.85f, noiseRms * 1.05f + NOISE_MARGIN * 0.5f);
    if (!inPeak && rms > peakThresh) {
      inPeak = true;
      syllablePeaks++;
    } else if (inPeak && rms < dipThresh) {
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

  if (count < (int)(SAMPLE_RATE * 1.0f)) {
    Serial.println("[VAD] Snippet too short (<1.0 s). Discarding accidental noise.");
    g_voiceStatus = "Listening for commands";
    return false;
  }

  if (syllablePeaks < 3) {
    Serial.printf("[VAD REJECTED] Only %d syllable peak(s) detected (monotone/hum). Discarding.\n", syllablePeaks);
    g_voiceStatus = "Listening for commands";
    return false;
  }

  Serial.printf("[VAD SPEECH VALIDATED] %d syllable peaks detected.\n", syllablePeaks);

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
//  HTTP — send WAV, parse response, actuate
// ============================================================
bool sendAudioAndProcessWakeWord() {
  HTTPClient http;
  if (!http.begin(SERVER_URL)) {
    Serial.println("[HTTP ERROR] Cannot connect to server URL.");
    return false;
  }

  http.setTimeout(120000);
  http.addHeader("Content-Type", "audio/wav");
  g_voiceStatus = "Processing...";
  Serial.println("[HTTP] Sending WAV to server...");

  uint32_t audioBytes = readWavDataSize();
  int      httpCode   = http.POST(wavData, WAV_HEADER_SIZE + audioBytes);
  String   response   = http.getString();

  Serial.printf("[HTTP] Response code: %d\n", httpCode);

  if (httpCode < 200 || httpCode >= 300) {
    Serial.println("[HTTP ERROR] " + response);
    http.end(); return false;
  }

  JsonDocument doc;
  if (deserializeJson(doc, response)) {
    Serial.println("[JSON ERROR] Parse failed: " + response);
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
      g_voiceStatus = "Heard: \"" + String(transcript) + "\"";
    } else {
      g_voiceStatus = "No words detected (Speak louder)";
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
  else if (strcmp(type, "actuation") == 0) {
    const char* target  = result["target_device"] | "";
    const char* devName = result["device_name"]   | "";
    const char* devType = result["device"]        | "";
    const char* room    = result["room"]          | "";
    const char* action  = result["action"]        | "on";
    bool turnOn = (strcmp(action, "on") == 0);

    Serial.printf("[ACTUATION REQUEST] Target: %s | Name: %s | Type: %s | Room: %s | Action: %s\n",
                  target, devName, devType, room, action);

    bool matched = false;
    for (int i = 0; i < NUM_DEVICES; i++) {
      bool isMatch = false;

      // 1. Match by Target Device ID (e.g., "device1", "device 1")
      if (strlen(target) > 0) {
        if (strcasecmp(target, devices[i].id) == 0) isMatch = true;
        char devNumChar = devices[i].id[strlen(devices[i].id) - 1];
        if (target[strlen(target) - 1] == devNumChar) isMatch = true;
      }

      // 2. Match by exact or partial Name (e.g., "bedroom light", "porch light")
      if (!isMatch && strlen(devName) > 0) {
        if (strcasecmp(devName, devices[i].name) == 0 ||
            strstr(devices[i].name, devName) != NULL) isMatch = true;
      }

      // 3. Match by room + device type
      if (!isMatch && strlen(room) > 0 && strlen(devType) > 0) {
        if (strstr(devices[i].name, room) != NULL &&
            strstr(devices[i].name, devType) != NULL) isMatch = true;
      }

      // 4. Match against raw transcript / command string
      if (!isMatch && strlen(command) > 0) {
        String cmdStr = String(command);
        cmdStr.toLowerCase();
        if (cmdStr.indexOf(devices[i].name) >= 0 || cmdStr.indexOf(devices[i].id) >= 0) {
          isMatch = true;
        }
      }

      if (isMatch) {
        devices[i].state = turnOn;
        digitalWrite(devices[i].pin, turnOn ? HIGH : LOW);
        g_voiceStatus = String(devices[i].name) + " -> " + (turnOn ? "ON" : "OFF");
        Serial.println("------------------------------------------------");
        Serial.printf(">>> [ACTUATED] %s (\"%s\") on GPIO %d -> %s (%s) <<<\n",
                      devices[i].id, devices[i].name, devices[i].pin,
                      turnOn ? "ON" : "OFF", turnOn ? "HIGH" : "LOW");
        Serial.println("------------------------------------------------");
        matched = true;
        break;
      }
    }

    if (!matched) {
      // Intelligent fallback for generic commands like "turn on the light" or "turn on the fan"
      if (strcmp(devType, "fan") == 0) {
        devices[3].state = turnOn;
        digitalWrite(devices[3].pin, turnOn ? HIGH : LOW);
        Serial.printf(">>> [FALLBACK] %s (\"%s\") on GPIO %d -> %s <<<\n",
                      devices[3].id, devices[3].name, devices[3].pin, turnOn ? "ON" : "OFF");
      } else {
        devices[0].state = turnOn;
        digitalWrite(devices[0].pin, turnOn ? HIGH : LOW);
        Serial.printf(">>> [FALLBACK] %s (\"%s\") on GPIO %d -> %s <<<\n",
                      devices[0].id, devices[0].name, devices[0].pin, turnOn ? "ON" : "OFF");
      }
    }

    // Play spoken confirmation through speaker!
    const char* speakUrl = result["speak_url"] | "";
    if (strlen(speakUrl) > 0) {
      playAudioUrl(speakUrl);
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

  WiFi.disconnect(true);
  delay(300);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);

  Serial.println("[1/3] Scanning for networks...");
  int numNets = WiFi.scanNetworks();

  String matchedSSID = "";
  int    targetRSSI  = 0;
  int    targetCh    = 0;
  String targetTrim  = String(WIFI_SSID); targetTrim.trim();

  if (numNets <= 0) {
    Serial.println("  -> No networks found.");
  } else {
    Serial.printf("  -> Found %d network(s):\n", numNets);
    for (int i = 0; i < numNets; ++i) {
      String ssid = WiFi.SSID(i);
      int32_t rssi = WiFi.RSSI(i);
      int32_t ch   = WiFi.channel(i);
      Serial.printf("     [%2d] \"%s\" (RSSI=%d, Ch=%d)\n", i+1, ssid.c_str(), rssi, ch);
      String itemTrim = ssid; itemTrim.trim();
      if (itemTrim.equalsIgnoreCase(targetTrim) ||
          itemTrim.startsWith("naveen") || itemTrim.startsWith("Naveen")) {
        matchedSSID = ssid; targetRSSI = rssi; targetCh = ch;
      }
    }
  }

  String connectTo = "";
  const char* connectPass = WIFI_PASSWORD;
  if (matchedSSID.length() > 0) {
    connectTo = matchedSSID;
    connectPass = WIFI_PASSWORD;
    Serial.printf("\n[OK] Matched: \"%s\" (Ch:%d, RSSI:%d)\n", connectTo.c_str(), targetCh, targetRSSI);
  } else {
    // Check if Nila-Hostel open network is available as fallback
    bool foundHostel = false;
    for (int i = 0; i < numNets; ++i) {
      if (WiFi.SSID(i).indexOf("Nila-Hostel") >= 0) {
        foundHostel = true;
        break;
      }
    }
    if (foundHostel) {
      connectTo = "Nila-Hostel";
      connectPass = "";
      Serial.println("\n[!] Hotspot not found; connecting to detected network: Nila-Hostel");
    } else {
      connectTo = String(WIFI_SSID);
      connectPass = WIFI_PASSWORD;
      Serial.printf("\n[!] SSID \"%s\" not seen, attempting direct connect...\n", WIFI_SSID);
    }
  }

  WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
    uint8_t r = info.wifi_sta_disconnected.reason;
    if (r != lastLoggedReason) {
      lastLoggedReason = r;
      Serial.printf("[Wi-Fi] Disconnected (reason %d: %s)\n", r, getWiFiDisconnectReason(r));
    }
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);

  Serial.printf("[2/3] Connecting to \"%s\"...\n", connectTo.c_str());
  g_voiceStatus = "Connecting to Wi-Fi...";
  if (connectPass && strlen(connectPass) > 0) {
    WiFi.begin(connectTo.c_str(), connectPass);
  } else {
    WiFi.begin(connectTo.c_str());
  }

  for (int i = 0; i < 12 && WiFi.status() != WL_CONNECTED; i++) {
    delay(500); Serial.print(".");
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    g_voiceStatus = "Listening for commands";
    Serial.println("\n[3/3] >>> Wi-Fi Connected! <<<");
    Serial.printf("  SSID: %s | IP: %s | RSSI: %d dBm\n",
                  WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), WiFi.RSSI());
  } else {
    g_voiceStatus = "Offline: Listening for commands";
    Serial.printf("\n[3/3] Timed out (status %d). Continuing offline.\n", (int)WiFi.status());
    WiFi.disconnect(true);
  }
  Serial.println("========================================\n");
}

// ============================================================
//  SETUP
// ============================================================
void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0); // Non-blocking USB CDC output

  // Initialize all 5 Actuator Output pins immediately
  for (int i = 0; i < NUM_DEVICES; i++) {
    pinMode(devices[i].pin, OUTPUT);
    digitalWrite(devices[i].pin, LOW);
  }

  // Sensor pins
  pinMode(TRIG_PIN, OUTPUT);
  digitalWrite(TRIG_PIN, LOW);
  pinMode(ECHO_PIN, INPUT);

  // DHT
  dht.begin();

  // Initialize TFT Backlight & Display immediately
  pinMode(TFT_LED, OUTPUT);
  digitalWrite(TFT_LED, HIGH);
  tftSPI.begin(TFT_SCLK, TFT_MISO, TFT_MOSI, TFT_CS);
  tft.begin(40000000);
  tft.setRotation(3);
  drawStaticUI();

  // Initial sensor read & display populate so screen is never blank
  readSensors();
  updateDynamicUI();

  // Start background sensor & UI task on Core 0 immediately
  BaseType_t taskCreated = xTaskCreatePinnedToCore(
    sensorTask,
    "SensorTask",
    4096,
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
  Serial.println("  Sensors  : DHT22(GPIO5) | MQ-2(GPIO7)               ");
  Serial.println("  Distance : HC-SR04 Ultrasonic (TRIG:GPIO6, ECHO:GPIO3)");
  Serial.println("  Actuators: 5 Configured Devices                      ");
  for (int i = 0; i < NUM_DEVICES; i++) {
    Serial.printf("    - %s: \"%s\" on GPIO %d\n", devices[i].id, devices[i].name, devices[i].pin);
  }
#if ENABLE_MIC
  Serial.println("  Mic      : MAX4466 (GPIO4 / ADC1_CH3) [ENABLED]      ");
#else
  Serial.println("  Mic      : MAX4466 [DISABLED - SENSOR MODE ACTIVE]   ");
#endif
  Serial.println("========================================================");

  connectToWiFi();

#if ENABLE_MIC
  if (!setupADC()) {
    Serial.println("[FATAL] ADC setup failed — system halted.");
    g_voiceStatus = "ADC Init Failed!";
    while (true) delay(1000);
  }
  Serial.println("[INIT] ADC ready.");
  setupI2S();
#endif
}

// ============================================================
//  LOOP — Dedicated to Real-time VAD on Core 1
// ============================================================
void loop() {
#if ENABLE_MIC
  // 1. Wi-Fi status note
  if (WiFi.status() != WL_CONNECTED) {
    static unsigned long lastWifiNote = 0;
    if (millis() - lastWifiNote > 5000) {
      lastWifiNote = millis();
      Serial.println("[Wi-Fi] Disconnected — VAD running in local mode.");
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
    connectToWiFi();
  }

  // Rapid 100 ms recovery delay — mic stays continuously ready
  delay(100);
  if (!g_displayingAIAnswer) {
    g_voiceStatus = "Listening for commands";
  }
#else
  delay(100);
#endif
}
