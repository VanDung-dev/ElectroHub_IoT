#pragma once

#include <stdint.h>

struct DistanceSettings {
  uint16_t depthCm;
  uint16_t obstacleCm;
};

bool validDistanceSettings(const DistanceSettings& settings);
DistanceSettings loadDistanceSettings();
bool saveDistanceSettings(const DistanceSettings& settings);
