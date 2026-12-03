#include <gtest/gtest.h>
#include "supercpn/weather_routing/Preview.h"

#include <array>
#include <chrono>
#include <cmath>
#include <future>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "engine/native/ComfortAlternatives.h"
#include "engine/native/CoordinateNormalization.h"
#include "engine/native/StandardCoastalCoverage.h"
#include "engine/native/WeatherCoverage.h"
#include "original_routing/Engine.h"
#include "quick2_routing/Engine.h"
#include "supercpn/weather_routing/Engine.h"
#include "supercpn/weather_routing/CoastalEndpointPolicy.h"
#include "supercpn/weather_routing/QuickEngine.h"
#include "supercpn/weather_routing/AlternativeEngine.h"

namespace {
using namespace supercpn::weather_routing;

TEST(ModernNativeAdapterCoordinates,
     NormalizesLegacyWesternPacificLongitudesForEngineInput) {
  // RouteMapConfiguration stores these ordinary western longitudes in its
  // legacy positive-longitude form when both endpoints are west of 90 W.
  const GeoPoint palmerston =
      weather_routing::native::NativeEnginePoint(-18.05, 196.85);
  const GeoPoint niue =
      weather_routing::native::NativeEnginePoint(-19.05, 190.08);

  EXPECT_DOUBLE_EQ(palmerston.latitude, -18.05);
  EXPECT_NEAR(palmerston.longitude, -163.15, 1e-12);
  EXPECT_DOUBLE_EQ(niue.latitude, -19.05);
  EXPECT_NEAR(niue.longitude, -169.92, 1e-12);
  EXPECT_GE(palmerston.longitude, -180.0);
  EXPECT_LE(palmerston.longitude, 180.0);
  EXPECT_GE(niue.longitude, -180.0);
  EXPECT_LE(niue.longitude, 180.0);
}

TEST(ModernNativeAdapterCoordinates, PreservesCanonicalLongitudes) {
  const GeoPoint point =
      weather_routing::native::NativeEnginePoint(53.341, -4.620887);

  EXPECT_DOUBLE_EQ(point.latitude, 53.341);
  EXPECT_NEAR(point.longitude, -4.620887, 1e-12);
}

TimePoint TestTime() { return TimePoint{Duration{1784419200}}; }

PerformanceProfile TestSailingProfile(double speed = 6.0) {
  PerformanceProfile profile;
  profile.role = ProfileRole::SailOnly;
  profile.identity = "native-engine-test";
  profile.rows = {{5.0,
                   {{0.0, 0.0},
                    {35.0, speed * 0.55},
                    {45.0, speed * 0.75},
                    {90.0, speed},
                    {135.0, speed},
                    {180.0, speed * 0.85}}},
                  {15.0,
                   {{0.0, 0.0},
                    {35.0, speed * 0.65},
                    {45.0, speed * 0.9},
                    {90.0, speed * 1.15},
                    {135.0, speed * 1.1},
                    {180.0, speed * 0.95}}}};
  return profile;
}

RoutingRequest TestRequest() {
  RoutingRequest request;
  request.start = {53.341, -4.620887};
  request.destination = {53.311102, -6.122185};
  request.departure = TestTime();
  request.vessel.profiles = {TestSailingProfile()};
  request.vessel.tackPenalty = std::chrono::minutes{5};
  request.vessel.gybePenalty = std::chrono::minutes{5};
  request.environment.missingCurrent = MissingCurrentPolicy::AllowAssumedZero;
  request.environment.zeroCurrentAcknowledged = true;
  request.environment.missingWaves = MissingWavePolicy::AllowWithWarning;
  request.constraints.maximumTrueWindKnots = 50.0;
  request.options.timeStep = std::chrono::minutes{30};
  request.options.minimumTimeStep = std::chrono::minutes{10};
  request.options.headingStepDegrees = 15.0;
  request.options.refinedHeadingStepDegrees = 5.0;
  request.options.maximumSearchAngleDegrees = 180.0;
  request.options.destinationToleranceNm = 0.75;
  request.options.spatialCellNm = 2.0;
  request.options.labelsPerCell = 6;
  request.limits.maximumRouteDuration = std::chrono::hours{72};
  request.limits.maximumGeneratedStates = 500000;
  request.limits.maximumRetainedStates = 100000;
  request.limits.maximumGraphLabels = 100000;
  return request;
}

std::shared_ptr<UniformWeatherProvider> TestWeather() {
  UniformWeatherProvider::Configuration configuration;
  configuration.identity = "irish-sea-uniform";
  configuration.source = EnvironmentalSource::SyntheticTestField;
  configuration.windTowardKnots = speedDirectionToVector(14.0, 140.0);
  configuration.currentTowardKnots = Vector2{};
  WaveSample wave;
  wave.available = true;
  wave.significantHeightMetres = 0.8;
  wave.directionFromDegrees = 300.0;
  wave.periodSeconds = 7.0;
  configuration.wave = wave;
  configuration.begins = TestTime();
  configuration.ends = TestTime() + std::chrono::hours{96};
  return std::make_shared<UniformWeatherProvider>(configuration);
}

RoutingEnvironment TestEnvironment(
    std::shared_ptr<const LandAndBoundaryProvider> boundaries =
        std::make_shared<OpenWaterProvider>()) {
  RoutingEnvironment environment;
  environment.grib = TestWeather();
  environment.landAndBoundaries = std::move(boundaries);
  return environment;
}

class BlockingMeridianProvider final : public LandAndBoundaryProvider {
public:
  bool pointForbidden(GeoPoint) const override { return false; }
  bool segmentForbidden(GeoPoint start, GeoPoint end, double) const override {
    return (start.longitude > -5.5 && end.longitude <= -5.5) ||
           (start.longitude <= -5.5 && end.longitude > -5.5);
  }
  double distanceToForbiddenNm(GeoPoint point) const override {
    return std::abs(point.longitude + 5.5) * 60.0;
  }
  std::string identity() const override { return "blocking-meridian"; }
};

class EndpointDepthProvider final : public LandAndBoundaryProvider {
public:
  EndpointDepthProvider(GeoPoint shallowPoint, double shallowDepthMetres,
                        double otherDepthMetres = 20.0)
      : shallowPoint_(shallowPoint),
        shallowDepthMetres_(shallowDepthMetres),
        otherDepthMetres_(otherDepthMetres) {}

  bool pointForbidden(GeoPoint) const override { return false; }
  bool segmentForbidden(GeoPoint, GeoPoint, double) const override {
    return false;
  }
  double distanceToForbiddenNm(GeoPoint) const override {
    return std::numeric_limits<double>::infinity();
  }
  std::optional<double> depthMetres(GeoPoint point) const override {
    return distanceNm(point, shallowPoint_) < 1e-6 ? shallowDepthMetres_
                                                   : otherDepthMetres_;
  }
  std::string identity() const override { return "endpoint-depth"; }

private:
  GeoPoint shallowPoint_;
  double shallowDepthMetres_;
  double otherDepthMetres_;
};

class MeridianBarrierWithOpenEndsProvider final
    : public LandAndBoundaryProvider {
public:
  MeridianBarrierWithOpenEndsProvider(double longitude, double centreLatitude,
                                      double halfHeightDegrees)
      : longitude_(longitude),
        centreLatitude_(centreLatitude),
        halfHeightDegrees_(halfHeightDegrees) {}

  bool pointForbidden(GeoPoint) const override { return false; }
  bool segmentForbidden(GeoPoint start, GeoPoint end, double) const override {
    const double longitudeDelta = end.longitude - start.longitude;
    if (std::abs(longitudeDelta) < 1e-12) return false;
    const double fraction = (longitude_ - start.longitude) / longitudeDelta;
    if (fraction < 0.0 || fraction > 1.0) return false;
    const double crossingLatitude =
        start.latitude + fraction * (end.latitude - start.latitude);
    return std::abs(crossingLatitude - centreLatitude_) <= halfHeightDegrees_;
  }
  double distanceToForbiddenNm(GeoPoint point) const override {
    return std::abs(point.longitude - longitude_) * 60.0;
  }
  std::string identity() const override {
    return "meridian-barrier-with-open-ends";
  }

private:
  double longitude_;
  double centreLatitude_;
  double halfHeightDegrees_;
};

class ShortStepCoastalGateProvider final : public LandAndBoundaryProvider {
public:
  bool pointForbidden(GeoPoint) const override { return false; }
  bool segmentForbidden(GeoPoint start, GeoPoint end, double) const override {
    // Inside the coastal gate, offshore-scale chords cannot establish which
    // side of the obstacle remains in water. A ten-minute motion can progress
    // around either open end of the meridian barrier.
    if (start.longitude < 0.06 && distanceNm(start, end) > 1.5) return true;
    const double longitudeDelta = end.longitude - start.longitude;
    if (std::abs(longitudeDelta) < 1e-12) return false;
    const double fraction = (0.04 - start.longitude) / longitudeDelta;
    if (fraction < 0.0 || fraction > 1.0) return false;
    const double crossingLatitude =
        start.latitude + fraction * (end.latitude - start.latitude);
    return std::abs(crossingLatitude) <= 0.025;
  }
  double distanceToForbiddenNm(GeoPoint point) const override {
    return std::abs(point.longitude - 0.04) * 60.0;
  }
  std::string identity() const override { return "short-step-coastal-gate"; }
};

RoutingRequest GraphDetourRequest(double maximumCorridorWidthNm) {
  auto request = TestRequest();
  request.start = {0.0, 0.0};
  request.destination = {0.0, 0.2};
  request.options.graphHeadingStepDegrees = 10.0;
  request.options.maximumSearchAngleDegrees = 180.0;
  request.options.spatialCellNm = 0.5;
  request.options.forceForwardFailureForTesting = true;
  request.options.forceReverseFailureForTesting = true;
  request.options.graphCorridorWidthNm = 1.0;
  request.options.maximumGraphCorridorWidthNm = maximumCorridorWidthNm;
  // The synthetic field has no favourable current, so this is an admissible
  // A* bound and keeps the recovery-specific regression tests compact.
  request.options.heuristicMaximumSpeedKnots = 20.0;
  request.limits.maximumRouteDuration = std::chrono::hours{6};
  request.limits.maximumGeneratedStates = 100000;
  request.limits.maximumRetainedStates = 30000;
  request.limits.maximumGraphLabels = 50000;
  return request;
}

class ConstantSpeedPerformance final : public VesselPerformanceModel {
public:
  bool valid(std::string*) const override { return true; }
  std::vector<PerformanceCandidate> candidates(double, double,
                                               const WaveSample&,
                                               PropulsionMode,
                                               Duration) const override {
    return {{true, PropulsionMode::Sail, ProfileRole::SailOnly, "constant", 0,
             8.0, 0.0}};
  }
  PerformanceCandidate evaluate(PropulsionMode, ProfileRole, const std::string&,
                                double, double,
                                const WaveSample&) const override {
    return {true, PropulsionMode::Sail, ProfileRole::SailOnly, "constant", 0,
            8.0, 0.0};
  }
  std::vector<PerformanceCandidate> candidatesAt(
      GeoPoint, TimePoint, double, double, const WaveSample& wave,
      PropulsionMode mode, Duration duration) const override {
    return candidates(0.0, 0.0, wave, mode, duration);
  }
  PerformanceCandidate evaluateAt(
      GeoPoint, TimePoint, PropulsionMode mode, ProfileRole role,
      const std::string& identity, double, double,
      const WaveSample& wave) const override {
    return evaluate(mode, role, identity, 0.0, 0.0, wave);
  }
};

class PulsedCurrentWeather final : public WeatherProvider {
public:
  ParameterCoverage windCoverage() const override {
    return {true, TestTime(), TestTime() + std::chrono::hours{4},
            {-180.0, -90.0, 180.0, 90.0}, identity()};
  }
  ParameterCoverage currentCoverage() const override {
    return windCoverage();
  }
  ParameterCoverage waveCoverage() const override {
    return windCoverage();
  }
  WindSample wind(GeoPoint, TimePoint time) const override {
    return {true, speedDirectionToVector(14.0, 0.0),
            {EnvironmentalSource::SyntheticTestField, identity(), identity(),
             {}, time, {}, {}}};
  }
  CurrentSample current(GeoPoint, TimePoint time) const override {
    const auto seconds =
        std::chrono::duration_cast<Duration>(time - TestTime()).count();
    const auto cycleSecond = ((seconds % 300) + 300) % 300;
    // Five knots for the first minute of every five-minute period. A
    // one-minute midpoint replay integrates one knot of mean current, while a
    // five-minute midpoint replay misses every pulse.
    return {true, {cycleSecond < 60 ? 5.0 : 0.0, 0.0},
            {EnvironmentalSource::SyntheticTestField, identity(), identity(),
             {}, time, {}, {}}};
  }
  WaveSample waves(GeoPoint, TimePoint time) const override {
    return {true, 0.5, 0.0, 6.0,
            {EnvironmentalSource::SyntheticTestField, identity(), identity(),
             {}, time, {}, {}}};
  }
  std::string identity() const override { return "pulsed-current"; }
};

RoutingEnvironment GraphDetourEnvironment(
    std::shared_ptr<const LandAndBoundaryProvider> boundaries =
        std::make_shared<OpenWaterProvider>()) {
  auto environment = TestEnvironment(std::move(boundaries));
  environment.performance = std::make_shared<ConstantSpeedPerformance>();
  return environment;
}

class RecordingTimedBoundaryProvider final : public LandAndBoundaryProvider {
public:
  bool pointForbidden(GeoPoint) const override { return false; }
  bool segmentForbidden(GeoPoint, GeoPoint, double) const override {
    ++untimedCalls;
    return false;
  }
  bool segmentFromKnownSafeForbiddenAt(GeoPoint, GeoPoint, TimePoint time,
                                       double) const override {
    observedTimes.push_back(time);
    return false;
  }
  double distanceToForbiddenNm(GeoPoint) const override {
    return std::numeric_limits<double>::infinity();
  }
  std::string identity() const override { return "recording-timed-boundary"; }

  mutable std::vector<TimePoint> observedTimes;
  mutable unsigned untimedCalls{};
};

class SplitSearchValidationProvider final : public LandAndBoundaryProvider {
public:
  bool pointForbidden(GeoPoint) const override { return false; }
  bool segmentForbidden(GeoPoint, GeoPoint, double) const override {
    ++searchCalls;
    return false;
  }
  bool segmentFromKnownSafeForbiddenAt(GeoPoint, GeoPoint, TimePoint,
                                       double) const override {
    ++searchCalls;
    return false;
  }
  bool validationSegmentFromKnownSafeForbiddenAt(GeoPoint, GeoPoint, TimePoint,
                                                 double) const override {
    ++validationCalls;
    validationObservedPreparedRoute = prepareCalls > 0;
    return true;
  }
  void prepareValidationRoute(std::span<const RouteLeg> legs,
                              double safetyMarginNm) const override {
    ++prepareCalls;
    preparedLegs = legs.size();
    preparedSafetyMarginNm = safetyMarginNm;
  }
  bool validationFailureRequiresSearchEscalation() const override {
    return true;
  }
  double distanceToForbiddenNm(GeoPoint) const override {
    return std::numeric_limits<double>::infinity();
  }
  std::string identity() const override {
    return "open-search-blocked-validation";
  }

