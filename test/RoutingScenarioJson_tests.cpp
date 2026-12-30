#include <wx/wx.h>
#include <wx/filename.h>

#include <gtest/gtest.h>

#include <cstdio>
#include <fstream>

#include <json/json.h>

#include "headless/RoutePointOutput.h"
#include "headless/RoutingScenarioJson.h"
#include "RoutingEngineSettings.h"

TEST(RoutingScenarioJson, LoadsStabilityCorridorOptions) {
  weather_routing_engine::RoutingScenario scenario;
  wxString error;
  const wxString path = wxString(WEATHER_ROUTING_SOURCE_DIR) +
                        "/testdata/scenarios/"
                        "holyhead_dunlaoghaire_stability.json";
  ASSERT_TRUE(
      weather_routing_headless::LoadRoutingScenarioJson(path, scenario, error))
      << error;
  EXPECT_TRUE(scenario.stabilityCorridor.enabled);
  EXPECT_EQ(6, scenario.departureOptimization.concurrentRoutes);
  EXPECT_EQ("departureCandidates", scenario.stabilityCorridor.source);
  EXPECT_EQ(3, scenario.stabilityCorridor.minimumRoutes);
  EXPECT_DOUBLE_EQ(120.0, scenario.stabilityCorridor.maxEtaPenaltyMinutes);
  EXPECT_DOUBLE_EQ(0.5, scenario.stabilityCorridor.gridResolutionNm);
  EXPECT_DOUBLE_EQ(0.7, scenario.stabilityCorridor.innerAgreementThreshold);
  EXPECT_DOUBLE_EQ(0.4, scenario.stabilityCorridor.outerAgreementThreshold);
  EXPECT_TRUE(scenario.stabilityCorridor.clusterRoutes);
  EXPECT_TRUE(scenario.stabilityCorridor.writeGeoJson);
}

TEST(RoutingScenarioJson, LoadsSelfContainedGuiRegressionSettings) {
  weather_routing_engine::RoutingScenario scenario;
  wxString error;
  const wxString path = wxString(WEATHER_ROUTING_SOURCE_DIR) +
                        "/testdata/scenarios/"
                        "holyhead_dunlaoghaire_gui_regression.json";
  ASSERT_TRUE(
      weather_routing_headless::LoadRoutingScenarioJson(path, scenario, error))
      << error;
  EXPECT_TRUE(scenario.environment.hasUseGrib);
  EXPECT_TRUE(scenario.environment.useGrib);
  EXPECT_TRUE(scenario.environment.useCurrents);
  EXPECT_TRUE(scenario.route.hasBoatFile);
  EXPECT_EQ(
      "~/.opencpn/plugins/weather_routing/boats/"
      "Nicholson_35_conservative.xml",
      scenario.route.boatFile);
  EXPECT_EQ(3600, scenario.route.timeStepSeconds);
  EXPECT_DOUBLE_EQ(40.0, scenario.route.headingFromDegrees);
  EXPECT_DOUBLE_EQ(160.0, scenario.route.headingToDegrees);
  EXPECT_DOUBLE_EQ(5.0, scenario.route.headingStepDegrees);
  EXPECT_TRUE(scenario.route.hasMaxDivertedCourseDegrees);
  EXPECT_DOUBLE_EQ(180.0, scenario.route.maxDivertedCourseDegrees);
  EXPECT_TRUE(scenario.route.hasMaxCourseAngleDegrees);
  EXPECT_DOUBLE_EQ(180.0, scenario.route.maxCourseAngleDegrees);
  EXPECT_TRUE(scenario.route.hasMaxSearchAngleDegrees);
  EXPECT_DOUBLE_EQ(180.0, scenario.route.maxSearchAngleDegrees);
  EXPECT_TRUE(scenario.route.optimizeTacking);
  EXPECT_DOUBLE_EQ(1.0, scenario.route.upwindEfficiency);
  EXPECT_DOUBLE_EQ(1.0, scenario.route.downwindEfficiency);
  EXPECT_DOUBLE_EQ(1.0, scenario.route.nightEfficiency);
  EXPECT_TRUE(scenario.route.useMotor);
  EXPECT_DOUBLE_EQ(4.5, scenario.route.motorSpeedThresholdKnots);
  EXPECT_DOUBLE_EQ(5.5, scenario.route.motorSpeedKnots);
}

