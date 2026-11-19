#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>

#define TFT_CS    14
#define TFT_DC    21
#define TFT_RST   47
#define TFT_MOSI  11
#define TFT_SCLK  12
#define TFT_MISO  13
#define TFT_LED   48

SPIClass tftSPI(FSPI);
Adafruit_ILI9341 tft(&tftSPI, TFT_DC, TFT_CS, TFT_RST);

void drawSmartHomeUI() {
  tft.fillScreen(ILI9341_BLACK);

  // Top Title Bar
  tft.fillRect(0, 0, 320, 32, ILI9341_NAVY);
  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(55, 8);
  tft.print("SMART HOME SYSTEM");

  // Environmental Sensors Card (Left)
  tft.drawRoundRect(10, 42, 145, 140, 6, ILI9341_CYAN);
  tft.fillRect(15, 36, 100, 14, ILI9341_BLACK);
  tft.setTextColor(ILI9341_CYAN);
  tft.setTextSize(1);
  tft.setCursor(20, 38);
  tft.print("ENVIRONMENT");

  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(20, 58);  tft.print("TEMP:");
  tft.setTextColor(ILI9341_GREEN);
  tft.setTextSize(2);
  tft.setCursor(20, 70);  tft.print("26.4 C");

  tft.setTextSize(1);
  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(20, 100); tft.print("HUMIDITY:");
  tft.setTextColor(ILI9341_YELLOW);
  tft.setTextSize(2);
  tft.setCursor(20, 112); tft.print("58.0 %");

  tft.setTextSize(1);
  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(20, 142); tft.print("AIR / GAS ADC:");
  tft.setTextColor(ILI9341_GREEN);
  tft.setTextSize(2);
  tft.setCursor(20, 154); tft.print("SAFE (480)");

  // Actuator Devices Card (Right)
  tft.drawRoundRect(165, 42, 145, 140, 6, ILI9341_MAGENTA);
  tft.fillRect(170, 36, 85, 14, ILI9341_BLACK);
  tft.setTextColor(ILI9341_MAGENTA);
  tft.setTextSize(1);
  tft.setCursor(175, 38);
  tft.print("ACTUATORS");

  tft.setTextSize(1);
  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(175, 58);  tft.print("1. Bedroom: "); tft.setTextColor(ILI9341_GREEN); tft.print("ON");
  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(175, 80);  tft.print("2. Porch  : "); tft.setTextColor(ILI9341_RED);   tft.print("OFF");
  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(175, 102); tft.print("3. Kitchen: "); tft.setTextColor(ILI9341_RED);   tft.print("OFF");
  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(175, 124); tft.print("4. Bed Fan: "); tft.setTextColor(ILI9341_GREEN); tft.print("ON");
  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(175, 146); tft.print("5. Living : "); tft.setTextColor(ILI9341_RED);   tft.print("OFF");

  // Bottom Status Bar
  tft.drawRoundRect(10, 190, 300, 42, 6, ILI9341_DARKGREY);
  tft.setTextColor(ILI9341_CYAN);
  tft.setTextSize(1);
  tft.setCursor(20, 200);
  tft.print("VOICE: 'Computer, turn on bedroom light'");
  tft.setTextColor(ILI9341_GREEN);
  tft.setCursor(20, 214);
  tft.print("SYSTEM STATUS: ALL CLEAR [LOW RISK]");
}

void setup() {
  Serial.begin(115200);

  // Turn on backlight in case pin 48 is wired to LED pin
  pinMode(TFT_LED, OUTPUT);
  digitalWrite(TFT_LED, HIGH);

  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 2000) delay(10);
  Serial.println("\n[DISPLAY TEST] Starting SPI TFT initialization...");

  // Initialize SPI with custom pins
  tftSPI.begin(TFT_SCLK, TFT_MISO, TFT_MOSI, TFT_CS);
  tft.begin(40000000); // 40 MHz SPI clock for fast rendering
  tft.setRotation(3);  // Landscape mode (320x240)

  Serial.println("[DISPLAY TEST] Running Color Flash Test...");
  tft.fillScreen(ILI9341_RED);   delay(400);
  tft.fillScreen(ILI9341_GREEN); delay(400);
  tft.fillScreen(ILI9341_BLUE);  delay(400);

  Serial.println("[DISPLAY TEST] Rendering Smart Home Dashboard...");
  drawSmartHomeUI();
  Serial.println("[DISPLAY TEST] Display test completed successfully!");
}

int count = 0;
void loop() {
  delay(1000);
  count++;

  // Update animated heartbeat counter on the display
  tft.fillRect(240, 8, 70, 16, ILI9341_NAVY);
  tft.setTextColor(ILI9341_YELLOW);
  tft.setTextSize(1);
  tft.setCursor(245, 12);
  tft.printf("LIVE %ds", count);
}
