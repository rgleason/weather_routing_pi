// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "supercpn/weather_routing/Engine.h"

struct RouteMapConfiguration;

namespace weather_routing::native {

supercpn::weather_routing::RoutingResult RouteCowboy(
    const supercpn::weather_routing::RoutingRequest& request,
    const supercpn::weather_routing::RoutingEnvironment& environment,
    const RouteMapConfiguration& configuration);

}  // namespace weather_routing::native