TEST(RoutingScenarioJson, ClimatologyFallbackIsExplicitAndDefaultsOff) {
  const wxString enabledPath = wxFileName::CreateTempFileName("wr-climatology-on-");
  ASSERT_FALSE(enabledPath.empty());
  {
    std::ofstream output(enabledPath.mb_str());
    output << R"({
      "schemaVersion": 1,
      "name": "Climatology fallback contract",
      "start": {"name": "Start", "lat": 50.0, "lon": -5.0},
      "end": {"name": "End", "lat": 51.0, "lon": -4.0},
      "environment": {"useGrib": true, "allowClimatologyFallback": true}
    })";
  }
  weather_routing_engine::RoutingScenario enabled;
  wxString error;
  ASSERT_TRUE(weather_routing_headless::LoadRoutingScenarioJson(enabledPath,
                                                                enabled, error))
      << error;
  EXPECT_TRUE(enabled.environment.hasAllowClimatologyFallback);
  EXPECT_TRUE(enabled.environment.allowClimatologyFallback);
  std::remove(enabledPath.mb_str());

  const wxString absentPath = wxFileName::CreateTempFileName("wr-climatology-off-");
  ASSERT_FALSE(absentPath.empty());
  {
    std::ofstream output(absentPath.mb_str());
    output << R"({
      "schemaVersion": 1,
      "name": "No implicit climatology fallback",
      "start": {"name": "Start", "lat": 50.0, "lon": -5.0},
      "end": {"name": "End", "lat": 51.0, "lon": -4.0}
    })";
  }
  weather_routing_engine::RoutingScenario absent;
  ASSERT_TRUE(weather_routing_headless::LoadRoutingScenarioJson(absentPath,
                                                                absent, error))
      << error;
  EXPECT_FALSE(absent.environment.hasAllowClimatologyFallback);
  EXPECT_FALSE(absent.environment.allowClimatologyFallback);
  std::remove(absentPath.mb_str());
}

TEST(RoutingScenarioJson, AutomaticSettingsAreExplicitAndLegacyStaysManual) {
  for (const std::string value : {"absent", "true", "false", "1", "\"true\""}) {
    const wxString path = wxFileName::CreateTempFileName("wr-adaptive-input-");
    ASSERT_FALSE(path.empty());
    {
      std::ofstream output(path.mb_str());
      output << R"({"schemaVersion":1,"name":"Adaptive input contract",
        "start":{"name":"A","lat":50,"lon":-5},
        "end":{"name":"B","lat":51,"lon":-4},"route":{)";
      if (value != "absent") output << "\"automaticAdaptiveSettings\":" << value;
      output << "}}";
    }
    weather_routing_engine::RoutingScenario scenario;
    wxString error;
    const bool loaded = weather_routing_headless::LoadRoutingScenarioJson(path, scenario, error);
    std::remove(path.mb_str());
    if (value == "1" || value == "\"true\"") {
      EXPECT_FALSE(loaded) << value;
      EXPECT_TRUE(error.Contains("automaticAdaptiveSettings"));
    } else {
      ASSERT_TRUE(loaded) << value << ": " << error;
      EXPECT_EQ(value != "absent", scenario.route.hasAutomaticAdaptiveSettings);
      EXPECT_EQ(value == "true", scenario.route.automaticAdaptiveSettings);
    }
  }
}

