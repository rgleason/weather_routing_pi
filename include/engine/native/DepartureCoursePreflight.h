// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "supercpn/weather_routing/Engine.h"

namespace weather_routing::native {

// Straight shoreline probes are an advisory. A curved exit or a shorter
// sailing leg may still satisfy the course limit.
template <typename CourseAllowed>
bool DepartureCourseMayBlockExit(
    const supercpn::weather_routing::RoutingRequest& request,
    const supercpn::weather_routing::LandAndBoundaryProvider& shoreline,
    CourseAllowed&& courseAllowed) {
  namespace wr = supercpn::weather_routing;
  constexpr double probeDistanceNm = 20.0;
  if (wr::distanceNm(request.start, request.destination) <= probeDistanceNm)
    return false;
  const double direct = wr::initialBearingDegrees(request.start, request.destination);
  if (!shoreline.segmentForbidden(
          request.start, wr::destinationPoint(request.start, direct, probeDistanceNm), 0.0))
    return false;

  bool clearOutsideLimit = false;
  for (int offset = 0; offset < 360; offset += 5) {
    if (request.cancellation.cancelled()) return false;
    const auto point = wr::destinationPoint(request.start, direct + offset, probeDistanceNm);
    if (shoreline.segmentForbidden(request.start, point,
                                   request.constraints.landSafetyMarginNm))
      continue;
    if (courseAllowed(point)) return false;
    clearOutsideLimit = true;
  }
  return clearOutsideLimit;
}

}  // namespace weather_routing::native
