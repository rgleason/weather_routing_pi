// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ConnectedWaterGuide.h"
#include "engine/corridor/Engine.h"
#include "engine/meridian/HierarchicalGuide.h"
#include "engine/native/RoutingEngineSequence.h"
#include "quick2_routing/Engine.h"

namespace corridor_routing {

inline bool BlockedCoastalDeparture(const wr::RoutingRequest& request,
                                    const wr::LandAndBoundaryProvider* land) {
  return land && !request.cancellation.cancelled() &&
      land->distanceToForbiddenNm(request.start) <= 12. &&
      land->segmentForbidden(request.start, request.destination,
                             request.constraints.landSafetyMarginNm);
}

// Probe only blocked coastal departures. The full route and every sailing
// motion still belong to the selected engine and use the original constraints.
inline std::shared_ptr<const wr::RoutingRequest::DepartureGuide>
BuildDepartureGuide(const wr::RoutingRequest& request,
                    const wr::LandAndBoundaryProvider* land) {
  if (!land || request.cancellation.cancelled() ||
      land->distanceToForbiddenNm(request.start) > 12 ||
      !land->segmentForbidden(request.start, request.destination, 0.))
    return {};
  const double direct = wr::distanceNm(request.start, request.destination);
  auto water = std::make_shared<ConnectedWaterGuide>(request, *land);
  auto sketch = std::make_shared<meridian_routing::HierarchicalGuide>(
      request, water->available() ? nullptr : land);
  auto path = water->available() ? water->route() : sketch->path();
  if (path.empty() || request.cancellation.cancelled()) return {};
  if (wr::distanceNm(request.start, path.front()) > 1e-6)
    path.insert(path.begin(), request.start);

  // Pay for a second search only when the initial connected-water route
  // heads measurably away from the final destination.
  const auto guide = std::make_shared<wr::RoutingRequest::DepartureGuide>();
  bool recedes = false;
  double travelled = 0.;
  for (std::size_t i = 1; i < path.size() && travelled < 32.; ++i) {
    const auto from = path[i - 1];
    const auto to = path[i];
    const double length = wr::distanceNm(from, to);
    const double course = wr::initialBearingDegrees(from, to);
    const auto count = std::max(1, static_cast<int>(std::ceil(length / 1.5)));
    for (int sample = 1; sample <= count; ++sample) {
      const auto along = length * sample / count;
      if (travelled + along > 32.) break;
      const auto point = wr::destinationPoint(from, course, along);
      recedes |= wr::distanceNm(point, request.destination) > direct + 1.;
      if (wr::distanceNm(point, request.destination) > .1)
        guide->checkpoints.push_back(point);
    }
    travelled += length;
  }
  if (!recedes || guide->checkpoints.empty()) return {};
  guide->remainingNm = [water, sketch, start = request.start,
                        end = request.destination](wr::GeoPoint point) {
    const auto direct = wr::distanceNm(point, end);
    const auto local = wr::distanceNm(point, start);
    if (local >= 32.) return direct;
    const auto guided = water->available()
        ? water->estimate(point, direct, direct) : sketch->estimate(point);
    return std::lerp(direct, guided, std::clamp((32. - local) / 12., 0., 1.));
  };
  auto checkpoints = guide->checkpoints;
  checkpoints.insert(checkpoints.begin(), request.start);
  guide->heading = [checkpoints = std::move(checkpoints)](wr::GeoPoint point)
      -> std::optional<double> {
    const auto nearest = std::min_element(checkpoints.begin(), checkpoints.end(),
        [&](auto a, auto b) { return wr::distanceNm(point, a) < wr::distanceNm(point, b); });
    if (nearest + 1 == checkpoints.end() || wr::distanceNm(point, *nearest) > 6.)
      return std::nullopt;
    return wr::initialBearingDegrees(point, *(nearest + 1));
  };
  return guide;
}

inline bool PreferGuidedDeparture(const wr::RoutingResult& guided,
                                  const wr::RoutingResult& baseline) {
  using weather_routing::native::AcceptedRoute;
  if (!AcceptedRoute(guided)) return false;
  if (!AcceptedRoute(baseline)) return true;
  const auto& old = baseline.validation.environment;
  const auto& attempt = guided.validation.environment;
  return guided.metrics.elapsed < baseline.metrics.elapsed &&
         attempt.currentAssumedZeroDuration <= old.currentAssumedZeroDuration &&
         attempt.climatologyWindDuration <= old.climatologyWindDuration &&
         attempt.missingWaveDuration <= old.missingWaveDuration &&
         attempt.estimatedWaveDuration <= old.estimatedWaveDuration;
}
// Leave legitimate waiting and tacks alone. A route sailing at least 25 NM
// over six hours while staying within 10 NM of departure merits a comparison.
inline bool ConfinedDeparture(const wr::RoutingRequest& request,
                              const wr::RoutingResult& result) {
  double sailed = 0.;
  for (const auto& leg : result.legs) {
    if (wr::distanceNm(request.start, leg.end) >= 10.) break;
    if (!leg.stationaryWait) sailed += wr::distanceNm(leg.start, leg.end);
    if (sailed >= 25. && leg.endTime - request.departure >= std::chrono::hours{6})
      return true;
  }
  return false;
}

inline wr::RoutingResult CoastalIncumbent(
    const wr::RoutingRequest& request, const wr::RoutingEnvironment& environment,
    std::shared_ptr<const wr::LandAndBoundaryProvider> geography,
    bool shareWorkAllowance = false, bool workBoundRecovery = false) {
  using weather_routing::native::AcceptedRoute;
  wr::RoutingResult result;
  result.status = wr::RoutingStatus::SearchIncomplete;
  auto trial = request;
  trial.options.timeStep = std::clamp(trial.options.timeStep, wr::Duration{900}, wr::Duration{3600});
  if (trial.departureGuide) {
    quick2_routing::Options options;
    options.step = trial.options.timeStep;
    options.maximumLayers = 4096;
    options.maximumProposals = std::min<std::uint64_t>(1000000, trial.limits.maximumGeneratedStates);
    auto attempt = quick2_routing::Engine{}.routeCoastal(trial, environment, options);
    result = std::move(attempt.route);
    if (shareWorkAllowance) {
      const auto spent = std::max(result.diagnostics.generatedStates, attempt.frontier.proposals);
      trial.limits.maximumGeneratedStates -= std::min(trial.limits.maximumGeneratedStates, spent);
      result.diagnostics.generatedStates = spent;
    }
    if (AcceptedRoute(result)) {
      result.searchVariant = "coastal-quick2-incumbent";
      result.engineIdentity = "quick2";
      result.diagnostics.stageStopReasons.emplace_back(
          "Departure guided by connected water. Incumbent sailed with Quick2.");
      if (!ConfinedDeparture(trial, result)) return result;
    }
  }
  if (trial.cancellation.cancelled() || (shareWorkAllowance && !trial.limits.maximumGeneratedStates))
    return result;

  Options options;
  options.geography = std::move(geography);
  options.recoverCoastal = true;
  options.recoverPassage = true;
  options.workBoundRecovery = workBoundRecovery;
  auto fallback = search(trial, environment, options).route;
  if (!PreferGuidedDeparture(fallback, result)) {
    if (shareWorkAllowance) {
      result.diagnostics.generatedStates += fallback.diagnostics.generatedStates;
      for (const auto& reason : fallback.diagnostics.stageStopReasons)
        if (reason.starts_with("Corridor wall-clock stop:"))
          result.diagnostics.stageStopReasons.push_back(reason);
    }
    return result;
  }
  if (shareWorkAllowance) fallback.diagnostics.generatedStates += result.diagnostics.generatedStates;
  fallback.searchVariant = "coastal-corridor-incumbent";
  fallback.diagnostics.stageStopReasons.emplace_back(
      "Coastal departure stalled. Incumbent sailed with Corridor.");
  return fallback;
}
}  // namespace corridor_routing
