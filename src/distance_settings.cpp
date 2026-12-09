#include "distance_settings.h"

#include <Preferences.h>

namespace {
constexpr char NVS_NAMESPACE[] = "cane";
constexpr char NVS_KEY[] = "distances_v1";
constexpr DistanceSettings DEFAULT_SETTINGS{200, 150, 100, 50};

static_assert(sizeof(DistanceSettings) == 8, "Unexpected settings record size");
}  // namespace

bool validDistanceSettings(const DistanceSettings& value) {
  return value.nearCm >= 4 && value.nearCm < value.vibrationCm &&
         value.vibrationCm < value.midCm && value.midCm < value.farCm &&
         value.farCm <= 400;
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
