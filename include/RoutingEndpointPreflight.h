// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cmath>
#include <numbers>
#include <optional>
#include <string>

#include "supercpn/weather_routing/CoastalEndpointPolicy.h"

namespace weather_routing {

enum class EndpointSurface { Water, Land, Drying, Unsafe, Margin, Unavailable };

struct RoutingEndpointProbe {
  EndpointSurface surface{EndpointSurface::Unavailable};
  std::string source;
  std::string detail;
};

struct RoutingEndpointAssessment {
  RoutingEndpointProbe point;
  std::optional<RoutingEndpointProbe> buffered;

  bool Blocked() const {
    return point.surface != EndpointSurface::Water ||
           (buffered && buffered->surface == EndpointSurface::Unavailable);
  }
  bool WarnAboutMargin() const {
    return !Blocked() && buffered &&
           buffered->surface != EndpointSurface::Water;
  }
  const RoutingEndpointProbe& Evidence() const {
    return buffered && buffered->surface != EndpointSurface::Water
               ? *buffered : point;
  }
};

// The point and its clearance buffer answer different questions. Never reject
// a water endpoint as land merely because the buffered query touches land.
// This is independent of routing mode and does not change coastal entry/exit
// allowances or the search/final-validation predicates.
template<class Query>
RoutingEndpointAssessment AssessRoutingEndpoint(double margin_nm, Query query) {
  RoutingEndpointAssessment result;
  if (!std::isfinite(margin_nm) || margin_nm < 0.0) {
    result.point.detail = "Invalid shore margin";
    return result;
  }
  result.point = query(0.0);
  if (result.point.surface == EndpointSurface::Water && margin_nm > 0.0)
    result.buffered = query(margin_nm);
  return result;
}

// A passage from outside the local endpoint zones must reach the outer edge
// of destination ingress at full clearance. A smaller probe margin covers
// the gaps between bearings. This is an advisory, never a route rejection.
template<class WithinMargin>
bool DestinationIngressRingBlocked(supercpn::weather_routing::GeoPoint start,
                                   supercpn::weather_routing::GeoPoint end,
                                   double margin, WithinMargin withinMargin) {
  namespace wr = supercpn::weather_routing;
  constexpr int bearings = 360;
  const auto reach = wr::coastalEndpointReachNm(margin);
  const auto probeMargin = margin - 2 * std::numbers::pi * reach / bearings;
  if (reach <= 0 || probeMargin <= 0 || wr::distanceNm(start, end) <= 2 * reach)
    return false;
  for (int bearing = 0; bearing < bearings; ++bearing) {
    const auto point = wr::destinationPoint(end, bearing, reach);
    if (!withinMargin(point, probeMargin)) return false;
  }
  return true;
}

}  // namespace weather_routing
