#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <VL53L1X.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>

#include "ble_telemetry.h"

// =====================================================
// ESP32-S3 + VL53L1X + HY-SR04 + TFT ST7735 + MOTOR + BUZZER + NUT
//
// VL53L1X : SDA 8, SCL 9, huong XUONG DAT -> DIEU KHIEN MOTOR + BUZZER
// HY-SR04 : TRIG 15, ECHO 16 (cau phan ap 5V->3.3V) -> CHI HIEN THI
// TFT     : SCK 12, SDA 11, A0 13, RESET 14, CS 10
// Motor   : GPIO 4 | Buzzer thu dong: GPIO 5 | Nut: GPIO 7 <-> GND
// =====================================================

#define SDA_PIN       8
#define SCL_PIN       9
#define MOTOR_PIN     4
#define BUZZER_PIN    5
#define BUTTON_PIN    7
#define US_TRIG_PIN   15
#define US_ECHO_PIN   16
#define TFT_CS        10
#define TFT_MOSI      11
#define TFT_SCK       12
#define TFT_DC        13
#define TFT_RST       14

DistanceSettings distanceSettings;

const uint32_t MOTOR_FREQ     = 20000;
const uint8_t  PWM_BITS       = 8;
const uint8_t  MOTOR_CHANNEL  = 0;
const uint8_t  BUZZER_CHANNEL = 4;

const uint32_t SENSOR_PERIOD_MS    = 60;
const uint32_t US_PERIOD_MS        = 80;
const uint32_t REPORT_PERIOD_MS    = 250;
const uint32_t DEBOUNCE_MS         = 50;
const uint32_t BUTTON_COOLDOWN_MS  = 350;
const uint32_t SENSOR_TIMEOUT_MS   = 500;
const uint32_t US_PULSE_TIMEOUT_US = 12000; // ~200 cm
const uint8_t  MAX_BAD_READS       = 4;

// Do sau (cm) = so do VL53L1X - moc mat dat
const float   DEPTH_L1 = 15.0f;
const float   DEPTH_L2 = 40.0f;
const float   DEPTH_L3 = 60.0f;
const float   DEPTH_L4 = 80.0f;
const float   DEPTH_L5 = 100.0f;
const uint8_t CAL_SAMPLES = 15;

struct DropPattern {
  uint16_t periodMs, onMs;
  uint8_t  power;
  uint16_t toneHz;
};
const DropPattern DROP_PATTERNS[] = {
  {1000, 100, 150,  600}, // muc 1: 15-40 cm
  { 800, 120, 170,  700}, // muc 2: 40-60 cm
  { 500, 120, 210,  800}, // muc 3: 60-80 cm
  { 250, 120, 255,  900}, // muc 4: 80-100 cm
  { 100, 100, 255, 1000}, // muc 5: >=100 cm / mat tin hieu (lien tuc)
};

VL53L1X sensor;
Adafruit_ST7735 tft = Adafruit_ST7735(TFT_CS, TFT_DC, TFT_MOSI, TFT_SCK, TFT_RST);

bool sensorReady   = false;
bool motorReady    = false;
bool buzzerReady   = false;
bool tftReady      = false;
bool systemEnabled = true;  // tu bat khi cap nguon
int  dropLevel     = 0;   // 0 = an toan, 1..5
int  alarmLevel    = 0;   // muc dang phat ra motor/buzzer
bool beepOn        = false;

float tofDistanceCm = -1.0f; // VL53L1X
float usDistanceCm  = -1.0f; // HY-SR04

float    groundCm       = -1.0f;
float    calSum         = 0;
uint8_t  calCount       = 0;
uint32_t lastCalFrameMs = 0;

uint8_t badReads   = 0;
uint8_t usBadReads = 0;

uint32_t lastSensorMs       = 0;
uint32_t lastUsMs           = 0;
uint32_t lastDataMs         = 0;
uint32_t lastFrameMs        = 0;
uint32_t lastReportMs       = 0;
uint32_t lastButtonChangeMs = 0;
uint32_t lastToggleMs       = 0;

