#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <VL53L1X.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>

#include "ble_telemetry.h"

// =====================================================
// ESP32-S3 + VL53L1X + HY-SR04 + TFT 1.8" ST7735 (128x160)
// + 2 MOTOR RUNG + BUZZER THU DONG + 1 NUT NHAN
//
// VL53L1X : SDA GPIO 8, SCL GPIO 9  -> CHIA XUONG DAT, do ho sau
// HY-SR04 : TRIG 15, ECHO 16 (cau phan ap 5V->3.3V) -> do vat can phia truoc
// TFT     : SCK 12, SDA 11, A0 13, RESET 14, CS 10, VCC/LED 3V3
// Motor   : 2 module chung GPIO 4
// Buzzer  : GPIO 5
// Nut nhan: GPIO 7 <-> GND (bam 1 lan MO, bam lan nua TAT)
// =====================================================

#define SDA_PIN       8
#define SCL_PIN       9
#define MOTOR_PIN     4
#define BUZZER_PIN    5
#define BUTTON_PIN    7

// HY-SR04
#define US_TRIG_PIN   15
#define US_ECHO_PIN   16

// TFT 1.8" SPI ST7735
#define TFT_CS        10
#define TFT_MOSI      11
#define TFT_SCK       12
#define TFT_DC        13
#define TFT_RST       14

DistanceSettings distanceSettings;

const uint8_t MOTOR_MIN_POWER = 140;

const uint32_t MOTOR_FREQ = 20000;
const uint8_t  PWM_BITS   = 8;

const uint8_t MOTOR_CHANNEL  = 0;
const uint8_t BUZZER_CHANNEL = 4;

const uint32_t SENSOR_PERIOD_MS    = 60;
const uint32_t US_PERIOD_MS        = 80;
const uint32_t REPORT_PERIOD_MS    = 250;
const uint32_t DEBOUNCE_MS         = 50;
const uint32_t BUTTON_COOLDOWN_MS  = 350;
const uint32_t SENSOR_TIMEOUT_MS   = 500;
const uint32_t US_PULSE_TIMEOUT_US = 12000; // ~200 cm
const uint8_t  MAX_BAD_READS       = 4;

// Muc do sau (cm) = so do - moc mat dat
const float   DEPTH_L1 = 15.0f;  // bac thang: bao nhe
const float   DEPTH_L2 = 40.0f;
const float   DEPTH_L3 = 60.0f;
const float   DEPTH_L4 = 80.0f;
const float   DEPTH_L5 = 100.0f; // ho sau: bao lien tuc
const uint8_t CAL_SAMPLES = 15;  // so mau lay moc mat dat
const int     DROP_BASE   = 10;  // ma canh bao do sau: 11..15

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

bool sensorReady = false;
bool motorReady  = false;
bool buzzerReady = false;
bool tftReady    = false;

bool systemEnabled = false;
int  dropLevel     = 0; // 0 = khong bao do sau, 1..5

float tofDistanceCm = -1.0f; // Do sau (VL53L1X)
float usDistanceCm  = -1.0f; // Vat can (HY-SR04)
float distanceCm    = -1.0f; // Khoang cach vat can phia truoc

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
uint32_t lastBeepMs         = 0;
uint32_t beepStartedMs      = 0;
uint32_t lastButtonChangeMs = 0;
uint32_t lastToggleMs       = 0;

bool beepOn            = false;
bool buttonLastReading = HIGH;
bool buttonStableState = HIGH;
bool buttonPressedArm  = false;
bool buttonChecked     = false;
bool lastRangeValid    = false;

int currentZone = -99;

bool  prevDispEnabled = true;
int   prevDispZone    = -99;
float prevDispDist    = -999.0f;
float prevDispTof     = -999.0f;
float prevDispUs      = -999.0f;

// -----------------------------------------------------
// PWM: Arduino ESP32 Core 2.x / 3.x
// -----------------------------------------------------
bool setupMotorPWM(uint8_t pin, uint8_t channel) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  (void)channel;
  return ledcAttach(pin, MOTOR_FREQ, PWM_BITS);
