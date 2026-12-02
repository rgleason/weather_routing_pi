// SPDX-License-Identifier: GPL-3.0-or-later
// Shared native search with Professional refinement policy.
// Generic native callers and Quick bridges retain the legacy policy.
#include "ProfessionalPolicy.h"
#include "supercpn/weather_routing/Engine.h"
#include "supercpn/weather_routing/PartialRoutes.h"
#include "supercpn/weather_routing/Preview.h"
#include "supercpn/weather_routing/CoastalEndpointPolicy.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <map>
#include <numbers>
#include <queue>
#include <set>
#include <sstream>
#include <tuple>
#include <type_traits>
#include <unordered_map>

#include "RoutingInternal.h"
#include "MotionKernel.h"

namespace supercpn::weather_routing {
using professional_policy::Options;
using professional_policy::Diagnostics;
using professional_policy::Policy;
struct Context {
  const Options& options;
  Diagnostics& diagnostics;
  unsigned effort{}, attempt{};
  std::chrono::steady_clock::time_point began{std::chrono::steady_clock::now()};
  bool sanity() const { return options.policy == Policy::Sanity; }
  void emit(const std::string& stage, const std::string& action,
            const std::string& reason, GeoPoint position, TimePoint time,
            const RoutingDiagnostics& d, std::uint64_t parent = 0,
            std::uint64_t node = 0) {
    if (!options.trace) return;
    if (diagnostics.events >= options.maximumTraceEvents) {
      ++diagnostics.droppedEvents; return;
    }
    ++diagnostics.events;
    try { options.trace({stage, action, reason, position, time,
        d.generatedStates, d.retainedStates, d.landChecks, parent, node,
        effort, attempt,
        std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count()}); }
    catch (...) { ++diagnostics.observerErrors; }
  }
};
class Solver {
 public:
  Solver(const Options& o, Diagnostics& d) : context_{o,d} {}
  RoutingResult route(const RoutingRequest&, const RoutingEnvironment&) const;
  RoutingResult routeThroughEffortTier(const RoutingRequest&, const RoutingEnvironment&, unsigned,
      unsigned minimumEffortTier=100, std::uint64_t sharedGeneratedBudget=0) const;
 private:
  mutable Context context_;
  RoutingResult routeMember(const RoutingRequest&, const RoutingEnvironment&) const;
  RoutingPreflightResult preflight(const RoutingRequest& r, const RoutingEnvironment& e) const {
    return supercpn::weather_routing::RoutingEngine{}.preflight(r,e);
  }
};
namespace {
using internal::ResolvedEnvironment;

struct TimedMotionSegment {
  GeoPoint start;
  GeoPoint end;
  TimePoint startTime{};
};

struct Node {
  GeoPoint position;
  TimePoint time{};
  double incomingHeading{};
  Tack tack{Tack::Unknown};
  PropulsionMode mode{PropulsionMode::Sail};
  ProfileRole role{ProfileRole::SailOnly};
  std::string profileIdentity;
  int sailPlan{-1};
  Duration modeDuration{};
  // True only until this lineage first clears the configured stand-off at
  // the departure. It must never be inferred again from a later coastal
  // position: doing so would incorrectly grant departure-egress semantics
  // elsewhere on the route.
  bool departureEgressActive{};
  bool motionChecked{};
  Duration motorDuration{};
  Duration waitDuration{};
  double fuel{};
  double risk{};
  unsigned manoeuvres{};
  std::size_t predecessor{std::numeric_limits<std::size_t>::max()};
  RouteLeg incomingLeg;
  std::vector<TimedMotionSegment> incomingMotionSegments;
};

struct SearchArtifacts {
  std::vector<Node> nodes;
  std::vector<std::size_t> retained;
  std::vector<std::vector<std::size_t>> recoveryFrontiers;
  std::vector<IsochroneLayer> isochrones;
  std::optional<std::size_t> solution;
  std::vector<std::size_t> alternativeSolutions;
  std::vector<std::size_t> preferredRecoverySeeds;
  RoutingStatus failure{RoutingStatus::NoFeasibleRoute};
  std::string reason;
  bool resourceLimited{};
  bool convergenceStalled{};
  bool coastalCorridorStalled{};
};

void reportProgress(const RoutingRequest& request, RoutingProgressStage stage,
                    const RoutingDiagnostics& diagnostics, unsigned attempt = 0,
                    unsigned totalAttempts = 0) {
  if (!request.progress) return;
  request.progress({stage, attempt, totalAttempts, diagnostics.generatedStates,
                    diagnostics.retainedStates, diagnostics.landChecks,
                    diagnostics.closestApproachNm,
                    request.options.routingEffortPercent});
}

// Accepted-state counters alone can stay still while thousands of headings
// are rejected. Publish real worker activity at a bounded cadence as well.
class WorkProgress {
 public:
  void tick(const RoutingRequest& request, RoutingProgressStage stage,
            const RoutingDiagnostics& diagnostics, unsigned attempt = 0,
            unsigned totalAttempts = 0) {
    if (!request.progress || (++work_ & 63U) != 0U) return;
    const auto now = std::chrono::steady_clock::now();
    if (now - last_ < std::chrono::seconds(1)) return;
    last_ = now;
    reportProgress(request, stage, diagnostics, attempt, totalAttempts);
  }
 private:
  std::uint64_t work_{};
  std::chrono::steady_clock::time_point last_{};
};

bool finitePoint(GeoPoint point) {
  return std::isfinite(point.latitude) && std::isfinite(point.longitude) &&
         point.latitude >= -90.0 && point.latitude <= 90.0 &&
         point.longitude >= -180.0 && point.longitude <= 180.0;
}

double searchLandMarginNm(const RoutingRequest& request) {
  const double configured = request.constraints.landSafetyMarginNm;
  return configured > 0.0 ? configured + 0.01 : 0.0;
}

Tack tackFor(double course, Vector2 wind) {
  const double from = normalizeHeading(vectorDirectionToDegrees(wind) + 180.0);
  return angularDifferenceDegrees(course, from) >= 0.0 ? Tack::Starboard
                                                       : Tack::Port;
}

bool isMotor(PropulsionMode mode) { return mode != PropulsionMode::Sail; }

bool hardEnvironmentConstraints(const RoutingRequest& request,
                                const EnvironmentalSnapshot& environment);

std::optional<Node> waitInPlace(const RoutingRequest& request,
                                const RoutingEnvironment& environment,
                                const Node& from, Duration duration,
                                RoutingDiagnostics& diagnostics) {
  if (!request.options.allowWaiting || duration <= Duration::zero() ||
      from.waitDuration + duration > request.options.maximumWait)
    return {};
  if (environment.landAndBoundaries &&
      environment.landAndBoundaries->pointForbidden(from.position))
    return {};
  const TimePoint midpoint = from.time + Duration{duration.count() / 2};
  const auto resolved = internal::resolveEnvironment(request, environment,
                                                     from.position, midpoint);
  ++diagnostics.weatherSamples;
  if (resolved.failureStatus != RoutingStatus::Complete ||
      !hardEnvironmentConstraints(request, resolved.snapshot))
    return {};
  if (request.constraints.minimumDepthMetres) {
    if (!environment.landAndBoundaries) return {};
    const auto depth =
        environment.landAndBoundaries->depthMetres(from.position);
    if (!depth || *depth < *request.constraints.minimumDepthMetres) return {};
  }

  Node node = from;
  node.motionChecked = false;
  node.time += duration;
  node.waitDuration += duration;
  node.incomingLeg = {};
  node.incomingLeg.start = from.position;
  node.incomingLeg.end = from.position;
  node.incomingLeg.startTime = from.time;
  node.incomingLeg.endTime = node.time;
  node.incomingLeg.headingDegrees = from.incomingHeading;
  node.incomingLeg.courseThroughWaterDegrees = from.incomingHeading;
  node.incomingLeg.courseOverGroundDegrees = from.incomingHeading;
  node.incomingLeg.wind = resolved.snapshot.wind.velocity;
  node.incomingLeg.windSource = resolved.snapshot.wind.metadata;
  node.incomingLeg.current = resolved.snapshot.current.velocity;
  node.incomingLeg.currentSource = resolved.snapshot.current.metadata;
  node.incomingLeg.waves = resolved.snapshot.waves;
  node.incomingLeg.waveSource = resolved.snapshot.waves.metadata;
  node.incomingLeg.propulsionMode = from.mode;
  node.incomingLeg.profileRole = from.role;
  node.incomingLeg.profileIdentity = from.profileIdentity;
  node.incomingLeg.sailPlan = from.sailPlan;
  node.incomingLeg.tack = from.tack;
  node.incomingLeg.stationaryWait = true;
  for (const auto& warning : resolved.warnings)
    node.incomingLeg.warnings.push_back(warning);
  ++diagnostics.waitStates;
  return node;
}

double stateCost(const RoutingRequest& request, const Node& node) {
  const double elapsed =
      std::chrono::duration<double>(node.time - request.departure).count();
  switch (request.objective.kind) {
    case ObjectiveKind::FuelAware:
      return elapsed * request.objective.timeWeight +
             node.fuel * 3600.0 * request.objective.fuelWeight;
    case ObjectiveKind::WeightedTimeRiskComfort:
      return elapsed * request.objective.timeWeight +
             node.risk * request.objective.riskWeight;
    default:
      return elapsed;
  }
}

std::vector<double> headings(double step, double bearing, bool adaptive,
                             double refinedStep, double maximumSearchAngle) {
  std::set<int> values;
  auto add = [&](double value) {
    values.insert(
        static_cast<int>(std::llround(normalizeHeading(value) * 1000.0)));
  };
  const auto headingCount = static_cast<unsigned>(std::ceil(360.0 / step));
  for (unsigned i = 0; i < headingCount; ++i) {
    const double heading = i * step;
    if (heading < 360.0 - 1e-9 &&
        std::abs(angularDifferenceDegrees(bearing, heading)) <=
            maximumSearchAngle + 1e-9)
      add(heading);
  }
  add(bearing);
  if (adaptive) {
    for (int i = -4; i <= 4; ++i) add(bearing + i * refinedStep);
  }
  std::vector<double> result;
  result.reserve(values.size());
  for (int value : values) result.push_back(value / 1000.0);
  std::stable_sort(result.begin(), result.end(), [&](double a, double b) {
    return std::tuple{std::abs(angularDifferenceDegrees(bearing, a)), a} <
           std::tuple{std::abs(angularDifferenceDegrees(bearing, b)), b};
  });
  return result;
}

std::vector<double> graphCorridorSchedule(const RoutingOptions& options) {
  const double initial = std::max(0.0, options.graphCorridorWidthNm);
  if (!std::isfinite(initial))
    return {std::numeric_limits<double>::infinity()};

  const double requestedMaximum = options.maximumGraphCorridorWidthNm;
  const double maximum =
      std::isfinite(requestedMaximum)
          ? std::max(initial, requestedMaximum)
          : std::numeric_limits<double>::infinity();
  std::vector<double> widths{initial};
  if (maximum <= initial + 1e-9) return widths;

  // Two intermediate doublings retain the fast, focused graph behaviour for
  // ordinary passages without jumping directly from a local coastal search
  // to an unbounded ocean-wide search. The final stage still covers the
  // complete configured envelope (or becomes unbounded when an external
  // geometric constraint, such as OpenCPN's MaxDivertedCourse, is
  // authoritative).
  double intermediate = std::max(initial + 1.0, initial * 2.0);
  for (int stage = 0; stage < 2 && intermediate < maximum; ++stage) {
    widths.push_back(intermediate);
    intermediate = std::max(intermediate + 1.0, intermediate * 2.0);
  }
  widths.push_back(maximum);
  return widths;
}

std::string graphCorridorDescription(double widthNm) {
  if (!std::isfinite(widthNm)) return "unbounded";
  std::ostringstream stream;
  stream.setf(std::ios::fixed);
  stream.precision(1);
  stream << widthNm << " NM";
  return stream.str();
}

bool hardEnvironmentConstraints(const RoutingRequest& request,
                                const EnvironmentalSnapshot& environment) {
  if (request.constraints.maximumTrueWindKnots &&
      vectorMagnitudeKnots(environment.wind.velocity) >
          *request.constraints.maximumTrueWindKnots)
    return false;
  if (request.constraints.maximumWaveHeightMetres &&
      environment.waves.available &&
      environment.waves.significantHeightMetres >
          *request.constraints.maximumWaveHeightMetres)
    return false;
  if (request.constraints.maximumOpposingWindCurrent) {
    const double opposing = -(environment.wind.velocity.eastKnots *
                                  environment.current.velocity.eastKnots +
                              environment.wind.velocity.northKnots *
                                  environment.current.velocity.northKnots);
    if (opposing > *request.constraints.maximumOpposingWindCurrent)
      return false;
  }
  return true;
}

bool hardMotionConstraints(const RoutingRequest& request,
                           const EnvironmentalSnapshot& environment,
                           double heading, const PerformanceCandidate& candidate,
                           const VesselPerformanceModel& performance,
                           GeoPoint position, TimePoint time) {
  const double twa = trueWindAngleDegrees(environment.wind.velocity, heading);
  if (!sailingAngleAllowed(request, performance, position, time,
          vectorMagnitudeKnots(environment.wind.velocity), twa,
          environment.waves, candidate.mode, candidate.role))
    return false;
  if (request.constraints.maximumApparentWindKnots) {
    const Vector2 boat = speedDirectionToVector(candidate.speedThroughWaterKnots, heading);
    const Vector2 apparent{
        environment.wind.velocity.eastKnots - boat.eastKnots,
        environment.wind.velocity.northKnots - boat.northKnots};
    if (vectorMagnitudeKnots(apparent) >
        *request.constraints.maximumApparentWindKnots)
      return false;
  }
  return true;
}

Duration transitionPenalty(const RoutingRequest& request, const Node& from,
                           PropulsionMode nextMode, Tack nextTack,
                           int nextSailPlan, double twa) {
  Duration penalty{};
  if (nextMode != from.mode)
    penalty += request.vessel.propulsion.modeChangePenalty;
  if (from.tack != Tack::Unknown && nextTack != from.tack) {
    penalty +=
        twa <= 90.0 ? request.vessel.tackPenalty : request.vessel.gybePenalty;
  }
  if (from.sailPlan >= 0 && nextSailPlan >= 0 && from.sailPlan != nextSailPlan)
    penalty += request.vessel.sailPlanChangePenalty;
  return penalty;
}

RouteLeg buildLeg(const RoutingRequest& request, const Node& from,
                  const ResolvedEnvironment& resolved,
                  const PerformanceCandidate& performance, double heading,
                  Vector2 groundVelocity, GeoPoint end, Duration duration,
                  Tack nextTack, Duration movingDuration,
                  Duration integrationMaximumSlice) {
  RouteLeg leg;
  leg.start = from.position;
  leg.end = end;
  leg.startTime = from.time;
  leg.endTime = from.time + duration;
  leg.headingDegrees = heading;
  leg.courseThroughWaterDegrees = heading;
  leg.courseOverGroundDegrees = vectorDirectionToDegrees(groundVelocity);
  leg.speedThroughWaterKnots = performance.speedThroughWaterKnots;
  leg.speedOverGroundKnots = vectorMagnitudeKnots(groundVelocity);
  leg.trueWindSpeedKnots =
      vectorMagnitudeKnots(resolved.snapshot.wind.velocity);
  leg.trueWindAngleDegrees =
      trueWindAngleDegrees(resolved.snapshot.wind.velocity, heading);
  leg.wind = resolved.snapshot.wind.velocity;
  leg.windSource = resolved.snapshot.wind.metadata;
  leg.current = resolved.snapshot.current.velocity;
  leg.currentSource = resolved.snapshot.current.metadata;
  leg.waves = resolved.snapshot.waves;
  leg.waveSource = resolved.snapshot.waves.metadata;
  leg.propulsionMode = performance.mode;
  leg.profileRole = performance.role;
  leg.profileIdentity = performance.profileIdentity;
  leg.sailPlan = performance.sailPlan;
  leg.tack = nextTack;
  leg.coastalDepartureEgress = from.departureEgressActive;
  leg.propulsionTransition = performance.mode != from.mode;
  leg.tackTransition = from.tack != Tack::Unknown && nextTack != from.tack &&
                       leg.trueWindAngleDegrees <= 90.0;
  leg.gybeTransition = from.tack != Tack::Unknown && nextTack != from.tack &&
                       leg.trueWindAngleDegrees > 90.0;
  leg.integrationMaximumSlice = std::clamp(
      integrationMaximumSlice, Duration{1}, Duration{std::chrono::minutes{5}});
  leg.estimatedFuelLitres =
      performance.fuelLitresPerHour *
      std::chrono::duration<double>(movingDuration).count() / 3600.0;
  if (request.constraints.maximumTrueWindKnots)
    leg.margins.windKnots =
        *request.constraints.maximumTrueWindKnots - leg.trueWindSpeedKnots;
  if (request.constraints.maximumWaveHeightMetres && leg.waves.available)
    leg.margins.waveMetres = *request.constraints.maximumWaveHeightMetres -
                             leg.waves.significantHeightMetres;
  for (const auto& warning : resolved.warnings) leg.warnings.push_back(warning);
  return leg;
}

bool withinPropulsionLimits(const RoutingRequest& request, const Node& node,
                            Duration additionalMotor, double additionalFuel) {
  if (request.vessel.propulsion.maximumMotorTime &&
      node.motorDuration + additionalMotor >
          *request.vessel.propulsion.maximumMotorTime)
    return false;
  if (request.vessel.propulsion.maximumFuelLitres &&
      node.fuel + additionalFuel > *request.vessel.propulsion.maximumFuelLitres)
    return false;
  return true;
}

struct MotionReplay {
  GeoPoint end;
  PerformanceCandidate finalPerformance;
  double averageSpeedThroughWaterKnots{};
  double fuelLitres{};
  double risk{};
  std::vector<TimedMotionSegment> segments;
};

// Integrate one fixed through-water course with the selected
// propulsion/profile. Resolve the environment at every slice boundary as
// well as its midpoint. Reusing the preceding midpoint at the next boundary
// gives the search and the independent validator different trajectories in
// spatially or temporally varying weather and current.
std::optional<MotionReplay> integrateMotion(
    const RoutingRequest& request, const RoutingEnvironment& environment,
    const VesselPerformanceModel& performanceModel, const Node& from,
    double heading, const PerformanceCandidate& selected, TimePoint movingStart,
    Duration moving, Duration maximumSlice, RoutingDiagnostics& diagnostics,
    RoutingStatus* dataFailure, const ResolvedEnvironment* initialResolved = nullptr) {
  if (moving <= Duration::zero()) return {};
  MotionReplay replay;
  replay.end = from.position;
  replay.finalPerformance = selected;
  maximumSlice =
      std::clamp(maximumSlice, Duration{1}, Duration{std::chrono::minutes{5}});
  Duration elapsed{};
  double speedSeconds = 0.0;
  auto predictorResolved = initialResolved ? *initialResolved :
      internal::resolveEnvironment(request, environment, replay.end, movingStart);
  if (!initialResolved) ++diagnostics.weatherSamples;
  if (predictorResolved.failureStatus != RoutingStatus::Complete) {
    if (dataFailure) *dataFailure = predictorResolved.failureStatus;
    return {};
  }
  while (elapsed < moving) {
    const Duration slice = std::min(maximumSlice, moving - elapsed);
    const double startTws =
        vectorMagnitudeKnots(predictorResolved.snapshot.wind.velocity);
    const double startTwa =
        trueWindAngleDegrees(predictorResolved.snapshot.wind.velocity, heading);
    const auto startPerformance = performanceModel.evaluateAt(
        replay.end, movingStart + elapsed, selected.mode, selected.role,
        selected.profileIdentity, startTws, startTwa,
        predictorResolved.snapshot.waves);
    if (!startPerformance.valid ||
        !hardEnvironmentConstraints(request, predictorResolved.snapshot) ||
        !hardMotionConstraints(request, predictorResolved.snapshot, heading,
                               startPerformance, performanceModel, replay.end,
                               movingStart + elapsed))
      return {};

    const Vector2 startWater = speedDirectionToVector(
        startPerformance.speedThroughWaterKnots, heading);
    const Vector2 startGround{
        startWater.eastKnots +
            predictorResolved.snapshot.current.velocity.eastKnots,
        startWater.northKnots +
            predictorResolved.snapshot.current.velocity.northKnots};
    const double startSog = vectorMagnitudeKnots(startGround);
    if (!std::isfinite(startSog) || startSog <= 0.05) return {};
    const auto midpointFor = [&](Duration interval) {
      const double halfHours =
          std::chrono::duration<double>(interval).count() / 7200.0;
      return destinationPoint(replay.end, vectorDirectionToDegrees(startGround),
                              startSog * halfHours);
    };
    GeoPoint midpoint = midpointFor(slice);
    auto midpointResolved = internal::resolveEnvironment(
        request, environment, midpoint,
        movingStart + elapsed + Duration{slice.count() / 2});
    ++diagnostics.weatherSamples;
    if (midpointResolved.failureStatus != RoutingStatus::Complete) {
      if (dataFailure) *dataFailure = midpointResolved.failureStatus;
      return {};
    }
    const double midpointTws =
        vectorMagnitudeKnots(midpointResolved.snapshot.wind.velocity);
    const double midpointTwa =
        trueWindAngleDegrees(midpointResolved.snapshot.wind.velocity, heading);
    auto midpointPerformance = performanceModel.evaluateAt(
        midpoint, movingStart + elapsed + Duration{slice.count() / 2},
        selected.mode, selected.role, selected.profileIdentity, midpointTws,
        midpointTwa, midpointResolved.snapshot.waves);
    if (!midpointPerformance.valid ||
        !hardEnvironmentConstraints(request, midpointResolved.snapshot) ||
        !hardMotionConstraints(request, midpointResolved.snapshot, heading,
                               midpointPerformance, performanceModel, midpoint,
                               movingStart + elapsed + Duration{slice.count() / 2}))
      return {};

    const Vector2 water = speedDirectionToVector(
        midpointPerformance.speedThroughWaterKnots, heading);
    const Vector2 ground{
        water.eastKnots + midpointResolved.snapshot.current.velocity.eastKnots,
        water.northKnots +
            midpointResolved.snapshot.current.velocity.northKnots};
    const double sog = vectorMagnitudeKnots(ground);
    if (!std::isfinite(sog) || sog <= 0.05) return {};
    const double sliceSeconds = std::chrono::duration<double>(slice).count();
    const GeoPoint next =
        destinationPoint(replay.end, vectorDirectionToDegrees(ground),
                         sog * sliceSeconds / 3600.0);
    replay.segments.push_back({replay.end, next, movingStart + elapsed});
    replay.end = next;
    replay.finalPerformance = std::move(midpointPerformance);
    speedSeconds +=
        replay.finalPerformance.speedThroughWaterKnots * sliceSeconds;
    replay.fuelLitres +=
        replay.finalPerformance.fuelLitresPerHour * sliceSeconds / 3600.0;
    if (midpointResolved.snapshot.waves.available)
      replay.risk += midpointResolved.snapshot.waves.significantHeightMetres *
                     sliceSeconds / 3600.0;
    elapsed += slice;
    if (elapsed < moving) {
      predictorResolved = internal::resolveEnvironment(
          request, environment, replay.end, movingStart + elapsed);
      ++diagnostics.weatherSamples;
      if (predictorResolved.failureStatus != RoutingStatus::Complete) {
        if (dataFailure) *dataFailure = predictorResolved.failureStatus;
        return {};
      }
    }
  }
  replay.averageSpeedThroughWaterKnots =
      speedSeconds / std::chrono::duration<double>(moving).count();
  return replay;
}

bool nodeMotionForbidden(const RoutingRequest& request,
                         const RoutingEnvironment& environment,
                         Node& node, RoutingDiagnostics& diagnostics, Context* context = nullptr) {
  if (context && context->sanity() && node.motionChecked) {
    ++context->diagnostics.reusedMotionChecks;
    return false;
  }
  if (!environment.landAndBoundaries) return false;
  double departureClearanceNm = std::numeric_limits<double>::infinity();
  bool departureEgress = node.departureEgressActive;
  if (departureEgress && request.constraints.landSafetyMarginNm > 0.0) {
    departureClearanceNm =
        environment.landAndBoundaries->distanceToForbiddenNm(
            node.incomingLeg.start);
  }
  const bool chordStartsInDepartureEgress = departureEgress;
  const bool destinationIngress =
      distanceNm(node.position, request.destination) <= 1e-6 &&
      request.constraints.landSafetyMarginNm > 0.0;
  const double destinationIngressRadiusNm =
      coastalEndpointReachNm(request.constraints.landSafetyMarginNm);
  const double margin = searchLandMarginNm(request);
  bool ingressStarted = false;
  double priorDestinationDistance =
      distanceNm(node.incomingLeg.start, request.destination);
  for (const auto& segment : node.incomingMotionSegments) {
    ++diagnostics.landChecks;
    const auto forbiddenAt = [&](GeoPoint a, GeoPoint b, double standOff) {
      return environment.landAndBoundaries->segmentFromKnownSafeForbiddenAt(
          a, b, segment.startTime, standOff);
    };
    bool forbidden = departureEgress
        ? coastalDepartureChordForbidden(request.start, segment.start,
                                         segment.end, margin, forbiddenAt)
        : forbiddenAt(segment.start, segment.end, ingressStarted ? 0.0 : margin);
    if (forbidden && destinationIngress && !departureEgress &&
        !ingressStarted) {
      const double nextDistance = distanceNm(segment.end, request.destination);
      if (nextDistance <= destinationIngressRadiusNm + 1e-6 &&
          nextDistance + 1e-6 < priorDestinationDistance &&
          !environment.landAndBoundaries->segmentFromKnownSafeForbiddenAt(
              segment.start, segment.end, segment.startTime, 0.0)) {
        ingressStarted = true;
        forbidden = false;
      }
    }
    if (forbidden) {
      ++diagnostics.landRejections;
      return true;
    }
    if (departureEgress) {
      const double nextClearanceNm =
          environment.landAndBoundaries->distanceToForbiddenNm(segment.end);
      if (nextClearanceNm + 1e-6 < departureClearanceNm) {
        ++diagnostics.landRejections;
        return true;
      }
      departureClearanceNm = nextClearanceNm;
      departureEgress = nextClearanceNm + 1e-6 <
                        request.constraints.landSafetyMarginNm;
    } else if (ingressStarted) {
      const double nextDistance = distanceNm(segment.end, request.destination);
      if (nextDistance > priorDestinationDistance + 1e-6) {
        ++diagnostics.landRejections;
        return true;
      }
      priorDestinationDistance = nextDistance;
    } else {
      priorDestinationDistance = distanceNm(segment.end, request.destination);
    }
    if (request.constraints.minimumDepthMetres) {
      const auto depth =
          environment.landAndBoundaries->depthMetres(segment.end);
      if (!depth || *depth < *request.constraints.minimumDepthMetres) {
        ++diagnostics.constraintRejections;
        return true;
      }
    }
  }
  // The public route and exported GPX represent this state by its endpoint
  // chord, while chronological replay follows the integrated slices above.
  // Both geometries must therefore be safe before the state is admitted.
  ++diagnostics.landChecks;
  const auto chordForbiddenAt = [&](GeoPoint a, GeoPoint b, double standOff) {
    return environment.landAndBoundaries->segmentFromKnownSafeForbiddenAt(
        a, b, node.incomingLeg.startTime, standOff);
  };
  bool chordForbidden = chordStartsInDepartureEgress
      ? coastalDepartureChordForbidden(request.start, node.incomingLeg.start,
                                       node.incomingLeg.end, margin,
                                       chordForbiddenAt)
      : chordForbiddenAt(node.incomingLeg.start, node.incomingLeg.end, margin);
  if (chordForbidden && destinationIngress &&
      !chordStartsInDepartureEgress) {
    const double chordDistance =
        distanceNm(node.incomingLeg.start, node.incomingLeg.end);
    const double bearing =
        initialBearingDegrees(node.incomingLeg.start, node.incomingLeg.end);
    const GeoPoint ingressStart =
        chordDistance <= destinationIngressRadiusNm
            ? node.incomingLeg.start
            : destinationPoint(node.incomingLeg.start, bearing,
                               chordDistance - destinationIngressRadiusNm);
    chordForbidden =
        (chordDistance > destinationIngressRadiusNm &&
         environment.landAndBoundaries->segmentFromKnownSafeForbiddenAt(
             node.incomingLeg.start, ingressStart, node.incomingLeg.startTime,
             margin)) ||
        environment.landAndBoundaries->segmentFromKnownSafeForbiddenAt(
            ingressStart, node.incomingLeg.end, node.incomingLeg.startTime,
            0.0);
  }
  if (chordForbidden) {
    ++diagnostics.landRejections;
    return true;
  }
  if (request.constraints.minimumDepthMetres) {
    const auto depth =
        environment.landAndBoundaries->depthMetres(node.incomingLeg.end);
    if (!depth || *depth < *request.constraints.minimumDepthMetres) {
      ++diagnostics.constraintRejections;
      return true;
    }
  }
  node.departureEgressActive = departureEgress;
  if (context && context->sanity()) node.motionChecked = true;
  return false;
}

std::optional<Node> directConnection(
    const RoutingRequest& request, const RoutingEnvironment& environment,
    const VesselPerformanceModel& performanceModel, const Node& from,
    Duration maximumDuration, RoutingDiagnostics& diagnostics,
    bool refineBoundedTrial=false, std::optional<GeoPoint> waypoint = {}) {
  const auto target = waypoint.value_or(request.destination);
  const double distance = distanceNm(from.position, target);
  if (distance <= 1e-9) return {};
  const auto remainingHorizon=std::max(Duration::zero(),
      std::chrono::duration_cast<Duration>(request.departure+
          request.limits.maximumRouteDuration-from.time));
  // Preserve cheap stage-window rejection. Refinement is needed when the
  // actual arrival horizon, rather than the ordinary approach window, clips
  // the solve. This avoids long speculative probes on distant offshore fans.
  refineBoundedTrial=refineBoundedTrial && maximumDuration==remainingHorizon;
  const double groundCourse =
      initialBearingDegrees(from.position, target);
  const auto resolved = internal::resolveEnvironment(request, environment,
                                                     from.position, from.time);
  ++diagnostics.weatherSamples;
  if (resolved.failureStatus != RoutingStatus::Complete ||
      !hardEnvironmentConstraints(request, resolved.snapshot))
    return {};
  const Vector2 targetUnit = speedDirectionToVector(1.0, groundCourse);
  const double currentAlong =
      resolved.snapshot.current.velocity.eastKnots * targetUnit.eastKnots +
      resolved.snapshot.current.velocity.northKnots * targetUnit.northKnots;
  std::optional<Node> best;
  for (int seed = -2; seed <= 2; ++seed) {
    const double assumedHeading = normalizeHeading(groundCourse + seed * 5.0);
    const double twa =
        trueWindAngleDegrees(resolved.snapshot.wind.velocity, assumedHeading);
    const auto options = performanceModel.candidatesAt(
        from.position, from.time,
        resolved.snapshot.wind.available
            ? vectorMagnitudeKnots(resolved.snapshot.wind.velocity)
            : 0.0,
        twa, resolved.snapshot.waves, from.mode, from.modeDuration);
    for (const auto& candidate : options) {
      if (!candidate.valid) continue;
      double trialHeading = assumedHeading;
      const double initialGroundSpeed =
          std::max(0.1, candidate.speedThroughWaterKnots + currentAlong);
      Duration trialMoving{static_cast<std::int64_t>(
          std::ceil(distance / initialGroundSpeed * 3600.0))};
      std::optional<MotionReplay> accepted;
      Duration acceptedPenalty{};
      Tack acceptedTack{Tack::Unknown};
      std::array<std::pair<double,Duration>,10> tried{};
      std::size_t triedCount=0;
      for (int iteration = 0; iteration < 10; ++iteration) {
        const double trialTwa =
            trueWindAngleDegrees(resolved.snapshot.wind.velocity, trialHeading);
        const Tack nextTack =
            tackFor(trialHeading, resolved.snapshot.wind.velocity);
        const Duration penalty =
            transitionPenalty(request, from, candidate.mode, nextTack,
                              candidate.sailPlan, trialTwa);
        // An initial VMG estimate can be too long even when evolving current
        // permits arrival inside the window. Refine from the window boundary
        // instead of treating that estimate as proof of infeasibility.
        if (refineBoundedTrial && penalty < maximumDuration)
          trialMoving=std::min(trialMoving,maximumDuration-penalty);
        if (trialMoving <= Duration::zero() ||
            trialMoving + penalty > maximumDuration)
          break;
        if (refineBoundedTrial) {
          const auto trial=std::pair{trialHeading,trialMoving};
          if (std::find(tried.begin(),tried.begin()+triedCount,trial)!=
              tried.begin()+triedCount)break;
          tried[triedCount++]=trial;
        }
        RoutingStatus ignoredFailure = RoutingStatus::Complete;
        auto replay = integrateMotion(
            request, environment, performanceModel, from, trialHeading,
            candidate, from.time + penalty, trialMoving,
            // Destination connections are sparse and are the first complete
            // routes offered to the independent one-minute validator. Match
            // that cadence here so a five-minute sample cannot conceal a
            // short hard wind-angle or weather-limit violation and force an
            // otherwise avoidable recovery search.
            Duration{std::chrono::minutes{1}}, diagnostics, &ignoredFailure);
        if (!replay) break;
        const double miss = distanceNm(replay->end, target);
        if (miss <= 0.01) {
          accepted = std::move(replay);
          acceptedPenalty = penalty;
          acceptedTack = nextTack;
          break;
        }
        const double achievedDistance = distanceNm(from.position, replay->end);
        if (!std::isfinite(achievedDistance) || achievedDistance <= 0.01) break;
        const double achievedBearing =
            initialBearingDegrees(from.position, replay->end);
        trialHeading =
            normalizeHeading(trialHeading - angularDifferenceDegrees(
                                                achievedBearing, groundCourse));
        const double scaledSeconds = static_cast<double>(trialMoving.count()) *
                                     distance / achievedDistance;
        trialMoving = Duration{static_cast<std::int64_t>(
            std::max(1.0, std::round(scaledSeconds)))};
      }
      if (!accepted) continue;
      const Duration total = trialMoving + acceptedPenalty;
      const double fuel = accepted->fuelLitres;
      const Duration addedMotor =
          isMotor(candidate.mode) ? trialMoving : Duration{};
      if (!withinPropulsionLimits(request, from, addedMotor, fuel)) continue;
      const double groundSpeed =
          distance /
          (std::chrono::duration<double>(trialMoving).count() / 3600.0);
      const Vector2 groundVelocity =
          speedDirectionToVector(groundSpeed, groundCourse);
      Node node = from;
  node.motionChecked = false;
      node.position = target;
      node.time = from.time + total;
      node.incomingHeading = trialHeading;
      node.tack = acceptedTack;
      node.mode = candidate.mode;
      node.role = candidate.role;
      node.profileIdentity = candidate.profileIdentity;
      node.sailPlan = candidate.sailPlan;
      node.modeDuration = candidate.mode == from.mode
                              ? from.modeDuration + trialMoving
                              : trialMoving;
      node.motorDuration += addedMotor;
      node.fuel += fuel;
      node.risk += accepted->risk;
      node.manoeuvres +=
          (candidate.mode != from.mode) +
          (from.tack != Tack::Unknown && from.tack != acceptedTack);
      node.incomingLeg = buildLeg(
          request, from, resolved, candidate, trialHeading, groundVelocity,
          target, total, acceptedTack, trialMoving,
          Duration{std::chrono::minutes{1}});
      node.incomingLeg.speedThroughWaterKnots =
          accepted->averageSpeedThroughWaterKnots;
      node.incomingLeg.estimatedFuelLitres = fuel;
      node.incomingMotionSegments = accepted->segments;
      if (nodeMotionForbidden(request, environment, node, diagnostics))
        continue;
      if (!best || stateCost(request, node) < stateCost(request, *best))
        best = std::move(node);
    }
  }
  return best;
}

Duration directConnectionWindow(const RoutingRequest& request, const Node& from,
                                Duration stageMinimum) {
  const auto routeDeadline =
      request.departure + request.limits.maximumRouteDuration;
  if (from.time >= routeDeadline) return Duration::zero();

  // A direct approach is attempted only inside the caller's bounded arrival
  // envelope. Do not constrain it to two or three *refined* search steps: a
  // slow point of sail, an adverse current, or a manoeuvre penalty can make a
  // valid final 2--3 NM leg take longer. Two hours is nevertheless a strict
  // cap so an infeasible straight approach does not churn through many GRIB
  // frames when the correct answer is another tack in the graph.
  return std::min(
      std::chrono::duration_cast<Duration>(routeDeadline - from.time),
      std::max(stageMinimum, Duration{std::chrono::hours{2}}));
}

std::vector<Node> propagate(const RoutingRequest& request,
                            const RoutingEnvironment& environment,
                            const VesselPerformanceModel& performanceModel,
                            const Node& from, double heading, Duration step,
                            RoutingDiagnostics& diagnostics,
                            Duration maximumIntegrationSlice,
                            RoutingStatus* dataFailure,
                            std::optional<ResolvedEnvironment>* fanWeather = nullptr,
                            Context* context = nullptr,
                            bool newtonProposal = false) {
  const bool reuse = fanWeather && fanWeather->has_value();
  const auto resolved = reuse ? **fanWeather : internal::resolveEnvironment(
      request, environment, from.position, from.time);
  if (reuse) ++context->diagnostics.initialWeatherReuses;
  else {
    ++diagnostics.weatherSamples;
    if (fanWeather) *fanWeather=resolved;
  }
  if (resolved.failureStatus != RoutingStatus::Complete) {
    if (dataFailure) *dataFailure = resolved.failureStatus;
    return {};
  }
  if (!hardEnvironmentConstraints(request, resolved.snapshot)) {
    ++diagnostics.constraintRejections;
    return {};
  }
  const double tws = vectorMagnitudeKnots(resolved.snapshot.wind.velocity);
  const double twa =
      trueWindAngleDegrees(resolved.snapshot.wind.velocity, heading);
  const auto performances = performanceModel.candidatesAt(
      from.position, from.time, tws, twa, resolved.snapshot.waves, from.mode,
      from.modeDuration);
  std::vector<Node> result;
  for (const auto& performance : performances) {
    if (!hardMotionConstraints(request, resolved.snapshot, heading,
                               performance, performanceModel, from.position, from.time)) {
      ++diagnostics.constraintRejections;
      continue;
    }
    const Tack nextTack = tackFor(heading, resolved.snapshot.wind.velocity);
    const Duration penalty = transitionPenalty(
        request, from, performance.mode, nextTack, performance.sailPlan, twa);
    if (penalty >= step) continue;
    const Duration moving = step - penalty;
    // Every heading starts at exactly the same point and UTC instant.
    // Reuse only that immutable forecast sample, never a spatial/time bucket
    // or a preceding midpoint. Manoeuvre penalties require a fresh sample.
    const auto* initialResolved = fanWeather && penalty==Duration::zero()
        ? &resolved : nullptr;
    if (initialResolved) ++context->diagnostics.initialWeatherReuses;
    std::optional<MotionReplay> replay;
    if (newtonProposal) {
      const auto water = speedDirectionToVector(
          performance.speedThroughWaterKnots, heading);
      const Vector2 ground{
          water.eastKnots + resolved.snapshot.current.velocity.eastKnots,
          water.northKnots + resolved.snapshot.current.velocity.northKnots};
      const auto speed = vectorMagnitudeKnots(ground);
      if (!std::isfinite(speed) || speed <= 0.05) continue;
      const double hours = std::chrono::duration<double>(moving).count() / 3600.0;
      const auto end = destinationPoint(
          from.position, vectorDirectionToDegrees(ground), speed * hours);
      replay.emplace();
      replay->end = end;
      replay->averageSpeedThroughWaterKnots = performance.speedThroughWaterKnots;
      replay->fuelLitres = performance.fuelLitresPerHour * hours;
      replay->segments.push_back({from.position, end, from.time + penalty});
    } else {
      replay = integrateMotion(request, environment, performanceModel, from,
                               heading, performance, from.time + penalty,
                               moving, maximumIntegrationSlice, diagnostics,
                               dataFailure, initialResolved);
    }
    if (!replay) continue;
    const GeoPoint end = replay->end;
    if (std::abs(end.latitude) > request.constraints.maximumLatitudeDegrees)
      continue;
    if (distanceNm(request.start, end) >
        request.limits.maximumExplorationDistanceNm)
      continue;
    const double fuel = replay->fuelLitres;
    const Duration addedMotor = isMotor(performance.mode) ? moving : Duration{};
    if (!withinPropulsionLimits(request, from, addedMotor, fuel)) {
      ++diagnostics.propulsionRejections;
      continue;
    }
    Node node = from;
  node.motionChecked = false;
    node.position = end;
    node.time = from.time + step;
    node.incomingHeading = heading;
    node.tack = nextTack;
    node.mode = performance.mode;
    node.role = performance.role;
    node.profileIdentity = performance.profileIdentity;
    node.sailPlan = performance.sailPlan;
    node.modeDuration =
        performance.mode == from.mode ? from.modeDuration + moving : moving;
    node.motorDuration += addedMotor;
    node.fuel += fuel;
    node.risk += replay->risk;
    node.manoeuvres += (performance.mode != from.mode) +
                       (from.tack != Tack::Unknown && from.tack != nextTack);
    const double groundSpeed =
        distanceNm(from.position, end) /
        (std::chrono::duration<double>(moving).count() / 3600.0);
    const Vector2 ground = speedDirectionToVector(
        groundSpeed, initialBearingDegrees(from.position, end));
    node.incomingLeg = buildLeg(request, from, resolved, performance, heading,
                                ground, end, step, nextTack, moving,
                                maximumIntegrationSlice);
    node.incomingLeg.speedThroughWaterKnots =
        replay->averageSpeedThroughWaterKnots;
    node.incomingLeg.estimatedFuelLitres = fuel;
    node.incomingMotionSegments = replay->segments;
    result.push_back(std::move(node));
  }
  return result;
}

using CellKey = std::tuple<int, int, int, int, int, int, int,
                           std::string, std::int64_t, bool>;

struct CellKeyHash {
  std::size_t operator()(const CellKey& key) const noexcept {
    std::size_t value = 0;
    std::apply(
        [&](const auto&... fields) {
          ((value ^= std::hash<std::decay_t<decltype(fields)>>{}(fields) + 0x9e3779b9U + (value << 6U) +
                     (value >> 2U)),
           ...);
        },
        key);
    return value;
  }
};

CellKey stateCell(const RoutingRequest& request, const Node& node, double cellNm,
                  double headingTolerance, bool preserveContinuation = false) {
  const double latScale = 60.0 / std::max(0.1, cellNm);
  const double lonScale = 60.0 *
                          std::max(0.1, std::cos(node.position.latitude *
                                                 std::numbers::pi / 180.0)) /
                          std::max(0.1, cellNm);
  return {static_cast<int>(std::floor(node.position.latitude * latScale)),
          static_cast<int>(std::floor(
              normalizeLongitude(node.position.longitude) * lonScale)),
          static_cast<int>(node.tack), static_cast<int>(node.mode),
          static_cast<int>(std::floor(node.incomingHeading /
                                      std::max(1.0, headingTolerance))),
          preserveContinuation ? static_cast<int>(node.role) : 0,
          preserveContinuation ? node.sailPlan : 0,
          preserveContinuation ? node.profileIdentity : std::string{},
          preserveContinuation && node.mode != PropulsionMode::Sail
              ? std::max<std::int64_t>(0,
                    (request.vessel.propulsion.minimumMotorRun-node.modeDuration).count())
              : 0,
          preserveContinuation && node.departureEgressActive};
}

double orderedDistance(const RoutingRequest& request, GeoPoint point) {
  return request.departureGuide ? request.departureGuide->remainingNm(point)
                                : distanceNm(point, request.destination);
}

double searchBearing(const RoutingRequest& request, GeoPoint point) {
  if (request.departureGuide)
    if (const auto heading = request.departureGuide->heading(point)) return *heading;
  return initialBearingDegrees(point, request.destination);
}

std::vector<Node> pruneLayer(const RoutingRequest& request,
                             const RoutingEnvironment& environment,
                             std::vector<Node> candidates, unsigned labelCap,
                             RoutingDiagnostics& diagnostics, Context& context) {
  std::unordered_map<CellKey, std::vector<Node>, CellKeyHash> cells;
  for (auto& candidate : candidates)
    cells[stateCell(request, candidate, request.options.spatialCellNm,
                    request.options.dominanceHeadingToleranceDegrees,
                    context.sanity() && context.options.preserveContinuationState)]
        .push_back(std::move(candidate));
  std::vector<Node> retained;
  for (auto& [key, labels] : cells) {
    (void)key;
    std::stable_sort(
        labels.begin(), labels.end(), [&](const Node& a, const Node& b) {
          const auto score = [&](const Node& node) {
            return std::tuple{stateCost(request, node),
                              node.fuel,
                              node.risk,
                              node.motorDuration.count(),
                              node.manoeuvres,
                              orderedDistance(request, node.position),
                              node.position.latitude,
                              node.position.longitude};
          };
          return score(a) < score(b);
        });
    std::vector<Node> pareto;
    std::vector<Node> lineageAlternatives;
    std::set<std::size_t> deferredPredecessors;
    for (auto& label : labels) {
      const bool dominated =
          std::any_of(pareto.begin(), pareto.end(), [&](const Node& other) {
            return other.fuel <=
                       label.fuel + request.options.epsilonDominance &&
                   other.risk <=
                       label.risk + request.options.epsilonDominance &&
                   other.motorDuration <= label.motorDuration &&
                   stateCost(request, other) <=
                       stateCost(request, label) +
                           request.options.epsilonDominance;
          });
      if (dominated) {
        if (context.options.detailedTrace)
          context.emit("prune", "cell_deferred", "cell resources/cost; lineage rescue remains possible",
              label.position, label.time, diagnostics, label.predecessor);
        ++diagnostics.pruned.dominated;
        // A locally cheaper state can become a dead end after a later wind,
        // tide, tack or coastal constraint. Preserve one bounded alternative
        // from a different predecessor lineage so temporary optimality cannot
        // collapse the entire cell to a single ancestry.
        if (lineageAlternatives.size() < labelCap &&
            deferredPredecessors.insert(label.predecessor).second)
          lineageAlternatives.push_back(std::move(label));
        continue;
      }
      // Semantic chart queries are materially more expensive than weather and
      // polar integration.  Apply them only after a candidate has survived
      // deterministic spatial/Pareto pruning, but before it can enter a
      // frontier.  Existing safe labels are the only labels allowed to
      // dominate here, so an unsafe candidate can never hide a safe one.
      if (nodeMotionForbidden(request, environment, label, diagnostics, &context)) {
        if (context.options.detailedTrace)
          context.emit("prune", "motion_rejected", "incoming motion constraint",
              label.position,label.time,diagnostics,label.predecessor);
        continue;
      }
      pareto.push_back(std::move(label));
    }
    if (pareto.size() < labelCap && !lineageAlternatives.empty()) {
      std::set<std::size_t> representedPredecessors;
      for (const auto& label : pareto)
        representedPredecessors.insert(label.predecessor);
      for (auto& alternative : lineageAlternatives) {
        if (pareto.size() >= labelCap) break;
        if (representedPredecessors.contains(alternative.predecessor))
          continue;
        if (nodeMotionForbidden(request, environment, alternative, diagnostics, &context))
          continue;
        representedPredecessors.insert(alternative.predecessor);
        pareto.push_back(std::move(alternative));
      }
    }
    if (pareto.size() > labelCap) {
      if (context.options.detailedTrace)
        for (std::size_t i=labelCap;i<pareto.size();++i)
          context.emit("prune","cell_cap_excluded","cell label work cap",
              pareto[i].position,pareto[i].time,diagnostics,pareto[i].predecessor);
      diagnostics.pruned.cellLabelCap += pareto.size() - labelCap;
      pareto.resize(labelCap);
    }
    for (auto& label : pareto) retained.push_back(std::move(label));
  }
  std::stable_sort(
      retained.begin(), retained.end(), [&](const Node& a, const Node& b) {
        return std::tuple{orderedDistance(request, a.position),
                          stateCost(request, a), a.position.latitude,
                          a.position.longitude, a.incomingHeading} <
               std::tuple{orderedDistance(request, b.position),
                          stateCost(request, b), b.position.latitude,
                          b.position.longitude, b.incomingHeading};
      });
  // An isochrone is an outer reachability frontier, not the complete interior
  // of every heading-expanded cell. Retain a deterministic, sector-balanced
  // subset while keeping tack and propulsion labels in separate buckets.
  const std::size_t nominalFrontierCap =
      std::max<std::size_t>(128, static_cast<std::size_t>(labelCap) * 64U);
  // A short coastal passage does not need ocean-scale interior density. Keep
  // at least two deterministic representatives across the roughly 120
  // three-degree sectors/tack/mode buckets, while avoiding 600+ parents each
  // spawning a full heading fan on every hourly layer.
  const std::size_t frontierCap =
      distanceNm(request.start, request.destination) <= 200.0
          ? std::min<std::size_t>(nominalFrontierCap, 256U)
          : nominalFrontierCap;
  if (retained.size() > frontierCap) {
    using Sector = std::tuple<int, int, int>;
    std::map<Sector, std::vector<Node>> sectors;
    const double sectorDegrees =
        std::max(3.0, request.options.headingStepDegrees / 2.0);
    for (auto& node : retained) {
      const int sector = static_cast<int>(std::floor(
          initialBearingDegrees(request.start, node.position) / sectorDegrees));
      sectors[{sector, static_cast<int>(node.tack),
               static_cast<int>(node.mode)}]
          .push_back(std::move(node));
    }
    std::vector<Node> balanced;
    std::map<Sector,std::size_t> kept;
    balanced.reserve(frontierCap);
    for (std::size_t rank = 0; balanced.size() < frontierCap; ++rank) {
      bool added = false;
      for (auto& [key, labels] : sectors) {
        (void)key;
        if (rank < labels.size()) {
          balanced.push_back(std::move(labels[rank]));
          ++kept[key];
          added = true;
          if (balanced.size() == frontierCap) break;
        }
      }
      if (!added) break;
    }
    if (context.options.detailedTrace)
      for (const auto& [key,labels] : sectors)
        for (std::size_t i=kept[key];i<labels.size();++i)
          context.emit("prune","sector_cap_excluded","frontier work cap",
              labels[i].position,labels[i].time,diagnostics,labels[i].predecessor);
    diagnostics.pruned.cellLabelCap += retained.size() - balanced.size();
    retained = std::move(balanced);
    std::stable_sort(
        retained.begin(), retained.end(), [&](const Node& a, const Node& b) {
          return std::tuple{orderedDistance(request, a.position),
                            stateCost(request, a), a.position.latitude,
                            a.position.longitude, a.incomingHeading} <
                 std::tuple{orderedDistance(request, b.position),
                            stateCost(request, b), b.position.latitude,
                            b.position.longitude, b.incomingHeading};
        });
  }
  return retained;
}

std::vector<GeoPoint> inspectionLineage(const std::vector<Node>& nodes,
                                        std::size_t index) {
  std::vector<GeoPoint> reversed;
  reversed.reserve(64);
  while (index != std::numeric_limits<std::size_t>::max()) {
    reversed.push_back(nodes[index].position);
    index = nodes[index].predecessor;
  }
  std::reverse(reversed.begin(), reversed.end());
  return reversed;
}

IsochroneLayer buildIsochroneLayer(const RoutingRequest& request,
                                   const RoutingEnvironment& environment,
                                   const std::vector<Node>& nodes,
                                   const std::vector<std::size_t>& retained,
                                   double headingStep) {
  IsochroneLayer visual;
  if (retained.empty()) return visual;
  visual.time = nodes[retained.front()].time;

  struct Representative {
    double bearing{};
    double range{};
    std::size_t node{};
  };
  const double sectorDegrees = std::clamp(headingStep / 2.0, 2.0, 10.0);
  std::map<int, Representative> outer;
  for (const std::size_t index : retained) {
    const GeoPoint point = nodes[index].position;
    const double bearing = initialBearingDegrees(request.start, point);
    const double range = distanceNm(request.start, point);
    const int sector = static_cast<int>(std::floor(bearing / sectorDegrees));
    auto [entry, inserted] =
        outer.try_emplace(sector, Representative{bearing, range, index});
    if (!inserted &&
        std::tie(range, bearing, point.latitude, point.longitude, index) >
            std::tie(entry->second.range, entry->second.bearing,
                     nodes[entry->second.node].position.latitude,
                     nodes[entry->second.node].position.longitude,
                     entry->second.node))
      entry->second = {bearing, range, index};
  }
  std::vector<Representative> representatives;
  representatives.reserve(outer.size());
  for (const auto& [sector, representative] : outer) {
    (void)sector;
    representatives.push_back(representative);
  }
  std::stable_sort(
      representatives.begin(), representatives.end(),
      [&](const Representative& a, const Representative& b) {
        const GeoPoint pa = nodes[a.node].position;
        const GeoPoint pb = nodes[b.node].position;
        return std::tie(a.bearing, a.range, pa.latitude, pa.longitude, a.node) <
               std::tie(b.bearing, b.range, pb.latitude, pb.longitude, b.node);
      });
  // Exact lineages are useful for route-to-cursor inspection, but retaining
  // one full predecessor chain for every fine contour sector grows
  // quadratically with route duration. Forty-eight evenly spaced traces per
  // layer preserve an inspection resolution finer than the UI cursor while
  // bounding memory on long ocean passages and small navigation computers.
  constexpr std::size_t kMaximumInspectionTracesPerLayer = 48;
  const std::size_t traceStride = std::max<std::size_t>(
      1, (representatives.size() + kMaximumInspectionTracesPerLayer - 1) /
             kMaximumInspectionTracesPerLayer);
  for (std::size_t index = 0; index < representatives.size();
       index += traceStride) {
    const auto& representative = representatives[index];
    const GeoPoint endpoint = nodes[representative.node].position;
    visual.traces.push_back(
        {endpoint, inspectionLineage(nodes, representative.node)});
  }
  if (representatives.size() < 2) return visual;

  const auto edgeIsDefensible = [&](std::size_t from, std::size_t to) {
    const Representative& a = representatives[from];
    const Representative& b = representatives[to];
    double gap = b.bearing - a.bearing;
    if (gap < 0.0) gap += 360.0;
    if (gap > std::max(25.0, sectorDegrees * 3.25)) return false;
    const GeoPoint start = nodes[a.node].position;
    const GeoPoint end = nodes[b.node].position;
    const double expectedArc =
        std::max(a.range, b.range) * gap * std::numbers::pi / 180.0;
    const double maximumChord =
        std::max(request.options.spatialCellNm * 4.0,
                 expectedArc * 3.0 + request.options.spatialCellNm * 2.0);
    if (distanceNm(start, end) > maximumChord) return false;
    return !environment.landAndBoundaries ||
           !environment.landAndBoundaries->visualizationSegmentForbidden(
               start, end, request.constraints.landSafetyMarginNm);
  };

  std::vector<bool> connected(representatives.size());
  bool allConnected = true;
  std::size_t firstBreak = 0;
  for (std::size_t i = 0; i < representatives.size(); ++i) {
    connected[i] = edgeIsDefensible(i, (i + 1) % representatives.size());
    if (!connected[i]) {
      allConnected = false;
      firstBreak = i;
    }
  }
  if (allConnected) {
    IsochroneContour contour;
    contour.closed = true;
    for (const auto& representative : representatives)
      contour.points.push_back(nodes[representative.node].position);
    visual.contours.push_back(std::move(contour));
  } else {
    IsochroneContour contour;
    std::size_t current = (firstBreak + 1) % representatives.size();
    for (std::size_t count = 0; count < representatives.size(); ++count) {
      contour.points.push_back(nodes[representatives[current].node].position);
      if (count + 1 < representatives.size() && !connected[current]) {
        if (contour.points.size() >= 2)
          visual.contours.push_back(std::move(contour));
        contour = {};
      }
      current = (current + 1) % representatives.size();
    }
    if (contour.points.size() >= 2)
      visual.contours.push_back(std::move(contour));
  }
  if (!visual.contours.empty()) {
    const auto largest = std::max_element(
        visual.contours.begin(), visual.contours.end(),
        [](const IsochroneContour& a, const IsochroneContour& b) {
          return a.points.size() < b.points.size();
        });
    visual.frontier = largest->points;
  }
  return visual;
}

SearchArtifacts forwardSearch(const RoutingRequest& request,
                              const RoutingEnvironment& environment,
                              const VesselPerformanceModel& performance,
                              double headingStep, Duration step,
                              unsigned labelCap, bool allowCompletion,
                              unsigned attempt, unsigned totalAttempts,
                              bool refineIntegration,
                              std::uint64_t endpointGeneratedStateCeiling,
                              std::uint64_t forwardGeneratedStateCeiling,
                              std::uint64_t arrivalGeneratedStateReserve,
                              RoutingDiagnostics& diagnostics, Context& context) {
  context.attempt=attempt;
  SearchArtifacts result;
  RoutingPreviewPublisher preview(request);
  WorkProgress workerProgress;
  Node initial;
  initial.position = request.start;
  initial.time = request.departure;
  if (environment.landAndBoundaries &&
      request.constraints.landSafetyMarginNm > 0.0) {
    initial.departureEgressActive =
        environment.landAndBoundaries->distanceToForbiddenNm(request.start) +
            1e-6 <
        request.constraints.landSafetyMarginNm;
  }
  result.nodes.push_back(std::move(initial));
  result.retained.push_back(0);
  const auto deadline = request.departure + request.limits.maximumRouteDuration;
  unsigned layer = 0;
  unsigned stalledApproachLayers = 0;
  unsigned stalledCoastalLayers = 0;
  unsigned landGuidedLayersThisSearch = 0;
  const std::uint64_t landGuidedGeneratedAtSearchStart =
      diagnostics.landGuidedGeneratedStates;
  constexpr unsigned kMaximumLandGuidedLayersPerSearch = 8;
  const std::uint64_t landGuidedGeneratedAllowance = std::min<std::uint64_t>(
      50000U, std::max<std::uint64_t>(4096U,
                                     forwardGeneratedStateCeiling / 10U));
  double lastCoastalProgressNm = std::numeric_limits<double>::infinity();
  double lastApproachProgressNm = std::numeric_limits<double>::infinity();
  RoutingStatus dataFailure = RoutingStatus::Complete;
  const double focusedCorridorCoreWidthNm =
      request.options.graphCorridorWidthNm;
  // Preserve a sparse fringe for routes which initially need to turn away
  // from the destination around a coastal obstruction.  Keeping the fringe
  // sparse is important: every survivor otherwise incurs an authoritative
  // chart/depth query before ordinary layer pruning can reject it.
  const double focusedCorridorWidthNm =
      context.sanity() && context.diagnostics.useMotionFringe
          ? focusedCorridorCoreWidthNm : focusedCorridorCoreWidthNm * 1.5;
  constexpr std::size_t kDetourFringeCandidatesPerSide = 128;
  const bool focusForwardBeforeGraphRecovery =
      request.options.useGraphFallback &&
      (!context.sanity() || context.options.focusForwardCorridor) &&
      std::isfinite(focusedCorridorWidthNm) && focusedCorridorWidthNm > 0.0;
  if (focusForwardBeforeGraphRecovery) {
    diagnostics.stageStopReasons.push_back(
        "forward isochrone focused corridor: full core " +
        graphCorridorDescription(focusedCorridorCoreWidthNm) +
        (context.sanity() && context.diagnostics.useMotionFringe
            ? ", fringe derived from each layer's integrated lateral motion"
            : ", sparse detour fringe to " + graphCorridorDescription(focusedCorridorWidthNm)) +
        "; wider states deferred to progressive graph recovery");
  }
  while (!result.retained.empty() &&
         result.nodes[result.retained.front()].time < deadline) {
    if (request.cancellation.cancelled()) {
      result.failure = RoutingStatus::Cancelled;
      result.reason = "routing cancelled";
      return result;
    }
    const auto landRejectionsBeforeLayer = diagnostics.landRejections;
    const auto corridorPrunedBeforeLayer = diagnostics.pruned.outsideCorridor;
    std::vector<Node> candidates;
    std::vector<Node> directCandidates;
    constexpr std::size_t kMaximumDirectCandidates = 8;
    // A chart-authorised departure can legitimately start inside the configured
    // shoreline stand-off (for example at a harbour entrance). Use the finest
    // configured angular resolution and a locally shortened first step so a
    // narrow, curved safe egress is not lost merely because the normal offshore
    // fan straddles or over-shoots it. Subsequent layers return to the
    // attempt's normal resolution; refining an entire long passage grows the
    // frontier needlessly.
    bool coastalDepartureEgress = false;
    if (environment.landAndBoundaries &&
        request.constraints.landSafetyMarginNm > 0.0) {
      coastalDepartureEgress = std::any_of(
          result.retained.begin(), result.retained.end(),
          [&](std::size_t index) {
            return result.nodes[index].departureEgressActive;
          });
    }
    const double layerHeadingStep =
        coastalDepartureEgress ||
                (layer == 0 && environment.landAndBoundaries)
            ? std::min(headingStep, request.options.refinedHeadingStepDegrees)
            : headingStep;
    Duration layerStep = step;
    if (coastalDepartureEgress) {
      // This safety-critical endpoint cadence is not an optional offshore
      // search refinement. Use the authoritative minimum even when ordinary
      // adaptive time stepping is disabled.
      layerStep = request.options.minimumTimeStep;
    } else if (request.options.adaptiveTimeStep) {
      if (layer < 3 && environment.landAndBoundaries) {
        // Preserve a fine, curved departure fan for long configured offshore
        // steps. One shortened layer can still be followed immediately by an
        // hour-long chord across a nearby headland; three half-hour-or-finer
        // layers clear the local coastal topology before returning to the
        // user's efficient offshore cadence.
        layerStep =
            std::max(request.options.minimumTimeStep,
                     std::min(step / 2, Duration{std::chrono::minutes{30}}));
      } else {
        const auto nearest = std::min_element(
            result.retained.begin(), result.retained.end(),
            [&](std::size_t a, std::size_t b) {
              return distanceNm(result.nodes[a].position, request.destination) <
                     distanceNm(result.nodes[b].position, request.destination);
            });
        const double nearestNm =
            distanceNm(result.nodes[*nearest].position, request.destination);
        const double approachRadiusNm = std::max(
            request.options.destinationToleranceNm * 4.0,
            std::chrono::duration<double>(step).count() / 3600.0 * 10.0);
        if (nearestNm <= approachRadiusNm)
          layerStep = request.options.minimumTimeStep;
      }
    }
    if (context.sanity())
      layerStep=std::min(layerStep,std::chrono::duration_cast<Duration>(
          deadline-result.nodes[result.retained.front()].time));
    // Inspect the retained layer for complete connections before spending
    // any more of its generated-state budget. Otherwise a later, incomplete
    // predecessor can exhaust that budget and discard an already found
    // connection. Keep the same bounded alternatives for independent replay.
    for (const std::size_t index : result.retained) {
      const Node& from = result.nodes[index];
      const double remaining = distanceNm(from.position, request.destination);
      diagnostics.closestApproachNm =
          std::min(diagnostics.closestApproachNm, remaining);
      if (allowCompletion &&
          remaining <=
              std::max(request.options.destinationToleranceNm,
                       static_cast<double>(step.count()) / 3600.0 * 20.0)) {
        if (auto direct = directConnection(
                request, environment, performance, from,
                directConnectionWindow(request, from, layerStep * 2),
                diagnostics, context.sanity() && context.options.refineBoundedConnections)) {
          direct->predecessor = index;
          directCandidates.push_back(std::move(*direct));
          if (directCandidates.size() >= kMaximumDirectCandidates) break;
        }
      }
    }
    if (!directCandidates.empty()) {
      std::stable_sort(
          directCandidates.begin(), directCandidates.end(),
          [&](const Node& a, const Node& b) {
            return std::tuple{stateCost(request, a), a.time, a.predecessor} <
                   std::tuple{stateCost(request, b), b.time, b.predecessor};
          });
      result.alternativeSolutions.reserve(directCandidates.size());
      for (auto& direct : directCandidates) {
        result.nodes.push_back(std::move(direct));
        result.alternativeSolutions.push_back(result.nodes.size() - 1);
      }
      result.solution = result.alternativeSolutions.front();
      return result;
    }
    const auto finishGeneratedArrival = [&]() {
      if (!allowCompletion || candidates.empty()) return false;
      // A stage limit can interrupt a layer after a useful arrival state has
      // already been generated. Check a bounded set of these states before
      // discarding the layer. This does not generate more search states or
      // borrow from another stage; every returned route still undergoes the
      // ordinary independent validation.
      std::vector<std::size_t> order;
      order.reserve(candidates.size());
      for (std::size_t i = 0; i < candidates.size(); ++i) order.push_back(i);
      const auto rank = [&](std::size_t i) {
        return std::tuple{orderedDistance(request, candidates[i].position),
                          stateCost(request, candidates[i]), i};
      };
      const auto count = std::min<std::size_t>(64, order.size());
      std::partial_sort(order.begin(), order.begin() + count, order.end(),
                        [&](std::size_t a, std::size_t b) {
                          return rank(a) < rank(b);
                        });
      std::vector<std::pair<Node, Node>> arrivals;
      for (std::size_t n = 0; n < count; ++n) {
        if (request.cancellation.cancelled()) break;
        Node& from = candidates[order[n]];
        if (distanceNm(from.position, request.destination) >
            std::max(request.options.destinationToleranceNm,
                     static_cast<double>(step.count()) / 3600.0 * 20.0))
          break;
        if (from.time >= deadline ||
            nodeMotionForbidden(request, environment, from, diagnostics))
          continue;
        auto direct = directConnection(
            request, environment, performance, from,
            directConnectionWindow(request, from, layerStep * 2), diagnostics,
            context.sanity() && context.options.refineBoundedConnections);
        if (!direct) continue;
        if (result.nodes.size() >= request.limits.maximumRetainedStates ||
            request.limits.maximumRetainedStates - result.nodes.size() <
                2 * (arrivals.size() + 1))
          break;
        arrivals.emplace_back(std::move(from), std::move(*direct));
        if (arrivals.size() >= kMaximumDirectCandidates) break;
      }
      if (arrivals.empty()) return false;
      std::stable_sort(arrivals.begin(), arrivals.end(),
                       [&](const auto& a, const auto& b) {
                         const auto& x = a.second;
                         const auto& y = b.second;
                         return std::tuple{stateCost(request, x), x.time,
                                           a.first.predecessor} <
                                std::tuple{stateCost(request, y), y.time,
                                           b.first.predecessor};
                       });
      // Keep final connections contiguous and last, just like ordinary
      // completions, so a rejected replay removes every completion node.
      for (auto& arrival : arrivals) {
        arrival.second.predecessor = result.nodes.size();
        result.nodes.push_back(std::move(arrival.first));
        ++diagnostics.retainedStates;
      }
      for (auto& arrival : arrivals) {
        result.alternativeSolutions.push_back(result.nodes.size());
        result.nodes.push_back(std::move(arrival.second));
      }
      result.solution = result.alternativeSolutions.front();
      diagnostics.stageStopReasons.push_back(
          "forward budget boundary: checking an already generated arrival");
      return true;
    };
    const auto extendArrivalSearch = [&]() {
      if (!allowCompletion || coastalDepartureEgress ||
          arrivalGeneratedStateReserve == 0)
        return false;
      const double radius = std::max(
          request.options.destinationToleranceNm * 4.0,
          std::min(30.0, distanceNm(request.start, request.destination) * .1));
      if (!std::any_of(result.retained.begin(), result.retained.end(),
                       [&](std::size_t i) {
                         return distanceNm(result.nodes[i].position,
                                            request.destination) <= radius;
                       }))
        return false;
      const auto remainingTotal = request.limits.maximumGeneratedStates -
          std::min(request.limits.maximumGeneratedStates,
                   diagnostics.coastalEndpointGeneratedStates);
      const auto available = remainingTotal > forwardGeneratedStateCeiling
          ? remainingTotal - forwardGeneratedStateCeiling : 0;
      const auto extra = std::min(arrivalGeneratedStateReserve, available);
      if (extra == 0) return false;
      forwardGeneratedStateCeiling += extra;
      arrivalGeneratedStateReserve = 0;
      diagnostics.stageStopReasons.push_back(
          "near arrival: using up to " + std::to_string(extra) +
          " generated states from the separate arrival allowance");
      return true;
    };
    for (const std::size_t index : result.retained) {
      const Node& from = result.nodes[index];
      const std::size_t candidatesBefore = candidates.size();
      const double bearing =
          searchBearing(request, from.position);
      std::optional<ResolvedEnvironment> fanWeather;
      const auto fanHeadings = headings(layerHeadingStep, bearing,
          request.options.adaptiveHeadings, request.options.refinedHeadingStepDegrees,
          request.options.maximumSearchAngleDegrees);
      const Duration integrationSlice{coastalDepartureEgress || refineIntegration
          ? std::chrono::minutes{5} : std::chrono::minutes{15}};
      struct Expansion {
        std::vector<Node> nodes;
        RoutingDiagnostics diagnostics;
        professional_policy::Diagnostics policy;
        RoutingStatus failure{RoutingStatus::Complete};
      };
      const bool parallel = environment.parallelFor && fanHeadings.size() >= 16 &&
          (!environment.canParallelize || environment.canParallelize());
      std::vector<Expansion> expanded(parallel ? fanHeadings.size() : 0);
      if (parallel) environment.parallelFor(fanHeadings.size(),
          [&](std::size_t h, const RoutingEnvironment& lane) {
            if (request.cancellation.cancelled()) return;
            auto& out = expanded[h];
            Context local{context.options, out.policy, context.effort,
                          context.attempt, context.began};
            std::optional<ResolvedEnvironment> weather;
            out.nodes = propagate(request, lane, *lane.performance, from,
                fanHeadings[h], layerStep, out.diagnostics, integrationSlice,
                &out.failure, context.sanity() ? &weather : nullptr, &local);
          });
      for (std::size_t h = 0; h < fanHeadings.size(); ++h) {
        workerProgress.tick(request, RoutingProgressStage::ForwardIsochrone,
                            diagnostics, attempt, totalAttempts);
        std::vector<Node> nodes;
        if (parallel) {
          auto& out = expanded[h];
          internal::mergeEvaluationDiagnostics(diagnostics, out.diagnostics);
          context.diagnostics.initialWeatherReuses += out.policy.initialWeatherReuses;
          if (out.failure != RoutingStatus::Complete) dataFailure = out.failure;
          nodes = std::move(out.nodes);
        } else {
          nodes = propagate(request, environment, performance, from, fanHeadings[h],
              layerStep, diagnostics, integrationSlice, &dataFailure,
              context.sanity() ? &fanWeather : nullptr, &context);
        }
        for (auto& next : nodes) {
          const std::uint64_t ordinaryForwardGenerated =
              diagnostics.generatedStates -
              diagnostics.coastalEndpointGeneratedStates;
          const bool totalLimitReached =
              diagnostics.generatedStates >= request.limits.maximumGeneratedStates;
          if (totalLimitReached || (coastalDepartureEgress &&
               diagnostics.coastalEndpointGeneratedStates >=
                   endpointGeneratedStateCeiling) ||
              (!coastalDepartureEgress &&
               ordinaryForwardGenerated >= forwardGeneratedStateCeiling)) {
            if (finishGeneratedArrival()) return result;
            if (totalLimitReached || !extendArrivalSearch()) {
              result.failure = RoutingStatus::ResourceLimitReached;
              result.reason = totalLimitReached
                  ? "maximum generated states reached during forward search"
                  : coastalDepartureEgress
                                  ? "coastal endpoint generated-state budget "
                                    "reached"
                                  : "forward-stage generated-state budget "
                                    "reached; preserving recovery capacity";
              result.resourceLimited = true;
              diagnostics.resourceLimitEvents.push_back(result.reason);
              return result;
            }
          }
          ++diagnostics.generatedStates;
          if (coastalDepartureEgress)
            ++diagnostics.coastalEndpointGeneratedStates;
          if ((diagnostics.generatedStates & 8191U) == 0U)
            reportProgress(request, RoutingProgressStage::ForwardIsochrone,
                           diagnostics, attempt, totalAttempts);
          next.predecessor = index;
          candidates.push_back(std::move(next));
        }
      }
      if (candidates.size() == candidatesBefore) {
        if (auto waiting = waitInPlace(request, environment, from, layerStep,
                                       diagnostics)) {
          const std::uint64_t ordinaryForwardGenerated =
              diagnostics.generatedStates -
              diagnostics.coastalEndpointGeneratedStates;
          const bool totalLimitReached =
              diagnostics.generatedStates >= request.limits.maximumGeneratedStates;
          if (totalLimitReached || (coastalDepartureEgress &&
               diagnostics.coastalEndpointGeneratedStates >=
                   endpointGeneratedStateCeiling) ||
              (!coastalDepartureEgress &&
               ordinaryForwardGenerated >= forwardGeneratedStateCeiling)) {
            if (finishGeneratedArrival()) return result;
            if (totalLimitReached || !extendArrivalSearch()) {
              result.failure = RoutingStatus::ResourceLimitReached;
              result.reason = totalLimitReached
                  ? "maximum generated states reached during forward search"
                  : coastalDepartureEgress
                                  ? "coastal endpoint generated-state budget "
                                    "reached"
                                  : "forward-stage generated-state budget "
                                    "reached; preserving recovery capacity";
              result.resourceLimited = true;
              diagnostics.resourceLimitEvents.push_back(result.reason);
              return result;
            }
          }
          ++diagnostics.generatedStates;
          if (coastalDepartureEgress)
            ++diagnostics.coastalEndpointGeneratedStates;
          waiting->predecessor = index;
          candidates.push_back(std::move(*waiting));
        }
      }
    }
    if (focusForwardBeforeGraphRecovery) {
      double layerCorridorWidthNm = focusedCorridorWidthNm;
      if (context.sanity() && context.diagnostics.useMotionFringe) {
        double lateralMotionNm = 0;
        for (const auto& candidate : candidates) {
          const double before = crossTrackDistanceNm(request.start, request.destination,
              result.nodes[candidate.predecessor].position);
          const double after = crossTrackDistanceNm(request.start, request.destination,
              candidate.position);
          if (std::isfinite(before) && std::isfinite(after))
            lateralMotionNm = std::max(lateralMotionNm, std::abs(after-before));
        }
        layerCorridorWidthNm += lateralMotionNm;
      }
      std::vector<Node> coreCandidates;
      std::vector<Node> portFringeCandidates;
      std::vector<Node> starboardFringeCandidates;
      coreCandidates.reserve(candidates.size());
      for (auto& candidate : candidates) {
        const double crossTrack = crossTrackDistanceNm(
            request.start, request.destination, candidate.position);
        // Record the actual weather/polar/current motion footprint before the
        // corridor discards it. This is a search hint, not a claim of chart
        // clearance: retained labels and delivered routes still need the
        // authoritative segment/depth checks and chronological replay.
        if (context.sanity() && context.options.adaptiveCorridor &&
            std::isfinite(crossTrack) &&
            std::abs(crossTrack) > layerCorridorWidthNm)
          context.diagnostics.deferredCrossTrackNm = std::max(
              context.diagnostics.deferredCrossTrackNm, std::abs(crossTrack));
        if (std::abs(crossTrack) <= focusedCorridorCoreWidthNm) {
          coreCandidates.push_back(std::move(candidate));
        } else if (std::abs(crossTrack) <= layerCorridorWidthNm) {
          (crossTrack < 0.0 ? portFringeCandidates
                            : starboardFringeCandidates)
              .push_back(std::move(candidate));
        } else if (context.options.detailedTrace) {
          context.emit("prune","corridor_excluded","outside forward envelope",
              candidate.position,candidate.time,diagnostics,candidate.predecessor);
        }
      }
      const auto retainBestFringe = [&](std::vector<Node>& fringe) {
        std::stable_sort(fringe.begin(), fringe.end(),
                         [&](const Node& a, const Node& b) {
                           return std::tuple{
                                      orderedDistance(request, a.position),
                                      stateCost(request, a), a.predecessor} <
                                  std::tuple{
                                      orderedDistance(request, b.position),
                                      stateCost(request, b), b.predecessor};
                         });
        if (context.sanity() && context.options.refillSafeFringe) {
          std::vector<Node> safe;
          safe.reserve(std::min(fringe.size(), kDetourFringeCandidatesPerSide));
          for (auto& candidate : fringe) {
            ++context.diagnostics.fringeChecked;
            if (nodeMotionForbidden(request, environment, candidate, diagnostics, &context)) {
              ++context.diagnostics.fringeRejected;
              if (context.options.detailedTrace)
                context.emit("forward", "fringe_reject", "motion constraint",
                    candidate.position, candidate.time, diagnostics, candidate.predecessor);
              continue;
            }
            safe.push_back(std::move(candidate));
            if (safe.size() == kDetourFringeCandidatesPerSide) break;
          }
          fringe = std::move(safe);
        } else if (fringe.size() > kDetourFringeCandidatesPerSide) {
          if (context.options.detailedTrace)
            for (std::size_t i=kDetourFringeCandidatesPerSide;i<fringe.size();++i)
              context.emit("prune","fringe_quota_excluded","fringe work cap before motion check",
                  fringe[i].position,fringe[i].time,diagnostics,fringe[i].predecessor);
          // The fringe quota is also a geometric exclusion, even when the
          // candidate lies inside the nominal envelope. Preserve its motion
          // footprint for an independent restart; do not pay for a chart
          // query simply to learn where capped alternatives were dropped.
          if (context.sanity() && context.options.adaptiveCorridor) {
            for (std::size_t i=kDetourFringeCandidatesPerSide;i<fringe.size();++i) {
              const double extent=std::abs(crossTrackDistanceNm(request.start,
                  request.destination,fringe[i].position));
              if (std::isfinite(extent))
                context.diagnostics.deferredCrossTrackNm=std::max(
                    context.diagnostics.deferredCrossTrackNm,extent);
            }
          }
          fringe.resize(kDetourFringeCandidatesPerSide);
        }
      };
      retainBestFringe(portFringeCandidates);
      retainBestFringe(starboardFringeCandidates);
      const std::size_t before = candidates.size();
      candidates.clear();
      candidates.reserve(coreCandidates.size() + portFringeCandidates.size() +
                         starboardFringeCandidates.size());
      std::move(coreCandidates.begin(), coreCandidates.end(),
                std::back_inserter(candidates));
      std::move(portFringeCandidates.begin(), portFringeCandidates.end(),
                std::back_inserter(candidates));
      std::move(starboardFringeCandidates.begin(),
                starboardFringeCandidates.end(),
                std::back_inserter(candidates));
      diagnostics.pruned.outsideCorridor += before - candidates.size();
    }
    auto retainedNodes = pruneLayer(request, environment, std::move(candidates),
                                    labelCap, diagnostics, context);
    // A long offshore step can leave a perfectly usable coastal frontier with
    // every heading rejected: each chord cuts the same headland or island even
    // though shorter motions can follow the water around either side. Treat
    // those land rejections as information. Before declaring the layer
    // collapsed, repeat only this failed layer at the authoritative minimum
    // time step and with the refined full heading fan. The ordinary result is
    // therefore untouched whenever it can advance, while a bounded coastal
    // recovery retains both port and starboard ways around the obstruction.
    if (retainedNodes.empty() && environment.landAndBoundaries &&
        environment.landAndBoundaries->supportsLandRejectionGuidance() &&
        layerStep > request.options.minimumTimeStep &&
        landGuidedLayersThisSearch < kMaximumLandGuidedLayersPerSearch &&
        diagnostics.landGuidedGeneratedStates -
                landGuidedGeneratedAtSearchStart <
            landGuidedGeneratedAllowance &&
        diagnostics.landRejections > landRejectionsBeforeLayer &&
        dataFailure == RoutingStatus::Complete) {
      std::vector<Node> landGuidedCandidates;
      bool generatedLimitReached = false;
      for (const std::size_t index : result.retained) {
        if (generatedLimitReached) break;
        const Node& from = result.nodes[index];
        const double bearing =
            searchBearing(request, from.position);
        std::optional<ResolvedEnvironment> fanWeather;
        for (double heading : headings(
                 request.options.refinedHeadingStepDegrees, bearing,
                 request.options.adaptiveHeadings,
                 request.options.refinedHeadingStepDegrees,
                 request.options.maximumSearchAngleDegrees)) {
          if (generatedLimitReached) break;
          workerProgress.tick(request,
                              RoutingProgressStage::ForwardIsochrone,
                              diagnostics, attempt, totalAttempts);
          for (auto& next : propagate(
                   request, environment, performance, from, heading,
                   request.options.minimumTimeStep, diagnostics,
                   Duration{std::chrono::minutes{5}}, &dataFailure,
                   context.sanity()?&fanWeather:nullptr, &context)) {
            const std::uint64_t ordinaryForwardGenerated =
                diagnostics.generatedStates -
                diagnostics.coastalEndpointGeneratedStates;
            if (diagnostics.generatedStates >=
                    request.limits.maximumGeneratedStates ||
                diagnostics.landGuidedGeneratedStates -
                        landGuidedGeneratedAtSearchStart >=
                    landGuidedGeneratedAllowance ||
                (coastalDepartureEgress &&
                 diagnostics.coastalEndpointGeneratedStates >=
                     endpointGeneratedStateCeiling) ||
                (!coastalDepartureEgress &&
                 ordinaryForwardGenerated >= forwardGeneratedStateCeiling)) {
              generatedLimitReached = true;
              break;
            }
            ++diagnostics.generatedStates;
            ++diagnostics.landGuidedGeneratedStates;
            if (coastalDepartureEgress)
              ++diagnostics.coastalEndpointGeneratedStates;
            next.predecessor = index;
            landGuidedCandidates.push_back(std::move(next));
          }
        }
      }
      if (!landGuidedCandidates.empty()) {
        retainedNodes = pruneLayer(request, environment,
                                   std::move(landGuidedCandidates), labelCap,
                                   diagnostics, context);
        if (!retainedNodes.empty()) {
          ++diagnostics.landGuidedRecoveryLayers;
          ++landGuidedLayersThisSearch;
          for (const Node& retained : retainedNodes) {
            const double side = crossTrackDistanceNm(
                request.start, request.destination, retained.position);
            if (side < -1e-6)
              ++diagnostics.landGuidedPortStates;
            else if (side > 1e-6)
              ++diagnostics.landGuidedStarboardStates;
          }
          diagnostics.stageStopReasons.push_back(
              "land-guided coastal recovery retained " +
              std::to_string(retainedNodes.size()) +
              " states after the ordinary layer was rejected; step=" +
              std::to_string(request.options.minimumTimeStep.count()) +
              " seconds, both obstacle sides eligible");
        }
      }
    }
    if (coastalDepartureEgress && environment.landAndBoundaries) {
      const auto clearedStandOff = [&](const Node& candidate) {
        return !candidate.departureEgressActive;
      };
      // Once at least one safe family has cleared the coastal stand-off, do
      // not let slower lineages which remain inside it hold the entire route
      // at endpoint cadence. Preserve every cleared family and hand those
      // states to the ordinary offshore isochrone together.
      if (std::any_of(retainedNodes.begin(), retainedNodes.end(),
                      clearedStandOff))
        std::erase_if(retainedNodes,
                      [&](const Node& candidate) {
                        return !clearedStandOff(candidate);
                      });
    }
    result.retained.clear();
    for (auto& node : retainedNodes) {
      if (result.nodes.size() >= request.limits.maximumRetainedStates) {
        result.failure = RoutingStatus::ResourceLimitReached;
        result.reason = "maximum retained states reached";
        result.resourceLimited = true;
        diagnostics.resourceLimitEvents.push_back(result.reason);
        return result;
      }
      result.nodes.push_back(std::move(node));
      result.retained.push_back(result.nodes.size() - 1);
      ++diagnostics.retainedStates;
      if (context.options.detailedTrace)
        context.emit("forward", "retain", "frontier label",
            result.nodes.back().position, result.nodes.back().time, diagnostics,
            result.nodes.back().predecessor, result.nodes.size()-1);
    }
    if (!result.retained.empty())
      result.isochrones.push_back(buildIsochroneLayer(
          request, environment, result.nodes, result.retained, headingStep));
    if (!result.isochrones.empty())
      preview.publish([&] { return PreviewFromLayer(result.isochrones.back()); });
    if (!result.retained.empty()) {
      constexpr std::size_t kRecoveryFrontierHistory = 8;
      result.recoveryFrontiers.push_back(result.retained);
      if (result.recoveryFrontiers.size() > kRecoveryFrontierHistory)
        result.recoveryFrontiers.erase(result.recoveryFrontiers.begin());
    }
    reportProgress(request, RoutingProgressStage::ForwardIsochrone, diagnostics,
                   attempt, totalAttempts);
    if (!result.retained.empty() && request.options.adaptiveTimeStep &&
        (request.options.useReverseRecovery ||
         request.options.useGraphFallback)) {
      double layerClosestNm = std::numeric_limits<double>::infinity();
      for (const std::size_t index : result.retained)
        layerClosestNm = std::min(
            layerClosestNm,
            distanceNm(result.nodes[index].position, request.destination));
      // On an ocean passage an early continental obstruction is far outside
      // the final-approach radius. Detect repeated *obstructed* stagnation in
      // the initial narrow corridor (four obstructed layers), rather than
      // spending the entire forward budget waiting against the same coast. Calm open water and the wider
      // retry keep their original temporal exploration and waiting behavior.
      const double widerWidth = std::min(
          request.options.maximumGraphCorridorWidthNm,
          std::clamp(distanceNm(request.start, request.destination) * 0.25,
                     40.0, 200.0));
      if (request.options.useWideForwardRecovery &&
          distanceNm(request.start, request.destination) > 400.0 &&
          focusForwardBeforeGraphRecovery &&
          focusedCorridorCoreWidthNm + 1e-6 < widerWidth) {
        if (layerClosestNm < lastCoastalProgressNm - 0.5) {
          lastCoastalProgressNm = layerClosestNm;
          stalledCoastalLayers = 0;
        } else if (diagnostics.landRejections > landRejectionsBeforeLayer &&
                   diagnostics.pruned.outsideCorridor > corridorPrunedBeforeLayer) {
          ++stalledCoastalLayers;
        } else {
          stalledCoastalLayers = 0;
        }
        if (stalledCoastalLayers >= 4) {
          result.failure = RoutingStatus::SearchIncomplete;
          result.reason = "coastal corridor progress stalled";
          result.coastalCorridorStalled = true;
          return result;
        }
      }
      // A difficult coastal route can become topologically stalled well
      // outside the small final-connection radius. Continuing the same
      // forward fan at ever finer resolution then repeats millions of
      // equivalent weather and chart checks before recovery is allowed to
      // start. Once the frontier is in the final 30% of the passage, eight
      // consecutive layers without meaningful progress are enough useful
      // forward context for bounded recovery. This does not reject the
      // frontier: it hands retained chart-safe states to reverse recovery and
      // then graph fallback.
      const double approachRadiusNm =
          std::max({request.options.destinationToleranceNm * 4.0,
                    std::chrono::duration<double>(step).count() / 3600.0 * 10.0,
                    distanceNm(request.start, request.destination) * 0.30});
      if (layerClosestNm <= approachRadiusNm) {
        const double meaningfulProgressNm =
            std::max(0.5, request.options.destinationToleranceNm * 0.5);
        if (layerClosestNm < lastApproachProgressNm - meaningfulProgressNm) {
          lastApproachProgressNm = layerClosestNm;
          stalledApproachLayers = 0;
        } else {
          ++stalledApproachLayers;
        }
        if (stalledApproachLayers >= 8) {
          result.failure = RoutingStatus::SearchIncomplete;
          result.reason =
              "destination convergence stalled; escalating to recovery";
          result.convergenceStalled = true;
          return result;
        }
      }
    }
    context.emit("forward", "layer", std::to_string(layer),
        result.retained.empty() ? request.start : result.nodes[result.retained.front()].position,
        result.retained.empty() ? request.departure : result.nodes[result.retained.front()].time,
        diagnostics);
    ++layer;
    if (!allowCompletion && (diagnostics.closestApproachNm <=
                                 request.options.destinationToleranceNm * 3.0 ||
                             layer >= 48)) {
      result.reason =
          "forward completion deliberately withheld for recovery test";
      return result;
    }
  }
  if (!result.retained.empty() && result.nodes[result.retained.front()].time >= deadline)
    request.notePassageDurationBoundary();
  if (dataFailure != RoutingStatus::Complete) {
    result.failure = dataFailure;
    result.reason = "environmental coverage ended during search";
  } else {
    result.failure = RoutingStatus::NoFeasibleRoute;
    result.reason = result.retained.empty() ? "forward frontier collapsed"
                                            : "maximum route duration reached";
  }
  return result;
}

std::vector<RouteLeg> reconstruct(const SearchArtifacts& search,
                                  std::size_t solution) {
  std::vector<RouteLeg> reversed;
  for (std::size_t index = solution;
       index != std::numeric_limits<std::size_t>::max();) {
    const Node& node = search.nodes[index];
    if (node.predecessor == std::numeric_limits<std::size_t>::max()) break;
    reversed.push_back(node.incomingLeg);
    index = node.predecessor;
  }
  std::reverse(reversed.begin(), reversed.end());
  return reversed;
}

void captureSearchPartials(const RoutingRequest& request,
                          const SearchArtifacts& search, const std::string& stage,
                          PartialRoutePhase phase) {
  if (!request.partials || request.cancellation.cancelled()) return;
  for (const auto& node : search.nodes) {
    if (node.predecessor == std::numeric_limits<std::size_t>::max()) continue;
    const auto index = static_cast<std::size_t>(&node - search.nodes.data());
    request.partials->offer(node.position, node.time,
        stage + " / " + std::to_string(request.options.routingEffortPercent) + "%", [&] {
          std::vector<RouteLeg> legs;
          std::size_t bytes = sizeof(PartialRouteTrace);
          for (auto i = index; i != std::numeric_limits<std::size_t>::max();) {
            const auto& n = search.nodes[i];
            if (n.predecessor == std::numeric_limits<std::size_t>::max()) break;
            // Bound the transient copy too. The existing arena remains the
            // solver's responsibility; optional retention cannot duplicate it.
            bytes += sizeof(RouteLeg) + n.incomingLeg.profileIdentity.capacity();
            for (const auto* source : {&n.incomingLeg.windSource, &n.incomingLeg.currentSource,
                                      &n.incomingLeg.waveSource, &n.incomingLeg.waves.metadata})
              bytes += source->datasetIdentity.capacity() + source->modelIdentity.capacity() + source->fallbackReason.capacity();
            if (bytes > request.partials->byteBudget()) return PartialRouteTrace{};
            legs.push_back(n.incomingLeg);
            i = n.predecessor;
          }
          std::reverse(legs.begin(), legs.end());
          return FreezePartialLegs(std::move(legs));
        }, phase);
  }
}

std::vector<std::size_t> reconstructNodeIndices(const SearchArtifacts& search,
                                                std::size_t solution) {
  std::vector<std::size_t> reversed;
  for (std::size_t index = solution;
       index != std::numeric_limits<std::size_t>::max();) {
    const Node& node = search.nodes[index];
    if (node.predecessor == std::numeric_limits<std::size_t>::max()) break;
    reversed.push_back(index);
    index = node.predecessor;
  }
  std::reverse(reversed.begin(), reversed.end());
  return reversed;
}

std::vector<std::size_t> diverseFrontierRecoveryCandidates(
    const RoutingRequest& request, const SearchArtifacts& search,
    std::size_t maximumCandidates);

std::optional<std::pair<SearchArtifacts, std::size_t>> reverseRecovery(
    const RoutingRequest& request, const RoutingEnvironment& environment,
    const VesselPerformanceModel& performance, SearchArtifacts search,
    RoutingDiagnostics& diagnostics, Context& context) {
  RoutingPreviewPublisher preview(request);
  diagnostics.stagesAttempted.push_back(SolverPath::ReverseRecovery);
  ++diagnostics.reverseLayers;
  const std::uint64_t configuredCandidateLimit =
      request.limits.maximumReverseCandidates;
  const std::uint64_t legacyCandidateLimit =
      static_cast<std::uint64_t>(request.options.reverseLayers) * 64U;
  const std::uint64_t boundedCandidateLimit =
      configuredCandidateLimit > 0 ? configuredCandidateLimit
                                   : legacyCandidateLimit;
  const std::size_t reverseCandidateLimit = static_cast<std::size_t>(
      std::min<std::uint64_t>(boundedCandidateLimit,
                              std::numeric_limits<std::size_t>::max()));
  std::vector<std::size_t> nearestCandidates;
  nearestCandidates.reserve(search.nodes.size());
  for (std::size_t i = 1; i < search.nodes.size(); ++i)
    nearestCandidates.push_back(i);
  std::stable_sort(nearestCandidates.begin(), nearestCandidates.end(),
                   [&](std::size_t a, std::size_t b) {
                     return std::tuple{
                                distanceNm(search.nodes[a].position,
                                           request.destination),
                                -search.nodes[a]
                                     .time.time_since_epoch()
                                     .count(),
                                a} <
                            std::tuple{
                                distanceNm(search.nodes[b].position,
                                           request.destination),
                                -search.nodes[b]
                                     .time.time_since_epoch()
                                     .count(),
                                b};
                   });
  // Monotonic extension of the established reverse recovery: never displace
  // the complete legacy nearest-state quota when a higher resource policy
  // asks for lineage diversity. Additional candidates are drawn from distinct
  // recent-frontier sectors and ancestries.
  const std::size_t nearestQuota = static_cast<std::size_t>(
      std::min<std::uint64_t>(legacyCandidateLimit, reverseCandidateLimit));
  if (nearestCandidates.size() > nearestQuota)
    nearestCandidates.resize(nearestQuota);
  std::vector<std::size_t> candidates = std::move(nearestCandidates);
  std::set<std::size_t> admitted(candidates.begin(), candidates.end());
  for (const std::size_t diverse : diverseFrontierRecoveryCandidates(
           request, search, reverseCandidateLimit)) {
    if (candidates.size() >= reverseCandidateLimit) break;
    if (admitted.insert(diverse).second) candidates.push_back(diverse);
  }
  bool bridgeBudgetReported = false;
  const auto bridgeBudgetExhausted = [&]() {
    if (request.limits.maximumReverseBridgeAttempts == 0 ||
        diagnostics.reverseCandidateBridges <
            request.limits.maximumReverseBridgeAttempts)
      return false;
    if (!bridgeBudgetReported) {
      diagnostics.stageStopReasons.push_back(
          "reverse bridge integration budget exhausted after " +
          std::to_string(diagnostics.reverseCandidateBridges) +
          " chronological attempts");
      bridgeBudgetReported = true;
    }
    return true;
  };

  std::vector<GeoPoint> approaches;
  const std::array<double, 3> approachRadii{
      std::max(2.0, request.options.destinationToleranceNm * 2.0), 5.0, 10.0};
  for (const double radiusNm : approachRadii) {
    ++diagnostics.reverseLayers;
    for (int bearing = 0; bearing < 360; bearing += 10) {
      const GeoPoint point = destinationPoint(
          request.destination, static_cast<double>(bearing), radiusNm);
      if (std::abs(point.latitude) > request.constraints.maximumLatitudeDegrees)
        continue;
      if (environment.landAndBoundaries &&
          (environment.landAndBoundaries->pointForbidden(point) ||
           environment.landAndBoundaries->segmentFromKnownSafeForbidden(
               point, request.destination, searchLandMarginNm(request))))
        continue;
      approaches.push_back(point);
    }
  }
  // Replay a seed only when it produces a complete bridge. An invalid
  // chronological prefix invalidates all bridges from that seed, but must
  // not terminate recovery from the remaining independent lineages.
  std::map<std::size_t, bool> validPrefixes;
  const auto prefixValid = [&](std::size_t index) {
    if (!context.sanity()) return true;
    if (const auto it=validPrefixes.find(index); it!=validPrefixes.end())
      return it->second;
    const auto validation=RouteValidator{}.validatePrefix(request, environment,
        performance, reconstruct(search,index), &diagnostics);
    diagnostics.validationSamples+=validation.samples;
    validPrefixes[index]=validation.passed;
    if (!validation.passed) {
      ++context.diagnostics.reversePrefixRejections;
      context.emit("reverse", "reject-prefix", validation.failureReason,
          search.nodes[index].position, search.nodes[index].time, diagnostics,
          search.nodes[index].predecessor, index);
    }
    return validation.passed;
  };
  const auto bridgeValid = [&](std::size_t solution) {
    if (!context.sanity()) return true;
    const auto validation=RouteValidator{}.validate(request, environment,
        performance, reconstruct(search,solution), &diagnostics);
    diagnostics.validationSamples+=validation.samples;
    if (!validation.passed)
      context.emit("reverse", "reject-bridge", validation.failureReason,
          search.nodes[solution].position, search.nodes[solution].time,
          diagnostics, search.nodes[solution].predecessor, solution);
    return validation.passed;
  };
  const auto bridgeWindow = [&](const Node& from) {
    if (!context.sanity()) return request.options.reverseHorizon;
    return std::min(request.options.reverseHorizon,
        std::max(Duration::zero(),std::chrono::duration_cast<Duration>(
            request.departure+request.limits.maximumRouteDuration-from.time)));
  };
  for (std::size_t index : candidates) {
    if (request.cancellation.cancelled()) return {};
    if (context.sanity() && bridgeWindow(search.nodes[index])<=Duration::zero())continue;
    if (bridgeBudgetExhausted()) return {};
    preview.publish([&] {
      RoutingPreview view;
      view.stage = RoutingProgressStage::ReverseRecovery;
      view.time = search.nodes[index].time;
      view.frontier.push_back(search.nodes[index].position);
      for (auto id = index; id != std::numeric_limits<std::size_t>::max() && view.path.size() < RoutingPreviewPublisher::maximumPathPoints; id = search.nodes[id].predecessor)
        view.path.push_back(search.nodes[id].position);
      std::reverse(view.path.begin(), view.path.end());
      return view;
    });
    context.emit("reverse", "seed", "destination approach bridge",
        search.nodes[index].position, search.nodes[index].time, diagnostics,
        search.nodes[index].predecessor, index);
    ++diagnostics.reverseNodes;
    if ((diagnostics.reverseNodes & 63U) == 0U)
      reportProgress(request, RoutingProgressStage::ReverseRecovery,
                     diagnostics);
    ++diagnostics.reverseCandidateBridges;
    if (auto bridge = directConnection(
            request, environment, performance, search.nodes[index],
            bridgeWindow(search.nodes[index]), diagnostics,
            context.sanity() && context.options.refineBoundedConnections)) {
      if (!prefixValid(index)) continue;
      bridge->predecessor = index;
      search.nodes.push_back(std::move(*bridge));
      const std::size_t solution = search.nodes.size() - 1;
      if (bridgeValid(solution)) return std::pair{std::move(search), solution};
      search.nodes.pop_back();
    }
    ++diagnostics.reverseRejectedBridges;
    diagnostics.reverseRejectionReasons.push_back(
        "candidate could not be replayed forward under dynamics or "
        "constraints");

    std::vector<GeoPoint> orderedApproaches = approaches;
    std::stable_sort(
        orderedApproaches.begin(), orderedApproaches.end(),
        [&](GeoPoint a, GeoPoint b) {
          return std::tuple{distanceNm(search.nodes[index].position, a) +
                                distanceNm(a, request.destination),
                            a.latitude, a.longitude} <
                 std::tuple{distanceNm(search.nodes[index].position, b) +
                                distanceNm(b, request.destination),
                            b.latitude, b.longitude};
        });
    for (const GeoPoint approach : orderedApproaches) {
      if (request.cancellation.cancelled()) return {};
      if (bridgeBudgetExhausted()) return {};
      ++diagnostics.reverseCandidateBridges;
      if (environment.landAndBoundaries &&
          environment.landAndBoundaries->segmentFromKnownSafeForbiddenAt(
              search.nodes[index].position, approach, search.nodes[index].time,
              searchLandMarginNm(request))) {
        ++diagnostics.reverseRejectedBridges;
        continue;
      }
      RoutingRequest approachRequest = request;
      approachRequest.destination = approach;
      auto first = directConnection(
          approachRequest, environment, performance, search.nodes[index],
          bridgeWindow(search.nodes[index]), diagnostics,
          context.sanity() && context.options.refineBoundedConnections);
      if (!first) {
        ++diagnostics.reverseRejectedBridges;
        continue;
      }
      auto second =
          directConnection(request, environment, performance, *first,
                           bridgeWindow(*first), diagnostics,
                           context.sanity() && context.options.refineBoundedConnections);
      if (!second) {
        ++diagnostics.reverseRejectedBridges;
        continue;
      }
      if (!prefixValid(index)) break;
      first->predecessor = index;
      const std::size_t firstIndex = search.nodes.size();
      second->predecessor = firstIndex;
      search.nodes.push_back(std::move(*first));
      search.nodes.push_back(std::move(*second));
      const std::size_t solution = search.nodes.size() - 1;
      if (bridgeValid(solution)) return std::pair{std::move(search), solution};
      search.nodes.resize(firstIndex);
    }
  }
  diagnostics.stageStopReasons.push_back(
      "reverse reachability found no reproducible bridge");
  return {};
}

std::size_t ancestorStepsBack(const SearchArtifacts& search, std::size_t index,
                              unsigned steps) {
  while (steps-- > 0 && index < search.nodes.size()) {
    const std::size_t predecessor = search.nodes[index].predecessor;
    if (predecessor == std::numeric_limits<std::size_t>::max()) break;
    index = predecessor;
  }
  return index;
}

std::vector<std::size_t> diverseFrontierRecoveryCandidates(
    const RoutingRequest& request, const SearchArtifacts& search,
    std::size_t maximumCandidates) {
  if (maximumCandidates == 0) return {};
  std::vector<std::vector<std::size_t>> frontiers =
      search.recoveryFrontiers;
  if (frontiers.empty() && !search.retained.empty())
    frontiers.push_back(search.retained);
  std::reverse(frontiers.begin(), frontiers.end());

  std::vector<std::vector<std::size_t>> orderedFrontiers;
  orderedFrontiers.reserve(frontiers.size());
  for (auto& frontier : frontiers) {
    using ArrivalSector = std::tuple<int, int, int>;
    std::map<ArrivalSector, std::vector<std::size_t>> sectors;
    for (const std::size_t index : frontier) {
      if (index == 0 || index >= search.nodes.size()) continue;
      const Node& node = search.nodes[index];
      const int sector = static_cast<int>(std::floor(
          initialBearingDegrees(request.destination, node.position) / 10.0));
      sectors[{sector, static_cast<int>(node.tack),
               static_cast<int>(node.mode)}]
          .push_back(index);
    }
    for (auto& [key, candidates] : sectors) {
      (void)key;
      std::stable_sort(
          candidates.begin(), candidates.end(),
          [&](std::size_t a, std::size_t b) {
            const Node& left = search.nodes[a];
            const Node& right = search.nodes[b];
            return std::tuple{
                       distanceNm(left.position, request.destination),
                       stateCost(request, left), left.time,
                       left.position.latitude, left.position.longitude, a} <
                   std::tuple{
                       distanceNm(right.position, request.destination),
                       stateCost(request, right), right.time,
                       right.position.latitude, right.position.longitude, b};
          });
    }
    std::vector<std::size_t> ordered;
    for (std::size_t rank = 0;; ++rank) {
      bool added = false;
      for (auto& [key, candidates] : sectors) {
        (void)key;
        if (rank < candidates.size()) {
          ordered.push_back(candidates[rank]);
          added = true;
        }
      }
      if (!added) break;
    }
    orderedFrontiers.push_back(std::move(ordered));
  }

  std::vector<std::size_t> selected;
  selected.reserve(maximumCandidates);
  std::set<std::size_t> seen;
  std::map<std::size_t, unsigned> ancestryUse;
  const auto admit = [&](std::size_t index,
                         std::vector<std::size_t>& destination) {
    if (!seen.insert(index).second) return;
    const std::size_t ancestry = ancestorStepsBack(search, index, 4);
    unsigned& use = ancestryUse[ancestry];
    if (use >= 2) return;
    ++use;
    destination.push_back(index);
  };

  for (const std::size_t preferred : search.preferredRecoverySeeds) {
    if (preferred > 0 && preferred < search.nodes.size())
      admit(preferred, selected);
    if (selected.size() >= maximumCandidates) return selected;
  }
  for (std::size_t rank = 0; selected.size() < maximumCandidates; ++rank) {
    bool added = false;
    for (const auto& frontier : orderedFrontiers) {
      if (rank >= frontier.size()) continue;
      const std::size_t before = selected.size();
      admit(frontier[rank], selected);
      added = added || selected.size() != before;
      if (selected.size() >= maximumCandidates) break;
    }
    if (!added) break;
  }
  return selected;
}

struct QueueEntry {
  double priority{};
  double cost{};
  double destinationDistanceNm{};
  std::uint64_t serial{};
  std::size_t node{};
};
struct QueueLater {
  bool operator()(const QueueEntry& a, const QueueEntry& b) const {
    // Distance is only a tie-breaker after the complete objective cost.  This
    // keeps Dijkstra/A* optimality intact while avoiding insertion-order
    // expansion of thousands of equal-time labels before a destination-side
    // label from that same cost layer.
    return std::tie(a.priority, a.cost, a.destinationDistanceNm, a.serial) >
           std::tie(b.priority, b.cost, b.destinationDistanceNm, b.serial);
  }
};

enum class GraphSearchKind { FrontierRecovery, GlobalFallback };

using GraphLabelKey = std::tuple<CellKey, std::int64_t, int>;

struct GraphLabelKeyHash {
  std::size_t operator()(const GraphLabelKey& key) const noexcept {
    std::size_t value = CellKeyHash{}(std::get<0>(key));
    value ^= std::hash<std::int64_t>{}(std::get<1>(key)) + 0x9e3779b9U +
             (value << 6U) + (value >> 2U);
    value ^= std::hash<int>{}(std::get<2>(key)) + 0x9e3779b9U + (value << 6U) +
             (value >> 2U);
    return value;
  }
};

SearchArtifacts graphSearch(const RoutingRequest& request,
                            const RoutingEnvironment& environment,
                            const VesselPerformanceModel& performance,
                            const SearchArtifacts* seed,
                            std::uint64_t generatedStateBudget,
                            std::uint64_t graphLabelBudget,
                            GraphSearchKind kind,
                            RoutingDiagnostics& diagnostics, Context& context) {
  generatedStateBudget = std::min(
      generatedStateBudget,
      request.limits.maximumGeneratedStates -
          std::min(request.limits.maximumGeneratedStates,
                   diagnostics.generatedStates));
  SearchArtifacts result;
  WorkProgress workerProgress;
  const bool improveGoals = context.sanity() &&
      (request.objective.kind == ObjectiveKind::Fastest ||
       request.objective.kind == ObjectiveKind::FastestUnderSafetyLimits ||
       request.objective.kind == ObjectiveKind::RobustFastest);
  const bool frontierRecovery = kind == GraphSearchKind::FrontierRecovery;
  const std::string stageName =
      frontierRecovery ? "frontier recovery" : "graph fallback";
  const RoutingProgressStage progressStage =
      frontierRecovery ? RoutingProgressStage::FrontierRecovery
                       : RoutingProgressStage::GraphFallback;
  std::priority_queue<QueueEntry, std::vector<QueueEntry>, QueueLater> open;
  std::unordered_map<GraphLabelKey, std::vector<std::size_t>, GraphLabelKeyHash>
      labels;
  std::unordered_map<GraphLabelKey, std::vector<Node>, GraphLabelKeyHash>
      deferredLabels;
  std::size_t deferredLabelCount{};
  std::uint64_t serial = 1;
  std::uint64_t graphLabelsThisSearch{};
  const Duration step = std::max(
      request.options.minimumTimeStep,
      std::min(request.options.timeStep, Duration{std::chrono::minutes{30}}));
  const std::vector<double> corridorWidths =
      graphCorridorSchedule(request.options);
  std::size_t corridorStage{};
  double activeCorridorWidthNm = corridorWidths.front();
  const std::uint64_t graphGeneratedStatesAtStart =
      diagnostics.generatedStates;
  const std::uint64_t graphGeneratedStateLimit =
      generatedStateBudget >
              std::numeric_limits<std::uint64_t>::max() -
                  graphGeneratedStatesAtStart
          ? std::numeric_limits<std::uint64_t>::max()
          : graphGeneratedStatesAtStart + generatedStateBudget;
  const auto stageBudgetNumerator = [&]() {
    if (corridorStage + 1 == corridorWidths.size()) return std::uint64_t{2};
    return static_cast<std::uint64_t>(corridorStage + 1);
  };
  const auto stageBudgetDenominator = [&]() {
    if (corridorStage + 1 == corridorWidths.size()) return std::uint64_t{2};
    return static_cast<std::uint64_t>(
        std::max<std::size_t>(2, 2 * (corridorWidths.size() - 1)));
  };
  const auto stageGeneratedStateCeiling = [&]() {
    return graphGeneratedStatesAtStart +
           generatedStateBudget * stageBudgetNumerator() /
               stageBudgetDenominator();
  };
  const auto stageGraphLabelCeiling = [&]() {
    return graphLabelBudget * stageBudgetNumerator() /
           stageBudgetDenominator();
  };
  diagnostics.graphCorridorWidthsNm.push_back(activeCorridorWidthNm);
  diagnostics.stageStopReasons.push_back(
      stageName + " corridor stage 1/" +
      std::to_string(corridorWidths.size()) + ": " +
      graphCorridorDescription(activeCorridorWidthNm));
  std::optional<double> localDestinationRadiusNm;
  std::optional<double> initialLocalDestinationRadiusNm;
  std::optional<TimePoint> localGraphDeadline;
  if (seed && seed->nodes.size() > 1) {
    result.nodes = seed->nodes;
    result.isochrones = seed->isochrones;
    // Only independently replayed candidate prefixes may seed graph recovery.
    // If no candidate leg survived replay, restart the graph at the known-safe
    // departure.  Certifying thousands of arbitrary retained forward lineages
    // here would rasterise the failed search fan before recovery even begins.
    std::vector<std::size_t> seedIndices;
    if (!seed->preferredRecoverySeeds.empty()) {
      seedIndices = seed->preferredRecoverySeeds;
      seedIndices.erase(std::remove_if(seedIndices.begin(), seedIndices.end(),
                                       [&](std::size_t index) {
                                         return index == 0 ||
                                                index >= result.nodes.size();
                                       }),
                        seedIndices.end());
      std::sort(seedIndices.begin(), seedIndices.end());
      seedIndices.erase(std::unique(seedIndices.begin(), seedIndices.end()),
                        seedIndices.end());
    } else {
      seedIndices.push_back(0);
    }
    std::stable_sort(
        seedIndices.begin(), seedIndices.end(),
        [&](std::size_t a, std::size_t b) {
          return std::tuple{
                     distanceNm(result.nodes[a].position, request.destination),
                     stateCost(request, result.nodes[a]), a} <
                 std::tuple{
                     distanceNm(result.nodes[b].position, request.destination),
                     stateCost(request, result.nodes[b]), b};
        });
    constexpr std::size_t kMaximumAcceptedSeeds = 256;
    if (seedIndices.size() > kMaximumAcceptedSeeds)
      seedIndices.resize(kMaximumAcceptedSeeds);
    const std::vector<std::size_t>& acceptedSeedIndices = seedIndices;
    diagnostics.stageStopReasons.push_back(
        seed->preferredRecoverySeeds.empty()
            ? stageName + " restarted from known-safe departure"
            : stageName + " admitted independently validated candidate "
              "prefixes only");
    const double closestSeedNm =
        distanceNm(result.nodes[acceptedSeedIndices.front()].position,
                   request.destination);
    localDestinationRadiusNm = std::max(20.0, closestSeedNm * 3.0);
    TimePoint latestSeedTime{};
    double closestAcceptedSeedNm = std::numeric_limits<double>::infinity();
    for (const std::size_t index : acceptedSeedIndices) {
      const Node& node = result.nodes[index];
      latestSeedTime = std::max(latestSeedTime, node.time);
      closestAcceptedSeedNm =
          std::min(closestAcceptedSeedNm,
                   distanceNm(node.position, request.destination));
      const double cost = stateCost(request, node);
      double heuristic = 0.0;
      if (request.options.heuristicMaximumSpeedKnots > 0.0)
        heuristic = distanceNm(node.position, request.destination) /
                    request.options.heuristicMaximumSpeedKnots * 3600.0;
      open.push({cost + heuristic, cost,
                 distanceNm(node.position, request.destination), serial++,
                 index});
      const auto elapsedBucket =
          std::chrono::duration_cast<Duration>(node.time - request.departure)
              .count() /
          std::max<std::int64_t>(1, step.count());
      labels[{stateCell(request, node, request.options.spatialCellNm / 2.0,
                        request.options.dominanceHeadingToleranceDegrees,
                        context.sanity() && context.options.preserveContinuationState),
              elapsedBucket, static_cast<int>(node.role)}]
          .push_back(index);
      ++diagnostics.graphLabels;
      ++graphLabelsThisSearch;
    }
    localGraphDeadline = latestSeedTime + request.options.reverseHorizon;
    initialLocalDestinationRadiusNm = localDestinationRadiusNm;
    diagnostics.stageStopReasons.push_back(
        stageName + " seeded from " +
        std::to_string(acceptedSeedIndices.size()) +
        " safe chronological prefixes; closest " +
        std::to_string(closestAcceptedSeedNm) + " NM");
  } else {
    Node initial;
    initial.position = request.start;
    initial.time = request.departure;
    if (environment.landAndBoundaries &&
        request.constraints.landSafetyMarginNm > 0.0) {
      initial.departureEgressActive =
          environment.landAndBoundaries->distanceToForbiddenNm(request.start) +
              1e-6 <
          request.constraints.landSafetyMarginNm;
    }
    result.nodes.push_back(std::move(initial));
    open.push({0.0, 0.0, distanceNm(request.start, request.destination), 0, 0});
  }
  RoutingStatus dataFailure = RoutingStatus::Complete;
  bool graphLabelLimitReached = false;
  bool deferredCapacityReached = false;
  const auto labelKey = [&](const Node& node) {
    const auto elapsedBucket =
        std::chrono::duration_cast<Duration>(node.time - request.departure)
            .count() /
        std::max<std::int64_t>(1, step.count());
    return GraphLabelKey{
        stateCell(request, node, request.options.spatialCellNm / 2.0,
                  request.options.dominanceHeadingToleranceDegrees,
                  context.sanity() && context.options.preserveContinuationState),
        elapsedBucket, static_cast<int>(node.role)};
  };
  const auto outsideActiveCorridor = [&](const Node& node) {
    if (localDestinationRadiusNm &&
        distanceNm(node.position, request.destination) >
            *localDestinationRadiusNm)
      return true;
    return std::isfinite(activeCorridorWidthNm) &&
           std::abs(crossTrackDistanceNm(request.start, request.destination,
                                         node.position)) >
               activeCorridorWidthNm;
  };
  const double maximumCorridorWidthNm = corridorWidths.back();
  const auto outsideMaximumCorridor = [&](const Node& node) {
    return std::isfinite(maximumCorridorWidthNm) &&
           std::abs(crossTrackDistanceNm(request.start, request.destination,
                                         node.position)) >
               maximumCorridorWidthNm;
  };
  const auto defer = [&](Node next) {
    if (outsideMaximumCorridor(next)) {
      ++diagnostics.pruned.outsideCorridor;
      return;
    }
    auto& candidates = deferredLabels[labelKey(next)];
    // Do not let an as-yet unvalidated deferred label dominate another one:
    // the cheaper label might later fail a chart-safety check while the other
    // is the only safe route around the obstruction. Bound all admitted and
    // deferred graph labels together instead.
    if (graphLabelsThisSearch + deferredLabelCount >=
        graphLabelBudget) {
      ++diagnostics.pruned.cellLabelCap;
      deferredCapacityReached = true;
      return;
    }
    candidates.push_back(std::move(next));
    ++deferredLabelCount;
  };
  std::function<void(Node)> admit;
  admit = [&](Node next) {
    if (outsideActiveCorridor(next)) {
      defer(std::move(next));
      return;
    }
    auto& cellLabels = labels[labelKey(next)];
    const bool dominated = std::any_of(
        cellLabels.begin(), cellLabels.end(), [&](std::size_t otherIndex) {
          const Node& other = result.nodes[otherIndex];
          return other.fuel <= next.fuel && other.risk <= next.risk &&
                 other.motorDuration <= next.motorDuration &&
                 stateCost(request, other) <= stateCost(request, next);
        });
    if (dominated) {
      ++diagnostics.pruned.dominated;
      return;
    }
    if (cellLabels.size() >= request.options.labelsPerCell) {
      ++diagnostics.pruned.cellLabelCap;
      return;
    }
    // Deferred labels have not yet incurred any expensive chart query.
    // Perform the complete constraint and chart-safety check only when their
    // corridor stage becomes active.
    if (nodeMotionForbidden(request, environment, next, diagnostics, &context)) return;
    if (graphLabelsThisSearch >= graphLabelBudget) {
      graphLabelLimitReached = true;
      return;
    }
    result.nodes.push_back(std::move(next));
    const std::size_t index = result.nodes.size() - 1;
    cellLabels.push_back(index);
    ++diagnostics.graphLabels;
    ++graphLabelsThisSearch;
    const double cost = stateCost(request, result.nodes[index]);
    double heuristic = 0.0;
    if (request.options.heuristicMaximumSpeedKnots > 0.0)
      heuristic =
          distanceNm(result.nodes[index].position, request.destination) /
          request.options.heuristicMaximumSpeedKnots * 3600.0;
    open.push({cost + heuristic, cost,
               orderedDistance(request, result.nodes[index].position),
               serial++, index});
  };
  GeoPoint closestExpanded = request.start;
  TimePoint closestExpandedTime = request.departure;
  double closestExpandedNm = distanceNm(request.start, request.destination);
  struct GraphSummary {
    std::function<void()> record;
    ~GraphSummary() noexcept {
      // Optional diagnostics must not turn resource exhaustion into terminate.
      try { record(); } catch (...) {}
    }
  } summary{[&] {
    std::ostringstream detail;
    detail << stageName << " final search state: corridor="
           << graphCorridorDescription(activeCorridorWidthNm)
           << " queued=" << open.size() << " deferred=" << deferredLabelCount
           << " admitted=" << graphLabelsThisSearch
           << " generated="
           << diagnostics.generatedStates - graphGeneratedStatesAtStart
           << " closest=(" << closestExpanded.latitude << ","
           << closestExpanded.longitude << ") remaining_nm=" << closestExpandedNm
           << " elapsed_s=" << (closestExpandedTime - request.departure).count();
    diagnostics.stageStopReasons.push_back(detail.str());
  }};
  const auto widenCorridor = [&]() {
    if (corridorStage + 1 >= corridorWidths.size() ||
        deferredLabelCount == 0)
      return false;
    const double previousWidth = activeCorridorWidthNm;
    ++corridorStage;
    activeCorridorWidthNm = corridorWidths[corridorStage];
    const bool finalStage = corridorStage + 1 == corridorWidths.size();
    if (finalStage) {
      // The seed-local radius was only an accelerator. It must not become an
      // undocumented geometric restriction on the final graph stage.
      localDestinationRadiusNm.reset();
    } else if (initialLocalDestinationRadiusNm) {
      const double initialWidth = std::max(1.0, corridorWidths.front());
      localDestinationRadiusNm =
          *initialLocalDestinationRadiusNm *
          std::max(1.0, activeCorridorWidthNm / initialWidth);
    }

    std::vector<Node> ready;
    for (auto it = deferredLabels.begin(); it != deferredLabels.end();) {
      std::vector<Node> remaining;
      for (auto& node : it->second) {
        if (outsideActiveCorridor(node)) {
          remaining.push_back(std::move(node));
        } else {
          ready.push_back(std::move(node));
          --deferredLabelCount;
        }
      }
      if (remaining.empty()) {
        it = deferredLabels.erase(it);
      } else {
        it->second = std::move(remaining);
        ++it;
      }
    }
    std::stable_sort(ready.begin(), ready.end(), [&](const Node& a,
                                                     const Node& b) {
      return std::tuple{a.time, stateCost(request, a), a.position.latitude,
                        a.position.longitude, a.predecessor} <
             std::tuple{b.time, stateCost(request, b), b.position.latitude,
                        b.position.longitude, b.predecessor};
    });
    diagnostics.graphCorridorWidthsNm.push_back(activeCorridorWidthNm);
    diagnostics.stageStopReasons.push_back(
        stageName + " widened corridor after exhaustion from " +
        graphCorridorDescription(previousWidth) + " to " +
        graphCorridorDescription(activeCorridorWidthNm) + "; activating " +
        std::to_string(ready.size()) + " deferred labels");
    for (auto& node : ready) admit(std::move(node));
    reportProgress(request, progressStage, diagnostics,
                   static_cast<unsigned>(corridorStage + 1),
                   static_cast<unsigned>(corridorWidths.size()));
    return true;
  };

  RoutingPreviewPublisher graphPreview(request);
  std::uint64_t graphPreviewChecks = 0;
  while (true) {
    if (request.cancellation.cancelled()) {
      result.solution.reset();
      result.failure = RoutingStatus::Cancelled;
      result.reason = "routing cancelled";
      return result;
    }
    if (improveGoals && result.solution &&
        (open.empty() || open.top().priority >= stateCost(request, result.nodes[*result.solution]))) {
      const auto bestCost = stateCost(request, result.nodes[*result.solution]);
      bool deferredCanImprove = false;
      for (const auto& [key, values] : deferredLabels) {
        (void)key;
        for (const auto& value : values)
          if (stateCost(request, value) < bestCost) { deferredCanImprove = true; break; }
        if (deferredCanImprove) break;
      }
      if ((open.empty() || open.top().priority >= bestCost) && !deferredCanImprove) {
        ++context.diagnostics.graphBoundStops;
        context.emit(stageName, "finish", "remaining cost bound", request.destination,
            result.nodes[*result.solution].time, diagnostics);
        return result;
      }
      if (deferredCanImprove && (open.empty() || open.top().priority >= bestCost)) {
        if (!widenCorridor()) return result;
        continue;
      }
    }
    if (corridorStage + 1 < corridorWidths.size() &&
        deferredLabelCount > 0 &&
        (diagnostics.generatedStates >= stageGeneratedStateCeiling() ||
         graphLabelsThisSearch >= stageGraphLabelCeiling())) {
      if (!widenCorridor()) break;
      if (graphLabelLimitReached) {
        result.failure = RoutingStatus::ResourceLimitReached;
        result.reason = "maximum graph labels reached during corridor widening";
        result.resourceLimited = true;
        diagnostics.resourceLimitEvents.push_back(result.reason);
        return result;
      }
      continue;
    }
    if (open.empty()) {
      if (!widenCorridor()) break;
      if (graphLabelLimitReached) {
        result.failure = RoutingStatus::ResourceLimitReached;
        result.reason = "maximum graph labels reached during corridor widening";
        result.resourceLimited = true;
        diagnostics.resourceLimitEvents.push_back(result.reason);
        return result;
      }
      continue;
    }
    if (request.cancellation.cancelled()) {
      result.solution.reset();
      result.failure = RoutingStatus::Cancelled;
      result.reason = "routing cancelled";
      return result;
    }
    if ((graphPreviewChecks++ & 255U) == 0U && !open.empty()) {
      graphPreview.publish([&] {
        RoutingPreview view;
        view.stage = progressStage;
        auto id = open.top().node;
        view.time = result.nodes[id].time;
        view.frontier.push_back(result.nodes[id].position);
        while (id != std::numeric_limits<std::size_t>::max() && view.path.size() < RoutingPreviewPublisher::maximumPathPoints) {
          view.path.push_back(result.nodes[id].position);
          id = result.nodes[id].predecessor;
        }
        std::reverse(view.path.begin(), view.path.end());
        return view;
      });
    }
    const QueueEntry entry = open.top();
    open.pop();
    const Node from = result.nodes[entry.node];
    const auto routeDeadline=request.departure+request.limits.maximumRouteDuration;
    if ((context.sanity() || request.passageDurationLimit) &&
        !request.withinPassageTime(from.time)) continue;
    if (localGraphDeadline && from.time >= *localGraphDeadline) continue;
    const double remaining = distanceNm(from.position, request.destination);
    if (remaining < closestExpandedNm) {
      closestExpandedNm = remaining;
      closestExpanded = from.position;
      closestExpandedTime = from.time;
    }
    diagnostics.closestApproachNm =
        std::min(diagnostics.closestApproachNm, remaining);
    const double arrivalCaptureNm =
        std::min(0.25, request.options.destinationToleranceNm);
    if (entry.node != 0 && remaining <= arrivalCaptureNm) {
      const auto validation =
          RouteValidator{}.validate(request, environment, performance,
                                    reconstruct(result, entry.node), nullptr);
      diagnostics.validationSamples += validation.samples;
      if (validation.passed) {
        if (!result.solution || stateCost(request, from) <
                                stateCost(request, result.nodes[*result.solution]))
          result.solution = entry.node;
        if (!improveGoals) return result;
        continue;
      }
      diagnostics.stageStopReasons.push_back(
          "destination-zone graph candidate rejected by independent forward "
          "replay: " +
          validation.failureReason);
      // The rejected route prefix cannot be repaired by expanding away from
      // the destination and returning later: every descendant would inherit
      // the same invalid chronological lineage.  Discard it here instead of
      // allowing one bad prefix to consume the graph budget repeatedly.
      continue;
    }
    if (context.sanity() && from.time>=routeDeadline)continue;
    if (remaining <=
        std::max(request.options.destinationToleranceNm,
                 static_cast<double>(step.count()) / 3600.0 * 20.0)) {
      if (auto direct = directConnection(
              request, environment, performance, from,
              directConnectionWindow(request, from, step * 3), diagnostics,
              context.sanity() && context.options.refineBoundedConnections)) {
        if (graphLabelsThisSearch >= graphLabelBudget) {
          result.failure = RoutingStatus::ResourceLimitReached;
          result.reason = "maximum graph labels reached";
          result.resourceLimited = true;
          diagnostics.resourceLimitEvents.push_back(result.reason);
          return result;
        }
        ++diagnostics.graphLabels;
        ++graphLabelsThisSearch;
        direct->predecessor = entry.node;
        result.nodes.push_back(std::move(*direct));
        const std::size_t candidate = result.nodes.size() - 1;
        const auto validation =
            RouteValidator{}.validate(request, environment, performance,
                                      reconstruct(result, candidate), nullptr);
        diagnostics.validationSamples += validation.samples;
        if (validation.passed) {
          if (!result.solution || stateCost(request, result.nodes[candidate]) <
                                  stateCost(request, result.nodes[*result.solution])) {
            result.solution = candidate;
            ++context.diagnostics.graphGoalUpdates;
            context.emit(stageName, "incumbent", "validated goal connection",
                request.destination, result.nodes[candidate].time, diagnostics,
                entry.node, candidate);
          }
          if (!improveGoals) return result;
        }
        if (!validation.passed) diagnostics.stageStopReasons.push_back(
            "graph candidate rejected by independent forward replay: " +
            validation.failureReason);
      }
    }
    const double bearing =
        searchBearing(request, from.position);
    Duration expansionStep =
        request.options.adaptiveTimeStep &&
                remaining <= std::max(10.0, request.options.spatialCellNm * 5.0)
            ? request.options.minimumTimeStep
            : step;
    if (request.passageDurationLimit && from.time >= routeDeadline) {
      request.notePassageDurationBoundary();
      continue;
    }
    if (context.sanity() || request.passageDurationLimit)
      expansionStep=std::min(expansionStep,std::chrono::duration_cast<Duration>(routeDeadline-from.time));
    bool movementGenerated = false;
    std::optional<ResolvedEnvironment> fanWeather;
    for (double heading :
         headings(request.options.graphHeadingStepDegrees, bearing, true,
                  request.options.graphHeadingStepDegrees / 2.0,
                  request.options.maximumSearchAngleDegrees)) {
      if (graphLabelsThisSearch >= graphLabelBudget) {
        result.failure = RoutingStatus::ResourceLimitReached;
        result.reason = "maximum graph labels reached";
        result.resourceLimited = true;
        diagnostics.resourceLimitEvents.push_back(result.reason);
        return result;
      }
      workerProgress.tick(request, progressStage, diagnostics);
      auto propagated = propagate(
          request, environment, performance, from, heading, expansionStep,
          diagnostics, Duration{std::chrono::minutes{15}}, &dataFailure,
          context.sanity()?&fanWeather:nullptr, &context);
      for (auto& next : propagated) {
        if (diagnostics.generatedStates >= graphGeneratedStateLimit) {
          result.failure = RoutingStatus::ResourceLimitReached;
          result.reason =
              "maximum generated states reached during " + stageName;
          result.resourceLimited = true;
          diagnostics.resourceLimitEvents.push_back(result.reason);
          return result;
        }
        ++diagnostics.generatedStates;
        if ((diagnostics.generatedStates & 8191U) == 0U)
          reportProgress(request, progressStage, diagnostics);
        movementGenerated = true;
        next.predecessor = entry.node;
        admit(std::move(next));
        if (graphLabelLimitReached) {
          result.failure = RoutingStatus::ResourceLimitReached;
          result.reason = "maximum graph labels reached";
          result.resourceLimited = true;
          diagnostics.resourceLimitEvents.push_back(result.reason);
          return result;
        }
      }
    }
    if (!movementGenerated &&
        diagnostics.generatedStates < graphGeneratedStateLimit &&
        graphLabelsThisSearch < graphLabelBudget) {
      if (auto waiting = waitInPlace(request, environment, from, expansionStep,
                                     diagnostics)) {
        ++diagnostics.generatedStates;
        waiting->predecessor = entry.node;
        admit(std::move(*waiting));
      }
    }
  }
  result.failure = dataFailure != RoutingStatus::Complete
                       ? dataFailure
                       : RoutingStatus::NoFeasibleRoute;
  result.reason =
      dataFailure != RoutingStatus::Complete
          ? "environmental coverage ended before graph search could complete"
      : deferredCapacityReached
          ? "graph deferred-label resource limit reached before a feasible "
            "route was found"
          : "all configured graph corridor stages exhausted without a "
            "feasible label";
  if (deferredCapacityReached) {
    result.failure = RoutingStatus::ResourceLimitReached;
    result.resourceLimited = true;
    diagnostics.resourceLimitEvents.push_back(result.reason);
  }
  return result;
}

void calculateResultSummaries(RoutingResult& result) {
  if (result.legs.empty()) return;
  result.metrics.elapsed = std::chrono::duration_cast<Duration>(
      result.legs.back().endTime - result.legs.front().startTime);
  std::optional<EnvironmentalSnapshot> previous;
  for (const auto& leg : result.legs) {
    const Duration duration =
        std::chrono::duration_cast<Duration>(leg.endTime - leg.startTime);
    result.metrics.distanceNm += distanceNm(leg.start, leg.end);
    result.metrics.estimatedFuelLitres += leg.estimatedFuelLitres;
    result.metrics.maximumWindKnots =
        std::max(result.metrics.maximumWindKnots, leg.trueWindSpeedKnots);
    if (leg.waves.available)
      result.metrics.maximumWaveHeightMetres =
          std::max(result.metrics.maximumWaveHeightMetres,
                   leg.waves.significantHeightMetres);
    if (leg.stationaryWait)
      result.metrics.waitingTime += duration;
    else if (leg.propulsionMode == PropulsionMode::Sail)
      result.metrics.sailingTime += duration;
    else if (leg.propulsionMode == PropulsionMode::MotorSail)
      result.metrics.motorSailingTime += duration;
    else
      result.metrics.motorOnlyTime += duration;
    result.metrics.propulsionTransitions += leg.propulsionTransition;
    result.metrics.tackCount += leg.tackTransition;
    result.metrics.gybeCount += leg.gybeTransition;
    switch (leg.windSource.source) {
      case EnvironmentalSource::GribForecast:
        result.environment.gribWindDuration += duration;
        break;
      case EnvironmentalSource::Climatology:
        result.environment.climatologyWindDuration += duration;
        break;
      default:
        break;
    }
    switch (leg.currentSource.source) {
      case EnvironmentalSource::GribForecast:
        result.environment.gribCurrentDuration += duration;
        break;
      case EnvironmentalSource::XtdCurrentPrediction:
        result.environment.xtdCurrentDuration += duration;
        break;
      case EnvironmentalSource::NoDataAssumedZero:
        result.environment.currentAssumedZeroDuration += duration;
        break;
      default:
        break;
    }
    if (leg.waves.available &&
        leg.waveSource.source == EnvironmentalSource::GribForecast)
      result.environment.gribWaveDuration += duration;
    else
      result.environment.missingWaveDuration += duration;
    if (leg.waves.available && leg.waves.nearbyHeightEstimate)
      result.environment.estimatedWaveDuration += duration;
    EnvironmentalSnapshot current;
    current.wind = {true, {}, leg.windSource};
    current.current = {true, {}, leg.currentSource};
    current.waves = leg.waves;
    internal::appendTransitions(result.sourceTransitions,
                                previous ? &*previous : nullptr, current,
                                leg.start, leg.startTime, {});
    previous = current;
    for (const auto& warning : leg.warnings) {
      if (std::none_of(result.warnings.begin(), result.warnings.end(),
                       [&](const auto& existing) {
                         return existing.code == warning.code;
                       }))
        result.warnings.push_back(warning);
    }
  }
}

RoutingStatus preflightStatus(const RoutingPreflightResult& preflight) {
  for (auto action : preflight.requiredActions) {
    if (action == RequiredUserAction::LoadSailingPolar ||
        action == RequiredUserAction::ConfigureVesselPerformance)
      return RoutingStatus::InvalidPolar;
    if (action == RequiredUserAction::LoadWeatherGrib ||
        action == RequiredUserAction::GenerateWeatherGrib ||
        action == RequiredUserAction::ConfirmClimatologyWindFallback)
      return RoutingStatus::WindForecastRequired;
    if (action == RequiredUserAction::LoadCurrentPredictionDataset ||
        action == RequiredUserAction::ConfirmRoutingWithoutCurrent)
      return RoutingStatus::CurrentDataRequired;
    if (action == RequiredUserAction::ConfirmRoutingWithoutWaveData)
      return RoutingStatus::WaveDataRequired;
    if (action == RequiredUserAction::LoadDepthData)
      return RoutingStatus::WeatherCoverageInsufficient;
  }
  return RoutingStatus::InvalidVesselConfiguration;
}
}  // namespace


namespace internal {
namespace {
template <typename To, typename From> To copyMotionState(const From& from) {
  To to;
  to.position = from.position; to.time = from.time;
  to.incomingHeading = from.incomingHeading; to.tack = from.tack;
  to.mode = from.mode; to.role = from.role;
  to.profileIdentity = from.profileIdentity; to.sailPlan = from.sailPlan;
  to.modeDuration = from.modeDuration; to.motorDuration = from.motorDuration;
  to.waitDuration = from.waitDuration;
  to.departureEgressActive = from.departureEgressActive;
  to.fuel = from.fuel; to.risk = from.risk; to.manoeuvres = from.manoeuvres;
  return to;
}
MotionCandidate motionCandidate(Node node) {
  return {copyMotionState<MotionState>(node), std::move(node.incomingLeg)};
}
}  // namespace
std::vector<MotionCandidate> checkedMotion(
    const RoutingRequest& request, const RoutingEnvironment& environment,
    const VesselPerformanceModel& performance, const MotionState& from,
    double heading, Duration step, Duration slice, RoutingDiagnostics& diagnostics,
    RoutingStatus* failure, bool newtonProposal) {
  auto nodes = propagate(request, environment, performance,
                         copyMotionState<Node>(from), heading, step, diagnostics,
                         slice, failure, nullptr, nullptr, newtonProposal);
  std::vector<MotionCandidate> result;
  for (auto& node : nodes)
    if (!nodeMotionForbidden(request, environment, node, diagnostics))
      result.push_back(motionCandidate(std::move(node)));
  return result;
}
std::optional<MotionCandidate> checkedConnection(
    const RoutingRequest& request, const RoutingEnvironment& environment,
    const VesselPerformanceModel& performance, const MotionState& from,
    Duration window, RoutingDiagnostics& diagnostics) {
  const Node node = copyMotionState<Node>(from);
  auto next = directConnection(request, environment, performance, node,
      directConnectionWindow(request, node, window), diagnostics);
  if (!next) return {};
  return motionCandidate(std::move(*next));
}
std::optional<MotionCandidate> checkedWaypointConnection(
    const RoutingRequest& request, const RoutingEnvironment& environment,
    const VesselPerformanceModel& performance, const MotionState& from,
    GeoPoint waypoint, Duration window, RoutingDiagnostics& diagnostics) {
  const Node node = copyMotionState<Node>(from);
  auto next = directConnection(request, environment, performance, node,
      directConnectionWindow(request, node, window), diagnostics, true, waypoint);
  if (!next) return {};
  return motionCandidate(std::move(*next));
}
std::optional<MotionCandidate> checkedWait(
    const RoutingRequest& request, const RoutingEnvironment& environment,
    const MotionState& from, Duration step, RoutingDiagnostics& diagnostics) {
  auto node = waitInPlace(request, environment, copyMotionState<Node>(from),
                          step, diagnostics);
  if (!node) return {};
  return motionCandidate(std::move(*node));
}
RoutingStatus failedPreflightStatus(const RoutingPreflightResult& check) {
  return preflightStatus(check);
}
void summariseRoute(RoutingResult& result) { calculateResultSummaries(result); }
}  // namespace internal

RoutingPreflightResult RoutingEngine::preflight(
    const RoutingRequest& request,
    const RoutingEnvironment& environment) const {
  RoutingPreflightResult result;
  PolarPerformanceModel fallbackPerformance(request.vessel);
  const VesselPerformanceModel& performance =
      environment.performance ? *environment.performance : fallbackPerformance;
  std::string polarReason;
  result.vessel.profileCount = request.vessel.profiles.size();
  result.vessel.validSailingProfile = performance.valid(&polarReason);
  result.vessel.motorSailingConfigured = std::any_of(
      request.vessel.profiles.begin(), request.vessel.profiles.end(),
      [](const auto& p) { return p.role == ProfileRole::MotorSailing; });
  result.vessel.motorConfigured =
      request.vessel.propulsion.configuredMotorSpeedKnots > 0.0 ||
      std::any_of(
          request.vessel.profiles.begin(), request.vessel.profiles.end(),
          [](const auto& p) { return p.role == ProfileRole::MotorOnly; });
  if (!result.vessel.validSailingProfile) {
    result.requiredActions.push_back(RequiredUserAction::LoadSailingPolar);
    result.warnings.push_back(
        {RoutingWarningCode::SearchIncomplete, polarReason});
  }
  for (const auto& profile : request.vessel.profiles)
    if (profile.estimated)
      result.warnings.push_back({RoutingWarningCode::EstimatedPolar,
                                 "vessel performance uses an estimated polar"});

  if (environment.grib) {
    result.coverage.wind = environment.grib->windCoverage();
    result.coverage.current = environment.grib->currentCoverage();
    result.coverage.waves = environment.grib->waveCoverage();
  }
  const TimePoint nominalEnd =
      request.departure +
      std::min(
          request.limits.maximumRouteDuration,
          Duration{static_cast<std::int64_t>(std::ceil(
              distanceNm(request.start, request.destination) / 3.0 * 3600.0))});
  const auto coverageContains = [](const ParameterCoverage& coverage,
                                   GeoPoint point) {
    if (!coverage.available || point.latitude < coverage.area.south ||
        point.latitude > coverage.area.north)
      return false;
    const double longitude = normalizeLongitude(point.longitude);
    return coverage.area.west <= coverage.area.east
               ? longitude >= coverage.area.west &&
                     longitude <= coverage.area.east
               : longitude >= coverage.area.west ||
                     longitude <= coverage.area.east;
  };
  const auto coversRoute = [&](const ParameterCoverage& coverage) {
    return coverageContains(coverage, request.start) &&
           coverageContains(coverage, request.destination) &&
           (!coverage.begins || request.departure >= *coverage.begins) &&
           (!coverage.ends || nominalEnd <= *coverage.ends);
  };
  const bool gribWindCovers = coversRoute(result.coverage.wind);
  result.coverage.windFallbackNeeded = !gribWindCovers;
  if (!gribWindCovers) {
    const bool climatologyAvailable =
        environment.climatology &&
        environment.climatology->coverage().available;
    if (!climatologyAvailable || request.environment.climatology ==
                                     ClimatologyFallbackPolicy::Disallow) {
      result.requiredActions.push_back(RequiredUserAction::LoadWeatherGrib);
    } else if (request.environment.climatology ==
                   ClimatologyFallbackPolicy::RequireExplicitAcknowledgement &&
               !request.environment.climatologyAcknowledged) {
      result.requiredActions.push_back(
          RequiredUserAction::ConfirmClimatologyWindFallback);
    } else {
      result.warnings.push_back({RoutingWarningCode::WindCoverageIncomplete,
                                 "GRIB wind coverage is incomplete; authorised "
                                 "climatology will be used"});
    }
  }

  const bool gribCurrentCovers = coversRoute(result.coverage.current);
  const bool currentAvailable =
      gribCurrentCovers || static_cast<bool>(environment.xtdCurrent);
  result.coverage.currentFallbackNeeded = !gribCurrentCovers;
  if (request.environment.useCurrent && !currentAvailable) {
    if (request.environment.missingCurrent == MissingCurrentPolicy::Disallow)
      result.requiredActions.push_back(
          RequiredUserAction::LoadCurrentPredictionDataset);
    else if (request.environment.missingCurrent ==
                 MissingCurrentPolicy::RequireExplicitAcknowledgement &&
             !request.environment.zeroCurrentAcknowledged)
      result.requiredActions.push_back(
          RequiredUserAction::ConfirmRoutingWithoutCurrent);
    else
      result.warnings.push_back(
          {RoutingWarningCode::CurrentAssumedZero,
           "no current source; explicit zero-current policy applies"});
  } else if (request.environment.useCurrent && !gribCurrentCovers &&
             environment.xtdCurrent) {
    result.warnings.push_back(
        {RoutingWarningCode::XtdCurrentUsed,
         "GRIB current unavailable; XTD current prediction will be used"});
    result.coverage.current = environment.xtdCurrent->coverage();
  }

  if (request.environment.useWaves && !coversRoute(result.coverage.waves)) {
    result.coverage.waveWaiverNeeded = true;
    if (request.constraints.maximumWaveHeightMetres &&
        request.environment.missingWaves ==
        MissingWavePolicy::DisallowWhenConstrained)
      result.requiredActions.push_back(
          RequiredUserAction::ConfirmRoutingWithoutWaveData);
    else if (request.environment.missingWaves ==
                 MissingWavePolicy::RequireExplicitAcknowledgement &&
             !request.environment.missingWavesAcknowledged)
      result.requiredActions.push_back(
          RequiredUserAction::ConfirmRoutingWithoutWaveData);
    else
      result.warnings.push_back(
          {RoutingWarningCode::WaveDataMissing,
           "Wave coverage is unavailable; unchecked areas will be reported"});
  }
  if (request.constraints.minimumDepthMetres &&
      (!environment.landAndBoundaries ||
       !environment.landAndBoundaries->depthMetres(request.start) ||
       !environment.landAndBoundaries->depthMetres(request.destination)))
    result.requiredActions.push_back(RequiredUserAction::LoadDepthData);
  result.canRoute = result.requiredActions.empty();
  return result;
}

void summariseDeliveredRoute(RoutingResult& result) {
  result.metrics = {};
  result.environment = {};
  result.sourceTransitions.clear();
  result.warnings.clear();
  calculateResultSummaries(result);
}

static unsigned normalizedRoutingEffort(unsigned effort) {
  if (effort <= 125) return 100U;
  if (effort <= 175) return 150U;
  if (effort <= 300) return 200U;
  return 400U;
}

RoutingResult Solver::route(
    const RoutingRequest& request,
    const RoutingEnvironment& environment) const {
  return routeThroughEffortTier(request, environment, 400);
}

RoutingResult Solver::routeThroughEffortTier(
    const RoutingRequest& request, const RoutingEnvironment& environment,
    unsigned maximumEffortTier, unsigned minimumEffortTier,
    std::uint64_t sharedGeneratedBudget) const {
  const unsigned selectedEffort =
      normalizedRoutingEffort(request.options.routingEffortPercent);
  const std::array<unsigned, 4> tiers{100U, 150U, 200U, 400U};
  const auto scale = [&](std::uint64_t value, unsigned tier) {
    if (selectedEffort == tier || value == 0) return value;
    const long double scaled =
        static_cast<long double>(value) * tier / selectedEffort;
    return static_cast<std::uint64_t>(std::floor(scaled + 0.5L));
  };
  const auto complete = [](RoutingStatus status) {
    return status == RoutingStatus::Complete ||
           status == RoutingStatus::CompleteUsingReverseRecovery ||
           status == RoutingStatus::CompleteUsingFrontierRecovery ||
           status == RoutingStatus::CompleteUsingGraphFallback;
  };
  const auto retryable = [](RoutingStatus status) {
    return status == RoutingStatus::NoFeasibleRoute ||
           status == RoutingStatus::SearchIncomplete ||
           status == RoutingStatus::ResourceLimitReached ||
           status == RoutingStatus::ValidationFailure;
  };

  std::vector<unsigned> attempted;
  std::vector<std::string> priorFailures;
  std::uint64_t cumulativeGenerated{};
  RoutingResult last;
  for (const unsigned tier : tiers) {
    if (tier > selectedEffort || tier > maximumEffortTier) break;
    if (tier < minimumEffortTier) continue;
    if (sharedGeneratedBudget && cumulativeGenerated >= sharedGeneratedBudget) break;
    RoutingRequest tierRequest = request;
    tierRequest.options.routingEffortPercent = tier;
    tierRequest.limits.maximumGeneratedStates =
        scale(request.limits.maximumGeneratedStates, tier);
    if (sharedGeneratedBudget)
      tierRequest.limits.maximumGeneratedStates=std::min(
          tierRequest.limits.maximumGeneratedStates,sharedGeneratedBudget-cumulativeGenerated);
    tierRequest.limits.maximumCoastalEndpointGeneratedStates =
        scale(request.limits.maximumCoastalEndpointGeneratedStates, tier);
    tierRequest.limits.maximumForwardGeneratedStates =
        scale(request.limits.maximumForwardGeneratedStates, tier);
    tierRequest.limits.maximumForwardArrivalGeneratedStates =
        scale(request.limits.maximumForwardArrivalGeneratedStates, tier);
    tierRequest.limits.maximumReverseCandidates =
        scale(request.limits.maximumReverseCandidates, tier);
    tierRequest.limits.maximumReverseBridgeAttempts =
        scale(request.limits.maximumReverseBridgeAttempts, tier);
    tierRequest.limits.maximumFrontierRecoveryGeneratedStates =
        scale(request.limits.maximumFrontierRecoveryGeneratedStates, tier);
    tierRequest.limits.maximumFrontierRecoveryLabels =
        scale(request.limits.maximumFrontierRecoveryLabels, tier);
    tierRequest.limits.maximumGraphGeneratedStates =
        scale(request.limits.maximumGraphGeneratedStates, tier);
    tierRequest.limits.maximumRetainedStates =
        scale(request.limits.maximumRetainedStates, tier);
    tierRequest.limits.maximumGraphLabels =
        scale(request.limits.maximumGraphLabels, tier);

    context_.effort=tier;context_.attempt=0;
    context_.emit("effort", "begin", std::to_string(tier), request.start,
        request.departure, RoutingDiagnostics{});
    last = routeMember(tierRequest, environment);
    context_.emit("effort", "end", std::to_string(tier) + ":" + toString(last.status),
        request.destination, last.legs.empty() ? request.departure : last.legs.back().endTime,
        last.diagnostics);
    attempted.push_back(tier);
    cumulativeGenerated += last.diagnostics.generatedStates;
    last.diagnostics.effortTiersAttempted = attempted;
    last.diagnostics.cumulativeGeneratedStates = cumulativeGenerated;
    for (const auto& failure : priorFailures)
      last.diagnostics.stageStopReasons.insert(
          last.diagnostics.stageStopReasons.begin(), failure);
    if (complete(last.status)) {
      last.diagnostics.completedEffortPercent = tier;
      return last;
    }
    if (!retryable(last.status)) return last;
    priorFailures.push_back("effort tier " + std::to_string(tier) +
                            "% ended with " + toString(last.status) + ": " +
                            last.message);
  }
  return last;
}

RoutingResult Solver::routeMember(
    const RoutingRequest& request,
    const RoutingEnvironment& environment) const {
  RoutingResult result;
  reportProgress(request, RoutingProgressStage::Preflight, result.diagnostics);
  if (!finitePoint(request.start)) {
    result.status = RoutingStatus::InvalidStart;
    result.message = "start coordinate is invalid";
    return result;
  }
  if (!finitePoint(request.destination)) {
    result.status = RoutingStatus::InvalidDestination;
    result.message = "destination coordinate is invalid";
    return result;
  }
  if (environment.landAndBoundaries &&
      environment.landAndBoundaries->pointForbidden(request.start)) {
    result.status = RoutingStatus::InvalidStart;
    result.message = "start is inside a forbidden area";
    return result;
  }
  if (environment.landAndBoundaries &&
      environment.landAndBoundaries->pointForbidden(request.destination)) {
    result.status = RoutingStatus::InvalidDestination;
    result.message = "destination is inside a forbidden area";
    return result;
  }
  if (request.constraints.minimumDepthMetres &&
      environment.landAndBoundaries) {
    const double minimumDepth = *request.constraints.minimumDepthMetres;
    const auto startDepth =
        environment.landAndBoundaries->depthMetres(request.start);
    if (startDepth && *startDepth < minimumDepth) {
      std::ostringstream message;
      message << "start depth " << *startDepth
              << " m is shallower than configured minimum " << minimumDepth
              << " m";
      result.status = RoutingStatus::InvalidStart;
      result.message = message.str();
      result.diagnostics.stageStopReasons.push_back(result.message);
      return result;
    }
    const auto destinationDepth =
        environment.landAndBoundaries->depthMetres(request.destination);
    if (destinationDepth && *destinationDepth < minimumDepth) {
      std::ostringstream message;
      message << "destination depth " << *destinationDepth
              << " m is shallower than configured minimum " << minimumDepth
              << " m";
      result.status = RoutingStatus::InvalidDestination;
      result.message = message.str();
      result.diagnostics.stageStopReasons.push_back(result.message);
      return result;
    }
  }
  const auto check = preflight(request, environment);
  result.preflight = check;
  result.warnings = check.warnings;
  if (!check.canRoute) {
    result.status = preflightStatus(check);
    result.message = result.status == RoutingStatus::WindForecastRequired
        ? "Wind forecast does not cover the route endpoints or requested time. "
          "Load a GRIB covering the start, destination and passage, or explicitly "
          "enable climatology wind fallback."
        : "routing preflight requires caller action";
    return result;
  }
  PolarPerformanceModel fallbackPerformance(request.vessel);
  const VesselPerformanceModel& performance =
      environment.performance ? *environment.performance : fallbackPerformance;

  const auto xtdExpansionsBefore =
      environment.xtdCurrent ? environment.xtdCurrent->expansionCount() : 0;
  const auto xtdSamplesBefore =
      environment.xtdCurrent ? environment.xtdCurrent->sampleCount() : 0;
  if (environment.xtdCurrent && request.environment.useCurrent &&
      check.coverage.currentFallbackNeeded) {
    reportProgress(request, RoutingProgressStage::CurrentCoverage,
                   result.diagnostics);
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
    area.south = std::max(
        -89.0, std::min(request.start.latitude, request.destination.latitude) -
                   margin);
    area.north = std::min(
        89.0, std::max(request.start.latitude, request.destination.latitude) +
                  margin);
    const double areaWidth = area.west <= area.east
                                 ? area.east - area.west
                                 : 360.0 - area.west + area.east;
    if (areaWidth * (area.north - area.south) >
        request.limits.maximumPredictionAreaSquareDegrees) {
      result.status = RoutingStatus::ResourceLimitReached;
      result.message = "initial current-prediction area exceeds resource limit";
      result.diagnostics.resourceLimitEvents.push_back(result.message);
      return result;
    }
    const auto coverage = environment.xtdCurrent->ensureCoverage(
        area, request.departure,
        request.departure + std::min(request.limits.maximumRouteDuration,
                                     Duration{std::chrono::hours{48}}),
        std::chrono::hours{1}, request.cancellation);
    if (coverage.status == CoverageStatus::Cancelled) {
      result.status = RoutingStatus::Cancelled;
      result.message = coverage.message;
      return result;
    }
    if (coverage.status == CoverageStatus::ResourceLimit) {
      result.status = RoutingStatus::ResourceLimitReached;
      result.message = coverage.message;
      result.diagnostics.resourceLimitEvents.push_back(
          coverage.message.empty() ? "current prediction resource limit"
                                   : coverage.message);
      return result;
    }
    if (coverage.status != CoverageStatus::Ready) {
      result.status = RoutingStatus::WeatherCoverageInsufficient;
      result.message = coverage.message.empty()
                           ? "current prediction coverage preparation failed"
                           : coverage.message;
      return result;
    }
  }

  SearchArtifacts latest;
  bool found = false;
  std::string lastValidationFailure;
  std::vector<std::size_t> rejectedCandidateSafePrefixes;
  bool candidateReplayProducedUsefulPrefix = false;
  bool requiresExternalConstraintEscalation = false;
  RouteValidator candidateValidator;
  const auto acceptCandidate = [&](const SearchArtifacts& search,
                                   std::size_t solution, SolverPath path) {
    auto legs = reconstruct(search, solution);
    if (context_.sanity() && !legs.empty() &&
        legs.back().endTime>request.departure+request.limits.maximumRouteDuration) {
      lastValidationFailure="candidate exceeds permitted route horizon";
      result.diagnostics.stageStopReasons.push_back(lastValidationFailure);
      return false;
    }
    const auto validation = candidateValidator.validate(
        request, environment, performance, legs, &result.diagnostics);
    result.diagnostics.validationSamples += validation.samples;
    if (!validation.passed) {
      lastValidationFailure = validation.failureReason;
      const std::vector<std::size_t> lineage =
          reconstructNodeIndices(search, solution);
      if (validation.acceptedPrefixLegs > 0 &&
          validation.acceptedPrefixLegs <= lineage.size()) {
        const std::size_t prefix =
            lineage[validation.acceptedPrefixLegs - 1];
        rejectedCandidateSafePrefixes.push_back(prefix);
        const double routeDistanceNm =
            distanceNm(request.start, request.destination);
        const double remainingNm =
            distanceNm(search.nodes[prefix].position, request.destination);
        // A one-leg replay discrepancy near departure is evidence that the
        // exploratory integration needs refinement, not a useful graph seed.
        // Preserve genuinely progressed prefixes, while allowing an early
        // mismatch to trigger the denser five-minute forward retry.
        candidateReplayProducedUsefulPrefix =
            candidateReplayProducedUsefulPrefix ||
            (validation.acceptedPrefixLegs >= 3 &&
             remainingNm <= routeDistanceNm * 0.75);
      }
      result.diagnostics.stageStopReasons.push_back(
          "candidate rejected by independent forward validation: " +
          validation.failureReason + "; accepted prefix legs " +
          std::to_string(validation.acceptedPrefixLegs));
      return false;
    }
    context_.emit("route", "accepted", toString(path), request.destination,
        legs.back().endTime, result.diagnostics, 0, solution);
    const bool fastest = request.objective.kind==ObjectiveKind::Fastest ||
        request.objective.kind==ObjectiveKind::FastestUnderSafetyLimits ||
        request.objective.kind==ObjectiveKind::RobustFastest;
    const double passageNm=distanceNm(request.start,request.destination);
    double sailedNm=0;
    for (const auto& leg:legs) sailedNm+=distanceNm(leg.start,leg.end);
    // This is a quality pass over an already valid incumbent, not a rule
    // forbidding detours or tidal revisits. Each shortcut starts from the
    // exact saved vessel state and recomputes its weather/current trajectory.
    // It cannot make the incumbent's arrival later or replace it with an
    // unreplayed geometric shortcut.
    if (context_.sanity() && context_.options.improveCircuitousArrivals &&
        fastest && passageNm>1 && passageNm<=200 && sailedNm>passageNm*1.8 &&
        context_.options.maximumArrivalShortcuts>0) {
      const auto originalArrival=legs.back().endTime;
      auto lineage=reconstructNodeIndices(search,solution);
      if (!lineage.empty()) lineage.pop_back(); // already at destination
      lineage.insert(lineage.begin(),0); // known departure state
      const std::size_t count=std::min<std::size_t>(
          context_.options.maximumArrivalShortcuts,lineage.size());
      std::set<std::size_t> tested;
      for (std::size_t i=0;i<count;++i) {
        if (request.cancellation.cancelled() ||
            context_.diagnostics.shortcutAttempts >= context_.options.maximumArrivalShortcuts) break;
        const std::size_t slot=count==1 ? 0 :
            i*(lineage.size()-1)/(count-1);
        const std::size_t prefix=lineage[slot];
        if (!tested.insert(prefix).second) continue;
        const Node& from=search.nodes[prefix];
        const Duration allowance=std::min(Duration{std::chrono::hours{24}},
            std::chrono::duration_cast<Duration>(legs.back().endTime-from.time)-Duration{1});
        if (allowance<=Duration::zero()) continue;
        ++context_.diagnostics.shortcutAttempts;
        auto bridge=directConnection(request,environment,performance,from,
            allowance,result.diagnostics);
        if (!bridge || bridge->time>=legs.back().endTime) continue;
        auto candidate=reconstruct(search,prefix);
        candidate.push_back(bridge->incomingLeg);
        const auto replay=candidateValidator.validate(request,environment,
            performance,candidate,&result.diagnostics);
        result.diagnostics.validationSamples+=replay.samples;
        if (!replay.passed) continue;
        legs=std::move(candidate);
        ++context_.diagnostics.shortcutAccepted;
        context_.emit("shortcut","incumbent","earlier chronological arrival",
            request.destination,legs.back().endTime,result.diagnostics,prefix);
      }
      const auto saved=std::chrono::duration_cast<Duration>(originalArrival-legs.back().endTime);
      context_.diagnostics.shortcutSaved+=saved;
      result.diagnostics.stageStopReasons.push_back(
          "bounded chronological arrival shortcuts: saved "+std::to_string(saved.count())+" s");
    }
    result.legs = std::move(legs);
    result.solverPath = path;
    return true;
  };
  const unsigned attempts = request.options.forceForwardFailureForTesting
                                ? 1U
                                : std::min(5U, request.options.retryStages);
  const std::uint64_t legacyGraphReserve =
      request.options.useGraphFallback && request.options.retryStages >= 7
          ? request.options.forceForwardFailureForTesting
                ? request.limits.maximumGeneratedStates -
                      std::min<std::uint64_t>(
                          request.limits.maximumGeneratedStates, 1000U)
                : std::max<std::uint64_t>(
                      1, request.limits.maximumGeneratedStates / 4U)
          : 0U;
  const std::uint64_t forwardGeneratedStateCeiling =
      request.limits.maximumForwardGeneratedStates > 0
          ? request.limits.maximumForwardGeneratedStates
          : request.limits.maximumGeneratedStates -
                std::min(request.limits.maximumGeneratedStates,
                         legacyGraphReserve);
  const std::uint64_t endpointGeneratedStateCeiling =
      request.limits.maximumCoastalEndpointGeneratedStates > 0
          ? request.limits.maximumCoastalEndpointGeneratedStates
          : std::max<std::uint64_t>(
                1024U, request.limits.maximumGeneratedStates / 50U);
  const std::uint64_t frontierRecoveryGeneratedStateBudget =
      request.limits.maximumFrontierRecoveryGeneratedStates;
  const std::uint64_t frontierRecoveryLabelBudget =
      request.limits.maximumFrontierRecoveryLabels;
  const std::uint64_t globalGraphGeneratedStateBudget =
      request.limits.maximumGraphGeneratedStates > 0
          ? request.limits.maximumGraphGeneratedStates
          : legacyGraphReserve;
  const std::uint64_t arrivalGeneratedStateReserve =
      request.limits.maximumForwardArrivalGeneratedStates;
  std::uint64_t previousAttemptGenerated{};
  double forwardCorridorWidth = request.options.graphCorridorWidthNm;
  unsigned forwardRefinementBase = 0;
  bool forwardWasWidened = false;
  for (unsigned attempt = 0; attempt < attempts; ++attempt) {
    if (attempt > 0) {
      const std::uint64_t estimatedRefinement = std::max<std::uint64_t>(
          previousAttemptGenerated, previousAttemptGenerated * 3U / 2U);
      const std::uint64_t ordinaryForwardGenerated =
          result.diagnostics.generatedStates -
          result.diagnostics.coastalEndpointGeneratedStates;
      if (ordinaryForwardGenerated >= forwardGeneratedStateCeiling ||
          estimatedRefinement >
              forwardGeneratedStateCeiling -
                  std::min(forwardGeneratedStateCeiling,
                           ordinaryForwardGenerated)) {
        result.diagnostics.stageStopReasons.push_back(
            "next forward refinement skipped to preserve bounded recovery "
            "budget");
        break;
      }
    }
    // Refining headings inside the same collapsed coastal corridor cannot
    // discover a continental detour. Try the original offshore cadence in a
    // wider envelope before spending the remaining budget on refinement.
    // The first attempt and all authoritative motion/replay checks remain
    // unchanged. This consumes the existing forward budget, not extra RAM or
    // generated-state allowances, and leaves graph recovery available.
    const double recoveryWidth = std::max(
        request.options.graphCorridorWidthNm,
        std::min(request.options.maximumGraphCorridorWidthNm,
                 std::clamp(distanceNm(request.start, request.destination) *
                                0.25, 40.0, 200.0)));
    const bool widenForward =
        attempt > 0 && !forwardWasWidened &&
        recoveryWidth > forwardCorridorWidth + 1e-6 &&
        (latest.reason == "forward frontier collapsed" ||
         latest.coastalCorridorStalled) &&
        request.options.useWideForwardRecovery &&
        result.diagnostics.landRejections > 0 &&
        result.diagnostics.pruned.outsideCorridor > 0 &&
        distanceNm(request.start, request.destination) > 400.0 &&
        request.options.useGraphFallback &&
        std::isfinite(request.options.graphCorridorWidthNm) &&
        request.options.graphCorridorWidthNm > 0.0;
    RoutingRequest attemptRequest = request;
    if (widenForward) {
      forwardCorridorWidth = recoveryWidth;
      forwardWasWidened = true;
      forwardRefinementBase = attempt;
      result.diagnostics.stageStopReasons.push_back(
          "collapsed coastal forward corridor: retrying original cadence "
          "with width " + graphCorridorDescription(
              forwardCorridorWidth));
    }
    attemptRequest.options.graphCorridorWidthNm = forwardCorridorWidth;
    const unsigned refinement = attempt - forwardRefinementBase;
    reportProgress(request, RoutingProgressStage::ForwardIsochrone,
                   result.diagnostics, attempt + 1, attempts);
    result.diagnostics.stagesAttempted.push_back(SolverPath::AdaptiveIsochrone);
    const double headingStep =
        std::max(request.options.refinedHeadingStepDegrees,
                 request.options.headingStepDegrees / std::pow(1.5, refinement));
    const Duration step = std::max(
        request.options.minimumTimeStep,
        Duration{static_cast<std::int64_t>(request.options.timeStep.count() /
                                           (refinement >= 2 ? 2 : 1))});
    const unsigned labels =
        std::min<unsigned>(64, request.options.labelsPerCell * (1 + refinement));
    const std::uint64_t generatedBefore = result.diagnostics.generatedStates;
    const std::uint64_t endpointGeneratedBefore =
        result.diagnostics.coastalEndpointGeneratedStates;
    latest = forwardSearch(
        attemptRequest, environment, performance, headingStep, step, labels,
        !request.options.forceForwardFailureForTesting, attempt + 1, attempts,
        refinement > 0, endpointGeneratedStateCeiling, forwardGeneratedStateCeiling,
        arrivalGeneratedStateReserve, result.diagnostics, context_);
    captureSearchPartials(request, latest, "Professional forward " + std::to_string(attempt + 1), PartialRoutePhase::Forward);
    previousAttemptGenerated =
        (result.diagnostics.generatedStates - generatedBefore) -
        (result.diagnostics.coastalEndpointGeneratedStates -
         endpointGeneratedBefore);
    result.diagnostics.stageStopReasons.push_back(
        "forward attempt " + std::to_string(attempt + 1) +
        " generated=" + std::to_string(previousAttemptGenerated) +
        " retained=" + std::to_string(latest.nodes.size()) +
        " outcome=" + (latest.solution ? "candidate" : latest.reason));
    if (latest.solution) {
      rejectedCandidateSafePrefixes.clear();
      candidateReplayProducedUsefulPrefix = false;
      const std::vector<std::size_t> candidates =
          latest.alternativeSolutions.empty()
              ? std::vector<std::size_t>{*latest.solution}
              : latest.alternativeSolutions;
      for (const std::size_t candidate : candidates) {
        found =
            acceptCandidate(latest, candidate, SolverPath::AdaptiveIsochrone);
        if (found) break;
      }
      if (found) break;
      const std::size_t firstRejectedCandidate = candidates.front();
      latest.solution.reset();
      latest.alternativeSolutions.clear();
      // Forward completions are appended after all admitted frontier nodes.
      // Failed independent replays must never become recovery seeds.
      if (firstRejectedCandidate < latest.nodes.size())
        latest.nodes.resize(firstRejectedCandidate);
      latest.preferredRecoverySeeds = rejectedCandidateSafePrefixes;
      requiresExternalConstraintEscalation =
          environment.landAndBoundaries &&
          environment.landAndBoundaries
              ->validationFailureRequiresSearchEscalation();
      latest.failure = requiresExternalConstraintEscalation
                           ? RoutingStatus::ValidationFailure
                           : RoutingStatus::SearchIncomplete;
      latest.reason =
          requiresExternalConstraintEscalation
              ? "authoritative candidate replay requires detailed-constraint "
                "search escalation: " +
                    lastValidationFailure
              : "forward candidates failed independent validation";
    }
    result.diagnostics.stageStopReasons.push_back(latest.reason);
    if (latest.failure == RoutingStatus::Cancelled || latest.resourceLimited)
      break;
    if (requiresExternalConstraintEscalation) break;
    if (candidateReplayProducedUsefulPrefix) {
      result.diagnostics.stageStopReasons.push_back(
          "forward candidate replay supplied a safe recovery prefix; "
          "skipping whole-route refinement");
      break;
    }
    if (latest.convergenceStalled) break;
  }
  result.diagnostics.forwardGeneratedStates =
      result.diagnostics.generatedStates -
      result.diagnostics.coastalEndpointGeneratedStates;
  const auto arrivalStatesUsed =
      result.diagnostics.forwardGeneratedStates > forwardGeneratedStateCeiling
          ? result.diagnostics.forwardGeneratedStates - forwardGeneratedStateCeiling
          : 0;
  if (arrivalStatesUsed > 0)
    result.diagnostics.stageStopReasons.push_back(
        "arrival search used " + std::to_string(arrivalStatesUsed) +
        " additional states; graph fallback allowance preserved");

  // Keep the final forward frontier geometry available to inspection clients
  // even when production recovery subsequently replaces SearchArtifacts with
  // graph labels.  This data is never used for route acceptance.
  const std::vector<IsochroneLayer> forwardIsochrones = latest.isochrones;
  if (!found && !requiresExternalConstraintEscalation &&
      latest.failure != RoutingStatus::Cancelled &&
      request.options.useReverseRecovery && latest.nodes.size() > 1 &&
      request.options.retryStages >= 6 &&
      !request.options.forceReverseFailureForTesting) {
    reportProgress(request, RoutingProgressStage::ReverseRecovery,
                   result.diagnostics);
    const std::size_t forwardNodeCount = latest.nodes.size();
    if (auto recovered = reverseRecovery(request, environment, performance,
                                         latest, result.diagnostics, context_)) {
      latest = std::move(recovered->first);
      captureSearchPartials(request, latest, "Professional reverse recovery", PartialRoutePhase::Reverse);
      found = acceptCandidate(latest, recovered->second,
                              SolverPath::ReverseRecovery);
      if (!found) {
        latest.solution.reset();
        // Reverse recovery appends its bridge nodes.  If the complete bridge
        // fails replay, retain only the independently admitted forward
        // prefixes for graph recovery.
        if (latest.nodes.size() > forwardNodeCount)
          latest.nodes.resize(forwardNodeCount);
        latest.failure = RoutingStatus::SearchIncomplete;
        latest.reason = "reverse candidate failed independent validation";
      }
    }
  }

  if (!found && !requiresExternalConstraintEscalation &&
      latest.failure != RoutingStatus::Cancelled &&
      request.options.useFrontierRecovery &&
      frontierRecoveryGeneratedStateBudget > 0 &&
      frontierRecoveryLabelBudget > 0 && latest.nodes.size() > 1) {
    constexpr std::size_t kMaximumPrefixReplays = 64;
    constexpr std::size_t kMaximumAcceptedPrefixes = 24;
    const std::vector<std::size_t> prefixCandidates =
        diverseFrontierRecoveryCandidates(request, latest,
                                          kMaximumPrefixReplays);
    std::vector<std::size_t> accepted;
    accepted.reserve(kMaximumAcceptedPrefixes);
    for (const std::size_t index : prefixCandidates) {
      if (result.diagnostics.validationSamples >=
          request.limits.maximumValidationSamples)
        break;
      auto legs = reconstruct(latest, index);
      const auto validation = candidateValidator.validatePrefix(
          request, environment, performance, legs, &result.diagnostics);
      result.diagnostics.validationSamples += validation.samples;
      if (validation.passed) accepted.push_back(index);
      if (accepted.size() >= kMaximumAcceptedPrefixes) break;
    }
    latest.preferredRecoverySeeds = std::move(accepted);
    result.diagnostics.stageStopReasons.push_back(
        "diverse frontier-prefix replay accepted " +
        std::to_string(latest.preferredRecoverySeeds.size()) + " of " +
        std::to_string(prefixCandidates.size()) + " candidates");

    if (!latest.preferredRecoverySeeds.empty()) {
      reportProgress(request, RoutingProgressStage::FrontierRecovery,
                     result.diagnostics);
      result.diagnostics.stagesAttempted.push_back(
          SolverPath::FrontierRecovery);
      const std::uint64_t generatedBefore =
          result.diagnostics.generatedStates;
      const std::uint64_t labelsBefore = result.diagnostics.graphLabels;
      latest = graphSearch(
          request, environment, performance, &latest,
          frontierRecoveryGeneratedStateBudget, frontierRecoveryLabelBudget,
          GraphSearchKind::FrontierRecovery, result.diagnostics, context_);
      captureSearchPartials(request, latest, "Professional frontier recovery", PartialRoutePhase::Frontier);
      result.diagnostics.frontierRecoveryGeneratedStates =
          result.diagnostics.generatedStates - generatedBefore;
      result.diagnostics.frontierRecoveryLabels =
          result.diagnostics.graphLabels - labelsBefore;
      if (latest.solution) {
        found = acceptCandidate(latest, *latest.solution,
                                SolverPath::FrontierRecovery);
        if (!found) {
          latest.solution.reset();
          latest.failure = RoutingStatus::ValidationFailure;
          latest.reason =
              "frontier recovery candidate failed independent validation: " +
              lastValidationFailure;
        }
      } else {
        result.diagnostics.stageStopReasons.push_back(latest.reason);
      }
    }
  }

  if (!found && !requiresExternalConstraintEscalation &&
      latest.failure != RoutingStatus::Cancelled &&
      request.options.useGraphFallback && request.options.retryStages >= 7 &&
      globalGraphGeneratedStateBudget > 0) {
    reportProgress(request, RoutingProgressStage::GraphFallback,
                   result.diagnostics);
    result.diagnostics.stagesAttempted.push_back(SolverPath::GraphFallback);
    const std::uint64_t generatedBefore = result.diagnostics.generatedStates;
    latest = graphSearch(
        request, environment, performance, nullptr,
        globalGraphGeneratedStateBudget, request.limits.maximumGraphLabels,
        GraphSearchKind::GlobalFallback, result.diagnostics, context_);
    captureSearchPartials(request, latest, "Professional graph fallback", PartialRoutePhase::Graph);
    result.diagnostics.graphGeneratedStates =
        result.diagnostics.generatedStates - generatedBefore;
    if (latest.solution) {
      found =
          acceptCandidate(latest, *latest.solution, SolverPath::GraphFallback);
      if (!found) {
        latest.solution.reset();
        latest.failure = RoutingStatus::ValidationFailure;
        latest.reason = "graph candidate failed independent validation: " +
                        lastValidationFailure;
      }
    } else {
      result.diagnostics.stageStopReasons.push_back(latest.reason);
    }
  }

  result.diagnostics.xtdCoverageExpansions =
      environment.xtdCurrent
          ? environment.xtdCurrent->expansionCount() - xtdExpansionsBefore
          : 0;
  result.diagnostics.xtdSamples =
      environment.xtdCurrent
          ? environment.xtdCurrent->sampleCount() - xtdSamplesBefore
          : 0;
  if (!found) {
    result.visualization.isochrones =
        latest.isochrones.empty() ? forwardIsochrones : latest.isochrones;
    result.status = latest.failure;
    result.message = latest.reason;
    return result;
  }

  result.visualization.isochrones =
      latest.isochrones.empty() ? forwardIsochrones : latest.isochrones;

  calculateResultSummaries(result);
  reportProgress(request, RoutingProgressStage::Validation, result.diagnostics);
  RouteValidator validator;
  result.validation = validator.validate(request, environment, performance,
                                         result.legs, &result.diagnostics);
  result.diagnostics.validationSamples += result.validation.samples;
  if (!result.validation.passed) {
    result.status = RoutingStatus::ValidationFailure;
    result.message = result.validation.failureReason;
    result.legs.clear();
    return result;
  }
  result.sourceTransitions = result.validation.sourceTransitions;
  result.environment = result.validation.environment;
  result.status = result.solverPath == SolverPath::ReverseRecovery
                      ? RoutingStatus::CompleteUsingReverseRecovery
                  : result.solverPath == SolverPath::FrontierRecovery
                      ? RoutingStatus::CompleteUsingFrontierRecovery
                  : result.solverPath == SolverPath::GraphFallback
                      ? RoutingStatus::CompleteUsingGraphFallback
                      : RoutingStatus::Complete;
  result.message = "route passed independent chronological forward validation";
  reportProgress(request, RoutingProgressStage::Complete, result.diagnostics);
  return result;
}

RoutingResult professional_policy::detail::solveNative(const RoutingRequest& request,
    const RoutingEnvironment& environment, const Options& options,
    Diagnostics& diagnostics) {
  return Solver{options, diagnostics}.route(request, environment);
}

RoutingResult professional_policy::detail::solveProfessional(
    const RoutingRequest& request, const RoutingEnvironment& environment,
    const RoutingResult* quickIncumbent, const Options& options, Diagnostics& diagnostics) {
  const bool quickComplete =
      quickIncumbent &&
      (quickIncumbent->status == RoutingStatus::Complete ||
       quickIncumbent->status == RoutingStatus::CompleteUsingReverseRecovery ||
       quickIncumbent->status == RoutingStatus::CompleteUsingFrontierRecovery ||
       quickIncumbent->status == RoutingStatus::CompleteUsingGraphFallback) &&
      quickIncumbent->validation.passed && !quickIncumbent->legs.empty() &&
      quickIncumbent->legs.front().startTime == request.departure &&
      distanceNm(quickIncumbent->legs.front().start, request.start) < 0.05 &&
      distanceNm(quickIncumbent->legs.back().end, request.destination) < 0.05 &&
      (options.policy!=Policy::Sanity || quickIncumbent->legs.back().endTime<=
          request.departure+request.limits.maximumRouteDuration);
  const bool coastalIncumbent = quickComplete &&
      quickIncumbent->searchVariant == "coastal-professional-incumbent";

  RoutingRequest adaptive = request;
  const double passageNm = distanceNm(request.start, request.destination);
  double bestGainKnots = 0.0;
  double selectedOffsetNm = 0.0;
  unsigned selectedSamples = 0;
  // This tiny weather survey estimates velocity made good along plausible
  // offshore lanes before the expensive forward fan starts. It is evidence
  // for search ordering only: every resulting motion and route still passes
  // Professional's ordinary constraints and independent replay.
  const bool fastestObjective =
      request.objective.kind == ObjectiveKind::Fastest ||
      request.objective.kind == ObjectiveKind::FastestUnderSafetyLimits ||
      request.objective.kind == ObjectiveKind::RobustFastest;
  if (options.policy == Policy::Sanity && options.deriveMotionEnvelope &&
      adaptive.options.useGraphFallback && environment.landAndBoundaries &&
      finitePoint(request.start) && finitePoint(request.destination)) {
    PolarPerformanceModel fallback(request.vessel);
    const VesselPerformanceModel& performance = environment.performance
        ? *environment.performance : fallback;
    const auto resolved = internal::resolveEnvironment(request, environment,
        request.start, request.departure);
    if (performance.valid() && resolved.failureStatus == RoutingStatus::Complete &&
        hardEnvironmentConstraints(request, resolved.snapshot)) {
      const double bearing = initialBearingDegrees(request.start, request.destination);
      const double radians = bearing * std::numbers::pi / 180.0;
      const double tws = vectorMagnitudeKnots(resolved.snapshot.wind.velocity);
      double lateralSpeed = 0;
      bool motionAvailable = false;
      for (double heading : headings(request.options.refinedHeadingStepDegrees,
               bearing, request.options.adaptiveHeadings,
               request.options.refinedHeadingStepDegrees,
               request.options.maximumSearchAngleDegrees)) {
        const double twa = trueWindAngleDegrees(resolved.snapshot.wind.velocity, heading);
        for (const auto& candidate : performance.candidatesAt(request.start,
                 request.departure, tws, twa, resolved.snapshot.waves,
                 PropulsionMode::Sail, Duration{})) {
          if (!candidate.valid || !hardMotionConstraints(request, resolved.snapshot,
                  heading, candidate, performance, request.start, request.departure))
            continue;
          const auto water = speedDirectionToVector(candidate.speedThroughWaterKnots, heading);
          const auto current = resolved.snapshot.current.velocity;
          const double across = (water.eastKnots+current.eastKnots)*std::cos(radians)
              - (water.northKnots+current.northKnots)*std::sin(radians);
          if (!std::isfinite(across)) continue;
          lateralSpeed = std::max(lateralSpeed,std::abs(across));
          motionAvailable = true;
        }
      }
      if (motionAvailable) {
        // One nominal motion's lateral footprint, with at least one spatial
        // cell diagonal. Both scale with this vessel, weather and resolution.
        // This is initial work ordering, not a route-clearance certificate.
        const double motionNm = lateralSpeed * request.options.timeStep.count()/3600.0;
        const double cellDiagonalNm = std::sqrt(2.0)*request.options.spatialCellNm;
        double width = std::max(cellDiagonalNm,
            motionNm+request.constraints.landSafetyMarginNm);
        width = std::min(width,request.options.maximumGraphCorridorWidthNm);
        if (std::isfinite(width) && width>0) {
          diagnostics.motionEnvelopeNm=width;
        }
      }
    }
  }
  if (passageNm >= 400.0 && fastestObjective && environment.grib) {
    PolarPerformanceModel fallbackPerformance(request.vessel);
    const VesselPerformanceModel& performance = environment.performance
        ? *environment.performance : fallbackPerformance;
    const double directBearing =
        initialBearingDegrees(request.start, request.destination);
    const std::array<double, 3> fractions{0.2, 0.5, 0.8};
    const auto score = [&](GeoPoint point, TimePoint time) {
      const WindSample wind = environment.grib->wind(point, time);
      if (!wind.available) return std::numeric_limits<double>::quiet_NaN();
      const WaveSample waves = request.environment.useWaves
          ? environment.grib->waves(point, time) : WaveSample{};
      const double bearing = initialBearingDegrees(point, request.destination);
      const double windKnots = vectorMagnitudeKnots(wind.velocity);
      double best = -std::numeric_limits<double>::infinity();
      const int surveyAngle = std::clamp(
          static_cast<int>(std::floor(
              request.options.maximumSearchAngleDegrees)), 0, 90);
      for (int angle = -surveyAngle; angle <= surveyAngle; angle += 15) {
        const double heading = normalizeHeading(bearing + angle);
        const double twa = trueWindAngleDegrees(wind.velocity, heading);
        for (const PerformanceCandidate& candidate :
             performance.candidatesAt(point, time, windKnots, twa, waves,
                                      PropulsionMode::Sail, Duration{})) {
          if (candidate.valid && candidate.speedThroughWaterKnots > 0.0)
            best = std::max(best, candidate.speedThroughWaterKnots *
                std::cos(angle * std::numbers::pi / 180.0));
        }
      }
      return std::isfinite(best) ? best
          : std::numeric_limits<double>::quiet_NaN();
    };
    std::array<GeoPoint, 3> centerPoints;
    std::array<TimePoint, 3> times;
    std::array<double, 3> centerScores;
    for (std::size_t i = 0; i < fractions.size(); ++i) {
      centerPoints[i] = destinationPoint(
          request.start, directBearing, passageNm * fractions[i]);
      times[i] = request.departure + Duration{static_cast<std::int64_t>(
          std::llround(passageNm * fractions[i] / 5.0 * 3600.0))};
      centerScores[i] = score(centerPoints[i], times[i]);
    }
    for (double offsetNm : {80.0, 160.0}) {
      for (double side : {-1.0, 1.0}) {
        double gain = 0.0;
        double center = 0.0;
        unsigned samples = 0;
        for (std::size_t i = 0; i < fractions.size(); ++i) {
          if (!std::isfinite(centerScores[i])) continue;
          const GeoPoint lane = destinationPoint(
              centerPoints[i], directBearing + side * 90.0, offsetNm);
          const double laneScore = score(lane, times[i]);
          if (!std::isfinite(laneScore)) continue;
          gain += laneScore - centerScores[i];
          center += centerScores[i];
          ++samples;
        }
        if (samples < 2) continue;
        const double meanGain = gain / samples;
        const double meanCenter = center / samples;
        if (meanGain >= std::max(0.4, meanCenter * 0.08) &&
            meanGain > bestGainKnots) {
          bestGainKnots = meanGain;
          selectedOffsetNm = offsetNm;
          selectedSamples = samples;
        }
      }
    }
    if (selectedOffsetNm > 0.0) {
      // The sparse fringe reaches the surveyed lane without retaining its
      // entire width on every layer. A full-width Pacific trial added over
      // two million shoreline checks for less than four minutes' passage gain.
      const double suggestedCoreNm = std::ceil(
          (selectedOffsetNm + 5.0) / 15.0) * 10.0;
      adaptive.options.graphCorridorWidthNm = std::max(
          adaptive.options.graphCorridorWidthNm,
          std::min(180.0, suggestedCoreNm));
    }
  }
  RoutingResult broadInitial;
  const bool unrestrictedInitialTried = options.policy == Policy::Sanity &&
      options.unrestrictedFirst && options.focusForwardCorridor &&
      (!quickComplete || coastalIncumbent) &&
      fastestObjective && adaptive.options.useGraphFallback;
  if (unrestrictedInitialTried) {
    Context observer{options,diagnostics};
    observer.emit("unrestricted_initial","begin","no forward corridor or fringe",
        request.start,request.departure,RoutingDiagnostics{});
    auto broadOptions=options;
    broadOptions.focusForwardCorridor=false;
    broadOptions.adaptiveCorridor=false;
    broadOptions.unrestrictedFirst=false;
    // The first unrestricted pass can find a quicker route in waters where
    // the focused search cannot. A coastal route makes it safe to skip
    // repeating an unsuccessful broad pass at every higher effort tier.
    broadInitial = coastalIncumbent
        ? Solver{broadOptions,diagnostics}.routeThroughEffortTier(adaptive,environment,100)
        : Solver{broadOptions,diagnostics}.route(adaptive,environment);
    observer.emit("unrestricted_initial","end",toString(broadInitial.status),
        request.destination,broadInitial.legs.empty()?request.departure:broadInitial.legs.back().endTime,
        broadInitial.diagnostics);
    if (request.cancellation.cancelled() || broadInitial.status==RoutingStatus::Cancelled) {
      broadInitial.status=RoutingStatus::Cancelled;
      broadInitial.message="routing cancelled";
      broadInitial.legs.clear();broadInitial.validation.passed=false;
      return broadInitial;
    }
  }
  const bool broadInitialComplete = unrestrictedInitialTried &&
      broadInitial.validation.passed && !broadInitial.legs.empty();
  RoutingRequest focusedRequest=adaptive;
  if (options.policy==Policy::Sanity && options.unrestrictedFirst && quickComplete && fastestObjective)
    focusedRequest.limits.maximumRouteDuration=std::min(
        focusedRequest.limits.maximumRouteDuration,quickIncumbent->metrics.elapsed);
  if (unrestrictedInitialTried) {
    if (broadInitialComplete)
      focusedRequest.limits.maximumRouteDuration=std::min(
          focusedRequest.limits.maximumRouteDuration,broadInitial.metrics.elapsed);
    if (quickComplete)
      focusedRequest.limits.maximumRouteDuration=std::min(
          focusedRequest.limits.maximumRouteDuration,quickIncumbent->metrics.elapsed);
    Context observer{options,diagnostics};
    observer.emit("focused_comparison","begin",
        "horizon_s="+std::to_string(focusedRequest.limits.maximumRouteDuration.count()),
        request.start,request.departure,RoutingDiagnostics{});
  }
  const unsigned focusedTier = broadInitialComplete
      ? std::max(100U, broadInitial.diagnostics.completedEffortPercent) : 100U;
  Solver solver{options, diagnostics};
  RoutingResult result;
  if (broadInitialComplete) {
    result = solver.routeThroughEffortTier(focusedRequest, environment, focusedTier, focusedTier);
  } else if (coastalIncumbent) {
    // The route is already viable. Use the selected effort for one bounded
    // comparison instead of restarting the approach at every smaller tier.
    const auto effort = normalizedRoutingEffort(request.options.routingEffortPercent);
    result = solver.routeThroughEffortTier(focusedRequest, environment, effort, effort);
  } else if (quickComplete) {
    result = solver.routeThroughEffortTier(focusedRequest, environment, 100);
  } else {
    result = solver.route(focusedRequest, environment);
  }
  // Cancellation of the whole request dominates both incumbents, including
  // a cancellation delivered after candidate acceptance or during replay.
  // Keep the instrumented baseline policy unchanged for comparisons.
  if (options.policy==Policy::Sanity && request.cancellation.cancelled()) {
    result.status=RoutingStatus::Cancelled;
    result.message="routing cancelled";
    result.legs.clear();
    result.validation.passed=false;
    return result;
  }
  if (result.status == RoutingStatus::Cancelled)
    return result;
  std::ostringstream survey;
  survey << "Professional weather scout: passage_nm=" << passageNm
         << " lane_offset_nm=" << selectedOffsetNm
         << " mean_vmg_gain_kn=" << bestGainKnots
         << " samples=" << selectedSamples
         << " initial_core_nm=" << adaptive.options.graphCorridorWidthNm;
  const bool professionalComplete =
      (result.status == RoutingStatus::Complete ||
       result.status == RoutingStatus::CompleteUsingReverseRecovery ||
       result.status == RoutingStatus::CompleteUsingFrontierRecovery ||
       result.status == RoutingStatus::CompleteUsingGraphFallback) &&
      result.validation.passed;
  const bool selectQuick = quickComplete &&
      (!professionalComplete ||
       quickIncumbent->metrics.elapsed <= result.metrics.elapsed);
  std::ostringstream comparison;
  comparison << (coastalIncumbent ? "Professional comparison: coastal="
                                  : "Professional comparison: quick=")
             << (quickIncumbent ? toString(quickIncumbent->status) : "not_run")
             << (coastalIncumbent ? " coastal_passage_s=" : " quick_passage_s=")
             << (quickComplete ? quickIncumbent->metrics.elapsed.count() : -1)
             << " professional=" << toString(result.status)
             << " professional_passage_s="
             << (professionalComplete ? result.metrics.elapsed.count() : -1);
  const std::uint64_t nativeGenerated = result.diagnostics.cumulativeGeneratedStates +
      broadInitial.diagnostics.cumulativeGeneratedStates;
  const unsigned comparisonEffort = result.diagnostics.completedEffortPercent
      ? result.diagnostics.completedEffortPercent
      : result.diagnostics.effortTiersAttempted.empty() ? 100U
          : result.diagnostics.effortTiersAttempted.back();
  RoutingResult selected = selectQuick ? *quickIncumbent
                                       : std::move(result);
  bool selectedFromQuick = selectQuick;
  if (broadInitialComplete && (!selected.validation.passed ||
      broadInitial.metrics.elapsed < selected.metrics.elapsed)) {
    selected=std::move(broadInitial);
    selectedFromQuick=false;
  }
  if (unrestrictedInitialTried) {
    std::ostringstream note;
    note << "Professional unrestricted initial: validated=" << broadInitialComplete
         << " broad_generated=" << broadInitial.diagnostics.cumulativeGeneratedStates
         << " focused_horizon_s=" << focusedRequest.limits.maximumRouteDuration.count()
         << " focused_tier_cap=" << (broadInitialComplete ? focusedTier
             : normalizedRoutingEffort(request.options.routingEffortPercent));
    selected.diagnostics.stageStopReasons.push_back(note.str());
  }
  const auto complete = [](const RoutingResult& candidate) {
    return candidate.validation.passed && !candidate.legs.empty() &&
        (candidate.status == RoutingStatus::Complete ||
         candidate.status == RoutingStatus::CompleteUsingReverseRecovery ||
         candidate.status == RoutingStatus::CompleteUsingFrontierRecovery ||
         candidate.status == RoutingStatus::CompleteUsingGraphFallback);
  };
  const auto retryable = [](RoutingStatus status) {
    return status == RoutingStatus::NoFeasibleRoute ||
        status == RoutingStatus::SearchIncomplete ||
        status == RoutingStatus::ResourceLimitReached ||
        status == RoutingStatus::ValidationFailure;
  };
  const auto worthRevisiting = [&]() {
    if (!complete(selected)) return retryable(selected.status);
    if (std::isfinite(options.corridorQualityDistanceRatio) &&
        options.corridorQualityDistanceRatio > 0)
      return passageNm > 0 && selected.metrics.distanceNm >
          passageNm * std::max(1.0,options.corridorQualityDistanceRatio);
    // Re-entering a cell after leaving it indicates a temporal/geographic
    // revisit. It may be legitimate tidal sailing; it only schedules a
    // comparison and never invalidates or penalises the incumbent.
    std::set<std::pair<int,int>> visited;
    std::optional<std::pair<int,int>> previous;
    const auto revisit = [&](GeoPoint position) {
      Node node;node.position=position;
      const auto key=stateCell(request,node,request.options.spatialCellNm,
          request.options.dominanceHeadingToleranceDegrees);
      const std::pair<int,int> cell{std::get<0>(key),std::get<1>(key)};
      if (previous && *previous==cell) return false;
      previous=cell;
      return !visited.insert(cell).second;
    };
    if (revisit(selected.legs.front().start)) return true;
    for (const auto& leg : selected.legs) if (revisit(leg.end)) return true;
    return false;
  };
  if (options.policy == Policy::Sanity && options.adaptiveCorridor &&
      options.unrestrictedRecovery && options.focusForwardCorridor &&
      !options.unrestrictedFirst && !unrestrictedInitialTried &&
      fastestObjective && adaptive.options.useGraphFallback && nativeGenerated &&
      worthRevisiting()) {
    const double fraction = std::isfinite(options.corridorWorkFraction)
        ? std::clamp(options.corridorWorkFraction, 0.0, 1.0) : 0.0;
    diagnostics.corridorGeneratedBudget = static_cast<std::uint64_t>(
        static_cast<long double>(nativeGenerated) * fraction);
    if (diagnostics.corridorGeneratedBudget) {
      const auto began = std::chrono::steady_clock::now();
      const auto deadline = options.maximumCorridorMilliseconds
          ? began + std::chrono::milliseconds{options.maximumCorridorMilliseconds}
          : std::chrono::steady_clock::time_point::max();
      auto recoveryOptions = options;
      recoveryOptions.focusForwardCorridor = false;
      recoveryOptions.adaptiveCorridor = false;
      RoutingRequest recovery = adaptive;
      recovery.cancellation = request.cancellation.bounded(deadline, {});
      if (complete(selected))
        recovery.limits.maximumRouteDuration = std::min(
            recovery.limits.maximumRouteDuration, selected.metrics.elapsed);
      Context observer{options, diagnostics};
      observer.emit("unrestricted_recovery", "begin", "original departure; no forward corridor or fringe",
          request.start, request.departure, selected.diagnostics);
      auto alternative = Solver{recoveryOptions, diagnostics}.routeThroughEffortTier(
          recovery, environment, comparisonEffort, comparisonEffort,
          diagnostics.corridorGeneratedBudget);
      diagnostics.corridorGenerated += alternative.diagnostics.cumulativeGeneratedStates;
      diagnostics.corridorLandChecks += alternative.diagnostics.landChecks;
      const auto previousElapsed = selected.metrics.elapsed;
      bool accepted = false;
      if (complete(alternative) && !recovery.cancellation.cancelled() &&
          (!complete(selected) || alternative.metrics.elapsed < selected.metrics.elapsed)) {
        PolarPerformanceModel fallback(request.vessel);
        const VesselPerformanceModel& performance = environment.performance
            ? *environment.performance : fallback;
        auto replayRequest = request;
        replayRequest.cancellation = recovery.cancellation;
        const auto replay = RouteValidator{}.validate(replayRequest, environment,
            performance, alternative.legs, &alternative.diagnostics);
        alternative.diagnostics.validationSamples += replay.samples;
        if (replay.passed && !recovery.cancellation.cancelled()) {
          alternative.validation = replay;
          selected = std::move(alternative);
          selectedFromQuick = false;
          ++diagnostics.corridorAccepted;
          accepted = true;
          if (previousElapsed > Duration::zero())
            diagnostics.corridorSaved += previousElapsed-selected.metrics.elapsed;
        }
      }
      diagnostics.corridorMilliseconds += std::chrono::duration<double,std::milli>(
          std::chrono::steady_clock::now()-began).count();
      diagnostics.corridorBudgetExhausted =
          (!request.cancellation.cancelled() && recovery.cancellation.cancelled()) ||
          alternative.status == RoutingStatus::ResourceLimitReached;
      observer.emit("unrestricted_recovery", accepted ? "accepted" : "retained_incumbent",
          "original constraints and chronological replay", request.destination,
          selected.legs.empty() ? request.departure : selected.legs.back().endTime,
          selected.diagnostics);
      std::ostringstream note;
      note << "unrestricted recovery: forward_corridor=none fringe=none"
           << " accepted=" << accepted
           << " pilot_generated=" << nativeGenerated
           << " generated=" << diagnostics.corridorGenerated
           << " generated_budget=" << diagnostics.corridorGeneratedBudget
           << " comparison_effort=" << comparisonEffort
           << " saved_s=" << diagnostics.corridorSaved.count();
      selected.diagnostics.stageStopReasons.push_back(note.str());
    }
  }
  // Preserve the independently validated first-pass/Quick incumbent. Merely
  // replacing one fixed width with a larger constant can lose that result
  // under capped Pareto/sector frontiers. Instead, reopen the original
  // departure (and hence its original tide/weather phase) only when useful
  // motion was excluded and the selected route is circuitous, or no route
  // survived. Width comes from those integrated motions, not a new NM limit.
  if (options.policy == Policy::Sanity && options.adaptiveCorridor &&
      !options.unrestrictedRecovery &&
      !options.unrestrictedFirst && !unrestrictedInitialTried &&
      fastestObjective && environment.landAndBoundaries &&
      adaptive.options.useGraphFallback && options.maximumCorridorPasses &&
      nativeGenerated && worthRevisiting()) {
    const auto began = std::chrono::steady_clock::now();
    const auto deadline = options.maximumCorridorMilliseconds
        ? began + std::chrono::milliseconds{options.maximumCorridorMilliseconds}
        : std::chrono::steady_clock::time_point::max();
    const double fraction = std::isfinite(options.corridorWorkFraction)
        ? std::clamp(options.corridorWorkFraction, 0.0, 1.0) : 0.0;
    diagnostics.corridorGeneratedBudget = static_cast<std::uint64_t>(
        static_cast<long double>(nativeGenerated) * fraction);
    const Duration originalElapsed = selected.metrics.elapsed;
    double previousWidth = adaptive.options.graphCorridorWidthNm;
    for (unsigned pass = 0; pass < options.maximumCorridorPasses &&
         worthRevisiting(); ++pass) {
      if (request.cancellation.cancelled()) break;
      if (std::chrono::steady_clock::now() >= deadline ||
          diagnostics.corridorGenerated >= diagnostics.corridorGeneratedBudget) {
        diagnostics.corridorBudgetExhausted = true;
        break;
      }
      double width = std::max(diagnostics.deferredCrossTrackNm,
          diagnostics.motionEnvelopeNm);
      if (!std::isfinite(width) || width <= previousWidth) break;
      width = std::min(std::nextafter(width,
          std::numeric_limits<double>::infinity()),
          adaptive.options.maximumGraphCorridorWidthNm);
      if (!std::isfinite(width) || width <= previousWidth) break;
      previousWidth = width;
      diagnostics.corridorWidthsNm.push_back(width);
      RoutingRequest expanded = adaptive;
      expanded.options.graphCorridorWidthNm = width;
      diagnostics.useMotionFringe = options.deriveMotionEnvelope;
      expanded.cancellation = request.cancellation.bounded(deadline, {});
      // Reuse the refinement tier the compatibility solve actually required.
      // An 08:30 production case needed 400%; repeating only 100% exhausted
      // neither its work allowance nor the useful refinement strategies.
      // Apply the shared remaining ceiling after tier scaling, rather than
      // multiplying a child limit and accidentally enlarging higher tiers.
      const auto remaining = diagnostics.corridorGeneratedBudget - diagnostics.corridorGenerated;
      if (complete(selected))
        expanded.limits.maximumRouteDuration = std::min(
            expanded.limits.maximumRouteDuration, selected.metrics.elapsed);
      Context observer{options, diagnostics};
      observer.emit("corridor", "begin", std::to_string(width),
          request.start, request.departure, selected.diagnostics);
      // A separate observed-tier attempt keeps old native/reverse budgets
      // intact. Its bounded child can expire without cancelling the parent.
      auto alternative = Solver{options, diagnostics}.routeThroughEffortTier(
          expanded, environment, comparisonEffort, comparisonEffort, remaining);
      diagnostics.corridorGenerated += alternative.diagnostics.cumulativeGeneratedStates;
      diagnostics.corridorLandChecks += alternative.diagnostics.landChecks;
      const bool better = complete(alternative) &&
          (!complete(selected) || alternative.metrics.elapsed < selected.metrics.elapsed);
      bool accepted = false;
      if (better && !expanded.cancellation.cancelled()) {
        PolarPerformanceModel fallback(request.vessel);
        const VesselPerformanceModel& performance = environment.performance
            ? *environment.performance : fallback;
        RoutingRequest replayRequest = request;
        replayRequest.cancellation = expanded.cancellation;
        const auto replay = RouteValidator{}.validate(replayRequest, environment,
            performance, alternative.legs, &alternative.diagnostics);
        alternative.diagnostics.validationSamples += replay.samples;
        if (replay.passed && !expanded.cancellation.cancelled()) {
          alternative.validation = replay;
          selected = std::move(alternative);
          selectedFromQuick = false;
          ++diagnostics.corridorAccepted;
          accepted = true;
        }
      }
      observer.emit("corridor", accepted ? "accepted" : "retained_incumbent",
          std::to_string(width), request.destination,
          selected.legs.empty() ? request.departure : selected.legs.back().endTime,
          selected.diagnostics);
      if (accepted) break;
      if (expanded.cancellation.cancelled() && !request.cancellation.cancelled()) {
        diagnostics.corridorBudgetExhausted = true;
        break;
      }
    }
    diagnostics.corridorMilliseconds += std::chrono::duration<double,std::milli>(
        std::chrono::steady_clock::now() - began).count();
    if (originalElapsed > Duration::zero() && complete(selected))
      diagnostics.corridorSaved += std::max(Duration::zero(),
          originalElapsed - selected.metrics.elapsed);
    if (!diagnostics.corridorWidthsNm.empty()) {
      std::ostringstream note;
      note << "adaptive corridor: learned cores_nm=";
      for (double width : diagnostics.corridorWidthsNm) note << width << ',';
      note << " accepted=" << diagnostics.corridorAccepted
           << " saved_s=" << diagnostics.corridorSaved.count()
           << " generated=" << diagnostics.corridorGenerated
           << " generated_budget=" << diagnostics.corridorGeneratedBudget
           << " comparison_effort=" << comparisonEffort
           << " optional_deadline_ms=" << options.maximumCorridorMilliseconds;
      selected.diagnostics.stageStopReasons.push_back(note.str());
    }
  }
  if (options.policy == Policy::Sanity)
    selected.diagnostics.cumulativeGeneratedStates = nativeGenerated + diagnostics.corridorGenerated;
  if (options.policy == Policy::Sanity && request.cancellation.cancelled()) {
    selected.status = RoutingStatus::Cancelled;
    selected.message = "routing cancelled";
    selected.legs.clear();
    selected.validation.passed = false;
    return selected;
  }
  selected.diagnostics.stageStopReasons.insert(
      selected.diagnostics.stageStopReasons.begin(), survey.str());
  selected.diagnostics.stageStopReasons.insert(
      selected.diagnostics.stageStopReasons.begin(), comparison.str());
  selected.diagnostics.stageStopReasons.insert(
      selected.diagnostics.stageStopReasons.begin(),
      std::string(coastalIncumbent ? "Professional coastal incumbent: "
                                   : "Professional Quick incumbent: ") +
          std::string(quickComplete ? "validated" : "unavailable") +
          "; Professional tier cap=" +
          std::to_string(quickComplete && !coastalIncumbent ? 100 :
              request.options.routingEffortPercent) +
          "% ; selected=" + (selectedFromQuick
              ? (coastalIncumbent ? quickIncumbent->engineIdentity : "Quick")
              : "Professional"));
  return selected;
}


RoutingResult RoutingEngine::route(const RoutingRequest& request,
    const RoutingEnvironment& environment) const {
  professional_policy::Options options;
  options.policy=professional_policy::Policy::Baseline;
  professional_policy::Diagnostics diagnostics;
  return Solver{options,diagnostics}.route(request,environment);
}
RoutingResult RoutingEngine::routeThroughEffortTier(const RoutingRequest& request,
    const RoutingEnvironment& environment,unsigned maximumEffortTier) const {
  professional_policy::Options options;
  options.policy=professional_policy::Policy::Baseline;
  professional_policy::Diagnostics diagnostics;
  return Solver{options,diagnostics}.routeThroughEffortTier(request,environment,maximumEffortTier);
}
RoutingResult ProfessionalEngine::route(const RoutingRequest& request,
    const RoutingEnvironment& environment) const {
  return route(request,environment,nullptr);
}
RoutingResult ProfessionalEngine::route(const RoutingRequest& request,
    const RoutingEnvironment& environment,const RoutingResult* quick) const {
  professional_policy::Options options;
  options.runInternalQuick=false; // supplied by the host's existing adapter
  professional_policy::Diagnostics diagnostics;
  return professional_policy::detail::solveProfessional(request,environment,quick,options,diagnostics);
}
}  // namespace supercpn::weather_routing