TEST(RoutingScenarioJson, LoadsRoutingEffortForHardRouteRegression) {
  weather_routing_engine::RoutingScenario scenario;
  wxString error;
  const wxString path = wxString(WEATHER_ROUTING_SOURCE_DIR) +
                        "/testdata/scenarios/"
                        "holyhead_lough_foyle_gui_regression.json";
  ASSERT_TRUE(
      weather_routing_headless::LoadRoutingScenarioJson(path, scenario, error))
      << error;
  EXPECT_TRUE(scenario.route.hasRoutingEffortPercent);
  EXPECT_EQ(400, scenario.route.routingEffortPercent);
}

TEST(RoutingScenarioJson, LoadsReverseReachabilityTargetTime) {
  weather_routing_engine::RoutingScenario scenario;
  wxString error;
  const wxString path = wxString(WEATHER_ROUTING_SOURCE_DIR) +
                        "/testdata/scenarios/"
                        "holyhead_lough_foyle_5m_effort200_20260829.json";
  ASSERT_TRUE(
      weather_routing_headless::LoadRoutingScenarioJson(path, scenario, error))
      << error;
  ASSERT_TRUE(scenario.reverseReachability.hasTargetTime);
  ASSERT_TRUE(scenario.reverseReachability.targetTime.IsValid());
  EXPECT_EQ("2026-08-29T16:42:32Z",
            scenario.reverseReachability.targetTime.ToUTC()
                    .FormatISOCombined('T') +
                "Z");
}

TEST(RoutingScenarioJson, LoadsMinimumDepthAcceptanceSettings) {
  weather_routing_engine::RoutingScenario scenario;
  wxString error;
  const wxString path = wxString(WEATHER_ROUTING_SOURCE_DIR) +
                        "/testdata/scenarios/"
                        "holyhead_lough_foyle_min_depth_5m.json";
  ASSERT_TRUE(
      weather_routing_headless::LoadRoutingScenarioJson(path, scenario, error))
      << error;
  EXPECT_EQ("chart", scenario.safety.mode);
  EXPECT_TRUE(scenario.safety.enforce);
  EXPECT_DOUBLE_EQ(0.4, scenario.safety.landMarginNm);
  EXPECT_DOUBLE_EQ(5.0, scenario.safety.minimumDepthM);
  EXPECT_TRUE(scenario.safety.persistentCertifiedCacheEnabled);
}

TEST(RoutingScenarioJson, LoadsPracticalDepthAwareDepartureAcceptance) {
  weather_routing_engine::RoutingScenario scenario;
  wxString error;
  const wxString path = wxString(WEATHER_ROUTING_SOURCE_DIR) +
                        "/testdata/scenarios/"
                        "holyhead_foyle_5m_departure_optimization.json";
  ASSERT_TRUE(
      weather_routing_headless::LoadRoutingScenarioJson(path, scenario, error))
      << error;
  EXPECT_TRUE(scenario.departureOptimization.enabled);
  EXPECT_EQ(180, scenario.departureOptimization.beforeMinutes);
  EXPECT_EQ(180, scenario.departureOptimization.afterMinutes);
  EXPECT_EQ(60, scenario.departureOptimization.stepMinutes);
  EXPECT_EQ(7, scenario.departureOptimization.concurrentRoutes);
  EXPECT_EQ(100, scenario.route.routingEffortPercent);
  EXPECT_DOUBLE_EQ(5.0, scenario.safety.minimumDepthM);
}

TEST(RoutingScenarioJson, PreservesExplicitUtcAcrossLocalTimezone) {
  const wxString scenarioPath = wxFileName::CreateTempFileName("wr-utc-");
  ASSERT_FALSE(scenarioPath.empty());
  {
    std::ofstream output(scenarioPath.mb_str());
    output << R"({
      "schemaVersion": 1,
      "name": "UTC parsing test",
      "start": {"name": "Start", "lat": 50.0, "lon": -5.0},
      "end": {"name": "End", "lat": 51.0, "lon": -4.0},
      "startTime": "2026-08-01T10:00:00Z"
    })";
  }

  weather_routing_engine::RoutingScenario scenario;
  wxString error;
  ASSERT_TRUE(weather_routing_headless::LoadRoutingScenarioJson(
      scenarioPath, scenario, error))
      << error;
  ASSERT_TRUE(scenario.startTime.IsValid());
  EXPECT_EQ("2026-08-01T10:00:00",
            scenario.startTime.ToUTC().FormatISOCombined('T'));
  std::remove(scenarioPath.mb_str());
}