bool buttonLastReading = HIGH;
bool buttonStableState = HIGH;
bool buttonPressedArm  = false;
bool buttonChecked     = false;
bool lastRangeValid    = false;

// ---------------- PWM (Core 2.x / 3.x) ----------------
bool setupMotorPWM() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  return ledcAttach(MOTOR_PIN, MOTOR_FREQ, PWM_BITS);
#else
  if (ledcSetup(MOTOR_CHANNEL, MOTOR_FREQ, PWM_BITS) <= 0) return false;
  ledcAttachPin(MOTOR_PIN, MOTOR_CHANNEL);
  return true;
#endif
}

bool setupBuzzerPWM() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  return ledcAttach(BUZZER_PIN, 2000, 8);
#else
  if (ledcSetup(BUZZER_CHANNEL, 2000, 8) <= 0) return false;
  ledcAttachPin(BUZZER_PIN, BUZZER_CHANNEL);
  return true;
#endif
}

void setMotors(uint8_t power) {
  if (!motorReady) return;
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(MOTOR_PIN, power);
#else
  ledcWrite(MOTOR_CHANNEL, power);
#endif
}

void buzzerTone(uint32_t frequency) {
  if (!buzzerReady) return;
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  if (frequency == 0) ledcWrite(BUZZER_PIN, 0);
  else ledcWriteTone(BUZZER_PIN, frequency);
#else
  if (frequency == 0) ledcWrite(BUZZER_CHANNEL, 0);
  else ledcWriteTone(BUZZER_CHANNEL, frequency);
#endif
}

void stopAlarm() {
  setMotors(0);
  buzzerTone(0);
  beepOn = false;
  alarmLevel = 0;
}

// Motor va buzzer cung nhip
void dropAlarm(int level) {
  const DropPattern &p = DROP_PATTERNS[level - 1];

  if (alarmLevel != level) {
    stopAlarm();
    alarmLevel = level;
  }

  bool on = millis() % p.periodMs < p.onMs;
  setMotors(on ? p.power : 0);

  if (on && !beepOn) {
    buzzerTone(p.toneHz);
    beepOn = true;
  } else if (!on && beepOn) {
    buzzerTone(0);
    beepOn = false;
  }
}

// ---------------- TFT ----------------
void initTFT() {
  tft.initR(INITR_BLACKTAB);
  tft.setRotation(0);
  tft.fillScreen(ST77XX_BLACK);

  tft.fillRect(0, 0, 128, 22, ST77XX_BLUE);
  tft.setTextColor(ST77XX_WHITE);
  tft.setTextSize(1);
  tft.setCursor(10, 7);
  tft.print("DISTANCE RADAR");

  tft.drawFastHLine(0, 50, 128, ST77XX_WHITE);
  tft.drawFastHLine(0, 102, 128, ST77XX_WHITE);

  tft.setTextColor(ST77XX_CYAN);
  tft.setCursor(4, 55);
  tft.print("DO SAU (VL53L1X)");
  tft.setCursor(4, 110);
  tft.print("VAT CAN (HY-SR04)");

  tftReady = true;
}

// Chi ve lai khi noi dung thay doi (tranh nhay man, tranh cham loop)
void printLine(uint8_t id, int y, uint8_t size, uint16_t color, const char *text) {
  static char shown[4][24];
  if (strcmp(shown[id], text) == 0) return;
  snprintf(shown[id], sizeof(shown[id]), "%s", text);

  tft.setTextSize(size);
  tft.setTextColor(color, ST77XX_BLACK);
  tft.setCursor(4, y);
  tft.printf(size == 2 ? "%-10s" : "%-20s", text);
}

void formatCm(char *buf, size_t len, float cm) {
  if (cm < 0) snprintf(buf, len, "---");
  else snprintf(buf, len, "%.1f cm", cm);
}

