#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <VL53L1X.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>

#include "ble_telemetry.h"

// =====================================================
// ESP32-S3 + VL53L1X + HY-SR04 + TFT ST7789 1.54" + MOTOR + BUZZER + NUT
//
// VL53L1X : SDA 8, SCL 9, huong XUONG DAT -> MOTOR
// HY-SR04 : TRIG 15, ECHO 16 (cau phan ap 5V->3.3V) -> BUZZER
// TFT     : SCL 12, SDA 11, DC 13, RES 14, CS 10 (neu co), BLK 6
// Motor   : GPIO 4 | Buzzer thu dong: GPIO 5 | Nut: GPIO 7 <-> GND (bam: tat / bat may)
// Pin     : BAT+ -> 100k -> GPIO 1 -> 100k -> GND (pin Li-ion/LiPo 1 cell)
// =====================================================

#define SDA_PIN       8
#define SCL_PIN       9
#define MOTOR_PIN     4
#define BUZZER_PIN    5
#define BUTTON_PIN    7
#define BAT_PIN       1
#define US_TRIG_PIN   15
#define US_ECHO_PIN   16
#define TFT_CS        10
#define TFT_MOSI      11
#define TFT_SCK       12
#define TFT_DC        13
#define TFT_RST       14
#define TFT_BLK       6   // den nen: chuyen tu 3V3 sang GPIO 6
// Module KHONG co chan CS: doi TFT_CS thanh -1 va TFT_SPI_MODE thanh SPI_MODE3
#define TFT_SPI_MODE  SPI_MODE0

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

// Khong lay moc: VL53L1X do tu 20 cm tro len la rung
const float   DEPTH_ALERT_CM = 20.0f;    // khoang cach do duoc >= 20 cm: rung het muc
const float   OBSTACLE_ALERT_CM = 30.0f; // vat can tu 30 cm tro xuong: coi keu

const uint8_t MOTOR_ALERT_POWER = 255;
const uint16_t OBSTACLE_TONE_HZ = 1000;

// Pin: he so cau phan ap (100k + 100k = 2.0). Chinh neu lech so voi dong ho do
const float    BAT_DIVIDER   = 2.0f;
const uint32_t BAT_PERIOD_MS = 2000;

float    batteryVolt    = -1.0f;
int      batteryPercent = -1;     // -1 = khong doc duoc
uint32_t lastBatMs      = 0;

VL53L1X sensor;
Adafruit_ST7789 tft = Adafruit_ST7789(&SPI, TFT_CS, TFT_DC, TFT_RST); // SPI phan cung

bool sensorReady   = false;
bool motorReady    = false;
bool buzzerReady   = false;
bool tftReady      = false;
bool systemEnabled = true;  // tu bat khi cap nguon
bool depthAlert    = false;
bool obstacleAlert = false;

float tofDistanceCm = -1.0f; // VL53L1X
float usDistanceCm  = -1.0f; // HY-SR04

const float groundCm = 0.0f; // khong dung moc (giu lai de gui BLE)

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
RTC_DATA_ATTR bool buttonChecked = false; // giu lai khi ngu sau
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
  depthAlert = false;
  obstacleAlert = false;
}

void updateAlarms(bool newDepthAlert, bool newObstacleAlert) {
  if (newDepthAlert != depthAlert) {
    depthAlert = newDepthAlert;
    setMotors(depthAlert ? MOTOR_ALERT_POWER : 0);
  }
  if (newObstacleAlert != obstacleAlert) {
    obstacleAlert = newObstacleAlert;
    buzzerTone(obstacleAlert ? OBSTACLE_TONE_HZ : 0);
  }
}

// ---------------- Pin ----------------
int voltToPercent(float v) {
  // Bang gan dung cho Li-ion/LiPo 1 cell
  static const float volt[] = {3.30f, 3.60f, 3.70f, 3.75f, 3.80f, 3.87f, 3.95f, 4.05f, 4.18f};
  static const int   pct[]  = {0,     10,    20,    35,    50,    65,    75,    88,    100};
  if (v <= volt[0]) return 0;
  for (int i = 1; i < 9; i++) {
    if (v < volt[i])
      return pct[i - 1] + (int)((v - volt[i - 1]) / (volt[i] - volt[i - 1]) * (pct[i] - pct[i - 1]));
  }
  return 100;
}