TEST(RoutingScenarioJson, WritesStabilitySummaryAsValidJson) {
  weather_routing_engine::RoutingResult result;
  result.scenario = "Stability JSON test";
  result.status = "complete";
  weather_routing_engine::RoutingCandidateResult candidate;
  wxDateTime departure;
  ASSERT_TRUE(departure.ParseISOCombined("2026-08-01T10:00:00", 'T'));
  departure.MakeFromTimezone(wxDateTime::UTC);
  candidate.departure = departure;
  candidate.state = "complete";
  candidate.diagnostics.hasResult = true;
  candidate.diagnostics.complete = true;
  candidate.diagnostics.status = supercpn::weather_routing::RoutingStatus::Complete;
  candidate.diagnostics.Add({"usage.test", weather_routing::DiagnosticSeverity::Warning,
      "Coverage warning", "An unknown wave section\nwith a quoted \"source\"", "Review coverage"});

  candidate.engine = "quick";
  candidate.route.emplace_back(53.31, -4.63, departure);
  candidate.route.emplace_back(55.12, -6.95);
  result.candidates.push_back(candidate);
  result.stabilityCorridor.requested = true;
  result.stabilityCorridor.status = "complete";
  result.stabilityCorridor.validRoutes = 7;
  result.stabilityCorridor.excludedRoutes = 2;
  result.stabilityCorridor.routeFamilies = 2;
  result.stabilityCorridor.selectedFamilyId = 1;
  result.stabilityCorridor.dominantFamilyRoutes = 4;
  result.stabilityCorridor.medianWidthNm = 2.4;
  result.stabilityCorridor.maximumWidthNm = 8.7;
  result.stabilityCorridor.etaSpreadMinutes = 43.0;
  result.stabilityCorridor.innerThreshold = 0.7;
  result.stabilityCorridor.outerThreshold = 0.4;
  result.stabilityCorridor.representativeCandidateId = "candidate-0";
  result.stabilityCorridor.geoJsonPath = "/tmp/result.stability.geojson";

  const wxString path = "/tmp/weather-routing-stability-result.json";
  wxString error;
  ASSERT_TRUE(
      weather_routing_headless::SaveRoutingResultJson(path, result, error))
      << error;
  std::ifstream input(path.mb_str());
  Json::Value root;
  Json::Reader reader;
  ASSERT_TRUE(reader.parse(input, root, false));
  ASSERT_TRUE(root["stabilityCorridor"].isObject());
  ASSERT_TRUE(root["candidates"].isArray());
  ASSERT_EQ(1U, root["candidates"].size());
  EXPECT_EQ("quick", root["candidates"][0]["engine"].asString());
  EXPECT_EQ("2026-08-01T10:00:00Z",
            root["candidates"][0]["departure"].asString());
  ASSERT_EQ(2U, root["candidates"][0]["route"].size());
  EXPECT_DOUBLE_EQ(53.31, root["candidates"][0]["route"][0]
                               ["latitudeDegrees"].asDouble());
  EXPECT_EQ("2026-08-01T10:00:00Z",
            root["candidates"][0]["route"][0]["timeUtc"].asString());

  const auto& diagnostic = root["candidates"][0]["diagnostics"];
  EXPECT_TRUE(diagnostic["complete"].asBool());
  EXPECT_FALSE(diagnostic["cancelled"].asBool());
  EXPECT_EQ(diagnostic["outcome"].asString(), "complete");
  EXPECT_NE(diagnostic["summary"].asString().find("warning"), std::string::npos);
  ASSERT_EQ(diagnostic["items"].size(), 1U);
  EXPECT_EQ(diagnostic["items"][0]["severity"].asString(), "warning");
  EXPECT_EQ(diagnostic["items"][0]["detail"].asString(),
            "An unknown wave section\nwith a quoted \"source\"");
  EXPECT_EQ(7, root["stabilityCorridor"]["validRoutes"].asInt());
  EXPECT_EQ(2, root["stabilityCorridor"]["routeFamilies"].asInt());
  EXPECT_EQ("candidate-0",
            root["stabilityCorridor"]["representativeCandidateId"].asString());
  std::remove(path.mb_str());
}

