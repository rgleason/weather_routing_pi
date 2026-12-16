// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cmath>
#include <limits>
#include <vector>
#include "supercpn/weather_routing/Types.h"

namespace weather_routing::native {
// Capture optional display data after solving, while the calculation's GRIB
// service is still available. Never substitute sustained wind for absent gusts.
template <class Sampler>
void PopulateRouteGusts(
    std::vector<supercpn::weather_routing::RouteLeg>& legs, Sampler sample,
    const std::vector<supercpn::weather_routing::RouteLeg>* selected = nullptr) {
  for (std::size_t i = 0; i < legs.size(); ++i) {
    auto& leg = legs[i];
    // The retained winner usually duplicates the plotted route. Reuse only
    // successful samples from this capture at the exact same point and time.
    if (selected && i < selected->size()) {
      const auto& prior = (*selected)[i];
      if (prior.windGustKnots && prior.startTime == leg.startTime &&
          prior.start == leg.start) {
        leg.windGustKnots = prior.windGustKnots;
        continue;
      }
    }
    const double gust = sample(leg.start, leg.startTime);
    leg.windGustKnots = std::isfinite(gust) && gust >= 0.0
                            ? std::optional<double>{gust}
                            : std::nullopt;
  }
}

inline double RouteGustKnots(
    const supercpn::weather_routing::RouteLeg& leg) {
  return leg.windGustKnots.value_or(std::numeric_limits<double>::quiet_NaN());
}
}  // namespace weather_routing::native
