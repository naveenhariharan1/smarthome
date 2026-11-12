#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>

#include "esp_adc/adc_continuous.h"
#include "driver/adc.h"
#include <cstring>
#include <algorithm>
#include <cmath>

// ============== CONFIGURATION ==============
const char* WIFI_SSID     = "naveen";
const char* WIFI_PASSWORD = "123456789";
// Laptop IPv4 address hosting server.py
const char* SERVER_URL    = "http://10.137.68.51:8000/voice";

// Hardware Pins (ESP32-S3)
#define MIC_GPIO          4
#define MIC_ADC_CHANNEL   ADC_CHANNEL_3  // GPIO4 on ESP32-S3 ADC1
#define ACTUATOR_PIN      2              // Actuator / Status LED Pin (Light simulation)

// Audio & Sampling Settings
const uint32_t SAMPLE_RATE        = 16000;
const float MAX_RECORD_SECONDS    = 3.5f;
const int NUM_SAMPLES             = (int)(SAMPLE_RATE * MAX_RECORD_SECONDS);
const int WAV_HEADER_SIZE         = 44;
const int MAX_AUDIO_BYTES         = NUM_SAMPLES * 2;
const int WAV_SIZE                = WAV_HEADER_SIZE + MAX_AUDIO_BYTES;

// Voice Activity Detection (VAD) Settings
const int VAD_WINDOW_SAMPLES      = 320;   // 20 ms window at 16 kHz
const int PRE_ROLL_SAMPLES        = 3200;  // 200 ms circular pre-roll buffer (preserves wake word attack)
const uint32_t SILENCE_END_MS     = 650;   // Stop recording after 650 ms of silence
const uint32_t MIN_SPEECH_MS      = 250;   // Ignore clicks / pops under 250 ms
const float NOISE_ALPHA           = 0.05f; // Exponential moving average coefficient
const float NOISE_MULTIPLIER      = 2.4f;
const float NOISE_MARGIN          = 8.0f;
const float MIN_RMS_THRESHOLD     = 18.0f;
// ==========================================

adc_continuous_handle_t adcHandle = nullptr;
uint8_t wavData[WAV_SIZE];
static uint8_t lastLoggedReason   = 0;

// Wi-Fi disconnect reason helper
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
    case 15:  return "4WAY_HANDSHAKE_TIMEOUT (Check Wi-Fi password)";
    case 36:  return "SIGNAL_TOO_WEAK";
    case 200: return "BEACON_TIMEOUT";
    case 201: return "NO_AP_FOUND (SSID not found or 5GHz only)";
    case 202: return "AUTH_FAIL";
    case 203: return "ASSOC_FAIL";
    case 204: return "HANDSHAKE_TIMEOUT";
    case 205: return "CONNECTION_FAIL";
    default:  return "DISCONNECTED";
  }
}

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
  uint32_t totalWavBytes = WAV_HEADER_SIZE + audioBytes;

  memcpy(h, "RIFF", 4);
  write32(h + 4, totalWavBytes - 8);
  memcpy(h + 8, "WAVE", 4);
  memcpy(h + 12, "fmt ", 4);
  write32(h + 16, 16);
  write16(h + 20, 1);                  // PCM format
  write16(h + 22, 1);                  // Mono
  write32(h + 24, SAMPLE_RATE);        // Sample rate: 16000 Hz
  write32(h + 28, SAMPLE_RATE * 2);    // Byte rate (16000 * 2)
  write16(h + 32, 2);                  // Block align
  write16(h + 34, 16);                 // 16-bit
  memcpy(h + 36, "data", 4);
  write32(h + 40, audioBytes);
}