TEST(RoutingScenarioJson, QuickSelectionAndBudgetAreExplicitAndValidated) {
  const wxString path = wxFileName::CreateTempFileName("wr-quick-options-");
  for (const int budget : {0, 96, 256, 4096, 4097}) {
    {
      std::ofstream file(path.mb_str());
      file << R"({"schemaVersion":1,"name":"Quick settings","start":{"name":"A","lat":50,"lon":-5},"end":{"name":"B","lat":51,"lon":-4},"route":{"quickRoute":true,"quickMemoryBudgetMiB":)"
           << budget << "}}";
    }
    weather_routing_engine::RoutingScenario scenario;
    wxString error;
    const bool loaded = weather_routing_headless::LoadRoutingScenarioJson(path, scenario, error);
    EXPECT_EQ(loaded, budget >= 1 && budget <= 4096) << error;
    if (loaded) {
      EXPECT_TRUE(scenario.route.hasQuickRoute);
      EXPECT_TRUE(scenario.route.quickRoute);
      EXPECT_TRUE(scenario.route.hasQuickMemoryBudgetMiB);
      EXPECT_EQ(scenario.route.quickMemoryBudgetMiB, budget);
    }
  }
  std::remove(path.mb_str());
}

TEST(RoutingScenarioJson, EngineIdAndIndependentQuickSamplingAreValidated) {
  const wxString path = wxFileName::CreateTempFileName("wr-engine-options-");
  const std::vector<std::pair<std::string, bool>> cases = {
      {R"("routingEngine":"quick","quickOffshoreStepMinutes":240,"quickHeadingStepDegrees":15,"quickMaximumSearchAngle":95)", true},
      {R"("routingEngine":"main","quickRoute":true)", true},
      {R"("routingEngine":"auto")", true},
      {R"("routingEngine":"quick2")", true},
      {R"("routingEngine":"auto","autoEngines":["quick2","quick"])", true},
      {R"("routingEngine":"all")", true},
      {R"("routingEngine":"alternative")", true},
      {R"("routingEngine":"atlas")", true},
      {R"("routingEngine":"auto","autoEngines":["atlas","main"])", true},
      {R"("routingEngine":"all","allEngines":["original","atlas"])", true},
      {R"("routingEngine":"professional2")", true},
      {R"("routingEngine":"professional_old")", true},
      {R"("routingEngine":"quick2_old")", true},
      {R"("routingEngine":"atlas_old")", true},
      {R"("routingEngine":"vprofessional")", true},
      {R"("routingEngine":"vquick2")", true},
      {R"("routingEngine":"vatlas")", true},
      {R"("routingEngine":"auto","autoEngines":["quick2_old"])", false},
      {R"("routingEngine":"original","quickOffshoreStepMinutes":180,"maxSwellMeters":0)", true},
      {R"("routingEngine":"original","maxSwellMeters":-1)", false},
      {R"("routingEngine":"original","maxSwellMeters":"bad")", false},
      {R"("routingEngine":"auto","autoEngines":[])", false},
      {R"("routingEngine":"all","allEngines":["future"])", false},
      {R"("routingEngine":"all","allEngines":["alternative","quick2"])", true},
      {R"("routingEngine":"future")", false},
      {R"("routingEngine":true)", false},
      {R"("quickOffshoreStepMinutes":9)", false},
      {R"("quickOffshoreStepMinutes":361)", false},
      {R"("quickHeadingStepDegrees":4)", false},
      {R"("quickHeadingStepDegrees":31)", false},
      {R"("quickMaximumSearchAngle":181)", false},
      {R"("quickHeadingStepDegrees":"fine")", false}};
  for (const auto& [fields, expected] : cases) {
    {
      std::ofstream file(path.mb_str());
      file << R"({"schemaVersion":1,"name":"Engine settings","start":{"name":"A","lat":50,"lon":-5},"end":{"name":"B","lat":51,"lon":-4},"route":{)"
           << fields << "}}";
    }
    weather_routing_engine::RoutingScenario scenario;
    wxString error;
    EXPECT_EQ(weather_routing_headless::LoadRoutingScenarioJson(path, scenario, error), expected)
        << fields << ": " << error;
    if (expected) EXPECT_TRUE(scenario.route.hasRoutingEngine);
  }
  std::remove(path.mb_str());
}

