#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>

#include "esp_adc/adc_continuous.h"
#include "driver/adc.h"
#include <cstring>
#include <algorithm>
#include <cmath>

// ============== CHANGE THESE ==============
const char* WIFI_SSID = "naveen ";
const char* WIFI_PASSWORD = "REPLACE_WITH_YOUR_WIFI_PASSWORD";
const char* SERVER_URL = "http://192.168.1.100:8000/voice"; // Replace with laptop IPv4
// ==========================================

#define MIC_GPIO 4
#define MIC_ADC_CHANNEL ADC_CHANNEL_3  // GPIO4 on ESP32-S3

const uint32_t SAMPLE_RATE = 16000;
const int MAX_RECORD_SECONDS = 3;
const int NUM_SAMPLES = SAMPLE_RATE * MAX_RECORD_SECONDS;
const int WAV_HEADER_SIZE = 44;
const int MAX_AUDIO_BYTES = NUM_SAMPLES * 2;
const int WAV_SIZE = WAV_HEADER_SIZE + MAX_AUDIO_BYTES;

// Simple energy-based VAD settings
const int VAD_WINDOW_SAMPLES = 320;       // 20 ms at 16 kHz
const int PRE_ROLL_SAMPLES = 3200;        // Keep the previous 200 ms
const uint32_t SILENCE_END_MS = 700;      // Stop after 700 ms of silence
const uint32_t MIN_SPEECH_MS = 250;       // Ignore very short clicks
const float NOISE_ALPHA = 0.05f;          // Slow background-noise adaptation
const float NOISE_MULTIPLIER = 2.5f;
const float NOISE_MARGIN = 8.0f;
const float MIN_RMS_THRESHOLD = 18.0f;

adc_continuous_handle_t adcHandle = nullptr;

// Allocate WAV buffer globally. The audio samples are stored directly inside
// (wavData + WAV_HEADER_SIZE), completely eliminating secondary buffers and heap fragmentation.
uint8_t wavData[WAV_SIZE];

// Helper to translate ESP32 Wi-Fi disconnect reason codes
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
    case 15:  return "4WAY_HANDSHAKE_TIMEOUT (Incorrect password or WPA mode)";
    case 36:  return "NO_AP_FOUND_IN_RSSI_THRESHOLD (Signal too weak / out of range)";
    case 200: return "BEACON_TIMEOUT";
    case 201: return "NO_AP_FOUND (SSID not found or out of range / 5 GHz only)";
    case 202: return "AUTH_FAIL (Incorrect Wi-Fi password)";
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
  write16(h + 20, 1);       // PCM
  write16(h + 22, 1);       // Mono
  write32(h + 24, SAMPLE_RATE);
  write32(h + 28, SAMPLE_RATE * 2);
  write16(h + 32, 2);       // Block align
  write16(h + 34, 16);      // 16-bit
  memcpy(h + 36, "data", 4);
  write32(h + 40, audioBytes);
}

bool setupADC() {
  adc_continuous_handle_cfg_t handleConfig = {};
  handleConfig.max_store_buf_size = 8192;
  handleConfig.conv_frame_size = 256;

  esp_err_t err = adc_continuous_new_handle(&handleConfig, &adcHandle);
  if (err != ESP_OK) {
    Serial.printf("ADC handle error: %d\n", err);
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
    Serial.printf("ADC config error: %d\n", err);
    return false;
  }

  return true;
}

// Read the next ADC sample from the continuous driver. Any extra samples
// returned in the same ADC frame are kept for the next call.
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
        adcHandle, adcBuffer, sizeof(adcBuffer), &bufferBytes, timeoutMs);

    if (err == ESP_ERR_TIMEOUT) return false;
    if (err != ESP_OK) {
      Serial.printf("ADC read error: %d\n", err);
      return false;
    }
  }
}

