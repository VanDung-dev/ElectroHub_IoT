#pragma once

#include <stdint.h>

struct DistanceSettings {
  uint16_t farCm;
  uint16_t midCm;
  uint16_t vibrationCm;
  uint16_t nearCm;
};

bool validDistanceSettings(const DistanceSettings& settings);
DistanceSettings loadDistanceSettings();
bool saveDistanceSettings(const DistanceSettings& settings);
