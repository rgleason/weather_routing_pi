// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

namespace weather_routing {
constexpr std::int64_t kWeatherSliceSeconds = 900;
inline std::int64_t RoundedWeatherTime(std::int64_t seconds) {
  return ((seconds + kWeatherSliceSeconds / 2) / kWeatherSliceSeconds) *
         kWeatherSliceSeconds;
}
// Coverage endpoints are inclusive. A bucket crossing either endpoint needs
// exact requested times, so rounding cannot invent forecast availability.
inline bool ForecastBoundaryInBucket(std::int64_t centre, std::int64_t first,
                                     std::int64_t last) {
  if (first < 0 || last < first) return false;
  const auto left = centre - kWeatherSliceSeconds / 2;
  const auto right = centre + kWeatherSliceSeconds / 2;
  return (first >= left && first <= right) ||
         (last >= left && last <= right);
}
inline bool ForecastBucketChanges(unsigned before, unsigned centre,
                                  unsigned after) {
  return before != centre || centre != after;
}

// Only uniform buckets with wind at all three probes may skip a repeat
// coverage check. Do not carry a failed request or a coverage boundary
// forward into the optional offshore search.
struct ForecastBucketDecision {
  bool precise{};
  bool uniformWind{};
  bool currents{};

  bool reusable(bool useCurrents) const {
    return uniformWind && !precise && currents == useCurrents;
  }
};

inline ForecastBucketDecision ClassifyForecastBucket(
    unsigned before, unsigned centre, unsigned after, bool currents) {
  const bool precise = ForecastBucketChanges(before, centre, after);
  return {precise, !precise && (centre & 1U) != 0, currents};
}
}  // namespace weather_routing