// Continuous ADC Setup for MAX4466 Microphone
bool setupADC() {
  adc_continuous_handle_cfg_t handleConfig = {};
  handleConfig.max_store_buf_size = 8192;
  handleConfig.conv_frame_size = 256;

  esp_err_t err = adc_continuous_new_handle(&handleConfig, &adcHandle);
  if (err != ESP_OK) {
    Serial.printf("[ADC ERROR] adc_continuous_new_handle failed: %d\n", err);
    return false;
  }

  adc_digi_pattern_config_t pattern = {};
  pattern.atten = ADC_ATTEN_DB_12;
  pattern.channel = MIC_ADC_CHANNEL;
  pattern.unit = ADC_UNIT_1;
  pattern.bit_width = ADC_BITWIDTH_12;

  adc_continuous_config_t config = {};
  config.sample_freq_hz = SAMPLE_RATE;
  config.conv_mode = ADC_CONV_SINGLE_UNIT_1;
  config.format = ADC_DIGI_OUTPUT_FORMAT_TYPE2;
  config.pattern_num = 1;
  config.adc_pattern = &pattern;

  err = adc_continuous_config(adcHandle, &config);
  if (err != ESP_OK) {
    Serial.printf("[ADC ERROR] adc_continuous_config failed: %d\n", err);
    return false;
  }

  return true;
}

// Read next single ADC sample from continuous stream
bool readAdcSample(uint16_t &sample, uint32_t timeoutMs) {
  static uint8_t adcBuffer[1024];
  static uint32_t bufferBytes = 0;
  static uint32_t bufferPosition = 0;

  while (true) {
    if (bufferPosition + sizeof(adc_digi_output_data_t) <= bufferBytes) {
      adc_digi_output_data_t *item =
        (adc_digi_output_data_t *)(adcBuffer + bufferPosition);
      bufferPosition += sizeof(adc_digi_output_data_t);

      if (item->type2.channel == MIC_ADC_CHANNEL) {
        sample = item->type2.data;
        return true;
      }
      continue;
    }

    bufferPosition = 0;
    bufferBytes = 0;

    esp_err_t err = adc_continuous_read(
      adcHandle,
      adcBuffer,
      sizeof(adcBuffer),
      &bufferBytes,
      timeoutMs
    );

    if (err == ESP_ERR_TIMEOUT) return false;
    if (err != ESP_OK) {
      Serial.printf("[ADC ERROR] continuous read error: %d\n", err);
      return false;
    }
  }
}

// Calculate AC energy (RMS) after subtracting the DC component
float calculateWindowRms(const int16_t *samples, int count, float &meanOut) {
  int64_t sum = 0;
  for (int i = 0; i < count; i++) {
    sum += samples[i];
  }
  meanOut = (float)sum / count;

  double squaredSum = 0.0;
  for (int i = 0; i < count; i++) {
    double centered = samples[i] - meanOut;
    squaredSum += centered * centered;
  }
  return sqrt(squaredSum / count);
}