TEST(RoutingScenarioJson, ShorelineResolutionInputsRejectInvalidTypesAndRanges) {
  const wxString path = wxFileName::CreateTempFileName("wr-shoreline-json-");
  for (const char* key : {"shorelineResolution", "chartShorelineResolution"}) {
    for (const char* value : {"0", "1", "2", "3", "4", "-1", "5", "1.5", "true", "\"high\""}) {
      { std::ofstream file(path.mb_str());
        file << R"({"schemaVersion":1,"name":"shoreline","start":{"name":"A","lat":50,"lon":-5},"end":{"name":"B","lat":51,"lon":-4},"route":{")"
             << key << "\":" << value << "}}";
      }
      weather_routing_engine::RoutingScenario scenario;
      wxString error;
      const bool expected = std::string(value).size() == 1 && value[0] >= '0' && value[0] <= '4';
      EXPECT_EQ(weather_routing_headless::LoadRoutingScenarioJson(path, scenario, error), expected)
          << key << "=" << value << ": " << error;
    }
  }
  wxRemoveFile(path);
}

TEST(RoutingScenarioJson, GribTimelineCacheLimitIsExplicitAndValidated) {
  const wxString path =
      wxFileName::CreateTempFileName("wr-grib-timeline-cache-");
  for (const char* value : {"15", "16", "2048", "8192", "8193", "1.5",
                            "true", "\"large\""}) {
    {
      std::ofstream file(path.mb_str());
      file << R"({"schemaVersion":1,"name":"cache","start":{"name":"A","lat":50,"lon":-5},"end":{"name":"B","lat":51,"lon":-4},"route":{"gribTimelineCacheMiB":)"
           << value << "}}";
    }
    weather_routing_engine::RoutingScenario scenario;
    wxString error;
    const std::string text(value);
    const bool expected = text == "16" ||
        (sizeof(void*) > 4 && (text == "2048" || text == "8192"));
    EXPECT_EQ(weather_routing_headless::LoadRoutingScenarioJson(path, scenario,
                                                                error),
              expected)
        << value << ": " << error;
    if (expected) {
      EXPECT_TRUE(scenario.route.hasGribTimelineCacheMiB);
      EXPECT_EQ(scenario.route.gribTimelineCacheMiB, std::stoi(text));
    }
  }
  wxRemoveFile(path);
}