  mutable unsigned searchCalls{};
  mutable unsigned prepareCalls{};
  mutable unsigned validationCalls{};
  mutable std::size_t preparedLegs{};
  mutable double preparedSafetyMarginNm{};
  mutable bool validationObservedPreparedRoute{};
};

class DestinationValidationBlockProvider final
    : public LandAndBoundaryProvider {
public:
  explicit DestinationValidationBlockProvider(GeoPoint destination)
      : destination_(destination) {}

  bool pointForbidden(GeoPoint) const override { return false; }
  bool segmentForbidden(GeoPoint, GeoPoint, double) const override {
    return false;
  }
  bool validationSegmentFromKnownSafeForbiddenAt(GeoPoint, GeoPoint end,
                                                 TimePoint,
                                                 double) const override {
    return distanceNm(end, destination_) < 0.8;
  }
  double distanceToForbiddenNm(GeoPoint) const override {
    return std::numeric_limits<double>::infinity();
  }
  std::string identity() const override {
    return "destination-validation-block";
  }

private:
  GeoPoint destination_;
};

class CoastalDepartureEgressProvider final : public LandAndBoundaryProvider {
public:
  explicit CoastalDepartureEgressProvider(GeoPoint departure)
      : departure_(departure) {}

  bool pointForbidden(GeoPoint) const override { return false; }
  bool segmentForbidden(GeoPoint, GeoPoint, double) const override {
    return false;
  }
  bool validationSegmentFromKnownSafeForbiddenAt(
      GeoPoint start, GeoPoint, TimePoint,
      double safetyMarginNm) const override {
    // A full-margin chord beginning inside the configured coastal buffer is
    // rejected. The zero-margin egress replay remains clear of actual land.
    return safetyMarginNm > 0.0 && distanceNm(start, departure_) <= 0.002;
  }
  double distanceToForbiddenNm(GeoPoint point) const override {
    return distanceNm(point, departure_) <= 0.002 ? 0.1 : 10.0;
  }
  std::string identity() const override { return "coastal-departure-egress"; }

private:
  GeoPoint departure_;
};

class CurvedCoastalDepartureProvider final : public LandAndBoundaryProvider {
public:
  explicit CurvedCoastalDepartureProvider(GeoPoint departure)
      : departure_(departure) {}

  bool pointForbidden(GeoPoint) const override { return false; }
  bool segmentForbidden(GeoPoint start, GeoPoint end,
                        double safetyMarginNm) const override {
    return segmentFromKnownSafeForbiddenAt(start, end, TestTime(),
                                           safetyMarginNm);
  }
  bool segmentFromKnownSafeForbiddenAt(GeoPoint start, GeoPoint end, TimePoint,
                                       double safetyMarginNm) const override {
    if (safetyMarginNm <= 0.0) return false;
    const GeoPoint midpoint{(start.latitude + end.latitude) / 2.0,
                            (start.longitude + end.longitude) / 2.0};
    const double westNm =
        (departure_.longitude - midpoint.longitude) * 60.0 *
        std::cos(departure_.latitude * 3.14159265358979323846 / 180.0);
    const double northNm =
        (midpoint.latitude - departure_.latitude) * 60.0;
    // The configured stand-off forms a short tongue immediately west of the
    // departure. A safe route must first turn north or south before resuming
    // the direct westerly course. Zero-margin checks remain open water.
    return westNm >= 0.25 && westNm <= 1.5 && std::abs(northNm) <= 0.2;
  }
  bool validationSegmentFromKnownSafeForbiddenAt(
      GeoPoint start, GeoPoint end, TimePoint time,
      double safetyMarginNm) const override {
    return segmentFromKnownSafeForbiddenAt(start, end, time, safetyMarginNm);
  }
  double distanceToForbiddenNm(GeoPoint point) const override {
    const double westNm =
        (departure_.longitude - point.longitude) * 60.0 *
        std::cos(departure_.latitude * 3.14159265358979323846 / 180.0);
    const double northNm = (point.latitude - departure_.latitude) * 60.0;
    if (westNm >= 0.0 && westNm <= 1.5 && std::abs(northNm) <= 0.2)
      return std::max(0.01, 0.1 - westNm * 0.05);
    if (std::abs(northNm) <= 0.3)
      return std::min(10.0, 0.1 + std::abs(northNm) * 1.5);
    return 10.0;
  }
  std::string identity() const override {
    return "curved-coastal-departure";
  }

private:
  GeoPoint departure_;
};

class CoastalDestinationIngressProvider final : public LandAndBoundaryProvider {
public:
  CoastalDestinationIngressProvider(GeoPoint destination,
                                    bool actualLandCrossing = false)
      : destination_(destination), actualLandCrossing_(actualLandCrossing) {}

  bool pointForbidden(GeoPoint) const override { return false; }
  bool segmentForbidden(GeoPoint start, GeoPoint end,
                        double safetyMarginNm) const override {
    return segmentFromKnownSafeForbiddenAt(start, end, TestTime(),
                                           safetyMarginNm);
  }
  bool segmentFromKnownSafeForbiddenAt(GeoPoint, GeoPoint end, TimePoint,
                                       double safetyMarginNm) const override {
    if (actualLandCrossing_ && distanceNm(end, destination_) < 0.2) return true;
    return safetyMarginNm > 0.0 && distanceNm(end, destination_) < 0.5;
  }
  bool validationSegmentFromKnownSafeForbiddenAt(
      GeoPoint start, GeoPoint end, TimePoint time,
      double safetyMarginNm) const override {
    return segmentFromKnownSafeForbiddenAt(start, end, time, safetyMarginNm);
  }
  double distanceToForbiddenNm(GeoPoint point) const override {
    return distanceNm(point, destination_) <= 0.002 ? 0.1 : 10.0;
  }
  std::string identity() const override {
    return "coastal-destination-ingress";
  }

private:
  GeoPoint destination_;
  bool actualLandCrossing_{};
};

class TimeGatePerformance final : public VesselPerformanceModel {
public:
  explicit TimeGatePerformance(TimePoint opens) : opens_(opens) {}

  bool valid(std::string*) const override { return true; }
  std::vector<PerformanceCandidate> candidates(double, double,
                                               const WaveSample&,
                                               PropulsionMode,
                                               Duration) const override {
    return {};
  }
  PerformanceCandidate evaluate(PropulsionMode, ProfileRole, const std::string&,
                                double, double,
                                const WaveSample&) const override {
    return {};
  }
  std::vector<PerformanceCandidate> candidatesAt(GeoPoint, TimePoint time,
                                                 double, double,
                                                 const WaveSample&,
                                                 PropulsionMode,
                                                 Duration) const override {
    if (time < opens_) return {};
    return {{true, PropulsionMode::Sail, ProfileRole::SailOnly, "time-gate", 0,
             6.0, 0.0}};
  }
  PerformanceCandidate evaluateAt(GeoPoint, TimePoint time, PropulsionMode,
                                  ProfileRole, const std::string&, double,
                                  double, const WaveSample&) const override {
    if (time < opens_) return {};
    return {
        true, PropulsionMode::Sail, ProfileRole::SailOnly, "time-gate", 0, 6.0,
        0.0};
  }

private:
  TimePoint opens_;
};

class ReplayEndpointGapProvider final : public LandAndBoundaryProvider {
public:
  explicit ReplayEndpointGapProvider(GeoPoint destination)
      : destination_(destination) {}

  bool pointForbidden(GeoPoint) const override { return false; }
  bool segmentForbidden(GeoPoint, GeoPoint, double) const override {
    return false;
  }
  bool validationSegmentFromKnownSafeForbiddenAt(GeoPoint start, GeoPoint end,
                                                 TimePoint,
                                                 double) const override {
    return distanceNm(end, destination_) <= 0.002 &&
           distanceNm(start, end) < 0.2;
  }
  double distanceToForbiddenNm(GeoPoint) const override {
    return std::numeric_limits<double>::infinity();
  }
  std::string identity() const override { return "replay-endpoint-gap"; }

private:
  GeoPoint destination_;
};

bool Successful(RoutingStatus status) {
  return status == RoutingStatus::Complete ||
         status == RoutingStatus::CompleteUsingReverseRecovery ||
         status == RoutingStatus::CompleteUsingFrontierRecovery ||
         status == RoutingStatus::CompleteUsingGraphFallback;
}

template <typename Clock, typename Duration>
auto ChronoTicks(const std::chrono::time_point<Clock, Duration>& value) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             value.time_since_epoch())
      .count();
}

template <typename Rep, typename Period>
auto ChronoTicks(const std::chrono::duration<Rep, Period>& value) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(value).count();
}

void ExpectExactlyEquivalent(const RoutingResult& expected,
                             const RoutingResult& actual) {
  EXPECT_EQ(expected.status, actual.status);
  EXPECT_EQ(expected.solverPath, actual.solverPath);
  EXPECT_EQ(expected.message, actual.message);
  EXPECT_EQ(ChronoTicks(expected.metrics.elapsed),
            ChronoTicks(actual.metrics.elapsed));
  EXPECT_DOUBLE_EQ(expected.metrics.distanceNm, actual.metrics.distanceNm);
  EXPECT_EQ(ChronoTicks(expected.metrics.sailingTime),
            ChronoTicks(actual.metrics.sailingTime));
  EXPECT_EQ(ChronoTicks(expected.metrics.motorSailingTime),
            ChronoTicks(actual.metrics.motorSailingTime));
  EXPECT_EQ(ChronoTicks(expected.metrics.motorOnlyTime),
            ChronoTicks(actual.metrics.motorOnlyTime));
  EXPECT_EQ(ChronoTicks(expected.metrics.waitingTime),
            ChronoTicks(actual.metrics.waitingTime));
  EXPECT_EQ(expected.diagnostics.generatedStates,
            actual.diagnostics.generatedStates);
  EXPECT_EQ(expected.diagnostics.retainedStates,
            actual.diagnostics.retainedStates);
  EXPECT_EQ(expected.diagnostics.graphLabels, actual.diagnostics.graphLabels);
  EXPECT_EQ(expected.diagnostics.waitStates, actual.diagnostics.waitStates);
  EXPECT_EQ(expected.validation.passed, actual.validation.passed);
  EXPECT_EQ(expected.validation.failureReason,
            actual.validation.failureReason);
  ASSERT_EQ(expected.legs.size(), actual.legs.size());
  for (std::size_t index = 0; index < expected.legs.size(); ++index) {
    EXPECT_EQ(expected.legs[index].start, actual.legs[index].start);
    EXPECT_EQ(expected.legs[index].end, actual.legs[index].end);
    EXPECT_EQ(ChronoTicks(expected.legs[index].startTime),
              ChronoTicks(actual.legs[index].startTime));
    EXPECT_EQ(ChronoTicks(expected.legs[index].endTime),
              ChronoTicks(actual.legs[index].endTime));
    EXPECT_DOUBLE_EQ(expected.legs[index].headingDegrees,
                     actual.legs[index].headingDegrees);
    EXPECT_DOUBLE_EQ(expected.legs[index].courseThroughWaterDegrees,
                     actual.legs[index].courseThroughWaterDegrees);
    EXPECT_DOUBLE_EQ(expected.legs[index].courseOverGroundDegrees,
                     actual.legs[index].courseOverGroundDegrees);
    EXPECT_DOUBLE_EQ(expected.legs[index].speedThroughWaterKnots,
                     actual.legs[index].speedThroughWaterKnots);
    EXPECT_DOUBLE_EQ(expected.legs[index].speedOverGroundKnots,
                     actual.legs[index].speedOverGroundKnots);
    EXPECT_EQ(expected.legs[index].propulsionMode,
              actual.legs[index].propulsionMode);
    EXPECT_EQ(expected.legs[index].profileIdentity,
              actual.legs[index].profileIdentity);
  }
}

TEST(ModernNativeEngine, RoutesIrishSeaDeterministically) {
  RoutingEngine engine;
  const auto first = engine.route(TestRequest(), TestEnvironment());
  const auto second = engine.route(TestRequest(), TestEnvironment());
  ASSERT_TRUE(Successful(first.status)) << first.message;
  ASSERT_TRUE(first.validation.passed) << first.validation.failureReason;
  EXPECT_EQ(first.diagnostics.landGuidedRecoveryLayers, 0U);
  EXPECT_EQ(first.diagnostics.landGuidedGeneratedStates, 0U);
  EXPECT_EQ(first.validation.acceptedPrefixLegs, first.legs.size());
  EXPECT_EQ(ChronoTicks(first.metrics.elapsed),
            ChronoTicks(second.metrics.elapsed));
  EXPECT_DOUBLE_EQ(first.metrics.distanceNm, second.metrics.distanceNm);
  ASSERT_EQ(first.legs.size(), second.legs.size());
  for (std::size_t index = 0; index < first.legs.size(); ++index) {
    EXPECT_EQ(first.legs[index].start, second.legs[index].start);
    EXPECT_EQ(first.legs[index].end, second.legs[index].end);
    EXPECT_EQ(ChronoTicks(first.legs[index].startTime),
              ChronoTicks(second.legs[index].startTime));
    EXPECT_EQ(ChronoTicks(first.legs[index].endTime),
              ChronoTicks(second.legs[index].endTime));
    EXPECT_DOUBLE_EQ(first.legs[index].headingDegrees,
                     second.legs[index].headingDegrees);
    EXPECT_DOUBLE_EQ(first.legs[index].courseOverGroundDegrees,
                     second.legs[index].courseOverGroundDegrees);
  }
  ASSERT_FALSE(first.legs.empty());
  EXPECT_EQ(first.legs.back().end, TestRequest().destination);
}

TEST(ModernNativeEngine, ProfessionalMatchesLegacyOnShortPassage) {
  const auto request = TestRequest();
  const auto professional = RoutingEngine{}.route(request, TestEnvironment());
  const auto upgradedProfessional = ProfessionalEngine{}.route(request, TestEnvironment());

  ASSERT_TRUE(Successful(professional.status)) << professional.message;
  ASSERT_TRUE(Successful(upgradedProfessional.status)) << upgradedProfessional.message;
  EXPECT_TRUE(upgradedProfessional.validation.passed);
  EXPECT_EQ(upgradedProfessional.status, professional.status);
  EXPECT_EQ(upgradedProfessional.solverPath, professional.solverPath);
  EXPECT_EQ(upgradedProfessional.metrics.elapsed, professional.metrics.elapsed);
  EXPECT_EQ(upgradedProfessional.legs.size(), professional.legs.size());
  EXPECT_EQ(upgradedProfessional.diagnostics.generatedStates,
            professional.diagnostics.generatedStates);
}

TEST(ModernNativeEngine, ProfessionalKeepsQuickRouteWhenRecoveryIsBlocked) {
  auto request = TestRequest();
  request.destination = destinationPoint(request.start, 270.0, 8.0);
  request.limits.maximumRouteDuration = std::chrono::hours{12};
  request.options.routingEffortPercent = 400;
  request.options.forceForwardFailureForTesting = true;
  request.options.forceReverseFailureForTesting = true;
  request.options.useFrontierRecovery = false;
  request.options.useGraphFallback = false;
  auto environment = TestEnvironment();
  environment.performance =
      std::make_shared<PolarPerformanceModel>(request.vessel);
  const auto quick = original_routing::Engine{}.route(
      request, environment);
  ASSERT_TRUE(Successful(quick.status))
      << toString(quick.status) << ": " << quick.message;
  ASSERT_TRUE(quick.validation.passed);
  const auto result = ProfessionalEngine{}.route(
      request, environment, &quick);

  ASSERT_TRUE(Successful(result.status)) << result.message;
  EXPECT_TRUE(result.validation.passed);
  EXPECT_EQ(result.solverPath, quick.solverPath);
  EXPECT_EQ(result.metrics.elapsed, quick.metrics.elapsed);
  EXPECT_FALSE(result.legs.empty());
  EXPECT_TRUE(std::any_of(result.diagnostics.stageStopReasons.begin(),
                          result.diagnostics.stageStopReasons.end(),
                          [](const std::string& reason) {
                            return reason.find("Professional tier cap=100%") !=
                                   std::string::npos;
                          }));
}

