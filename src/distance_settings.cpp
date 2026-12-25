#include "distance_settings.h"

#include <Preferences.h>

namespace {
constexpr char NVS_NAMESPACE[] = "cane";
constexpr char NVS_KEY[] = "alerts_v3";
constexpr DistanceSettings DEFAULT_SETTINGS{20, 50};

static_assert(sizeof(DistanceSettings) == 4, "Unexpected settings record size");
}  // namespace

bool validDistanceSettings(const DistanceSettings& value) {
  return value.depthCm >= 4 && value.depthCm <= 400 &&
         value.obstacleCm >= 4 && value.obstacleCm <= 200;
}

DistanceSettings loadDistanceSettings() {
  Preferences storage;
  DistanceSettings value{};
  if (storage.begin(NVS_NAMESPACE, true) &&
      storage.getBytes(NVS_KEY, &value, sizeof(value)) == sizeof(value) &&
      validDistanceSettings(value)) {
    return value;
  }
  return DEFAULT_SETTINGS;
}

bool saveDistanceSettings(const DistanceSettings& value) {
  Preferences storage;
  return validDistanceSettings(value) && storage.begin(NVS_NAMESPACE, false) &&
         storage.putBytes(NVS_KEY, &value, sizeof(value)) == sizeof(value);
}
