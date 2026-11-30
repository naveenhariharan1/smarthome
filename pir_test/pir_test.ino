// Multi-pin PIR Sensor Diagnostic for Arduino Uno
// Tests digital pins D2 through D8, and A0 through A3

const int testPins[] = {2, 3, 4, 5, 6, 7, 8, A0, A1, A2, A3};
const int numPins = sizeof(testPins) / sizeof(testPins[0]);
int lastStates[numPins];

void setup() {
  Serial.begin(115200);
  pinMode(13, OUTPUT); // Onboard LED indicates motion

  for (int i = 0; i < numPins; i++) {
    pinMode(testPins[i], INPUT);
    lastStates[i] = digitalRead(testPins[i]);
  }

  Serial.println("==================================================");
  Serial.println("      PIR Sensor Diagnostic - Arduino Uno");
  Serial.println("==================================================");
  Serial.println("Scanning pins: D2, D3, D4, D5, D6, D7, D8, A0, A1, A2, A3");
  Serial.println("NOTE: PIR sensors need 30-60s after power-on to stabilize.");
  Serial.println("Wave your hand in front of the PIR lens now!\n");
}

void loop() {
  bool anyMotion = false;
  unsigned long now = millis();

  for (int i = 0; i < numPins; i++) {
    int state = digitalRead(testPins[i]);
    if (state != lastStates[i]) {
      lastStates[i] = state;
      int pNum = testPins[i];
      if (pNum >= A0) {
        Serial.print("[PIR EVENT] Pin A");
        Serial.print(pNum - A0);
      } else {
        Serial.print("[PIR EVENT] Pin D");
        Serial.print(pNum);
      }

      if (state == HIGH) {
        Serial.println(" -> MOTION DETECTED! (HIGH)");
        digitalWrite(13, HIGH);
      } else {
        Serial.println(" -> Motion ended (LOW)");
        digitalWrite(13, LOW);
      }
    }
    if (state == HIGH) anyMotion = true;
  }

  // Periodic heartbeat every 3 seconds showing current live pin states
  static unsigned long lastHeartbeat = 0;
  if (now - lastHeartbeat >= 3000) {
    lastHeartbeat = now;
    Serial.print("[Live Pins] ");
    for (int i = 0; i < numPins; i++) {
      int pNum = testPins[i];
      if (pNum >= A0) {
        Serial.print("A"); Serial.print(pNum - A0);
      } else {
        Serial.print("D"); Serial.print(pNum);
      }
      Serial.print(":");
      Serial.print(digitalRead(testPins[i]));
      Serial.print(" ");
    }
    Serial.println();
  }

  delay(50);
}
