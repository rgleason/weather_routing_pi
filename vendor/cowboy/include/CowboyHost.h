// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <wx/string.h>

namespace cowboy_legacy {

void SendPluginMessage(wxString, wxString);
bool PlugIn_GSHHS_CrossesLand(double lat, double lon, double nextLat, double nextLon);
bool AdmitProposal();
void PositionCreated();
void PositionDestroyed();

}  // namespace cowboy_legacy