TEST(RoutingScenarioJson, ComfortAlternativeBudgetsAreExplicitAndBounded) {
  const wxString path = "/tmp/weather-routing-comfort-budgets.json";
  const auto load = [&](const std::string& extra,
                        weather_routing_engine::RoutingScenario& scenario) {
    std::ofstream output(path.mb_str());
    output
        << R"({"schemaVersion":1,"start":{"name":"A","lat":53,"lon":-5},"end":{"name":"B","lat":54,"lon":-5},"route":{)"
        << extra << "}}";
    output.close();
    wxString error;
    return weather_routing_headless::LoadRoutingScenarioJson(path, scenario, error);
  };
  weather_routing_engine::RoutingScenario scenario;
  ASSERT_TRUE(load("", scenario));
  EXPECT_FALSE(scenario.route.hasComfortAlternatives);
  EXPECT_FALSE(scenario.route.comfortAlternativesEnabled);
  ASSERT_TRUE(load(
      R"("comfortAlternatives":{"enabled":true,"additionalPercent":400,"maximumSeconds":3600})",
      scenario));
  EXPECT_TRUE(scenario.route.hasComfortAlternatives);
  EXPECT_TRUE(scenario.route.comfortAlternativesEnabled);
  EXPECT_EQ(400, scenario.route.comfortAdditionalPercent);
  EXPECT_EQ(3600, scenario.route.comfortMaximumSeconds);
  ASSERT_TRUE(
      load(R"("comfortAlternatives":{"enabled":true,"additionalPercent":0,"maximumSeconds":0})",
           scenario));
  EXPECT_EQ(0, scenario.route.comfortAdditionalPercent);
  EXPECT_EQ(0, scenario.route.comfortMaximumSeconds);
  for (const auto* invalid :
       {R"("comfortAlternatives":{"enabled":true,"additionalPercent":401})",
        R"("comfortAlternatives":{"enabled":true,"additionalPercent":-1})",
        R"("comfortAlternatives":{"enabled":true,"maximumSeconds":3601})",
        R"("comfortAlternatives":{"enabled":"true"})",
        R"("comfortAlternatives":{"enabled":true,"additionalPercent":2.5})"}) {
    EXPECT_FALSE(load(invalid, scenario)) << invalid;
  }
  std::remove(path.mb_str());
}

TEST(RoutingScenarioJson, StandaloneMeridianDoesNotImplicitlySetAutoMembership) {
  const auto path = wxFileName::CreateTempFileName("wr-meridian-");
  {
    std::ofstream output(path.mb_str());
    output << R"({"schemaVersion":1,"start":{"lat":36,"lon":-5.6},
      "end":{"lat":35.5,"lon":24.2},"route":{"routingEngine":"meridian"}})";
  }
  weather_routing_engine::RoutingScenario scenario;
  wxString error;
  EXPECT_TRUE(weather_routing_headless::LoadRoutingScenarioJson(path, scenario, error)) << error;
  EXPECT_EQ(scenario.route.routingEngine, "meridian");
  EXPECT_TRUE(scenario.route.hasRoutingEngine);
  EXPECT_FALSE(scenario.route.hasAutoEngineMask);
  std::remove(path.mb_str());
}

TEST(RoutingScenarioJson, MeridianIsSelectableInAutoAndAllMembership) {
  const auto path=wxFileName::CreateTempFileName("wr-meridian-membership-");
  {std::ofstream out(path.mb_str());out << R"({"schemaVersion":1,"start":{"lat":36,"lon":-5.6},
    "end":{"lat":35.5,"lon":24.2},"route":{"routingEngine":"auto",
    "autoEngines":["atlas","meridian"],"allEngines":["meridian"]}})";}
  weather_routing_engine::RoutingScenario scenario;wxString error;
  ASSERT_TRUE(weather_routing_headless::LoadRoutingScenarioJson(path,scenario,error)) << error;
  EXPECT_TRUE(scenario.route.hasAutoEngineMask);EXPECT_TRUE(scenario.route.hasAllEngineMask);
  EXPECT_EQ(scenario.route.autoEngineMask,96U);EXPECT_EQ(scenario.route.allEngineMask,64U);
  std::remove(path.mb_str());
}

