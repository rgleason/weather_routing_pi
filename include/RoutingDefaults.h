// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "RoutingEngineSettingsPersistence.h"

#include <string_view>
#include <tuple>

namespace weather_routing {

enum class RoutingDefaultsScope { Basic, Advanced, Both };

template <typename Configuration>
bool RestoreRoutingDefaults(Configuration& config, RoutingDefaultsScope scope) {
  const auto values = [&] {
    return std::tuple{config.EngineSettings, config.MaxDivertedCourse,
                      config.ExploreComfortAlternatives, config.OptimizeTacking,
                      config.AutomaticAdaptiveSettings, config.DeltaTime,
                      config.ByDegrees, config.MaxSearchAngle,
                      config.RoutingEffortPercent, config.UseReverseReachabilityRecovery,
                      config.LimitPassageDuration, config.PassageDurationDays,
                      config.AllowSpatialWindFallback};
  };
  const auto previous = values();
  if (scope != RoutingDefaultsScope::Advanced) {
    config.EngineSettings.SetEngineId("auto");
    config.MaxDivertedCourse = kDefaultMaxDivertedCourse;
    config.ExploreComfortAlternatives = false;
    config.OptimizeTacking = false;
  }
  if (scope != RoutingDefaultsScope::Basic) {
    config.AutomaticAdaptiveSettings = true;
    config.EngineSettings.autoEngines = kFirstInstallEnginesMask;
    config.EngineSettings.allEngines = kFirstInstallEnginesMask;
    ResetMainToBalanced(config);
    config.EngineSettings.ResetOriginalToBalanced();
    config.EngineSettings.ResetQuickToBalanced();
    config.LimitPassageDuration = false;
    config.AllowSpatialWindFallback = false;
    config.PassageDurationDays = Configuration::kDefaultPassageDurationDays;
  }
  return previous != values();
}

template <typename Configuration>
void SaveRoutingDefaultsForNewRoutes(wxConfigBase& preferences,
                                    RoutingDefaultsScope scope,
                                    const Configuration& defaults) {
  {
    wxConfigPathChanger path(&preferences, "/PlugIns/WeatherRouting/LastUsedConfiguration/");
    const bool fresh = preferences.GetNumberOfEntries() == 0;
    const bool basic = scope != RoutingDefaultsScope::Advanced;
    const bool advanced = scope != RoutingDefaultsScope::Basic;
    if (basic || fresh) preferences.Write("RoutingEngine", wxString("auto"));
    if (advanced || fresh) {
      preferences.Write("AutoEngineMask", static_cast<long>(kFirstInstallEnginesMask));
      preferences.Write("AllEngineMask", static_cast<long>(kFirstInstallEnginesMask));
      if (!advanced) {
        preferences.Write("MainSearchPreset", wxString("balanced"));
        preferences.Write("MainSearchPresetRevision", static_cast<long>(kBalancedSearchPresetRevision));
      }
    }
    if (basic) {
      preferences.Write("MaxDivertedCourse", defaults.MaxDivertedCourse);
      preferences.Write("ExploreComfortAlternatives", defaults.ExploreComfortAlternatives);
      preferences.Write("OptimizeTacking", defaults.OptimizeTacking);
    }
    if (advanced) {
      preferences.Write("DeltaTime", defaults.DeltaTime);
      preferences.Write("ByDegrees", defaults.ByDegrees);
      preferences.Write("MaxSearchAngle", defaults.MaxSearchAngle);
      preferences.Write("RoutingEffortPercent", defaults.RoutingEffortPercent);
      preferences.Write("UseReverseReachabilityRecovery", defaults.UseReverseReachabilityRecovery);
      preferences.Write("LimitPassageDuration", defaults.LimitPassageDuration);
      preferences.Write("AllowSpatialWindFallback", defaults.AllowSpatialWindFallback);
      preferences.Write("PassageDurationDays", defaults.PassageDurationDays);
      WriteRoutingEngineSettingsWith(defaults.EngineSettings,
          [&](std::string_view key, const wxString& value) {
        // Engine mode, membership and device-specific resource values above
        // or outside these presets have independent preferences.
        if (key.find("SearchPreset") != key.npos || key.ends_with("OffshoreStepMinutes") ||
            key.ends_with("HeadingStepDegrees") || key.ends_with("MaximumSearchAngle"))
          preferences.Write(wxString::FromUTF8(key.data(), key.size()), value);
      });
    }
  }
  if (scope != RoutingDefaultsScope::Basic) {
    wxConfigPathChanger path(&preferences, "/PlugIns/WeatherRouting/AdaptiveSettingsPreference/Enabled");
    preferences.Write("Enabled", defaults.AutomaticAdaptiveSettings);
  }
  preferences.Flush();
}

}  // namespace weather_routing
