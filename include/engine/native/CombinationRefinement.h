// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "original_routing/Engine.h"
#include "supercpn/weather_routing/AlternativeEngine.h"

namespace weather_routing::native::combination {
namespace wr = supercpn::weather_routing;

inline wr::RoutingResult RefineQuick(wr::RoutingRequest request,
                                    const wr::RoutingEnvironment& environment,
                                    bool optimizeTacking, bool workBound = false) {
  request.options.timeStep = std::max(request.options.minimumTimeStep,
      std::min(request.options.timeStep, wr::Duration{3600}));
  request.options.headingStepDegrees = std::min(request.options.headingStepDegrees, 10.);
  original_routing::Options options;
  options.allowCoastalEndpointLeeway = true;
  options.recoverRepeatedPrefix = true;
  options.rejectLocalCrossings = true;
  options.optimizeTacking = optimizeTacking;
  options.workBoundSearch = workBound;
  return original_routing::Engine{}.route(request, environment, options);
}

inline wr::RoutingResult RefineAlternative(const wr::RoutingRequest& request,
                                           const wr::RoutingEnvironment& environment) {
  wr::AlternativeRoutingOptions options;
  options.offshoreLaneSearch = true;
  options.timeStep = std::chrono::hours{3};
  options.headingStepDegrees = 10.;
  options.arrivalRadiusNm = 3;
  options.maximumWeatherSamples = 150000000;
  options.maximumGeneratedStates = request.limits.maximumGeneratedStates;
  return wr::AlternativeRoutingEngine{}.route(request, environment, options).route;
}
}  // namespace weather_routing::native::combination