TEST(ModernNativeEngine, ProfessionalUsesProfessionalWhenQuickFails) {
  auto request = TestRequest();
  request.options.routingEffortPercent = 400;
  request.limits.maximumGeneratedStates *= 4;
  request.limits.maximumRetainedStates *= 4;
  request.limits.maximumGraphLabels *= 4;
  RoutingResult quick;
  quick.status = RoutingStatus::ResourceLimitReached;
  const auto result = ProfessionalEngine{}.route(
      request, TestEnvironment(), &quick);

  ASSERT_TRUE(Successful(result.status)) << result.message;
  EXPECT_TRUE(result.validation.passed);
  EXPECT_EQ(result.diagnostics.effortTiersAttempted,
            std::vector<unsigned>({100U}));
}

TEST(ModernNativeEngine, ProfessionalRetainsReverseRecoveryWhenQuickFails) {
  auto request = TestRequest();
  request.options.forceForwardFailureForTesting = true;
  request.options.useReverseRecovery = true;
  request.options.useFrontierRecovery = false;
  request.options.useGraphFallback = false;
  request.options.retryStages = 6;
  request.limits.maximumForwardGeneratedStates = 500000;
  request.limits.maximumReverseCandidates = 512;
  request.limits.maximumReverseBridgeAttempts = 4096;
  RoutingResult failedQuick;
  failedQuick.status = RoutingStatus::NoFeasibleRoute;

  const auto professional = RoutingEngine{}.route(request, TestEnvironment());
  const auto upgradedProfessional = ProfessionalEngine{}.route(
      request, TestEnvironment(), &failedQuick);

  ASSERT_EQ(professional.solverPath, SolverPath::ReverseRecovery);
  ASSERT_EQ(upgradedProfessional.solverPath, professional.solverPath)
      << upgradedProfessional.message;
  EXPECT_TRUE(upgradedProfessional.validation.passed);
  EXPECT_EQ(upgradedProfessional.metrics.elapsed, professional.metrics.elapsed);
  EXPECT_EQ(upgradedProfessional.legs.size(), professional.legs.size());
}

TEST(ModernNativeEngine, ProfessionalRetainsGraphRecoveryWhenQuickFails) {
  auto request = GraphDetourRequest(5.0);
  auto boundaries = std::make_shared<MeridianBarrierWithOpenEndsProvider>(
      (request.start.longitude + request.destination.longitude) / 2.0,
      (request.start.latitude + request.destination.latitude) / 2.0, 0.03);
  RoutingResult failedQuick;
  failedQuick.status = RoutingStatus::NoFeasibleRoute;

  const auto professional = RoutingEngine{}.route(
      request, GraphDetourEnvironment(boundaries));
  const auto upgradedProfessional = ProfessionalEngine{}.route(
      request, GraphDetourEnvironment(boundaries), &failedQuick);

  ASSERT_EQ(professional.solverPath, SolverPath::GraphFallback);
  ASSERT_EQ(upgradedProfessional.solverPath, professional.solverPath)
      << upgradedProfessional.message;
  EXPECT_TRUE(upgradedProfessional.validation.passed);
  // Professional settles generated goal connections before stopping. It may
  // reopen deferred corridors to establish its remaining-cost bound, unlike
  // the generic engine's first-connection policy. Compare validity/arrival,
  // not an identical trace of the older stopping rule.
  EXPECT_LE(upgradedProfessional.metrics.elapsed, professional.metrics.elapsed);
  ASSERT_FALSE(upgradedProfessional.diagnostics.graphCorridorWidthsNm.empty());
  EXPECT_DOUBLE_EQ(upgradedProfessional.diagnostics.graphCorridorWidthsNm.front(),
                   request.options.graphCorridorWidthNm);
  EXPECT_LE(upgradedProfessional.diagnostics.graphCorridorWidthsNm.back(),
            request.options.maximumGraphCorridorWidthNm);
}

TEST(ModernNativeEngine, BoundedRecoveryStopsAfterFirstTier) {
  auto request = TestRequest();
  request.options.routingEffortPercent = 400;
  request.options.forceForwardFailureForTesting = true;
  request.options.forceReverseFailureForTesting = true;
  request.options.useFrontierRecovery = false;
  request.options.useGraphFallback = false;
  const auto result = RoutingEngine{}.routeThroughEffortTier(
      request, TestEnvironment(), 100);
  EXPECT_FALSE(Successful(result.status));
  EXPECT_EQ(result.diagnostics.effortTiersAttempted,
            std::vector<unsigned>({100U}));
}

TEST(ModernNativeEngine,
     LandRejectionGuidanceRecoversCollapsedLayerOnBothObstacleSides) {
  auto request = TestRequest();
  request.start = {0.0, 0.0};
  request.destination = {0.0, 0.20};
  request.vessel.propulsion.allowSailing = false;
  request.vessel.propulsion.allowMotor = true;
  request.vessel.propulsion.configuredMotorSpeedKnots = 6.0;
  request.options.timeStep = std::chrono::hours{1};
  request.options.minimumTimeStep = std::chrono::minutes{10};
  request.options.headingStepDegrees = 10.0;
  request.options.refinedHeadingStepDegrees = 5.0;
  request.options.spatialCellNm = 0.5;
  request.options.labelsPerCell = 8;
  request.options.retryStages = 1;
  request.options.useReverseRecovery = false;
  request.options.useFrontierRecovery = false;
  request.options.useGraphFallback = false;
  request.limits.maximumRouteDuration = std::chrono::hours{8};
  request.limits.maximumGeneratedStates = 100000;
  request.limits.maximumForwardGeneratedStates = 80000;
  request.limits.maximumRetainedStates = 30000;
  auto environment = TestEnvironment(
      std::make_shared<ShortStepCoastalGateProvider>());
  environment.performance = std::make_shared<ConstantSpeedPerformance>();

  const auto result = RoutingEngine{}.route(request, environment);

  ASSERT_TRUE(Successful(result.status))
      << result.message << " generated=" << result.diagnostics.generatedStates
      << " guided=" << result.diagnostics.landGuidedGeneratedStates;
  EXPECT_TRUE(result.validation.passed) << result.validation.failureReason;
  EXPECT_GT(result.diagnostics.landGuidedRecoveryLayers, 0U);
  EXPECT_GT(result.diagnostics.landGuidedPortStates, 0U);
  EXPECT_GT(result.diagnostics.landGuidedStarboardStates, 0U);
  EXPECT_LE(result.diagnostics.landGuidedRecoveryLayers, 8U);
  EXPECT_LE(result.diagnostics.landGuidedGeneratedStates, 50000U);
}

TEST(ModernNativeEngine,
     EightConcurrentCandidatesExactlyMatchTheirSerialReferences) {
  constexpr int kCandidateCount = 8;
  std::array<RoutingRequest, kCandidateCount> requests;
  for (int index = 0; index < kCandidateCount; ++index) {
    requests[index] = TestRequest();
    requests[index].destination =
        destinationPoint(requests[index].start, 260.0 + index, 18.0);
    requests[index].departure =
        TestTime() + std::chrono::minutes{index * 15};
    requests[index].options.retryStages = 1;
    requests[index].options.useReverseRecovery = false;
    requests[index].options.useGraphFallback = false;
    requests[index].limits.maximumRouteDuration = std::chrono::hours{12};
    requests[index].limits.maximumGeneratedStates = 100000;
    requests[index].limits.maximumRetainedStates = 30000;
  }

  std::array<RoutingResult, kCandidateCount> serial;
  for (int index = 0; index < kCandidateCount; ++index)
    serial[index] =
        RoutingEngine{}.route(requests[index], TestEnvironment());

  std::array<std::future<RoutingResult>, kCandidateCount> futures;
  for (int index = 0; index < kCandidateCount; ++index) {
    futures[index] = std::async(
        std::launch::async, [request = requests[index]] {
          return RoutingEngine{}.route(request, TestEnvironment());
        });
  }

  for (int index = 0; index < kCandidateCount; ++index) {
    const RoutingResult concurrent = futures[index].get();
    ASSERT_TRUE(Successful(serial[index].status)) << serial[index].message;
    ExpectExactlyEquivalent(serial[index], concurrent);
  }
}

TEST(ModernNativeEngine, IndependentlyValidatesIncompleteRecoveryPrefixes) {
  const RoutingRequest request = TestRequest();
  const RoutingEnvironment environment = TestEnvironment();
  const auto route = RoutingEngine{}.route(request, environment);
  ASSERT_TRUE(Successful(route.status)) << route.message;
  ASSERT_GT(route.legs.size(), 2U);
  const std::span<const RouteLeg> prefix(route.legs.data(),
                                         route.legs.size() / 2);
  PolarPerformanceModel performance(request.vessel);

  const auto completeValidation =
      RouteValidator{}.validate(request, environment, performance, prefix);
  const auto prefixValidation = RouteValidator{}.validatePrefix(
      request, environment, performance, prefix);

  EXPECT_FALSE(completeValidation.passed);
  EXPECT_TRUE(prefixValidation.passed) << prefixValidation.failureReason;
  EXPECT_EQ(prefixValidation.acceptedPrefixLegs, prefix.size());
}

TEST(ModernNativeEngine,
     DenseReplayAllowsBoundedExploratoryIntegrationDifference) {
  auto request = TestRequest();
  request.destination = destinationPoint(request.start, 270.0, 6.1);
  RouteLeg leg;
  leg.start = request.start;
  leg.end = request.destination;
  leg.startTime = request.departure;
  leg.endTime = request.departure + std::chrono::hours{1};
  leg.headingDegrees = 270.0;
  leg.courseThroughWaterDegrees = 270.0;
  leg.courseOverGroundDegrees = 270.0;
  leg.speedThroughWaterKnots = 6.0;
  leg.speedOverGroundKnots = 6.1;
  leg.propulsionMode = PropulsionMode::Sail;
  leg.profileRole = ProfileRole::SailOnly;
  leg.profileIdentity = "time-gate";
  TimeGatePerformance performance(request.departure);

  const auto validation =
      RouteValidator{}.validate(request, TestEnvironment(), performance,
                                std::span<const RouteLeg>(&leg, 1));

  EXPECT_TRUE(validation.passed) << validation.failureReason;
  EXPECT_EQ(validation.acceptedPrefixLegs, 1U);
}

TEST(ModernNativeEngine,
     DenseReplayNeverLeavesAnUncheckedEndpointReconciliationGap) {
  auto request = TestRequest();
  request.destination = destinationPoint(request.start, 270.0, 6.1);
  RouteLeg leg;
  leg.start = request.start;
  leg.end = request.destination;
  leg.startTime = request.departure;
  leg.endTime = request.departure + std::chrono::hours{1};
  leg.headingDegrees = 270.0;
  leg.courseThroughWaterDegrees = 270.0;
  leg.courseOverGroundDegrees = 270.0;
  leg.speedThroughWaterKnots = 6.0;
  leg.speedOverGroundKnots = 6.1;
  leg.propulsionMode = PropulsionMode::Sail;
  leg.profileRole = ProfileRole::SailOnly;
  leg.profileIdentity = "time-gate";
  TimeGatePerformance performance(request.departure);
  auto boundaries =
      std::make_shared<ReplayEndpointGapProvider>(request.destination);

  const auto validation = RouteValidator{}.validate(
      request, TestEnvironment(boundaries), performance,
      std::span<const RouteLeg>(&leg, 1));

  EXPECT_FALSE(validation.passed);
  EXPECT_NE(validation.failureReason.find("endpoint reconciliation"),
            std::string::npos);
}

TEST(ModernNativeEngine, ReplayAccountsForSailPlanChangePenalty) {
  auto request = TestRequest();
  request.vessel.sailPlanChangePenalty = std::chrono::minutes{5};
  request.destination = destinationPoint(
      destinationPoint(request.start, 270.0, 4.0), 270.0, 10.0 / 3.0);
  std::array<RouteLeg, 2> legs;
  legs[0].start = request.start;
  legs[0].end = destinationPoint(request.start, 270.0, 4.0);
  legs[0].startTime = request.departure;
  legs[0].endTime = request.departure + std::chrono::minutes{30};
  legs[0].courseThroughWaterDegrees = 270.0;
  legs[0].propulsionMode = PropulsionMode::Sail;
  legs[0].profileRole = ProfileRole::SailOnly;
  legs[0].profileIdentity = "constant";
  legs[0].sailPlan = 0;
  legs[1] = legs[0];
  legs[1].start = legs[0].end;
  legs[1].end = request.destination;
  legs[1].startTime = legs[0].endTime;
  legs[1].endTime = legs[1].startTime + std::chrono::minutes{30};
  legs[1].sailPlan = 1;

  const auto validation =
      RouteValidator{}.validate(request, TestEnvironment(),
                                ConstantSpeedPerformance{}, legs);

  EXPECT_TRUE(validation.passed) << validation.failureReason;
}

TEST(ModernNativeEngine, ReplayPreservesSearchIntegrationCadence) {
  auto request = TestRequest();
  request.start = {0.0, 0.0};
  request.destination = destinationPoint(request.start, 90.0, 9.0);
  request.departure = TestTime();
  RouteLeg leg;
  leg.start = request.start;
  leg.end = request.destination;
  leg.startTime = request.departure;
  leg.endTime = request.departure + std::chrono::hours{1};
  leg.courseThroughWaterDegrees = 90.0;
  leg.propulsionMode = PropulsionMode::Sail;
  leg.profileRole = ProfileRole::SailOnly;
  leg.profileIdentity = "constant";
  leg.sailPlan = 0;
  leg.integrationMaximumSlice = std::chrono::minutes{1};
  RoutingEnvironment environment;
  environment.grib = std::make_shared<PulsedCurrentWeather>();
  environment.landAndBoundaries = std::make_shared<OpenWaterProvider>();

  const auto validation = RouteValidator{}.validate(
      request, environment, ConstantSpeedPerformance{},
      std::span<const RouteLeg>(&leg, 1));

  EXPECT_TRUE(validation.passed) << validation.failureReason;
}

TEST(ModernNativeEngine, RejectsAChartBlockedPassage) {
  auto request = TestRequest();
  request.options.maximumSearchAngleDegrees = 80.0;
  request.options.useReverseRecovery = false;
  request.options.useGraphFallback = false;
  const auto result = RoutingEngine{}.route(
      request, TestEnvironment(std::make_shared<BlockingMeridianProvider>()));
  EXPECT_FALSE(Successful(result.status));
}

TEST(ModernNativeEngine, UsesAuthoritativeValidationProviderHook) {
  auto request = TestRequest();
  request.destination = destinationPoint(request.start, 270.0, 8.0);
  request.options.retryStages = 1;
  request.options.useReverseRecovery = false;
  request.options.useGraphFallback = false;
  request.limits.maximumRouteDuration = std::chrono::hours{12};
  auto boundaries = std::make_shared<SplitSearchValidationProvider>();

  const auto result =
      RoutingEngine{}.route(request, TestEnvironment(boundaries));

  EXPECT_FALSE(Successful(result.status));
  EXPECT_GT(boundaries->searchCalls, 0U);
  EXPECT_GT(boundaries->prepareCalls, 0U);
  EXPECT_GT(boundaries->preparedLegs, 0U);
  EXPECT_DOUBLE_EQ(boundaries->preparedSafetyMarginNm,
                   request.constraints.landSafetyMarginNm);
  EXPECT_TRUE(boundaries->validationObservedPreparedRoute);
  EXPECT_GT(boundaries->validationCalls, 0U);
  EXPECT_EQ(result.status, RoutingStatus::ValidationFailure);
  EXPECT_NE(result.message.find("detailed-constraint search escalation"),
            std::string::npos);
}