// Voice Activity Detection (VAD) & Audio Recording
bool recordAudioWithVAD() {
  int16_t *wavSamples = (int16_t *)(wavData + WAV_HEADER_SIZE);
  static int16_t preRoll[PRE_ROLL_SAMPLES];
  int preRollWrite = 0;
  int preRollCount = 0;
  static int16_t window[VAD_WINDOW_SAMPLES];

  float noiseRms = 0.0f;
  bool noiseInitialized = false;
  int calibrationWindows = 30; // 600 ms initial ambient noise measurement
  int aboveThresholdWindows = 0;

  static bool adcRunning = false;
  if (adcRunning) {
    adc_continuous_stop(adcHandle);
    adcRunning = false;
  }
  adc_continuous_flush_pool(adcHandle);

  if (adc_continuous_start(adcHandle) != ESP_OK) {
    Serial.println("[VAD ERROR] Could not start ADC.");
    return false;
  }
  adcRunning = true;

  Serial.println("[VAD] Listening... Speak Wake Word (e.g., 'Computer', 'Jarvis') + Command");

  bool speechStarted = false;

  // Phase 1: VAD Speech Trigger Detection
  while (!speechStarted) {
    int got = 0;
    while (got < VAD_WINDOW_SAMPLES) {
      uint16_t value;
      if (!readAdcSample(value, 1000)) {
        Serial.println("[VAD WARNING] Microphone read timeout.");
        adc_continuous_stop(adcHandle);
        adcRunning = false;
        return false;
      }
      window[got++] = (int16_t)value;
    }

    float dcMean = 0.0f;
    float rms = calculateWindowRms(window, VAD_WINDOW_SAMPLES, dcMean);

    if (!noiseInitialized) {
      noiseRms = rms;
      noiseInitialized = true;
    } else if (calibrationWindows > 0) {
      noiseRms = 0.8f * noiseRms + 0.2f * rms;
    }

    float threshold = max(MIN_RMS_THRESHOLD, noiseRms * NOISE_MULTIPLIER + NOISE_MARGIN);

    // Save window into circular pre-roll buffer (preserves first syllables)
    for (int i = 0; i < VAD_WINDOW_SAMPLES; i++) {
      preRoll[preRollWrite] = window[i];
      preRollWrite = (preRollWrite + 1) % PRE_ROLL_SAMPLES;
      if (preRollCount < PRE_ROLL_SAMPLES) {
        preRollCount++;
      }
    }

    if (calibrationWindows > 0) {
      calibrationWindows--;
      if (calibrationWindows == 0) {
        Serial.printf("[VAD READY] Baseline Noise RMS: %.1f | Threshold: %.1f\n", noiseRms, threshold);
      }
      continue;
    }

    // Speech onset detection
    if (rms > threshold) {
      aboveThresholdWindows++;
    } else {
      aboveThresholdWindows = 0;
      // Adapt baseline noise floor only when silence/idle
      noiseRms = (1.0f - NOISE_ALPHA) * noiseRms + NOISE_ALPHA * rms;
    }

    // Require 2 consecutive windows above threshold
    if (aboveThresholdWindows >= 2) {
      speechStarted = true;
      Serial.printf("[VAD TRIGGER] Speech onset detected! (RMS: %.1f, Threshold: %.1f)\n", rms, threshold);
    }
  }

  // Phase 2: Copy pre-roll buffer into WAV chronological order
  int count = 0;
  int oldest = (preRollCount == PRE_ROLL_SAMPLES) ? preRollWrite : 0;
  for (int i = 0; i < preRollCount && count < NUM_SAMPLES; i++) {
    wavSamples[count++] = preRoll[(oldest + i) % PRE_ROLL_SAMPLES];
  }

  uint32_t speechStartMs = millis();
  uint32_t silenceStartMs = 0;
  bool silenceTiming = false;
  int lowEnergyWindows = 0;

  Serial.println("[VAD RECORDING] Recording utterance...");

  // Phase 3: Active Recording until silence or maximum length
  while (count < NUM_SAMPLES) {
    int got = 0;
    while (got < VAD_WINDOW_SAMPLES && count + got < NUM_SAMPLES) {
      uint16_t value;
      if (!readAdcSample(value, 1000)) {
        Serial.println("[VAD WARNING] Microphone timeout during recording.");
        adc_continuous_stop(adcHandle);
        return false;
      }
      window[got++] = (int16_t)value;
    }

    if (got == 0) break;

    float dcMean = 0.0f;
    float rms = calculateWindowRms(window, got, dcMean);
    float threshold = max(MIN_RMS_THRESHOLD, noiseRms * NOISE_MULTIPLIER + NOISE_MARGIN);

    for (int i = 0; i < got && count < NUM_SAMPLES; i++) {
      wavSamples[count++] = window[i];
    }

    // Sustained silence detection
    if (rms < threshold) {
      lowEnergyWindows++;
      if (!silenceTiming) {
        silenceStartMs = millis();
        silenceTiming = true;
      }
    } else {
      lowEnergyWindows = 0;
      silenceTiming = false;
    }

    uint32_t elapsedSpeechMs = millis() - speechStartMs;

    if (silenceTiming && lowEnergyWindows >= 2 &&
        elapsedSpeechMs >= MIN_SPEECH_MS &&
        millis() - silenceStartMs >= SILENCE_END_MS) {
      Serial.printf("[VAD SILENCE] Silence detected (%u ms). Finalizing recording.\n",
                    (unsigned)(millis() - silenceStartMs));
      break;
    }
  }

  adc_continuous_stop(adcHandle);
  adcRunning = false;

  if (count < (int)(SAMPLE_RATE * 0.3f)) {
    Serial.println("[VAD] Captured snippet too short (< 300 ms). Discarding.");
    return false;
  }

  // Phase 4: DC Offset Removal & 16-bit PCM Scaling
  int64_t sum = 0;
  for (int i = 0; i < count; i++) {
    sum += wavSamples[i];
  }
  int mean = (int)(sum / count);

  for (int i = 0; i < count; i++) {
    int32_t pcm = ((int32_t)wavSamples[i] - mean) * 8;
    pcm = max((int32_t)-32768, min((int32_t)32767, pcm));
    wavSamples[i] = (int16_t)pcm;
  }

  uint32_t audioBytes = (uint32_t)count * 2;
  writeWavHeader(wavData, audioBytes);

  Serial.printf("[VAD COMPLETE] Captured %d samples (%.2f s). Total WAV: %u bytes\n",
                count, (float)count / SAMPLE_RATE, (unsigned)(WAV_HEADER_SIZE + audioBytes));
  return true;
}

