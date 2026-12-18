// SPDX-License-Identifier: GPL-3.0-or-later
#include <gtest/gtest.h>
#include "original_routing/Engine.h"
#include "original_routing/Offshore.h"
#include "original_routing/VisualizationSampler.h"
#include "supercpn/weather_routing/CoastalEndpointPolicy.h"
#include <future>
#include <cmath>
#include <stdexcept>
#include "Polar.h"

namespace {
namespace wr = supercpn::weather_routing;
struct ConstantBoat : wr::VesselPerformanceModel {
  explicit ConstantBoat(double speed) : speed(speed) {}
  double speed;
  bool valid(std::string* = nullptr) const override { return true; }
  wr::PerformanceCandidate evaluate(wr::PropulsionMode mode, wr::ProfileRole,
                                    const std::string&, double, double,
                                    const wr::WaveSample&) const override {
    return {mode == wr::PropulsionMode::Sail,
            wr::PropulsionMode::Sail,
            wr::ProfileRole::SailOnly,
            "constant",
            0,
            speed,
            0};
  }
  std::vector<wr::PerformanceCandidate> candidates(
      double ws, double wa, const wr::WaveSample& waves, wr::PropulsionMode,
      wr::Duration) const override {
    return {evaluate(wr::PropulsionMode::Sail, wr::ProfileRole::SailOnly,
                     "constant", ws, wa, waves)};
  }
};

struct TackingBoat final : ConstantBoat {
  TackingBoat() : ConstantBoat(2) {}
  std::vector<double> preferredTackingAngles(double) const override {
    return {43};
  }
  wr::PerformanceCandidate evaluate(wr::PropulsionMode mode, wr::ProfileRole role,
                                    const std::string& id, double wind, double angle,
                                    const wr::WaveSample& waves) const override {
    auto sample = ConstantBoat::evaluate(mode, role, id, wind, angle, waves);
    if (std::abs(angle - 43) < .5) sample.speedThroughWaterKnots = 8;
    return sample;
  }
};
wr::RoutingRequest request() {
  wr::RoutingRequest r;
  r.start = {-20, 179};
  r.destination = {-20, -179};
  r.departure = wr::TimePoint{wr::Duration{1789891200}};
  r.environment.useCurrent = false;
  r.environment.useWaves = false;
  r.constraints.minimumTrueWindAngleDegrees = 40;
  r.constraints.maximumTrueWindAngleDegrees = 160;
  r.constraints.maximumLatitudeDegrees = 90;  // OpenCPN's unrestricted default.
  r.options.timeStep = std::chrono::hours(3);
  r.options.headingStepDegrees = 10;
  r.limits.maximumRetainedStates = 65536;
  r.limits.maximumGeneratedStates = 20000000;
  return r;
}
wr::RoutingEnvironment environment(double speed = 8) {
  wr::UniformWeatherProvider::Configuration weather;
  weather.windTowardKnots = wr::Vector2{0, -15};
  wr::RoutingEnvironment e;
  e.grib = std::make_shared<wr::UniformWeatherProvider>(weather);
  e.performance = std::make_shared<ConstantBoat>(speed);
  e.landAndBoundaries = std::make_shared<wr::OpenWaterProvider>();
  return e;
}
// Build short, constant-speed test legs. The independent replay below
// verifies the entire fixture, including timing, before using its result.
std::vector<wr::RouteLeg> constantTrack(const wr::RoutingRequest& r,
                                       std::initializer_list<wr::GeoPoint> waypoints) {
  std::vector<wr::RouteLeg> legs;
  auto position = r.start;
  auto time = r.departure;
  for (const auto waypoint : waypoints) {
    const auto count = static_cast<int>(std::ceil(wr::distanceNm(position, waypoint) / 6.));
    for (int left = count; left > 0; --left) {
      const auto bearing = wr::initialBearingDegrees(position, waypoint);
      const auto miles = wr::distanceNm(position, waypoint) / left;
      wr::RouteLeg leg;
      leg.start = position;
      leg.startTime = time;
      leg.courseThroughWaterDegrees = leg.courseOverGroundDegrees = leg.headingDegrees = bearing;
      leg.speedThroughWaterKnots = leg.speedOverGroundKnots = 8.;
      leg.profileIdentity = "constant";
      leg.sailPlan = 0;
      time += wr::Duration{std::llround(miles * 3600. / 8.)};
      position = wr::destinationPoint(position, bearing, miles);
      leg.end = position;
      leg.endTime = time;
      legs.push_back(leg);
    }
  }
  return legs;
}

// Issue 75. Exercise the actual source resolver and independent route replay
// with a forecast whose southern edge lies between the two endpoints.
TEST(OriginalEngine, StLuciaToProvincetownResumesForecastAtGridEdge) {
  auto r = request();
  r.start = {13.995120, -61.027420};
  r.destination = {42.233333, -70.161990};
  r.environment.climatology = wr::ClimatologyFallbackPolicy::AllowWithWarning;
  auto e = environment();
  wr::UniformWeatherProvider::Configuration wind;
  wind.windTowardKnots = wr::Vector2{15., 0.};
  wind.source = wr::EnvironmentalSource::Climatology;
  e.climatology = std::make_shared<wr::UniformWeatherProvider>(wind);
  wind.area = {-80., 24., -50., 48.};
  wind.source = wr::EnvironmentalSource::GribForecast;
  e.grib = std::make_shared<wr::UniformWeatherProvider>(wind);
  for (bool forecast : {true, false}) {
    if (!forecast) e.grib.reset();
    const auto legs = constantTrack(r, {r.destination});
    const auto validation = wr::RouteValidator{}.validate(r, e, *e.performance, legs);
    ASSERT_TRUE(validation.passed) << validation.failureReason;
    const auto& usage = validation.environment;
    EXPECT_GT(usage.climatologyWindDuration.count(), 0);
    EXPECT_EQ(usage.gribWindDuration.count() > 0, forecast);
    EXPECT_EQ((usage.gribWindDuration + usage.climatologyWindDuration).count(),
              (legs.back().endTime - r.departure).count());
  }
}

TEST(OriginalEngine, TrackRetryProtectsValidatedArrivalAndRespectsWorkLimit) {
  auto r = request();
  auto e = environment();
  original_routing::Options options;
  options.reanchorContours = true;
  options.rejectLocalCrossings = true;
  wr::RoutingResult previous;
  previous.status = wr::RoutingStatus::Complete;
  r.constraints.minimumTrueWindAngleDegrees = 0.;
  r.constraints.maximumTrueWindAngleDegrees = 180.;
  previous.legs = constantTrack(r, {{-19.,-179.}, {-19.,179.}, r.destination});
  previous.validation = wr::RouteValidator{}.validate(r, e, *e.performance, previous.legs);
  ASSERT_TRUE(previous.validation.passed) << previous.validation.failureReason;
  previous.metrics.elapsed = previous.legs.back().endTime - r.departure;
  options.maximumGeometryOperations = 1;
  auto kept = original_routing::Engine{}.refineDeparture(r, e, options, previous);
  ASSERT_TRUE(kept.validation.passed);
  EXPECT_EQ(kept.metrics.elapsed.count(), previous.metrics.elapsed.count());
  ASSERT_FALSE(kept.diagnostics.stageStopReasons.empty());
  EXPECT_NE(kept.diagnostics.stageStopReasons.back().find("retained"), std::string::npos);
  options.maximumGeometryOperations = 200000000;
  bool checked = false;
  options.acceptTrackAlternative = [&](wr::RoutingResult&) { checked = true; return false; };
  auto rejected = original_routing::Engine{}.refineDeparture(r, e, options, previous);
  EXPECT_TRUE(checked);
  EXPECT_EQ(rejected.metrics.elapsed.count(), previous.metrics.elapsed.count());
  options.acceptTrackAlternative = {};
  auto improved = original_routing::Engine{}.refineDeparture(r, e, options, previous);
  ASSERT_TRUE(improved.validation.passed);
  EXPECT_LT(improved.metrics.elapsed.count(), previous.metrics.elapsed.count());
  EXPECT_TRUE(wr::RouteValidator{}.validate(r, e, *e.performance, improved.legs).passed);
}

TEST(OriginalEngine,
     PluginDefaultsAndDatelineBothDirectionsRequireValidatedEndpoint) {
  auto r = request();
  for (int i = 0; i < 2; ++i) {
    const auto result = original_routing::Engine{}.route(r, environment());
    ASSERT_EQ(result.status, wr::RoutingStatus::Complete) << result.message;
    ASSERT_TRUE(result.validation.passed);
    ASSERT_FALSE(result.legs.empty());
    EXPECT_LT(wr::distanceNm(result.legs.back().end, r.destination), .003);
    EXPECT_GT(result.diagnostics.validationSamples, 0U);
    std::swap(r.start, r.destination);
  }
}
TEST(OriginalEngine, DisplayIsBoundedAndDoesNotChangeAcceptedRoute) {
  original_routing::Options options;
  options.captureVisualization = true;
  const auto a =
      original_routing::Engine{}.route(request(), environment(), options);
  const auto b = original_routing::Engine{}.route(request(), environment());
  ASSERT_EQ(a.status, wr::RoutingStatus::Complete);
  EXPECT_EQ(a.metrics.elapsed, b.metrics.elapsed);
  EXPECT_EQ(a.diagnostics.generatedStates, b.diagnostics.generatedStates);
  EXPECT_FALSE(a.visualization.isochrones.empty());
  EXPECT_LE(a.visualization.isochrones.size(), 128U);
  EXPECT_TRUE(b.visualization.isochrones.empty());
  std::size_t inspected = 0;
  for (const auto& layer : a.visualization.isochrones)
    for (const auto& trace : layer.traces) {
      ASSERT_EQ(trace.times.size(), trace.route.size());
      ASSERT_FALSE(trace.times.empty());
      // Compare epoch ticks so GoogleTest does not instantiate the chrono
      // std::format printer, which needs macOS 13.3 with recent Apple libc++.
      EXPECT_EQ(trace.times.front().time_since_epoch().count(),
                request().departure.time_since_epoch().count());
      EXPECT_LE(trace.times.back().time_since_epoch().count(),
                layer.time.time_since_epoch().count());
      for (std::size_t i = 1; i < trace.times.size(); ++i)
        EXPECT_GT(trace.times[i].time_since_epoch().count(),
                  trace.times[i - 1].time_since_epoch().count());
      ++inspected;
    }
  EXPECT_GT(inspected, 0U);
}

TEST(OriginalEngine, CancellationDuringFinalComparisonStopsSearch) {
  struct Boat final : ConstantBoat {
    Boat() : ConstantBoat(8) {}
    mutable std::size_t calls = 0;
    std::size_t cancelAfter = 0;
    std::shared_ptr<std::atomic_bool> stop = std::make_shared<std::atomic_bool>(false);
    wr::PerformanceCandidate evaluate(wr::PropulsionMode mode, wr::ProfileRole role,
                                       const std::string& id, double wind, double angle,
                                       const wr::WaveSample& waves) const override {
      if (cancelAfter && calls >= cancelAfter) stop->store(true);
      ++calls;
      return ConstantBoat::evaluate(mode, role, id, wind, angle, waves);
    }
  };
  auto r = request();
  r.destination = {-20.48, 179.29};
  r.options.headingStepDegrees = 20;
  auto e = environment();
  auto boat = std::make_shared<Boat>();
  e.performance = boat;
  r.cancellation = r.cancellation.bounded(
      std::chrono::steady_clock::time_point::max(), boat->stop);
  const auto first = original_routing::Engine{}.route(r, e);
  ASSERT_TRUE(first.validation.passed);
  boat->cancelAfter = boat->calls;
  boat->calls = 0;
  original_routing::Options options;
  options.compareFinalApproaches = true;
  const auto cancelled = original_routing::Engine{}.route(r, e, options);
  EXPECT_TRUE(boat->stop->load());
  EXPECT_EQ(wr::RoutingStatus::Cancelled, cancelled.status);
  EXPECT_FALSE(cancelled.validation.passed);
  EXPECT_TRUE(cancelled.legs.empty());
}

TEST(OriginalEngine, SameFrontCanImproveValidatedArrival) {
  auto r = request();
  r.destination = {-20.48, 179.29};
  r.options.headingStepDegrees = 20;
  const auto e = environment();
  original_routing::Options options;
  options.captureVisualization = true;
  const auto first = original_routing::Engine{}.route(r, e, options);
  ASSERT_TRUE(first.validation.passed);
  options.compareFinalApproaches = true;
  const auto best = original_routing::Engine{}.route(r, e, options);
  ASSERT_TRUE(best.validation.passed);
  ASSERT_FALSE(best.legs.empty());
  EXPECT_LT(best.metrics.elapsed.count(), first.metrics.elapsed.count());
  EXPECT_EQ((best.legs.back().endTime - r.departure).count(),
            best.metrics.elapsed.count());
  ASSERT_FALSE(first.visualization.isochrones.empty());
  EXPECT_EQ(first.visualization.isochrones.size(),
            best.visualization.isochrones.size());
}

TEST(OriginalEngine, FinalComparisonRespectsCandidateLimit) {
  auto r = request();
  r.destination = {-20.48, 179.29};
  r.options.headingStepDegrees = 20;
  const auto e = environment();
  original_routing::Options options;
  options.maximumValidatedCandidates = 1;
  const auto first = original_routing::Engine{}.route(r, e, options);
  ASSERT_TRUE(first.validation.passed);
  options.compareFinalApproaches = true;
  const auto limited = original_routing::Engine{}.route(r, e, options);
  ASSERT_TRUE(limited.validation.passed);
  EXPECT_EQ(first.metrics.elapsed.count(), limited.metrics.elapsed.count());
  EXPECT_EQ(first.legs.size(), limited.legs.size());
}

TEST(OriginalEngine, OptimizedTackUsesPhysicalHeadingsAndReplays) {
  auto r = request();
  r.start = {0, 0};
  r.destination = wr::destinationPoint(r.start, 0, 12);
  r.constraints.minimumTrueWindAngleDegrees = 0;
  r.options.timeStep = std::chrono::hours{1};
  r.options.headingStepDegrees = 20;
  r.vessel.tackPenalty = std::chrono::minutes{4};
  auto e = environment();
  e.performance = std::make_shared<TackingBoat>();
  const auto baseline = original_routing::Engine{}.route(r, e);
  original_routing::Options options;
  options.optimizeTacking = true;
  const auto optimized = original_routing::Engine{}.route(r, e, options);
  ASSERT_TRUE(baseline.validation.passed) << baseline.message;
  ASSERT_TRUE(optimized.validation.passed) << optimized.message;
  EXPECT_LT(optimized.metrics.elapsed, baseline.metrics.elapsed);
  EXPECT_TRUE(std::any_of(optimized.legs.begin(), optimized.legs.end(),
                         [](const auto& leg) { return leg.tackTransition; }));
}
TEST(OriginalEngine, VisualizationSamplesTheEntireVoyageWithinBound) {
  original_routing::VisualizationSampler sampler;
  std::vector<int> displayed;
  for (int front = 0; front < 1024; ++front) {
    if (sampler.shouldCapture(displayed)) displayed.push_back(front);
    ASSERT_LE(displayed.size(), 128U);
  }
  ASSERT_FALSE(displayed.empty());
  EXPECT_EQ(displayed.front(), 0);
  EXPECT_GE(displayed.back(), 1008);
  for (std::size_t i = 1; i < displayed.size(); ++i)
    EXPECT_GT(displayed[i], displayed[i - 1]);
}
TEST(OriginalEngine, MissingRequestedDataAndCancellationCannotComplete) {
  auto r = request();
  r.environment.useCurrent = true;
  r.environment.missingCurrent = wr::MissingCurrentPolicy::Disallow;
  EXPECT_EQ(original_routing::Engine{}.route(r, environment()).status,
            wr::RoutingStatus::CurrentDataRequired);
  r.environment.useCurrent = false;
  r.environment.useWaves = true;
  r.environment.missingWaves = wr::MissingWavePolicy::DisallowWhenConstrained;
  r.constraints.maximumWaveHeightMetres = 2;
  EXPECT_EQ(original_routing::Engine{}.route(r, environment()).status,
            wr::RoutingStatus::WaveDataRequired);
  r.cancellation.cancel();
  auto cancelled = original_routing::Engine{}.route(r, environment());
  EXPECT_EQ(cancelled.status, wr::RoutingStatus::Cancelled);
  EXPECT_TRUE(cancelled.legs.empty());
}

TEST(OriginalEngine, WorkBoundSearchKeepsGeometryLimitsAndCancellation) {
  auto r = request();
  original_routing::Options options;
  options.maximumRuntime = std::chrono::milliseconds{1};
  options.workBoundSearch = true;
  options.optimizeTacking = true;
  const auto complete = original_routing::Engine{}.route(r, environment(), options);
  ASSERT_TRUE(complete.validation.passed) << complete.message;
  EXPECT_LT(wr::distanceNm(complete.legs.back().end, r.destination), .003);

  options.maximumGeometryOperations = 1;
  const auto limited = original_routing::Engine{}.route(r, environment(), options);
  EXPECT_EQ(limited.status, wr::RoutingStatus::ResourceLimitReached);
  EXPECT_TRUE(limited.legs.empty());

  options.maximumGeometryOperations = 200000000;
  r.cancellation.cancel();
  const auto cancelled = original_routing::Engine{}.route(r, environment(), options);
  EXPECT_EQ(cancelled.status, wr::RoutingStatus::Cancelled);
  EXPECT_TRUE(cancelled.legs.empty());
}

TEST(OriginalEngine, ConcurrentRequestsKeepBoatProvidersIndependent) {
  auto fast = std::async(std::launch::async, [] {
    return original_routing::Engine{}.route(request(), environment(8));
  });
  auto slow = original_routing::Engine{}.route(request(), environment(4));
  auto result = fast.get();
  ASSERT_EQ(result.status, wr::RoutingStatus::Complete);
  ASSERT_EQ(slow.status, wr::RoutingStatus::Complete);
  EXPECT_GT(slow.metrics.elapsed.count(), result.metrics.elapsed.count() * 1.9);
}

struct EndpointBufferProvider final : wr::LandAndBoundaryProvider {
  wr::GeoPoint start, destination;
  bool actualLand{};
  bool pointForbidden(wr::GeoPoint point) const override {
    return actualLand && wr::distanceNm(point, destination) < 0.3;
  }
  bool segmentForbidden(wr::GeoPoint a, wr::GeoPoint b,
                        double margin) const override {
    if (actualLand && wr::distanceNm(b, destination) < 0.3) return true;
    return margin > 0.0 &&
           (wr::distanceNm(a, start) < 0.5 ||
            wr::distanceNm(b, start) < 0.5 ||
            wr::distanceNm(a, destination) < 0.5 ||
            wr::distanceNm(b, destination) < 0.5);
  }
  double distanceToForbiddenNm(wr::GeoPoint point) const override {
    return (wr::distanceNm(point, start) < 0.5 ||
            wr::distanceNm(point, destination) < 0.5) ? 0.1 : 10.0;
  }
  std::string identity() const override { return "endpoint-buffer-test"; }
};

TEST(OriginalEngine, ProfessionalCoastalLeewayIsScopedAndValidated) {
  auto r = request();
  r.start = {-20.0, -130.0};
  r.destination = {-20.0, -129.8};
  r.constraints.landSafetyMarginNm = 0.4;
  auto e = environment();
  auto coast = std::make_shared<EndpointBufferProvider>();
  coast->start = r.start;
  coast->destination = r.destination;
  e.landAndBoundaries = coast;
  EXPECT_EQ(original_routing::Engine{}.route(r, e).status,
            wr::RoutingStatus::InvalidStart);
  original_routing::Options options;
  options.allowCoastalEndpointLeeway = true;
  const auto result = original_routing::Engine{}.route(r, e, options);
  ASSERT_EQ(result.status, wr::RoutingStatus::Complete) << result.message;
  ASSERT_TRUE(result.validation.passed);
  EXPECT_LT(wr::distanceNm(result.legs.back().end, r.destination), 0.003);
  const auto coastalWarning = [](const wr::RoutingWarning& warning) {
    return warning.code == wr::RoutingWarningCode::CoastalEndpointLeeway;
  };
  EXPECT_EQ(std::count_if(result.warnings.begin(), result.warnings.end(),
                          coastalWarning), 2);
  coast->actualLand = true;
  EXPECT_EQ(original_routing::Engine{}.route(r, e, options).status,
            wr::RoutingStatus::InvalidDestination);
}

TEST(OriginalEngine, ValidatedCoastalDepartureSurvivesDeliveredChordChecks) {
  auto r = request();
  r.start = {-20.0, -130.0};
  r.destination = {-20.0, -129.8};
  r.constraints.landSafetyMarginNm = 0.4;
  auto e = environment();
  auto coast = std::make_shared<EndpointBufferProvider>();
  coast->start = r.start;
  coast->destination = {-40.0, -100.0};  // Only the departure needs leeway.
  e.landAndBoundaries = coast;
  original_routing::Options options;
  options.allowCoastalEndpointLeeway = true;
  const auto result = original_routing::Engine{}.route(r, e, options);
  ASSERT_EQ(result.status, wr::RoutingStatus::Complete) << result.message;
  ASSERT_TRUE(result.validation.passed);
  ASSERT_FALSE(result.legs.empty());
  // The first chord extends beyond the local endpoint reach. It needs the
  // validated prefix allowance as well as full stand-off for the rest.
  ASSERT_GT(wr::distanceNm(r.start, result.legs.front().end),
            wr::coastalEndpointReachNm(r.constraints.landSafetyMarginNm));
  EXPECT_TRUE(result.legs.front().coastalDepartureEgress);
  bool fullMarginResumed = false;
  for (const auto& leg : result.legs) {
    EXPECT_FALSE(fullMarginResumed && leg.coastalDepartureEgress);
    if (!leg.coastalDepartureEgress) fullMarginResumed = true;
    const auto forbidden = [&](wr::GeoPoint a, wr::GeoPoint b, double margin) {
      return coast->segmentForbiddenAt(a, b, leg.startTime, margin);
    };
    const bool rejected = leg.coastalDepartureEgress
        ? wr::coastalDepartureChordForbidden(
              r.start, leg.start, leg.end, r.constraints.landSafetyMarginNm,
              forbidden)
        : forbidden(leg.start, leg.end, r.constraints.landSafetyMarginNm);
    EXPECT_FALSE(rejected) << "A chronologically validated departure was lost "
                             "before the delivered-route safety gate";
  }
}

TEST(OriginalEngine, OffshoreDepartureDoesNotAcquireCoastalAllowance) {
  auto r = request();
  r.start = {-20.0, -130.0};
  r.destination = {-20.0, -129.8};
  r.constraints.landSafetyMarginNm = 0.4;
  original_routing::Options options;
  options.allowCoastalEndpointLeeway = true;
  const auto result = original_routing::Engine{}.route(r, environment(), options);
  ASSERT_EQ(result.status, wr::RoutingStatus::Complete) << result.message;
  ASSERT_TRUE(result.validation.passed);
  for (const auto& leg : result.legs) EXPECT_FALSE(leg.coastalDepartureEgress);
}

// Use the actual first-install polar: unlike ConstantBoat it does not supply
// speed outside 50..150 degrees, even if the configured limits are 40..160.
struct DefaultPolarBoat final : wr::VesselPerformanceModel {
  mutable Polar polar;
  DefaultPolarBoat() {
    wxString error;
    if (!polar.Open(wxString(WEATHER_ROUTING_SOURCE_DIR) +
                        "/data/polars/Example/Test-TWS-0-20+60.pol", error))
      throw std::runtime_error(error.ToStdString());
  }
  bool valid(std::string* = nullptr) const override { return true; }
  wr::PerformanceCandidate evaluate(wr::PropulsionMode mode, wr::ProfileRole,
                                    const std::string&, double wind, double angle,
                                    const wr::WaveSample&) const override {
    const double speed = polar.Speed(angle, wind, nullptr, false, false);
    return {mode == wr::PropulsionMode::Sail && std::isfinite(speed) && speed > 0,
            wr::PropulsionMode::Sail, wr::ProfileRole::SailOnly, "default-polar",
            0, speed, 0};
  }
  std::vector<wr::PerformanceCandidate> candidates(
      double wind, double angle, const wr::WaveSample& waves, wr::PropulsionMode,
      wr::Duration) const override {
    auto value = evaluate(wr::PropulsionMode::Sail, wr::ProfileRole::SailOnly,
                          "default-polar", wind, angle, waves);
    return value.valid ? std::vector<wr::PerformanceCandidate>{value}
                       : std::vector<wr::PerformanceCandidate>{};
  }
};

struct TurningWind final : wr::WeatherProvider {
  wr::UniformWeatherProvider base{[] {
    wr::UniformWeatherProvider::Configuration c;
    c.windTowardKnots = wr::Vector2{0, -15};
    return c;
  }()};
  wr::TimePoint epoch;
  double initialFrom;
  TurningWind(wr::TimePoint t, double from) : epoch(t), initialFrom(from) {}
  wr::ParameterCoverage windCoverage() const override {
    return base.windCoverage();
  }
  wr::ParameterCoverage currentCoverage() const override { return {}; }
  wr::ParameterCoverage waveCoverage() const override { return {}; }
  wr::WindSample wind(wr::GeoPoint p, wr::TimePoint t) const override {
    const double hours = (t - epoch).count() / 3600.;
    auto value = base.wind(p, t);
    value.velocity = wr::speedDirectionToVector(
        15 + 2 * std::sin(hours / 8),
        initialFrom + 35 * std::sin(hours / 12 + p.longitude * .2) + 180);
    return value;
  }
  wr::CurrentSample current(wr::GeoPoint, wr::TimePoint) const override {
    return {};
  }
  wr::WaveSample waves(wr::GeoPoint, wr::TimePoint) const override { return {}; }
  std::string identity() const override { return "turning-wind-regression"; }
};

TEST(OriginalEngine, DefaultPolarChangingWindReachesActualDownwindDestination) {
  for (double from : {30., 45., 60.}) {
    SCOPED_TRACE(from);
    auto r = request();
    r.start = {30, -130};
    r.destination = {28, -134};
    r.options.maximumSearchAngleDegrees = 120;
    r.limits.maximumRouteDuration = std::chrono::hours(96);
    r.vessel.tackPenalty = r.vessel.gybePenalty = wr::Duration{};
    auto e = environment();
    e.performance = std::make_shared<DefaultPolarBoat>();
    e.grib = std::make_shared<TurningWind>(r.departure, from);
    const auto result = original_routing::Engine{}.route(r, e);
    ASSERT_EQ(result.status, wr::RoutingStatus::Complete) << result.message;
    ASSERT_FALSE(result.legs.empty());
    EXPECT_TRUE(result.validation.passed);
    EXPECT_LT(wr::distanceNm(result.legs.back().end, r.destination), .003);
    EXPECT_GT(result.metrics.gybeCount, 0U);
    EXPECT_LT(result.metrics.elapsed.count(), 96 * 3600);
    // Independently screen the delivered chords at minute intervals: success
    // must not come from allowing a direct chord outside the polar envelope.
    for (const auto& leg : result.legs) {
      const auto duration = (leg.endTime - leg.startTime).count();
      ASSERT_GT(duration, 0);
      const double bearing = wr::initialBearingDegrees(leg.start, leg.end);
      const double distance = wr::distanceNm(leg.start, leg.end);
      for (std::int64_t second = 0; second < duration; second += 60) {
        const auto p = wr::destinationPoint(
            leg.start, bearing, distance * double(second) / duration);
        const auto wind = e.grib->wind(p, leg.startTime + wr::Duration(second));
        const double angle = wr::trueWindAngleDegrees(wind.velocity, bearing);
        EXPECT_GE(angle, 49.8);
        EXPECT_LE(angle, 150.2);
      }
    }
  }
}
TEST(QuickOffshore, OnlyStrictlyEarlierValidatedArrivalCanReplaceBaseline) {
  auto input = request();
  auto baseline = original_routing::Engine{}.route(input, environment());
  ASSERT_TRUE(baseline.validation.passed);
  ASSERT_FALSE(baseline.legs.empty());
  auto other = baseline;
  const auto accepts = [&] {
    return original_routing::improvesArrival(input, baseline, other);
  };
  EXPECT_FALSE(accepts());
  other.legs.back().endTime += wr::Duration(1);
  other.metrics.elapsed += wr::Duration(1);
  EXPECT_FALSE(accepts());
  other.legs.back().endTime -= wr::Duration(2);
  other.metrics.elapsed -= wr::Duration(2);
  ASSERT_TRUE(accepts());
  const auto earlier = other;
  other.validation.passed = false;
  EXPECT_FALSE(accepts());
  other = earlier;
  other.status = wr::RoutingStatus::SearchIncomplete;
  EXPECT_FALSE(accepts());
  other = earlier;
  other.legs.front().startTime += wr::Duration(1);
  EXPECT_FALSE(accepts());
  other = earlier;
  other.legs.back().end.latitude += .01;
  EXPECT_FALSE(accepts());
  other = earlier;
  other.metrics.elapsed -= wr::Duration(10);
  EXPECT_FALSE(accepts());
  other = earlier;
  other.legs.clear();
  EXPECT_FALSE(accepts());
  other = earlier;
  input.cancellation.cancel();
  EXPECT_FALSE(accepts());
}

TEST(QuickOffshore, ShortRoutesMissingForecastAndCancellationAreSkipped) {
  auto r = request();
  const auto end = r.departure + std::chrono::hours(48);
  auto e = environment();
  auto call = [&] {
    return original_routing::offshoreCandidate(r, e, {}, end);
  };
  EXPECT_FALSE(call());
  r.destination = {-20, -170};
  EXPECT_FALSE(original_routing::offshoreCandidate(r, e, {}, r.departure));
  e.grib.reset();
  EXPECT_FALSE(call());
  e = environment();
  r.cancellation.cancel();
  EXPECT_FALSE(call());
}

TEST(QuickOffshore,
     ForecastAcrossDatelineValidatesAndPreservesTheFasterResult) {
  auto r = request();
  r.destination = {-20, -170};
  auto e = environment();
  auto end = r.departure + std::chrono::hours(72);
  auto baseline = original_routing::Engine{}.route(r, e);
  ASSERT_TRUE(baseline.validation.passed);
  auto trial = original_routing::offshoreCandidate(
      r, e, {}, end, [](wr::GeoPoint p, wr::TimePoint) {
        EXPECT_GE(p.longitude, -180.);
        EXPECT_LE(p.longitude, 180.);
        return wr::Vector2{0, -15};
      });
  ASSERT_TRUE(trial);
  ASSERT_TRUE(trial->validation.passed) << trial->message;
  EXPECT_TRUE(
      wr::RouteValidator{}.validate(r, e, *e.performance, trial->legs).passed);
  EXPECT_EQ(original_routing::improvesArrival(r, baseline, *trial),
            trial->metrics.elapsed < baseline.metrics.elapsed);
  EXPECT_TRUE(
      original_routing::improvesArrival(r, wr::RoutingResult{}, *trial));
}

TEST(QuickOffshore, CancellationDuringGridDoesNotCancelParent) {
  auto r = request();
  r.destination = {-20, -170};
  const auto stop = std::make_shared<std::atomic_bool>(false);
  auto child = r;
  child.cancellation = r.cancellation.bounded(
      std::chrono::steady_clock::time_point::max(), stop);
  unsigned calls = 0;
  auto trial = original_routing::offshoreCandidate(
      child, environment(), {}, r.departure + std::chrono::hours(72),
      [&](wr::GeoPoint, wr::TimePoint) {
        ++calls;
        stop->store(true);
        return wr::Vector2{0, -15};
      });
  EXPECT_GT(calls, 0u);
  EXPECT_LT(calls, 500u);
  EXPECT_FALSE(trial);
  EXPECT_FALSE(r.cancellation.cancelled());
}
}  // namespace