TEST(ModernNativeEngine, SafeRejectedPrefixSkipsWholeRouteRefinement) {
  auto request = TestRequest();
  request.options.useReverseRecovery = false;
  request.limits.maximumGeneratedStates = 500000;
  request.limits.maximumGraphLabels = 1000;
  auto boundaries =
      std::make_shared<DestinationValidationBlockProvider>(request.destination);

  const auto result =
      RoutingEngine{}.route(request, TestEnvironment(boundaries));

  EXPECT_FALSE(Successful(result.status));
  EXPECT_EQ(std::count(result.diagnostics.stagesAttempted.begin(),
                       result.diagnostics.stagesAttempted.end(),
                       SolverPath::AdaptiveIsochrone),
            1);
  EXPECT_TRUE(std::any_of(
      result.diagnostics.stageStopReasons.begin(),
      result.diagnostics.stageStopReasons.end(), [](const std::string& reason) {
        return reason.find("safe recovery prefix") != std::string::npos;
      }));
}

TEST(ModernNativeEngine, AuthoritativeReplayAllowsSafeCoastalDepartureEgress) {
  auto request = TestRequest();
  request.destination = destinationPoint(request.start, 270.0, 8.0);
  request.constraints.landSafetyMarginNm = 0.4;
  request.options.retryStages = 1;
  request.options.useReverseRecovery = false;
  request.options.useGraphFallback = false;
  request.limits.maximumRouteDuration = std::chrono::hours{12};
  auto boundaries =
      std::make_shared<CoastalDepartureEgressProvider>(request.start);

  const auto result =
      RoutingEngine{}.route(request, TestEnvironment(boundaries));

  ASSERT_TRUE(Successful(result.status)) << result.message;
  EXPECT_TRUE(result.validation.passed) << result.validation.failureReason;
  EXPECT_EQ(result.validation.acceptedPrefixLegs, result.legs.size());
}

TEST(ModernNativeEngine,
     CoastalDepartureUsesFineAuthoritativeEgressBeforeOffshoreSearch) {
  auto request = TestRequest();
  request.destination = destinationPoint(request.start, 270.0, 30.0);
  request.vessel.propulsion.allowSailing = false;
  request.vessel.propulsion.allowMotor = true;
  request.vessel.propulsion.configuredMotorSpeedKnots = 6.0;
  request.constraints.landSafetyMarginNm = 0.4;
  request.options.timeStep = std::chrono::hours{1};
  request.options.minimumTimeStep = std::chrono::minutes{10};
  request.options.adaptiveTimeStep = false;
  request.options.retryStages = 1;
  request.options.useReverseRecovery = false;
  request.options.useFrontierRecovery = false;
  request.options.useGraphFallback = false;
  request.limits.maximumRouteDuration = std::chrono::hours{12};
  request.limits.maximumCoastalEndpointGeneratedStates = 500;
  auto boundaries =
      std::make_shared<CurvedCoastalDepartureProvider>(request.start);

  const auto result =
      RoutingEngine{}.route(request, TestEnvironment(boundaries));

  ASSERT_TRUE(Successful(result.status)) << result.message;
  ASSERT_FALSE(result.legs.empty());
  EXPECT_TRUE(result.validation.passed) << result.validation.failureReason;
  EXPECT_TRUE(result.legs.front().coastalDepartureEgress);
  EXPECT_TRUE(std::any_of(result.legs.begin(), result.legs.end(),
                          [](const RouteLeg& leg) {
                            return !leg.coastalDepartureEgress;
                          }));
  bool fullMarginResumed = false;
  for (const RouteLeg& leg : result.legs) {
    if (!leg.coastalDepartureEgress) fullMarginResumed = true;
    EXPECT_FALSE(fullMarginResumed && leg.coastalDepartureEgress)
        << "coastal departure permission reactivated after full margin";
  }
  EXPECT_LE(result.legs.front().endTime - result.legs.front().startTime,
            request.options.minimumTimeStep);
  EXPECT_GT(result.diagnostics.coastalEndpointGeneratedStates, 0U);
  EXPECT_LE(result.diagnostics.coastalEndpointGeneratedStates,
            request.limits.maximumCoastalEndpointGeneratedStates);
}

TEST(ModernNativeEngine, CoastalDepartureEgressHasAnIndependentStateLimit) {
  auto request = TestRequest();
  request.destination = destinationPoint(request.start, 270.0, 30.0);
  request.constraints.landSafetyMarginNm = 0.4;
  request.options.timeStep = std::chrono::hours{1};
  request.options.minimumTimeStep = std::chrono::minutes{10};
  request.options.retryStages = 1;
  request.options.useReverseRecovery = false;
  request.options.useFrontierRecovery = false;
  request.options.useGraphFallback = false;
  request.limits.maximumCoastalEndpointGeneratedStates = 1;
  auto boundaries =
      std::make_shared<CurvedCoastalDepartureProvider>(request.start);

  const auto result =
      RoutingEngine{}.route(request, TestEnvironment(boundaries));

  EXPECT_EQ(result.status, RoutingStatus::ResourceLimitReached);
  EXPECT_EQ(result.diagnostics.coastalEndpointGeneratedStates, 1U);
  EXPECT_NE(result.message.find("coastal endpoint generated-state budget"),
            std::string::npos);
}

TEST(ModernNativeEngine,
     AuthoritativeReplayAllowsSafeCoastalDestinationIngress) {
  auto request = TestRequest();
  request.destination = destinationPoint(request.start, 270.0, 8.0);
  request.constraints.landSafetyMarginNm = 0.4;
  request.options.retryStages = 1;
  request.options.useReverseRecovery = false;
  request.options.useGraphFallback = false;
  request.limits.maximumRouteDuration = std::chrono::hours{12};
  auto boundaries =
      std::make_shared<CoastalDestinationIngressProvider>(request.destination);

  const auto result =
      RoutingEngine{}.route(request, TestEnvironment(boundaries));

  ASSERT_TRUE(Successful(result.status)) << result.message;
  EXPECT_TRUE(result.validation.passed) << result.validation.failureReason;
  EXPECT_EQ(result.validation.acceptedPrefixLegs, result.legs.size());
}

TEST(ModernNativeEngine, CoastalDestinationIngressNeverPermitsLandCrossing) {
  auto request = TestRequest();
  request.destination = destinationPoint(request.start, 270.0, 8.0);
  request.constraints.landSafetyMarginNm = 0.4;
  request.options.retryStages = 1;
  request.options.useReverseRecovery = false;
  request.options.useGraphFallback = false;
  request.limits.maximumRouteDuration = std::chrono::hours{12};
  auto boundaries = std::make_shared<CoastalDestinationIngressProvider>(
      request.destination, true);

  const auto result =
      RoutingEngine{}.route(request, TestEnvironment(boundaries));

  EXPECT_FALSE(Successful(result.status));
}

TEST(ModernNativeEngine, SuppliesChronologicalTimesToDynamicBoundaries) {
  auto boundaries = std::make_shared<RecordingTimedBoundaryProvider>();
  const auto result =
      RoutingEngine{}.route(TestRequest(), TestEnvironment(boundaries));
  ASSERT_TRUE(Successful(result.status)) << result.message;
  ASSERT_FALSE(boundaries->observedTimes.empty());
  EXPECT_TRUE(std::all_of(boundaries->observedTimes.begin(),
                          boundaries->observedTimes.end(),
                          [](TimePoint time) { return time >= TestTime(); }));
  EXPECT_TRUE(std::any_of(boundaries->observedTimes.begin(),
                          boundaries->observedTimes.end(),
                          [](TimePoint time) { return time > TestTime(); }));
}

TEST(ModernNativeEngine, UsesRecoveryCascadeAndIndependentValidation) {
  auto request = TestRequest();
  request.options.forceForwardFailureForTesting = true;
  const auto result = RoutingEngine{}.route(request, TestEnvironment());
  ASSERT_TRUE(Successful(result.status)) << result.message;
  EXPECT_NE(result.solverPath, SolverPath::AdaptiveIsochrone);
  EXPECT_TRUE(result.validation.passed);
  EXPECT_GT(result.diagnostics.validationSamples, 0U);
}

TEST(ModernNativeEngine,
     ReverseRecoveryReplaysForwardWithChronologicalEnvironmentTimes) {
  auto request = TestRequest();
  request.options.forceForwardFailureForTesting = true;
  request.options.useReverseRecovery = true;
  request.options.useFrontierRecovery = false;
  request.options.useGraphFallback = false;
  request.options.retryStages = 6;
  request.limits.maximumForwardGeneratedStates = 500000;
  request.limits.maximumReverseCandidates = 512;
  request.limits.maximumReverseBridgeAttempts = 4096;
  auto boundaries = std::make_shared<RecordingTimedBoundaryProvider>();

  const auto result =
      RoutingEngine{}.route(request, TestEnvironment(boundaries));

  ASSERT_EQ(result.status, RoutingStatus::CompleteUsingReverseRecovery)
      << result.message;
  EXPECT_EQ(result.solverPath, SolverPath::ReverseRecovery);
  EXPECT_TRUE(result.validation.passed) << result.validation.failureReason;
  EXPECT_GT(result.diagnostics.reverseNodes, 0U);
  EXPECT_GT(result.diagnostics.reverseCandidateBridges, 0U);
  ASSERT_FALSE(result.legs.empty());
  EXPECT_EQ(ChronoTicks(result.legs.front().startTime),
            ChronoTicks(request.departure));
  for (std::size_t index = 0; index < result.legs.size(); ++index) {
    const RouteLeg& leg = result.legs[index];
    EXPECT_LT(ChronoTicks(leg.startTime), ChronoTicks(leg.endTime));
    if (index > 0) {
      EXPECT_EQ(ChronoTicks(result.legs[index - 1].endTime),
                ChronoTicks(leg.startTime));
    }
  }
  EXPECT_LE(ChronoTicks(result.legs.back().endTime),
            ChronoTicks(request.departure +
                        request.limits.maximumRouteDuration));
  ASSERT_FALSE(boundaries->observedTimes.empty());
  EXPECT_TRUE(std::all_of(boundaries->observedTimes.begin(),
                          boundaries->observedTimes.end(),
                          [&](TimePoint time) {
                            return time >= request.departure &&
                                   time <= request.departure +
                                               request.limits.maximumRouteDuration;
                          }));
  EXPECT_TRUE(std::any_of(boundaries->observedTimes.begin(),
                          boundaries->observedTimes.end(),
                          [&](TimePoint time) {
                            return time > request.departure;
                          }));
}

TEST(ModernNativeEngine, BoundsReverseRecoveryIndependently) {
  auto request = TestRequest();
  request.options.forceForwardFailureForTesting = true;
  request.options.useFrontierRecovery = false;
  request.options.useGraphFallback = false;
  request.limits.maximumForwardGeneratedStates = 50000;
  request.limits.maximumReverseCandidates = 1;
  request.limits.maximumReverseBridgeAttempts = 1;
  const auto result = RoutingEngine{}.route(
      request, TestEnvironment(std::make_shared<BlockingMeridianProvider>()));

  EXPECT_FALSE(Successful(result.status));
  EXPECT_EQ(result.diagnostics.reverseNodes, 1U);
  EXPECT_EQ(result.diagnostics.reverseCandidateBridges, 1U);
  EXPECT_TRUE(std::any_of(
      result.diagnostics.stageStopReasons.begin(),
      result.diagnostics.stageStopReasons.end(), [](const std::string& reason) {
        return reason.find("reverse bridge integration budget exhausted") !=
               std::string::npos;
      }));
}

TEST(ModernNativeEngine, FrontierRecoveryUsesPreservedForwardLineages) {
  auto request = TestRequest();
  request.destination = destinationPoint(request.start, 270.0, 12.0);
  request.options.forceForwardFailureForTesting = true;
  request.options.forceReverseFailureForTesting = true;
  request.options.useGraphFallback = false;
  request.limits.maximumForwardGeneratedStates = 50000;
  request.limits.maximumFrontierRecoveryGeneratedStates = 300000;
  request.limits.maximumFrontierRecoveryLabels = 100000;
  const auto result = RoutingEngine{}.route(request, TestEnvironment());

  ASSERT_TRUE(Successful(result.status))
      << result.message << " generated=" << result.diagnostics.generatedStates
      << " closest=" << result.diagnostics.closestApproachNm;
  EXPECT_EQ(result.solverPath, SolverPath::FrontierRecovery);
  EXPECT_GT(result.diagnostics.frontierRecoveryGeneratedStates, 0U);
  EXPECT_GT(result.diagnostics.frontierRecoveryLabels, 0U);
  EXPECT_LE(result.diagnostics.frontierRecoveryGeneratedStates,
            request.limits.maximumFrontierRecoveryGeneratedStates);
  EXPECT_TRUE(result.validation.passed) << result.validation.failureReason;
}

TEST(ModernNativeEngine, HigherEffortRetainsExactLowerTierSuccess) {
  const auto baseline =
      RoutingEngine{}.route(TestRequest(), TestEnvironment());
  ASSERT_TRUE(Successful(baseline.status)) << baseline.message;

  auto expandedRequest = TestRequest();
  expandedRequest.options.routingEffortPercent = 400;
  expandedRequest.limits.maximumGeneratedStates *= 4;
  expandedRequest.limits.maximumRetainedStates *= 4;
  expandedRequest.limits.maximumGraphLabels *= 4;
  const auto expanded =
      RoutingEngine{}.route(expandedRequest, TestEnvironment());

  ASSERT_TRUE(Successful(expanded.status)) << expanded.message;
  ASSERT_EQ(expanded.diagnostics.effortTiersAttempted,
            std::vector<unsigned>({100U}));
  EXPECT_EQ(expanded.diagnostics.completedEffortPercent, 100U);
  EXPECT_EQ(ChronoTicks(expanded.metrics.elapsed),
            ChronoTicks(baseline.metrics.elapsed));
  EXPECT_DOUBLE_EQ(expanded.metrics.distanceNm, baseline.metrics.distanceNm);
  ASSERT_EQ(expanded.legs.size(), baseline.legs.size());
  for (std::size_t index = 0; index < baseline.legs.size(); ++index) {
    EXPECT_EQ(expanded.legs[index].start, baseline.legs[index].start);
    EXPECT_EQ(expanded.legs[index].end, baseline.legs[index].end);
    EXPECT_EQ(ChronoTicks(expanded.legs[index].startTime),
              ChronoTicks(baseline.legs[index].startTime));
    EXPECT_EQ(ChronoTicks(expanded.legs[index].endTime),
              ChronoTicks(baseline.legs[index].endTime));
  }
}

