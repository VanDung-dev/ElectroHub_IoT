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
// ESP32-S3 + VL53L1X + 3x HY-SR04 + TFT ST7789 1.54" + MOTOR + BUZZER + NUT
//
// VL53L1X : SDA 8, SCL 9, huong XUONG DAT -> MOTOR
// SR04 truoc: TRIG 15, ECHO 16 -> BUZZER
// SR04 trai : TRIG 20, ECHO 21 -> BUZZER
// SR04 phai : TRIG 47, ECHO 48 -> BUZZER
// CA 3 chan ECHO deu phai qua cau phan ap 5V->3.3V
// TFT     : SCL 12, SDA 11, DC 13, RES 14, CS 10 (neu co), BLK 6
// Motor   : GPIO 4 | Buzzer thu dong truoc: GPIO 5, trai: GPIO 41, phai: GPIO 42 | Nut: GPIO 7 <-> GND (bam: tat / bat may)
// Pin     : BAT+ -> 100k -> GPIO 1 -> 100k -> GND (pin Li-ion/LiPo 1 cell)
// =====================================================

#define SDA_PIN       8
#define SCL_PIN       9
#define MOTOR_PIN     4
#define BUZZER_PIN    5   // loa TRUOC
#define BUZZER_L_PIN  41  // loa TRAI
#define BUZZER_R_PIN  42  // loa PHAI
#define BUTTON_PIN    7
#define BAT_PIN       1
#define US_TRIG_PIN   15
#define US_ECHO_PIN   16
#define US_L_TRIG_PIN 20
#define US_L_ECHO_PIN 21
#define US_R_TRIG_PIN 47
#define US_R_ECHO_PIN 48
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

const uint32_t SENSOR_PERIOD_MS    = 60;
const uint32_t US_PERIOD_MS        = 50;    // moi lan chi do 1 cam bien (tranh nhieu cheo)
const uint32_t REPORT_PERIOD_MS    = 250;
const uint32_t DEBOUNCE_MS         = 50;
const uint32_t BUTTON_COOLDOWN_MS  = 350;
const uint32_t SENSOR_TIMEOUT_MS   = 500;
const uint32_t US_PULSE_TIMEOUT_US = 12000; // ~200 cm
const uint8_t  MAX_BAD_READS       = 4;

const uint8_t MOTOR_ALERT_POWER = 255;

// ---------------- Loa: 0 = truoc, 1 = trai, 2 = phai (cung thu tu cam bien) ----------------
const uint16_t BEEP_HZ = 1000;
const uint8_t  BUZZER_PINS[3]     = {BUZZER_PIN, BUZZER_L_PIN, BUZZER_R_PIN};
const uint8_t  BUZZER_CHANNELS[3] = {4, 6, 2}; // chi dung cho core 2.x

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
float usDistanceCm  = -1.0f; // HY-SR04 truoc

// Thu tu: 0 = truoc, 1 = trai, 2 = phai
const uint8_t US_COUNT = 3;
const uint8_t US_TRIG[US_COUNT] = {US_TRIG_PIN, US_L_TRIG_PIN, US_R_TRIG_PIN};
const uint8_t US_ECHO[US_COUNT] = {US_ECHO_PIN, US_L_ECHO_PIN, US_R_ECHO_PIN};
float   sideCm[US_COUNT]  = {-1.0f, -1.0f, -1.0f};
uint8_t sideBad[US_COUNT] = {0, 0, 0};
uint8_t obstacleMask = 0; // huong nao dang co vat can

const float groundCm = 0.0f; // khong dung moc (giu lai de gui BLE)

uint8_t badReads   = 0;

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
  for (int i = 0; i < 3; i++) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
    if (!ledcAttach(BUZZER_PINS[i], BEEP_HZ, 8)) return false;
#else
    if (ledcSetup(BUZZER_CHANNELS[i], BEEP_HZ, 8) <= 0) return false;
    ledcAttachPin(BUZZER_PINS[i], BUZZER_CHANNELS[i]);
#endif
  }
  return true;
}

void setMotors(uint8_t power) {
  if (!motorReady) return;
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(MOTOR_PIN, power);
#else
  ledcWrite(MOTOR_CHANNEL, power);
#endif
}

