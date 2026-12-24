#include "ble_telemetry.h"

#include <math.h>
#include <atomic>
#include <Arduino.h>
#include <BLE2902.h>
#include <BLEDevice.h>
#include <BLESecurity.h>
#include <BLEServer.h>
#include <esp_bt_main.h>

namespace {
constexpr char DEVICE_NAME[] = "ESP32-S3";
constexpr char SERVICE_UUID[] = "5373be34-d9fa-4974-b0fc-70564db1a5d4";
constexpr char TELEMETRY_UUID[] = "df2e911c-a4c4-4f93-8abd-a5a0a0f1bd63";
constexpr char SETTINGS_UUID[] = "a2fcb908-f39e-434b-9607-6d778b2d53e2";
constexpr uint32_t DEFAULT_PAIRING_PIN = 482731;
constexpr uint16_t NO_DISTANCE = UINT16_MAX;
constexpr uint32_t RESTART_DELAY_MS = 1500;

BLECharacteristic* telemetryCharacteristic = nullptr;
std::atomic<bool> restartPending{false};
uint32_t restartRequestedAt = 0;
DistanceSettings reportedSettings{};

class TelemetryServerCallbacks : public BLEServerCallbacks {
  void onDisconnect(BLEServer* server) override {
    server->startAdvertising();
  }
};

class PairingCallbacks : public BLESecurityCallbacks {
  uint32_t onPassKeyRequest() override { return 0; }
  bool onConfirmPIN(uint32_t) override { return false; }
  bool onSecurityRequest() override { return true; }
  void onAuthenticationComplete(esp_ble_auth_cmpl_t) override {}

  void onPassKeyNotify(uint32_t passkey) override {
    Serial.printf("BLE pairing code: %06lu\n", static_cast<unsigned long>(passkey));
  }
};

enum SettingsResult : uint8_t {
  IDLE,
  SAVED,
  INVALID_SETTINGS,
  STORAGE_ERROR,
};

uint16_t readU16(const std::string& bytes, size_t offset) {
  return static_cast<uint8_t>(bytes[offset]) |
         (static_cast<uint16_t>(static_cast<uint8_t>(bytes[offset + 1])) << 8);
}

void writeU16(uint8_t* bytes, uint16_t value) {
  bytes[0] = static_cast<uint8_t>(value);
  bytes[1] = static_cast<uint8_t>(value >> 8);
}

uint16_t distanceMm(float cm) {
  return cm < 0 ? NO_DISTANCE : static_cast<uint16_t>(lroundf(cm * 10.0f));
}

class SettingsCallbacks : public BLECharacteristicCallbacks {
  SettingsResult result = IDLE;

  void onRead(BLECharacteristic* characteristic, esp_ble_gatts_cb_param_t*) override {
    uint8_t bytes[5] = {result};
    writeU16(bytes + 1, reportedSettings.depthCm);
    writeU16(bytes + 3, reportedSettings.obstacleCm);
    characteristic->setValue(bytes, sizeof(bytes));
  }

  void onWrite(BLECharacteristic* characteristic, esp_ble_gatts_cb_param_t*) override {
    if (restartPending.load()) return;

    const std::string bytes = characteristic->getValue();
    if (bytes.size() != 4) {
      result = INVALID_SETTINGS;
      return;
    }

    const DistanceSettings requested{readU16(bytes, 0), readU16(bytes, 2)};
    if (!validDistanceSettings(requested)) {
      result = INVALID_SETTINGS;
      return;
    }
    if (!saveDistanceSettings(requested)) {
      result = STORAGE_ERROR;
      return;
    }

    // The client reads this result before and after the device restarts.
    reportedSettings = requested;
    result = SAVED;
    restartRequestedAt = millis();
    restartPending.store(true);
  }
};

TelemetryServerCallbacks serverCallbacks;
PairingCallbacks pairingCallbacks;
SettingsCallbacks settingsCallbacks;
}  // namespace

