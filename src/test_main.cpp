#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <VL53L1X.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>

// KIEM TRA DI DAY - chan giong main.cpp
#define SDA_PIN     8
#define SCL_PIN     9
#define MOTOR_PIN   4
#define BUZZER_PIN  5
#define BUTTON_PIN  7
#define US_TRIG_PIN 15
#define US_ECHO_PIN 16
#define TFT_CS      10
#define TFT_MOSI    11
#define TFT_SCK     12
#define TFT_DC      13
#define TFT_RST     14

const uint8_t BUZZER_CHANNEL = 4;

VL53L1X sensor;
Adafruit_ST7735 tft = Adafruit_ST7735(TFT_CS, TFT_DC, TFT_MOSI, TFT_SCK, TFT_RST);

bool tofOk = false;
int  lastButton = HIGH;
uint32_t lastPrintMs = 0;

float readUsCm() {
  digitalWrite(US_TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(US_TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(US_TRIG_PIN, LOW);
  uint32_t us = pulseIn(US_ECHO_PIN, HIGH, 30000);
  return us == 0 ? -1.0f : us * 0.0343f / 2.0f;
}

void testTFT() {
  Serial.println("\n[1] MAN HINH: phai thay DO -> XANH LA -> XANH DUONG -> chu TEST OK");
  tft.initR(INITR_BLACKTAB);
  tft.setRotation(0);
  tft.fillScreen(ST77XX_RED);   delay(800);
  tft.fillScreen(ST77XX_GREEN); delay(800);
  tft.fillScreen(ST77XX_BLUE);  delay(800);
  tft.fillScreen(ST77XX_BLACK);
  tft.setTextColor(ST77XX_WHITE);
  tft.setTextSize(2);
  tft.setCursor(16, 70);
  tft.print("TEST OK");
}

void testMotor() {
  Serial.println("\n[2] MOTOR (GPIO 4): ca 2 motor phai rung 3 lan");
  for (int i = 0; i < 3; i++) {
    digitalWrite(MOTOR_PIN, HIGH); delay(400);
    digitalWrite(MOTOR_PIN, LOW);  delay(400);
  }
}

void testBuzzer() {
  Serial.println("\n[3] LOA (GPIO 5): phai nghe 3 tieng tu tram den cao");
  const uint32_t tones[] = {800, 1500, 2500};
  for (uint32_t f : tones) {
    ledcWriteTone(BUZZER_CHANNEL, f); delay(400);
    ledcWriteTone(BUZZER_CHANNEL, 0); delay(200);
  }
}

void testToF() {
  Serial.println("\n[4] VL53L1X (SDA 8, SCL 9)");
  int found = 0;
  for (uint8_t addr = 1; addr < 127; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      Serial.printf("    Thay thiet bi I2C: 0x%02X\n", addr);
      if (addr == 0x29) found = 1;
    }
  }
  if (!found) {
    Serial.println("    LOI: khong thay 0x29. Kiem tra VIN, GND, SDA, SCL (co the dao SDA/SCL).");
    tofOk = false;
    return;
  }
  sensor.setTimeout(500);
  tofOk = sensor.init();
  if (tofOk) {
    sensor.setDistanceMode(VL53L1X::Long);
    sensor.setMeasurementTimingBudget(50000);
    sensor.startContinuous(60);
    Serial.println("    OK");
  } else {
    Serial.println("    LOI: thay 0x29 nhung khoi tao that bai.");
  }
}

void testUltrasonic() {
  Serial.println("\n[5] HY-SR04 (TRIG 15, ECHO 16): dat vat cach 20-50 cm");
  int good = 0;
  for (int i = 0; i < 5; i++) {
    if (readUsCm() > 0) good++;
    delay(100);
  }
  if (good >= 3) Serial.printf("    OK (%d/5 lan co tin hieu)\n", good);
  else Serial.printf("    LOI (%d/5). Kiem tra VCC 5V, GND, TRIG, ECHO va cau phan ap.\n", good);
}

void runAll() {
  Serial.println("\n===== BAT DAU KIEM TRA DI DAY =====");
  testTFT();
  testMotor();
  testBuzzer();
  testToF();
  testUltrasonic();
  Serial.println("\n[6] NUT NHAN (GPIO 7): bam thu, phai hien 'NUT: NHAN' va loa keu");
  if (digitalRead(BUTTON_PIN) == LOW)
    Serial.println("    LOI: chan 7 dang noi GND du chua bam. Kiem tra lai nut.");
  Serial.println("\nGo 'r' roi Enter de kiem tra lai.\n");
}

void setup() {
  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 5000) delay(10);
  delay(500);

  pinMode(MOTOR_PIN, OUTPUT);
  digitalWrite(MOTOR_PIN, LOW);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(US_TRIG_PIN, OUTPUT);
  pinMode(US_ECHO_PIN, INPUT);

  ledcSetup(BUZZER_CHANNEL, 2000, 8);
  ledcAttachPin(BUZZER_PIN, BUZZER_CHANNEL);

  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(400000);

  runAll();
}

void loop() {
  if (Serial.available() && Serial.read() == 'r') runAll();

  int button = digitalRead(BUTTON_PIN);
  if (button != lastButton) {
    delay(30); // chong doi
    button = digitalRead(BUTTON_PIN);
    if (button != lastButton) {
      lastButton = button;
      Serial.println(button == LOW ? "NUT: NHAN" : "NUT: NHA");
      ledcWriteTone(BUZZER_CHANNEL, button == LOW ? 2000 : 0);
    }
  }

  if (millis() - lastPrintMs >= 1000) {
    lastPrintMs = millis();
    float tof = -1.0f;
    if (tofOk) {
      uint16_t mm = sensor.read();
      if (!sensor.timeoutOccurred() && sensor.ranging_data.range_status == VL53L1X::RangeValid)
        tof = mm / 10.0f;
    }
    Serial.printf("Do sau: %.1f cm | Vat can: %.1f cm  (-1 = khong co tin hieu)\n", tof, readUsCm());
  }
}