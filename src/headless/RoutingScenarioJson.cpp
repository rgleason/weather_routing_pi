/***************************************************************************
 *   Copyright (C) 2026 by OpenCPN contributors                            *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 3 of the License, or     *
 *   (at your option) any later version.                                   *
 ***************************************************************************/

#include <cmath>
#include "RoutingScenarioJson.h"
#include "supercpn/weather_routing/Engine.h"

#include <algorithm>
#include <fstream>
#include <memory>
#include <sstream>

#include <json/json.h>
#include <wx/filename.h>

#include "DepartureScheduler.h"
#include "RoutingResourcePolicy.h"
#include "RoutingEngineSettings.h"

namespace {

wxString JsonString(const Json::Value& value, const char* key,
                    const wxString& fallback = wxEmptyString) {
  if (!value.isMember(key) || !value[key].isString()) return fallback;
  return wxString::FromUTF8(value[key].asCString());
}

bool JsonDouble(const Json::Value& value, const char* key, double& out) {
  if (!value.isMember(key) || !value[key].isNumeric()) return false;
  out = value[key].asDouble();
  return true;
}

bool JsonInt(const Json::Value& value, const char* key, int& out) {
  if (!value.isMember(key) || !value[key].isInt()) return false;
  out = value[key].asInt();
  return true;
}

bool JsonBool(const Json::Value& value, const char* key, bool& out) {
  if (!value.isMember(key) || !value[key].isBool()) return false;
  out = value[key].asBool();
  return true;
}

wxString TimeToJson(const wxDateTime& time) {
  if (!time.IsValid()) return wxEmptyString;
  return time.ToUTC().FormatISOCombined('T') + "Z";
}

bool ParseScenarioTime(const wxString& text, wxDateTime& parsed) {
  if (text.IsEmpty()) return false;
  wxString normalized = text;
  const bool is_utc = normalized.EndsWith("Z");
  if (is_utc) normalized.RemoveLast();
  if (!parsed.ParseISOCombined(normalized, 'T')) return false;
  if (is_utc) parsed.MakeFromTimezone(wxDateTime::UTC);
  return true;
}

void AddOptionalLong(Json::Value& parent, const char* key, long value) {
  if (value >= 0) parent[key] = Json::Int64(value);
}

void AddOptionalDouble(Json::Value& parent, const char* key, double value) {
  if (value >= 0.0) parent[key] = value;
}

}  // namespace

