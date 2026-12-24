#pragma once

#include <stdint.h>

#include "distance_settings.h"

struct TelemetryStatus {
  bool systemEnabled;
  bool sensorReady;
  bool motorReady;
  bool buzzerReady;
  bool buttonChecked;
  bool sensorReceiving;
  bool lastRangeValid;
  bool ultrasonicValid;
  bool tftReady;
  bool depthAlert;
  bool obstacleAlert;
};

void beginBleTelemetry(const DistanceSettings& settings);
void publishBleTelemetry(float obstacleCm, float tofCm, float groundCm,
                         const DistanceSettings& settings, uint8_t motorPower,
                         int batteryPercent,
                         const TelemetryStatus& status);
bool bleRestartDue(uint32_t now);