TEST(ModernNativeEngine, GraphFallbackStaysInFastCorridorWhenItCanSolve) {
  auto request = GraphDetourRequest(
      std::numeric_limits<double>::infinity());
  request.options.graphCorridorWidthNm = 5.0;
  const auto result = RoutingEngine{}.route(request, GraphDetourEnvironment());

  ASSERT_TRUE(Successful(result.status))
      << result.message << " generated=" << result.diagnostics.generatedStates
      << " labels=" << result.diagnostics.graphLabels
      << " closest=" << result.diagnostics.closestApproachNm;
  ASSERT_EQ(result.solverPath, SolverPath::GraphFallback);
  ASSERT_EQ(result.diagnostics.graphCorridorWidthsNm.size(), 1U);
  EXPECT_DOUBLE_EQ(result.diagnostics.graphCorridorWidthsNm.front(), 5.0);
}

TEST(ModernNativeEngine, GraphFallbackWidensToReachSafeOffCourseRoute) {
  auto request = GraphDetourRequest(5.0);
  auto boundaries = std::make_shared<MeridianBarrierWithOpenEndsProvider>(
      (request.start.longitude + request.destination.longitude) / 2.0,
      (request.start.latitude + request.destination.latitude) / 2.0, 0.03);
  const auto result =
      RoutingEngine{}.route(request, GraphDetourEnvironment(boundaries));

  ASSERT_TRUE(Successful(result.status))
      << result.message << " generated=" << result.diagnostics.generatedStates
      << " labels=" << result.diagnostics.graphLabels
      << " closest=" << result.diagnostics.closestApproachNm;
  ASSERT_EQ(result.solverPath, SolverPath::GraphFallback);
  ASSERT_GE(result.diagnostics.graphCorridorWidthsNm.size(), 2U);
  EXPECT_DOUBLE_EQ(result.diagnostics.graphCorridorWidthsNm.front(), 1.0);
  EXPECT_GT(result.diagnostics.graphCorridorWidthsNm.back(), 1.0);
  EXPECT_LE(result.diagnostics.graphCorridorWidthsNm.back(), 5.0);
  double maximumCrossTrackNm = 0.0;
  for (const auto& leg : result.legs)
    maximumCrossTrackNm =
        std::max(maximumCrossTrackNm,
                 std::abs(crossTrackDistanceNm(request.start,
                                               request.destination, leg.end)));
  EXPECT_GT(maximumCrossTrackNm, 1.5);
  EXPECT_TRUE(result.validation.passed) << result.validation.failureReason;
}

TEST(ModernNativeEngine, UnboundedFinalGraphStageRemovesGraphOnlyLimit) {
  auto request =
      GraphDetourRequest(std::numeric_limits<double>::infinity());
  auto boundaries = std::make_shared<MeridianBarrierWithOpenEndsProvider>(
      (request.start.longitude + request.destination.longitude) / 2.0,
      (request.start.latitude + request.destination.latitude) / 2.0, 0.055);
  const auto result =
      RoutingEngine{}.route(request, GraphDetourEnvironment(boundaries));

  ASSERT_TRUE(Successful(result.status))
      << result.message << " generated=" << result.diagnostics.generatedStates
      << " labels=" << result.diagnostics.graphLabels
      << " closest=" << result.diagnostics.closestApproachNm;
  ASSERT_EQ(result.solverPath, SolverPath::GraphFallback);
  ASSERT_EQ(result.diagnostics.graphCorridorWidthsNm.size(), 4U);
  EXPECT_DOUBLE_EQ(result.diagnostics.graphCorridorWidthsNm[0], 1.0);
  EXPECT_DOUBLE_EQ(result.diagnostics.graphCorridorWidthsNm[1], 2.0);
  EXPECT_DOUBLE_EQ(result.diagnostics.graphCorridorWidthsNm[2], 4.0);
  EXPECT_TRUE(std::isinf(result.diagnostics.graphCorridorWidthsNm[3]));
  EXPECT_TRUE(std::any_of(
      result.diagnostics.stageStopReasons.begin(),
      result.diagnostics.stageStopReasons.end(), [](const std::string& reason) {
        return reason.find("forward isochrone focused corridor") !=
               std::string::npos;
      }));
  double maximumCrossTrackNm = 0.0;
  for (const auto& leg : result.legs)
    maximumCrossTrackNm =
        std::max(maximumCrossTrackNm,
                 std::abs(crossTrackDistanceNm(request.start,
                                               request.destination, leg.end)));
  EXPECT_GT(maximumCrossTrackNm, 2.8);
  EXPECT_TRUE(result.validation.passed) << result.validation.failureReason;
}

TEST(ModernNativeEngine, FavourableCurrentMayExceedPolarSpeed) {
  auto weather = TestWeather();
  UniformWeatherProvider::Configuration configuration;
  configuration.identity = "strong-current";
  configuration.source = EnvironmentalSource::SyntheticTestField;
  configuration.windTowardKnots = speedDirectionToVector(14.0, 140.0);
  configuration.currentTowardKnots = speedDirectionToVector(5.0, 270.0);
  configuration.begins = TestTime();
  configuration.ends = TestTime() + std::chrono::hours{96};
  RoutingEnvironment environment;
  environment.grib =
      std::make_shared<UniformWeatherProvider>(std::move(configuration));
  environment.landAndBoundaries = std::make_shared<OpenWaterProvider>();
  const auto result = RoutingEngine{}.route(TestRequest(), environment);
  ASSERT_TRUE(Successful(result.status)) << result.message;
  EXPECT_GT(result.metrics.distanceNm * 3600.0 /
                static_cast<double>(result.metrics.elapsed.count()),
            6.0);
}

TEST(ModernNativeEngine, WaitsWithinBoundForAWeatherOrTidalGate) {
  auto request = TestRequest();
  request.options.useReverseRecovery = false;
  request.options.useGraphFallback = false;
  request.options.maximumWait = std::chrono::hours{2};
  RoutingEnvironment environment = TestEnvironment();
  environment.performance = std::make_shared<TimeGatePerformance>(
      request.departure + std::chrono::hours{1});
  const auto result = RoutingEngine{}.route(request, environment);
  ASSERT_TRUE(Successful(result.status)) << result.message;
  ASSERT_TRUE(result.validation.passed) << result.validation.failureReason;
  EXPECT_GE(ChronoTicks(result.metrics.waitingTime),
            ChronoTicks(std::chrono::hours{1}));
  EXPECT_GT(result.diagnostics.waitStates, 0U);
  EXPECT_TRUE(
      std::any_of(result.legs.begin(), result.legs.end(),
                  [](const RouteLeg& leg) { return leg.stationaryWait; }));
}

TEST(ModernNativeEngine, RejectsGateBeyondConfiguredWaitingBound) {
  auto request = TestRequest();
  request.options.useReverseRecovery = false;
  request.options.useGraphFallback = false;
  request.options.maximumWait = std::chrono::minutes{30};
  RoutingEnvironment environment = TestEnvironment();
  environment.performance = std::make_shared<TimeGatePerformance>(
      request.departure + std::chrono::hours{2});
  const auto result = RoutingEngine{}.route(request, environment);
  EXPECT_FALSE(Successful(result.status));
}

TEST(ModernNativeEngine, RejectsShallowDestinationBeforeSearch) {
  auto request = TestRequest();
  request.constraints.minimumDepthMetres = 1.7;
  const auto boundaries = std::make_shared<EndpointDepthProvider>(
      request.destination, 1.2);

  const auto result =
      RoutingEngine{}.route(request, TestEnvironment(boundaries));

  EXPECT_EQ(result.status, RoutingStatus::InvalidDestination);
  EXPECT_EQ(result.diagnostics.generatedStates, 0U);
  EXPECT_NE(result.message.find("destination depth 1.2 m"),
            std::string::npos);
  EXPECT_NE(result.message.find("configured minimum 1.7 m"),
            std::string::npos);
}

TEST(ModernNativeEngine, CompletesRetainedLayerBeforeSpendingMoreSearchBudget) {
  auto request = TestRequest();
  request.destination = destinationPoint(request.start, 270.0, 12.0);
  request.options.useReverseRecovery = false;
  request.options.useGraphFallback = false;
  request.options.retryStages = 1;
  // Enough to reach a retained layer with a valid destination connection,
  // but insufficient for another exploratory fan from that layer. Recovery
  // is disabled so it cannot conceal a discarded forward completion.
  request.limits.maximumGeneratedStates = 1000;
  const auto result = RoutingEngine{}.route(request, TestEnvironment());
  ASSERT_TRUE(Successful(result.status)) << result.message
      << " generated=" << result.diagnostics.generatedStates;
  ASSERT_TRUE(result.validation.passed) << result.validation.failureReason;
  ASSERT_FALSE(result.legs.empty());
  EXPECT_EQ(result.legs.back().end, request.destination);
  EXPECT_LE(result.diagnostics.generatedStates, 1000U);
}

TEST(ModernNativeEngine, FinalApproachMayOutlastSeveralSearchSteps) {
  auto request = TestRequest();
  request.destination = destinationPoint(request.start, 270.0, 2.2);
  request.vessel.profiles = {TestSailingProfile(3.0)};
  request.options.timeStep = std::chrono::minutes{10};
  request.options.minimumTimeStep = std::chrono::minutes{10};
  request.options.destinationToleranceNm = 0.35;
  request.options.useReverseRecovery = false;
  request.options.useGraphFallback = false;
  request.limits.maximumGeneratedStates = 20;

  const auto result = RoutingEngine{}.route(request, TestEnvironment());
  ASSERT_TRUE(Successful(result.status)) << result.message;
  ASSERT_TRUE(result.validation.passed) << result.validation.failureReason;
  ASSERT_FALSE(result.legs.empty());
  EXPECT_EQ(result.legs.back().end, request.destination);
  EXPECT_GT(ChronoTicks(result.metrics.elapsed),
            ChronoTicks(std::chrono::minutes{30}));
  EXPECT_LE(result.diagnostics.generatedStates, 20U);
}

TEST(ModernNativeEngine, WidensCollapsedContinentalForwardCorridorWithinBudget) {
  auto request = TestRequest();
  request.start = {0.0, 0.0};
  request.destination = {0.0, 8.0};
  request.options.maximumSearchAngleDegrees = 60.0;
  request.options.timeStep = std::chrono::hours{6};
  request.options.headingStepDegrees = 20.0;
  request.options.refinedHeadingStepDegrees = 7.5;
  request.options.spatialCellNm = 5.0;
  request.options.labelsPerCell = 10;
  request.options.graphCorridorWidthNm = 20.0;
  request.options.maximumGraphCorridorWidthNm = INFINITY;
  request.options.useReverseRecovery = false;
  request.options.useFrontierRecovery = true;
  request.options.useGraphFallback = true;
  request.options.retryStages = 7;
  request.limits.maximumRouteDuration = std::chrono::hours{24 * 30};
  request.limits.maximumGeneratedStates = 4520000;
  request.limits.maximumForwardGeneratedStates = 2700000;
  request.limits.maximumRetainedStates = 280000;
  request.limits.maximumGraphGeneratedStates = 900000;
  request.limits.maximumGraphLabels = 720000;
  UniformWeatherProvider::Configuration weather;
  weather.begins = TestTime();
  weather.ends = TestTime() + std::chrono::hours{24 * 30};
  weather.windTowardKnots = speedDirectionToVector(14.0, 140.0);
  weather.currentTowardKnots = Vector2{};
  auto barrier = std::make_shared<MeridianBarrierWithOpenEndsProvider>(
      3.0, 0.0, 2.1);  // A detour beyond 120 NM, not a small island fixture.
  auto environment = TestEnvironment(barrier);
  environment.grib = std::make_shared<UniformWeatherProvider>(weather);
  environment.performance = std::make_shared<ConstantSpeedPerformance>();
  const auto result = RoutingEngine{}.route(request, environment);
  std::string diagnostic = result.message;
  for (const auto& reason : result.diagnostics.stageStopReasons)
    diagnostic += "\n" + reason;
  ASSERT_FALSE(result.legs.empty()) << diagnostic;
  EXPECT_EQ(result.solverPath, SolverPath::AdaptiveIsochrone);
  EXPECT_EQ(result.legs.back().end, request.destination);
  EXPECT_LE(result.diagnostics.generatedStates,
            request.limits.maximumGeneratedStates);
  EXPECT_TRUE(std::any_of(result.diagnostics.stageStopReasons.begin(),
                          result.diagnostics.stageStopReasons.end(),
                          [](const std::string& reason) {
    return reason.find("collapsed coastal forward corridor") != std::string::npos;
  }));
  for (const auto& leg : result.legs)
    EXPECT_FALSE(barrier->segmentForbidden(leg.start, leg.end, 0.0));
}


TEST(QuickNativeEngine, AuthoritativeValidationStillRejectsBlockedRoute) {
  auto request = TestRequest();
  request.destination = destinationPoint(request.start, 270.0, 8.0);
  request.limits.maximumRouteDuration = std::chrono::hours{12};
  auto boundaries = std::make_shared<SplitSearchValidationProvider>();
  const auto result = QuickRoutingEngine{}.route(request, TestEnvironment(boundaries));
  EXPECT_FALSE(Successful(result.route.status));
  EXPECT_FALSE(result.route.validation.passed);
  EXPECT_GT(boundaries->prepareCalls, 0U);
  EXPECT_TRUE(boundaries->validationObservedPreparedRoute);
  EXPECT_GT(boundaries->validationCalls, 0U);
}

TEST(QuickNativeEngine, PreservesAuthoritativeCoastalEgress) {
  auto request = TestRequest();
  request.destination = destinationPoint(request.start, 270.0, 8.0);
  request.constraints.landSafetyMarginNm = 0.4;
  request.limits.maximumRouteDuration = std::chrono::hours{12};
  auto boundaries = std::make_shared<CoastalDepartureEgressProvider>(request.start);
  const auto result = QuickRoutingEngine{}.route(request, TestEnvironment(boundaries));
  ASSERT_TRUE(Successful(result.route.status)) << result.route.message;
  EXPECT_TRUE(result.route.validation.passed);
  EXPECT_EQ(result.route.validation.acceptedPrefixLegs, result.route.legs.size());
}

TEST(QuickNativeEngine, RefinementReplaysPrefixBeforeExtendingRoute) {
  const auto request = TestRequest();
  const auto environment = TestEnvironment();
  const QuickRoutingEngine engine;
  const auto incumbent = engine.route(request, environment).route;
  ASSERT_TRUE(incumbent.validation.passed) << incumbent.message;
  ASSERT_GT(incumbent.legs.size(), 2U);

  std::vector<RouteLeg> prefix(incumbent.legs.begin(), incumbent.legs.begin() + 2);
  QuickRoutingOptions options;
  options.refinementPrefix = prefix;
  const auto refined = engine.route(request, environment, options).route;
  ASSERT_TRUE(refined.validation.passed) << refined.message;
  EXPECT_EQ(refined.validation.acceptedPrefixLegs, refined.legs.size());
  EXPECT_EQ(refined.legs.front().start, request.start);
  EXPECT_EQ(refined.legs.front().startTime.time_since_epoch().count(),
            request.departure.time_since_epoch().count());
  EXPECT_EQ(refined.legs[1].end, prefix[1].end);
  EXPECT_EQ(refined.legs[1].endTime.time_since_epoch().count(),
            prefix[1].endTime.time_since_epoch().count());
  EXPECT_EQ(refined.legs.back().end, request.destination);

  prefix.back().startTime += Duration{1};
  const auto invalid = engine.route(request, environment, options).route;
  EXPECT_EQ(invalid.status, RoutingStatus::ValidationFailure);
  EXPECT_FALSE(invalid.validation.passed);
  EXPECT_TRUE(invalid.legs.empty());
}

