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
};

void beginBleTelemetry(const DistanceSettings& settings);
void publishBleTelemetry(float distanceCm, int8_t zone, uint8_t motorPower,
                         const TelemetryStatus& status);
bool bleRestartDue(uint32_t now);