// Bat/tat rieng 1 loa
void setSpeaker(uint8_t i, bool on) {
  if (!buzzerReady) return;
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(BUZZER_PINS[i], on ? 128 : 0);
#else
  ledcWrite(BUZZER_CHANNELS[i], on ? 128 : 0);
#endif
}

void stopAlarm() {
  setMotors(0);
  for (int i = 0; i < 3; i++) setSpeaker(i, false);
  depthAlert = false;
  obstacleAlert = false;
  obstacleMask = 0;
}

void updateDepthAlarm(bool newDepthAlert) {
  if (newDepthAlert == depthAlert) return;
  depthAlert = newDepthAlert;
  setMotors(depthAlert ? MOTOR_ALERT_POWER : 0);
}

// ---------------- Nhip bip 2 loa hong (chinh tai day) ----------------
const uint16_t SIDE_BEEP_MS   = 80;   // do dai 1 tieng "tit"
const uint16_t SIDE_NEAR_MS   = 350;  // chu ky khi rat gan (keu don)
const uint16_t SIDE_FAR_MS    = 900;  // chu ky khi vua vao nguong (keu thua)
const float    SIDE_NEAR_CM   = 8.0f;

// Cang gan thi chu ky cang ngan
uint32_t sidePeriod(float cm) {
  const float range = distanceSettings.obstacleCm - SIDE_NEAR_CM;
  if (range <= 0) return SIDE_NEAR_MS;
  const float k = constrain((cm - SIDE_NEAR_CM) / range, 0.0f, 1.0f);
  return SIDE_NEAR_MS + (uint32_t)(k * (SIDE_FAR_MS - SIDE_NEAR_MS));
}

// Loa truoc: keu lien tuc. Trai: "tit". Phai: "tit-tit". Moi loa xu ly rieng
void updateBuzzers(uint8_t mask) {
  static uint32_t start[3]   = {0, 0, 0};
  const uint32_t now = millis();

  for (int i = 0; i < 3; i++) {
    const bool alert = mask & (1 << i);
    bool on = alert;

    if (alert && i > 0) {
      // Vua phat hien thi keu ngay, sau do lap theo khoang cach
      if (!(obstacleMask & (1 << i)) || now - start[i] >= sidePeriod(sideCm[i])) start[i] = now;
      const uint32_t t = now - start[i];
      on = t < SIDE_BEEP_MS;
      if (i == 2) on = on || (t >= 2 * SIDE_BEEP_MS && t < 3 * SIDE_BEEP_MS); // tieng thu 2
    }

    setSpeaker(i, on);
  }
  obstacleMask = mask;
  obstacleAlert = mask != 0;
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
  tft.print("TRAI  TRUOC  PHAI");

  tftReady = true;
}