namespace weather_routing_headless {

bool LoadRoutingScenarioJson(const wxString& path,
                             weather_routing_engine::RoutingScenario& scenario,
                             wxString& error) {
  std::ifstream input(path.mb_str());
  if (!input.good()) {
    error = wxString::Format("cannot open scenario file: %s", path);
    return false;
  }

  Json::Value root;
  Json::Reader reader;
  if (!reader.parse(input, root, false) || !root.isObject()) {
    error = wxString::Format(
        "invalid scenario JSON in %s: %s", path,
        wxString::FromUTF8(reader.getFormattedErrorMessages().c_str()));
    return false;
  }

  if (root.isMember("schemaVersion") && root["schemaVersion"].isInt())
    scenario.schemaVersion = root["schemaVersion"].asInt();
  scenario.name = JsonString(root, "name", "Weather Routing Scenario");

  const Json::Value& start = root["start"];
  const Json::Value& end = root["end"];
  if (!start.isObject() || !end.isObject()) {
    error = "scenario must contain start and end objects";
    return false;
  }
  scenario.start.name = JsonString(start, "name", "Start");
  scenario.end.name = JsonString(end, "name", "End");
  if (!JsonDouble(start, "lat", scenario.start.lat) ||
      !JsonDouble(start, "lon", scenario.start.lon) ||
      !JsonDouble(end, "lat", scenario.end.lat) ||
      !JsonDouble(end, "lon", scenario.end.lon)) {
    error = "scenario start/end must contain numeric lat/lon";
    return false;
  }

  wxString start_time = JsonString(root, "startTime");
  if (!start_time.IsEmpty()) {
    if (!ParseScenarioTime(start_time, scenario.startTime)) {
      error = wxString::Format("invalid scenario startTime: %s", start_time);
      return false;
    }
  }

  const Json::Value& opt = root["departureOptimization"];
  if (opt.isObject()) {
    JsonBool(opt, "enabled", scenario.departureOptimization.enabled);
    JsonInt(opt, "beforeMinutes", scenario.departureOptimization.beforeMinutes);
    JsonInt(opt, "afterMinutes", scenario.departureOptimization.afterMinutes);
    JsonInt(opt, "stepMinutes", scenario.departureOptimization.stepMinutes);
    JsonInt(opt, "concurrentRoutes",
            scenario.departureOptimization.concurrentRoutes);
    if (scenario.departureOptimization.stepMinutes <= 0)
      scenario.departureOptimization.stepMinutes = 60;
    scenario.departureOptimization.concurrentRoutes =
        std::max(0, std::min(
                        weather_routing::
                            kMaximumParallelDepartureCandidates,
                        scenario.departureOptimization.concurrentRoutes));
  }

  const Json::Value& environment = root["environment"];
  if (environment.isObject()) {
    bool use_grib = false;
    if (JsonBool(environment, "useGrib", use_grib)) {
      scenario.environment.useGrib = use_grib;
      scenario.environment.hasUseGrib = true;
    }
    bool use_currents = false;
    if (JsonBool(environment, "useCurrents", use_currents)) {
      scenario.environment.useCurrents = use_currents;
      scenario.environment.hasUseCurrents = true;
    }
    bool allow_climatology_fallback = false;
    if (JsonBool(environment, "allowClimatologyFallback",
                 allow_climatology_fallback)) {
      scenario.environment.allowClimatologyFallback =
          allow_climatology_fallback;
      scenario.environment.hasAllowClimatologyFallback = true;
    }
  }

  const Json::Value& route = root["route"];
  if (route.isObject()) {
    if (route.isMember("comfortAlternatives")) {
      const auto& extra = route["comfortAlternatives"];
      if (!extra.isObject() || !extra["enabled"].isBool() ||
          (extra.isMember("additionalPercent") &&
           (!extra["additionalPercent"].isInt() || extra["additionalPercent"].asInt() < 0 ||
            extra["additionalPercent"].asInt() > 400)) ||
          (extra.isMember("maximumSeconds") &&
           (!extra["maximumSeconds"].isInt() || extra["maximumSeconds"].asInt() < 0 ||
            extra["maximumSeconds"].asInt() > 3600))) {
        error =
            "comfortAlternatives requires enabled:boolean, additionalPercent:0..400 and "
            "maximumSeconds:0..3600";
        return false;
      }
      scenario.route.hasComfortAlternatives = true;
      scenario.route.comfortAlternativesEnabled = extra["enabled"].asBool();
      if (extra.isMember("additionalPercent"))
        scenario.route.comfortAdditionalPercent = extra["additionalPercent"].asInt();
      if (extra.isMember("maximumSeconds"))
        scenario.route.comfortMaximumSeconds = extra["maximumSeconds"].asInt();
    }

    for (bool all : {false, true}) {
      const char* key = all ? "allEngines" : "autoEngines";
      if (!route.isMember(key)) continue;
      const auto& engines = route[key];
      if (!engines.isArray() || engines.empty()) {
        error = wxString::FromUTF8(key) + " must be a nonempty array of engine IDs";
        return false;
      }
      unsigned mask = 0;
      for (const auto& id : engines) {
        if (id.isString() && id.asString() == "cowboy") {
          mask |= weather_routing::kRetiredCowboyEngineBit;
          continue;
        }
        weather_routing::RoutingEngineSettings parsed;
        if (id.isString()) parsed.SetEngineId(id.asString());
        const auto bit = id.isString() ? weather_routing::EngineBit(parsed.engine) : 0;
        if (!bit) { error = "Unknown engine in " + wxString::FromUTF8(key); return false; }
        mask |= bit;
      }
      mask = weather_routing::MigrateRetiredEngineMask(mask);
      if (all) { scenario.route.allEngineMask = mask; scenario.route.hasAllEngineMask = true; }
      else { scenario.route.autoEngineMask = mask; scenario.route.hasAutoEngineMask = true; }
    }
    if (route.isMember("routingEngine")) {
      scenario.route.routingEngine = JsonString(route, "routingEngine");
      scenario.route.hasRoutingEngine = true;
      weather_routing::RoutingEngineSettings parsed;
      parsed.SetEngineId(scenario.route.routingEngine.ToStdString());
      if (parsed.engine == weather_routing::RoutingEngine::Unsupported) {
        error = "Unknown routingEngine " + scenario.route.routingEngine;
        return false;
      }
    }
    scenario.route.hasChartShorelineResolution = JsonInt(route, "chartShorelineResolution", scenario.route.chartShorelineResolution);
    if (route.isMember("chartShorelineResolution") &&
        (!scenario.route.hasChartShorelineResolution || scenario.route.chartShorelineResolution < 0 || scenario.route.chartShorelineResolution > 4)) {
      error = "route.chartShorelineResolution must be an integer from 0 to 4";
      return false;
    }
    if (route.isMember("shorelineSource") || route.isMember("osmGeneration202612")) {
      auto& selection = scenario.route.shorelineSource;
      selection.source = JsonString(route, "shorelineSource").ToStdString();
      selection.generation = JsonString(route, "osmGeneration202612").ToStdString();
      if (!selection.ValidOsm() && (route.isMember("osmGeneration202612") ||
          (selection.source != "gshhg" && selection.source != "charts"))) {
        error = "Choose gshhg, charts or osm with a valid osmGeneration202612";
        return false;
      }
      scenario.route.hasShorelineSource = true;
    }
    scenario.route.hasShorelineResolution = JsonInt(route, "shorelineResolution", scenario.route.shorelineResolution);
    if (route.isMember("shorelineResolution") &&
        (!scenario.route.hasShorelineResolution || scenario.route.shorelineResolution < 0 || scenario.route.shorelineResolution > 4)) {
      error = "route.shorelineResolution must be an integer from 0 to 4";
      return false;
    }
    scenario.route.hasQuickOffshoreStepMinutes = JsonInt(route, "quickOffshoreStepMinutes", scenario.route.quickOffshoreStepMinutes);
    scenario.route.hasQuickHeadingStepDegrees = JsonDouble(route, "quickHeadingStepDegrees", scenario.route.quickHeadingStepDegrees);
    scenario.route.hasQuickMaximumSearchAngle = JsonInt(route, "quickMaximumSearchAngle", scenario.route.quickMaximumSearchAngle);
    if ((route.isMember("quickOffshoreStepMinutes") && !scenario.route.hasQuickOffshoreStepMinutes) ||
        (route.isMember("quickHeadingStepDegrees") && !scenario.route.hasQuickHeadingStepDegrees) ||
        (route.isMember("quickMaximumSearchAngle") && !scenario.route.hasQuickMaximumSearchAngle) ||
        scenario.route.quickOffshoreStepMinutes < 10 || scenario.route.quickOffshoreStepMinutes > 360 ||
        !std::isfinite(scenario.route.quickHeadingStepDegrees) ||
        scenario.route.quickHeadingStepDegrees < 5 || scenario.route.quickHeadingStepDegrees > 30 ||
        scenario.route.quickMaximumSearchAngle < 0 || scenario.route.quickMaximumSearchAngle > 180) {
      error = "Invalid Quick sampling settings";
      return false;
    }
    scenario.route.hasQuickRoute = JsonBool(route, "quickRoute", scenario.route.quickRoute);
    scenario.route.hasQuickMemoryBudgetMiB = JsonInt(route, "quickMemoryBudgetMiB", scenario.route.quickMemoryBudgetMiB);
    if ((route.isMember("quickRoute") && !scenario.route.hasQuickRoute) ||
        (route.isMember("quickMemoryBudgetMiB") && !scenario.route.hasQuickMemoryBudgetMiB) ||
        scenario.route.quickMemoryBudgetMiB < 1 || scenario.route.quickMemoryBudgetMiB > 4096) {
      error = "Invalid Quick route or memory-budget setting";
      return false;
    }
    scenario.route.hasGribTimelineCacheMiB = JsonInt(
        route, "gribTimelineCacheMiB", scenario.route.gribTimelineCacheMiB);
    if (route.isMember("gribTimelineCacheMiB") &&
        (!scenario.route.hasGribTimelineCacheMiB ||
         scenario.route.gribTimelineCacheMiB < 16 ||
         scenario.route.gribTimelineCacheMiB >
             (sizeof(void*) <= 4 ? 192 : 8192))) {
      error = "route.gribTimelineCacheMiB must be an integer from 16 to the "
              "process cache limit";
      return false;
    }
    wxString boat_file = JsonString(route, "boatFile");
    if (!boat_file.IsEmpty()) {
      scenario.route.boatFile = boat_file;
      scenario.route.hasBoatFile = true;
    }
    int int_value = 0;
    double double_value = 0.0;
    bool bool_value = false;
    if (route.isMember("automaticAdaptiveSettings")) {
      if (!JsonBool(route, "automaticAdaptiveSettings", bool_value)) {
        error = "route.automaticAdaptiveSettings must be a boolean";
        return false;
      }
      scenario.route.automaticAdaptiveSettings = bool_value;
      scenario.route.hasAutomaticAdaptiveSettings = true;
    }
    if (route.isMember("limitPassageDuration")) {
      if (!JsonBool(route, "limitPassageDuration", bool_value)) {
        error = "route.limitPassageDuration must be a boolean";
        return false;
      }
      scenario.route.limitPassageDuration = bool_value;
      scenario.route.hasLimitPassageDuration = true;
    }
    if (route.isMember("passageDurationDays")) {
      if (!JsonInt(route, "passageDurationDays", scenario.route.passageDurationDays) ||
          scenario.route.passageDurationDays < 1 || scenario.route.passageDurationDays > 366) {
        error = "route.passageDurationDays must be an integer from 1 to 366";
        return false;
      }
      scenario.route.hasPassageDurationDays = true;
    }
    if (JsonInt(route, "timeStepSeconds", int_value)) {
      scenario.route.timeStepSeconds = int_value;
      scenario.route.hasTimeStepSeconds = true;
    }
    if (JsonInt(route, "routingEffortPercent", int_value)) {
      scenario.route.routingEffortPercent =
          weather_routing::NormalizeRoutingEffortPercent(int_value);
      scenario.route.hasRoutingEffortPercent = true;
    }
    if (JsonDouble(route, "headingFromDegrees", double_value)) {
      scenario.route.headingFromDegrees = double_value;
      scenario.route.hasHeadingFromDegrees = true;
    }
    if (JsonDouble(route, "headingToDegrees", double_value)) {
      scenario.route.headingToDegrees = double_value;
      scenario.route.hasHeadingToDegrees = true;
    }
    if (JsonDouble(route, "headingStepDegrees", double_value)) {
      scenario.route.headingStepDegrees = double_value;
      scenario.route.hasHeadingStepDegrees = true;
    }
    if (JsonDouble(route, "maxDivertedCourseDegrees", double_value)) {
      scenario.route.maxDivertedCourseDegrees = double_value;
      scenario.route.hasMaxDivertedCourseDegrees = true;
    }
    if (JsonDouble(route, "maxCourseAngleDegrees", double_value)) {
      scenario.route.maxCourseAngleDegrees = double_value;
      scenario.route.hasMaxCourseAngleDegrees = true;
    }
    if (JsonDouble(route, "maxSearchAngleDegrees", double_value)) {
      scenario.route.maxSearchAngleDegrees = double_value;
      scenario.route.hasMaxSearchAngleDegrees = true;
    }
    if (JsonDouble(route, "maxTrueWindKnots", double_value)) {
      scenario.route.maxTrueWindKnots = double_value;
      scenario.route.hasMaxTrueWindKnots = true;
    }
    if (JsonDouble(route, "maxApparentWindKnots", double_value)) {
      scenario.route.maxApparentWindKnots = double_value;
      scenario.route.hasMaxApparentWindKnots = true;
    }
    if (route.isMember("maxSwellMeters")) {
      if (!JsonDouble(route, "maxSwellMeters", double_value) ||
          !std::isfinite(double_value) || double_value < 0 || double_value > 100) {
        error = "maxSwellMeters must be between 0 (disabled) and 100";
        return false;
      }
      scenario.route.maxSwellMeters = double_value;
      scenario.route.hasMaxSwellMeters = true;
    }
    if (JsonBool(route, "requireWaveCoverage", bool_value)) {
      scenario.route.requireWaveCoverage = bool_value;
      scenario.route.hasRequireWaveCoverage = true;
    }
    if (JsonBool(route, "anchoring", bool_value)) {
      scenario.route.anchoring = bool_value;
      scenario.route.hasAnchoring = true;
    }
    if (JsonBool(route, "optimizeTacking", bool_value)) {
      scenario.route.optimizeTacking = bool_value;
      scenario.route.hasOptimizeTacking = true;
    }
    if (JsonDouble(route, "upwindEfficiency", double_value)) {
      scenario.route.upwindEfficiency = double_value;
      scenario.route.hasUpwindEfficiency = true;
    }
    if (JsonDouble(route, "downwindEfficiency", double_value)) {
      scenario.route.downwindEfficiency = double_value;
      scenario.route.hasDownwindEfficiency = true;
    }
    if (JsonDouble(route, "nightEfficiency", double_value)) {
      scenario.route.nightEfficiency = double_value;
      scenario.route.hasNightEfficiency = true;
    }
    if (JsonBool(route, "useMotor", bool_value)) {
      scenario.route.useMotor = bool_value;
      scenario.route.hasUseMotor = true;
    }
    if (JsonDouble(route, "motorSpeedThresholdKnots", double_value)) {
      scenario.route.motorSpeedThresholdKnots = double_value;
      scenario.route.hasMotorSpeedThresholdKnots = true;
    }
    if (JsonDouble(route, "motorSpeedKnots", double_value)) {
      scenario.route.motorSpeedKnots = double_value;
      scenario.route.hasMotorSpeedKnots = true;
    }
  }

  const Json::Value& safety = root["safety"];
  if (safety.isObject()) {
    scenario.safety.mode = JsonString(safety, "mode", scenario.safety.mode);
    bool bool_value = false;
    double double_value = 0.0;
    if (JsonBool(safety, "enforce", bool_value)) {
      scenario.safety.enforce = bool_value;
      scenario.safety.hasEnforce = true;
    }
    if (JsonDouble(safety, "landMarginNm", double_value)) {
      scenario.safety.landMarginNm = double_value;
      scenario.safety.hasLandMarginNm = true;
    }
    if (JsonDouble(safety, "minimumDepthM", double_value)) {
      scenario.safety.minimumDepthM = double_value;
      scenario.safety.hasMinimumDepthM = true;
    }
    if (JsonBool(safety, "persistentCertifiedCacheEnabled", bool_value)) {
      scenario.safety.persistentCertifiedCacheEnabled = bool_value;
      scenario.safety.hasPersistentCertifiedCacheEnabled = true;
    }
  }

  const Json::Value& reverse = root["reverseReachability"];
  if (reverse.isObject()) {
    bool bool_value = false;
    int int_value = 0;
    double double_value = 0.0;
    if (JsonBool(reverse, "enabled", bool_value))
      scenario.reverseReachability.enabled = bool_value;
    const wxString target_time = JsonString(reverse, "targetTime");
    if (!target_time.IsEmpty()) {
      if (!ParseScenarioTime(target_time,
                             scenario.reverseReachability.targetTime)) {
        error = wxString::Format(
            "invalid reverseReachability targetTime: %s", target_time);
        return false;
      }
      scenario.reverseReachability.hasTargetTime = true;
    }
    if (JsonInt(reverse, "searchBackIsochrones", int_value)) {
      scenario.reverseReachability.searchBackIsochrones = int_value;
      scenario.reverseReachability.hasSearchBackIsochrones = true;
    }
    if (JsonDouble(reverse, "horizonHours", double_value)) {
      scenario.reverseReachability.horizonHours = double_value;
      scenario.reverseReachability.hasHorizonHours = true;
    }
    if (JsonBool(reverse, "diagnostics", bool_value)) {
      scenario.reverseReachability.diagnostics = bool_value;
      scenario.reverseReachability.hasDiagnostics = true;
    }
  }

  const Json::Value& stability = root["stabilityCorridor"];
  if (stability.isObject()) {
    JsonBool(stability, "enabled", scenario.stabilityCorridor.enabled);
    scenario.stabilityCorridor.source =
        JsonString(stability, "source", scenario.stabilityCorridor.source);
    JsonInt(stability, "minimumRoutes",
            scenario.stabilityCorridor.minimumRoutes);
    JsonDouble(stability, "maxEtaPenaltyMinutes",
               scenario.stabilityCorridor.maxEtaPenaltyMinutes);
    JsonDouble(stability, "gridResolutionNm",
               scenario.stabilityCorridor.gridResolutionNm);
    JsonDouble(stability, "innerAgreementThreshold",
               scenario.stabilityCorridor.innerAgreementThreshold);
    JsonDouble(stability, "outerAgreementThreshold",
               scenario.stabilityCorridor.outerAgreementThreshold);
    JsonBool(stability, "clusterRoutes",
             scenario.stabilityCorridor.clusterRoutes);
    JsonBool(stability, "writeGeoJson",
             scenario.stabilityCorridor.writeGeoJson);
  }

  return true;
}

bool SaveRoutingResultJson(const wxString& path,
                           const weather_routing_engine::RoutingResult& result,
                           wxString& error) {
  Json::Value root;
  root["schemaVersion"] = result.schemaVersion;
  root["scenario"] = result.scenario.ToUTF8().data();
  root["status"] = result.status.ToUTF8().data();
  if (!result.failureReason.IsEmpty())
    root["failureReason"] = result.failureReason.ToUTF8().data();

  Json::Value candidates(Json::arrayValue);
  for (const auto& candidate : result.candidates) {
    Json::Value value;
    if (candidate.departure.IsValid())
      value["departure"] = TimeToJson(candidate.departure).ToUTF8().data();
    value["state"] = candidate.state.ToUTF8().data();
    if (!candidate.engine.IsEmpty()) value["engine"] = candidate.engine.ToUTF8().data();
    if (!candidate.selectedEngine.IsEmpty()) value["selectedEngine"] = candidate.selectedEngine.ToUTF8().data();
    if (!candidate.portfolioEngine.IsEmpty()) value["portfolioEngine"] = candidate.portfolioEngine.ToUTF8().data();
    value["shoreline"]["source"] = candidate.shorelineSource.ToStdString();
    value["shoreline"]["resolution"] = candidate.shorelineResolution;
    value["shoreline"]["enabled"] = candidate.detectLand;
    value["shoreline"]["dataset"] = candidate.shorelineDataset.ToStdString();
    value["searchSettings"]["preset"] = candidate.searchPreset.ToStdString();
    value["searchSettings"]["presetRevision"] = candidate.searchPresetRevision;
    value["searchSettings"]["timeStepSeconds"] = candidate.searchTimeStepSeconds;
    value["searchSettings"]["configuredTimeStepSeconds"] = candidate.configuredTimeStepSeconds;
    value["searchSettings"]["timeStepManaged"] = candidate.timeStepManaged;
    value["searchSettings"]["effectiveNominalTimeStepSeconds"] = candidate.timeStepManaged
        ? Json::Value(Json::nullValue) : Json::Value(candidate.searchTimeStepSeconds);
    value["searchSettings"]["headingStepDegrees"] = candidate.searchHeadingStepDegrees;
    value["searchSettings"]["maximumSearchAngleDegrees"] = candidate.searchMaximumAngleDegrees;
    const auto& resolvedEngine = candidate.selectedEngine.IsEmpty() ? candidate.engine : candidate.selectedEngine;
    if (resolvedEngine == "main" || resolvedEngine == "alternative")
      value["searchSettings"]["effortPercent"] = candidate.searchEffortPercent;
    if (resolvedEngine == "quick" || resolvedEngine == "original")
      value["searchSettings"]["searchMemoryBudgetMiB"] = candidate.searchMemoryBudgetMiB;
    if (candidate.eta.IsValid())
      value["eta"] = TimeToJson(candidate.eta).ToUTF8().data();
    AddOptionalLong(value, "elapsed", candidate.elapsedSeconds);
    AddOptionalDouble(value, "distanceNm", candidate.distanceNm);
    value["finalSafety"] = candidate.finalSafety.ToUTF8().data();
    value["diagnostics"]["hasResult"] = candidate.diagnostics.hasResult;
    value["diagnostics"]["complete"] = candidate.diagnostics.complete;
    value["diagnostics"]["cancelled"] = candidate.diagnostics.cancelled;
    value["diagnostics"]["outcome"] = candidate.diagnostics.hasResult
        ? supercpn::weather_routing::toString(candidate.diagnostics.status)
        : candidate.diagnostics.HasErrors() ? "setup_failed" : "not_computed";
    value["diagnostics"]["summary"] = candidate.diagnostics.Summary().ToUTF8().data();
    value["diagnostics"]["context"] = candidate.diagnostics.context.ToUTF8().data();
    value["diagnostics"]["technical"] = candidate.diagnostics.technical.ToUTF8().data();
    value["diagnostics"]["items"] = Json::Value(Json::arrayValue);
    for (const auto& diagnostic : candidate.diagnostics.items) {
      Json::Value item;
      item["code"] = diagnostic.code;
      item["severity"] = diagnostic.severity == weather_routing::DiagnosticSeverity::Error
          ? "error" : diagnostic.severity == weather_routing::DiagnosticSeverity::Warning ? "warning" : "notice";
      item["title"] = diagnostic.title.ToUTF8().data();
      item["detail"] = diagnostic.detail.ToUTF8().data();
      item["action"] = diagnostic.action.ToUTF8().data();
      item["engine"] = diagnostic.engine.ToUTF8().data();
      item["occurrences"] = static_cast<Json::UInt64>(diagnostic.occurrences);
      value["diagnostics"]["items"].append(item);
    }
    if (!candidate.coverageNotes.IsEmpty())
      value["coverageNotes"] = candidate.coverageNotes.ToUTF8().data();
    if (!candidate.failureReason.IsEmpty())
      value["failureReason"] = candidate.failureReason.ToUTF8().data();
    value["offsetMinutes"] = candidate.offsetMinutes;
    value["reverseRecoveryUsed"] = candidate.reverseRecoveryUsed;
    if (!candidate.reverseRecoveryStatus.IsEmpty())
      value["reverseRecoveryStatus"] =
          candidate.reverseRecoveryStatus.ToUTF8().data();
    AddOptionalLong(value, "reverseLayersBuilt", candidate.reverseLayersBuilt);
    AddOptionalLong(value, "reverseNodesGenerated",
                    candidate.reverseNodesGenerated);
    AddOptionalLong(value, "reverseNodesFeasible",
                    candidate.reverseNodesFeasible);
    value["reverseConnectionFound"] = candidate.reverseConnectionFound;
    if (candidate.reverseConnectionTime.IsValid())
      value["reverseConnectionTime"] =
          TimeToJson(candidate.reverseConnectionTime).ToUTF8().data();
    if (!candidate.reverseFailureReason.IsEmpty())
      value["reverseFailureReason"] =
          candidate.reverseFailureReason.ToUTF8().data();
    value["reverseFinalValidationPass"] = candidate.reverseFinalValidationPass;
    Json::Value route(Json::arrayValue);
    for (const auto& point : candidate.route) {
      Json::Value coordinate;
      coordinate["latitudeDegrees"] = point.latitudeDegrees;
      coordinate["longitudeDegrees"] = point.longitudeDegrees;
      if (point.time.IsValid())
        coordinate["timeUtc"] = TimeToJson(point.time).ToUTF8().data();
      route.append(coordinate);
    }
    value["route"] = route;
    if (!candidate.retainedRoutes.empty()) {
      const auto summary = [](const weather_routing::RouteComfort& c) {
        Json::Value out;
        out["modelRevision"] = c.modelRevision;
        out["windOnly"] = c.windOnly;
        out["comparable"] = c.comparable();
        out["durationSeconds"] = Json::Int64(c.durationSeconds);
        out["unknownSeconds"] = Json::Int64(c.categorySeconds[0]);
        out["goodSeconds"] = Json::Int64(c.categorySeconds[1]);
        out["bumpySeconds"] = Json::Int64(c.categorySeconds[2]);
        out["difficultSeconds"] = Json::Int64(c.categorySeconds[3]);
        out["waveCoveredSeconds"] = Json::Int64(c.waveCoveredSeconds);
        out["longestDifficultSeconds"] = Json::Int64(c.longestDifficultSeconds);
        if (c.comparable()) {
          out["exposureHours"] = c.exposureHours;
          out["averageDiscomfort"] = c.averageDiscomfort;
        }
        if (c.worstCategory > 0) {
          out["worstLeg"]["index"] = Json::UInt64(c.worstLegIndex);
          out["worstLeg"]["category"] = c.worstCategory;
          out["worstLeg"]["severity"] = c.worstSeverity;
          out["worstLeg"]["startTimeEpoch"] = Json::Int64(c.worstLegStartTime.time_since_epoch().count());
          out["worstLeg"]["endTimeEpoch"] = Json::Int64(c.worstLegEndTime.time_since_epoch().count());
          out["worstLeg"]["startLat"] = c.worstLegStart.latitude;
          out["worstLeg"]["startLon"] = c.worstLegStart.longitude;
          out["worstLeg"]["endLat"] = c.worstLegEnd.latitude;
          out["worstLeg"]["endLon"] = c.worstLegEnd.longitude;
        }
        return out;
      };
      Json::Value retained(Json::arrayValue);
      for (const auto& r : candidate.retainedRoutes) {
        Json::Value entry;
        entry["id"] = r.id.ToStdString();
        entry["engine"] = r.engine.ToStdString();
        entry["searchVariant"] = r.searchVariant.ToStdString();
        entry["elapsedSeconds"] = Json::Int64(r.elapsedSeconds);
        entry["motorSeconds"] = Json::Int64(r.motorSeconds);
        entry["distanceNm"] = r.distanceNm;
        entry["finalSafety"] = "pass";
        entry["shoreline"]["source"] = r.shorelineSource.ToStdString();
        entry["shoreline"]["resolution"] = r.shorelineResolution;
        entry["shoreline"]["dataset"] = r.shoreline.ToStdString();
        entry["processingMilliseconds"] = r.processingMilliseconds;
        entry["comfort"] = summary(r.comfort);
        entry["windOnlyComfort"] = summary(r.windOnlyComfort);
        Json::Value geometry(Json::arrayValue);
        for (const auto& p : r.route) {
          Json::Value point;
          point["latitudeDegrees"] = p.latitudeDegrees;
          point["longitudeDegrees"] = p.longitudeDegrees;
          point["timeUtc"] = TimeToJson(p.time).ToStdString();
          geometry.append(point);
        }
        entry["route"] = geometry;
        retained.append(entry);
      }
      value["retainedRoutes"] = retained;
    }
    candidates.append(value);
  }
  root["candidates"] = candidates;

  Json::Value diagnostics(Json::objectValue);
  AddOptionalLong(diagnostics, "generatedMoves",
                  result.diagnostics.generatedMoves);
  AddOptionalLong(diagnostics, "acceptedMoves",
                  result.diagnostics.acceptedMoves);
  AddOptionalLong(diagnostics, "chartLandRejections",
                  result.diagnostics.chartLandRejections);
  AddOptionalLong(diagnostics, "missingSafetyTiles",
                  result.diagnostics.missingSafetyTiles);
  AddOptionalLong(diagnostics, "fineTilesBuilt",
                  result.diagnostics.fineTilesBuilt);
  AddOptionalLong(diagnostics, "persistentCacheHits",
                  result.diagnostics.persistentCacheHits);
  AddOptionalLong(diagnostics, "chartApiCallsFromWorkers",
                  result.diagnostics.chartApiCallsFromWorkers);
  AddOptionalLong(diagnostics, "finalValidationMs",
                  result.diagnostics.finalValidationMs);
  root["diagnostics"] = diagnostics;

  if (result.stabilityCorridor.requested) {
    const auto& stability = result.stabilityCorridor;
    Json::Value value(Json::objectValue);
    value["status"] = stability.status.ToUTF8().data();
    value["validRoutes"] = stability.validRoutes;
    value["excludedRoutes"] = stability.excludedRoutes;
    value["routeFamilies"] = stability.routeFamilies;
    if (stability.selectedFamilyId >= 0)
      value["selectedFamilyId"] = stability.selectedFamilyId;
    value["dominantFamilyRoutes"] = stability.dominantFamilyRoutes;
    value["medianWidthNm"] = stability.medianWidthNm;
    value["maximumWidthNm"] = stability.maximumWidthNm;
    value["etaSpreadMinutes"] = stability.etaSpreadMinutes;
    value["innerThreshold"] = stability.innerThreshold;
    value["outerThreshold"] = stability.outerThreshold;
    if (!stability.representativeCandidateId.IsEmpty())
      value["representativeCandidateId"] =
          stability.representativeCandidateId.ToUTF8().data();
    if (!stability.geoJsonPath.IsEmpty())
      value["geoJsonPath"] = stability.geoJsonPath.ToUTF8().data();
    if (!stability.failureReason.IsEmpty())
      value["failureReason"] = stability.failureReason.ToUTF8().data();
    value["calculationTimeMs"] = Json::Int64(stability.calculationTimeMs);
    root["stabilityCorridor"] = value;
  }

  wxFileName filename(path);
  if (!filename.GetPath().IsEmpty() && !filename.DirExists()) {
    if (!filename.Mkdir(wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL)) {
      error = wxString::Format("cannot create output directory: %s",
                               filename.GetPath());
      return false;
    }
  }

  std::ofstream output(path.mb_str(), std::ios::out | std::ios::trunc);
  if (!output.good()) {
    error = wxString::Format("cannot open result file: %s", path);
    return false;
  }

  Json::StyledWriter writer;
  output << writer.write(root);
  if (!output.good()) {
    error = wxString::Format("failed writing result file: %s", path);
    return false;
  }
  return true;
}

}  // namespace weather_routing_headless
