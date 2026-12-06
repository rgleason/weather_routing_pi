// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <wx/fileconf.h>

#include "GribTimelineCachePolicy.h"

namespace weather_routing {

// A preference for the whole application. Each calculation batch reads it
// once so concurrent routes and departure candidates use the same forecast.
struct ReadOnlyGribForecastSettings {
  bool enabled = false;
  bool automatic = true;
  int limit_mib = NormalizeReadOnlyForecastMiB(512);

  static ReadOnlyGribForecastSettings Load(const wxFileConfig& config) {
    ReadOnlyGribForecastSettings settings;
    config.Read(EnabledKey, &settings.enabled, false);
    config.Read(AutomaticKey, &settings.automatic, true);
    long saved_limit = settings.limit_mib;
    config.Read(LimitKey, &saved_limit, saved_limit);
    if (saved_limit > 0) {
      settings.limit_mib = NormalizeReadOnlyForecastMiB(static_cast<int>(
          std::min(saved_limit, static_cast<long>(kGribTimelineCacheMaximum64BitMiB))));
    }
    return settings;
  }

  void Save(wxFileConfig& config) const {
    config.Write(EnabledKey, enabled);
    config.Write(AutomaticKey, automatic);
    config.Write(LimitKey, static_cast<long>(NormalizeReadOnlyForecastMiB(limit_mib)));
  }

private:
  static constexpr const char* EnabledKey = "/PlugIns/WeatherRouting/UseReadOnlyGribForecast";
  static constexpr const char* AutomaticKey = "/PlugIns/WeatherRouting/ReadOnlyGribForecastAutomatic";
  static constexpr const char* LimitKey = "/PlugIns/WeatherRouting/ReadOnlyGribForecastLimitMiB";
};

}  // namespace weather_routing