TEST(QuickNativeEngine, RejectsChartBlockedPassage) {
  auto request = TestRequest();
  request.options.maximumSearchAngleDegrees = 80.0;
  const auto result = QuickRoutingEngine{}.route(request,
      TestEnvironment(std::make_shared<BlockingMeridianProvider>()));
  EXPECT_FALSE(Successful(result.route.status));
}

TEST(QuickNativeEngine, CancellationStopsWeatherWork) {
  auto request = TestRequest();
  request.progress = [&](const RoutingProgressUpdate& progress) {
    if (progress.generatedStates > 0) request.cancellation.cancel();
  };
  const auto result = QuickRoutingEngine{}.route(request, TestEnvironment());
  EXPECT_EQ(result.route.status, RoutingStatus::Cancelled);
  EXPECT_FALSE(result.route.validation.passed);
  EXPECT_GT(result.route.diagnostics.generatedStates, 0U);
}

TEST(QuickNativeEngine, EnforcesWeatherWorkAndMemoryBudgets) {
  auto request = TestRequest();
  QuickRoutingOptions options;
  options.maximumWeatherCalls = 50;
  auto result = QuickRoutingEngine{}.route(request, TestEnvironment(), options);
  EXPECT_EQ(result.route.status, RoutingStatus::ResourceLimitReached);
  EXPECT_LE(result.quick.weatherCalls, 51U);
  options.maximumWeatherCalls = 24000000;
  options.memoryBudgetMiB = 1;
  options.beamWidth = options.recoveryBeamWidth = 512;
  result = QuickRoutingEngine{}.route(request, TestEnvironment(), options);
  EXPECT_EQ(result.route.status, RoutingStatus::ResourceLimitReached);
  EXPECT_LE(result.quick.peakSearchBytes, 1024U * 1024U);
  EXPECT_FALSE(result.route.validation.passed);
}


TEST(QuickNativeEngine, RejectsInvalidBudgetWithoutSearching) {
  for (const unsigned budget : {0U, 4097U}) {
    QuickRoutingOptions options; options.memoryBudgetMiB = budget;
    const auto result = QuickRoutingEngine{}.route(TestRequest(), TestEnvironment(), options);
    EXPECT_EQ(result.route.status, RoutingStatus::InvalidVesselConfiguration);
    EXPECT_EQ(result.quick.peakSearchBytes, 0U);
    EXPECT_EQ(result.quick.weatherCalls, 0U);
  }
}


}  // namespace

TEST(ModernNativeWeatherCoverage, IntersectsWindComponentsAndNormalizesLongitude) {
  using weather_routing::native::WindGridCoverage;
  const auto coverage = WindGridCoverage(185, -20, 187, -18, .1,
                                         -174, -19, -172, -17, .1);
  ASSERT_TRUE(coverage.available);
  EXPECT_DOUBLE_EQ(coverage.area.west, -174);
  EXPECT_DOUBLE_EQ(coverage.area.east, -173);
  EXPECT_DOUBLE_EQ(coverage.area.south, -19);
  EXPECT_DOUBLE_EQ(coverage.area.north, -18);
  EXPECT_FALSE(coverage.begins.has_value());
  EXPECT_FALSE(coverage.ends.has_value());
  EXPECT_FALSE(WindGridCoverage(0, 0, 1, 1, .1,
                                2, 0, 3, 1, .1).available);
  EXPECT_FALSE(WindGridCoverage(0, 0, 1, 1, .1,
                                0, 2, 1, 3, .1).available);
}

TEST(ModernNativeWeatherCoverage, PreservesGlobalAndDateLineGrids) {
  using weather_routing::native::WindGridCoverage;
  const auto global = WindGridCoverage(0, -90, 359, 90, 1,
                                       -180, -90, 179, 90, 1);
  ASSERT_TRUE(global.available);
  EXPECT_DOUBLE_EQ(global.area.west, -180);
  EXPECT_DOUBLE_EQ(global.area.east, 180);
  const auto wrapped = WindGridCoverage(175, -20, 185, -10, .1,
                                        175, -20, 185, -10, .1);
  ASSERT_TRUE(wrapped.available);
  EXPECT_DOUBLE_EQ(wrapped.area.west, 175);
  EXPECT_DOUBLE_EQ(wrapped.area.east, -175);
}

TEST(ModernNativeEngine, RejectsUncoveredDestinationBeforeGeneratingSearchStates) {
  auto request = TestRequest();
  auto environment = TestEnvironment();
  UniformWeatherProvider::Configuration weather;
  weather.windTowardKnots = speedDirectionToVector(14, 140);
  weather.area = {request.start.longitude - .01, request.start.latitude - .01,
                  request.start.longitude + .01, request.start.latitude + .01};
  environment.grib = std::make_shared<UniformWeatherProvider>(weather);
  const auto result = RoutingEngine{}.route(request, environment);
  EXPECT_EQ(result.status, RoutingStatus::WindForecastRequired);
  EXPECT_NE(result.message.find("route endpoints"), std::string::npos);
  EXPECT_EQ(result.diagnostics.generatedStates, 0u);
}