// Calculates the AC energy (RMS) of a window after removing its DC average.
float calculateWindowRms(const int16_t *samples, int count, float &meanOut) {
  int64_t sum = 0;
  for (int i = 0; i < count; i++) sum += samples[i];
  meanOut = (float)sum / count;

  double squaredSum = 0.0;
  for (int i = 0; i < count; i++) {
    double centered = samples[i] - meanOut;
    squaredSum += centered * centered;
  }
  return sqrt(squaredSum / count);
}

bool recordAudio() {
  int16_t *wavSamples = (int16_t *)(wavData + WAV_HEADER_SIZE);
  int16_t preRoll[PRE_ROLL_SAMPLES];
  int preRollWrite = 0;
  int preRollCount = 0;
  int16_t window[VAD_WINDOW_SAMPLES];
  float noiseRms = 0.0f;
  bool noiseInitialized = false;
  int calibrationWindows = 30; // 600 ms of initial background measurement
  int aboveThresholdWindows = 0;

  Serial.println("\nVAD starting. Please keep quiet briefly for background calibration...");
  adc_continuous_stop(adcHandle);
  adc_continuous_flush_pool(adcHandle);
  if (adc_continuous_start(adcHandle) != ESP_OK) {
    Serial.println("Could not start ADC.");
    return false;
  }

  // Background calibration and speech waiting loop.
  bool speechStarted = false;
  while (!speechStarted) {
    int got = 0;
    while (got < VAD_WINDOW_SAMPLES) {
      uint16_t value;
      if (!readAdcSample(value, 1000)) {
        Serial.println("Timed out while waiting for microphone samples.");
        adc_continuous_stop(adcHandle);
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

    // Maintain a circular pre-roll buffer, even before speech is detected.
    for (int i = 0; i < VAD_WINDOW_SAMPLES; i++) {
      preRoll[preRollWrite] = window[i];
      preRollWrite = (preRollWrite + 1) % PRE_ROLL_SAMPLES;
      if (preRollCount < PRE_ROLL_SAMPLES) preRollCount++;
    }

    if (calibrationWindows > 0) {
      calibrationWindows--;
      if (calibrationWindows == 0) {
        Serial.printf("Background RMS: %.1f | Initial threshold: %.1f\n", noiseRms, threshold);
        Serial.println("Listening... speak a command.");
      }
      continue;
    }

    if (rms > threshold) {
      aboveThresholdWindows++;
    } else {
      aboveThresholdWindows = 0;
      // Adapt only while idle; do not let speech raise the noise estimate.
      noiseRms = (1.0f - NOISE_ALPHA) * noiseRms + NOISE_ALPHA * rms;
    }

    if (aboveThresholdWindows >= 2) {
      speechStarted = true;
      Serial.printf("Speech detected. RMS: %.1f | Threshold: %.1f\n", rms, threshold);
    }
  }

  // Copy pre-roll chronologically so the first syllable is less likely to be cut off.
  int count = 0;
  int oldest = (preRollCount == PRE_ROLL_SAMPLES) ? preRollWrite : 0;
  for (int i = 0; i < preRollCount && count < NUM_SAMPLES; i++) {
    wavSamples[count++] = preRoll[(oldest + i) % PRE_ROLL_SAMPLES];
  }

  uint32_t speechStartMs = millis();
  uint32_t silenceStartMs = 0;
  bool silenceTiming = false;
  int lowEnergyWindows = 0;

  Serial.println("Recording speech...");
  while (count < NUM_SAMPLES) {
    int got = 0;
    while (got < VAD_WINDOW_SAMPLES && count + got < NUM_SAMPLES) {
      uint16_t value;
      if (!readAdcSample(value, 1000)) {
        Serial.println("ADC timeout during speech recording.");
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
      Serial.println("Silence detected. Stopping recording.");
      break;
    }
  }

  adc_continuous_stop(adcHandle);

  if (count < SAMPLE_RATE / 4) {
    Serial.println("Captured audio was too short; ignoring it.");
    return false;
  }

  // Remove DC bias and convert 12-bit ADC values to signed 16-bit PCM.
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
  Serial.printf("Captured %d samples (%.2f seconds). Background RMS: %.1f\n",
                count, (float)count / SAMPLE_RATE, noiseRms);
  Serial.printf("WAV prepared (%u bytes). Free Heap: %u bytes\n",
                (unsigned)(WAV_HEADER_SIZE + audioBytes), (unsigned)ESP.getFreeHeap());
  return true;
}

// Read the WAV data-chunk size written by recordAudio().
uint32_t readWavDataSize() {
  return (uint32_t)wavData[40] | ((uint32_t)wavData[41] << 8) |
         ((uint32_t)wavData[42] << 16) | ((uint32_t)wavData[43] << 24);
}

// Send the existing WAV buffer directly to the Python server.
// The server accepts raw audio/wav bytes, so no multipart copy is needed.
bool sendAudioToPythonServer() {
  HTTPClient http;

  if (!http.begin(SERVER_URL)) {
    Serial.println("Could not connect to Python server URL.");
    return false;
  }

  http.setTimeout(120000);
  http.addHeader("Content-Type", "audio/wav");

  Serial.println("Sending WAV to Python server...");
  uint32_t audioBytes = readWavDataSize();
  int code = http.POST(wavData, WAV_HEADER_SIZE + audioBytes);
  String response = http.getString();

  Serial.printf("Python server HTTP status: %d\n", code);

  if (code < 200 || code >= 300) {
    Serial.println("Python server returned an error:");
    Serial.println(response);
    http.end();
    return false;
  }

  JsonDocument doc;
  DeserializationError error = deserializeJson(doc, response);

  if (error) {
    Serial.print("Could not parse Python server response: ");
    Serial.println(error.c_str());
    Serial.println(response);
    http.end();
    return false;
  }

  bool success = doc["success"] | false;
  if (!success) {
    Serial.println("Python server reported processing failure.");
    Serial.println(response);
    http.end();
    return false;
  }

  const char* transcript = doc["transcript"] | "";
  Serial.println("\n========== PYTHON SERVER RESULT ==========");
  Serial.print("Recognised words: ");
  Serial.println(transcript);

  JsonObject result = doc["result"].as<JsonObject>();
  const char* type = result["type"] | "unknown";
  Serial.printf("Classification: %s\n", type);

  // Print the complete structured result for now.
  // We will add validated GPIO actuation after confirming the server pipeline.
  Serial.println("Result JSON:");
  serializeJsonPretty(result, Serial);
  Serial.println();
  Serial.println("==========================================");

  http.end();
  return true;
}

static uint8_t lastLoggedReason = 0;

void connectToWiFi() {
  Serial.println("\n========================================");
  Serial.println("       Wi-Fi Diagnostics & Connection   ");
  Serial.println("========================================");

  // Ensure any active station connections are stopped before scanning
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
    Serial.println("  -> No 2.4 GHz networks detected in range.");
  } else {
    Serial.printf("  -> Found %d visible 2.4 GHz network(s):\n", numNetworks);
    for (int i = 0; i < numNetworks; ++i) {
      String ssid = WiFi.SSID(i);
      int32_t rssi = WiFi.RSSI(i);
      int32_t ch = WiFi.channel(i);
      Serial.printf("     [%2d] \"%s\" (len=%d, RSSI=%d dBm, Ch=%d)\n", 
                    i + 1, ssid.c_str(), ssid.length(), rssi, ch);

      // Check if SSID matches trimmed or starts with "naveen"
      String itemTrimmed = ssid;
      itemTrimmed.trim();
      if (itemTrimmed.equalsIgnoreCase(targetTrimmed) || itemTrimmed.startsWith("naveen") || itemTrimmed.startsWith("Naveen")) {
        matchedSSID = ssid; // Use exact broadcasted name (including any trailing space)
        targetRSSI = rssi;
        targetChannel = ch;
      }
    }
  }

  // Determine what SSID to attempt
  String ssidToConnect = matchedSSID.length() > 0 ? matchedSSID : String(WIFI_SSID);

  if (matchedSSID.length() > 0) {
    Serial.printf("\n[OK] Matched target network: \"%s\" (Ch: %d, RSSI: %d dBm)!\n", 
                  ssidToConnect.c_str(), targetChannel, targetRSSI);
  } else {
    Serial.println("\n-------------------------------------------------------------");
    Serial.printf("[!] WARNING: Target SSID \"%s\" was NOT found in the 2.4 GHz scan!\n", WIFI_SSID);
    Serial.println("    ESP32 only supports 2.4 GHz. If using a phone hotspot:");
    Serial.println("    - Android: Set Hotspot AP Band to '2.4 GHz' (not 5 GHz).");
    Serial.println("    - iPhone:  Enable 'Maximize Compatibility' in Personal Hotspot.");
    Serial.println("    - Ensure hotspot is turned ON and phone screen stays on Personal Hotspot.");
    Serial.println("-------------------------------------------------------------\n");
  }

  // Setup disconnect event listener with deduplicated output
  WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
    uint8_t reason = info.wifi_sta_disconnected.reason;
    if (reason != lastLoggedReason) {
      lastLoggedReason = reason;
      Serial.printf("\n[Wi-Fi Event] Status: Disconnected (Reason %d: %s)\n", reason, getWiFiDisconnectReason(reason));
    }
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);

  Serial.printf("[2/3] Connecting to SSID: \"%s\"...\n", ssidToConnect.c_str());
  WiFi.begin(ssidToConnect.c_str(), WIFI_PASSWORD);

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 30) {
    delay(500);
    Serial.print(".");
    attempts++;
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\n[3/3] >>> Wi-Fi Connected Successfully! <<<");
    Serial.print("  Connected to SSID : ");
    Serial.println(WiFi.SSID());
    Serial.print("  Assigned IP       : ");
    Serial.println(WiFi.localIP());
    Serial.print("  Signal (RSSI)     : ");
    Serial.print(WiFi.RSSI());
    Serial.println(" dBm");
    Serial.println("========================================\n");
  } else {
    Serial.printf("\n[3/3] [FAILED] Could not connect. Status code: %d\n", (int)WiFi.status());
    if (matchedSSID.length() > 0) {
      Serial.println("  -> Network is visible! Please verify the password and ensure hotspot security is WPA2-Personal.");
    } else {
      Serial.println("  -> Network is NOT visible to the ESP32. Check 2.4 GHz hotspot settings.");
    }
  }
}

void setup() {
  Serial.begin(115200);

  // Give USB CDC up to 3 seconds to establish connection with laptop
  unsigned long t0 = millis();
  while (!Serial && (millis() - t0 < 3000)) {
    delay(10);
  }
  delay(500);

  Serial.println("\n========================================");
  Serial.println("  MAX4466 Speech Recognition (ESP32-S3) ");
  Serial.println("========================================");

  connectToWiFi();

  if (!setupADC()) {
    Serial.println("ADC setup failed. Halting.");
    while (true) delay(1000);
  }
  Serial.println("ADC Continuous driver initialized.");
}

void loop() {
  // If Wi-Fi is disconnected, attempt to reconnect
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("\nWi-Fi is not connected. Retrying in 5 seconds...");
    delay(5000);
    connectToWiFi();
    if (WiFi.status() != WL_CONNECTED) {
      return;
    }
  }

  Serial.println("\n--------------------------------");
  Serial.println("Get ready to speak...");

  if (!recordAudio()) {
    Serial.println("Recording failed.");
    delay(3000);
    return;
  }

  if (!sendAudioToPythonServer()) {
    Serial.println("Python server processing failed.");
    delay(3000);
    return;
  }

  delay(3000);
}