#else
  if (ledcSetup(channel, MOTOR_FREQ, PWM_BITS) <= 0) return false;
  ledcAttachPin(pin, channel);
  return true;
#endif
}

void writeMotorPWM(uint8_t pin, uint8_t channel, uint8_t duty) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  (void)channel;
  ledcWrite(pin, duty);
#else
  (void)pin;
  ledcWrite(channel, duty);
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

void buzzerOff() {
  buzzerTone(0);
}

void setMotors(uint8_t power) {
  if (motorReady) writeMotorPWM(MOTOR_PIN, MOTOR_CHANNEL, power);
}

void stopAlarm() {
  setMotors(0);
  buzzerOff();
  beepOn = false;
}

// -----------------------------------------------------
// TFT
// -----------------------------------------------------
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
  tft.drawFastHLine(0, 108, 128, ST77XX_WHITE);

  tft.setTextColor(ST77XX_CYAN);
  tft.setCursor(6, 117);
  tft.print("DO SAU :");
  tft.setCursor(6, 136);
  tft.print("VAT CAN:");

  tftReady = true;
}

uint16_t getZoneColor(int zone, bool enabled) {
  if (!enabled) return 0x7BEF;
  switch (zone) {
    case 15:
    case 14:
    case 3:  return ST77XX_RED;
    case 13:
    case 2:  return ST77XX_ORANGE;
    case 12:
    case 11:
    case 1:  return ST77XX_YELLOW;
    case 0:  return ST77XX_GREEN;
    default: return ST77XX_WHITE;
  }
}

void updateTFT(int zone) {
  if (!tftReady) return;
  if (systemEnabled && dropLevel > 0) zone = DROP_BASE + dropLevel;

  if (systemEnabled != prevDispEnabled || zone != prevDispZone) {
    tft.fillRect(0, 24, 128, 24, ST77XX_BLACK);
    tft.setTextSize(2);
    tft.setCursor(6, 28);
    tft.setTextColor(getZoneColor(zone, systemEnabled));

    if (!systemEnabled)         tft.print("TAM DUNG");
    else if (zone == 15)              tft.print("HO SAU!");
    else if (zone == 3 || zone == 14) tft.print("NGUY HIEM");
    else if (zone == 2 || zone == 13) tft.print("CANH BAO");
    else if (zone == 1 || zone == 11 || zone == 12) tft.print("CHU Y");
    else if (zone == 0)               tft.print("AN TOAN");
    else                        tft.print("DANG DO");

    prevDispEnabled = systemEnabled;
    prevDispZone = zone;
    prevDispDist = -999.0f; // ve lai so theo mau moi
  }

  if (fabsf(distanceCm - prevDispDist) >= 0.5f || (distanceCm < 0 && prevDispDist >= 0)) {
    tft.fillRect(0, 54, 128, 50, ST77XX_BLACK);
    tft.setTextColor(getZoneColor(zone, systemEnabled));
    tft.setTextSize(3);

    if (distanceCm < 0) {
      tft.setCursor(26, 68);
      tft.print("---");
    } else {
      tft.setCursor(8, 65);
      if (distanceCm >= 100.0f) tft.printf("%.0f", distanceCm);
      else tft.printf("%.1f", distanceCm);
      tft.setTextSize(2);
      tft.setCursor(96, 73);
      tft.print("cm");
    }
    prevDispDist = distanceCm;
  }

  if (fabsf(tofDistanceCm - prevDispTof) >= 0.5f || (tofDistanceCm < 0 && prevDispTof >= 0)) {
    tft.fillRect(66, 115, 62, 14, ST77XX_BLACK);
    tft.setTextSize(1);
    tft.setTextColor(ST77XX_WHITE);
    tft.setCursor(66, 117);
    if (tofDistanceCm < 0) tft.print("---");
    else tft.printf("%.1f cm", tofDistanceCm);
    prevDispTof = tofDistanceCm;
  }

  if (fabsf(usDistanceCm - prevDispUs) >= 0.5f || (usDistanceCm < 0 && prevDispUs >= 0)) {
    tft.fillRect(66, 134, 62, 14, ST77XX_BLACK);
    tft.setTextSize(1);
    tft.setTextColor(ST77XX_WHITE);
    tft.setCursor(66, 136);
    if (usDistanceCm < 0) tft.print("---");
    else tft.printf("%.1f cm", usDistanceCm);
    prevDispUs = usDistanceCm;
  }
}