namespace {
namespace alternatives = weather_routing::native;
class RoughLaneWeather final : public WeatherProvider {
 public:
  bool wavesAvailable{true};
  std::shared_ptr<UniformWeatherProvider> weather{TestWeather()};
  ParameterCoverage windCoverage() const override { return weather->windCoverage(); }
  ParameterCoverage currentCoverage() const override { return weather->currentCoverage(); }
  ParameterCoverage waveCoverage() const override {
    return wavesAvailable ? weather->waveCoverage() : ParameterCoverage{};
  }
  WindSample wind(GeoPoint p, TimePoint t) const override {
    auto sample = weather->wind(p, t);
    sample.velocity = speedDirectionToVector(std::abs(p.latitude) < 0.006 ? 30.0 : 14.0, 180.0);
    return sample;
  }
  CurrentSample current(GeoPoint p, TimePoint t) const override { return weather->current(p, t); }
  WaveSample waves(GeoPoint p, TimePoint t) const override {
    return wavesAvailable ? weather->waves(p, t) : WaveSample{};
  }
  std::string identity() const override { return "rough-central-lane"; }
};
RoutingRequest AlternativesRequest() {
  auto request = TestRequest();
  request.start = {0, 0};
  request.destination = {0, .2};
  request.options.timeStep = std::chrono::minutes{20};
  request.options.headingStepDegrees = 10;
  request.options.minimumTimeStep = std::chrono::minutes{5};
  request.options.destinationToleranceNm = .05;
  request.options.useGraphFallback = false;
  request.options.useFrontierRecovery = false;
  request.options.useReverseRecovery = false;
  request.vessel.tackPenalty = {};
  request.vessel.gybePenalty = {};
  request.limits.maximumRouteDuration = std::chrono::hours{8};
  return request;
}
RoutingEnvironment AlternativesEnvironment(const RoutingRequest& request) {
  auto env = TestEnvironment();
  env.grib = std::make_shared<RoughLaneWeather>();
  env.performance = std::make_shared<ConstantSpeedPerformance>();
  return env;
}
alternatives::ComfortSolve AlternativeSolver(int engine, bool windOnly = true) {
  return [engine, windOnly](const RoutingRequest& request, const RoutingEnvironment& env,
                            bool directed) {
    std::vector<RoutingResult> results;
    if (engine == 0)
      results.push_back(original_routing::Engine{}.route(request, env));
    else if (engine == 2)
      results.push_back(ProfessionalEngine{}.route(request, env));
    else if (engine == 3) {
      quick2_routing::Options options;
      options.step = request.options.timeStep;
      options.comfortWindOnly = windOnly;
      if (directed) options.objective = quick2_routing::Objective::Comfortable;
      results.push_back(quick2_routing::Engine{}.route(request, env, options).route);
    } else {
      QuickRoutingOptions options;
      options.offshoreStep = request.options.timeStep;
      options.headingStepDegrees = request.options.headingStepDegrees;
      options.maximumGeneratedStates = request.limits.maximumGeneratedStates;
      if (directed) {
        options.comfortWeight = 1;
        options.comfortWindOnly = windOnly;
        options.maximumValidatedCandidates = 24;
      }
      auto result = QuickRoutingEngine{}.route(request, env, options);
      results = std::move(result.alternatives);
      if (results.empty())
        results.push_back(std::move(result.route));
      else
        results.front().diagnostics = result.route.diagnostics;
    }
    return results;
  };
}
TEST(ComfortAlternatives, RelativeAllowanceHasAnIndependentSecondsCeiling) {
  alternatives::ComfortSearchOptions options;
  options.additionalPercent = 400;
  options.maximumSeconds = 20;
  EXPECT_EQ(alternatives::ComfortAllowance(std::chrono::seconds{3}, options),
            std::chrono::seconds{12});
  EXPECT_EQ(alternatives::ComfortAllowance(std::chrono::seconds{30}, options),
            std::chrono::seconds{20});
  options.additionalPercent = 0;
  EXPECT_EQ(alternatives::ComfortAllowance(std::chrono::seconds{30}, options).count(), 0);
}
TEST(ComfortAlternatives, NestedDeadlineAndStopDoNotCancelTheParent) {
  CancellationToken parent;
  auto stop = std::make_shared<std::atomic_bool>(false);
  auto work = std::make_shared<std::atomic_bool>(false);
  auto child = parent.bounded(std::chrono::steady_clock::now() + std::chrono::hours{1}, stop)
                   .bounded(std::chrono::steady_clock::now() + std::chrono::hours{1}, work);
  stop->store(true);
  EXPECT_TRUE(child.cancelled());
  EXPECT_FALSE(parent.cancelled());
  stop->store(false);
  work->store(true);
  EXPECT_TRUE(child.cancelled());
  EXPECT_FALSE(parent.cancelled());
  auto expired = parent.bounded(std::chrono::steady_clock::now(), {});
  EXPECT_TRUE(expired.cancelled());
  EXPECT_FALSE(parent.cancelled());
  parent.cancel();
  EXPECT_TRUE(child.cancelled());
}
class AllEngineAlternatives : public testing::TestWithParam<int> {};
TEST_P(AllEngineAlternatives, SameEngineExplorationFindsAndRevalidatesGentlerRoutes) {
  auto request = AlternativesRequest();
  auto env = AlternativesEnvironment(request);
  auto solver = AlternativeSolver(GetParam());
  auto first = solver(request, env, false);
  ASSERT_FALSE(first.empty());
  auto baseline = first.front();
  ASSERT_TRUE(alternatives::AcceptedRoute(baseline)) << baseline.message;
  const auto saved = baseline.legs.size();
  alternatives::ComfortSearchOptions options;
  // This checks route quality and replay, not runner throughput. Native
  // Windows runners need more than four seconds to complete the same search.
  // Allowance arithmetic, exhaustion and cancellation have separate tests.
  options.maximumSeconds = 30;
  options.additionalPercent = 400;
  options.nativeComfortLanes = GetParam() == 1 || GetParam() == 3;
  auto report = alternatives::ExploreComfortAlternatives(
      request, env, baseline, std::chrono::seconds{10}, options, solver,
      [](const auto&) { return true; }, std::make_shared<std::atomic_bool>(false));
  ASSERT_FALSE(report.alternatives.empty())
      << "engine=" << GetParam() << " attempts=" << report.attempts
      << " rejected=" << report.rejected << " missing=" << report.missing
      << " exhausted=" << report.exhausted << " weather=" << report.weatherCalls
      << " generated=" << report.generated;
  EXPECT_EQ(baseline.legs.size(), saved);
  bool gentler = false;
  for (const auto& route : report.alternatives) {
    EXPECT_TRUE(RouteValidator{}.validate(request, env, *env.performance, route.legs).passed);
    EXPECT_LE(route.metrics.elapsed, baseline.metrics.elapsed + baseline.metrics.elapsed / 2);
    gentler = gentler || routeDiscomfortSeconds(route.legs, true) <
                             routeDiscomfortSeconds(baseline.legs, true) * .9;
  }
  EXPECT_TRUE(gentler);
  EXPECT_LE(report.alternatives.size(), 4U);
}
INSTANTIATE_TEST_SUITE_P(QuickQuick2StandardProfessional, AllEngineAlternatives,
                         testing::Values(0, 1, 2, 3));
TEST(ComfortAlternatives, ExhaustedWorkAndExplicitStopPreserveTheBaseline) {
  auto request = AlternativesRequest();
  auto env = AlternativesEnvironment(request);
  auto solver = AlternativeSolver(1);
  const auto baseline = solver(request, env, false).front();
  ASSERT_TRUE(alternatives::AcceptedRoute(baseline));
  auto stop = std::make_shared<std::atomic_bool>(false);
  alternatives::ComfortSearchOptions options;
  options.maximumWeatherCalls = 1;
  auto report = alternatives::ExploreComfortAlternatives(
      request, env, baseline, std::chrono::seconds{1}, options, solver,
      [](const auto&) { return true; }, stop);
  EXPECT_TRUE(report.exhausted);
  EXPECT_TRUE(report.alternatives.empty());
  EXPECT_TRUE(alternatives::AcceptedRoute(baseline));
  stop->store(true);
  options.maximumWeatherCalls = 2000000;
  report = alternatives::ExploreComfortAlternatives(
      request, env, baseline, std::chrono::seconds{1}, options, solver,
      [](const auto&) { return true; }, stop);
  EXPECT_TRUE(report.stopped);
  EXPECT_FALSE(report.cancelled);
  EXPECT_TRUE(report.alternatives.empty());
  EXPECT_TRUE(alternatives::AcceptedRoute(baseline));
}
TEST(ComfortAlternatives, MissingWavesNeverProduceFullConditionCandidates) {
  auto request = AlternativesRequest();
  auto env = AlternativesEnvironment(request);
  auto weather = std::make_shared<RoughLaneWeather>();
  weather->wavesAvailable = false;
  env.grib = weather;
  auto solver = AlternativeSolver(1);
  const auto baseline = solver(request, env, false).front();
  ASSERT_TRUE(alternatives::AcceptedRoute(baseline));
  alternatives::ComfortSearchOptions options;
  options.windOnly = false;
  options.maximumSeconds = 1;
  auto report = alternatives::ExploreComfortAlternatives(
      request, env, baseline, std::chrono::seconds{1}, options, solver,
      [](const auto&) { return true; }, std::make_shared<std::atomic_bool>(false));
  EXPECT_TRUE(report.alternatives.empty());
  EXPECT_GT(report.missing, 0U);
}
TEST(ComfortAlternatives, HostRejectionsCannotBecomeRetainedCandidates) {
  auto request = AlternativesRequest();
  auto env = AlternativesEnvironment(request);
  auto solver = AlternativeSolver(1);
  const auto baseline = solver(request, env, false).front();
  ASSERT_TRUE(alternatives::AcceptedRoute(baseline));
  alternatives::ComfortSearchOptions options;
  options.maximumSeconds = 1;
  auto report = alternatives::ExploreComfortAlternatives(
      request, env, baseline, std::chrono::seconds{1}, options, solver,
      [](const auto&) { return false; }, std::make_shared<std::atomic_bool>(false));
  EXPECT_TRUE(report.alternatives.empty());
  EXPECT_GT(report.rejected, 0U);
}
TEST(ComfortAlternatives, FailedBaselineNeverSpendsExplorationBudget) {
  auto request = AlternativesRequest();
  auto env = AlternativesEnvironment(request);
  RoutingResult failed;
  unsigned calls = 0;
  alternatives::ComfortSearchOptions options;
  auto report = alternatives::ExploreComfortAlternatives(
      request, env, failed, std::chrono::seconds{1}, options,
      [&](const auto&, const auto&, bool) {
        ++calls;
        return std::vector<RoutingResult>{};
      },
      [](const auto&) { return true; }, std::make_shared<std::atomic_bool>(false));
  EXPECT_EQ(calls, 0U);
  EXPECT_TRUE(report.alternatives.empty());
}
TEST(ComfortAlternatives, SoftStopKeepsValidatedExtrasButWholeCancellationDiscardsThem) {
  for (bool whole : {false, true}) {
    auto request = AlternativesRequest();
    auto env = AlternativesEnvironment(request);
    auto solver = AlternativeSolver(1);
    const auto baseline = solver(request, env, false).front();
    ASSERT_TRUE(alternatives::AcceptedRoute(baseline));
    auto stop = std::make_shared<std::atomic_bool>(false);
    alternatives::ComfortSearchOptions options;
    options.maximumSeconds = 1;
    const auto report = alternatives::ExploreComfortAlternatives(
        request, env, baseline, std::chrono::seconds{1}, options, solver,
        [&](const auto&) {
          if (whole)
            request.cancellation.cancel();
          else
            stop->store(true);
          return true;
        },
        stop);
    EXPECT_EQ(report.cancelled, whole);
    EXPECT_EQ(report.stopped, !whole);
    EXPECT_EQ(report.alternatives.empty(), whole);
    EXPECT_TRUE(alternatives::AcceptedRoute(baseline));
  }
}
TEST(ComfortAlternatives, ThrowingSolverStopsUnaccountedWorkAndPreservesBaseline) {
  auto request = AlternativesRequest();
  auto env = AlternativesEnvironment(request);
  const auto baseline = AlternativeSolver(1)(request, env, false).front();
  ASSERT_TRUE(alternatives::AcceptedRoute(baseline));
  unsigned calls = 0;
  alternatives::ComfortSearchOptions options;
  const auto report = alternatives::ExploreComfortAlternatives(
      request, env, baseline, std::chrono::seconds{1}, options,
      [&](const auto&, const auto&, bool) -> std::vector<RoutingResult> {
        ++calls;
        throw std::runtime_error("optional solver failed after spending work");
      },
      [](const auto&) { return true; }, std::make_shared<std::atomic_bool>(false));
  EXPECT_EQ(calls, 1U);
  EXPECT_TRUE(report.exhausted);
  EXPECT_FALSE(report.cancelled);
  EXPECT_TRUE(report.alternatives.empty());
  EXPECT_TRUE(alternatives::AcceptedRoute(baseline));
}
// Mirrors the OpenCPN adapter's binary inside/clear result. It cannot provide
// genuine clearance progress, so the engine must independently bound access.
class BinaryCoastalMarginProvider final : public LandAndBoundaryProvider {
public:
  explicit BinaryCoastalMarginProvider(GeoPoint start,
                                      double clearAfterNm = 100.0)
      : start_(start), clearAfterNm_(clearAfterNm) {}
  bool pointForbidden(GeoPoint) const override { return false; }
  bool segmentForbidden(GeoPoint a, GeoPoint b, double margin) const override {
    if (margin <= 0.0) { ++zeroChecks; return rejectZeroMargin; }
    ++fullChecks;
    return distanceNm(start_, a) < clearAfterNm_ - 1e-6 ||
           distanceNm(start_, b) < clearAfterNm_ - 1e-6;
  }
  double distanceToForbiddenNm(GeoPoint p) const override {
    return distanceNm(start_, p) < clearAfterNm_ - 1e-6
        ? 0.0 : std::numeric_limits<double>::infinity();
  }
  std::string identity() const override { return "binary-coastal-margin"; }
  std::optional<double> depthMetres(GeoPoint) const override { return depth; }
  mutable unsigned zeroChecks{}, fullChecks{};
  bool rejectZeroMargin{};
  double depth{10.0};
private:
  GeoPoint start_;
  double clearAfterNm_;
};

static std::vector<RouteLeg> ConstantEastwardLegs(const RoutingRequest& request,
                                               unsigned count) {
  std::vector<RouteLeg> legs;
  GeoPoint point = request.start;
  TimePoint time = request.departure;
  for (unsigned i = 0; i < count; ++i) {
    RouteLeg leg;
    leg.start = point;
    leg.end = destinationPoint(point, 90.0, 2.0 / 3.0);
    leg.startTime = time;
    leg.endTime = time + std::chrono::minutes{5};
    leg.headingDegrees = leg.courseThroughWaterDegrees =
        leg.courseOverGroundDegrees = 90.0;
    leg.speedThroughWaterKnots = leg.speedOverGroundKnots = 8.0;
    leg.profileIdentity = "constant";
    leg.integrationMaximumSlice = std::chrono::minutes{5};
    leg.coastalDepartureEgress = true; // deliberately cannot be trusted
    legs.push_back(leg);
    point = leg.end;
    time = leg.endTime;
  }
  return legs;
}

TEST(CoastalEndpointPolicy, ReachIsLocalAndDisabledWithoutMargin) {
  EXPECT_DOUBLE_EQ(coastalEndpointReachNm(0.0), 0.0);
  EXPECT_DOUBLE_EQ(coastalEndpointReachNm(0.1), 0.5);
  EXPECT_DOUBLE_EQ(coastalEndpointReachNm(0.4), 0.8);
  EXPECT_DOUBLE_EQ(coastalEndpointReachNm(1.0), 2.0);
  EXPECT_DOUBLE_EQ(coastalEndpointReachNm(50.0), 2.0);
}

TEST(CoastalEndpointPolicy, ForgedLongEgressChordNeedsFullMarginOutsideReach) {
  const GeoPoint origin{53.34, -4.62};
  auto boundaries = BinaryCoastalMarginProvider(origin);
  EXPECT_TRUE(coastalDepartureChordForbidden(
      origin, origin, destinationPoint(origin, 90.0, 12.0), 1.0,
      [&](GeoPoint a, GeoPoint b, double margin) {
        return boundaries.segmentForbidden(a, b, margin);
      }));
  EXPECT_GT(boundaries.fullChecks, 0U);
}

TEST(CoastalEndpointPolicy, LocalAccessNeverWaivesActualHazards) {
  const GeoPoint origin{53.34, -4.62};
  auto boundaries = BinaryCoastalMarginProvider(origin);
  boundaries.rejectZeroMargin = true;
  EXPECT_TRUE(coastalDepartureChordForbidden(
      origin, origin, destinationPoint(origin, 90.0, 0.25), 1.0,
      [&](GeoPoint a, GeoPoint b, double margin) {
        return boundaries.segmentForbidden(a, b, margin);
      }));
}

TEST(CoastalEndpointPolicy, LocalArrivalCannotWaiveTheOffshorePrefix) {
  const GeoPoint destination{53.34, -4.62};
  auto boundaries = BinaryCoastalMarginProvider(destination);
  const GeoPoint offshore = destinationPoint(destination, 90.0, 12.0);
  // Arrival uses the same partition backwards, restoring the callback's
  // original route direction. The offshore prefix must still be rejected.
  EXPECT_TRUE(coastalDepartureChordForbidden(
      destination, destination, offshore, 1.0,
      [&](GeoPoint a, GeoPoint b, double margin) {
        return boundaries.segmentForbidden(b, a, margin);
      }));
  EXPECT_GT(boundaries.fullChecks, 0U);
}

TEST(ModernNativeEngine, BinaryClearanceCannotValidateTwelveMilesOfCoastalEgress) {
  auto request = TestRequest();
  request.constraints.landSafetyMarginNm = 1.0;
  auto legs = ConstantEastwardLegs(request, 18);
  request.destination = legs.back().end;
  auto boundaries = std::make_shared<BinaryCoastalMarginProvider>(request.start);
  const auto validation = RouteValidator{}.validate(
      request, TestEnvironment(boundaries), ConstantSpeedPerformance{}, legs);
  EXPECT_FALSE(validation.passed);
  EXPECT_GT(boundaries->fullChecks, 0U);
  EXPECT_LT(validation.acceptedPrefixLegs, legs.size());
}

TEST(ModernNativeEngine, LocalBinaryEgressResumesFullMarginForOffshorePassage) {
  auto request = TestRequest();
  request.constraints.landSafetyMarginNm = 1.0;
  auto legs = ConstantEastwardLegs(request, 18);
  request.destination = legs.back().end;
  auto boundaries =
      std::make_shared<BinaryCoastalMarginProvider>(request.start, 0.5);
  const auto validation = RouteValidator{}.validate(
      request, TestEnvironment(boundaries), ConstantSpeedPerformance{}, legs);
  EXPECT_TRUE(validation.passed) << validation.failureReason;
  EXPECT_GT(boundaries->fullChecks, 0U);
}

TEST(ModernNativeEngine, LocalCoastalAccessStillRequiresThreeMetresDepth) {
  auto request = TestRequest();
  request.constraints.landSafetyMarginNm = 1.0;
  request.constraints.minimumDepthMetres = 3.0;
  auto legs = ConstantEastwardLegs(request, 1);
  request.destination = legs.back().end;
  auto boundaries =
      std::make_shared<BinaryCoastalMarginProvider>(request.start, 0.5);
  boundaries->depth = 2.0;
  const auto shallow = RouteValidator{}.validate(
      request, TestEnvironment(boundaries), ConstantSpeedPerformance{}, legs);
  EXPECT_FALSE(shallow.passed);
  EXPECT_NE(shallow.failureReason.find("depth"), std::string::npos);
  boundaries->depth = 3.0;
  const auto deep = RouteValidator{}.validate(
      request, TestEnvironment(boundaries), ConstantSpeedPerformance{}, legs);
  EXPECT_TRUE(deep.passed) << deep.failureReason;
}

TEST(ModernNativeEngine, DeliveredLongCoastalChordCannotBorrowDepartureWaiver) {
  auto request = TestRequest();
  request.constraints.landSafetyMarginNm = 1.0;
  auto legs = ConstantEastwardLegs(request, 18);
  RouteLeg chord = legs.front();
  chord.end = legs.back().end;
  chord.endTime = legs.back().endTime;
  request.destination = chord.end;
  auto boundaries = std::make_shared<BinaryCoastalMarginProvider>(request.start);
  const auto validation = RouteValidator{}.validate(
      request, TestEnvironment(boundaries), ConstantSpeedPerformance{},
      std::span<const RouteLeg>(&chord, 1));
  EXPECT_FALSE(validation.passed);
  EXPECT_EQ(validation.acceptedPrefixLegs, 0U);
  EXPECT_GT(boundaries->fullChecks, 0U);
}

class CoastalEngineClearance : public testing::TestWithParam<int> {};
TEST_P(CoastalEngineClearance, BinaryMarginCannotProduceCoastFollowingSuccess) {
  auto request = AlternativesRequest();
  request.constraints.landSafetyMarginNm = 1.0;
  request.limits.maximumGeneratedStates = 3000;
  request.limits.maximumRetainedStates = 1000;
  request.limits.maximumCoastalEndpointGeneratedStates = 500;
  request.options.retryStages = 1;
  auto boundaries = std::make_shared<BinaryCoastalMarginProvider>(request.start);
  auto environment = TestEnvironment(boundaries);
  environment.performance = std::make_shared<ConstantSpeedPerformance>();
  RoutingResult result;
  switch (GetParam()) {
    case 0: {
      original_routing::Options options;
      options.allowCoastalEndpointLeeway = true;
      result = original_routing::Engine{}.route(request, environment, options);
      break;
    }
    case 1:
      result = QuickRoutingEngine{}.route(request, environment).route;
      break;
    case 2:
      result = ProfessionalEngine{}.route(request, environment);
      break;
    case 3: {
      AlternativeRoutingOptions options;
      options.maximumGeneratedStates = 3000;
      result = AlternativeRoutingEngine{}.route(request, environment, options).route;
      break;
    }
    case 4:
      result = quick2_routing::Engine{}.route(request, environment).route;
      break;
  }
  EXPECT_FALSE(Successful(result.status)) << result.message;
  EXPECT_FALSE(result.validation.passed);
  EXPECT_GT(boundaries->fullChecks, 0U);
}
INSTANTIATE_TEST_SUITE_P(AllFiveSolvers, CoastalEngineClearance,
                        testing::Values(0, 1, 2, 3, 4));

}  // namespace

TEST(CoastalEndpointPolicy, BoundedAccessCanReachClearWaterAtOnePointSevenMiles) {
  const GeoPoint origin{53.34, -4.62};
  auto boundaries = BinaryCoastalMarginProvider(origin, 1.7);
  EXPECT_FALSE(coastalDepartureChordForbidden(
      origin, origin, destinationPoint(origin, 90.0, 2.5), 1.0,
      [&](GeoPoint a, GeoPoint b, double margin) {
        return boundaries.segmentForbidden(a, b, margin);
      }));
  EXPECT_GT(boundaries.zeroChecks, 0U);
  EXPECT_GT(boundaries.fullChecks, 0U);
}

TEST(ModernNativeEngine, BinaryDepartureEstablishesFullMarginAfterOnePointSevenMiles) {
  auto request = TestRequest();
  request.constraints.landSafetyMarginNm = 1.0;
  request.constraints.minimumDepthMetres = 3.0;
  auto legs = ConstantEastwardLegs(request, 18);
  request.destination = legs.back().end;
  auto boundaries =
      std::make_shared<BinaryCoastalMarginProvider>(request.start, 1.7);
  const auto validation = RouteValidator{}.validate(
      request, TestEnvironment(boundaries), ConstantSpeedPerformance{}, legs);
  EXPECT_TRUE(validation.passed) << validation.failureReason;
  EXPECT_GT(boundaries->fullChecks, 0U);
}

TEST(ModernNativeEngine, BinaryArrivalHasBoundedOnePointSevenMileIngress) {
  auto request = TestRequest();
  request.constraints.landSafetyMarginNm = 1.0;
  request.constraints.minimumDepthMetres = 3.0;
  auto legs = ConstantEastwardLegs(request, 18);
  request.destination = legs.back().end;
  // A final explicit connection contains the complete local arrival suffix.
  auto arrival = legs[15];
  arrival.end = legs.back().end;
  arrival.endTime = legs.back().endTime;
  legs.resize(15);
  legs.push_back(arrival);
  for (auto& leg : legs) leg.coastalDepartureEgress = false;
  auto boundaries =
      std::make_shared<BinaryCoastalMarginProvider>(request.destination, 1.7);
  const auto validation = RouteValidator{}.validate(
      request, TestEnvironment(boundaries), ConstantSpeedPerformance{}, legs);
  EXPECT_TRUE(validation.passed) << validation.failureReason;
  EXPECT_GT(boundaries->fullChecks, 0U);
}

TEST(CoastalEndpointPolicy, AccessCannotGrowPastTwoMilesWhenClearWaterIsFurtherAway) {
  const GeoPoint origin{53.34, -4.62};
  auto boundaries = BinaryCoastalMarginProvider(origin, 2.2);
  EXPECT_TRUE(coastalDepartureChordForbidden(
      origin, origin, destinationPoint(origin, 90.0, 3.0), 1.0,
      [&](GeoPoint a, GeoPoint b, double margin) {
        return boundaries.segmentForbidden(a, b, margin);
      }));
  EXPECT_GT(boundaries.fullChecks, 0U);
}