void updateTFT() {
  if (!tftReady) return;

  const char *status = "AN TOAN";
  uint16_t color = ST77XX_GREEN;

  if (!systemEnabled)      { status = "TAM DUNG";  color = 0x7BEF; }
  else if (!sensorReady)   { status = "LOI ToF";   color = ST77XX_RED; }
  else if (groundCm < 0)   { status = "LAY MOC";   color = ST77XX_WHITE; }
  else if (dropLevel == 5) { status = "HO SAU!";   color = ST77XX_RED; }
  else if (dropLevel == 4) { status = "NGUY HIEM"; color = ST77XX_RED; }
  else if (dropLevel == 3) { status = "CANH BAO";  color = ST77XX_ORANGE; }
  else if (dropLevel > 0)  { status = "CHU Y";     color = ST77XX_YELLOW; }

  printLine(0, 28, 2, color, status);

  char buf[24];
  formatCm(buf, sizeof(buf), tofDistanceCm);
  printLine(1, 68, 2, ST77XX_WHITE, buf);

  if (groundCm >= 0 && tofDistanceCm >= 0)
    snprintf(buf, sizeof(buf), "Moc:%.0f Sau:%.0f", groundCm, tofDistanceCm - groundCm);
  else
    snprintf(buf, sizeof(buf), "Moc:--- Sau:---");
  printLine(2, 89, 1, ST77XX_WHITE, buf);

  formatCm(buf, sizeof(buf), usDistanceCm);
  printLine(3, 128, 2, ST77XX_WHITE, buf);
}

// ---------------- Phat hien ho sau ----------------
void resetGroundCalibration() {
  groundCm = -1.0f;
  calSum = 0;
  calCount = 0;
  lastCalFrameMs = lastFrameMs;
  dropLevel = 0;
}

int getDropLevel() {
  if (!sensorReady) return 0;

  if (groundCm < 0) { // dang lay moc mat dat
    if (lastRangeValid && lastFrameMs != lastCalFrameMs) {
      lastCalFrameMs = lastFrameMs;
      calSum += tofDistanceCm;
      if (++calCount >= CAL_SAMPLES) {
        groundCm = calSum / calCount;
        Serial.printf("Moc mat dat: %.1f cm\n", groundCm);
      }
    }
    return 0;
  }

  if (tofDistanceCm < 0) return 5; // mat tin hieu: coi nhu nguy hiem

  float depth = tofDistanceCm - groundCm;
  if (depth >= DEPTH_L5) return 5;
  if (depth >= DEPTH_L4) return 4;
  if (depth >= DEPTH_L3) return 3;
  if (depth >= DEPTH_L2) return 2;
  if (depth >= DEPTH_L1) return 1;
  return 0;
}

// ---------------- Nut nhan ----------------
void handleButton() {
  uint32_t now = millis();
  bool reading = digitalRead(BUTTON_PIN);

  if (reading != buttonLastReading) {
    lastButtonChangeMs = now;
    buttonLastReading = reading;
  }

  if (now - lastButtonChangeMs >= DEBOUNCE_MS && reading != buttonStableState) {
    buttonStableState = reading;

    if (buttonStableState == LOW) {
      buttonPressedArm = true;
    } else if (buttonPressedArm) {
      buttonPressedArm = false;
      if (now - lastToggleMs >= BUTTON_COOLDOWN_MS) {
        lastToggleMs = now;
        buttonChecked = true;
        systemEnabled = !systemEnabled;
        stopAlarm();
        resetGroundCalibration();
        Serial.println(systemEnabled ? "SYSTEM ON" : "SYSTEM OFF");
        updateTFT();
      }
    }
  }
}

// ---------------- Doc cam bien ----------------
void readToF() {
  if (!sensorReady) return;
  uint32_t now = millis();
  if (now - lastSensorMs < SENSOR_PERIOD_MS) return;

  if (sensor.dataReady() && sensor.last_status == 0) {
    lastSensorMs = now;
    lastDataMs = now;

    uint16_t distanceMm = sensor.read(false);
    const bool received = sensor.last_status == 0;
    if (received) lastFrameMs = now;
    lastRangeValid = received && sensor.ranging_data.range_status == VL53L1X::RangeValid;

    if (lastRangeValid) {
      badReads = 0;
      tofDistanceCm = distanceMm / 10.0f;
    } else if (badReads < 255) {
      badReads++;
    }
  } else if (now - lastDataMs > SENSOR_TIMEOUT_MS) {
    lastDataMs = now;
    lastRangeValid = false;
    if (badReads < 255) badReads++;
  }

  if (badReads >= MAX_BAD_READS) tofDistanceCm = -1.0f;
}

