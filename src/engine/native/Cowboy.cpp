// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/native/Cowboy.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <vector>
#include <wx/wx.h>

#include "RouteMap.h"
#include "../../../vendor/cowboy/include/CowboyHost.h"
#include "../../../vendor/cowboy/include/RouteMap.h"
#include "../../../vendor/weather-routing-engine/src/MotionKernel.h"
#include "../../../vendor/weather-routing-engine/src/RoutingInternal.h"

namespace wr = supercpn::weather_routing;

namespace cowboy_legacy {
namespace {

struct ProposalContext {
  const wr::RoutingRequest& request;
  const wr::RoutingEnvironment& environment;
  wr::RoutingDiagnostics& diagnostics;
  const std::chrono::steady_clock::time_point deadline;
  wr::TimePoint weatherTime;
  std::uint64_t livePositions{};
  bool budgetExhausted{};

  bool stopped() const {
    return request.cancellation.cancelled() || budgetExhausted ||
           std::chrono::steady_clock::now() >= deadline;
  }
};

thread_local ProposalContext* context = nullptr;

wr::GeoPoint point(double lat, double lon) {
  return {lat, wr::normalizeLongitude(lon)};
}

wr::TimePoint timePoint(const wxDateTime& time) {
  return wr::TimePoint{wr::Duration{time.GetTicks()}};
}

std::optional<wr::internal::MotionState> motionStateAt(
    const Position& position, wr::TimePoint time) {
  const auto location = point(position.lat, position.lon);
  if (position.incomingMotion) {
    const auto& state = position.incomingMotion->state;
    // Merging contours can introduce synthetic points. Only expand a state
    // whose recorded sailing or motoring leg actually reached this point.
    if (state.time == time && wr::distanceNm(state.position, location) < 1e-6)
      return state;
    return {};
  }
  const auto& request = context->request;
  if (position.parent || time != request.departure ||
      wr::distanceNm(location, request.start) >= 1e-6)
    return {};
  wr::internal::MotionState state;
  state.position = request.start;
  state.time = request.departure;
  const auto& land = context->environment.landAndBoundaries;
  state.departureEgressActive = land && request.constraints.landSafetyMarginNm > 0 &&
      land->distanceToForbiddenNm(state.position) < request.constraints.landSafetyMarginNm;
  return state;
}

bool readWeather(int setting, const wxDateTime& time, double lat, double lon,
                 double& direction, double& speed) {
  if (context->stopped()) return false;
  context->weatherTime = timePoint(time);
  const auto sample = wr::internal::resolveEnvironment(
      context->request, context->environment, point(lat, lon), context->weatherTime);
  ++context->diagnostics.weatherSamples;
  if (sample.failureStatus != wr::RoutingStatus::Complete) return false;
  const auto current = sample.snapshot.current.velocity;
  const auto wind = sample.snapshot.wind.velocity;
  if (setting == 0) {
    // Legacy expects meteorological wind over ground. The native provider
    // supplies a velocity vector over water. Restore current before the
    // legacy search applies its own water-relative conversion.
    const wr::Vector2 windOverGround{wind.eastKnots + current.eastKnots,
                                    wind.northKnots + current.northKnots};
    direction = wr::normalizeHeading(wr::vectorDirectionToDegrees(windOverGround) + 180.0);
    speed = wr::vectorMagnitudeKnots(windOverGround);
  } else {
    direction = wr::vectorDirectionToDegrees(current);
    speed = wr::vectorMagnitudeKnots(current);
  }
  return true;
}

class ContourSearch final : public RouteMap {
public:
  using RouteMap::origin;
  bool TestAbort() override { return context->stopped(); }
  void Lock() override {}
  void Unlock() override {}
};

struct ContextBinding {
  explicit ContextBinding(ProposalContext& active) { context = &active; }
  ~ContextBinding() {
    RouteMap::Positions.clear();
    context = nullptr;
  }
};

}  // namespace

Json::Value g_ReceivedJSONMsg;
wxString g_ReceivedMessage;

void SendPluginMessage(wxString, wxString) {}

bool PlugIn_GSHHS_CrossesLand(double lat, double lon, double nextLat, double nextLon) {
  if (context->stopped()) return true;
  ++context->diagnostics.landChecks;
  const auto& land = context->environment.landAndBoundaries;
  return land && land->segmentForbiddenAt(point(lat, lon), point(nextLat, nextLon),
                                         context->weatherTime, 0.0);
}

bool AdmitProposal() {
  if (context->diagnostics.generatedStates >= context->request.limits.maximumGeneratedStates)
    context->budgetExhausted = true;
  if (context->stopped()) return false;
  ++context->diagnostics.generatedStates;
  return true;
}

void PositionCreated() {
  const auto live = ++context->livePositions;
  context->diagnostics.retainedStates = std::max(context->diagnostics.retainedStates, live);
  if (live > context->request.limits.maximumRetainedStates)
    context->budgetExhausted = true;
}

void PositionDestroyed() { --context->livePositions; }

bool AllowMotorHeadings(const Position& position, const RouteMapConfiguration& cfg) {
  if (context->stopped() || cfg.MotorDegreeSteps.size() == cfg.DegreeSteps.size()) return false;
  const auto from = motionStateAt(position, timePoint(cfg.time));
  if (!from) return false;
  const auto sample = wr::internal::resolveEnvironment(
      context->request, context->environment, from->position, from->time);
  ++context->diagnostics.weatherSamples;
  const double outsideAngle = context->request.constraints.minimumTrueWindAngleDegrees > 0 ? 0 : 180;
  return sample.failureStatus == wr::RoutingStatus::Complete &&
      wr::sailingAngleAllowed(context->request, *context->environment.performance,
          from->position, from->time, wr::vectorMagnitudeKnots(sample.snapshot.wind.velocity),
          outsideAngle, sample.snapshot.waves, wr::PropulsionMode::Motor,
          wr::ProfileRole::MotorOnly);
}

std::shared_ptr<const CheckedMotion> CheckContourMotion(
    const Position& position, const RouteMapConfiguration& cfg, double heading) {
  if (context->stopped()) return {};
  const auto from = motionStateAt(position, timePoint(cfg.time));
  if (!from) return {};
  const auto step = timePoint(cfg.time + wxTimeSpan(0, 0, cfg.UsedDeltaTime)) - from->time;
  auto motions = wr::internal::checkedMotion(context->request, context->environment,
      *context->environment.performance, *from, wr::normalizeHeading(heading),
      step, std::chrono::minutes{5}, context->diagnostics, nullptr);
  const auto best = std::max_element(motions.begin(), motions.end(), [&](const auto& a, const auto& b) {
    return wr::distanceNm(from->position, a.state.position) <
           wr::distanceNm(from->position, b.state.position);
  });
  if (best == motions.end()) return {};
  return std::make_shared<CheckedMotion>(std::move(*best));
}

}  // namespace cowboy_legacy

