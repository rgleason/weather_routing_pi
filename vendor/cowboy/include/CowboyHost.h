// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <memory>
#include <wx/string.h>

namespace supercpn::weather_routing::internal {
struct MotionCandidate;
}

namespace cowboy_legacy {

class Position;
struct RouteMapConfiguration;
using CheckedMotion = supercpn::weather_routing::internal::MotionCandidate;

void SendPluginMessage(wxString, wxString);
bool PlugIn_GSHHS_CrossesLand(double lat, double lon, double nextLat, double nextLon);
bool AdmitProposal();
void PositionCreated();
void PositionDestroyed();
bool AllowMotorHeadings(const Position&, const RouteMapConfiguration&);
std::shared_ptr<const CheckedMotion> CheckContourMotion(
    const Position&, const RouteMapConfiguration&, double heading);

}  // namespace cowboy_legacy
