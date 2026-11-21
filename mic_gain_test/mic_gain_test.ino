// ============================================================
//  MAX4466 Analog Microphone Gain & Calibration Tester
// ============================================================
#include <Arduino.h>

#define MIC_PIN 4

void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);

  analogReadResolution(12); // 0 - 4095
  analogSetAttenuation(ADC_11db);

  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 2000) delay(10);

  Serial.println("\n=======================================================");
  Serial.println("     MAX4466 Microphone Gain Calibration Tool          ");
  Serial.println("=======================================================");
  Serial.println("  Connected to GPIO 4 (ADC1_CH3)                       ");
  Serial.println("  Quiet Room Goal : RMS ~ 10 - 35                      ");
  Serial.println("  Normal Speech   : RMS ~ 120 - 400 (Peak > 1000)      ");
  Serial.println("  Clipping / High : RMS > 500 or Peak-to-Peak > 3800   ");
  Serial.println("=======================================================\n");
}

void loop() {
  const int SAMPLES = 400;
  int raw[SAMPLES];
  long sum = 0;
  int minVal = 4096;
  int maxVal = 0;

  for (int i = 0; i < SAMPLES; i++) {
    int v = analogRead(MIC_PIN);
    raw[i] = v;
    sum += v;
    if (v < minVal) minVal = v;
    if (v > maxVal) maxVal = v;
    delayMicroseconds(50); // ~20 kHz sample rate
  }

  float mean = (float)sum / SAMPLES;
  double sqSum = 0;
  for (int i = 0; i < SAMPLES; i++) {
    double diff = raw[i] - mean;
    sqSum += diff * diff;
  }
  float rms = sqrt(sqSum / SAMPLES);
  int peakToPeak = maxVal - minVal;

  // Visual VU Bar (up to 30 characters)
  int barLen = (int)(rms / 12.0f);
  if (barLen > 30) barLen = 30;
  char bar[35];
  memset(bar, ' ', 30);
  for (int b = 0; b < barLen; b++) bar[b] = '=';
  bar[30] = '\0';

  Serial.printf("[MIC GAIN] |%s| RMS: %5.1f | P-P: %4d | Bias: %4.0f ",
                bar, rms, peakToPeak, mean);

  if (peakToPeak >= 3850) {
    Serial.println("--> [TOO HIGH / CLIPPING] (Turn screw counter-clockwise)");
  } else if (rms >= 120) {
    Serial.println("--> [PERFECT! VOICE DETECTED] (Great Gain!)");
  } else if (rms >= 40) {
    Serial.println("--> [MODERATE SOUND] (Speaking or background noise)");
  } else if (rms >= 8) {
    Serial.println("--> [QUIET ROOM] (Good baseline)");
  } else {
    Serial.println("--> [TOO LOW / SILENT] (Turn screw clockwise to increase)");
  }

  delay(120);
}