TEST(ModernNativeEngine, DisabledAnchoringCannotInventStationaryHold) {
  auto request = TestRequest();
  request.options.allowWaiting = false;
  request.options.useReverseRecovery = false;
  request.options.useGraphFallback = false;
  auto environment = TestEnvironment();
  environment.performance = std::make_shared<TimeGatePerformance>(
      request.departure + std::chrono::hours{1});
  const auto result = RoutingEngine{}.route(request, environment);
  EXPECT_FALSE(Successful(result.status));
  EXPECT_EQ(result.diagnostics.waitStates, 0U);
  EXPECT_TRUE(std::none_of(result.legs.begin(), result.legs.end(),
      [](const auto& leg) { return leg.stationaryWait; }));
}

namespace {
class WaveGapWeather final : public WeatherProvider {
public:
  enum Kind { None, Direct, Estimate, SpatialGap, TemporalGap, Excessive };
  explicit WaveGapWeather(Kind kind) : kind_(kind) {}
  ParameterCoverage windCoverage() const override { return {true, {}, {}, {-180,-90,180,90}, "wave-test"}; }
  ParameterCoverage currentCoverage() const override { return {}; }
  ParameterCoverage waveCoverage() const override { auto c=windCoverage(); c.available=kind_ != None; return c; }
  WindSample wind(GeoPoint, TimePoint) const override {
    WindSample w; w.available=true; w.velocity={0,-15};
    w.metadata.source=EnvironmentalSource::GribForecast; return w;
  }
  CurrentSample current(GeoPoint, TimePoint) const override { return {}; }
  WaveSample waves(GeoPoint p, TimePoint t) const override {
    if (kind_ == None || (kind_ == SpatialGap && p.longitude > 0.025) ||
        (kind_ == TemporalGap && t > TestTime()+std::chrono::minutes{15})) return {};
    WaveSample w; w.available=true; w.significantHeightMetres=kind_==Excessive ? 4 : 1;
    w.periodSeconds=std::numeric_limits<double>::quiet_NaN();
    w.directionFromDegrees=std::numeric_limits<double>::quiet_NaN();
    w.nearbyHeightEstimate=kind_==Estimate;
    w.metadata.source=EnvironmentalSource::GribForecast; return w;
  }
  std::string identity() const override { return "wave-test"; }
private: Kind kind_;
};
RoutingRequest WaveRequest(bool required) {
  auto r=TestRequest(); r.start={0,0}; r.destination={0,0.05};
  r.environment.useCurrent=false; r.environment.useWaves=true;
  r.environment.missingWaves=required ? MissingWavePolicy::RequireExplicitAcknowledgement : MissingWavePolicy::AllowWithWarning;
  r.environment.missingWavesAcknowledged=!required;
  r.constraints.maximumWaveHeightMetres=2;
  r.options.allowWaiting=false; r.options.timeStep=std::chrono::minutes{10};
  r.options.destinationToleranceNm=.02;
  r.limits.maximumRouteDuration=std::chrono::hours{2}; return r;
}

class StandardCoastalWaveCoverage : public testing::Test {
 protected:
  using Source = EnvironmentalSource;

  RoutingResult ValidatedArrival(Duration elapsed, Duration missing,
                                 GeoPoint loss) const {
    RoutingResult route;
    route.status = RoutingStatus::Complete;
    route.metrics.elapsed = elapsed;
    auto& leg = route.legs.emplace_back();
    leg.start = request.start;
    leg.end = request.destination;
    leg.startTime = request.departure;
    leg.endTime = request.departure + elapsed;
    route.validation.passed = true;
    route.validation.environment.missingWaveDuration = missing;
    route.validation.sourceTransitions = {
        {EnvironmentalVariable::Waves, Source::Missing, Source::GribForecast,
         request.start, request.departure + Duration{150}, TransitionReason::InitialSource},
        {EnvironmentalVariable::Waves, Source::GribForecast, Source::Missing,
         loss, leg.endTime - missing + Duration{30}, TransitionReason::ParameterUnavailable},
    };
    return route;
  }

  bool Prefer() const {
    return weather_routing::native::PreferStandardWithEquivalentTerminalWaveGap(
        request, spatialGap, candidate, baseline);
  }

  RoutingRequest request = WaveRequest(false);
  WaveGapWeather spatialGap{WaveGapWeather::SpatialGap};
  RoutingResult baseline = ValidatedArrival(std::chrono::hours{3}, Duration{200}, {0, .046});
  RoutingResult candidate = ValidatedArrival(std::chrono::hours{2}, Duration{205}, {0, .0465});
};

TEST_F(StandardCoastalWaveCoverage, AcceptsCloseTerminalWaveLossWithSmallExtraExposure) {
  EXPECT_TRUE(Prefer());
  const WaveGapWeather covered{WaveGapWeather::Direct};
  EXPECT_FALSE(weather_routing::native::PreferStandardWithEquivalentTerminalWaveGap(
      request, covered, candidate, baseline));
}

TEST_F(StandardCoastalWaveCoverage, RejectsNewGapsAndLargerGapsAtTheSamePlace) {
  const auto before = candidate;
  baseline.validation.environment.missingWaveDuration = Duration::zero();
  EXPECT_FALSE(Prefer());
  baseline.validation.environment.missingWaveDuration = Duration{200};
  candidate.validation.environment.missingWaveDuration = Duration{216};
  EXPECT_FALSE(Prefer());
  candidate = before;
  auto loss = candidate.validation.sourceTransitions.back();
  candidate.validation.sourceTransitions.back().time -= std::chrono::minutes{30};
  EXPECT_FALSE(Prefer());
  candidate.validation.sourceTransitions.push_back({
      EnvironmentalVariable::Waves, Source::Missing, Source::GribForecast,
      {0, .040}, loss.time - std::chrono::minutes{10}});
  candidate.validation.sourceTransitions.push_back(loss);
  EXPECT_FALSE(Prefer());
  candidate = before;
  candidate.validation.sourceTransitions.back().position = {.003, .046};
  EXPECT_FALSE(Prefer());
}

TEST_F(StandardCoastalWaveCoverage, PreservesValidationAndOtherCoverageRequirements) {
  request.environment.missingWaves = MissingWavePolicy::RequireExplicitAcknowledgement;
  EXPECT_FALSE(Prefer());
  request.environment.missingWaves = MissingWavePolicy::AllowWithWarning;
  candidate.validation.passed = false;
  EXPECT_FALSE(Prefer());
  candidate.validation.passed = true;

  auto& usage = candidate.validation.environment;
  usage.currentAssumedZeroDuration = Duration{1};
  EXPECT_FALSE(Prefer());
  usage.currentAssumedZeroDuration = Duration::zero();
  usage.climatologyWindDuration = Duration{1};
  EXPECT_FALSE(Prefer());
  usage.climatologyWindDuration = Duration::zero();
  usage.estimatedWaveDuration = Duration{1};
  EXPECT_FALSE(Prefer());
}

RoutingResult WaveRoute(int engine, WaveGapWeather::Kind kind, bool required) {
  auto r=WaveRequest(required); auto e=TestEnvironment();
  e.grib=std::make_shared<WaveGapWeather>(kind);
  e.performance=std::make_shared<PolarPerformanceModel>(r.vessel);
  if (engine==0) return original_routing::Engine{}.route(r,e);
  if (engine==1) return QuickRoutingEngine{}.route(r,e).route;
  if (engine==3) return quick2_routing::Engine{}.route(r,e).route;
  return RoutingEngine{}.route(r,e);
}
TEST(WaveCoveragePolicy, EveryEngineAllowsUnknownWithWarningOrRejectsWhenRequired) {
  for (int engine=0; engine<4; ++engine) for (auto kind : {WaveGapWeather::None, WaveGapWeather::SpatialGap, WaveGapWeather::TemporalGap}) {
    SCOPED_TRACE(std::to_string(engine)+"/"+std::to_string(kind));
    const auto allowed=WaveRoute(engine,kind,false);
    ASSERT_TRUE(Successful(allowed.status)) << allowed.message;
    EXPECT_GT(allowed.validation.environment.missingWaveDuration.count(),0);
    const auto required=WaveRoute(engine,kind,true);
    EXPECT_FALSE(Successful(required.status));
  }
}
TEST(WaveCoveragePolicy, EveryEngineEnforcesCeilingAndRecordsLocalEstimates) {
  for (int engine=0; engine<3; ++engine) {
    SCOPED_TRACE(engine);
    const auto direct=WaveRoute(engine,WaveGapWeather::Direct,true);
    ASSERT_TRUE(Successful(direct.status)) << direct.message;
    EXPECT_EQ(direct.validation.environment.missingWaveDuration.count(),0);
    EXPECT_EQ(direct.validation.environment.estimatedWaveDuration.count(),0);
    const auto estimated=WaveRoute(engine,WaveGapWeather::Estimate,true);
    ASSERT_TRUE(Successful(estimated.status)) << estimated.message;
    EXPECT_GT(estimated.validation.environment.estimatedWaveDuration.count(),0);
    EXPECT_FALSE(Successful(WaveRoute(engine,WaveGapWeather::Excessive,false).status));
  }
}
}
TEST(WaveCoveragePolicy, RequireCoverageStillAppliesWithoutHeightCeiling) {
  auto r=WaveRequest(true); r.constraints.maximumWaveHeightMetres.reset();
  auto e=TestEnvironment(); e.grib=std::make_shared<WaveGapWeather>(WaveGapWeather::None);
  e.performance=std::make_shared<PolarPerformanceModel>(r.vessel);
  EXPECT_EQ(original_routing::Engine{}.route(r,e).status, RoutingStatus::WaveDataRequired);
  EXPECT_EQ(QuickRoutingEngine{}.route(r,e).route.status, RoutingStatus::WaveDataRequired);
  EXPECT_EQ(RoutingEngine{}.route(r,e).status, RoutingStatus::WaveDataRequired);
}

TEST(LiveRoutingPreview, DemandCadenceBoundsAndObserverFailuresAreIsolated) {
  RoutingRequest request;
  request.previewPhase = 7;
  bool wanted = false;
  unsigned built = 0, delivered = 0;
  request.previewWanted = [&] { return wanted; };
  request.preview = [&](auto view) {
    ++delivered;
    EXPECT_EQ(view->phase, 7U);
    EXPECT_LE(view->path.size(), 256U);
    std::size_t points = view->frontier.size();
    for (const auto& c : view->contours) points += c.points.size();
    EXPECT_LE(points, 256U);
  };
  RoutingPreviewPublisher publisher(request, std::chrono::hours{1});
  auto build = [&] {
    ++built;
    RoutingPreview view;
    view.frontier.resize(600);
    view.path.resize(600);
    return view;
  };
  publisher.publish(build);
  EXPECT_EQ(built, 0U);
  wanted = true;
  publisher.publish(build);
  publisher.publish(build);
  EXPECT_EQ(built, 1U);
  EXPECT_EQ(delivered, 1U);
  request.preview = [](auto) { throw std::runtime_error("display unavailable"); };
  RoutingPreviewPublisher failing(request, std::chrono::milliseconds{0});
  EXPECT_NO_THROW(failing.publish(build));
  EXPECT_NO_THROW(failing.publish([]() -> RoutingPreview { throw std::bad_alloc{}; }));
}

TEST(LiveRoutingPreview, AllFourEnginesPreserveRouteAndSearchWork) {
  for (int engine = 0; engine < 4; ++engine) {
    SCOPED_TRACE(engine);
    auto request = TestRequest();
    request.destination = {53.34, -4.1};
    request.options.useGraphFallback = false;
    auto environment = TestEnvironment();
    environment.performance = std::make_shared<PolarPerformanceModel>(request.vessel);
    const auto solve = [&](const RoutingRequest& r) {
      if (engine == 0) return original_routing::Engine{}.route(r, environment);
      if (engine == 1) return QuickRoutingEngine{}.route(r, environment).route;
      if (engine == 2) return AlternativeRoutingEngine{}.route(r, environment).route;
      return RoutingEngine{}.route(r, environment);
    };
    const auto baseline = solve(request);
    ASSERT_EQ(baseline.status, RoutingStatus::Complete) << baseline.message;
    unsigned frames = 0;
    request.previewWanted = [] { return true; };
    request.preview = [&](auto frame) {
      ++frames;
      EXPECT_LE(frame->path.size(), 256U);
      EXPECT_FALSE(frame->path.empty());
      std::size_t points = frame->frontier.size();
      for (const auto& c : frame->contours) points += c.points.size();
      EXPECT_LE(points, 256U);
    };
    const auto observed = solve(request);
    EXPECT_GT(frames, 0U);
    ASSERT_EQ(observed.status, baseline.status);
    EXPECT_EQ(observed.validation.passed, baseline.validation.passed);
    EXPECT_EQ(observed.metrics.elapsed.count(), baseline.metrics.elapsed.count());
    EXPECT_EQ(observed.diagnostics.generatedStates, baseline.diagnostics.generatedStates);
    EXPECT_EQ(observed.diagnostics.weatherSamples, baseline.diagnostics.weatherSamples);
    EXPECT_EQ(observed.diagnostics.landChecks, baseline.diagnostics.landChecks);
    ASSERT_EQ(observed.legs.size(), baseline.legs.size());
    for (std::size_t i = 0; i < observed.legs.size(); ++i) {
      EXPECT_EQ(observed.legs[i].start, baseline.legs[i].start);
      EXPECT_EQ(observed.legs[i].end, baseline.legs[i].end);
      EXPECT_EQ(observed.legs[i].startTime.time_since_epoch().count(), baseline.legs[i].startTime.time_since_epoch().count());
      EXPECT_EQ(observed.legs[i].endTime.time_since_epoch().count(), baseline.legs[i].endTime.time_since_epoch().count());
    }
  }
}

TEST(LiveRoutingPreview, DISABLED_OceanTimingComparison) {
  for (int engine = 0; engine < 4; ++engine) {
    auto request = TestRequest();
    request.start = {0, -30}; request.destination = {0, -10};
    request.options.timeStep = std::chrono::hours{3};
    request.options.minimumTimeStep = std::chrono::hours{1};
    request.options.useGraphFallback = false;
    request.options.useReverseRecovery = false;
    request.limits.maximumRouteDuration = std::chrono::hours{600};
    auto environment = TestEnvironment();
    environment.performance = std::make_shared<PolarPerformanceModel>(request.vessel);
    UniformWeatherProvider::Configuration weather;
    weather.windTowardKnots = Vector2{0, -15};
    environment.grib = std::make_shared<UniformWeatherProvider>(weather);
    for (unsigned run = 0; run < 6; ++run) {
      const bool enabled = run % 2 != 0;
      unsigned frames = 0;
      std::shared_ptr<const RoutingPreview> latest;
      request.preview = enabled ? RoutingPreviewCallback([&](auto view) {
        latest = std::move(view); ++frames;
      }) : RoutingPreviewCallback{};
      const auto started = std::chrono::steady_clock::now();
      RoutingResult result;
      if (engine == 0) result = original_routing::Engine{}.route(request, environment);
      else if (engine == 1) result = QuickRoutingEngine{}.route(request, environment).route;
      else if (engine == 2) result = AlternativeRoutingEngine{}.route(request, environment).route;
      else result = RoutingEngine{}.route(request, environment);
      const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
      std::printf("WR_PREVIEW_BENCH engine=%d preview=%d run=%u seconds=%.6f frames=%u status=%s generated=%llu weather=%llu land=%llu\n",
          engine, enabled, run, seconds, frames, toString(result.status).c_str(),
          static_cast<unsigned long long>(result.diagnostics.generatedStates),
          static_cast<unsigned long long>(result.diagnostics.weatherSamples),
          static_cast<unsigned long long>(result.diagnostics.landChecks));
      std::fflush(stdout);
    }
  }
}
