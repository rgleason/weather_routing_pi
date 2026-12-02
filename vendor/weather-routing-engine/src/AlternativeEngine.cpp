// SPDX-License-Identifier: Apache-2.0
#include "supercpn/weather_routing/AlternativeEngine.h"
#include "MotionKernel.h"
#include "supercpn/weather_routing/Preview.h"
#include "supercpn/weather_routing/PartialRoutes.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <unordered_set>
#include <vector>

namespace supercpn::weather_routing {
namespace {
constexpr unsigned offshoreDepartureLayers = 6;
constexpr double coastalApproachNm = 24.;
constexpr auto coastalStallWindow = std::chrono::hours{6};

struct Node {
  internal::MotionState state;
  RouteLeg incoming;
  std::shared_ptr<const Node> parent;
};

struct Candidate {
  internal::MotionCandidate motion;
  std::shared_ptr<const Node> parent;
  double progress{};
  double remaining{};
  double destinationPriority{};
  unsigned sector{};
  std::uint64_t proposal{};
};

std::vector<RouteLeg> lineage(const std::shared_ptr<const Node>& parent,
                             std::size_t maximumLegs = std::numeric_limits<std::size_t>::max()) {
  std::vector<RouteLeg> legs;
  for (auto node = parent; node && node->parent; node = node->parent) {
    if (legs.size() >= maximumLegs) return {};
    legs.push_back(node->incoming);
  }
  std::reverse(legs.begin(), legs.end());
  return legs;
}

bool passesNearDestination(GeoPoint from, GeoPoint to, GeoPoint goal,
                           double radiusNm) {
  const double length = distanceNm(from, to);
  if (length <= 0) return false;
  return std::abs(crossTrackDistanceNm(from, to, goal)) <= radiusNm &&
         distanceNm(from, goal) <= length + radiusNm &&
         distanceNm(to, goal) <= length + radiusNm;
}

bool validPoint(GeoPoint point) {
  return std::isfinite(point.latitude) && std::isfinite(point.longitude) &&
         std::abs(point.latitude) <= 90 && std::abs(point.longitude) <= 180;
}

std::vector<RouteLeg> replayNewtonRoute(
    const RoutingRequest& request, const RoutingEnvironment& environment,
    const VesselPerformanceModel& performance,
    const std::shared_ptr<const Node>& parent, Duration step,
    RoutingDiagnostics& diagnostics) {
  std::vector<const Node*> path;
  for (auto node = parent.get(); node && node->parent; node = node->parent.get())
    path.push_back(node);
  std::reverse(path.begin(), path.end());

  internal::MotionState state;
  state.position = request.start;
  state.time = request.departure;
  if (!path.empty()) state = path.front()->parent->state;
  std::vector<RouteLeg> legs;
  legs.reserve(path.size() + 1);
  for (std::size_t i = 0; i < path.size(); ++i) {
    if (request.cancellation.cancelled()) return {};
    const auto& node = *path[i];
    if (i < offshoreDepartureLayers) {
      state = node.state;
      legs.push_back(node.incoming);
      continue;
    }
    auto sailed = internal::checkedWaypointConnection(
        request, environment, performance, state, node.state.position,
        step * 2, diagnostics);
    if (!sailed) return {};
    state = std::move(sailed->state);
    legs.push_back(std::move(sailed->leg));
  }
  auto arrival = internal::checkedConnection(
      request, environment, performance, state, step * 2, diagnostics);
  if (!arrival) return {};
  legs.push_back(std::move(arrival->leg));
  return legs;
}
}  // namespace

AlternativeRoutingResult AlternativeRoutingEngine::route(
    const RoutingRequest& request, const RoutingEnvironment& environment,
    const AlternativeRoutingOptions& requestedOptions) const {
  RoutingPreviewPublisher preview(request);
  AlternativeRoutingResult output;
  auto& result = output.route;
  auto options = requestedOptions;
  if (options.newtonProposals) options.offshoreLaneSearch = true;
  const auto stateLimit = std::min(options.maximumGeneratedStates,
                                   request.limits.maximumGeneratedStates);
  if (options.timeStep < Duration{600} ||
      options.timeStep > Duration{21600} ||
      !std::isfinite(options.headingStepDegrees) ||
      options.headingStepDegrees < 1 || options.headingStepDegrees > 30 ||
      options.sectors < 8 || options.sectors > 360 ||
      !std::isfinite(options.arrivalRadiusNm) ||
      options.arrivalRadiusNm <= 0 || options.arrivalRadiusNm > 20 ||
      !std::isfinite(options.preferredLandMarginNm) ||
      options.preferredLandMarginNm < 0 ||
      !std::isfinite(options.motoringPruneFactor) ||
      options.motoringPruneFactor <= 0 ||
      options.motoringPruneFactor > 1 ||
      !std::isfinite(options.nearLandPruneFactor) ||
      options.nearLandPruneFactor <= 0 ||
      options.nearLandPruneFactor > 1 ||
      stateLimit == 0 || options.maximumWeatherSamples == 0 ||
      options.maximumLineageNodes == 0 ||
      options.maximumValidatedCandidates == 0 ||
      request.limits.maximumRouteDuration <= Duration::zero()) {
    result.status = RoutingStatus::InvalidVesselConfiguration;
    result.message = "Invalid Alternative routing options";
    return output;
  }
  if (request.cancellation.cancelled()) {
    result.status = RoutingStatus::Cancelled;
    result.message = "Alternative route cancelled";
    return output;
  }
  if (!validPoint(request.start) || !validPoint(request.destination)) {
    result.status = !validPoint(request.start) ? RoutingStatus::InvalidStart
                                               : RoutingStatus::InvalidDestination;
    result.message = "Invalid route endpoint";
    return output;
  }
  if (environment.landAndBoundaries &&
      (environment.landAndBoundaries->pointForbidden(request.start) ||
       environment.landAndBoundaries->pointForbidden(request.destination))) {
    result.status = RoutingStatus::InvalidDestination;
    result.message = "Route endpoint is inside a forbidden area";
    return output;
  }
  const auto preflight = RoutingEngine{}.preflight(request, environment);
  result.preflight = preflight;
  result.warnings = preflight.warnings;
  if (!preflight.canRoute) {
    result.status = internal::failedPreflightStatus(preflight);
    result.message = "Alternative routing preflight requires caller action";
    return output;
  }
  if (environment.xtdCurrent && request.environment.useCurrent &&
      preflight.coverage.currentFallbackNeeded) {
    const double margin = std::min(
        30.0, std::max(1.0, request.options.graphCorridorWidthNm / 60.0));
    const double lonDelta = normalizeLongitude(request.destination.longitude -
                                               request.start.longitude);
    const double eastUnwrapped = request.start.longitude + lonDelta;
    GeoEnvelope area;
    area.west = normalizeLongitude(
        std::min(request.start.longitude, eastUnwrapped) - margin);
    area.east = normalizeLongitude(
        std::max(request.start.longitude, eastUnwrapped) + margin);
    area.south = std::max(-89.0, std::min(request.start.latitude,
                                          request.destination.latitude) -
                                    margin);
    area.north = std::min(89.0, std::max(request.start.latitude,
                                        request.destination.latitude) + margin);
    const double areaWidth = area.west <= area.east
                                 ? area.east - area.west
                                 : 360.0 - area.west + area.east;
    if (areaWidth * (area.north - area.south) >
        request.limits.maximumPredictionAreaSquareDegrees) {
      result.status = RoutingStatus::ResourceLimitReached;
      result.message = "initial current-prediction area exceeds resource limit";
      result.diagnostics.resourceLimitEvents.push_back(result.message);
      return output;
    }
    const auto coverage = environment.xtdCurrent->ensureCoverage(
        area, request.departure,
        request.departure + std::min(request.limits.maximumRouteDuration,
                                     Duration{std::chrono::hours{48}}),
        std::chrono::hours{1}, request.cancellation);
    if (coverage.status == CoverageStatus::Cancelled ||
        request.cancellation.cancelled()) {
      result.status = RoutingStatus::Cancelled;
      result.message = coverage.message;
      return output;
    }
    if (coverage.status == CoverageStatus::ResourceLimit) {
      result.status = RoutingStatus::ResourceLimitReached;
      result.message = coverage.message;
      result.diagnostics.resourceLimitEvents.push_back(
          coverage.message.empty() ? "current prediction resource limit"
                                   : coverage.message);
      return output;
    }
    if (coverage.status != CoverageStatus::Ready) {
      result.status = RoutingStatus::WeatherCoverageInsufficient;
      result.message = coverage.message.empty()
                           ? "current prediction coverage preparation failed"
                           : coverage.message;
      return output;
    }
  }

  // Keep the same performance model and checked motion as the other engines.
  // Only frontier selection is intentionally simpler. This is a controlled
  // search comparison, not a claim to reproduce Windy's weather data or API.
  PolarPerformanceModel fallback(request.vessel);
  const auto& performance =
      environment.performance ? *environment.performance : fallback;
  internal::MotionState root;
  root.position = request.start;
  root.time = request.departure;
  if (environment.landAndBoundaries &&
      request.constraints.landSafetyMarginNm > 0)
    root.departureEgressActive =
        environment.landAndBoundaries->distanceToForbiddenNm(request.start) <
        request.constraints.landSafetyMarginNm;
  std::vector<std::shared_ptr<const Node>> frontier{
      std::make_shared<Node>(Node{root, {}, {}})};
  output.alternative.lineageNodesAllocated = 1;
  result.diagnostics.stagesAttempted.push_back(SolverPath::AlternativeSector);
  RoutingStatus dataFailure = RoutingStatus::Complete;

  const double passageDistance = distanceNm(request.start, request.destination);
  auto lastCloserApproach = request.departure;
  auto closerDistance = passageDistance;
  constexpr double measurableImprovementNm = 0.25;
  bool recoveryTried = false;
  bool shortApproach = false;
  std::optional<RoutingResult> recoveredArrival;
  const auto keepEarlierArrival = [&] {
    if (!recoveredArrival || request.cancellation.cancelled() ||
        (result.status == RoutingStatus::Complete && result.validation.passed &&
         result.legs.back().endTime <= recoveredArrival->legs.back().endTime))
      return;
    result = std::move(*recoveredArrival);
    result.diagnostics.stageStopReasons.push_back(
        "Alternative recovered a stalled coastal approach with finer sailing steps");
  };
  while (!frontier.empty()) {
    if (request.cancellation.cancelled()) {
      result.status = RoutingStatus::Cancelled;
      result.message = "Alternative route cancelled";
      return output;
    }
    const auto frontierTime = frontier.front()->state.time;
    if (!recoveryTried && options.recoverCoastalApproach &&
        closerDistance <= coastalApproachNm &&
        frontierTime - lastCloserApproach >= coastalStallWindow) {
      recoveryTried = true;
      auto recovery = options.recoverCoastalApproach(frontierTime);
      if (recovery.status == RoutingStatus::Complete && recovery.validation.passed &&
          !recovery.legs.empty())
        recoveredArrival = std::move(recovery);
    }
    if (request.cancellation.cancelled()) {
      result.status = RoutingStatus::Cancelled;
      result.message = "Alternative route cancelled";
      return output;
    }
    if (recoveredArrival && frontierTime >= recoveredArrival->legs.back().endTime) {
      keepEarlierArrival();
      return output;
    }
    if (result.diagnostics.generatedStates >= stateLimit) {
      result.status = RoutingStatus::ResourceLimitReached;
      result.message = "Alternative generated-state allowance reached";
      result.diagnostics.resourceLimitEvents.push_back(result.message);
      keepEarlierArrival();
      return output;
    }
    if (result.diagnostics.weatherSamples >= options.maximumWeatherSamples) {
      result.status = RoutingStatus::ResourceLimitReached;
      result.message = "Alternative weather-sample allowance reached";
      result.diagnostics.resourceLimitEvents.push_back(result.message);
      keepEarlierArrival();
      return output;
    }
    if (request.progress) {
      request.progress({RoutingProgressStage::ForwardIsochrone, 1, 1,
                        result.diagnostics.generatedStates, frontier.size(),
                        result.diagnostics.landChecks,
                        result.diagnostics.closestApproachNm, 100,
                        frontierTime, frontierTime - lastCloserApproach});
    }
    preview.publish([&] {
      RoutingPreview view;
      const auto stride = std::max<std::size_t>(1, (frontier.size() + 255) / 256);
      auto representative = frontier.front();
      for (std::size_t i = 0; i < frontier.size(); i += stride) {
        view.frontier.push_back(frontier[i]->state.position);
        if (distanceNm(frontier[i]->state.position, request.destination) <
            distanceNm(representative->state.position, request.destination)) representative = frontier[i];
      }
      view.time = representative->state.time;
      for (auto node = representative; node && view.path.size() < RoutingPreviewPublisher::maximumPathPoints; node = node->parent)
        view.path.push_back(node->state.position);
      std::reverse(view.path.begin(), view.path.end());
      return view;
    });
    if (request.partials) {
      for (const auto& node : frontier)
        request.partials->offer(node->state.position, node->state.time,
            "Alternative sector frontier", [&] { return FreezePartialLegs(lineage(node,
                request.partials->byteBudget() / sizeof(RouteLeg))); }, PartialRoutePhase::Sector);
    }
    std::vector<std::optional<Candidate>> best(options.sectors);
    std::optional<Candidate> closest;
    std::map<std::pair<int, unsigned>, Candidate> offshoreLanes;
    std::optional<RoutingResult> bestArrival;
    const bool keepLanes = options.offshoreLaneSearch && passageDistance >= 300 &&
                           output.alternative.layers >= offshoreDepartureLayers;
    const bool newton = options.newtonProposals &&
                        output.alternative.layers >= offshoreDepartureLayers;
    if (options.shortApproachStep > Duration{} &&
        result.diagnostics.closestApproachNm < coastalApproachNm)
      shortApproach = true;
    const auto legStep = shortApproach ? options.shortApproachStep
        : options.offshoreLaneSearch &&
                         output.alternative.layers < offshoreDepartureLayers
        ? std::min(options.timeStep, Duration{1800})
        : options.timeStep;
    bool withinDuration = false;
    for (const auto& parent : frontier) {
      bool triedArrivalFromParent = false;
      const auto step = options.offshoreLaneSearch
          ? std::min(legStep, request.departure + request.limits.maximumRouteDuration -
                             parent->state.time)
          : legStep;
      if (step <= Duration{} || !request.withinPassageTime(parent->state.time + step))
        continue;
      withinDuration = true;
      const double bearing = initialBearingDegrees(parent->state.position,
                                                    request.destination);
      const unsigned headings = static_cast<unsigned>(
          std::ceil(360.0 / options.headingStepDegrees));
      for (unsigned h = 0; h < headings; ++h) {
        if (request.cancellation.cancelled()) {
          result.status = RoutingStatus::Cancelled;
          result.message = "Alternative route cancelled";
          return output;
        }
        const double heading = h * 360.0 / headings;
        if (std::abs(angularDifferenceDegrees(bearing, heading)) >
            request.options.maximumSearchAngleDegrees + 1e-9)
          continue;
        ++output.alternative.attemptedMotions;
        auto motions = internal::checkedMotion(
            request, environment, performance, parent->state, heading,
            step, std::min(step, Duration{300}),
            result.diagnostics,
            &dataFailure, newton);
        for (auto& motion : motions) {
          ++result.diagnostics.generatedStates;
          if (result.diagnostics.generatedStates > stateLimit) break;
          const auto position = motion.state.position;
          if (distanceNm(request.start, position) >
              request.limits.maximumExplorationDistanceNm)
            continue;
          const double remaining = distanceNm(position, request.destination);
          result.diagnostics.closestApproachNm =
              std::min(result.diagnostics.closestApproachNm, remaining);
          if (remaining + measurableImprovementNm < closerDistance) {
            lastCloserApproach = motion.state.time;
            closerDistance = remaining;
          }

          // Windy's near-arrival/overshoot test runs before sector pruning.
          // Here a candidate is accepted only after an exact connection and
          // the independent chronological validator both succeed.
          const bool nearEndpoint = remaining <= options.arrivalRadiusNm;
          const bool crossedEndpoint = !nearEndpoint &&
              passesNearDestination(parent->state.position, position,
                                    request.destination, options.arrivalRadiusNm);
          const bool connectFromParent = newton || crossedEndpoint;
          const bool duplicateArrival = (nearEndpoint || crossedEndpoint) &&
              connectFromParent && triedArrivalFromParent;
          if (duplicateArrival)
            ++output.alternative.duplicateArrivalAttemptsSkipped;
          if ((nearEndpoint || crossedEndpoint) &&
              !duplicateArrival &&
              output.alternative.validatedCandidates <
                  options.maximumValidatedCandidates) {
            if (connectFromParent) triedArrivalFromParent = true;
            const auto& connectFrom =
                crossedEndpoint ? parent->state : motion.state;
            const bool exactCandidate = nearEndpoint && remaining <= 1e-9;
            std::optional<internal::MotionCandidate> terminal;
            std::vector<RouteLeg> legs;
            if (newton) {
              ++output.alternative.validatedCandidates;
              legs = replayNewtonRoute(request, environment, performance,
                                       parent, options.timeStep,
                                       result.diagnostics);
            } else if (!exactCandidate) {
              terminal = internal::checkedConnection(
                  request, environment, performance, connectFrom,
                  std::max(options.timeStep, Duration{7200}),
                  result.diagnostics);
            }
            if (!newton && (exactCandidate || terminal)) {
              ++output.alternative.validatedCandidates;
              legs = lineage(parent);
              if (!crossedEndpoint) legs.push_back(motion.leg);
              if (terminal) legs.push_back(std::move(terminal->leg));
            }
            if (!legs.empty()) {
              if (environment.landAndBoundaries)
                environment.landAndBoundaries->prepareValidationRoute(
                    legs, request.constraints.landSafetyMarginNm);
              auto validation = RouteValidator{}.validate(
                  request, environment, performance, legs, nullptr);
              result.diagnostics.validationSamples += validation.samples;
              if (validation.passed) {
                if (!options.offshoreLaneSearch) {
                  result.legs = std::move(legs);
                  result.validation = std::move(validation);
                  result.status = RoutingStatus::Complete;
                  result.solverPath = SolverPath::AlternativeSector;
                  result.message = "Complete — Alternative sector route";
                  internal::summariseRoute(result);
                  keepEarlierArrival();
                  return output;
                }
                if (!bestArrival || legs.back().endTime < bestArrival->legs.back().endTime) {
                  bestArrival.emplace();
                  bestArrival->legs = std::move(legs);
                  bestArrival->validation = std::move(validation);
                }
              } else {
                result.diagnostics.stageStopReasons.push_back(
                    "Alternative candidate replay: " + validation.failureReason);
              }
            }
          }
          const unsigned sector = std::min<unsigned>(
              options.sectors - 1,
              static_cast<unsigned>(normalizeHeading(
                                        initialBearingDegrees(request.start,
                                                              position) -
                                        initialBearingDegrees(
                                            request.start, request.destination)) /
                                    (360.0 / options.sectors)));
          double penalty = motion.state.mode == PropulsionMode::Sail
                               ? 1.0
                               : options.motoringPruneFactor;
          if (environment.landAndBoundaries &&
              options.preferredLandMarginNm > 0 &&
              environment.landAndBoundaries->distanceToForbiddenNm(position) <
                  options.preferredLandMarginNm)
            penalty *= options.nearLandPruneFactor;
          const double priority = options.connectedWaterRemaining
              ? options.connectedWaterRemaining(position, remaining)
              : remaining / penalty;
          const double progress = options.connectedWaterRemaining
              ? -priority : distanceNm(request.start, position) * penalty;
          Candidate candidate{std::move(motion), parent, progress, remaining,
                              priority, sector,
                              result.diagnostics.generatedStates};
          if (keepLanes && std::isfinite(candidate.destinationPriority)) {
            // Retention is a search hint. Motion and final replay still use
            // the same weather, clearance and constraints as the first pass.
            const double cross = crossTrackDistanceNm(
                request.start, request.destination, position);
            const auto lane = static_cast<int>(std::floor(cross / 12.0));
            const unsigned family = static_cast<unsigned>(candidate.motion.state.tack) * 3
                + static_cast<unsigned>(candidate.motion.state.mode);
            const auto key = std::pair{lane, family};
            auto found = offshoreLanes.find(key);
            if (found != offshoreLanes.end()) {
              if (candidate.destinationPriority < found->second.destinationPriority)
                found->second = candidate;
            } else if (offshoreLanes.size() < std::min<std::uint64_t>(
                           144, request.limits.maximumRetainedStates)) {
              offshoreLanes.emplace(key, candidate);
            }
          }
          if (!best[sector] || progress > best[sector]->progress + 1e-9)
            best[sector] = candidate;
          if (!closest || candidate.destinationPriority <
                              closest->destinationPriority - 1e-9)
            closest = std::move(candidate);
        }
        if (result.diagnostics.weatherSamples >= options.maximumWeatherSamples)
          break;
        if (result.diagnostics.generatedStates >= stateLimit) break;
      }
      if (result.diagnostics.weatherSamples >= options.maximumWeatherSamples)
        break;
      if (result.diagnostics.generatedStates >= stateLimit) break;
    }
    if (bestArrival) {
      result.legs = std::move(bestArrival->legs);
      result.validation = std::move(bestArrival->validation);
      result.status = RoutingStatus::Complete;
      result.solverPath = SolverPath::AlternativeSector;
      result.message = options.newtonProposals
          ? "Complete — Alternative Newton track, re-sailed with changing weather"
          : "Complete — Alternative offshore lanes";
      internal::summariseRoute(result);
      return output;
    }
    if (result.diagnostics.weatherSamples >= options.maximumWeatherSamples) {
      result.status = RoutingStatus::ResourceLimitReached;
      result.message = "Alternative weather-sample allowance reached";
      result.diagnostics.resourceLimitEvents.push_back(result.message);
      keepEarlierArrival();
      return output;
    }
    if (!withinDuration) break;
    std::vector<std::shared_ptr<const Node>> next;
    next.reserve(options.sectors + offshoreLanes.size() + 1);
    std::unordered_set<std::uint64_t> retainedProposals;
    retainedProposals.reserve(next.capacity());
    const auto retain = [&](Candidate& candidate) {
      if (!retainedProposals.insert(candidate.proposal).second) {
        ++output.alternative.duplicateFrontierCandidatesSkipped;
        return;
      }
      next.push_back(std::make_shared<Node>(Node{
          std::move(candidate.motion.state), std::move(candidate.motion.leg),
          std::move(candidate.parent)}));
    };
    bool closestKept = false;
    for (auto& slot : best) {
      if (!slot) continue;
      if (closest && slot->parent == closest->parent &&
          distanceNm(slot->motion.state.position,
                     closest->motion.state.position) < 1e-9)
        closestKept = true;
      retain(*slot);
    }
    for (auto& entry : offshoreLanes) {
      if (next.size() >= request.limits.maximumRetainedStates) break;
      retain(entry.second);
    }
    if (closest && !closestKept) retain(*closest);
    if (next.size() > request.limits.maximumRetainedStates) {
      result.status = RoutingStatus::ResourceLimitReached;
      result.message = "Alternative retained-state allowance reached";
      result.diagnostics.resourceLimitEvents.push_back(result.message);
      keepEarlierArrival();
      return output;
    }
    output.alternative.lineageNodesAllocated += next.size();
    if (output.alternative.lineageNodesAllocated >
        options.maximumLineageNodes) {
      result.status = RoutingStatus::ResourceLimitReached;
      result.message = "Alternative lineage-node allowance reached";
      result.diagnostics.resourceLimitEvents.push_back(result.message);
      keepEarlierArrival();
      return output;
    }
    result.diagnostics.retainedStates =
        std::max<std::uint64_t>(result.diagnostics.retainedStates, next.size());
    frontier = std::move(next);
    ++output.alternative.layers;
  }
  result.status = dataFailure == RoutingStatus::Complete
                      ? RoutingStatus::SearchIncomplete
                      : dataFailure;
  result.message = "Alternative sector search found no validated route";
  keepEarlierArrival();
  return output;
}

AlternativeRoutingResult AlternativeRoutingEngine::routeWithOffshoreRefinement(
    const RoutingRequest& request, const RoutingEnvironment& environment,
    Duration offshoreStep, double headingSeparation,
    const std::function<void(unsigned, const RoutingResult&)>& onPassFinished) const {
  if (request.cancellation.cancelled() || offshoreStep < Duration{600} ||
      offshoreStep > Duration{21600} || !std::isfinite(headingSeparation) ||
      headingSeparation < 1 || headingSeparation > 30 ||
      (request.objective.kind != ObjectiveKind::Fastest &&
       request.objective.kind != ObjectiveKind::FastestUnderSafetyLimits) ||
      distanceNm(request.start, request.destination) < 300)
    return route(request, environment);

  const auto reportPass = [&](RoutingRequest& pass, unsigned number) {
    if (!request.progress) return;
    pass.progress = [report = request.progress, number](const auto& progress) {
      auto update = progress;
      update.attempt = number;
      update.totalAttempts = 3;
      report(update);
    };
  };
  const auto passFinished = [&](unsigned number, const RoutingResult& result) {
    if (!onPassFinished) return;
    try {
      onPassFinished(number, result);
    } catch (...) {
      // Reporting and preview consumers cannot change the selected route.
    }
  };
  auto sector = request;
  reportPass(sector, 1);
  auto incumbent = route(sector, environment);
  passFinished(1, incumbent.route);

  auto refinement = request;
  refinement.partials.reset();
  refinement.preview = {};
  AlternativeRoutingOptions options;
  options.offshoreLaneSearch = true;
  options.timeStep = offshoreStep;
  options.headingStepDegrees = headingSeparation;
  options.arrivalRadiusNm = 3;
  options.maximumWeatherSamples = 150000000;
  std::vector<std::string> attempts;
  for (bool newton : {true, false}) {
    if (request.cancellation.cancelled()) break;
    reportPass(refinement, newton ? 2 : 3);
    const bool hasArrival = incumbent.route.status == RoutingStatus::Complete &&
                            incumbent.route.validation.passed &&
                            !incumbent.route.legs.empty();
    if (hasArrival)
      refinement.limits.maximumRouteDuration = incumbent.route.metrics.elapsed -
                                               Duration{1};
    // The fully integrated pass uses its state, weather and lineage budgets.
    // Give it the same opportunity to find an earlier route on a busy host.
    refinement.cancellation = newton
        ? request.cancellation.bounded(
              std::chrono::steady_clock::now() + std::chrono::seconds{35}, {})
        : request.cancellation;
    options.newtonProposals = newton;
    options.maximumValidatedCandidates = newton ? 8 : 16;
    auto candidate = route(refinement, environment, options);
    passFinished(newton ? 2 : 3, candidate.route);
    attempts.push_back(std::string(newton ? "Alternative Newton pass: "
                                         : "Alternative offshore pass: ") +
                       candidate.route.message);
    if (candidate.route.status == RoutingStatus::Complete &&
        candidate.route.validation.passed && !candidate.route.legs.empty() &&
        (!hasArrival || candidate.route.metrics.elapsed < incumbent.route.metrics.elapsed))
      incumbent = std::move(candidate);
  }
  if (request.cancellation.cancelled()) {
    AlternativeRoutingResult cancelled;
    cancelled.route.status = RoutingStatus::Cancelled;
    cancelled.route.message = "Alternative route cancelled";
    return cancelled;
  }
  auto& stops = incumbent.route.diagnostics.stageStopReasons;
  stops.insert(stops.end(), attempts.begin(), attempts.end());
  return incumbent;
}
}  // namespace supercpn::weather_routing
