// SPDX-License-Identifier: GPL-3.0-or-later
#include <gtest/gtest.h>
#include <cmath>
#include "RouteDiagnostics.h"
#include "engine/native/DepartureCoursePreflight.h"

namespace {
namespace wr = supercpn::weather_routing;
using weather_routing::DiagnosticSeverity;
using weather_routing::RouteDiagnosticReport;
const weather_routing::RouteDiagnostic* Find(
    const RouteDiagnosticReport& report, const std::string& code) {
  for (const auto& item : report.items) if (item.code == code) return &item;
  return nullptr;
}
wr::RoutingResult Completed() {
  wr::RoutingResult result;
  result.status = wr::RoutingStatus::Complete;
  result.validation.passed = true;
  result.metrics.elapsed = wr::Duration{10800};
  for (int n = 0; n < 3; ++n) {
    wr::RouteLeg leg;
    leg.start = {48.0 + n * .1, -125};
    leg.end = {48.0 + (n + 1) * .1, -125};
    leg.startTime = wr::TimePoint{wr::Duration{1782367200 + n * 3600}};
    leg.endTime = leg.startTime + wr::Duration{3600};
    leg.windSource.source = wr::EnvironmentalSource::GribForecast;
    leg.currentSource.source = wr::EnvironmentalSource::NoDataAssumedZero;
    leg.currentSource.datasetIdentity = "current-disabled";
    leg.waves.available = true;
    result.legs.push_back(leg);
  }
  return result;
}
wr::ParameterCoverage Forecast() {
  return {true, {}, {}, {-158, 21, -126, 49}, "Pacific forecast"};
}

class StraightWaterExit final : public wr::LandAndBoundaryProvider {
public:
  explicit StraightWaterExit(double heading) : heading_(heading) {}
  bool pointForbidden(wr::GeoPoint) const override { return false; }
  bool segmentForbidden(wr::GeoPoint start, wr::GeoPoint end,
                        double) const override {
    return std::abs(wr::angularDifferenceDegrees(
        wr::initialBearingDegrees(start, end), heading_)) > 10.0;
  }
  double distanceToForbiddenNm(wr::GeoPoint) const override { return 1.0; }
  std::string identity() const override { return "test channel"; }

private:
  double heading_;
};
}  // namespace

TEST(RouteDiagnostics, DepartureAdvisoryRequiresClearDirectionsOutsideTheLimit) {
  using weather_routing::native::DepartureCourseMayBlockExit;
  wr::RoutingRequest request;
  request.start = {0, 0};
  request.destination = {2, 0};
  const auto northward = [&](wr::GeoPoint point) {
    return std::abs(wr::angularDifferenceDegrees(
        wr::initialBearingDegrees(request.start, point), 0)) <= 90.0;
  };
  EXPECT_TRUE(DepartureCourseMayBlockExit(request, StraightWaterExit(180), northward));
  EXPECT_FALSE(DepartureCourseMayBlockExit(request, StraightWaterExit(45), northward));
  EXPECT_FALSE(DepartureCourseMayBlockExit(request, StraightWaterExit(0), northward));
  EXPECT_FALSE(DepartureCourseMayBlockExit(
      request, StraightWaterExit(180), [](wr::GeoPoint) { return true; }));
}

TEST(RouteDiagnostics, LiveSnapshotRefreshKeepsSetupAndReplacesOldProgress) {
  RouteDiagnosticReport report;
  report.context = "Named endpoints, coordinates and configured settings";
  report.Add({"setup.note", DiagnosticSeverity::Notice, "Setup retained"});
  weather_routing::AppendLiveWorkerProgress(report, "Quick2: Forward isochrone", "10 states");
  weather_routing::AppendLiveWorkerProgress(report, "Professional: Graph recovery", "900 states; 20 NM remaining");
  EXPECT_NE(report.Text().Find("Setup retained"), wxNOT_FOUND);
  EXPECT_NE(report.Text().Find("Calculation is still running"), wxNOT_FOUND);
  EXPECT_NE(report.Text().Find("900 states; 20 NM remaining"), wxNOT_FOUND);
  EXPECT_EQ(report.Text().Find("10 states"), wxNOT_FOUND);
  EXPECT_FALSE(report.hasResult);
  EXPECT_FALSE(report.complete);
  EXPECT_FALSE(report.cancelled);
  EXPECT_EQ(report.items.size(), 2U);
}

