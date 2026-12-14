// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <unordered_map>
#include <wx/arrstr.h>
#include "RouteWaypointExtractor.h"

namespace weather_routing {

// Keep the host's membership and order. Saved routes can share points, use
// duplicate names, or disappear while a configuration is being edited.
template <typename ReadRoutes, typename ReadOne>
std::vector<RouteWaypointInfo> CollectWaypointChoices(
    const wxArrayString& ids, ReadRoutes readRoutes, ReadOne readOne) {
  if (ids.empty()) return {};
  std::unordered_map<wxString, RouteWaypointInfo> points;
  points.reserve(ids.size());
  readRoutes([&](const RouteWaypointInfo& point) {
    if (!point.guid.empty()) points.emplace(point.guid, point);
  });

  std::vector<RouteWaypointInfo> result;
  result.reserve(ids.size());
  for (const auto& id : ids) {
    const auto found = points.find(id);
    if (found != points.end()) {
      result.push_back(found->second);
    } else {
      RouteWaypointInfo point{};
      if (readOne(id, point)) result.push_back(point);
    }
  }
  return result;
}

std::vector<RouteWaypointInfo> ReadWaypointChoices();
}  // namespace weather_routing