// Chi ve lai khi noi dung thay doi (tranh nhay man, tranh cham loop)
void printLine(uint8_t id, int y, uint8_t size, uint16_t color, const char *text) {
  static char shown[3][24];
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

// 3 cot khoang cach: trai | truoc | phai (cm)
void drawObstacles() {
  static char shown[US_COUNT][8];
  static const uint8_t  order[US_COUNT] = {1, 0, 2};
  static const int      x[US_COUNT]     = {8, 88, 168};

  for (int col = 0; col < US_COUNT; col++) {
    const uint8_t i = order[col];
    const bool alert = obstacleMask & (1 << i);
    char value[5], key[8];
    if (sideCm[i] < 0) snprintf(value, sizeof(value), "---");
    else snprintf(value, sizeof(value), "%.0f", sideCm[i]);
    snprintf(key, sizeof(key), "%d%s", alert, value);
    if (strcmp(shown[col], key) == 0) continue;
    strcpy(shown[col], key);

    tft.setTextSize(3);
    tft.setTextColor(alert ? ST77XX_ORANGE : ST77XX_WHITE, ST77XX_BLACK);
    tft.setCursor(x[col], 208);
    tft.printf("%-3s", value);
  }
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

  snprintf(buf, sizeof(buf), "Rung khi >= %ucm", static_cast<unsigned>(distanceSettings.depthCm));
  printLine(2, 150, 2, ST77XX_WHITE, buf);

  drawObstacles();
}

// ---------------- Phat hien ho sau ----------------
bool depthWarning() {
  if (!sensorReady) return false;
  if (badReads >= MAX_BAD_READS) return true; // mat tin hieu: canh bao rung
  if (!lastRangeValid) return depthAlert; // keep an active warning through invalid samples
  if (depthAlert) return tofDistanceCm >= distanceSettings.depthCm;
  return tofDistanceCm >= distanceSettings.depthCm;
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
  gpio_hold_dis((gpio_num_t)BUZZER_L_PIN);
  gpio_hold_dis((gpio_num_t)BUZZER_R_PIN);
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
  ledcDetach(BUZZER_L_PIN);
  ledcDetach(BUZZER_R_PIN);
#else
  ledcDetachPin(MOTOR_PIN);
  ledcDetachPin(BUZZER_PIN);
  ledcDetachPin(BUZZER_L_PIN);
  ledcDetachPin(BUZZER_R_PIN);
#endif
  holdPin(MOTOR_PIN, LOW);
  holdPin(BUZZER_PIN, LOW);
  holdPin(BUZZER_L_PIN, LOW);
  holdPin(BUZZER_R_PIN, LOW);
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
  static uint8_t i = 0; // cam bien den luot
  uint32_t now = millis();
  if (now - lastUsMs < US_PERIOD_MS) return;
  lastUsMs = now;

  digitalWrite(US_TRIG[i], LOW);
  delayMicroseconds(2);
  digitalWrite(US_TRIG[i], HIGH);
  delayMicroseconds(10);
  digitalWrite(US_TRIG[i], LOW);

  uint32_t duration = pulseIn(US_ECHO[i], HIGH, US_PULSE_TIMEOUT_US);

  if (duration > 115 && duration < US_PULSE_TIMEOUT_US) {
    sideBad[i] = 0;
    sideCm[i] = (duration * 0.0343f) / 2.0f;
  } else {
    if (sideBad[i] < 255) sideBad[i]++;
    if (sideBad[i] >= MAX_BAD_READS) sideCm[i] = -1.0f;
  }

  if (i == 0) usDistanceCm = sideCm[0]; // cam bien truoc, dung cho BLE
  i = (i + 1) % US_COUNT;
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
  for (int i = 0; i < US_COUNT; i++) {
    pinMode(US_TRIG[i], OUTPUT);
    pinMode(US_ECHO[i], INPUT);
    digitalWrite(US_TRIG[i], LOW);
  }

  initTFT();
  digitalWrite(TFT_BLK, HIGH);

  motorReady  = setupMotorPWM();
  buzzerReady = setupBuzzerPWM();
  stopAlarm();
  Serial.printf("Motor  : %s\n", motorReady ? "OK" : "FAIL");
  Serial.printf("Buzzer : %s\n", buzzerReady ? "OK" : "FAIL");

  // Tu kiem tra phan cung: rung + keu 0.4 giay
  setMotors(220);
  for (int i = 0; i < 3; i++) setSpeaker(i, true);
  delay(400);
  stopAlarm();

  distanceSettings = loadDistanceSettings();
  // Nguong co dinh (ghi de gia tri luu tu app BLE). Xoa 2 dong nay neu muon chinh bang app
  distanceSettings.obstacleCm = 20; // truoc, trai, phai: <= 20 cm thi keu
  distanceSettings.depthCm    = 20; // VL53L1X do duoc >= 20 cm thi rung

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

  uint8_t mask = 0;
  for (int i = 0; i < US_COUNT; i++) {
    // bit 0 = truoc, bit 1 = trai, bit 2 = phai. Mat 1-3 lan doc thi giu trang thai cu
    if (systemEnabled && sideCm[i] > 0 && sideCm[i] <= distanceSettings.obstacleCm)
      mask |= 1 << i;
  }
  const bool ultrasonicValid = usDistanceCm > 0 && sideBad[0] == 0;
  updateDepthAlarm(systemEnabled && depthWarning());
  updateBuzzers(mask);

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
  Serial.printf("System: %s | VL53L1X: %.1f | Truoc: %.1f | Trai: %.1f | Phai: %.1f cm | Rung: %s | Coi: %s\n",
                systemEnabled ? "ON" : "OFF", tofDistanceCm, sideCm[0], sideCm[1], sideCm[2],
                depthAlert ? "ON" : "OFF", obstacleAlert ? "ON" : "OFF");
}