TEST(RouteDiagnostics, EngineOutcomesDistinguishAnArrivalFromAProvisionalApproach) {
  auto result = Completed();
  result.metrics.distanceNm = 43.5;
  auto text = weather_routing::EngineOutcomeText("Quick2", result);
  EXPECT_NE(text.Find("Validated arrival"), wxNOT_FOUND);
  EXPECT_NE(text.Find("43.5 NM"), wxNOT_FOUND);

  result.validation.passed = false;
  result.diagnostics.closestApproachNm = 3.1;
  result.message = "Could not connect to the destination";
  text = weather_routing::EngineOutcomeText("Alternative", result);
  EXPECT_EQ(text.Find("Validated arrival"), wxNOT_FOUND);
  EXPECT_NE(text.Find("3.1 NM remaining"), wxNOT_FOUND);
  EXPECT_NE(text.Find("Could not connect to the destination"), wxNOT_FOUND);
}

TEST(RouteDiagnostics, RickGetsSelectionAndProviderCauseRatherThanGenericWind) {
  const auto report = weather_routing::CheckWindSourceSelection(false, true, false);
  ASSERT_TRUE(report.HasErrors());
  const auto* cause = Find(report, "setup.wind_source");
  ASSERT_NE(cause, nullptr);
  EXPECT_NE(cause->detail.Find("GRIB is not selected"), wxNOT_FOUND);
  EXPECT_NE(cause->detail.Find("provider is unavailable"), wxNOT_FOUND);
  EXPECT_NE(cause->action.Find("Data Source"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, DeliberatelyDisabledSourcesAndAvailableClimatologyDiffer) {
  EXPECT_TRUE(weather_routing::CheckWindSourceSelection(false, false, false).HasErrors());
  EXPECT_FALSE(weather_routing::CheckWindSourceSelection(false, true, true).HasErrors());
  EXPECT_FALSE(weather_routing::CheckWindSourceSelection(true, false, false).HasErrors());
  const auto report = weather_routing::CheckWindSourceSelection(true, true, false);
  EXPECT_FALSE(report.HasErrors());
  EXPECT_EQ(report.Count(DiagnosticSeverity::Warning), 1U);
}
TEST(RouteDiagnostics, PierreDepartureCoverageIsSeparateFromDestinationProblem) {
  const auto report = weather_routing::CheckForecastWindCoverage(
      Forecast(), {48.433333, -124.75}, {21.3, -157.866667},
      wr::TimePoint{wr::Duration{1782367200}}, false);
  EXPECT_TRUE(report.HasErrors());
  const auto* cause = Find(report, "coverage.start_outside_wind");
  ASSERT_NE(cause, nullptr);
  EXPECT_NE(cause->detail.Find("-124.75000"), wxNOT_FOUND);
  EXPECT_NE(cause->detail.Find("-126.00000"), wxNOT_FOUND);
  EXPECT_EQ(Find(report, "coverage.destination_outside_wind"), nullptr);
}
TEST(RouteDiagnostics, AvailablePermittedFallbackMakesCoverageGapWarning) {
  const auto report = weather_routing::CheckForecastWindCoverage(
      Forecast(), {48.4, -124.75}, {21.3, -157.8}, {}, true);
  EXPECT_FALSE(report.HasErrors());
  EXPECT_EQ(report.Count(DiagnosticSeverity::Warning), 1U);
  ASSERT_NE(Find(report, "coverage.start_outside_wind"), nullptr);
}
TEST(RouteDiagnostics, UnknownForecastRangeNeverBecomesInventedEndTime) {
  const auto report = weather_routing::CheckForecastWindCoverage(
      Forecast(), {48, -127}, {22, -157}, {}, false);
  EXPECT_FALSE(report.HasErrors());
  ASSERT_NE(Find(report, "coverage.time_unknown"), nullptr);
  EXPECT_EQ(Find(report, "coverage.forecast_end"), nullptr);
}

TEST(RouteDiagnostics, ConfirmedExpiryExplainsMissingDepartureFrame) {
  auto coverage = Forecast();
  coverage.available = false;
  coverage.ends = wr::TimePoint{wr::Duration{1782367200}};
  const auto departure = *coverage.ends + wr::Duration{3600};
  const auto report = weather_routing::CheckForecastWindCoverage(
      coverage, {25, -140}, {30, -145}, departure, false);
  EXPECT_EQ(report.Summary(), "Departure is after the GRIB wind forecast ends");
  const auto* expiry = Find(report, "coverage.departure_time");
  ASSERT_NE(expiry, nullptr);
  EXPECT_NE(expiry->detail.Find(weather_routing::DiagnosticTimeUtc(*coverage.ends)),
            wxNOT_FOUND);
  EXPECT_EQ(Find(report, "coverage.wind_unavailable"), nullptr);
}
TEST(RouteDiagnostics, ForecastMetadataChecksDepartureAndReportsKnownEnd) {
  auto coverage = Forecast();
  coverage.begins = wr::TimePoint{wr::Duration{1000}};
  coverage.ends = wr::TimePoint{wr::Duration{2000}};
  const auto report = weather_routing::CheckForecastWindCoverage(
      coverage, {48, -127}, {22, -157}, wr::TimePoint{wr::Duration{2100}}, false);
  EXPECT_NE(Find(report, "coverage.departure_time"), nullptr);
  EXPECT_NE(Find(report, "coverage.forecast_end"), nullptr);
  EXPECT_EQ(Find(report, "coverage.time_unknown"), nullptr);
}
TEST(RouteDiagnostics, CoverageCrossingDatelineNormalizesLongitudes) {
  auto coverage = Forecast();
  coverage.area = {170, -30, -170, 30};
  EXPECT_FALSE(weather_routing::CheckForecastWindCoverage(
      coverage, {0, 175}, {0, 185}, {}, false).HasErrors());
  EXPECT_TRUE(weather_routing::CheckForecastWindCoverage(
      coverage, {0, 175}, {0, -150}, {}, false).HasErrors());
}
TEST(RouteDiagnostics, CancelledReportRetainsLabelledSampleWithoutClaimingTotals) {
  wr::RoutingResult result;
  result.status = wr::RoutingStatus::Cancelled;
  result.diagnostics.generatedStates = 123;
  auto report = weather_routing::DescribeRoutingResult(result);
  weather_routing::AppendCancelledWorkerProgress(report, "Quick2: Forward isochrone",
      "500 states generated, 20 retained");
  EXPECT_NE(report.Text().Find("Reported generated states: 123"), wxNOT_FOUND);
  EXPECT_NE(report.Text().Find("sampled; not an operation total"), wxNOT_FOUND);
  EXPECT_NE(report.Text().Find("500 states generated"), wxNOT_FOUND);
  weather_routing::RouteDiagnosticReport complete;
  complete.hasResult = complete.complete = true;
  const auto before = complete.Text();
  weather_routing::AppendCancelledWorkerProgress(complete, "stale stage", "stale counters");
  EXPECT_EQ(complete.Text(), before);
}

TEST(RouteDiagnostics, MissingFrameDoesNotInventMissingParameterOrFileCause) {
  const auto report = weather_routing::CheckForecastWindCoverage({}, {1,2}, {3,4}, {}, false);
  const auto* cause = Find(report, "coverage.wind_unavailable");
  ASSERT_NE(cause, nullptr);
  EXPECT_NE(cause->detail.Find("does not identify"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, MissingDepartureWindExplainsWhetherClimatologyCanBeTried) {
  const auto required = weather_routing::CheckForecastWindCoverage(
      {}, {55.45, -7.2}, {55.45, -7.4}, {}, false);
  const auto fallback = weather_routing::CheckForecastWindCoverage(
      {}, {55.45, -7.2}, {55.45, -7.4}, {}, true);
  ASSERT_TRUE(required.HasErrors());
  ASSERT_FALSE(fallback.HasErrors());
  const auto* requiredWind = Find(required, "coverage.wind_unavailable");
  const auto* fallbackWind = Find(fallback, "coverage.wind_unavailable");
  ASSERT_NE(requiredWind, nullptr);
  ASSERT_NE(fallbackWind, nullptr);
  EXPECT_NE(requiredWind->detail.Find("unsupported packing"), wxNOT_FOUND);
  EXPECT_EQ(requiredWind->action.Find("try Climatology"), wxNOT_FOUND);
  EXPECT_NE(fallbackWind->action.Find("try Climatology"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, CompleteForecastRouteHasNoFalseFallbackOrZeroCurrentWarning) {
  const auto report = weather_routing::DescribeRoutingResult(Completed());
  EXPECT_TRUE(report.complete);
  EXPECT_EQ(report.Count(DiagnosticSeverity::Warning), 0U);
  EXPECT_EQ(Find(report, "usage.climatology_wind"), nullptr);
  EXPECT_EQ(Find(report, "usage.zero_current"), nullptr);
}
TEST(RouteDiagnostics, ActualClimatologyIntervalsKeepDurationAndDoNotBridgeGaps) {
  auto result = Completed();
  result.legs[0].windSource.source = wr::EnvironmentalSource::Climatology;
  result.legs[2].windSource.source = wr::EnvironmentalSource::Climatology;
  const auto report = weather_routing::DescribeRoutingResult(result);
  const auto* warning = Find(report, "usage.climatology_wind");
  ASSERT_NE(warning, nullptr);
  EXPECT_NE(warning->detail.Find("2 h 00 min"), wxNOT_FOUND);
  EXPECT_NE(warning->detail.Find("66.7%"), wxNOT_FOUND);
  EXPECT_NE(warning->detail.Find("06:00:00"), wxNOT_FOUND);
  EXPECT_NE(warning->detail.Find("08:00:00"), wxNOT_FOUND);
  EXPECT_NE(warning->detail.Find("09:00:00"), wxNOT_FOUND);
  EXPECT_NE(warning->action.Find("historical"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, ReportsValidatedFallbackEvenWhenEveryLegStartsInGrib) {
  auto result = Completed();
  result.validation.environment.gribWindDuration = wr::Duration{7200};
  result.validation.environment.climatologyWindDuration = wr::Duration{3600};
  wr::EnvironmentalSourceTransition change;
  change.variable = wr::EnvironmentalVariable::Wind;
  change.previousSource = wr::EnvironmentalSource::GribForecast;
  change.newSource = wr::EnvironmentalSource::Climatology;
  change.time = result.legs.back().startTime;
  change.position = result.legs.back().start;
  result.validation.sourceTransitions.push_back(change);
  auto report = weather_routing::DescribeRoutingResult(result);
  const auto* warning = Find(report,"usage.climatology_wind");
  ASSERT_NE(warning,nullptr);
  EXPECT_NE(warning->detail.Find("1 h 00 min"),wxNOT_FOUND);
  EXPECT_NE(warning->detail.Find("33.3%"),wxNOT_FOUND);
  EXPECT_NE(warning->detail.Find("Source change recorded"),wxNOT_FOUND);
  result.legs.front().windSource.source = wr::EnvironmentalSource::Climatology;
  result.validation.environment.gribWindDuration = wr::Duration{10800};
  result.validation.environment.climatologyWindDuration = wr::Duration{};
  EXPECT_EQ(Find(weather_routing::DescribeRoutingResult(result),"usage.climatology_wind"),nullptr);
}
TEST(RouteDiagnostics, ReportsWindGridExitReentryAndExpirySeparately) {
  const auto grib = wr::EnvironmentalSource::GribForecast;
  const auto climo = wr::EnvironmentalSource::Climatology;
  const auto outside = wr::TransitionReason::GeographicCoverageEnded;
  const auto restored = wr::TransitionReason::HigherPrioritySourceRestored;
  const auto ended = wr::TransitionReason::TemporalCoverageEnded;
  auto result = Completed();
  auto& usage = result.validation.environment;
  usage.gribWindDuration = std::chrono::hours{1};
  usage.climatologyWindDuration = std::chrono::hours{2};
  usage.climatologyWindGapDuration = std::chrono::minutes{30};
  usage.climatologyWindAfterForecastDuration = std::chrono::minutes{90};
  const auto& leg = result.legs.front();
  result.validation.sourceTransitions = {
      {wr::EnvironmentalVariable::Wind, grib, climo, leg.start,
       leg.startTime + std::chrono::minutes{10}, outside},
      {wr::EnvironmentalVariable::Wind, climo, grib, leg.end,
       leg.startTime + std::chrono::minutes{40}, restored, false, outside},
      {wr::EnvironmentalVariable::Wind, grib, climo, result.legs.back().start,
       leg.startTime + std::chrono::minutes{90}, ended}};
  const auto report = weather_routing::DescribeRoutingResult(result);
  const auto* gap = Find(report, "usage.climatology_wind_gap");
  ASSERT_NE(gap, nullptr);
  EXPECT_TRUE(gap->detail.Contains("30 min"));
  EXPECT_TRUE(gap->detail.Contains("Outside GRIB wind coverage"));
  EXPECT_TRUE(gap->detail.Contains("Re-entered GRIB wind coverage"));
  EXPECT_FALSE(gap->detail.Contains("after forecast end"));
  const auto* expired = Find(report, "usage.climatology_wind_after_forecast");
  ASSERT_NE(expired, nullptr);
  EXPECT_TRUE(expired->detail.Contains("1 h 30 min"));
  EXPECT_TRUE(expired->detail.Contains("after forecast end"));
  EXPECT_FALSE(expired->detail.Contains("Re-entered"));
  EXPECT_EQ(Find(report, "usage.climatology_wind"), nullptr);
}

TEST(RouteDiagnostics, StrictWindCoverageAllowsLaterArrivalOutsideTheGrid) {
  const auto departure = wr::TimePoint{std::chrono::hours{24}};
  const wr::GeoPoint inside{30, -140};
  const wr::GeoPoint outside{30, -160};
  auto coverage = Forecast();
  coverage.ends = departure + std::chrono::hours{24};
  const auto check = [&](wr::GeoPoint start, wr::GeoPoint end) {
    return weather_routing::CheckForecastWindCoverage(coverage, start, end, departure,
                                                      true, false);
  };
  EXPECT_TRUE(check(outside, inside).HasErrors());
  EXPECT_FALSE(check(inside, outside).HasErrors());
  coverage.available = false;
  coverage.ends = departure;
  EXPECT_TRUE(check(outside, inside).HasErrors());
  coverage.ends = departure - std::chrono::seconds{1};
  EXPECT_FALSE(check(outside, inside).HasErrors());
}

TEST(RouteDiagnostics, ReportsValidatedCurrentAndWaveChangesInsideLegs) {
  auto result=Completed();
  for(auto& leg:result.legs) {
    leg.currentSource.source=wr::EnvironmentalSource::GribForecast;
    leg.currentSource.datasetIdentity="forecast";
  }
  result.validation.environment.gribCurrentDuration=wr::Duration{7200};
  result.validation.environment.currentAssumedZeroDuration=wr::Duration{3600};
  result.validation.environment.gribWaveDuration=wr::Duration{7200};
  result.validation.environment.missingWaveDuration=wr::Duration{3600};
  auto report=weather_routing::DescribeRoutingResult(result);
  ASSERT_NE(Find(report,"usage.zero_current"),nullptr);
  EXPECT_NE(Find(report,"usage.zero_current")->detail.Find("1 h 00 min"),wxNOT_FOUND);
  ASSERT_NE(Find(report,"usage.missing_waves"),nullptr);
  result.validation.environment.currentAssumedZeroDuration=wr::Duration{};
  result.validation.environment.xtdCurrentDuration=wr::Duration{3600};
  report=weather_routing::DescribeRoutingResult(result);
  ASSERT_NE(Find(report,"usage.alternative_current"),nullptr);
  EXPECT_EQ(Find(report,"usage.zero_current"),nullptr);
}
TEST(RouteDiagnostics, MissingCurrentIsDifferentFromDisabledOrModelledZero) {
  auto result = Completed();
  result.legs[1].currentSource.datasetIdentity = "explicit-zero-current";
  result.legs[2].currentSource.source = wr::EnvironmentalSource::GribForecast;
  const auto report = weather_routing::DescribeRoutingResult(result);
  ASSERT_NE(Find(report, "usage.zero_current"), nullptr);
  EXPECT_NE(Find(report, "usage.zero_current")->detail.Find("1 h 00 min"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, MissingWavesAreUnknownAndLimitNotChecked) {
  auto result = Completed();
  result.legs[0].waves.available = false;
  const auto report = weather_routing::DescribeRoutingResult(result);
  const auto* warning = Find(report, "usage.missing_waves");
  ASSERT_NE(warning, nullptr);
  EXPECT_NE(warning->action.Find("could not be checked"), wxNOT_FOUND);
  EXPECT_NE(warning->detail.Find("33.3%"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, EstimatesAndWaitingRemainWarningsOnSuccessfulRoute) {
  auto result = Completed();
  result.legs[1].waves.nearbyHeightEstimate = true;
  result.legs[2].stationaryWait = true;
  result.warnings.push_back({wr::RoutingWarningCode::EstimatedPolar, "estimated profile"});
  result.warnings.push_back({wr::RoutingWarningCode::CoastalEndpointLeeway, "destination"});
  const auto report = weather_routing::DescribeRoutingResult(result);
  EXPECT_TRUE(report.complete);
  EXPECT_NE(Find(report, "usage.estimated_waves"), nullptr);
  EXPECT_NE(Find(report, "usage.waiting"), nullptr);
  EXPECT_EQ(report.Count(DiagnosticSeverity::Warning), 4U);
}
TEST(RouteDiagnostics, SuccessfulSearchPruningIsNoticeRatherThanFailedRoute) {
  auto result = Completed();
  result.warnings.push_back({wr::RoutingWarningCode::SearchPruned, "bounded"});
  const auto report = weather_routing::DescribeRoutingResult(result);
  EXPECT_TRUE(report.complete);
  EXPECT_FALSE(report.HasErrors());
  EXPECT_EQ(report.Count(DiagnosticSeverity::Notice), 1U);
}
TEST(RouteDiagnostics, EveryRequiredActionSurvivesPreflightWithDepthNamedCorrectly) {
  wr::RoutingResult result;
  result.status = wr::RoutingStatus::InvalidPolar;
  result.preflight.emplace();
  result.preflight->requiredActions = {wr::RequiredUserAction::LoadSailingPolar,
      wr::RequiredUserAction::LoadWeatherGrib, wr::RequiredUserAction::LoadDepthData};
  const auto report = weather_routing::DescribeRoutingResult(result);
  EXPECT_EQ(report.Count(DiagnosticSeverity::Error), 3U);
  EXPECT_NE(report.Text().Find("charted depth"), wxNOT_FOUND);
  EXPECT_NE(report.Text().Find("polar"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, FailedAttemptsStayVisibleAlongsideSuccessfulWinner) {
  auto result = Completed();
  result.attemptFailures.push_back({"Quick", wr::RoutingStatus::CurrentDataRequired, "current unavailable"});
  result.engineAttempts = result.attemptFailures;
  result.engineAttempts.push_back({"Standard", wr::RoutingStatus::Complete, "validated"});
  const auto report = weather_routing::DescribeRoutingResult(result);
  EXPECT_TRUE(report.complete);
  EXPECT_FALSE(report.HasErrors());
  EXPECT_NE(Find(report, "sequence.incomplete"), nullptr);
  EXPECT_NE(report.Text().Find("Standard"), wxNOT_FOUND);
  EXPECT_NE(report.Text().Find("current unavailable"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, CancellationIsNotAnErrorAndRetainsUserAction) {
  wr::RoutingResult result;
  result.status = wr::RoutingStatus::Cancelled;
  const auto report = weather_routing::DescribeRoutingResult(result);
  EXPECT_TRUE(report.cancelled);
  EXPECT_FALSE(report.HasErrors());
  EXPECT_EQ(report.Count(DiagnosticSeverity::Warning), 0U);
  EXPECT_NE(report.Summary().Find("Stopped"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, ResourceAndReplayFailuresRetainUnderlyingEvidence) {
  wr::RoutingResult result;
  result.status = wr::RoutingStatus::ResourceLimitReached;
  result.diagnostics.resourceLimitEvents.push_back("generated limit 1200");
  result.diagnostics.stageStopReasons.push_back("forward allowance exhausted");
  const auto resource = weather_routing::DescribeRoutingResult(result);
  EXPECT_NE(resource.Text().Find("generated limit 1200"), wxNOT_FOUND);
  EXPECT_NE(resource.Text().Find("does not establish"), wxNOT_FOUND);
  result.status = wr::RoutingStatus::ValidationFailure;
  result.validation.failureReason = "leg 2 trajectory missed by 0.3 NM";
  EXPECT_NE(weather_routing::DescribeRoutingResult(result).Text().Find("0.3 NM"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, DiagnosticsDeduplicateIdenticalFactsButKeepDistinctScopes) {
  RouteDiagnosticReport report;
  const weather_routing::RouteDiagnostic issue{"coverage", DiagnosticSeverity::Warning, "missing", "point A", {}, "Quick"};
  report.Add(issue); report.Add(issue);
  auto other = issue; other.engine = "Atlas"; report.Add(other);
  other.detail = "point B"; report.Add(other);
  EXPECT_EQ(report.items.size(), 3U);
}
TEST(RouteDiagnostics, UTCFormattingDoesNotDependOnDisplayTimeZone) {
  EXPECT_EQ(weather_routing::DiagnosticTimeUtc(
      wr::TimePoint{wr::Duration{1782367200}}), "2026-06-25 06:00:00");
}
TEST(RouteDiagnostics, FragmentedUsageSummaryIsBounded) {
  auto result = Completed();
  result.legs.clear();
  result.metrics.elapsed = wr::Duration{60 * 3600};
  for (int n = 0; n < 60; ++n) {
    auto leg = Completed().legs[0];
    leg.startTime += wr::Duration{n * 3600};
    leg.endTime += wr::Duration{n * 3600};
    leg.windSource.source = n % 2 ? wr::EnvironmentalSource::GribForecast : wr::EnvironmentalSource::Climatology;
    result.legs.push_back(leg);
  }
  const auto report = weather_routing::DescribeRoutingResult(result);
  ASSERT_NE(Find(report, "usage.climatology_wind"), nullptr);
  EXPECT_NE(Find(report, "usage.climatology_wind")->detail.Find("omitted"), wxNOT_FOUND);
  EXPECT_LT(report.Text().size(), 10000U);
}

TEST(RouteDiagnostics, MissingWavesDoNotClaimDisabledCeilingWasEnforced) {
  auto result = Completed();
  result.legs[0].waves.available = false;
  const auto report = weather_routing::DescribeRoutingResult(result, false);
  ASSERT_NE(Find(report, "usage.missing_waves"), nullptr);
  EXPECT_EQ(Find(report, "usage.missing_waves")->action.Find("limit"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, UnvalidatedCompleteStatusCannotBecomeSuccess) {
  auto result = Completed();
  result.validation.passed = false;
  const auto report = weather_routing::DescribeRoutingResult(result);
  EXPECT_FALSE(report.complete);
  EXPECT_TRUE(report.HasErrors());
  EXPECT_EQ(report.status, wr::RoutingStatus::ValidationFailure);
  EXPECT_NE(report.Summary().Find("final check"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, ActualClimatologyCurrentIsNamedSeparatelyFromOtherPredictions) {
  auto result = Completed();
  result.legs[0].currentSource.source = wr::EnvironmentalSource::XtdCurrentPrediction;
  result.legs[0].currentSource.modelIdentity = "OpenCPN climatology current";
  result.legs[1].currentSource.source = wr::EnvironmentalSource::XtdCurrentPrediction;
  result.legs[1].currentSource.modelIdentity = "separate prediction model";
  const auto report = weather_routing::DescribeRoutingResult(result);
  EXPECT_NE(Find(report, "usage.climatology_current"), nullptr);
  EXPECT_NE(Find(report, "usage.alternative_current"), nullptr);
}

TEST(RouteDiagnostics, MixedEngineFailuresDoNotMakeLastEnginesCauseTheSharedCause) {
  wr::RoutingResult result;
  result.status = wr::RoutingStatus::WindForecastRequired;
  result.attemptFailures = {{"Quick", wr::RoutingStatus::InvalidDestination, "destination is on land"},
      {"Standard", wr::RoutingStatus::WindForecastRequired, "wind missing"}};
  const auto report = weather_routing::DescribeRoutingResult(result);
  EXPECT_EQ(report.status, wr::RoutingStatus::NoFeasibleRoute);
  EXPECT_NE(report.Text().Find("destination is on land"), wxNOT_FOUND);
  EXPECT_NE(report.Text().Find("wind missing"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, SharedMissingWindCauseRemainsSpecificAcrossEngines) {
  wr::RoutingResult result;
  result.status = wr::RoutingStatus::WindForecastRequired;
  result.attemptFailures = {{"Quick", wr::RoutingStatus::WindForecastRequired, "wind missing"},
      {"Standard", wr::RoutingStatus::WindForecastRequired, "wind missing"}};
  EXPECT_EQ(weather_routing::DescribeRoutingResult(result).status,
            wr::RoutingStatus::WindForecastRequired);
}

TEST(RouteDiagnostics, LaterSafetyFailureCannotLeaveACompleteDiagnostic) {
  auto report = weather_routing::DescribeRoutingResult(Completed());
  report = weather_routing::ReconcileRouteDiagnostics(report, {}, "Chart check rejected leg 2", {}, false);
  EXPECT_FALSE(report.complete);
  EXPECT_EQ(report.status, wr::RoutingStatus::ValidationFailure);
  EXPECT_NE(report.Text().Find("Chart check rejected leg 2"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, NativeFailureSummaryIsNotDuplicatedAsAnotherError) {
  wr::RoutingResult result;
  result.status = wr::RoutingStatus::WindForecastRequired;
  const auto original = weather_routing::DescribeRoutingResult(result);
  const auto report = weather_routing::ReconcileRouteDiagnostics(original, {}, original.Summary(), {}, false);
  EXPECT_EQ(report.Count(DiagnosticSeverity::Error), original.Count(DiagnosticSeverity::Error));
}
TEST(RouteDiagnostics, LegacyPreflightFailureAndWeatherErrorAllSurvive) {
  const auto report = weather_routing::ReconcileRouteDiagnostics({}, "Bad boat", "No feasible heading", "Wind unavailable at UTC time", false);
  EXPECT_EQ(report.Count(DiagnosticSeverity::Error), 3U);
  EXPECT_NE(report.Text().Find("Bad boat"), wxNOT_FOUND);
  EXPECT_NE(report.Text().Find("No feasible heading"), wxNOT_FOUND);
  EXPECT_NE(report.Text().Find("Wind unavailable"), wxNOT_FOUND);
}
TEST(RouteDiagnostics, AllocationCancellationIsReportedAsMemoryRatherThanUserStop) {
  wr::RoutingResult result;
  result.status = wr::RoutingStatus::Cancelled;
  const auto report = weather_routing::ReconcileRouteDiagnostics(
      weather_routing::DescribeRoutingResult(result), {}, "Allocation failed during caching", {}, true);
  EXPECT_FALSE(report.cancelled);
  EXPECT_EQ(report.status, wr::RoutingStatus::ResourceLimitReached);
  EXPECT_EQ(report.Summary(), "Memory allocation failed");
}

TEST(RouteDiagnostics, MeridianWorkAllowanceDoesNotClaimAllocationFailure) {
  wr::RoutingResult result;
  result.status = wr::RoutingStatus::ResourceLimitReached;
  result.message = "Meridian proposal allowance reached; feasibility is unresolved";
  result.engineAttempts.push_back({"Meridian refinement", result.status,
      result.message + "\nCoastal step up to 300 s; proposal allowance 40"});
  const auto report = weather_routing::DescribeRoutingResult(result);
  EXPECT_EQ(report.Summary(), "Search allowance reached");
  EXPECT_NE(report.technical.Find("Meridian refinement: Search allowance reached"), wxNOT_FOUND);
  EXPECT_EQ(report.technical.Find("Calculation allowance or memory limit reached"), wxNOT_FOUND);
}

TEST(RouteDiagnostics, ConfirmsForecastExpiryOnlyWithAReportedEnd) {
  wr::RoutingResult failed;
  failed.status = wr::RoutingStatus::WindForecastRequired;
  auto report = weather_routing::DescribeRoutingResult(failed, false);
  report.Add({"provider.no_wind", DiagnosticSeverity::Warning, "Missing wind",
              "Requested time: 2026-12-09 20:52:30 UTC", "Check forecast coverage."});
  auto legacy = report;
  weather_routing::RefineForecastWindFailure(legacy);
  EXPECT_EQ(legacy.Summary(), "GRIB wind coverage is incomplete");
  const auto* legacyFailure = Find(legacy, "result.wind_forecast_required");
  ASSERT_NE(legacyFailure, nullptr);
  EXPECT_EQ(legacyFailure->detail, "Requested time: 2026-12-09 20:52:30 UTC");
  report.Add({"provider.forecast_ended", DiagnosticSeverity::Warning,
              "Search requested wind beyond the GRIB forecast",
              "Wind forecast ends at 2026-12-09 18:00:00 UTC.",
              "Load a longer forecast or enable Climatology fallback."});
  weather_routing::RefineForecastWindFailure(report);
  EXPECT_EQ(report.Summary(), "GRIB wind forecast ended before the route was completed");
  const auto* failure = Find(report, "result.wind_forecast_required");
  ASSERT_NE(failure, nullptr);
  EXPECT_EQ(failure->detail, "Wind forecast ends at 2026-12-09 18:00:00 UTC.");
  EXPECT_EQ(failure->action, "Load a longer forecast or enable Climatology fallback.");
  EXPECT_FALSE(Find(report, "provider.forecast_ended"));
}

TEST(RouteDiagnostics, ForecastEndDoesNotInvalidateACompletedRoute) {
  auto report = weather_routing::DescribeRoutingResult(Completed(), false);
  report.Add({"provider.forecast_ended", DiagnosticSeverity::Warning,
              "Search requested wind beyond the GRIB forecast"});
  weather_routing::RefineForecastWindFailure(report);
  EXPECT_TRUE(report.complete);
  EXPECT_FALSE(report.HasErrors());
  EXPECT_TRUE(Find(report, "provider.forecast_ended"));
}

TEST(RouteDiagnostics, PassageDurationReportsOnlyTheConfiguredBoundary) {
  wr::RoutingRequest request;
  request.departure = wr::TimePoint{wr::Duration{1782367200}};
  request.limits.maximumRouteDuration = wr::kNoPassageDurationLimit;
  EXPECT_TRUE(request.withinPassageTime(request.departure + std::chrono::days{45}));

  request.passageDurationLimit = std::make_shared<wr::RoutingRequest::PassageDurationLimit>();
  request.passageDurationLimit->duration = std::chrono::days{42};
  request.limits.maximumRouteDuration = std::chrono::days{12};
  EXPECT_FALSE(request.withinPassageTime(request.departure + std::chrono::days{13}));
  EXPECT_FALSE(request.passageDurationLimit->reached.load());

  request.limits.maximumRouteDuration = request.passageDurationLimit->duration;
  EXPECT_TRUE(request.withinPassageTime(request.departure + std::chrono::days{42}));
  EXPECT_FALSE(request.withinPassageTime(request.departure + std::chrono::days{43}));
  ASSERT_TRUE(request.passageDurationLimit->reached.load());

  RouteDiagnosticReport report;
  report.Add(weather_routing::PassageDurationLimitDiagnostic(42));
  report.Add({"result.wind_forecast_required", DiagnosticSeverity::Error, "Usable wind required"});
  EXPECT_EQ(report.Summary(), "Passage duration limit reached");
  EXPECT_NE(report.Text().Find("42 simulated days"), wxNOT_FOUND);
  EXPECT_NE(Find(report, "result.wind_forecast_required"), nullptr);
}
