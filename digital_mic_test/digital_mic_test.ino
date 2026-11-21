// ============================================================
//  Digital I2S Microphone (INMP441) Diagnostic Test Sketch
// ============================================================
#include <Arduino.h>
#include "driver/i2s.h"

// --- Pin Assignment for INMP441 ---
#define I2S_SCK_PIN   15   // SCK / BCLK (Bit Clock)
#define I2S_WS_PIN    16   // WS / LRCL  (Word Select / Frame Clock)
#define I2S_SD_PIN    17   // SD / DOUT  (Serial Data output from mic)
#define I2S_PORT      I2S_NUM_0

void setupI2S() {
  i2s_config_t i2s_config = {
    .mode                 = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
    .sample_rate          = 16000,
    .bits_per_sample      = I2S_BITS_PER_SAMPLE_32BIT,
    .channel_format       = I2S_CHANNEL_FMT_ONLY_LEFT,
    .communication_format = i2s_comm_format_t(I2S_COMM_FORMAT_STAND_I2S),
    .intr_alloc_flags     = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count        = 4,
    .dma_buf_len          = 256,
    .use_apll             = false,
    .tx_desc_auto_clear   = false,
    .fixed_mclk           = 0
  };

  i2s_pin_config_t pin_config = {
    .bck_io_num   = I2S_SCK_PIN,
    .ws_io_num    = I2S_WS_PIN,
    .data_out_num = I2S_PIN_NO_CHANGE,
    .data_in_num  = I2S_SD_PIN
  };

  esp_err_t err = i2s_driver_install(I2S_PORT, &i2s_config, 0, NULL);
  if (err != ESP_OK) {
    Serial.printf("[ERROR] i2s_driver_install failed: %d\n", err);
    return;
  }

  err = i2s_set_pin(I2S_PORT, &pin_config);
  if (err != ESP_OK) {
    Serial.printf("[ERROR] i2s_set_pin failed: %d\n", err);
    return;
  }

  i2s_zero_dma_buffer(I2S_PORT);
  Serial.println("[OK] I2S Driver installed & pins configured successfully!");
}

void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);

  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 2000) delay(10);

  Serial.println("\n=======================================================");
  Serial.println("   INMP441 Digital I2S Microphone Diagnostic Tool      ");
  Serial.println("=======================================================");
  Serial.printf("  SCK (Clock) : GPIO %d\n", I2S_SCK_PIN);
  Serial.printf("  WS  (Select): GPIO %d\n", I2S_WS_PIN);
  Serial.printf("  SD  (Data)  : GPIO %d\n", I2S_SD_PIN);
  Serial.println("  L/R (Select): GND (Left Channel)");
  Serial.println("  VDD         : 3.3V ONLY");
  Serial.println("  GND         : GND");
  Serial.println("=======================================================\n");

  setupI2S();
}

void loop() {
  const int SAMPLES = 320; // 20 ms @ 16 kHz
  int32_t rawSamples[SAMPLES];
  size_t bytesRead = 0;

  esp_err_t err = i2s_read(I2S_PORT, rawSamples, sizeof(rawSamples), &bytesRead, pdMS_TO_TICKS(100));
  if (err != ESP_OK || bytesRead == 0) {
    Serial.println("[ERROR] I2S Read timeout or failed!");
    delay(500);
    return;
  }

  int samplesRead = bytesRead / sizeof(int32_t);
  int64_t sum = 0;
  int32_t maxVal = -2147483647;
  int32_t minVal =  2147483647;
  bool allZeros = true;

  // Process 24-bit audio inside 32-bit slot
  int16_t pcm16[SAMPLES];
  for (int i = 0; i < samplesRead; i++) {
    int32_t s = rawSamples[i] >> 14; // Extract MSB 16 bits from 24/32-bit slot
    pcm16[i] = (int16_t)s;
    if (rawSamples[i] != 0) allZeros = false;
    sum += s;
    if (s > maxVal) maxVal = s;
    if (s < minVal) minVal = s;
  }

  if (allZeros) {
    Serial.println("[ALERT] >>> All samples are 000000! <<< Check: L/R connected to GND? VDD on 3.3V? Pins tight?");
    delay(1000);
    return;
  }

  // Calculate RMS
  float mean = (float)sum / samplesRead;
  double sqSum = 0;
  for (int i = 0; i < samplesRead; i++) {
    double diff = pcm16[i] - mean;
    sqSum += diff * diff;
  }
  float rms = sqrt(sqSum / samplesRead);
  int peakToPeak = maxVal - minVal;

  // Visual VU Bar (up to 40 characters)
  int barLen = (int)(rms / 40.0f);
  if (barLen > 40) barLen = 40;
  char vuBar[45];
  memset(vuBar, ' ', 40);
  for (int b = 0; b < barLen; b++) vuBar[b] = '#';
  vuBar[40] = '\0';

  static unsigned long lastPrint = 0;
  if (millis() - lastPrint > 150) {
    lastPrint = millis();
    Serial.printf("[MIC VU] |%s| RMS: %5.1f | P-P: %6d ", vuBar, rms, peakToPeak);
    if (rms > 250) {
      Serial.print(">>> LOUD / VOICE DETECTED! <<<");
    } else if (rms > 50) {
      Serial.print("-> Sound Detected (Healthy)");
    } else {
      Serial.print("-> Quiet Room (Normal)");
    }
    Serial.println();
  }
}
