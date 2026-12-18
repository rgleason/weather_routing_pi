// SPDX-License-Identifier: GPL-3.0-or-later
#include "Contour.h"
#include "supercpn/weather_routing/TrackProgress.h"
#include "supercpn/weather_routing/PartialRoutes.h"
#include "supercpn/weather_routing/CoastalEndpointPolicy.h"
#include "RoutingInternal.h"
#include "MotionKernel.h"
#include "original_routing/VisualizationSampler.h"
#include "supercpn/weather_routing/Preview.h"
#include <array>
#include "OffshoreField.h"
#include <memory>
#include <numeric>
#include <optional>
#include <stdexcept>

namespace original_routing::detail {
void Arena::checkpoint() {
  if (++operations > options.maximumGeometryOperations)
    throw Stop{wr::RoutingStatus::ResourceLimitReached, "geometry work limit"};
  if (childStop && operations >= childOperationsEnd)
    childStop->store(true, std::memory_order_relaxed);
  if (request.cancellation.cancelled())
    throw Stop{wr::RoutingStatus::Cancelled, "cancelled"};
  if (!options.workBoundSearch && (operations == 1 || !(operations & 63)) &&
      std::chrono::steady_clock::now() >= deadline)
    throw Stop{wr::RoutingStatus::ResourceLimitReached, "wall-clock limit"};
}
void Arena::allocation() {
  checkpoint();
  if (positions.count + skips.count + routes.count >
      request.limits.maximumRetainedStates * 4)
    throw Stop{wr::RoutingStatus::ResourceLimitReached,
               "geometry memory limit"};
}
Arena::~Arena() {
  cleaning = true;
  for (auto p : routes.objects)
    if (p) delete p;
  for (auto p : skips.objects)
    if (p) delete p;
  for (auto p : positions.objects)
    if (p) delete p;
  for (auto p : traces.objects)
    if (p) delete p;
}
Trace::Trace(Arena& a, Trace* p, wr::GeoPoint v, wr::TimePoint t)
    : arena(a), parent(p), point(v), time(t) {
  if (a.traces.count >= a.request.limits.maximumRetainedStates)
    throw Stop{wr::RoutingStatus::ResourceLimitReached,
               "retained lineage limit"};
  slot = a.traces.add(this);
  if (parent) parent->retain();
}
Trace::~Trace() { arena.traces.remove(slot); }
void Trace::release() {
  Trace* p = this;
  while (p && !--p->refs) {
    auto next = p->parent;
    delete p;
    p = next;
  }
}
Position::Position(Arena& a, double x, double y, Trace* t)
    : arena(a), lat(x), lon(y), trace(t) {
  a.allocation();
  slot = a.positions.add(this);
  if (trace) trace->retain();
  lat = 2e-11 * std::round(lat / 2e-11);
  lon = 2e-11 * std::round(lon / 2e-11);
}
Position::Position(const Position* p)
    : Position(p->arena, p->lat, p->lon, p->trace) {
  propagated = p->propagated;
  copied = true;
}
Position::~Position() {
  arena.positions.remove(slot);
  if (trace && !arena.cleaning) trace->release();
}

class GuardWeather final : public wr::WeatherProvider {
  std::shared_ptr<const wr::WeatherProvider> source;
  Arena& arena;
  std::uint64_t& calls;
  void check() const {
    arena.checkpoint();
    if (calls >= arena.options.maximumWeatherQueries)
      throw Stop{wr::RoutingStatus::ResourceLimitReached,
                 "weather query limit"};
    ++calls;
  }

public:
  GuardWeather(std::shared_ptr<const wr::WeatherProvider> s, Arena& a,
               std::uint64_t& c)
      : source(std::move(s)), arena(a), calls(c) {}
  wr::ParameterCoverage windCoverage() const override {
    return source->windCoverage();
  }
  wr::ParameterCoverage currentCoverage() const override {
    return source->currentCoverage();
  }
  wr::ParameterCoverage waveCoverage() const override {
    return source->waveCoverage();
  }
  wr::WindSample wind(wr::GeoPoint p, wr::TimePoint t) const override {
    check();
    return source->wind(p, t);
  }
  wr::CurrentSample current(wr::GeoPoint p, wr::TimePoint t) const override {
    check();
    return source->current(p, t);
  }
  wr::WaveSample waves(wr::GeoPoint p, wr::TimePoint t) const override {
    check();
    return source->waves(p, t);
  }
  std::string identity() const override { return source->identity(); }
};
class GuardPerformance final : public wr::VesselPerformanceModel {
  std::shared_ptr<const wr::VesselPerformanceModel> source;
  Arena& arena;

public:
  GuardPerformance(std::shared_ptr<const wr::VesselPerformanceModel> s,
                   Arena& a)
      : source(std::move(s)), arena(a) {}
  std::vector<double> preferredTackingAngles(double tws) const override {
    arena.checkpoint();
    return source->preferredTackingAngles(tws);
  }
  bool valid(std::string* p = nullptr) const override {
    return source->valid(p);
  }
  std::vector<wr::PerformanceCandidate> candidates(
      double w, double a, const wr::WaveSample& s, wr::PropulsionMode m,
      wr::Duration d) const override {
    arena.checkpoint();
    return source->candidates(w, a, s, m, d);
  }
  std::vector<wr::PerformanceCandidate> candidatesAt(
      wr::GeoPoint p, wr::TimePoint t, double w, double a,
      const wr::WaveSample& s, wr::PropulsionMode m,
      wr::Duration d) const override {
    arena.checkpoint();
    return source->candidatesAt(p, t, w, a, s, m, d);
  }
  wr::PerformanceCandidate evaluate(wr::PropulsionMode m, wr::ProfileRole r,
                                    const std::string& id, double w, double a,
                                    const wr::WaveSample& s) const override {
    arena.checkpoint();
    return source->evaluate(m, r, id, w, a, s);
  }
  wr::PerformanceCandidate evaluateAt(wr::GeoPoint p, wr::TimePoint t,
                                      wr::PropulsionMode m, wr::ProfileRole r,
                                      const std::string& id, double w, double a,
                                      const wr::WaveSample& s) const override {
    arena.checkpoint();
    return source->evaluateAt(p, t, m, r, id, w, a, s);
  }
  std::optional<double> bestSailingSpeedAt(wr::GeoPoint p, wr::TimePoint t,
      double w, const wr::WaveSample& s, double lo, double hi) const override {
    arena.checkpoint();
    return source->bestSailingSpeedAt(p, t, w, s, lo, hi);
  }
};
class GuardClimatology final : public wr::ClimatologyProvider {
  std::shared_ptr<const wr::ClimatologyProvider> source;
  Arena& arena;
  std::uint64_t& calls;

public:
  GuardClimatology(std::shared_ptr<const wr::ClimatologyProvider> s, Arena& a,
                   std::uint64_t& c)
      : source(std::move(s)), arena(a), calls(c) {}
  wr::ParameterCoverage coverage() const override { return source->coverage(); }
  wr::WindSample wind(wr::GeoPoint p, wr::TimePoint t) const override {
    arena.checkpoint();
    if (calls >= arena.options.maximumWeatherQueries)
      throw Stop{wr::RoutingStatus::ResourceLimitReached,
                 "weather query limit"};
    ++calls;
    return source->wind(p, t);
  }
  std::string identity() const override { return source->identity(); }
};
class GuardCurrent final : public wr::CurrentPredictionProvider {
  std::shared_ptr<wr::CurrentPredictionProvider> source;
  Arena& arena;
  std::uint64_t& calls;

public:
  GuardCurrent(std::shared_ptr<wr::CurrentPredictionProvider> s, Arena& a,
               std::uint64_t& c)
      : source(std::move(s)), arena(a), calls(c) {}
  wr::ParameterCoverage coverage() const override { return source->coverage(); }
  wr::CoverageResult ensureCoverage(const wr::GeoEnvelope& e, wr::TimePoint a,
                                    wr::TimePoint b, wr::Duration d,
                                    const wr::CancellationToken& t) override {
    arena.checkpoint();
    return source->ensureCoverage(e, a, b, d, t);
  }
  wr::CurrentSample sample(wr::GeoPoint p, wr::TimePoint t) const override {
    arena.checkpoint();
    if (calls >= arena.options.maximumWeatherQueries)
      throw Stop{wr::RoutingStatus::ResourceLimitReached,
                 "weather query limit"};
    ++calls;
    return source->sample(p, t);
  }
  std::string identity() const override { return source->identity(); }
};

struct Motion {
  wr::RouteLeg leg;
  double angle{};
  unsigned profile{};
  wr::Duration modeDuration{}, motorTime{};
  double fuel{};
  wr::Duration waitDuration{};
  bool prior{true};
};
struct State {
  wr::GeoPoint point;
  wr::TimePoint time;
  double angle{};
  unsigned profile{};
  bool prior{};
  wr::Duration modeDuration{}, motorTime{};
  double fuel{};
  wr::Duration waitDuration{};
};

std::pair<double, double> localDelta(wr::GeoPoint a, wr::GeoPoint b) {
  return {60 * wr::normalizeLongitude(b.longitude - a.longitude) *
                 std::cos((a.latitude + b.latitude) * std::acos(-1.) / 360.),
          60 * (b.latitude - a.latitude)};
}

double localDistance(wr::GeoPoint a, wr::GeoPoint b) {
  const auto [x, y] = localDelta(a, b);
  return std::hypot(x, y);
}

bool localCross(wr::GeoPoint a, wr::GeoPoint b, wr::GeoPoint c, wr::GeoPoint d) {
  const auto det = [](wr::GeoPoint origin, wr::GeoPoint one, wr::GeoPoint two) {
    const auto [x, y] = localDelta(origin, one);
    const auto [u, v] = localDelta(origin, two);
    return x * v - y * u;
  };
  return det(a, b, c) * det(a, b, d) < -1e-9 &&
         det(c, d, a) * det(c, d, b) < -1e-9;
}

// Match the independent exported-track audit: strict intersections, two
// non-adjacent segments, and at most 30 NM travelled between them.
bool hasLocalCrossing(const std::vector<wr::RouteLeg>& legs) {
  std::vector<wr::GeoPoint> points;
  if (!legs.empty()) points.push_back(legs.front().start);
  for (const auto& leg : legs)
    if (localDistance(points.back(), leg.end) > .002) points.push_back(leg.end);
  for (std::size_t i = 0; i + 3 < points.size(); ++i) {
    double sailed = localDistance(points[i], points[i + 1]);
    for (std::size_t j = i + 1; j + 1 < points.size(); ++j) {
      sailed += localDistance(points[j], points[j + 1]);
      if (sailed > 30.) break;
      if (j > i + 1 && localCross(points[i], points[i + 1], points[j], points[j + 1]))
        return true;
    }
  }
  return false;
}

class Search {
public:
  const wr::RoutingRequest& request;
  const Options& options;
  Arena arena;
  wr::RoutingPreviewPublisher preview;
  wr::RoutingEnvironment environment;
  wr::RoutingResult result;
  std::vector<wr::PerformanceCandidate> profiles;
  const OffshoreField* field = nullptr;
  std::vector<double> angles;
  wr::RoutingStatus missingStatus{wr::RoutingStatus::NoFeasibleRoute};
  unsigned candidatesTried{};
  double largestStepNm{2};
  bool coastalDepartureLeeway{};
  bool coastalDestinationLeeway{};
  struct BridgeCacheEntry {
    wr::GeoPoint start, target;
    wr::TimePoint time{};
    unsigned profile{};
    std::size_t prefixLength{};
    double angle{}, fuel{}, previousTrueWindAngle{};
    bool prior{};
    wr::Duration modeDuration{}, motorTime{};
    wr::PropulsionMode previousMode{};
    wr::Tack previousTack{};
    wr::Duration allowance{};
    std::vector<Motion> motions;
  };
  std::vector<BridgeCacheEntry> interimBridgeCache;
  unsigned interimBridgeCalls{}, interimBridgesThisCandidate{};
  struct ReplayTarget {
    wr::GeoPoint point;
    wr::TimePoint time;
    bool wait;
  };
  struct FailedEdge {
    wr::GeoPoint from, to;
    wr::TimePoint departure, plannedArrival;
    unsigned profile;
    bool operator==(const FailedEdge&) const = default;
  };
  struct FailedReplay {
    FailedEdge edge;
    State state;
    wr::TimePoint proposedStart;
    std::vector<wr::RouteLeg> prefix;
    std::vector<ReplayTarget> tail;
    double remaining;
  };
  std::vector<FailedEdge> observedFailures;
  std::vector<FailedReplay> failedReplays;
  bool checkedAlternateBranches{};
  bool refineDeparture{};
  unsigned reanchoredLayers{};
  unsigned confirmedMotions{};
  original_routing::VisualizationSampler visualizationSampler;
  Search(const wr::RoutingRequest& r, const wr::RoutingEnvironment& e,
         const Options& o, bool refine = false,
         const OffshoreField* offshore = nullptr)
      : request(r),
        options(o),
        arena(r, o),
        preview(r),
        environment(e),
        refineDeparture(refine) {
    if (e.grib)
      environment.grib = std::make_shared<GuardWeather>(
          e.grib, arena, result.diagnostics.weatherSamples);
    if (e.climatology)
      environment.climatology = std::make_shared<GuardClimatology>(
          e.climatology, arena, result.diagnostics.weatherSamples);
    if (e.xtdCurrent)
      environment.xtdCurrent = std::make_shared<GuardCurrent>(
          e.xtdCurrent, arena, result.diagnostics.weatherSamples);
    environment.performance =
        std::make_shared<GuardPerformance>(e.performance, arena);
    result.solverPath = wr::SolverPath::AdaptiveIsochrone;
    result.diagnostics.stagesAttempted.push_back(result.solverPath);
    field = offshore;
    const double step = field ? std::min(10., r.options.headingStepDegrees)
                              : r.options.headingStepDegrees;
    const double lo = r.constraints.minimumTrueWindAngleDegrees,
                 hi = r.constraints.maximumTrueWindAngleDegrees;
    for (double a = lo; a <= hi + 1e-8; a += step) angles.push_back(a);
    if (angles.empty() || angles.back() < hi - 1e-8) angles.push_back(hi);
    if (r.vessel.propulsion.allowMotor &&
        r.vessel.propulsion.motorBelowSailingSpeedKnots > 0) {
      // Additional headings are motor-only candidates. Selection and every
      // integration/replay sample still verify the low-sailing-STW condition.
      for (double a = 0; a <= 180; a += step)
        if (a < lo - 1e-8 || a > hi + 1e-8) angles.push_back(a);
      if (hi < 180 - 1e-8 && angles.back() < 180 - 1e-8) angles.push_back(180);
    }
    const auto positive = angles;
    for (double a : positive)
      if (a > 0 && a < 180) angles.push_back(-a);
    std::sort(angles.begin(), angles.end());
  }
  double longitude(double x) const {
    return request.start.longitude +
           wr::normalizeLongitude(x - request.start.longitude);
  }
  State state(const Trace* t) const {
    return {t->point,
            t->time,
            t->angle,
            t->profile,
            t->hasMotion,
            t->modeDuration,
            t->motorTime,
            t->fuel,
            t->waitDuration};
  }
  State after(const Motion& m) const {
    return {m.leg.end, m.leg.endTime,  m.angle,     m.profile,
            m.prior,   m.modeDuration, m.motorTime, m.fuel, m.waitDuration};
  }
  std::optional<Motion> wait(const State& s, wr::Duration duration) {
    if (duration <= wr::Duration{} || !request.withinPassageTime(s.time + duration)) return {};
    wr::internal::MotionState from;
    from.position = s.point;
    from.time = s.time;
    from.waitDuration = s.waitDuration;
    if (s.prior) {
      const auto& id = profiles[s.profile];
      from.mode = id.mode;
      from.role = id.role;
      from.profileIdentity = id.profileIdentity;
      from.sailPlan = id.sailPlan;
    }
    auto waiting = wr::internal::checkedWait(request, environment, from,
                                            duration, result.diagnostics);
    if (!waiting) return {};
    Motion m;
    m.leg = std::move(waiting->leg);
    m.angle = s.angle;
    m.profile = s.profile;
    m.motorTime = s.motorTime;
    m.fuel = s.fuel;
    m.waitDuration = waiting->state.waitDuration;
    m.prior = s.prior;
    return m;
  }
  std::optional<wr::EnvironmentalSnapshot> weather(wr::GeoPoint p,
                                                   wr::TimePoint t) {
    arena.checkpoint();
    auto r = wr::internal::resolveEnvironment(request, environment, p, t);
    for (const auto& warning : r.warnings)
      if (std::none_of(result.warnings.begin(), result.warnings.end(),
                       [&](const auto& w) { return w.code == warning.code; }))
        result.warnings.push_back(warning);
    if (r.failureStatus != wr::RoutingStatus::Complete) {
      missingStatus = r.failureStatus;
      return {};
    }
    const auto& v = r.snapshot;
    if (!std::isfinite(v.wind.velocity.eastKnots) ||
        !std::isfinite(v.wind.velocity.northKnots) ||
        !std::isfinite(v.current.velocity.eastKnots) ||
        !std::isfinite(v.current.velocity.northKnots) ||
        (v.waves.available &&
         (!std::isfinite(v.waves.significantHeightMetres) ||
          v.waves.significantHeightMetres < 0)))
      return {};
    if (std::abs(p.latitude) > request.constraints.maximumLatitudeDegrees)
      return {};
    if (request.constraints.maximumTrueWindKnots &&
        wr::vectorMagnitudeKnots(v.wind.velocity) >
            *request.constraints.maximumTrueWindKnots)
      return {};
    if (request.constraints.maximumWaveHeightMetres && v.waves.available &&
        v.waves.significantHeightMetres >
            *request.constraints.maximumWaveHeightMetres)
      return {};
    return v;
  }
  unsigned profile(const wr::PerformanceCandidate& c) {
    for (unsigned n = 0; n < profiles.size(); ++n) {
      const auto& p = profiles[n];
      if (p.mode == c.mode && p.role == c.role &&
          p.profileIdentity == c.profileIdentity && p.sailPlan == c.sailPlan)
        return n;
    }
    if (profiles.size() >= 256)
      throw Stop{wr::RoutingStatus::ResourceLimitReached,
                 "performance profile limit"};
    profiles.push_back(c);
    return profiles.size() - 1;
  }
  std::optional<wr::PerformanceCandidate> performance(
      wr::GeoPoint p, wr::TimePoint t, double heading,
      const wr::EnvironmentalSnapshot& e, unsigned index) {
    double a = wr::trueWindAngleDegrees(e.wind.velocity, heading);
    auto& id = profiles[index];
    if (!wr::sailingAngleAllowed(request, *environment.performance, p, t,
            wr::vectorMagnitudeKnots(e.wind.velocity), a, e.waves, id.mode, id.role))
      return {};
    auto c = environment.performance->evaluateAt(
        p, t, id.mode, id.role, id.profileIdentity,
        wr::vectorMagnitudeKnots(e.wind.velocity), a, e.waves);
    if (!c.valid || !std::isfinite(c.speedThroughWaterKnots) ||
        c.speedThroughWaterKnots <= .05 ||
        !std::isfinite(c.fuelLitresPerHour) || c.fuelLitresPerHour < 0)
      return {};
    auto water = wr::speedDirectionToVector(c.speedThroughWaterKnots, heading);
    if (request.constraints.maximumApparentWindKnots &&
        wr::vectorMagnitudeKnots(
            {e.wind.velocity.eastKnots - water.eastKnots,
             e.wind.velocity.northKnots - water.northKnots}) >
            *request.constraints.maximumApparentWindKnots)
      return {};
    if (request.constraints.maximumOpposingWindCurrent &&
        -(e.wind.velocity.eastKnots * e.current.velocity.eastKnots +
          e.wind.velocity.northKnots * e.current.velocity.northKnots) >
            *request.constraints.maximumOpposingWindCurrent)
      return {};
    if (request.constraints.minimumDepthMetres) {
      if (!environment.landAndBoundaries) return {};
      auto depth = environment.landAndBoundaries->depthMetres(p);
      if (!depth || std::isnan(*depth) ||
          *depth < *request.constraints.minimumDepthMetres)
        return {};
    }
    return c;
  }
  std::optional<unsigned> select(const State& s, double heading,
                                 const wr::EnvironmentalSnapshot& e) {
    double a = wr::trueWindAngleDegrees(e.wind.velocity, heading);
    auto cs = environment.performance->candidatesAt(
        s.point, s.time, wr::vectorMagnitudeKnots(e.wind.velocity), a, e.waves,
        s.prior ? profiles[s.profile].mode : wr::PropulsionMode::Sail,
        s.modeDuration);
    std::optional<wr::PerformanceCandidate> best;
    for (auto& c : cs)
      if (c.valid && std::isfinite(c.speedThroughWaterKnots) &&
          c.speedThroughWaterKnots > .05 &&
          wr::sailingAngleAllowed(request, *environment.performance, s.point, s.time,
              wr::vectorMagnitudeKnots(e.wind.velocity), a, e.waves, c.mode, c.role) &&
          ((c.mode == wr::PropulsionMode::Sail &&
            request.vessel.propulsion.allowSailing) ||
           (c.mode == wr::PropulsionMode::Motor &&
            request.vessel.propulsion.allowMotor) ||
           (c.mode == wr::PropulsionMode::MotorSail &&
            request.vessel.propulsion.allowMotorSailing)))
        if (!best || c.speedThroughWaterKnots > best->speedThroughWaterKnots)
          best = c;
    if (!best) return {};
    return profile(*best);
  }
  bool land(wr::GeoPoint a, wr::GeoPoint b, wr::TimePoint t) {
    arena.checkpoint();
    if (!environment.landAndBoundaries) return false;
    ++result.diagnostics.landChecks;
    bool forbidden = environment.landAndBoundaries->segmentForbiddenAt(
        a, b, t, request.constraints.landSafetyMarginNm);
    if (forbidden && options.allowCoastalEndpointLeeway &&
        request.constraints.landSafetyMarginNm > 0.0) {
      const double margin = request.constraints.landSafetyMarginNm;
      const double radius = wr::coastalEndpointReachNm(margin);
      const double startClearance =
          environment.landAndBoundaries->distanceToForbiddenNm(a);
      if (wr::distanceNm(a, request.start) <= radius + 1e-6 &&
          startClearance + 1e-6 < margin &&
          !wr::coastalDepartureChordForbidden(
              request.start, a, b, margin,
              [&](wr::GeoPoint from, wr::GeoPoint to, double standOff) {
                return environment.landAndBoundaries->segmentForbiddenAt(
                    from, to, t, standOff);
              })) {
        const double endClearance =
            environment.landAndBoundaries->distanceToForbiddenNm(b);
        if (endClearance + 1e-6 >= startClearance) {
          forbidden = false;
          coastalDepartureLeeway = true;
        }
      }
      if (forbidden &&
          wr::distanceNm(b, request.destination) <= radius + 1e-6 &&
          wr::distanceNm(b, request.destination) + 1e-6 <
              wr::distanceNm(a, request.destination)) {
        const double chord = wr::distanceNm(a, b);
        const wr::GeoPoint ingressStart = chord <= radius
            ? a
            : wr::destinationPoint(a, wr::initialBearingDegrees(a, b),
                                   chord - radius);
        if ((chord <= radius ||
             !environment.landAndBoundaries->segmentForbiddenAt(
                 a, ingressStart, t, margin)) &&
            !environment.landAndBoundaries->segmentForbiddenAt(
                ingressStart, b, t, 0.0)) {
          forbidden = false;
          coastalDestinationLeeway = true;
        }
      }
    }
    if (forbidden) ++result.diagnostics.landRejections;
    return forbidden;
  }
  // Midpoint integration is performed only for candidate routes. Search uses
  // the catalogue's inexpensive Euler front expansion. The final validator
  // independently repeats these explicitly timed, fixed-heading sailed legs.
  std::optional<Motion> motion(
      const State& s, double heading, wr::Duration duration, unsigned id,
      bool precise, bool checkLand = true,
      const wr::EnvironmentalSnapshot* cached = nullptr) {
    if (duration <= wr::Duration::zero() ||
        !request.withinPassageTime(s.time + duration))
      return {};
    std::optional<wr::EnvironmentalSnapshot> sampled;
    if (!cached) {
      sampled = weather(s.point, s.time);
      if (!sampled) return {};
      cached = &*sampled;
    }
    const auto initial = cached;
    Motion m;
    m.waitDuration = s.waitDuration;
    m.profile = id;
    auto& leg = m.leg;
    const auto& c = profiles[id];
    leg.start = s.point;
    leg.startTime = s.time;
    leg.endTime = s.time + duration;
    leg.headingDegrees = leg.courseThroughWaterDegrees =
        wr::normalizeHeading(heading);
    leg.propulsionMode = c.mode;
    leg.profileRole = c.role;
    leg.profileIdentity = c.profileIdentity;
    leg.sailPlan = c.sailPlan;
    double from = wr::normalizeHeading(
        wr::vectorDirectionToDegrees(initial->wind.velocity) + 180);
    m.angle = std::remainder(heading - from, 360.);
    leg.tack = m.angle < 0 ? wr::Tack::Port : wr::Tack::Starboard;
    wr::Duration penalty{};
    if (s.prior) {
      const auto& old = profiles[s.profile];
      if (old.mode != c.mode && old.mode != wr::PropulsionMode::Sail &&
          s.modeDuration < request.vessel.propulsion.minimumMotorRun)
        return {};
      if (old.mode != c.mode) {
        leg.propulsionTransition = true;
        penalty += request.vessel.propulsion.modeChangePenalty;
      }
      if (old.sailPlan >= 0 && c.sailPlan >= 0 && old.sailPlan != c.sailPlan)
        penalty += request.vessel.sailPlanChangePenalty;
      if (c.mode == wr::PropulsionMode::Sail &&
          old.mode == wr::PropulsionMode::Sail && s.angle * m.angle < 0) {
        if (std::abs(s.angle - m.angle) < 180) {
          leg.tackTransition = true;
          penalty += request.vessel.tackPenalty;
        } else {
          leg.gybeTransition = true;
          penalty += request.vessel.gybePenalty;
        }
      }
    }
    if (penalty >= duration) return {};
    m.modeDuration = duration + (s.prior && profiles[s.profile].mode == c.mode
                                     ? s.modeDuration
                                     : wr::Duration{});
    m.motorTime =
        s.motorTime +
        (c.mode != wr::PropulsionMode::Sail ? duration : wr::Duration{});
    if (request.vessel.propulsion.maximumMotorTime &&
        m.motorTime > *request.vessel.propulsion.maximumMotorTime)
      return {};
    wr::GeoPoint p = s.point;
    wr::Duration elapsed{};
    const auto moving = duration - penalty;
    const auto maxSlice = precise ? options.replaySlice : moving;
    while (elapsed < moving) {
      arena.checkpoint();
      const auto slice = std::min(maxSlice, moving - elapsed);
      const auto t = s.time + penalty + elapsed;
      std::optional<wr::EnvironmentalSnapshot> e = *initial;
      if (elapsed != wr::Duration::zero() || penalty != wr::Duration::zero())
        e = weather(p, t);
      if (!e) return {};
      auto v = performance(p, t, heading, *e, id);
      if (!v) return {};
      auto water =
          wr::speedDirectionToVector(v->speedThroughWaterKnots, heading);
      wr::Vector2 ground{water.eastKnots + e->current.velocity.eastKnots,
                         water.northKnots + e->current.velocity.northKnots};
      if (precise) {
        const auto mid = wr::destinationPoint(
            p, wr::vectorDirectionToDegrees(ground),
            wr::vectorMagnitudeKnots(ground) * slice.count() / 7200.);
        e = weather(mid, t + wr::Duration(slice.count() / 2));
        if (!e) return {};
        v = performance(mid, t + wr::Duration(slice.count() / 2), heading, *e,
                        id);
        if (!v) return {};
        water = wr::speedDirectionToVector(v->speedThroughWaterKnots, heading);
        ground = {water.eastKnots + e->current.velocity.eastKnots,
                  water.northKnots + e->current.velocity.northKnots};
      }
      if (wr::vectorMagnitudeKnots(ground) <= .05) return {};
      auto next = wr::destinationPoint(
          p, wr::vectorDirectionToDegrees(ground),
          wr::vectorMagnitudeKnots(ground) * slice.count() / 3600.);
      if (std::abs(next.latitude) > request.constraints.maximumLatitudeDegrees)
        return {};
      if (wr::distanceNm(request.start, next) >
          request.limits.maximumExplorationDistanceNm)
        return {};
      if (checkLand && land(p, next, t)) return {};
      if (!precise && !weather(next, s.time + duration))
        return {};  // never extend missing wind with a long Euler step
      leg.speedThroughWaterKnots = v->speedThroughWaterKnots;
      leg.wind = e->wind.velocity;
      leg.windSource = e->wind.metadata;
      leg.current = e->current.velocity;
      leg.currentSource = e->current.metadata;
      leg.waves = e->waves;
      leg.waveSource = e->waves.metadata;
      leg.trueWindSpeedKnots = wr::vectorMagnitudeKnots(e->wind.velocity);
      leg.trueWindAngleDegrees =
          wr::trueWindAngleDegrees(e->wind.velocity, heading);
      leg.estimatedFuelLitres += v->fuelLitresPerHour * slice.count() / 3600.;
      p = next;
      elapsed += slice;
    }
    if (precise && !weather(p, s.time + duration)) return {};
    if (checkLand && precise && land(s.point, p, s.time))
      return {};  // exported chord as well as integrated path
    leg.end = p;
    leg.courseOverGroundDegrees = wr::initialBearingDegrees(s.point, p);
    leg.speedOverGroundKnots =
        wr::distanceNm(s.point, p) * 3600. / duration.count();
    m.fuel = s.fuel + leg.estimatedFuelLitres;
    if (request.vessel.propulsion.maximumFuelLitres &&
        m.fuel > *request.vessel.propulsion.maximumFuelLitres)
      return {};
    if (precise) leg.integrationMaximumSlice = maxSlice;
    return m;
  }
  static std::array<double, 2> offset(wr::GeoPoint p, wr::GeoPoint target) {
    const auto v = wr::speedDirectionToVector(
        wr::distanceNm(p, target), wr::initialBearingDegrees(p, target));
    return {v.eastKnots, v.northKnots};
  }
  // Solve both heading and travel time. Signed angular errors work identically
  // east/west and across the dateline; every trial uses its updated heading.
  std::optional<Motion> direct(const State& s, wr::GeoPoint target, double hint,
                               wr::Duration allowance) {
    double distance = wr::distanceNm(s.point, target);
    if (distance < .00001) return {};
    auto e = weather(s.point, s.time);
    if (!e) return {};
    double heading = wr::initialBearingDegrees(s.point, target);
    auto id = select(s, heading, *e);
    if (!id) return {};
    auto perf = performance(s.point, s.time, heading, *e, *id);
    if (!perf) return {};
    double seconds =
        hint > 0 ? hint
                 : distance * 3600 / std::max(.1, perf->speedThroughWaterKnots);
    seconds = std::clamp(seconds, 1., double(allowance.count()));
    for (int i = 0; i < 10; ++i) {
      auto m = motion(s, heading, wr::Duration(std::llround(seconds)), *id,
                      true, false);
      if (!m) return {};
      auto err = offset(m->leg.end, target);
      if (std::hypot(err[0], err[1]) < .002) {
        auto checked =
            motion(s, heading, m->leg.endTime - s.time, *id, true, true);
        if (!checked || land(checked->leg.end, target, checked->leg.endTime))
          return {};
        checked->leg.end = target;
        return checked;
      }
      auto mh =
          motion(s, heading + .1, m->leg.endTime - s.time, *id, true, false);
      if (!mh)
        mh = motion(s, heading - .1, m->leg.endTime - s.time, *id, true, false);
      if (!mh) return {};
      double dh =
          std::remainder(mh->leg.courseThroughWaterDegrees - heading, 360.);
      const auto delta = offset(m->leg.end, mh->leg.end);
      // Along-course time derivative from the last integrated ground velocity.
      auto water =
          wr::speedDirectionToVector(m->leg.speedThroughWaterKnots, heading);
      const double tx = (water.eastKnots + m->leg.current.eastKnots) / 3600.,
                   ty = (water.northKnots + m->leg.current.northKnots) / 3600.;
      double hx = delta[0] / dh, hy = delta[1] / dh, det = hx * ty - hy * tx;
      if (std::abs(det) < 1e-12) return {};
      double angleUpdate = (err[0] * ty - err[1] * tx) / det,
             timeUpdate = (hx * err[1] - hy * err[0]) / det;
      heading += std::clamp(angleUpdate, -30., 30.);
      seconds += std::clamp(timeUpdate, -seconds * .5, seconds);
      if (seconds < 1 || seconds > allowance.count()) return {};
    }
    return {};
  }
  // An explicit two-leg tack/gybe, never an optimized-speed straight chord.
  // The durations are solved against actual integrated endpoints, then each
  // sailed segment and its land margin is checked before independent replay.
  std::optional<std::vector<Motion>> dogleg(
      const State& s, wr::GeoPoint target, wr::Duration allowance,
      bool preferredOnly = false) {
    auto e = weather(s.point, s.time);
    if (!e) return {};
    const double from = wr::normalizeHeading(
                     wr::vectorDirectionToDegrees(e->wind.velocity) + 180),
                 bearing = wr::initialBearingDegrees(s.point, target);
    double a = std::abs(std::remainder(bearing - from, 360.));
    const auto targetOffset = offset(s.point, target);
    // The configured angle limit need not be the edge of the boat's polar.
    // E.g. a 160-degree limit with a 150-degree polar leaves only the old
    // 145-degree trial usable, and a small wind shift can invalidate that leg.
    // Try a few more interior headings before abandoning an otherwise feasible
    // prefix. These bounded trials only run after the direct connector fails;
    // every accepted manoeuvre still uses precise integration and validation.
    std::vector<double> trialAngles;
    if (preferredOnly) {
      for (const auto angle : environment.performance->preferredTackingAngles(
               wr::vectorMagnitudeKnots(e->wind.velocity))) {
        if ((a < 90 && a + .25 < angle && angle < 90) ||
            (a > 90 && 90 < angle && angle < a - .25))
          trialAngles.push_back(angle);
      }
    } else {
      for (double padding : {1., 5., 15., 25., 35., 45.})
        trialAngles.push_back(a < 90
            ? request.constraints.minimumTrueWindAngleDegrees + padding
            : request.constraints.maximumTrueWindAngleDegrees - padding);
    }
    std::optional<std::vector<Motion>> best;
    for (double angle : trialAngles) {
      if (angle <= request.constraints.minimumTrueWindAngleDegrees ||
          angle >= request.constraints.maximumTrueWindAngleDegrees)
        continue;
      for (int side : {1, -1}) {
        const double h1 = from + side * angle, h2 = from - side * angle;
        auto id1 = select(s, h1, *e), id2 = select(s, h2, *e);
        if (!id1 || !id2) continue;
        auto v1 = performance(s.point, s.time, h1, *e, *id1),
             v2 = performance(s.point, s.time, h2, *e, *id2);
        if (!v1 || !v2) continue;
        auto g1 = wr::speedDirectionToVector(v1->speedThroughWaterKnots, h1),
             g2 = wr::speedDirectionToVector(v2->speedThroughWaterKnots, h2);
        g1.eastKnots += e->current.velocity.eastKnots;
        g1.northKnots += e->current.velocity.northKnots;
        g2.eastKnots += e->current.velocity.eastKnots;
        g2.northKnots += e->current.velocity.northKnots;
        double determinant =
            g1.eastKnots * g2.northKnots - g2.eastKnots * g1.northKnots;
        if (std::abs(determinant) < 1e-9) continue;
        double t1 =
            3600 *
            (targetOffset[0] * g2.northKnots - targetOffset[1] * g2.eastKnots) /
            determinant;
        double t2 =
            3600 *
            (g1.eastKnots * targetOffset[1] - g1.northKnots * targetOffset[0]) /
            determinant;
        t2 += a < 90 ? request.vessel.tackPenalty.count()
                     : request.vessel.gybePenalty.count();
        for (int iter = 0; iter < 8; ++iter) {
          if (t1 < 1 || t2 < 1 || t1 + t2 > allowance.count()) break;
          auto m1 =
              motion(s, h1, wr::Duration(std::llround(t1)), *id1, true, false);
          if (!m1) break;
          auto m2 = motion(after(*m1), h2, wr::Duration(std::llround(t2)), *id2,
                           true, false);
          if (!m2) break;
          auto err = offset(m2->leg.end, target);
          if (std::hypot(err[0], err[1]) < .002) {
            m1 = motion(s, h1, m1->leg.endTime - s.time, *id1, true, true);
            if (!m1) break;
            m2 = motion(after(*m1), h2, m2->leg.endTime - m2->leg.startTime,
                        *id2, true, true);
            if (!m2 || land(m2->leg.end, target, m2->leg.endTime)) break;
            m2->leg.end = target;
            if (!preferredOnly) return std::vector<Motion>{*m1, *m2};
            if (!best || m2->leg.endTime < best->back().leg.endTime)
              best = std::vector<Motion>{*m1, *m2};
            break;
          }
          // Two numerical columns include position/time-varying wind/current.
          auto u = motion(s, h1, wr::Duration(std::llround(t1) + 10), *id1,
                          true, false);
          if (!u) break;
          auto u2 = motion(after(*u), h2, wr::Duration(std::llround(t2)), *id2,
                           true, false);
          auto v = motion(after(*m1), h2, wr::Duration(std::llround(t2) + 10),
                          *id2, true, false);
          if (!u2 || !v) break;
          auto x = offset(m2->leg.end, u2->leg.end),
               y = offset(m2->leg.end, v->leg.end);
          double det = x[0] * y[1] - y[0] * x[1];
          if (std::abs(det) < 1e-12) break;
          t1 += 10 * (err[0] * y[1] - err[1] * y[0]) / det;
          t2 += 10 * (x[0] * err[1] - x[1] * err[0]) / det;
        }
      }
    }
    return best;
  }
  std::optional<std::vector<Motion>> connect(const State& s,
                                             wr::GeoPoint target, double hint,
                                             wr::Duration allowance) {
    auto straight = direct(s, target, hint, allowance);
    if (options.optimizeTacking) {
      const auto budget = straight ? straight->leg.endTime - s.time : allowance;
      if (auto tacked = dogleg(s, target, budget, true);
          tacked && (!straight || tacked->back().leg.endTime < straight->leg.endTime))
        return tacked;
    }
    if (straight) return std::vector<Motion>{*straight};
    return dogleg(s, target, allowance);
  }
  // A contour vertex is only a proposed location. When its direct and
  // two-leg reconstruction fail, Professional may solve this short gap with
  // Professional's full motion and recovery pipeline. The bridge is accepted
  // only if the complete prefix passes independent chronological replay.
  std::optional<std::vector<Motion>> interimBridge(
      const State& s, wr::GeoPoint target, wr::Duration allowance,
      const std::vector<wr::RouteLeg>& prefix, bool recovery = false) {
    if ((!options.allowProfessionalInterimBridge && !recovery) || prefix.empty() ||
        interimBridgesThisCandidate >= 4 ||
        wr::distanceNm(s.point, target) > (recovery ? 60.0 : 30.0))
      return {};
    for (const auto& cached : interimBridgeCache) {
      if (cached.time != s.time || cached.profile != s.profile ||
          cached.prefixLength != prefix.size() ||
          cached.angle != s.angle || cached.fuel != s.fuel ||
          cached.prior != s.prior ||
          cached.modeDuration != s.modeDuration ||
          cached.motorTime != s.motorTime ||
          cached.previousMode != prefix.back().propulsionMode ||
          cached.previousTack != prefix.back().tack ||
          cached.previousTrueWindAngle !=
              prefix.back().trueWindAngleDegrees ||
          cached.allowance != allowance ||
          wr::distanceNm(cached.start, s.point) > 0.0001 ||
          wr::distanceNm(cached.target, target) > 0.0001)
        continue;
      if (cached.motions.empty()) return {};
      ++interimBridgesThisCandidate;
      return cached.motions;
    }
    if (interimBridgeCalls >= 8) return {};
    ++interimBridgeCalls;
    BridgeCacheEntry cached;
    cached.start = s.point;
    cached.target = target;
    cached.time = s.time;
    cached.profile = s.profile;
    cached.prefixLength = prefix.size();
    cached.angle = s.angle;
    cached.fuel = s.fuel;
    cached.prior = s.prior;
    cached.modeDuration = s.modeDuration;
    cached.motorTime = s.motorTime;
    cached.previousMode = prefix.back().propulsionMode;
    cached.previousTack = prefix.back().tack;
    cached.previousTrueWindAngle = prefix.back().trueWindAngleDegrees;
    cached.allowance = allowance;
    const auto rememberFailure = [&]() -> std::optional<std::vector<Motion>> {
      interimBridgeCache.push_back(std::move(cached));
      return {};
    };

    wr::RoutingRequest bridge = request;
    bridge.start = s.point;
    bridge.destination = target;
    bridge.departure = s.time;
    bridge.progress = {};
    if (recovery) {
      bridge.preview = {};
      bridge.partials.reset();
      bridge.options.allowWaiting = false;
      if (!options.workBoundSearch)
        bridge.cancellation = request.cancellation.bounded(
            std::chrono::steady_clock::now() + std::chrono::seconds{3}, {});
    }
    bridge.options.timeStep =
        std::min(bridge.options.timeStep, wr::Duration{recovery ? 900 : 3600});
    bridge.options.headingStepDegrees =
        std::min(bridge.options.headingStepDegrees, 5.0);
    bridge.options.routingEffortPercent = 100;
    const auto remaining =
        request.departure + request.limits.maximumRouteDuration - s.time;
    bridge.limits.maximumRouteDuration = std::min(allowance, remaining);
    if (bridge.limits.maximumRouteDuration <= wr::Duration::zero())
      return rememberFailure();
    bridge.limits.maximumExplorationDistanceNm =
        std::max(50.0, wr::distanceNm(s.point, target) * 4.0);
    bridge.limits.maximumGeneratedStates =
        std::min<std::uint64_t>(bridge.limits.maximumGeneratedStates, 200000);
    bridge.limits.maximumForwardGeneratedStates =
        std::min<std::uint64_t>(bridge.limits.maximumForwardGeneratedStates,
                                120000);
    bridge.limits.maximumFrontierRecoveryGeneratedStates =
        std::min<std::uint64_t>(
            bridge.limits.maximumFrontierRecoveryGeneratedStates, 40000);
    bridge.limits.maximumGraphGeneratedStates =
        std::min<std::uint64_t>(bridge.limits.maximumGraphGeneratedStates,
                                40000);
    bridge.limits.maximumRetainedStates =
        std::min<std::uint64_t>(bridge.limits.maximumRetainedStates, 50000);
    bridge.limits.maximumGraphLabels =
        std::min<std::uint64_t>(bridge.limits.maximumGraphLabels, 50000);
    if (recovery) {
      const auto workLeft = request.limits.maximumGeneratedStates -
          result.diagnostics.generatedStates;
      bridge.limits.maximumGeneratedStates = std::min<std::uint64_t>(workLeft, 25000);
      if (bridge.limits.maximumGeneratedStates == 0) return rememberFailure();
      bridge.limits.maximumForwardGeneratedStates = bridge.limits.maximumGeneratedStates;
      bridge.limits.maximumFrontierRecoveryGeneratedStates = bridge.limits.maximumGeneratedStates;
      bridge.limits.maximumGraphGeneratedStates = bridge.limits.maximumGeneratedStates;
    }
    if (bridge.vessel.propulsion.maximumMotorTime) {
      if (s.motorTime >= *bridge.vessel.propulsion.maximumMotorTime)
        return rememberFailure();
      *bridge.vessel.propulsion.maximumMotorTime -= s.motorTime;
    }
    if (bridge.vessel.propulsion.maximumFuelLitres) {
      if (s.fuel >= *bridge.vessel.propulsion.maximumFuelLitres)
        return rememberFailure();
      *bridge.vessel.propulsion.maximumFuelLitres -= s.fuel;
    }
    const auto started = std::chrono::steady_clock::now();
    const auto operationsBefore = arena.operations;
    auto local = [&] {
      if (!recovery || !options.prefixBridgeOperations)
        return wr::RoutingEngine{}.route(bridge, environment);
      auto childStop = std::make_shared<std::atomic_bool>(false);
      bridge.cancellation = bridge.cancellation.bounded(
          std::chrono::steady_clock::time_point::max(), childStop);
      struct ClearChildStop {
        Arena& arena;
        ~ClearChildStop() { arena.childStop = nullptr; }
      } clear{arena};
      arena.childOperationsEnd = operationsBefore + options.prefixBridgeOperations;
      arena.childStop = childStop.get();
      auto route = wr::RoutingEngine{}.route(bridge, environment);
      if (childStop->load(std::memory_order_relaxed))
        route.diagnostics.stageStopReasons.emplace_back("Quick prefix bridge exhausted its operation allowance");
      return route;
    }();
    if (options.phaseObserver) {
      local.diagnostics.stageStopReasons.push_back(
          "Quick prefix bridge counted operations: " + std::to_string(arena.operations - operationsBefore));
      options.phaseObserver(recovery ? "prefix-bridge" : "interim-bridge", local,
          std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
    }
    if (recovery) {
      result.diagnostics.generatedStates += std::min(
          local.diagnostics.generatedStates, bridge.limits.maximumGeneratedStates);
      result.diagnostics.landChecks += local.diagnostics.landChecks;
    }
    const bool complete =
        local.status == wr::RoutingStatus::Complete ||
        local.status == wr::RoutingStatus::CompleteUsingReverseRecovery ||
        local.status == wr::RoutingStatus::CompleteUsingFrontierRecovery ||
        local.status == wr::RoutingStatus::CompleteUsingGraphFallback;
    if (!complete || !local.validation.passed || local.legs.empty() ||
        local.legs.front().startTime != s.time ||
        wr::distanceNm(local.legs.front().start, s.point) > 0.001 ||
        wr::distanceNm(local.legs.back().end, target) > 0.001 ||
        local.legs.back().endTime - s.time > allowance)
      return rememberFailure();

    State cursor = s;
    std::vector<wr::RouteLeg> joined = prefix;
    for (std::size_t i = 0; i < local.legs.size(); ++i) {
      wr::RouteLeg leg = local.legs[i];
      if (i == 0 && !leg.stationaryWait) {
        const auto& previous = prefix.back();
        leg.propulsionTransition =
            previous.propulsionMode != leg.propulsionMode;
        if (previous.propulsionMode == wr::PropulsionMode::Sail &&
            leg.propulsionMode == wr::PropulsionMode::Sail &&
            previous.tack != wr::Tack::Unknown &&
            leg.tack != wr::Tack::Unknown && previous.tack != leg.tack) {
          const double oldAngle = previous.tack == wr::Tack::Port
              ? -previous.trueWindAngleDegrees
              : previous.trueWindAngleDegrees;
          const double newAngle = leg.tack == wr::Tack::Port
              ? -leg.trueWindAngleDegrees : leg.trueWindAngleDegrees;
          leg.tackTransition = std::abs(oldAngle - newAngle) < 180.0;
          leg.gybeTransition = !leg.tackTransition;
        }
      }
      Motion motion;
      motion.waitDuration = cursor.waitDuration;
      motion.leg = leg;
      motion.motorTime = cursor.motorTime;
      motion.fuel = cursor.fuel + leg.estimatedFuelLitres;
      if (leg.stationaryWait) {
        motion.waitDuration += leg.endTime - leg.startTime;
        motion.prior = cursor.prior;
        motion.profile = cursor.profile;
        motion.angle = cursor.angle;
      } else {
        wr::PerformanceCandidate identity;
        identity.mode = leg.propulsionMode;
        identity.role = leg.profileRole;
        identity.profileIdentity = leg.profileIdentity;
        identity.sailPlan = leg.sailPlan;
        motion.profile = profile(identity);
        motion.angle = leg.tack == wr::Tack::Port
            ? -leg.trueWindAngleDegrees : leg.trueWindAngleDegrees;
        const auto duration = leg.endTime - leg.startTime;
        motion.modeDuration =
            cursor.prior && profiles[cursor.profile].mode == leg.propulsionMode
                ? cursor.modeDuration + duration : duration;
        if (leg.propulsionMode != wr::PropulsionMode::Sail)
          motion.motorTime += duration;
      }
      joined.push_back(leg);
      cached.motions.push_back(std::move(motion));
      cursor = after(cached.motions.back());
    }
    const auto validated = wr::RouteValidator{}.validatePrefix(
        request, environment, *environment.performance, joined);
    if (!validated.passed) {
      // A different candidate can reach the same state through a distinct
      // prefix. Its full chronological replay may succeed even if this one
      // does not, so do not cache a prefix-specific rejection.
      return {};
    }
    if (recovery || result.diagnostics.stageStopReasons.size() < 8)
      result.diagnostics.stageStopReasons.push_back(
          std::string(recovery ? "Quick repaired a repeated prefix: "
                               : "Professional Quick interim bridge: ") +
          std::to_string(prefix.size()) + " prior legs, " +
          std::to_string(local.legs.size()) + " bridge legs, " +
          std::to_string(local.metrics.elapsed.count()) + " seconds, solver=" +
          wr::toString(local.solverPath));
    ++interimBridgesThisCandidate;
    interimBridgeCache.push_back(std::move(cached));
    return interimBridgeCache.back().motions;
  }
  void rememberFailure(const State& state, const std::vector<wr::RouteLeg>& prefix,
                       const std::vector<Trace*>& chain, std::size_t node) {
    if (!options.recoverRepeatedPrefix || prefix.empty() ||
        node >= (refineDeparture ? 96U : 32U) ||
        node >= chain.size() / 2 || chain.size() > 1024)
      return;
    const auto& failed = *chain[node];
    const FailedEdge edge{state.point, failed.point, state.time, failed.time,
                          state.profile};
    const bool repeated = std::find(observedFailures.begin(), observedFailures.end(), edge) !=
                          observedFailures.end();
    if (!repeated) {
      if (observedFailures.size() < options.maximumValidatedCandidates)
        observedFailures.push_back(edge);
      return;
    }
    const double remaining = wr::distanceNm(chain.back()->point, request.destination);
    auto slot = std::find_if(failedReplays.begin(), failedReplays.end(),
                             [&](const auto& saved) { return saved.edge == edge; });
    if (slot != failedReplays.end() && slot->remaining <= remaining) return;
    if (slot == failedReplays.end() && failedReplays.size() == 4) return;
    FailedReplay retry{edge, state, failed.parent->time, prefix, {}, remaining};
    retry.tail.reserve(chain.size() - node);
    for (std::size_t i = node; i < chain.size(); ++i)
      retry.tail.push_back({chain[i]->point, chain[i]->time, chain[i]->stationaryWait});
    if (slot == failedReplays.end()) failedReplays.push_back(std::move(retry));
    else *slot = std::move(retry);
  }

  // The contour supplies a geographic target, while Meridian-style lazy
  // ordering decides which short motions to integrate. Distinct initial
  // headings get turns independently, even when one heading ranks best.
  bool candidate(Trace* end, std::optional<wr::TimePoint> earlierThan = {}) {
    if (candidatesTried >= options.maximumValidatedCandidates) return false;
    ++candidatesTried;
    interimBridgesThisCandidate = 0;
    std::vector<Trace*> chain;
    for (auto p = end; p && p->parent; p = p->parent) chain.push_back(p);
    std::reverse(chain.begin(), chain.end());
    if (request.progress)
      request.progress({wr::RoutingProgressStage::Validation, candidatesTried,
                        options.maximumValidatedCandidates,
                        result.diagnostics.generatedStates, arena.traces.count,
                        result.diagnostics.landChecks,
                        result.diagnostics.closestApproachNm, 100});
    State s{request.start, request.departure};
    std::vector<wr::RouteLeg> legs;
    unsigned contourRejoins = 0;
    for (std::size_t node = 0; node < chain.size(); ++node) {
      auto p = chain[node];
      if (request.progress)
        request.progress({wr::RoutingProgressStage::Validation, candidatesTried,
                          options.maximumValidatedCandidates,
                          result.diagnostics.generatedStates, arena.traces.count,
                          result.diagnostics.landChecks,
                          result.diagnostics.closestApproachNm, 100});
      const auto hint = (p->time - p->parent->time).count();
      if (p->refinedDeparture && !p->stationaryWait) {
        auto leg = motion(s, p->heading, wr::Duration{hint}, p->profile, true);
        if (!leg || wr::distanceNm(leg->leg.end, p->point) > 0.002) return false;
        legs.push_back(leg->leg);
        s = after(*leg);
        continue;
      }
      if (p->stationaryWait) {
        auto waiting = wait(s, wr::Duration{hint});
        if (!waiting) return false;
        legs.push_back(waiting->leg);
        s = after(*waiting);
        continue;
      }
      const wr::Duration allowance{
          std::max<std::int64_t>(1800, hint * 2 + 1200)};
      auto repaired = connect(s, p->point, hint, allowance);
      if (!repaired)
        repaired = interimBridge(s, p->point, allowance, legs);
      // Contour vertices are search proposals, not mandatory waypoints. A
      // precise prefix may reach one at a different tide or wind phase and
      // cannot always reproduce the next proposed point. Professional may
      // reconnect to a nearby later vertex without changing the search step.
      // Keep this recovery small, preserve proposed waits, and independently
      // replay every delivered leg under the original request.
      if (!repaired && options.allowProfessionalInterimBridge &&
          contourRejoins < 4) {
        for (std::size_t ahead = 1; ahead <= 3 && node + ahead < chain.size();
             ++ahead) {
          const auto target = chain[node + ahead];
          if (target->stationaryWait) break;
          if (wr::distanceNm(s.point, target->point) > 30.0) continue;
          const auto joinedHint = (target->time - p->parent->time).count();
          const wr::Duration joinedAllowance{
              std::max<std::int64_t>(1800, joinedHint * 2 + 1200)};
          repaired = connect(s, target->point, joinedHint, joinedAllowance);
          if (!repaired)
            repaired = interimBridge(s, target->point, joinedAllowance, legs);
          if (!repaired) continue;
          if (result.diagnostics.stageStopReasons.size() < 8)
            result.diagnostics.stageStopReasons.push_back(
                "Professional Quick contour rejoin: skipped " +
                std::to_string(ahead) + " proposed vertices after " +
                std::to_string(legs.size()) + " replayed legs");
          node += ahead;
          ++contourRejoins;
          break;
        }
      }
      if (!repaired) {
        rememberFailure(s, legs, chain, node);
        if (result.diagnostics.stageStopReasons.size() < 8)
          result.diagnostics.stageStopReasons.push_back(
              "prefix repair failed at leg " + std::to_string(legs.size()));
        return false;
      }
      for (auto& m : *repaired) {
        legs.push_back(m.leg);
        s = after(m);
      }
    }
    return finishCandidate(s, std::move(legs), earlierThan);
  }

  bool finishCandidate(const State& s, std::vector<wr::RouteLeg> legs,
                       std::optional<wr::TimePoint> earlierThan = {}) {
    if (earlierThan && s.time >= *earlierThan) return false;
    auto terminal =
        connect(s, request.destination, 0,
                std::max(request.options.timeStep * 2, wr::Duration(1800)));
    if (!terminal) {
      if (result.diagnostics.stageStopReasons.size() < 8)
        result.diagnostics.stageStopReasons.push_back(
            "terminal connection failed");
      return false;
    }
    for (auto& m : *terminal) legs.push_back(m.leg);
    if (earlierThan && (legs.empty() || legs.back().endTime >= *earlierThan))
      return false;
    if (options.rejectLocalCrossings && hasLocalCrossing(legs)) {
      if (result.diagnostics.stageStopReasons.size() < 16)
        result.diagnostics.stageStopReasons.push_back("Rejected a local crossing before final replay");
      return false;
    }
    arena.checkpoint();
    auto validation = wr::RouteValidator{}.validate(request, environment,
                                                    *environment.performance,
                                                    legs, &result.diagnostics);
    result.diagnostics.validationSamples += validation.samples;
    if (!validation.passed) {
      if (result.diagnostics.stageStopReasons.size() < 8)
        result.diagnostics.stageStopReasons.push_back(validation.failureReason);
      return false;
    }
    // Professional can retain this contour route as its incumbent. Preserve
    // the departure prefix established by independent dense replay so the
    // final host/plotting gate applies the same bounded coastal policy.
    for (std::size_t i = 0; i < legs.size(); ++i)
      legs[i].coastalDepartureEgress =
          i < validation.coastalDepartureEgressLegs;
    result.legs = std::move(legs);
    result.validation = std::move(validation);
    result.environment = result.validation.environment;
    result.sourceTransitions = result.validation.sourceTransitions;
    result.metrics.elapsed = result.legs.back().endTime - request.departure;
    for (auto& leg : result.legs) {
      result.metrics.distanceNm += wr::distanceNm(leg.start, leg.end);
      result.metrics.tackCount += leg.tackTransition;
      result.metrics.gybeCount += leg.gybeTransition;
      auto duration = leg.endTime - leg.startTime;
      if (leg.stationaryWait)
        result.metrics.waitingTime += duration;
      else if (leg.propulsionMode == wr::PropulsionMode::Sail)
        result.metrics.sailingTime += duration;
      else if (leg.propulsionMode == wr::PropulsionMode::Motor)
        result.metrics.motorOnlyTime += duration;
      else
        result.metrics.motorSailingTime += duration;
      result.metrics.estimatedFuelLitres += leg.estimatedFuelLitres;
      result.metrics.propulsionTransitions += leg.propulsionTransition;
      result.metrics.maximumWindKnots =
          std::max(result.metrics.maximumWindKnots, leg.trueWindSpeedKnots);
      if (leg.waves.available)
        result.metrics.maximumWaveHeightMetres =
            std::max(result.metrics.maximumWaveHeightMetres,
                     leg.waves.significantHeightMetres);
    }
    result.warnings.clear();
    if (result.environment.climatologyWindDuration > wr::Duration{})
      result.warnings.push_back({wr::RoutingWarningCode::ClimatologyWindUsed,
                                 "Route uses authorised climatological wind"});
    if (request.environment.useCurrent &&
        result.environment.currentAssumedZeroDuration > wr::Duration{})
      result.warnings.push_back(
          {wr::RoutingWarningCode::CurrentAssumedZero,
           "Route uses explicitly permitted zero current"});
    if (request.constraints.maximumWaveHeightMetres &&
        result.environment.missingWaveDuration > wr::Duration{})
      result.warnings.push_back({wr::RoutingWarningCode::WaveDataMissing,
                                 "Wave limit could not be checked where "
                                 "missing wave data was explicitly waived"});
    if (options.allowCoastalEndpointLeeway && coastalDepartureLeeway)
      result.warnings.push_back({
          wr::RoutingWarningCode::CoastalEndpointLeeway,
          "Departure is inside the configured shore buffer; the validated "
          "route moves away from shore without crossing land"});
    if (options.allowCoastalEndpointLeeway && coastalDestinationLeeway)
      result.warnings.push_back({
          wr::RoutingWarningCode::CoastalEndpointLeeway,
          "Destination is inside the configured shore buffer; the validated "
          "route approaches it without crossing land"});
    result.status = wr::RoutingStatus::Complete;
    result.diagnostics.closestApproachNm = 0;
    result.diagnostics.completedEffortPercent = 100;
    result.diagnostics.cumulativeGeneratedStates =
        result.diagnostics.generatedStates;
    if (options.reanchorContours) {
      result.searchVariant = "vquick-confirmed-contour";
      result.message = "Quick re-anchored contour with independently validated arrival";
      result.diagnostics.stageStopReasons.push_back(
          "Quick confirmed " + std::to_string(confirmedMotions) + " motions across " +
          std::to_string(reanchoredLayers) + " re-anchored contour layers");
    } else {
      result.message = "Original contour route with explicit arrival and independent chronological validation";
    }
    return true;
  }
  bool recoverPrefixes() {
    if (failedReplays.empty() || request.cancellation.cancelled()) return false;
    arena.deadline = std::min(arena.deadline, std::chrono::steady_clock::now() +
                                           std::chrono::seconds{25});
    std::stable_sort(failedReplays.begin(), failedReplays.end(),
                     [](const auto& a, const auto& b) { return a.remaining < b.remaining; });
    for (const auto& retry : failedReplays) {
      if (!wr::RouteValidator{}.validatePrefix(request, environment,
            *environment.performance, retry.prefix).passed)
        continue;
      result.diagnostics.stageStopReasons.push_back(
          "Quick retry at repeated prefix after " + std::to_string(retry.prefix.size()) +
          " legs, first gap " + std::to_string(wr::distanceNm(retry.state.point,
                                                             retry.tail.front().point)) + " NM");
      // Start from the last independently replayed leg. Rejoin a nearby
      // later contour vertex if the failed vertex cannot be reached exactly.
      for (std::size_t start = 0; start < std::min<std::size_t>(4, retry.tail.size()); ++start) {
        if (retry.tail[start].wait || interimBridgeCalls >= 8) break;
        State state = retry.state;
        auto legs = retry.prefix;
        auto proposed = retry.proposedStart;
        bool connected = true;
        interimBridgesThisCandidate = 0;
        for (std::size_t i = start; i < retry.tail.size(); ++i) {
          const auto& point = retry.tail[i];
          const auto hint = (point.time - proposed).count();
          proposed = point.time;
          if (point.wait) {
            auto waiting = wait(state, wr::Duration{hint});
            if (!waiting) { connected = false; break; }
            legs.push_back(waiting->leg);
            state = after(*waiting);
            continue;
          }
          const wr::Duration allowance{
              std::max<std::int64_t>(1800, hint * 2 + 1200)};
          auto repaired = connect(state, point.point, hint, allowance);
          if (!repaired)
            repaired = interimBridge(state, point.point, allowance, legs, true);
          if (!repaired) {
            result.diagnostics.stageStopReasons.push_back(
                "Quick retry could not reconnect after " + std::to_string(legs.size()) + " legs");
            connected = false;
            break;
          }
          for (const auto& motion : *repaired) {
            legs.push_back(motion.leg);
            state = after(motion);
          }
        }
        if (connected && finishCandidate(state, std::move(legs))) {
          result.message = "Quick route with bounded prefix repair and independent chronological validation";
          result.searchVariant = "quick-repeated-prefix-repair";
          return true;
        }
      }
    }
    return false;
  }

  wr::PartialRouteTrace freezePartial(const Trace* end) const {
    struct Waypoint { wr::GeoPoint point; wr::TimePoint time; bool wait; };
    std::vector<Waypoint> points;
    for (auto* p = end; p && p->parent; p = p->parent) {
      if ((points.size() + 1) * sizeof(Waypoint) > request.partials->byteBudget()) return {};
      points.push_back({p->point, p->time, p->stationaryWait});
    }
    std::reverse(points.begin(), points.end());
    const auto bytes = sizeof(wr::PartialRouteTrace) + points.capacity() * sizeof(Waypoint);
    auto replayOptions = options;
    replayOptions.allowProfessionalInterimBridge = false;
    replayOptions.maximumRuntime = std::chrono::seconds{5};
    return {bytes, [points = std::move(points), replayOptions](
        const wr::RoutingRequest& replayRequest, const wr::RoutingEnvironment& source,
        wr::RoutingDiagnostics&) {
      Search replay(replayRequest, source, replayOptions);
      State s{replayRequest.start, replayRequest.departure};
      std::vector<wr::RouteLeg> legs;
      auto previousTime = replayRequest.departure;
      try {
        for (const auto& target : points) {
          const auto hint = (target.time - previousTime).count();
          previousTime = target.time;
          if (target.wait) {
            auto waiting = replay.wait(s, wr::Duration{hint});
            if (!waiting) break;
            legs.push_back(waiting->leg); s = replay.after(*waiting);
          } else {
            auto repaired = replay.connect(s, target.point, hint,
                wr::Duration{std::max<std::int64_t>(1800, hint * 2 + 1200)});
            if (!repaired) break;
            for (const auto& m : *repaired) { legs.push_back(m.leg); s = replay.after(m); }
          }
        }
      } catch (const Stop&) { /* independently validate the reconstructed prefix */ }
      return legs;
    }, request.environment};
  }
  // Keep the first validated arrival. A more distant point on the same
  // front may have a faster final tack or a better replayed prefix.
  bool compareFinishes(const std::vector<std::pair<double, Trace*>>& nearest,
                       std::size_t first) {
    if (!options.compareFinalApproaches || result.legs.empty() ||
        first + 1 >= nearest.size() ||
        candidatesTried >= options.maximumValidatedCandidates)
      return true;

    // Check between approaches. One replay can exceed this soft allowance,
    // but all existing per-search limits and cancellation checks still apply.
    const auto start = arena.operations;
    const auto allowance = std::max<std::uint64_t>(1000, start / 8);
    auto best = std::move(result);
    auto display = std::move(best.visualization);
    for (auto n = first + 1; n < nearest.size() &&
                            candidatesTried < options.maximumValidatedCandidates &&
                            arena.operations - start < allowance; ++n) {
      result = {};
      result.solverPath = best.solverPath;
      // The guarded providers count against this slot throughout the search.
      result.diagnostics = std::move(best.diagnostics);
      try {
        if (candidate(nearest[n].second, best.legs.back().endTime)) {
          best = std::move(result);
          continue;
        }
      } catch (const Stop&) {
        best.diagnostics = std::move(result.diagnostics);
        break;
      } catch (const std::bad_alloc&) {
        best.diagnostics = std::move(result.diagnostics);
        break;
      }
      best.diagnostics = std::move(result.diagnostics);
    }
    // Offshore has a private deadline. Its caller checks the parent token.
    if (!field && request.cancellation.cancelled())
      throw Stop{wr::RoutingStatus::Cancelled, "cancelled"};
    result = std::move(best);
    result.visualization = std::move(display);
    return true;
  }

  bool arrivals(const IsoRouteList& routes) {
    std::vector<std::pair<double, Trace*>> nearest;
    std::array<std::pair<double, Trace*>, 4> partialSeeds;
    for (auto& seed : partialSeeds) seed = {std::numeric_limits<double>::infinity(), nullptr};
    for (auto route : routes) {
      Position* p = route->skippoints->point;
      do {
        arena.checkpoint();
        if (!p->propagated && p->trace) {
          double d = wr::distanceNm(p->trace->point, request.destination);
          if (request.partials && d < partialSeeds.back().first) {
            partialSeeds.back() = {d, p->trace};
            std::stable_sort(partialSeeds.begin(), partialSeeds.end(),
                [](const auto& a, const auto& b) { return a.first < b.first; });
          }
          result.diagnostics.closestApproachNm =
              std::min(result.diagnostics.closestApproachNm, d);
          if (d <= largestStepNm * 1.25) nearest.emplace_back(d, p->trace);
        }
        p = p->next;
      } while (p != route->skippoints->point);
    }
    if (request.partials) {
      const auto captureStarted = std::chrono::steady_clock::now();
      for (const auto& seed : partialSeeds) {
        if (!seed.second) continue;
        request.partials->offer(seed.second->point, seed.second->time,
            "Quick contour frontier", [&] { return freezePartial(seed.second); }, wr::PartialRoutePhase::Contour);
      }
      // Optional copying must not reduce the contour solver's wall allowance.
      arena.deadline += std::chrono::steady_clock::now() - captureStarted;
    }
    std::sort(nearest.begin(), nearest.end(),
              [](auto a, auto b) { return a.first < b.first; });
    for (std::size_t n = 0; n < std::min<std::size_t>(nearest.size(), 8); ++n) {
      if (candidatesTried >= options.maximumValidatedCandidates) break;
      if (candidate(nearest[n].second)) return compareFinishes(nearest, n);
    }
    if (!failedReplays.empty() && !checkedAlternateBranches && nearest.size() > 8) {
      checkedAlternateBranches = true;
      const auto failed = failedReplays.front().edge;
      std::vector<wr::GeoPoint> triedBranches{failed.to};
      for (std::size_t n = 8; n < nearest.size() && triedBranches.size() < 5; ++n) {
        arena.checkpoint();
        if (candidatesTried >= options.maximumValidatedCandidates) break;
        auto* branch = nearest[n].second;
        while (branch->parent && branch->time > failed.plannedArrival)
          branch = branch->parent;
        if (std::any_of(triedBranches.begin(), triedBranches.end(), [&](const auto& point) {
              return wr::distanceNm(point, branch->point) < 1.0;
            })) continue;
        triedBranches.push_back(branch->point);
        if (candidate(nearest[n].second)) {
          result.diagnostics.stageStopReasons.push_back(
              "Quick validated an arrival through a different early branch");
          result.searchVariant = "quick-alternate-early-branch";
          return compareFinishes(nearest, n);
        }
      }
      result.diagnostics.stageStopReasons.push_back(
          "Quick alternate early branches tested: " +
          std::to_string(triedBranches.size() - 1) + " from " +
          std::to_string(nearest.size()) + " arrival candidates");
    }
    return false;
  }
  bool propagate(Position* p, IsoRouteList& output, wr::Duration dt,
                 bool refine = false) {
    if (p->propagated) return false;
    p->propagated = true;
    const auto s = state(p->trace);
    auto e = weather(s.point, s.time);
    if (!e) return false;
    const double from = wr::normalizeHeading(
        wr::vectorDirectionToDegrees(e->wind.velocity) + 180);
    Position* points = nullptr;
    unsigned count = 0;
    bool usableProfile = false;
    std::vector<double> refinedAngles;
    if (options.optimizeTacking) {
      for (const auto angle : environment.performance->preferredTackingAngles(
               wr::vectorMagnitudeKnots(e->wind.velocity))) {
        if (!std::isfinite(angle) ||
            angle < request.constraints.minimumTrueWindAngleDegrees ||
            angle > request.constraints.maximumTrueWindAngleDegrees ||
            std::any_of(angles.begin(), angles.end(), [angle](double other) {
              return std::abs(angle - other) < 0.25;
            })) continue;
        if (refinedAngles.empty()) refinedAngles = angles;
        refinedAngles.push_back(angle);
        refinedAngles.push_back(-angle);
      }
      std::sort(refinedAngles.begin(), refinedAngles.end());
    }
    for (double a : (refinedAngles.empty() ? angles : refinedAngles)) {
      arena.checkpoint();
      double h = wr::normalizeHeading(from + a);
      if (s.prior &&
          std::abs(wr::angularDifferenceDegrees(h, p->trace->heading)) >
              request.options.maximumSearchAngleDegrees)
        continue;
      auto id = select(s, h, *e);
      if (!id) continue;
      usableProfile = true;
      if (result.diagnostics.generatedStates >=
          request.limits.maximumGeneratedStates)
        throw Stop{wr::RoutingStatus::ResourceLimitReached,
                   "generated state limit"};
      ++result.diagnostics.generatedStates;
      auto m = motion(s, h, dt, *id, refine, true, &*e);
      if (!m) {
        ++result.diagnostics.constraintRejections;
        continue;
      }
      largestStepNm =
          std::max(largestStepNm, wr::distanceNm(s.point, m->leg.end));
      auto trace = new Trace(arena, p->trace, m->leg.end, m->leg.endTime);
      trace->heading = h;
      trace->angle = m->angle;
      trace->profile = *id;
      trace->tack = m->leg.tackTransition;
      trace->gybe = m->leg.gybeTransition;
      trace->modeDuration = m->modeDuration;
      trace->motorTime = m->motorTime;
      trace->fuel = m->fuel;
      trace->hasMotion = true;
      trace->refinedDeparture = refine;
      trace->waitDuration = m->waitDuration;
      auto q = new Position(arena, m->leg.end.latitude,
                            longitude(m->leg.end.longitude), trace);
      trace->release();
      if (points) {
        q->prev = points->prev;
        q->next = points;
        points->prev->next = q;
        points->prev = q;
      } else {
        points = q;
        q->prev = q->next = q;
      }
      ++count;
    }
    if (count < ((refine || options.reanchorContours) ? 1U : 3U)) {
      if (points) DeletePoints(points);
      // A calm or unsupported polar speed must not erase the temporal
      // frontier. Retain a bounded, independently validated stationary wait
      // only when no configured heading has usable vessel performance.
      if (!usableProfile) {
        if (auto waiting = wait(s, dt)) {
          if (result.diagnostics.generatedStates >= request.limits.maximumGeneratedStates)
            throw Stop{wr::RoutingStatus::ResourceLimitReached, "generated state limit"};
          ++result.diagnostics.generatedStates;
          auto trace = new Trace(arena, p->trace, s.point, waiting->leg.endTime);
          trace->stationaryWait = true;
          trace->hasMotion = s.prior;
          trace->heading = p->trace->heading;
          trace->angle = s.angle;
          trace->profile = s.profile;
          trace->motorTime = s.motorTime;
          trace->fuel = s.fuel;
          trace->waitDuration = waiting->waitDuration;
          auto q = new Position(arena, p->lat, p->lon, trace);
          trace->release();
          q->next = q->prev = q;
          output.push_back(new IsoRoute(q->BuildSkipList()));
        }
      }
      return false;
    }
    output.push_back(new IsoRoute(points->BuildSkipList()));
    return true;
  }

  // At equal times, preserve the best admissible short-step branch in each
  // departure sector. These traces carry actual motions through the merge
  // handoff, so replay need not hit an Euler waypoint in the departure area.
  bool seedRefinedDeparture(IsoRouteList& front) {
    constexpr unsigned sectors = 24;
    const auto bearing = wr::initialBearingDegrees(request.start, request.destination);
    const auto step = std::min(request.options.timeStep, wr::Duration{1800});
    const auto horizon = std::min(wr::Duration{12 * 3600},
                                  request.limits.maximumRouteDuration);
    unsigned steps = 0;
    unsigned preserved = 0;
    for (auto elapsed = wr::Duration{}; elapsed < horizon && steps < 48; ++steps) {
      arena.checkpoint();
      const auto dt = std::min({step, horizon - elapsed,
                               wr::Duration{elapsed < std::chrono::hours{2} ? 900 : 1800}});
      IsoRouteList grown;
      for (auto* seed : front) {
        propagate(seed->skippoints->point, grown, dt, true);
        delete seed;
      }
      front.clear();
      if (grown.empty()) break;
      if (arrivals(grown)) return true;

      std::array<Trace*, sectors> best{};
      std::array<double, sectors> score{};
      Trace* guideBest = nullptr;
      double guideScore = std::numeric_limits<double>::infinity();
      for (auto* route : grown) {
        auto* first = route->skippoints->point;
        auto* point = first;
        do {
          arena.checkpoint();
          const auto where = point->trace->point;
          const double angle = wr::normalizeHeading(
              wr::initialBearingDegrees(request.start, where) - bearing + 7.5);
          const auto sector = std::min(sectors - 1, static_cast<unsigned>(angle / 15.0));
          const double progress = wr::distanceNm(request.start, where);
          if (!best[sector] || progress > score[sector]) {
            best[sector] = point->trace;
            score[sector] = progress;
          }
          if (options.departureRemaining) {
            const double guided = options.departureRemaining(where);
            if (guided < guideScore) {
              guideBest = point->trace;
              guideScore = guided;
            }
          }
          point = point->next;
        } while (point != first);
      }
      const auto retain = [&](Trace* trace) {
        auto* point = new Position(arena, trace->point.latitude,
                                   longitude(trace->point.longitude), trace);
        point->next = point->prev = point;
        front.push_back(new IsoRoute(point->BuildSkipList()));
      };
      for (auto* trace : best) if (trace) retain(trace);
      if (guideBest && std::find(best.begin(), best.end(), guideBest) == best.end())
        retain(guideBest);
      for (auto* route : grown) delete route;
      elapsed += dt;
      preserved = static_cast<unsigned>(front.size());
      if (request.progress && (steps % 4 == 0)) {
        request.progress({wr::RoutingProgressStage::ForwardIsochrone, 1, 1,
                          result.diagnostics.generatedStates, arena.traces.count,
                          result.diagnostics.landChecks,
                          result.diagnostics.closestApproachNm, 100,
                          request.departure + elapsed});
      }
    }
    result.diagnostics.stageStopReasons.push_back(
        "Quick refined departure retained " + std::to_string(preserved) +
        " branches after " + std::to_string(steps) + " short steps");
    return false;
  }

  bool crossesRecentTrack(const Trace* before, wr::GeoPoint end) {
    if (options.avoidEarlierTrack) {
      // A near-retrace has no strict intersection. Try the next heading
      // offset when a moving leg heads straight back along the last chord.
      if (before->parent) {
        const auto [x, y] = localDelta(before->point, before->parent->point);
        const auto [u, v] = localDelta(before->point, end);
        const double length = std::hypot(x, y);
        const double next = std::hypot(u, v);
        if (length >= .04 && next >= .04 && x*u + y*v > 0 &&
            std::abs(x*v - y*u) < .06 * length * next) return true;
      }
      // This is the shortlist of confirmed motions, not the full frontier.
      // Charge the additional history scan against the geometry work limit.
      for (auto* p = before->parent; p && p->parent; p = p->parent) {
        arena.checkpoint();
        if (wr::crossesSailedLeg(p->parent->point, p->point, before->point, end))
          return true;
      }
    }
    double sailed = localDistance(before->point, end);
    auto* last = before;
    bool adjacent = true;
    for (auto* prior = before->parent; prior; prior = prior->parent) {
      const double leg = localDistance(prior->point, last->point);
      if (leg <= .002) continue;
      sailed += leg;
      if (sailed > 30.) break;
      if (!adjacent && localCross(prior->point, last->point, before->point, end)) return true;
      adjacent = false;
      last = prior;
    }
    return false;
  }

  Trace* confirmSlice(Trace* previous, double proposedHeading, wr::Duration slice) {
    const auto at = state(previous);
    const auto sample = weather(at.point, at.time);
    if (!sample) return nullptr;
    for (const double offset : {0., -7.5, 7.5, -15., 15.}) {
      const double heading = wr::normalizeHeading(proposedHeading + offset);
      const auto profile = select(at, heading, *sample);
      if (!profile) continue;
      const auto exact = motion(at, heading, slice, *profile, true, true, &*sample);
      if (!exact || crossesRecentTrack(previous, exact->leg.end)) continue;
      auto* child = new Trace(arena, previous, exact->leg.end, exact->leg.endTime);
      child->heading = exact->leg.headingDegrees;
      child->angle = exact->angle;
      child->profile = exact->profile;
      child->tack = exact->leg.tackTransition;
      child->gybe = exact->leg.gybeTransition;
      child->modeDuration = exact->modeDuration;
      child->motorTime = exact->motorTime;
      child->fuel = exact->fuel;
      child->hasMotion = true;
      child->refinedDeparture = true;
      child->waitDuration = exact->waitDuration;
      return child;
    }
    return nullptr;
  }

  // Select candidates from the geometric contour, then advance the shortlist
  // together to reuse the same forecast frames across independent branches.
  void reanchorFront(IsoRouteList& front) {
    struct Ranked { Trace* trace; double remaining; unsigned sector; };
    struct Branch { Trace* proposal; Trace* checked; };
    std::vector<Ranked> choices;
    const double passageBearing = wr::initialBearingDegrees(request.start, request.destination);
    for (const auto* route : front) {
      const auto* first = route->skippoints->point;
      auto* point = first;
      do {
        arena.checkpoint();
        auto* source = point->trace;
        if (source && !point->propagated && source->parent) {
          const double direct = wr::distanceNm(source->point, request.destination);
          const double fromStart = wr::distanceNm(request.start, source->point);
          double remaining = options.departureRemaining && fromStart < 35.
              ? options.departureRemaining(source->point)
              : options.arrivalRemaining ? options.arrivalRemaining(source->point) : direct;
          const auto direction = options.arrivalRemaining && direct < 150.
              ? wr::initialBearingDegrees(request.destination, source->point) : source->heading;
          unsigned sector = static_cast<unsigned>(wr::normalizeHeading(direction) / 30.) % 12;
          if (options.forecastAdjustment && direct > 170. && fromStart > 45.) {
            remaining += options.forecastAdjustment(source->point, source->time);
            const double bearing = wr::initialBearingDegrees(request.start, source->point);
            const double across = fromStart * std::sin(
                wr::angularDifferenceDegrees(passageBearing, bearing) * std::acos(-1.) / 180.);
            sector = static_cast<unsigned>(std::clamp(12. + std::floor(across / 45.), 0., 23.));
          }
          if (field) {
            const double rad = std::acos(-1.) / 180.;
            const double dev =
                (wr::initialBearingDegrees(request.start, source->point) -
                 passageBearing) *
                rad;
            const double lateral = fromStart * std::sin(dev);
            sector = static_cast<unsigned>(std::clamp(
                12. +
                    std::floor(lateral / std::clamp(.13 * fromStart, 1., 45.)),
                0., 23.));
            remaining = field->estimate(source->point, source->time, direct);
          }
          choices.push_back({source, remaining, sector});
        }
        point = point->next;
      } while (point != first);
    }
    std::stable_sort(choices.begin(), choices.end(), [](const auto& a, const auto& b) {
      return a.remaining < b.remaining;
    });
    std::vector<Branch> shortlist;
    std::array<unsigned, 24> sectors{};
    constexpr unsigned maxBranches = 16;
    constexpr unsigned maxShortlist = 24;
    for (unsigned pass = 0; pass < 3 && shortlist.size() < maxShortlist; ++pass) {
      for (const auto& choice : choices) {
        if (shortlist.size() >= maxShortlist) break;
        if (field) {
          const double radius =
              wr::distanceNm(request.start, choice.trace->point);
          const double slack = std::clamp(.065 * radius, 1.5, 35.);
          if (choice.remaining > choices.front().remaining + slack) continue;
        }
        if (pass < 2 && sectors[choice.sector] > pass) continue;
        if (std::any_of(shortlist.begin(), shortlist.end(), [&](const auto& branch) {
              const auto* old = branch.proposal;
              return old == choice.trace || (old->profile == choice.trace->profile &&
                     wr::distanceNm(old->point, choice.trace->point) < .25 &&
                     std::abs(wr::angularDifferenceDegrees(old->heading, choice.trace->heading)) < 12.);
            })) continue;
        auto* checked = choice.trace->stationaryWait ? choice.trace : choice.trace->parent;
        checked->retain();
        shortlist.push_back({choice.trace, checked});
        ++sectors[choice.sector];
      }
    }
    for (bool advancing = true; advancing;) {
      advancing = false;
      for (auto& branch : shortlist) {
        if (!branch.checked || branch.checked->time >= branch.proposal->time) continue;
        arena.checkpoint();
        const auto slice = std::min(wr::Duration{900}, branch.proposal->time - branch.checked->time);
        double h = branch.proposal->heading;
        if (field) {
          auto w = weather(branch.checked->point, branch.checked->time);
          if (w)
            h = wr::normalizeHeading(
                wr::vectorDirectionToDegrees(w->wind.velocity) + 180. +
                branch.proposal->angle);
        }
        auto* next = confirmSlice(branch.checked, h, slice);
        branch.checked->release();
        branch.checked = next;
        advancing |= next && next->time < branch.proposal->time;
      }
    }
    std::vector<Trace*> accepted;
    for (const auto& branch : shortlist) {
      if (!branch.checked) continue;
      auto* trace = branch.checked;
      if (accepted.size() == maxBranches || std::any_of(accepted.begin(), accepted.end(),
          [&](const auto* other) {
            return trace->profile == other->profile && wr::distanceNm(trace->point, other->point) < .25 &&
                   std::abs(wr::angularDifferenceDegrees(trace->heading, other->heading)) < 12.;
          })) {
        trace->release();
        continue;
      }
      accepted.push_back(trace);
    }
    for (auto* route : front) delete route;
    front.clear();
    for (auto* trace : accepted) {
      auto* point = new Position(arena, trace->point.latitude, longitude(trace->point.longitude), trace);
      trace->release();
      point->next = point->prev = point;
      front.push_back(new IsoRoute(point->BuildSkipList()));
    }
    confirmedMotions += static_cast<unsigned>(accepted.size());
    ++reanchoredLayers;
  }

  void merge(IsoRouteList& merged, IsoRouteList& input) {
    IsoRouteList unmerged;
    while (!input.empty()) {
      arena.checkpoint();
      auto first = input.front();
      input.pop_front();
      bool combined = false;
      while (!input.empty()) {
        arena.checkpoint();
        auto second = input.front();
        input.pop_front();
        IsoRouteList joined;
        if (Merge(joined, first, second, 0, false)) {
          input.splice(input.end(), joined);
          combined = true;
          break;
        }
        unmerged.push_back(second);
      }
      if (!combined) merged.push_back(first);
      input.splice(input.end(), unmerged);
    }
  }
  void captureFront(const IsoRouteList& front) {
    if (!options.captureVisualization) return;
    auto& layers = result.visualization.isochrones;
    if (!visualizationSampler.shouldCapture(layers)) return;
    wr::IsochroneLayer layer;
    std::size_t remaining = 1024, traces = 4;
    for (const auto* route : front) {
      if (!remaining || !route->skippoints) break;
      wr::IsochroneContour contour;
      const auto* start = route->skippoints->point;
      const auto* p = start;
      do {
        arena.checkpoint();
        if (!remaining) break;
        contour.points.push_back({p->lat, p->lon});
        --remaining;
        if (p->trace) {
          layer.time = std::max(layer.time, p->trace->time);
          if (traces) {
            wr::IsochroneTrace trace;
            trace.endpoint = p->trace->point;
            auto* parent = p->trace;
            while (parent && trace.route.size() < 256) {
              trace.route.push_back(parent->point);
              trace.times.push_back(parent->time);
              parent = parent->parent;
            }
            if (!parent) {
              std::reverse(trace.route.begin(), trace.route.end());
              std::reverse(trace.times.begin(), trace.times.end());
              layer.traces.push_back(std::move(trace));
              --traces;
            }
          }
        }
        p = p->next;
      } while (p != start);
      // Never close a contour that was truncated by the display allowance.
      contour.closed = p == start;
      if (contour.closed && contour.points.size() > 1)
        contour.points.push_back(contour.points.front());
      if (contour.points.size() > 1)
        layer.contours.push_back(std::move(contour));
    }
    if (!layer.contours.empty()) layers.push_back(std::move(layer));
  }

  wr::RoutingResult run() {
    arena.checkpoint();
    if (environment.landAndBoundaries &&
        environment.landAndBoundaries->pointForbidden(request.start)) {
      result.status = wr::RoutingStatus::InvalidStart;
      result.message = "departure is on land";
      return result;
    }
    if (environment.landAndBoundaries &&
        environment.landAndBoundaries->pointForbidden(request.destination)) {
      result.status = wr::RoutingStatus::InvalidDestination;
      result.message = "destination is on land";
      return result;
    }
    if (!options.allowCoastalEndpointLeeway &&
        request.constraints.landSafetyMarginNm > 0 &&
        environment.landAndBoundaries) {
      if (land(request.start, request.start, request.departure)) {
        result.status = wr::RoutingStatus::InvalidStart;
        result.message =
            "departure lies inside the configured land safety margin (no "
            "implicit harbour waiver)";
        return result;
      }
      if (land(request.destination, request.destination, request.departure)) {
        result.status = wr::RoutingStatus::InvalidDestination;
        result.message =
            "destination lies inside the configured land safety margin (no "
            "implicit harbour waiver)";
        return result;
      }
    }
    if (!weather(request.start, request.departure)) {
      result.status = missingStatus;
      result.message = "departure environment unavailable or constrained";
      return result;
    }
    auto trace = new Trace(arena, nullptr, request.start, request.departure);
    auto point = new Position(arena, request.start.latitude,
                              request.start.longitude, trace);
    trace->release();
    point->next = point->prev = point;
    IsoRouteList front;
    front.push_back(new IsoRoute(point->BuildSkipList()));
    if (refineDeparture && seedRefinedDeparture(front)) return result;
    const auto maxLayers = std::min<std::int64_t>(
        10000, request.limits.maximumRouteDuration.count() / 60 + 1);
    for (std::int64_t layer = 0; layer < maxLayers && !front.empty(); ++layer) {
      if (arrivals(front)) {
        return result;
      }
      if (candidatesTried >= options.maximumValidatedCandidates)
        throw Stop{wr::RoutingStatus::ResourceLimitReached,
                   "candidate validation allowance reached"};
      IsoRouteList grown;
      double closest = INFINITY, furthest = 0;
      for (auto route : front) {
        auto p = route->skippoints->point;
        do {
          closest = std::min(
              closest, wr::distanceNm(p->trace->point, request.destination));
          furthest = std::max(furthest,
                              wr::distanceNm(request.start, p->trace->point));
          p = p->next;
        } while (p != route->skippoints->point);
      }
      const double factor =
          request.options.adaptiveTimeStep
              ? std::min(std::min(1., .1 + .9 * closest / 40.),
                         std::min(1., .1 + .9 * furthest / 40.))
              : 1.;
      auto dt = std::max(wr::Duration(10),
                         wr::Duration(std::llround(
                             request.options.timeStep.count() * factor)));
      for (auto route : front) {
        bool propagated = false;
        auto p = route->skippoints->point;
        do {
          if (propagate(p, grown, dt)) propagated = true;
          // Broad heading fans can fill the transient arena before the
          // retained frontier is large. Compact pending contours while their
          // immutable parents remain alive; never raise the memory ceiling.
          if (grown.size() > 1 &&
              arena.traces.count >
                  request.limits.maximumRetainedStates * 3 / 4) {
            IsoRouteList compacted;
            merge(compacted, grown);
            grown.splice(grown.end(), compacted);
          }
          p = p->next;
        } while (p != route->skippoints->point);
        if (propagated) grown.push_front(new IsoRoute(route));
      }
      for (auto route : front) delete route;
      front.clear();
      if (grown.empty()) break;
      merge(front, grown);
      for (auto route : front) route->ReduceClosePoints();
      if (options.reanchorContours) reanchorFront(front);
      captureFront(front);
      preview.publish([&] {
        wr::RoutingPreview view;
        std::size_t remaining = wr::RoutingPreviewPublisher::maximumFrontPoints;
        const Trace* representative = nullptr;
        double closest = std::numeric_limits<double>::infinity();
        for (const auto* route : front) {
          if (!remaining || !route->skippoints) break;
          wr::IsochroneContour contour;
          auto* first = route->skippoints->point;
          auto* point = first;
          do {
            contour.points.push_back({point->lat, point->lon});
            --remaining;
            if (point->trace) {
              view.time = std::max(view.time, point->trace->time);
              const double distance = wr::distanceNm(point->trace->point, request.destination);
              if (distance < closest) { closest = distance; representative = point->trace; }
            }
            point = point->next;
          } while (point != first && remaining);
          contour.closed = point == first;
          view.contours.push_back(std::move(contour));
        }
        for (auto* p = representative; p && view.path.size() < wr::RoutingPreviewPublisher::maximumPathPoints; p = p->parent)
          view.path.push_back(p->point);
        std::reverse(view.path.begin(), view.path.end());
        return view;
      });
      result.diagnostics.retainedStates = std::max<std::uint64_t>(
          result.diagnostics.retainedStates, arena.traces.count);
      if (request.progress)
        request.progress({wr::RoutingProgressStage::ForwardIsochrone, 1, 1,
                          result.diagnostics.generatedStates,
                          arena.traces.count, result.diagnostics.landChecks,
                          result.diagnostics.closestApproachNm, 100});
    }
    result.status = missingStatus;
    result.message =
        "no validated endpoint connection within the available environment and "
        "search bounds";
    if (candidatesTried >= options.maximumValidatedCandidates) {
      result.status = wr::RoutingStatus::ResourceLimitReached;
      result.message = "candidate validation allowance reached";
    }
    if (options.reanchorContours)
      result.diagnostics.stageStopReasons.push_back(
          "Quick confirmed " + std::to_string(confirmedMotions) + " motions across " +
          std::to_string(reanchoredLayers) + " re-anchored contour layers");
    return result;
  }
};
}  // namespace original_routing::detail

namespace original_routing {
namespace {
wr::RoutingResult runSearch(const wr::RoutingRequest& request,
                            const wr::RoutingEnvironment& environment,
                            const Options& options,
                            bool refineDeparture = false,
                            const detail::OffshoreField* field = nullptr) {
  wr::RoutingResult invalid;
  std::unique_ptr<detail::Search> search;
  try {
    if (request.cancellation.cancelled()) {
      invalid.status = wr::RoutingStatus::Cancelled;
      invalid.message = "cancelled";
      return invalid;
    }
    const auto validPoint = [](wr::GeoPoint p) {
      return std::isfinite(p.latitude) && std::isfinite(p.longitude) &&
             std::abs(p.latitude) <= 90;
    };
    if (!validPoint(request.start)) {
      invalid.status = wr::RoutingStatus::InvalidStart;
      return invalid;
    }
    if (!validPoint(request.destination)) {
      invalid.status = wr::RoutingStatus::InvalidDestination;
      return invalid;
    }
    if (!environment.performance ||
        !environment.performance->valid(&invalid.message)) {
      invalid.status = wr::RoutingStatus::InvalidVesselConfiguration;
      return invalid;
    }
    const auto bounded = [](double x, double lo, double hi) {
      return std::isfinite(x) && x >= lo && x <= hi;
    };
    const auto optionalLimit = [&](std::optional<double> x) {
      return !x || bounded(*x, 0, 1e9);
    };
    if (!std::isfinite(request.options.headingStepDegrees) ||
        request.options.headingStepDegrees < .5 ||
        request.options.headingStepDegrees > 90 ||
        request.options.timeStep < wr::Duration(60) ||
        request.limits.maximumRouteDuration <= wr::Duration::zero() ||
        request.options.timeStep > std::chrono::hours(24 * 7) ||
        (request.limits.maximumRouteDuration > std::chrono::days{366} &&
         request.limits.maximumRouteDuration != wr::kNoPassageDurationLimit) ||
        !bounded(request.constraints.minimumTrueWindAngleDegrees, 0, 180) ||
        !bounded(request.constraints.maximumTrueWindAngleDegrees, 0, 180) ||
        request.constraints.minimumTrueWindAngleDegrees >
            request.constraints.maximumTrueWindAngleDegrees ||
        !bounded(request.constraints.landSafetyMarginNm, 0, 100) ||
        !bounded(request.constraints.maximumLatitudeDegrees, 0, 90) ||
        !bounded(request.options.maximumSearchAngleDegrees, 0, 180) ||
        !bounded(request.options.destinationToleranceNm, 0, 100) ||
        !bounded(request.limits.maximumExplorationDistanceNm, .001,
                 1000000000) ||
        !optionalLimit(request.constraints.maximumTrueWindKnots) ||
        !optionalLimit(request.constraints.maximumApparentWindKnots) ||
        !optionalLimit(request.constraints.maximumWaveHeightMetres) ||
        !optionalLimit(request.constraints.minimumDepthMetres) ||
        !optionalLimit(request.constraints.maximumOpposingWindCurrent) ||
        !optionalLimit(request.vessel.propulsion.maximumFuelLitres) ||
        request.vessel.tackPenalty < wr::Duration{} ||
        request.vessel.gybePenalty < wr::Duration{} ||
        request.vessel.sailPlanChangePenalty < wr::Duration{} ||
        request.vessel.propulsion.modeChangePenalty < wr::Duration{} ||
        request.vessel.propulsion.minimumMotorRun < wr::Duration{} ||
        request.limits.maximumRetainedStates >
            std::numeric_limits<std::size_t>::max() / 8 ||
        options.replaySlice < wr::Duration(1) ||
        options.replaySlice > wr::Duration(300) ||
        options.maximumRuntime.count() <= 0 ||
        options.maximumRuntime > std::chrono::hours(24)) {
      invalid.status = wr::RoutingStatus::InvalidVesselConfiguration;
      invalid.message = "invalid Original routing options";
      return invalid;
    }
    if (request.objective.kind != wr::ObjectiveKind::Fastest &&
        request.objective.kind != wr::ObjectiveKind::FastestUnderSafetyLimits) {
      invalid.status = wr::RoutingStatus::InvalidVesselConfiguration;
      invalid.message =
          "Original supports deterministic fastest-route objectives only";
      return invalid;
    }
    search = std::make_unique<detail::Search>(request, environment, options,
                                              refineDeparture, field);
    try {
      auto result = search->run();
      if (result.status != wr::RoutingStatus::Complete && options.recoverRepeatedPrefix &&
          !request.cancellation.cancelled() && search->recoverPrefixes())
        return std::move(search->result);
      return result;
    } catch (const detail::Stop& stop) {
      // The original contour guard still stops geometry processing. Replaying
      // a copied candidate needs neither the aborted contour nor its storage.
      const std::string_view reason = stop.reason;
      if (options.recoverRepeatedPrefix && !request.cancellation.cancelled() &&
          (reason == "contour nesting limit" ||
           reason == "candidate validation allowance reached" ||
           (refineDeparture && reason == "retained lineage limit"))) {
        try {
          if (search->recoverPrefixes()) return std::move(search->result);
        } catch (const detail::Stop&) {
          // Preserve the original failure if the bounded retry also stops.
        }
      }
      throw;
    }
  } catch (const detail::Stop& stop) {
    if (search) {
      invalid = std::move(search->result);
    }
    invalid.status = stop.status;
    invalid.message = stop.reason;
  } catch (const std::bad_alloc&) {
    invalid.status = wr::RoutingStatus::ResourceLimitReached;
    invalid.message = "memory allocation failed";
  } catch (const std::exception& e) {
    invalid.status = wr::RoutingStatus::InternalError;
    invalid.message = e.what();
  } catch (...) {
    invalid.status = wr::RoutingStatus::InternalError;
    invalid.message = "provider or callback threw an unknown exception";
  }
  invalid.legs.clear();
  invalid.validation = {};
  return invalid;
}
}  // namespace

std::optional<wr::RoutingResult> offshoreCandidate(
    wr::RoutingRequest request, const wr::RoutingEnvironment& environment,
    Options options, wr::TimePoint forecastEnd, const WindHint& hint) {
  if (request.cancellation.cancelled()) return {};
  request.preview = {};
  request.partials.reset();
  request.progress = {};
  const auto parent = request.cancellation;
  request.cancellation = parent.bounded(
      std::chrono::steady_clock::now() + std::chrono::seconds(90), nullptr);
  detail::OffshoreField field;
  if (!field.build(request, environment, forecastEnd, hint)) return {};
  options.reanchorContours = true;
  options.rejectLocalCrossings = true;
  options.recoverRepeatedPrefix = true;
  auto candidate = runSearch(request, environment, options, true, &field);
  // A private timeout during optional comparisons must not discard a
  // validated finish. Cancellation of the caller still takes precedence.
  if (parent.cancelled() ||
      (request.cancellation.cancelled() &&
       (!options.compareFinalApproaches || !candidate.validation.passed ||
        candidate.status != wr::RoutingStatus::Complete)))
    return {};
  candidate.engineIdentity = "original";
  candidate.searchVariant = "quick-offshore-forecast";
  return candidate;
}

namespace {
wr::RoutingResult compareTrack(const wr::RoutingRequest& request,
    const wr::RoutingEnvironment& environment, const Options& options,
    wr::RoutingResult best) {
  if (!options.reanchorContours || !options.rejectLocalCrossings ||
      !best.validation.passed || best.status != wr::RoutingStatus::Complete ||
      request.cancellation.cancelled() ||
      best.diagnostics.generatedStates >= request.limits.maximumGeneratedStates ||
      best.diagnostics.validationSamples >= request.limits.maximumValidationSamples ||
      !wr::poorTrackProgress(best.legs)) return best;

  auto trial = request;
  trial.limits.maximumGeneratedStates -= best.diagnostics.generatedStates;
  trial.limits.maximumValidationSamples -= best.diagnostics.validationSamples;
  trial.partials.reset();
  trial.preview = {};
  trial.progress = {};
  auto controls = options;
  controls.avoidEarlierTrack = true;
  // Spend only remaining search work. Do not give this comparison a new
  // wall-clock deadline. Caller cancellation still applies at every checkpoint.
  controls.workBoundSearch = true;
  auto retry = runSearch(trial, environment, controls, true);
  const bool faster = retry.status == wr::RoutingStatus::Complete &&
      retry.validation.passed && !retry.legs.empty() &&
      retry.legs.back().endTime < best.legs.back().endTime &&
      (!options.acceptTrackAlternative || options.acceptTrackAlternative(retry));
  if (request.cancellation.cancelled()) {
    wr::RoutingResult cancelled;
    cancelled.status = wr::RoutingStatus::Cancelled;
    return cancelled;
  }
  if (faster) std::swap(best, retry);
  best.diagnostics.generatedStates += retry.diagnostics.generatedStates;
  best.diagnostics.weatherSamples += retry.diagnostics.weatherSamples;
  best.diagnostics.landChecks += retry.diagnostics.landChecks;
  best.diagnostics.validationSamples += retry.diagnostics.validationSamples;
  best.diagnostics.retainedStates = std::max(best.diagnostics.retainedStates,
                                            retry.diagnostics.retainedStates);
  best.diagnostics.stageStopReasons.push_back(faster
      ? "Quick found an earlier validated arrival avoiding the previous track"
      : "Quick track comparison retained the original arrival");
  return best;
}
}  // namespace

wr::RoutingResult Engine::refineDeparture(const wr::RoutingRequest& request,
    const wr::RoutingEnvironment& environment, const Options& options,
    wr::RoutingResult incumbent) const {
    if (incumbent.validation.passed)
      return compareTrack(request, environment, options, std::move(incumbent));
    const auto used = incumbent.diagnostics.generatedStates;
    const auto& reasons = incumbent.diagnostics.stageStopReasons;
    const bool repeated = std::count_if(reasons.begin(), reasons.end(), [](const auto& text) {
      return text.starts_with("prefix repair failed at leg ");
    }) >= 2 || std::any_of(reasons.begin(), reasons.end(), [](const auto& text) {
      return text.starts_with("Quick retry at repeated prefix");
    });
    if (request.cancellation.cancelled() || !repeated ||
        used >= request.limits.maximumGeneratedStates ||
        wr::distanceNm(request.start, request.destination) < 60.0)
      return incumbent;

    auto trial = request;
    trial.limits.maximumGeneratedStates -= used;
    trial.partials.reset();
    auto bounded = options;
    bounded.maximumRuntime = std::min(bounded.maximumRuntime,
                                      std::chrono::milliseconds{210000});
    const auto started = std::chrono::steady_clock::now();
    auto retry = runSearch(trial, environment, bounded, true);
    if (options.phaseObserver)
      options.phaseObserver("diverse-departure", retry,
          std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
    const bool complete = retry.status == wr::RoutingStatus::Complete &&
                          retry.validation.passed && !retry.legs.empty();
    if (complete) {
      if (!options.reanchorContours)
        retry.searchVariant = "quick-refined-diverse-departure";
      retry.diagnostics.stageStopReasons.push_back(
          "Quick delivered a validated arrival after refining the departure branches");
    } else {
      incumbent.diagnostics.stageStopReasons.push_back(
          "Quick refined departure ended " + wr::toString(retry.status) + ": " + retry.message);
      for (const auto& reason : retry.diagnostics.stageStopReasons)
        incumbent.diagnostics.stageStopReasons.push_back("Refined departure: " + reason);
    }
    auto& selected = complete ? retry : incumbent;
    const auto& other = complete ? incumbent : retry;
    selected.diagnostics.generatedStates += other.diagnostics.generatedStates;
    selected.diagnostics.weatherSamples += other.diagnostics.weatherSamples;
    selected.diagnostics.landChecks += other.diagnostics.landChecks;
    selected.diagnostics.validationSamples += other.diagnostics.validationSamples;
    selected.diagnostics.retainedStates = std::max(selected.diagnostics.retainedStates,
                                                  other.diagnostics.retainedStates);
    return compareTrack(request, environment, options, std::move(selected));
}

wr::RoutingResult Engine::route(const wr::RoutingRequest& request,
                                const wr::RoutingEnvironment& environment,
                                const Options& options) const {
  if (options.retryDiverseDeparture) {
    auto original = options;
    original.retryDiverseDeparture = false;
    original.reanchorContours = false;
    auto incumbent = route(request, environment, original);
    return refineDeparture(request, environment, options, std::move(incumbent));
  }
  const auto run = [&](const wr::RoutingRequest& input, const Options& controls, const char* phase) {
    const auto started = std::chrono::steady_clock::now();
    auto route = runSearch(input, environment, controls);
    if (options.phaseObserver)
      options.phaseObserver(phase, route,
          std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
    return route;
  };
  if (!options.optimizeTacking) return run(request, options, "ordinary");

  auto ordinary = options;
  ordinary.optimizeTacking = false;
  auto incumbent = run(request, ordinary, "ordinary");
  const auto used = incumbent.diagnostics.generatedStates;
  if (request.cancellation.cancelled() ||
      incumbent.status == wr::RoutingStatus::InvalidStart ||
      incumbent.status == wr::RoutingStatus::InvalidDestination ||
      incumbent.status == wr::RoutingStatus::InvalidVesselConfiguration ||
      used >= request.limits.maximumGeneratedStates)
    return incumbent;

  // Different headings can change which contour branches survive pruning.
  // Compare against the ordinary route under the same physical constraints.
  auto trial = request;
  trial.limits.maximumGeneratedStates -= used;
  trial.partials.reset();
  trial.preview = {};
  if (!options.workBoundSearch)
    trial.cancellation = request.cancellation.bounded(
        std::chrono::steady_clock::now() + std::chrono::seconds{45}, {});
  auto optimized = run(trial, options, "optimized-tacking");
  if (request.cancellation.cancelled()) {
    wr::RoutingResult cancelled;
    cancelled.status = wr::RoutingStatus::Cancelled;
    cancelled.message = "cancelled";
    return cancelled;
  }
  const bool select = optimized.status == wr::RoutingStatus::Complete &&
                      optimized.validation.passed && !optimized.legs.empty() &&
                      (!incumbent.validation.passed ||
                       optimized.metrics.elapsed < incumbent.metrics.elapsed);
  auto& selected = select ? optimized : incumbent;
  const auto& other = select ? incumbent : optimized;
  selected.diagnostics.generatedStates += other.diagnostics.generatedStates;
  selected.diagnostics.weatherSamples += other.diagnostics.weatherSamples;
  selected.diagnostics.landChecks += other.diagnostics.landChecks;
  selected.diagnostics.validationSamples += other.diagnostics.validationSamples;
  selected.diagnostics.retainedStates = std::max(
      selected.diagnostics.retainedStates, other.diagnostics.retainedStates);
  selected.diagnostics.stageStopReasons.push_back(
      select ? "Optimize Tacking selected a faster validated route"
             : "Optimize Tacking kept the regular search result");
  return std::move(selected);
}
}  // namespace original_routing
