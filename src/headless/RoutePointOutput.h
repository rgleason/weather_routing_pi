// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cmath>
#include <vector>

#include "weather_routing_engine/RoutingResult.h"

namespace weather_routing_headless {

// Configuration and plot data can use different longitude conventions.
// Emit [-180, 180) and retain stationary legs with distinct timestamps.
inline void AppendRoutePoint(
    std::vector<weather_routing_engine::RoutingResultPoint>& points,
    double latitude, double longitude, const wxDateTime& time) {
  longitude = std::remainder(longitude, 360.0);
  if (longitude == 180.0) longitude = -180.0;
  if (!points.empty()) {
    auto& last = points.back();
    if (std::abs(last.latitudeDegrees - latitude) < 1e-9 &&
        std::abs(std::remainder(last.longitudeDegrees - longitude, 360.0)) <
            1e-9) {
      if (!last.time.IsValid()) last.time = time;
      if (!time.IsValid() || last.time == time) return;
    }
  }
  points.emplace_back(latitude, longitude, time);
}

}  // namespace weather_routing_headless