void readUltrasonic() {
  uint32_t now = millis();
  if (now - lastUsMs < US_PERIOD_MS) return;
  lastUsMs = now;

  digitalWrite(US_TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(US_TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(US_TRIG_PIN, LOW);

  uint32_t duration = pulseIn(US_ECHO_PIN, HIGH, US_PULSE_TIMEOUT_US);

  if (duration > 115 && duration < US_PULSE_TIMEOUT_US) {
    usBadReads = 0;
    usDistanceCm = (duration * 0.0343f) / 2.0f;
  } else {
    if (usBadReads < 255) usBadReads++;
    if (usBadReads >= MAX_BAD_READS) usDistanceCm = -1.0f;
  }
}

// ---------------- Setup ----------------
void setup() {
  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 2000) delay(10);
  Serial.println("\n=== ESP32-S3 DISTANCE ALERT ===");

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(US_TRIG_PIN, OUTPUT);
  pinMode(US_ECHO_PIN, INPUT);
  digitalWrite(US_TRIG_PIN, LOW);

  initTFT();

  motorReady  = setupMotorPWM();
  buzzerReady = setupBuzzerPWM();
  stopAlarm();
  Serial.printf("Motor  : %s\n", motorReady ? "OK" : "FAIL");
  Serial.printf("Buzzer : %s\n", buzzerReady ? "OK" : "FAIL");

  // Tu kiem tra phan cung: rung + keu 0.4 giay
  setMotors(220);
  buzzerTone(1500);
  delay(400);
  stopAlarm();

  distanceSettings = loadDistanceSettings(); // chi dung cho BLE
  distanceSettings.nearCm      = 40;
  distanceSettings.midCm       = 60;
  distanceSettings.vibrationCm = 80;
  distanceSettings.farCm       = 100;

  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(400000);
  sensor.setTimeout(500);

  if (!sensor.init()) {
    Serial.println("LOI: khong tim thay VL53L1X!");
  } else {
    sensor.setDistanceMode(VL53L1X::Long);
    sensor.setMeasurementTimingBudget(50000);
    sensor.startContinuous(60);
    lastDataMs = millis();
    sensorReady = true;
    Serial.println("VL53L1X: OK");
  }

  beginBleTelemetry(distanceSettings);
  updateTFT();
  Serial.println("He thong dang BAT. Giu yen cam bien de lay moc.");
}

// ---------------- Loop ----------------
void loop() {
  if (bleRestartDue(millis())) {
    stopAlarm();
    ESP.restart();
  }

  handleButton();
  readToF();
  readUltrasonic();

  // Motor + buzzer CHI phu thuoc VL53L1X
  dropLevel = systemEnabled ? getDropLevel() : 0;
  if (dropLevel > 0) dropAlarm(dropLevel);
  else stopAlarm();

  uint32_t now = millis();
  if (now - lastReportMs < REPORT_PERIOD_MS) return;
  lastReportMs = now;

  updateTFT();

  uint8_t power = dropLevel > 0 ? DROP_PATTERNS[dropLevel - 1].power : 0;
  const int zones[] = {0, 1, 1, 2, 2, 3};
  bool tofFresh = sensorReady && lastFrameMs != 0 && now - lastFrameMs <= SENSOR_TIMEOUT_MS;
  bool anySensorOk = sensorReady || usDistanceCm > 0;

  const TelemetryStatus status{
      systemEnabled,
      anySensorOk,
      motorReady,
      buzzerReady,
      buttonChecked,
      tofFresh || usDistanceCm > 0,
      lastRangeValid || usDistanceCm > 0,
  };
  publishBleTelemetry(usDistanceCm, zones[dropLevel], motorReady ? power : 0, status);

  // -1.0 = khong doc duoc
  Serial.printf("System: %s | VL53L1X: %.1f cm (moc %.1f) | HY-SR04: %.1f cm | Muc: %d | PWM: %u\n",
                systemEnabled ? "ON" : "OFF", tofDistanceCm, groundCm, usDistanceCm,
                dropLevel, power);
}