namespace weather_routing::native {
namespace {

using cowboy_legacy::ContourSearch;
using cowboy_legacy::point;
using cowboy_legacy::timePoint;
constexpr double kArrivalToleranceNm = 0.01;

wr::RoutingResult failure(wr::RoutingResult result, wr::RoutingStatus status,
                          std::string reason) {
  result.legs.clear();
  result.validation.passed = false;
  result.status = status;
  result.message = std::move(reason);
  return result;
}

bool checkPoweredArrival(const cowboy_legacy::IsoChron& contour,
                         cowboy_legacy::ProposalContext& context,
                         wr::RoutingResult& result) {
  const auto time = timePoint(contour.time);
  const auto window = std::max(wr::Duration{std::chrono::hours{2}},
      timePoint(contour.time + wxTimeSpan(0, 0, contour.delta)) - time);
  const double range = std::max(15.0, context.request.vessel.propulsion.configuredMotorSpeedKnots *
      (window.count() / 3600.0));
  struct Approach {
    const cowboy_legacy::Position* position;
    double distance;
  };
  std::vector<Approach> nearest;
  auto collect = [&](auto&& self, const cowboy_legacy::IsoRouteList& routes) -> void {
    for (const auto* route : routes) {
      const auto* first = route->skippoints->point;
      const auto* position = first;
      do {
        if (context.stopped()) return;
        const auto location = point(position->lat, position->lon);
        const double distance = wr::distanceNm(location, context.request.destination);
        if (distance <= range && cowboy_legacy::motionStateAt(*position, time))
          nearest.push_back({position, distance});
        position = position->next;
      } while (position != first);
      self(self, route->children);
    }
  };
  collect(collect, contour.routes);
  constexpr std::size_t maximumApproaches = 4;
  const auto last = nearest.begin() + std::min(nearest.size(), maximumApproaches);
  std::partial_sort(nearest.begin(), last, nearest.end(),
                    [](const Approach& a, const Approach& b) { return a.distance < b.distance; });
  auto strict = context.request;
  strict.options.destinationToleranceNm = kArrivalToleranceNm;
  for (auto candidate = nearest.begin(); candidate != last; ++candidate) {
    if (!cowboy_legacy::AdmitProposal()) break;
    const auto from = cowboy_legacy::motionStateAt(*candidate->position, time);
    if (!from) continue;
    auto finish = wr::internal::checkedConnection(context.request, context.environment,
        *context.environment.performance, *from, window, context.diagnostics);
    if (!finish || !context.request.withinPassageTime(finish->state.time) ||
        (!result.legs.empty() && finish->state.time >= result.legs.back().endTime))
      continue;
    std::vector<wr::RouteLeg> legs;
    legs.push_back(std::move(finish->leg));
    for (auto* node = candidate->position; node && node->incomingMotion; node = node->parent)
      legs.push_back(node->incomingMotion->leg);
    std::reverse(legs.begin(), legs.end());
    auto validation = wr::RouteValidator{}.validate(strict, context.environment,
        *context.environment.performance, legs, &context.diagnostics);
    if (validation.passed) {
      result.legs = std::move(legs);
      result.validation = std::move(validation);
    }
  }
  return result.validation.passed;
}

bool replayWindSourceChange(const wr::RoutingRequest& request,
                            const wr::RoutingEnvironment& environment,
                            const cowboy_legacy::Position& origin,
                            cowboy_legacy::ProposalContext& context,
                            std::vector<wr::RouteLeg>& legs,
                            wr::RoutingResult& result) {
  const auto failed = result.validation.acceptedPrefixLegs;
  if (failed >= legs.size() || context.stopped()) return false;
  const auto& failedLeg = legs[failed];
  const auto startsUsingClimatology = [&](const wr::EnvironmentalSourceTransition& transition) {
    return transition.variable == wr::EnvironmentalVariable::Wind &&
           transition.previousSource == wr::EnvironmentalSource::GribForecast &&
           transition.newSource == wr::EnvironmentalSource::Climatology &&
           transition.time >= failedLeg.startTime && transition.time <= failedLeg.endTime;
  };
  if (std::none_of(result.validation.sourceTransitions.begin(),
                   result.validation.sourceTransitions.end(), startsUsingClimatology))
    return false;

  auto state = cowboy_legacy::motionStateAt(origin, request.departure);
  if (!state) return false;
  const auto& performance = *environment.performance;
  std::vector<wr::RouteLeg> replayed;
  replayed.reserve(legs.size());
  for (const auto& leg : legs) {
    if (!cowboy_legacy::AdmitProposal()) return false;
    const auto window = 2 * (leg.endTime - leg.startTime);
    auto sailed = &leg == &legs.back()
        ? wr::internal::checkedConnection(request, environment, performance, *state,
                                          window, result.diagnostics)
        : wr::internal::checkedWaypointConnection(request, environment, performance, *state,
                                                  leg.end, window, result.diagnostics);
    if (!sailed || !request.withinPassageTime(sailed->state.time)) return false;
    state = std::move(sailed->state);
    replayed.push_back(std::move(sailed->leg));
  }
  if (context.stopped()) return false;
  auto validation = wr::RouteValidator{}.validate(request, environment, performance,
                                                  replayed, &result.diagnostics);
  if (!validation.passed || context.stopped()) return false;
  legs = std::move(replayed);
  result.validation = std::move(validation);
  result.diagnostics.stageStopReasons.emplace_back(
      "Cowboy re-sailed the proposed track across the change from GRIB wind to climatology");
  return true;
}

}  // namespace

wr::RoutingResult RouteCowboy(const wr::RoutingRequest& request,
                              const wr::RoutingEnvironment& environment,
                              const RouteMapConfiguration& selected) {
  namespace legacy = cowboy_legacy;
  wr::RoutingResult result;
  result.engineIdentity = "cowboy";
  if (!environment.performance || selected.boat.Polars.empty())
    return failure(std::move(result), wr::RoutingStatus::InvalidPolar, "Cowboy requires a sailing polar");
  if (request.options.allowWaiting)
    return failure(std::move(result), wr::RoutingStatus::InvalidVesselConfiguration,
                   "Cowboy requires anchoring to be disabled");
  if (request.cancellation.cancelled())
    return failure(std::move(result), wr::RoutingStatus::Cancelled, "Cowboy cancelled");

  legacy::RouteMapConfiguration cfg;
  cfg.Start = "start";
  cfg.End = "destination";
  cfg.StartTime = wxDateTime(static_cast<time_t>(request.departure.time_since_epoch().count()));
  cfg.time = cfg.StartTime;
  cfg.UseCurrentTime = false;
  cfg.DeltaTime = cfg.UsedDeltaTime = request.options.timeStep.count();
  cfg.Integrator = legacy::RouteMapConfiguration::NEWTON;
  cfg.MaxDivertedCourse = selected.MaxDivertedCourse;
  cfg.MaxCourseAngle = selected.MaxCourseAngle;
  cfg.MaxSearchAngle = request.options.maximumSearchAngleDegrees;
  cfg.MaxTrueWindKnots = request.constraints.maximumTrueWindKnots.value_or(1000.0);
  cfg.MaxApparentWindKnots = request.constraints.maximumApparentWindKnots.value_or(1000.0);
  cfg.MaxLatitude = request.constraints.maximumLatitudeDegrees;
  cfg.MaxSwellMeters = std::numeric_limits<double>::infinity();
  cfg.TackingTime = request.vessel.tackPenalty.count();
  cfg.JibingTime = request.vessel.gybePenalty.count();
  cfg.SailPlanChangeTime = request.vessel.sailPlanChangePenalty.count();
  cfg.UpwindEfficiency = selected.UpwindEfficiency;
  cfg.DownwindEfficiency = selected.DownwindEfficiency;
  cfg.NightCumulativeEfficiency = selected.NightCumulativeEfficiency;
  cfg.WindVSCurrent = selected.WindVSCurrent;
  cfg.SafetyMarginLand = request.constraints.landSafetyMarginNm;
  cfg.AvoidCycloneTracks = false;
  cfg.CycloneMonths = cfg.CycloneDays = 0;
  cfg.UseGrib = false;
  cfg.ClimatologyType = legacy::RouteMapConfiguration::AVERAGE;
  cfg.AllowDataDeficient = false;
  cfg.WindStrength = 1;
  cfg.DetectLand = selected.DetectLand || selected.DetectBoundary;
  cfg.DetectBoundary = false;
  cfg.Currents = request.environment.useCurrent;
  cfg.OptimizeTacking = selected.OptimizeTacking;
  cfg.InvertedRegions = false;
  cfg.Anchoring = false;
  cfg.UseMotor = request.vessel.propulsion.allowMotor;
  cfg.FromDegree = request.constraints.minimumTrueWindAngleDegrees;
  cfg.ToDegree = request.constraints.maximumTrueWindAngleDegrees;
  cfg.ByDegrees = request.options.headingStepDegrees;
  cfg.polar_status = legacy::POLAR_SPEED_SUCCESS;
  cfg.land_crossing = cfg.boundary_crossing = false;

  for (const auto& selectedPolar : selected.boat.Polars) {
    auto& polar = cfg.boat.Polars.emplace_back();
    wxString error;
    if (!polar.Open(selectedPolar.FileName, error))
      return failure(std::move(result), wr::RoutingStatus::InvalidPolar,
                     "Cowboy could not read the selected polar: " + error.ToStdString());
  }
  cfg.boat.GenerateCrossOverChart();

  legacy::ProposalContext context{request, environment, result.diagnostics,
      std::chrono::steady_clock::now() + std::chrono::seconds{60}, request.departure};
  legacy::ContextBinding binding{context};
  legacy::RouteMap::Positions.emplace_back(cfg.Start, request.start.latitude, request.start.longitude);
  legacy::RouteMap::Positions.emplace_back(cfg.End, request.destination.latitude, request.destination.longitude);
  legacy::RouteMap::ClimatologyData = legacy::readWeather;
  ContourSearch map;
  map.SetConfiguration(cfg);
  map.Reset();
  while (!map.Finished() && !map.TestAbort() && request.withinPassageTime(timePoint(map.NewTime()))) {
    map.Propagate();
    if (request.progress)
      request.progress({wr::RoutingProgressStage::ForwardIsochrone, 1, 1,
                        result.diagnostics.generatedStates, result.diagnostics.retainedStates,
                        result.diagnostics.landChecks});
    if (cfg.UseMotor && !map.origin.empty() &&
        checkPoweredArrival(*map.origin.back(), context, result))
      break;
  }
  if (request.cancellation.cancelled())
    return failure(std::move(result), wr::RoutingStatus::Cancelled, "Cowboy cancelled");
  if (cfg.UseMotor) {
    if (!result.validation.passed && !context.stopped() && map.ReachedDestination() &&
        map.origin.size() >= 2)
      checkPoweredArrival(**std::prev(map.origin.end(), 2), context, result);
    if (request.cancellation.cancelled())
      return failure(std::move(result), wr::RoutingStatus::Cancelled, "Cowboy cancelled");
    if (result.validation.passed) {
      result.status = wr::RoutingStatus::Complete;
      result.message = "Cowboy proposal passed independent chronological validation";
      wr::internal::summariseRoute(result);
      return result;
    }
  }
  if (context.stopped())
    return failure(std::move(result), wr::RoutingStatus::ResourceLimitReached,
                   "Cowboy search allowance reached");
  if (!map.ReachedDestination() || map.origin.size() < 2)
    return failure(std::move(result), wr::RoutingStatus::SearchIncomplete,
                   "Cowboy did not reach the destination");
  if (cfg.UseMotor)
    return failure(std::move(result), wr::RoutingStatus::SearchIncomplete,
                   "Cowboy found no explicit connection to the destination");

  cfg = map.GetConfiguration();
  const auto* arrivalContour = *std::prev(map.origin.end(), 2);
  std::vector<wr::RouteLeg> legs;
  cfg.time = arrivalContour->time;
  cfg.UsedDeltaTime = arrivalContour->delta;
  cfg.grib = arrivalContour->m_Grib;
  cfg.grib_is_data_deficient = arrivalContour->m_Grib_is_data_deficient;
  legacy::Position* parent = nullptr;
  double seconds = std::numeric_limits<double>::infinity();
  double angle{};
  bool tack{}, gybe{}, sailChange{};
  auto mask = legacy::DataMask::NONE;
  for (auto route : arrivalContour->routes)
    route->PropagateToEnd(cfg, seconds, parent, angle, tack, gybe, sailChange, mask);
  if (!parent || !std::isfinite(seconds) || seconds <= 0.0)
    return failure(std::move(result), wr::RoutingStatus::SearchIncomplete,
                   "Cowboy found no explicit connection to the destination");

  std::vector<const legacy::Position*> chain;
  for (auto leg = parent; leg; leg = leg->parent) chain.push_back(leg);
  std::reverse(chain.begin(), chain.end());
  auto contour = map.origin.begin();
  auto append = [&](wr::GeoPoint start, wr::GeoPoint end, wr::TimePoint begin,
                    wr::TimePoint finish, double heading, int sailPlan,
                    bool tacked, bool gybed) {
    if (finish <= begin || sailPlan < 0 ||
        static_cast<std::size_t>(sailPlan) >= selected.boat.Polars.size() ||
        !std::isfinite(heading)) return false;
    auto& leg = legs.emplace_back();
    leg.start = start;
    leg.end = end;
    leg.startTime = begin;
    leg.endTime = finish;
    leg.headingDegrees = leg.courseThroughWaterDegrees = wr::normalizeHeading(heading);
    leg.sailPlan = sailPlan;
    leg.profileIdentity = "polar:" + std::to_string(sailPlan) + ":" +
                          selected.boat.Polars[sailPlan].FileName.ToStdString();
    leg.tackTransition = tacked;
    leg.gybeTransition = gybed;
    return true;
  };
  for (std::size_t i = 1; i < chain.size(); ++i) {
    const auto* start = chain[i - 1];
    const auto* end = chain[i];
    const auto begin = timePoint((*contour++)->time);
    if (contour == map.origin.end() ||
        !append(point(start->lat, start->lon), point(end->lat, end->lon), begin,
                timePoint((*contour)->time), end->parent_bearing, end->polar,
                end->tacks > start->tacks, end->jibes > start->jibes))
      return failure(std::move(result), wr::RoutingStatus::ValidationFailure,
                     "Cowboy proposal has incomplete sailing commands or timestamps");
  }
  if (*contour != arrivalContour)
    return failure(std::move(result), wr::RoutingStatus::ValidationFailure,
                   "Cowboy proposal ancestry does not match the arrival contour");
  const auto start = point(parent->lat, parent->lon);
  const auto begin = timePoint(arrivalContour->time);
  const auto finish = begin + wr::Duration{std::llround(seconds)};
  const auto wind = wr::internal::resolveEnvironment(request, environment, start, begin);
  if (wind.failureStatus != wr::RoutingStatus::Complete)
    return failure(std::move(result), wind.failureStatus, wind.failureReason);
  const double heading = wr::vectorDirectionToDegrees(wind.snapshot.wind.velocity) + 180 + angle;
  if (!request.withinPassageTime(finish) ||
      !append(start, request.destination, begin, finish, heading, parent->polar, tack, gybe))
    return failure(std::move(result), wr::RoutingStatus::ValidationFailure,
                   "Cowboy proposal has an invalid terminal leg");

  auto strict = request;
  strict.options.destinationToleranceNm = kArrivalToleranceNm;
  result.validation = wr::RouteValidator{}.validate(strict, environment, *environment.performance,
                                                     legs, &result.diagnostics);
  const bool replayed = !result.validation.passed &&
      replayWindSourceChange(strict, environment, *chain.front(), context, legs, result);
  if (request.cancellation.cancelled())
    return failure(std::move(result), wr::RoutingStatus::Cancelled, "Cowboy cancelled during validation");
  if (!result.validation.passed) {
    const auto reason = result.validation.failureReason;
    return failure(std::move(result), wr::RoutingStatus::ValidationFailure, reason);
  }
  if (!replayed) {
    for (auto& leg : legs) {
      const auto sample = wr::internal::resolveEnvironment(request, environment, leg.start, leg.startTime);
      const auto& snapshot = sample.snapshot;
      leg.wind = snapshot.wind.velocity;
      leg.windSource = snapshot.wind.metadata;
      leg.current = snapshot.current.velocity;
      leg.currentSource = snapshot.current.metadata;
      leg.waves = snapshot.waves;
      leg.waveSource = snapshot.waves.metadata;
      leg.trueWindSpeedKnots = wr::vectorMagnitudeKnots(leg.wind);
      leg.trueWindAngleDegrees = wr::trueWindAngleDegrees(leg.wind, leg.courseThroughWaterDegrees);
      leg.courseOverGroundDegrees = wr::initialBearingDegrees(leg.start, leg.end);
      leg.speedOverGroundKnots = wr::distanceNm(leg.start, leg.end) * 3600.0 /
                                (leg.endTime - leg.startTime).count();
      leg.speedThroughWaterKnots = environment.performance->evaluateAt(
          leg.start, leg.startTime, leg.propulsionMode, leg.profileRole, leg.profileIdentity,
          leg.trueWindSpeedKnots, leg.trueWindAngleDegrees, leg.waves).speedThroughWaterKnots;
    }
  }
  result.legs = std::move(legs);
  result.status = wr::RoutingStatus::Complete;
  result.message = "Cowboy proposal passed independent chronological validation";
  wr::internal::summariseRoute(result);
  return result;
}

}  // namespace weather_routing::native