// -----------------------------------------------------
// Vung canh bao vat can: 0 xa, 1 nhe, 2 gan, 3 rat gan
// -----------------------------------------------------
int getZone(float cm) {
  if (cm < 0) return -1;
  if (cm >= distanceSettings.farCm) return 0;
  if (cm <= distanceSettings.nearCm) return 3;
  if (cm >= distanceSettings.midCm) return 1;
  return 2;
}

// -----------------------------------------------------
// Phat hien ho sau
// -----------------------------------------------------
void resetGroundCalibration() {
  groundCm = -1.0f;
  calSum = 0;
  calCount = 0;
  lastCalFrameMs = lastFrameMs; // bo mau cu truoc khi bam nut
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
        Serial.printf("Ground: %.1f cm\n", groundCm);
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

void dropAlarm(int level) { // motor va buzzer cung nhip
  const DropPattern &p = DROP_PATTERNS[level - 1];

  if (currentZone != DROP_BASE + level) {
    stopAlarm(); // doi muc: tat am cu truoc
    currentZone = DROP_BASE + level;
  }

  bool on = millis() % p.periodMs < p.onMs;
  setMotors(on ? p.power : 0);

  if (on && !beepOn) {
    buzzerTone(p.toneHz);
    beepOn = true;
  } else if (!on && beepOn) {
    buzzerOff();
    beepOn = false;
  }
}

// -----------------------------------------------------
// Nut nhan
// -----------------------------------------------------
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
        currentZone = -99;
        stopAlarm();
        resetGroundCalibration();

        Serial.println(systemEnabled ? "SYSTEM ON" : "SYSTEM OFF");
        updateTFT(getZone(distanceCm));
      }
    }
  }
}

// -----------------------------------------------------
// Canh bao vat can
// -----------------------------------------------------
uint8_t getMotorPower(float cm) {
  if (cm < 0 || cm > distanceSettings.vibrationCm) return 0;
  if (cm <= distanceSettings.nearCm) return 255;

  float r = (distanceSettings.vibrationCm - cm) /
            (distanceSettings.vibrationCm - distanceSettings.nearCm);
  r = constrain(r, 0.0f, 1.0f);
  return (uint8_t)(MOTOR_MIN_POWER + r * (255 - MOTOR_MIN_POWER));
}

void updateAlarm(float cm) {
  uint32_t now = millis();
  int zone = getZone(cm);

  if (!systemEnabled || zone <= 0) {
    stopAlarm();
    currentZone = zone;
    return;
  }

  uint32_t beepInterval = 900;
  uint32_t beepDuration = 100;
  uint32_t beepFrequency = 1800;

  if (zone == 2) {
    float ratio = (distanceSettings.midCm - cm) /
                  (distanceSettings.midCm - distanceSettings.nearCm);
    ratio = constrain(ratio, 0.0f, 1.0f);

    beepInterval = (uint32_t)(600.0f - ratio * 450.0f);
    beepDuration = 80;
    beepFrequency = (uint32_t)(1800.0f + ratio * 700.0f);
  } else if (zone == 3) {
    setMotors(255);
    if (zone != currentZone) buzzerTone(2500);
    beepOn = true;
    currentZone = zone;
    return;
  }

  setMotors(getMotorPower(cm));

  if (zone != currentZone) {
    buzzerOff();
    beepOn = false;
    lastBeepMs = now - beepInterval;
    currentZone = zone;
  }

  if (beepOn) {
    if (now - beepStartedMs >= beepDuration) {
      buzzerOff();
      beepOn = false;
    }
  } else if (now - lastBeepMs >= beepInterval) {
    buzzerTone(beepFrequency);
    beepOn = true;
    beepStartedMs = now;
    lastBeepMs = now;
  }
}

