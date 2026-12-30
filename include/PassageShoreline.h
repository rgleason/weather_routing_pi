// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdexcept>
#include <string>

namespace weather_routing {
// Keep the source separate from the five GSHHG resolution indices. The OSM
// generation includes the digest and the precise 10-degree coverage mask.
struct PassageShoreline {
  std::string source{"gshhg"};
  std::string generation;

  bool operator==(const PassageShoreline& other) const {
    return source == other.source && generation == other.generation;
  }

  bool ValidOsm() const {
    return source == "osm" && generation.size() == 64 + 1 + 648 &&
        generation[64] == ':' &&
        generation.substr(0, 64).find_first_not_of("0123456789abcdef") ==
            std::string::npos &&
        generation.find_first_not_of("01", 65) == std::string::npos &&
        generation.find('1', 65) != std::string::npos;
  }

  // The chart service owns final checks. It only needs GSHHG for scouting.
  // A passage can require enforcement but can never turn it off for others.
  PassageShoreline Dataset(bool detectLand, bool chartsEnforced) const {
    if (source == "charts" && !(detectLand && chartsEnforced))
      throw std::runtime_error(
          "This passage requires Detect Land and enforced chart/depth checks "
          "on a chart-aware OpenCPN host.");
    if (chartsEnforced || source == "gshhg") return {};
    if (source != "osm")
      throw std::runtime_error("Unknown passage shoreline source. Select a source in Advanced.");
    if (!ValidOsm())
      throw std::runtime_error("Missing or invalid OSM area. Select an area in Advanced.");
    return *this;
  }
};
}  // namespace weather_routing