uint32_t readWavDataSize() {
  return (uint32_t)wavData[40] |
         ((uint32_t)wavData[41] << 8) |
         ((uint32_t)wavData[42] << 16) |
         ((uint32_t)wavData[43] << 24);
}

// Send WAV to Server, Validate Wake Word, and Actuate
bool sendAudioAndProcessWakeWord() {
  HTTPClient http;

  if (!http.begin(SERVER_URL)) {
    Serial.println("[HTTP ERROR] Unable to connect to server URL.");
    return false;
  }

  http.setTimeout(120000);
  http.addHeader("Content-Type", "audio/wav");

  Serial.println("[HTTP] Sending WAV audio to Smart Home Server...");

  uint32_t audioBytes = readWavDataSize();
  int httpCode = http.POST(wavData, WAV_HEADER_SIZE + audioBytes);
  String response = http.getString();

  Serial.printf("[HTTP] Server Response Code: %d\n", httpCode);

  if (httpCode < 200 || httpCode >= 300) {
    Serial.println("[HTTP ERROR] Server returned error:");
    Serial.println(response);
    http.end();
    return false;
  }

  JsonDocument doc;
  DeserializationError error = deserializeJson(doc, response);

  if (error) {
    Serial.print("[JSON ERROR] Failed to parse response: ");
    Serial.println(error.c_str());
    Serial.println(response);
    http.end();
    return false;
  }

  bool success          = doc["success"] | false;
  bool wakeWordDetected = doc["wake_word_detected"] | false;
  const char* wakeWord  = doc["wake_word"] | "";
  const char* transcript = doc["transcript"] | "";
  const char* command   = doc["command"] | "";
  const char* message   = doc["message"] | "";

  Serial.println("\n================ SERVER PROCESSING RESULT ================");
  Serial.printf("Heard Speech : \"%s\"\n", transcript);

  // Wake Word Verification Check
  if (!wakeWordDetected) {
    Serial.println(">>> [WAKE WORD REJECTED] <<<");
    Serial.println("Status: Wake word NOT found. Audio command ignored.");
    if (strlen(message) > 0) {
      Serial.printf("Server Note: %s\n", message);
    }
    Serial.println("Hint: Speak a wake word like 'Computer', 'Jarvis', or 'Alexa' first!");
    Serial.println("==========================================================\n");
    http.end();
    return false;
  }

  // Wake Word Detected!
  Serial.printf(">>> [WAKE WORD DETECTED] : \"%s\" <<<\n", wakeWord);
  Serial.printf("Extracted Command        : \"%s\"\n", command);

  JsonObject result = doc["result"].as<JsonObject>();
  const char* type = result["type"] | "unknown";

  if (strcmp(type, "wake_ack") == 0) {
    Serial.println("[WAKE WORD ACK] Device is awake and ready for commands!");
    // Quick double blink for wake confirmation
    digitalWrite(ACTUATOR_PIN, HIGH); delay(100);
    digitalWrite(ACTUATOR_PIN, LOW);  delay(100);
    digitalWrite(ACTUATOR_PIN, HIGH); delay(100);
    digitalWrite(ACTUATOR_PIN, LOW);
  }
  else if (strcmp(type, "actuation") == 0) {
    const char* device = result["device"] | "";
    const char* action = result["action"] | "";
    const char* room   = result["room"] | "unspecified";

    Serial.printf("[ACTUATION] Device: %s | Action: %s | Room: %s\n", device, action, room);

    if (strcmp(device, "light") == 0) {
      if (strcmp(action, "on") == 0) {
        digitalWrite(ACTUATOR_PIN, HIGH);
        Serial.printf(">>> [HARDWARE] Light GPIO %d -> ON (HIGH) <<<\n", ACTUATOR_PIN);
      } else {
        digitalWrite(ACTUATOR_PIN, LOW);
        Serial.printf(">>> [HARDWARE] Light GPIO %d -> OFF (LOW) <<<\n", ACTUATOR_PIN);
      }
    } else if (strcmp(device, "fan") == 0) {
      Serial.printf(">>> [HARDWARE] Fan actuated to %s <<<\n", action);
    }
  }
  else if (strcmp(type, "sensor_query") == 0) {
    const char* parameter = result["parameter"] | "";
    float value = result["value"] | 0.0f;
    const char* unit = result["unit"] | "";
    Serial.printf("[SENSOR RESULT] %s: %.1f %s\n", parameter, value, unit);
  }
  else if (strcmp(type, "general_query") == 0) {
    const char* answer = result["answer"] | "No AI answer received.";

    Serial.println("\n========== AI RESPONSE ==========");
    Serial.println(answer);
    Serial.println("=================================");
}
else {
    Serial.printf("[UNKNOWN RESPONSE] Result type: %s\n", type);
    serializeJsonPretty(result, Serial);
    Serial.println();
}

  Serial.println("==========================================================\n");
  http.end();
  return true;
}