TEST(RoutingScenarioJson, ReadsLegacyCowboyMembership) {
  const auto path = wxFileName::CreateTempFileName("wr-legacy-engine-membership-");
  {
    std::ofstream out(path.mb_str());
    out << R"({"schemaVersion":1,"start":{"lat":36,"lon":-5.6},
      "end":{"lat":35.5,"lon":24.2},"route":{"routingEngine":"cowboy",
      "autoEngines":["cowboy","wayfinder"],"allEngines":["cowboy"]}})";
  }
  weather_routing_engine::RoutingScenario scenario;
  wxString error;
  const bool loaded = weather_routing_headless::LoadRoutingScenarioJson(path, scenario, error);
  std::remove(path.mb_str());
  ASSERT_TRUE(loaded) << error;
  EXPECT_TRUE(scenario.route.hasRoutingEngine);
  EXPECT_TRUE(scenario.route.hasAutoEngineMask);
  EXPECT_TRUE(scenario.route.hasAllEngineMask);
  EXPECT_EQ(scenario.route.autoEngineMask, 512U);
  EXPECT_EQ(scenario.route.allEngineMask, weather_routing::kFirstInstallEnginesMask);
}

TEST(HeadlessRoutePoint, MergesEquivalentPacificEndpoints) {
  using weather_routing_headless::AppendRoutePoint;
  std::vector<weather_routing_engine::RoutingResultPoint> points;
  const wxDateTime t(static_cast<time_t>(1796968800));
  AppendRoutePoint(points, 21.291667, 202.126667, t);
  AppendRoutePoint(points, 21.291667, -157.873333, t);
  ASSERT_EQ(1u, points.size());
  EXPECT_NEAR(-157.873333, points.front().longitudeDegrees, 1e-10);
  AppendRoutePoint(points, -26.716667, 153.1796, t + wxTimeSpan::Days(19));
  AppendRoutePoint(points, -26.716667, -206.8204, t + wxTimeSpan::Days(19));
  ASSERT_EQ(2u, points.size());
}

TEST(HeadlessRoutePoint, PreservesCrossingAndTimedWait) {
  using weather_routing_headless::AppendRoutePoint;
  std::vector<weather_routing_engine::RoutingResultPoint> points;
  const wxDateTime t(static_cast<time_t>(1796968800));
  AppendRoutePoint(points, 5, 179.9, t);
  AppendRoutePoint(points, 5, 180, t + wxTimeSpan::Hours(1));
  AppendRoutePoint(points, 5, -180, t + wxTimeSpan::Hours(1));
  AppendRoutePoint(points, 5, 180, t + wxTimeSpan::Hours(2));
  AppendRoutePoint(points, 5, 180.1, t + wxTimeSpan::Hours(3));
  ASSERT_EQ(4u, points.size());
  EXPECT_DOUBLE_EQ(179.9, points.front().longitudeDegrees);
  EXPECT_DOUBLE_EQ(-180, points[1].longitudeDegrees);
  EXPECT_TRUE(points[1].time < points[2].time);
  EXPECT_NEAR(-179.9, points.back().longitudeDegrees, 1e-10);
}

TEST(RoutingScenarioJson, ExplicitShorelineSourceMustIdentifyItsDataset) {
  const wxString path = wxFileName::CreateTempFileName("wr-source-json-");
  const auto key = std::string(64, 'a') + ":" + std::string(648, '1');
  const auto load = [&](const std::string& fields) {
    {
      std::ofstream file(path.mb_str());
      file << R"({"schemaVersion":1,"name":"test","start":{"lat":50,"lon":-5},"end":{"lat":51,"lon":-4},"route":{)"
           << fields << "}}";
    }
    weather_routing_engine::RoutingScenario scenario;
    wxString error;
    return weather_routing_headless::LoadRoutingScenarioJson(path, scenario, error) &&
           scenario.route.hasShorelineSource;
  };
  EXPECT_TRUE(load(R"("shorelineSource":"charts")"));
  EXPECT_TRUE(load(R"("shorelineSource":"gshhg")"));
  EXPECT_TRUE(load("\"shorelineSource\":\"osm\",\"osmGeneration202612\":\"" + key + "\""));
  EXPECT_FALSE(load(R"("shorelineSource":"osm")"));
  EXPECT_FALSE(load(R"("shorelineSource":"gshhg","osmGeneration202612":"bad")"));
  EXPECT_FALSE(load(R"("shorelineSource":"other")"));
  wxRemoveFile(path);
}
