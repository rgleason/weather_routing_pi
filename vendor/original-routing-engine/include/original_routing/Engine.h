// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <chrono>
#include <functional>
#include "supercpn/weather_routing/Engine.h"

namespace original_routing {
namespace wr = supercpn::weather_routing;

struct Options {
  std::chrono::milliseconds maximumRuntime{std::chrono::minutes{15}};
  std::uint64_t maximumGeometryOperations{200000000};
  std::uint64_t maximumWeatherQueries{20000000};
  unsigned maximumValidatedCandidates{64};
  // Search remains the catalogue contour algorithm. Only candidate routes
  // pay for five-minute chronological integration and independent replay.
  wr::Duration replaySlice{std::chrono::minutes{5}};
  // Optional, bounded diagnostic display data; never accepted sailing legs.
  bool captureVisualization{false};
  // The host may admit a waterborne departure or destination inside the
  // configured shore buffer. Access is confined to the shared endpoint reach;
  // search and independent replay still check hazards and full clearance
  // outside those areas. This does not enable Professional interim bridges.
  bool allowCoastalEndpointLeeway{false};
  // Professional may repair a short Quick contour gap with a bounded
  // Professional subroute. Every joined prefix and completed route is replayed
  // under the original request before it can be accepted.
  bool allowProfessionalInterimBridge{false};
  bool optimizeTacking{false};
  bool recoverRepeatedPrefix{false};
  bool retryDiverseDeparture{false};
  bool reanchorContours{false};
  bool rejectLocalCrossings{false};
  std::function<double(wr::GeoPoint)> departureRemaining;
  std::function<double(wr::GeoPoint)> arrivalRemaining;
  std::function<double(wr::GeoPoint, wr::TimePoint)> forecastAdjustment;
  // Keep the existing proposal, geometry, weather and memory bounds.
  bool workBoundSearch{false};
  // Optional lab observer for the separate chronological search phases.
  std::function<void(const char*, const wr::RoutingResult&, double)> phaseObserver;
  // Zero retains the original per-bridge generated-state allowance only.
  std::uint64_t prefixBridgeOperations{};
  // Optional comparison on the first front with a validated finish.
  bool compareFinalApproaches{false};
  // Only the optional second search changes the surviving contour branches.
  bool avoidEarlierTrack{false};
  // A replacement must also pass the host's final plotted-leg checks.
  std::function<bool(wr::RoutingResult&)> acceptTrackAlternative;
};

// Stateless, reentrant engine. Providers belong to the request; sharing one
// provider across concurrent calls requires that provider's const methods to
// support concurrent reads. No host API, wxWidgets, global binding or TLS.
class Engine {
public:
  wr::RoutingResult route(const wr::RoutingRequest& request,
                          const wr::RoutingEnvironment& environment,
                          const Options& options = {}) const;
  wr::RoutingResult refineDeparture(const wr::RoutingRequest& request,
                                    const wr::RoutingEnvironment& environment,
                                    const Options& options,
                                    wr::RoutingResult incumbent) const;
};
}  // namespace original_routing