void readBattery() {
  uint32_t mv = 0;
  for (int i = 0; i < 16; i++) mv += analogReadMilliVolts(BAT_PIN);
  float v = mv / 16.0f / 1000.0f * BAT_DIVIDER;

  if (v < 2.5f) { // chua noi pin
    batteryVolt = -1.0f;
    batteryPercent = -1;
    return;
  }
  // Loc muot de so khong nhay khi motor/coi keo dong
  batteryVolt = batteryVolt < 0 ? v : batteryVolt * 0.8f + v * 0.2f;
  batteryPercent = voltToPercent(batteryVolt);
}

// ---------------- TFT ----------------
void initTFT() {
  SPI.begin(TFT_SCK, -1, TFT_MOSI, -1);
  tft.init(240, 240, TFT_SPI_MODE);
  tft.setRotation(0); // bi nguoc thi doi thanh 2
  tft.fillScreen(ST77XX_BLACK);

  tft.fillRect(0, 0, 240, 36, ST77XX_BLUE);
  tft.setTextColor(ST77XX_WHITE);
  tft.setTextSize(2);
  tft.setCursor(6, 10);
  tft.print("DISTANCE RADAR");

  tft.drawFastHLine(0, 88, 240, ST77XX_WHITE);
  tft.drawFastHLine(0, 172, 240, ST77XX_WHITE);

  tft.setTextColor(ST77XX_CYAN);
  tft.setCursor(8, 96);
  tft.print("DO SAU (VL53L1X)");
  tft.setCursor(8, 180);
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
  tft.setCursor(8, y);
  // Dem khoang trang de xoa chu cu
  const int width = size == 4 ? 9 : (size == 3 ? 12 : 19);
  tft.printf("%-*s", width, text);
}

// Phan tram pin o goc phai thanh tieu de
void drawBattery() {
  static int shownPercent = -2;
  if (batteryPercent == shownPercent) return;
  shownPercent = batteryPercent;

  uint16_t color = ST77XX_WHITE;
  if (batteryPercent >= 0 && batteryPercent <= 20) color = ST77XX_YELLOW;

  tft.setTextSize(2);
  tft.setTextColor(color, ST77XX_BLUE);
  tft.setCursor(186, 10);
  if (batteryPercent < 0) tft.print(" --%");
  else tft.printf("%3d%%", batteryPercent);
}

void formatCm(char *buf, size_t len, float cm) {
  if (cm < 0) snprintf(buf, len, "---");
  else snprintf(buf, len, "%.1f cm", cm);
}

void updateTFT() {
  if (!tftReady) return;
  drawBattery();

  const char *status = "AN TOAN";
  uint16_t color = ST77XX_GREEN;

  if (!systemEnabled)      { status = "TAM DUNG";  color = 0x7BEF; }
  else if (depthAlert && obstacleAlert) { status = "CANH BAO"; color = ST77XX_RED; }
  else if (depthAlert)     { status = "HO SAU!";   color = ST77XX_RED; }
  else if (obstacleAlert)  { status = "VAT CAN!";  color = ST77XX_ORANGE; }
  else if (!sensorReady)   { status = "LOI ToF";   color = ST77XX_RED; }

  printLine(0, 48, 4, color, status);

  char buf[24];
  formatCm(buf, sizeof(buf), tofDistanceCm);
  printLine(1, 120, 3, ST77XX_WHITE, buf);

  snprintf(buf, sizeof(buf), "Rung khi >= %.0fcm", DEPTH_ALERT_CM);
  printLine(2, 150, 2, ST77XX_WHITE, buf);

  formatCm(buf, sizeof(buf), usDistanceCm);
  printLine(3, 208, 3, ST77XX_WHITE, buf);
}

// ---------------- Phat hien ho sau ----------------
bool depthWarning() {
  if (!sensorReady) return false;
  if (badReads >= MAX_BAD_READS) return true; // mat tin hieu: canh bao rung
  return tofDistanceCm >= DEPTH_ALERT_CM;
}

// ---------------- Tat may (ngu sau) ----------------
// Keo chan xuong/len va giu nguyen trang thai trong luc ngu
void holdPin(int pin, int level) {
  pinMode(pin, OUTPUT);
  digitalWrite(pin, level);
  gpio_hold_en((gpio_num_t)pin);
}