void beginBleTelemetry(const DistanceSettings& settings) {
  BLEDevice::init(DEVICE_NAME);
  if (esp_bluedroid_get_status() != ESP_BLUEDROID_STATUS_ENABLED) {
    Serial.println("ERROR: BLE initialization failed.");
    return;
  }

  reportedSettings = settings;
  BLESecurity security;
  security.setStaticPIN(DEFAULT_PAIRING_PIN);
  security.setAuthenticationMode(ESP_LE_AUTH_REQ_SC_MITM_BOND);
  security.setRespEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
  BLEDevice::setSecurityCallbacks(&pairingCallbacks);

  BLEServer* server = BLEDevice::createServer();
  server->setCallbacks(&serverCallbacks);
  BLEService* service = server->createService(SERVICE_UUID);
  telemetryCharacteristic = service->createCharacteristic(
      TELEMETRY_UUID, BLECharacteristic::PROPERTY_NOTIFY);
  telemetryCharacteristic->addDescriptor(new BLE2902());
  BLECharacteristic* configuration = service->createCharacteristic(
      SETTINGS_UUID, BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);
  configuration->setAccessPermissions(ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE_ENC_MITM);
  configuration->setCallbacks(&settingsCallbacks);
  service->start();

  BLEAdvertisementData data;
  data.setFlags(ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT);
  data.setCompleteServices(BLEUUID(SERVICE_UUID));

  BLEAdvertisementData scanResponse;
  scanResponse.setName(DEVICE_NAME);

  BLEAdvertising* advertising = BLEDevice::getAdvertising();
  advertising->setAdvertisementData(data);
  advertising->setScanResponseData(scanResponse);
  advertising->start();
}

void publishBleTelemetry(float obstacleCm, float tofCm, float groundCm,
                         const DistanceSettings& settings, uint8_t motorPower,
                         int batteryPercent,
                         const TelemetryStatus& status) {
  if (!telemetryCharacteristic) return;

  uint8_t flags = 0x80 |
      (status.systemEnabled ? 0x01 : 0) |
      ((status.sensorReady || obstacleCm > 0) ? 0x02 : 0) |
      (status.motorReady ? 0x04 : 0) |
      (status.buzzerReady ? 0x08 : 0) |
      (status.buttonChecked ? 0x10 : 0) |
      ((status.sensorReceiving || obstacleCm > 0) ? 0x20 : 0) |
      ((status.lastRangeValid || obstacleCm > 0) ? 0x40 : 0);

  const uint8_t sensorFlags = (status.sensorReady ? 0x01 : 0) |
      (status.sensorReceiving ? 0x02 : 0) |
      (status.lastRangeValid ? 0x04 : 0) |
      (status.ultrasonicValid ? 0x08 : 0) |
      (status.tftReady ? 0x10 : 0);

  // Version 4 appends battery percentage; 255 means unavailable.
  uint8_t packet[17] = {};
  writeU16(packet, distanceMm(obstacleCm));
  packet[2] = flags;
  packet[3] = status.depthAlert || status.obstacleAlert ? 3 : 0;
  packet[4] = motorPower;
  packet[5] = 4;
  writeU16(packet + 6, distanceMm(tofCm));
  writeU16(packet + 8, distanceMm(groundCm));
  packet[10] = (status.depthAlert ? 0x01 : 0) | (status.obstacleAlert ? 0x02 : 0);
  packet[11] = sensorFlags;
  writeU16(packet + 12, settings.depthCm);
  writeU16(packet + 14, settings.obstacleCm);
  packet[16] = batteryPercent >= 0 && batteryPercent <= 100
      ? static_cast<uint8_t>(batteryPercent)
      : UINT8_MAX;
  telemetryCharacteristic->setValue(packet, sizeof(packet));
  telemetryCharacteristic->notify();
}

bool bleRestartDue(uint32_t now) {
  return restartPending.load() && now - restartRequestedAt >= RESTART_DELAY_MS;
}
