// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "supercpn/weather_routing/Engine.h"

#include <functional>

namespace wayfinder {
namespace wr = supercpn::weather_routing;

struct Result {
  wr::RoutingResult route;
  std::optional<double> firstArrivalSeconds;
  std::optional<wr::Duration> firstPassage;
  unsigned layers{};
  unsigned checkedArrivals{};
  std::uint64_t rejectedLoops{};
  std::vector<wr::GeoPoint> closestTrack;
};

Result route(const wr::RoutingRequest&, const wr::RoutingEnvironment&);
Result route(const wr::RoutingRequest&, const wr::RoutingEnvironment&,
             const wr::LandAndBoundaryProvider* shorelineHints);
Result route(const wr::RoutingRequest&, const wr::RoutingEnvironment&,
             const wr::LandAndBoundaryProvider* shorelineHints,
             bool allowClimatologyRetry);
Result routeWithChannelRecovery(const wr::RoutingRequest&, const wr::RoutingEnvironment&,
    const wr::LandAndBoundaryProvider* shorelineHints,
    const std::function<bool(wr::GeoPoint)>& strictCourse,
    const std::function<bool()>* retryAllowed = nullptr);
}  // namespace wayfinder