void releasePins() {
  gpio_deep_sleep_hold_dis();
  gpio_hold_dis((gpio_num_t)MOTOR_PIN);
  gpio_hold_dis((gpio_num_t)BUZZER_PIN);
  gpio_hold_dis((gpio_num_t)TFT_BLK);
  gpio_hold_dis((gpio_num_t)TFT_RST);
  rtc_gpio_deinit((gpio_num_t)BUTTON_PIN);
}

void powerOff() {
  Serial.println("SYSTEM OFF");
  stopAlarm();
  if (sensorReady) sensor.stopContinuous();
  if (tftReady) {
    tft.fillScreen(ST77XX_BLACK);
    tft.enableSleep(true);
  }

#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcDetach(MOTOR_PIN);
  ledcDetach(BUZZER_PIN);
#else
  ledcDetachPin(MOTOR_PIN);
  ledcDetachPin(BUZZER_PIN);
#endif
  holdPin(MOTOR_PIN, LOW);
  holdPin(BUZZER_PIN, LOW);
  holdPin(TFT_BLK, LOW);
  holdPin(TFT_RST, HIGH);
  gpio_deep_sleep_hold_en();

  // Thuc day khi nhan nut (GPIO 7 xuong GND)
  while (digitalRead(BUTTON_PIN) == LOW) delay(10);
  delay(DEBOUNCE_MS);
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
  rtc_gpio_pullup_en((gpio_num_t)BUTTON_PIN);
  rtc_gpio_pulldown_dis((gpio_num_t)BUTTON_PIN);
  esp_sleep_enable_ext0_wakeup((gpio_num_t)BUTTON_PIN, 0);
  Serial.flush();
  esp_deep_sleep_start(); // khi thuc day se chay lai tu setup()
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
        powerOff();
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

  releasePins(); // bo giu chan sau khi ngu day
  pinMode(TFT_BLK, OUTPUT);
  digitalWrite(TFT_BLK, LOW);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(US_TRIG_PIN, OUTPUT);
  pinMode(US_ECHO_PIN, INPUT);
  digitalWrite(US_TRIG_PIN, LOW);

  initTFT();
  digitalWrite(TFT_BLK, HIGH);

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

  distanceSettings = loadDistanceSettings();
  distanceSettings.depthCm = DEPTH_ALERT_CM; // de app BLE hien dung nguong
  distanceSettings.obstacleCm = OBSTACLE_ALERT_CM;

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
  readBattery();
  updateTFT();
  Serial.println("He thong dang BAT. ");

  // Cho nha nut vua dung de bat may, tranh bi tat lai ngay
  while (digitalRead(BUTTON_PIN) == LOW) delay(10);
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

  const bool ultrasonicValid = usDistanceCm > 0 && usBadReads == 0;
  const bool newDepthAlert = systemEnabled && depthWarning();
  const bool newObstacleAlert = systemEnabled && ultrasonicValid &&
                                usDistanceCm <= OBSTACLE_ALERT_CM;
  updateAlarms(newDepthAlert, newObstacleAlert);

  uint32_t now = millis();
  if (now - lastReportMs < REPORT_PERIOD_MS) return;
  lastReportMs = now;

  if (now - lastBatMs >= BAT_PERIOD_MS) {
    lastBatMs = now;
    readBattery();
    Serial.printf("Pin: %.2f V (%d%%)\n", batteryVolt, batteryPercent);
  }

  updateTFT();

  uint8_t power = depthAlert && motorReady ? MOTOR_ALERT_POWER : 0;
  bool tofFresh = sensorReady && lastFrameMs != 0 && now - lastFrameMs <= SENSOR_TIMEOUT_MS;

  const TelemetryStatus status{
      systemEnabled,
      sensorReady,
      motorReady,
      buzzerReady,
      buttonChecked,
      tofFresh,
      lastRangeValid && tofFresh,
      ultrasonicValid,
      tftReady,
      depthAlert,
      obstacleAlert,
  };
  publishBleTelemetry(usDistanceCm, tofDistanceCm, groundCm, distanceSettings,
                      power, batteryPercent, status);

  // -1.0 = khong doc duoc
  Serial.printf("System: %s | VL53L1X: %.1f cm | HY-SR04: %.1f cm | Rung: %s | Coi: %s\n",
                systemEnabled ? "ON" : "OFF", tofDistanceCm, usDistanceCm,
                depthAlert ? "ON" : "OFF", obstacleAlert ? "ON" : "OFF");
}
