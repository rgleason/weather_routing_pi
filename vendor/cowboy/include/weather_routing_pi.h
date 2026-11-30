// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <wx/string.h>

#define PLUGIN_VERSION_MAJOR 1
#define PLUGIN_VERSION_MINOR 15

namespace cowboy_legacy {

// The proposer receives explicit endpoints and polars. It never opens a host
// plugin or resolves the live boat position.
class weather_routing_pi {
public:
  double m_boat_lat{}, m_boat_lon{};
  static wxString StandardPath() { return {}; }
};

}  // namespace cowboy_legacy