// Wi-Fi Connection & Hotspot Matcher
void connectToWiFi() {
  Serial.println("\n========================================");
  Serial.println("       Wi-Fi Diagnostics & Connection   ");
  Serial.println("========================================");

  WiFi.disconnect(true);
  delay(300);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);

  Serial.println("[1/3] Scanning for 2.4 GHz Wi-Fi networks in range...");
  int numNetworks = WiFi.scanNetworks();

  String matchedSSID = "";
  int targetRSSI = 0;
  int targetChannel = 0;
  String targetTrimmed = String(WIFI_SSID);
  targetTrimmed.trim();

  if (numNetworks <= 0) {
    Serial.println("  -> No 2.4 GHz networks detected.");
  } else {
    Serial.printf("  -> Found %d visible network(s):\n", numNetworks);
    for (int i = 0; i < numNetworks; ++i) {
      String ssid = WiFi.SSID(i);
      int32_t rssi = WiFi.RSSI(i);
      int32_t ch = WiFi.channel(i);
      Serial.printf("     [%2d] \"%s\" (RSSI=%d dBm, Ch=%d)\n", i + 1, ssid.c_str(), rssi, ch);

      String itemTrimmed = ssid;
      itemTrimmed.trim();
      if (itemTrimmed.equalsIgnoreCase(targetTrimmed) ||
          itemTrimmed.startsWith("naveen") ||
          itemTrimmed.startsWith("Naveen")) {
        matchedSSID = ssid;
        targetRSSI = rssi;
        targetChannel = ch;
      }
    }
  }

  String ssidToConnect = matchedSSID.length() > 0 ? matchedSSID : String(WIFI_SSID);

  if (matchedSSID.length() > 0) {
    Serial.printf("\n[OK] Matched target network: \"%s\" (Ch: %d, RSSI: %d dBm)!\n",
                  ssidToConnect.c_str(), targetChannel, targetRSSI);
  } else {
    Serial.printf("\n[!] Note: Target SSID \"%s\" not seen yet in scan, attempting direct connect...\n", WIFI_SSID);
  }

  WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
    uint8_t reason = info.wifi_sta_disconnected.reason;
    if (reason != lastLoggedReason) {
      lastLoggedReason = reason;
      Serial.printf("[Wi-Fi Event] Status: Disconnected (Reason %d: %s)\n",
                    reason, getWiFiDisconnectReason(reason));
    }
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);

  Serial.printf("[2/3] Connecting to SSID: \"%s\"...\n", ssidToConnect.c_str());
  WiFi.begin(ssidToConnect.c_str(), WIFI_PASSWORD);

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 12) {
    delay(500);
    Serial.print(".");
    attempts++;
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\n[3/3] >>> Wi-Fi Connected Successfully! <<<");
    Serial.printf("  SSID : %s | IP : %s | RSSI : %d dBm\n",
                  WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), WiFi.RSSI());
    Serial.println("========================================\n");
  } else {
    Serial.printf("\n[3/3] Connection attempt timed out (Status: %d). Wi-Fi turned off until next attempt.\n", (int)WiFi.status());
    WiFi.disconnect(true); // Stop active retry spam
  }
}