// -----------------------------------------------------
// Doc cam bien
// -----------------------------------------------------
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
    if (!lastRangeValid) {
      if (badReads < 255) badReads++;
    } else {
      badReads = 0;
      tofDistanceCm = distanceMm / 10.0f;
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

void readDistance() {
  readToF();
  readUltrasonic();
  distanceCm = usDistanceCm; // vat can phia truoc chi dung HY-SR04
}

// -----------------------------------------------------
// Setup
// -----------------------------------------------------
void setup() {
  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 2000) delay(10);

  Serial.println();
  Serial.println("=== ESP32-S3 DISTANCE ALERT ===");

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(US_TRIG_PIN, OUTPUT);
  pinMode(US_ECHO_PIN, INPUT);
  digitalWrite(US_TRIG_PIN, LOW);

  initTFT();

  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(400000);

  motorReady  = setupMotorPWM(MOTOR_PIN, MOTOR_CHANNEL);
  buzzerReady = setupBuzzerPWM();
  stopAlarm();

  distanceSettings = loadDistanceSettings();
  // Muc canh bao vat can (cm), ghi de gia tri da luu
  distanceSettings.nearCm      = 40;
  distanceSettings.midCm       = 60;
  distanceSettings.vibrationCm = 80;
  distanceSettings.farCm       = 100;

  Serial.printf("Motor  : %s\n", motorReady ? "OK" : "FAIL");
  Serial.printf("Buzzer : %s\n", buzzerReady ? "OK" : "FAIL");

  sensor.setTimeout(500);

  if (!sensor.init()) {
    Serial.println("ERROR: VL53L1X not detected! No depth detection.");
    sensorReady = false;
  } else {
    sensor.setDistanceMode(VL53L1X::Long);
    sensor.setMeasurementTimingBudget(50000);
    sensor.startContinuous(60);

    lastDataMs = millis();
    sensorReady = true;
    Serial.println("VL53L1X: OK");
  }

  Serial.println("System initially OFF. Press button to start.");
  beginBleTelemetry(distanceSettings);
  updateTFT(-1);
}

// -----------------------------------------------------
// Loop
// -----------------------------------------------------
void loop() {
  if (bleRestartDue(millis())) {
    stopAlarm();
    ESP.restart();
  }

  handleButton();
  readDistance();

  int level = systemEnabled ? getDropLevel() : 0;
  // Bao do sau khi muc cua no >= muc vat can, neu khong thi bao vat can
  dropLevel = (level >= getZone(distanceCm)) ? level : 0;

  if (dropLevel > 0) {
    dropAlarm(dropLevel);
  } else if (systemEnabled && distanceCm >= 0) {
    updateAlarm(distanceCm);
  } else {
    stopAlarm();
    currentZone = -99;
  }

  uint32_t now = millis();
  if (now - lastReportMs < REPORT_PERIOD_MS) return;
  lastReportMs = now;

  int zone = getZone(distanceCm);
  uint8_t power = 0;
  if (dropLevel > 0) power = DROP_PATTERNS[dropLevel - 1].power;
  else if (systemEnabled) power = getMotorPower(distanceCm);

  updateTFT(zone);

  bool anySensorOk = sensorReady || (usDistanceCm > 0);

  const TelemetryStatus status{
      systemEnabled,
      anySensorOk,
      motorReady,
      buzzerReady,
      buttonChecked,
      anySensorOk && ((sensorReady && lastFrameMs != 0 && now - lastFrameMs <= SENSOR_TIMEOUT_MS) || usDistanceCm > 0),
      lastRangeValid || (usDistanceCm > 0),
  };
  publishBleTelemetry(distanceCm, zone, motorReady ? power : 0, status);

  Serial.printf("System: %s | Depth: %.1f (ground %.1f) | Obstacle: %.1f | Drop level: %d | PWM: %u\n",
                systemEnabled ? "ON" : "OFF", tofDistanceCm, groundCm, usDistanceCm,
                dropLevel, power);
}