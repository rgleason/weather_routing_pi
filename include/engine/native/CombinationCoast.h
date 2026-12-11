// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>

#include "supercpn/weather_routing/Engine.h"

namespace weather_routing::native::combination {
namespace wr = supercpn::weather_routing;

inline bool ObstructedCoast(const wr::RoutingRequest& request,
                            const wr::LandAndBoundaryProvider* land) {
  if (!land) return false;
  const auto margin = request.constraints.landSafetyMarginNm;
  const auto local = std::max(12., 2. * margin);
  return (land->distanceToForbiddenNm(request.start) <= local ||
          land->distanceToForbiddenNm(request.destination) <= local) &&
         land->segmentForbidden(request.start, request.destination, margin);
}
}  // namespace weather_routing::native::combination