void setup() {
  Serial.begin(115200);

  pinMode(ACTUATOR_PIN, OUTPUT);
  digitalWrite(ACTUATOR_PIN, LOW);

  unsigned long t0 = millis();
  while (!Serial && (millis() - t0 < 3000)) {
    delay(10);
  }
  delay(500);

  Serial.println("\n========================================================");
  Serial.println("  Smart Home: ESP32-S3 VAD & Wake Word Controller       ");
  Serial.println("  Microphone: MAX4466 (GPIO 4 / ADC1_CH3)               ");
  Serial.println("  Supported Wake Words: Computer, Jarvis, Alexa, etc.   ");
  Serial.println("========================================================");

  if (!setupADC()) {
    Serial.println("[FATAL] ADC setup failed. System halted.");
    while (true) delay(1000);
  }
  Serial.println("[INIT] ADC continuous driver initialized successfully.");

  connectToWiFi();
}

void loop() {
  // Check Wi-Fi status periodically
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("\n[Wi-Fi NOTE] Wi-Fi is disconnected (VAD will operate in local test mode).");
  }

  Serial.println("--------------------------------------------------------");
  Serial.println("[STATE] Ready. Waiting for Voice Activity (VAD)...");

  if (!recordAudioWithVAD()) {
    Serial.println("[VAD] Snippet discarded or no speech detected.");
    delay(1000);
    return;
  }

  if (WiFi.status() == WL_CONNECTED) {
    sendAudioAndProcessWakeWord();
  } else {
    Serial.println("\n>>> [LOCAL VAD TEST PASSED] <<<");
    Serial.println("Speech was successfully detected by VAD and recorded into the WAV buffer!");
    Serial.printf("Buffer details: %u bytes PCM WAV ready.\n", (unsigned)(WAV_HEADER_SIZE + readWavDataSize()));
    Serial.println("To test Wake Word recognition on server, ensure your 2.4 GHz Wi-Fi hotspot is active.");
    Serial.println("--------------------------------------------------------\n");
    // Attempt non-blocking reconnect
    connectToWiFi();
  }

  delay(1500);
}
