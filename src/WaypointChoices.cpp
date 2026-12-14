// SPDX-License-Identifier: GPL-3.0-or-later
#include "ocpn_plugin.h"
#include "WaypointChoices.h"

namespace weather_routing {
std::vector<RouteWaypointInfo> ReadWaypointChoices() {
  // GetSingleWaypoint scans the full waypoint list. Fetch saved routes once
  // per rebuild instead. HostApi121 owns the copied points in each route.
  return CollectWaypointChoices(
      GetWaypointGUIDArray(),
      [](auto accept) {
        auto host = GetHostApi();
        auto* api = dynamic_cast<HostApi121*>(host.get());
        if (!api) return;
        for (const auto& id : GetRouteGUIDArray()) {
          auto route = api->GetRoute(id);
          if (!route || !route->pWaypointList) continue;
          for (auto node = route->pWaypointList->GetFirst(); node;
               node = node->GetNext()) {
            const auto* wp = node->GetData();
            if (wp) accept({wp->m_GUID, wp->m_MarkName, wp->m_lat, wp->m_lon, 0});
          }
        }
      },
      [](const wxString& id, RouteWaypointInfo& point) {
        PlugIn_Waypoint wp;
        if (!GetSingleWaypoint(id, &wp)) return false;
        point = {id, wp.m_MarkName, wp.m_lat, wp.m_lon, 0};
        return true;
      });
}
}  // namespace weather_routing
