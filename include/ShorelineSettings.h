// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <wx/config.h>
#include <tinyxml.h>
#include <algorithm>
#include <wx/intl.h>
#include "ShorelineSpec.h"
#include "PassageShoreline.h"
namespace weather_routing {
inline int ParseShorelineResolution(const wxString& value, int fallback = 4) {
  long parsed;
  if (!value.ToLong(&parsed) || parsed < 0 || parsed > 4) return fallback;
  return static_cast<int>(parsed);
}
inline int ReadShorelineResolution(const TiXmlElement& e, int inherited, const char* key = "ShorelineResolution") {
  const char* value = e.Attribute(key);
  return value ? ParseShorelineResolution(wxString::FromUTF8(value)) : inherited;
}
inline int ReadShorelineResolution(wxConfigBase& c, int inherited, const char* key = "ShorelineResolution") {
  wxString value;
  return c.Read(key, &value) ? ParseShorelineResolution(value) : inherited;
}
// A passage owns one safety resolution. Older files stored three independent
// method choices: retain the finest explicitly saved choice on first import.
// An explicit new choice wins, including Crude; invalid values retain Full's
// fail-closed behavior. The chart-authoritative scout is deliberately separate.
template <typename Reader>
int ReadPassageShorelineResolutionWith(Reader read, int inherited) {
  wxString value;
  if (read("PassageShorelineResolution", value))
    return ParseShorelineResolution(value);
  int finest = -1;
  for (const char* key : {"ShorelineResolution", "QuickShorelineResolution",
                          "OriginalShorelineResolution"})
    if (read(key, value)) finest = std::max(finest, ParseShorelineResolution(value));
  return finest < 0 ? inherited : finest;
}
inline int ReadPassageShorelineResolution(const TiXmlElement& e, int inherited) {
  return ReadPassageShorelineResolutionWith([&](const char* key, wxString& out) {
    const char* value = e.Attribute(key);
    if (!value) return false;
    out = wxString::FromUTF8(value);
    return true;
  }, inherited);
}
inline int ReadPassageShorelineResolution(wxConfigBase& c, int inherited) {
  return ReadPassageShorelineResolutionWith([&](const char* key, wxString& out) {
    return c.Read(key, &out);
  }, inherited);
}
template <typename Writer>
void WritePassageShorelineResolutionWith(int resolution, Writer write) {
  // Mirror the old keys so reopening in an older plugin retains the same
  // shoreline protection for every method rather than resurrecting old values.
  for (const char* key : {"PassageShorelineResolution", "ShorelineResolution",
                          "QuickShorelineResolution", "OriginalShorelineResolution"})
    write(key, resolution);
}
inline void WritePassageShorelineResolution(TiXmlElement& e, int resolution) {
  WritePassageShorelineResolutionWith(resolution, [&](const char* key, int value) {
    e.SetAttribute(key, value);
  });
}
inline void WritePassageShorelineResolution(wxConfigBase& c, int resolution) {
  WritePassageShorelineResolutionWith(resolution, [&](const char* key, int value) {
    c.Write(key, value);
  });
}
// Missing keys always mean historical GSHHG, even when importing a passage
// into a profile whose most recently used source is OSM.
inline PassageShoreline ReadPassageSource(const TiXmlElement& e) {
  const auto* source = e.Attribute("PassageShorelineSource");
  const auto* key = e.Attribute("OsmGeneration202612");
  return {source ? source : "gshhg", source && std::string(source) == "osm" && key ? key : ""};
}
inline PassageShoreline ReadPassageSource(wxConfigBase& config) {
  const auto source = config.Read("PassageShorelineSource", "gshhg").ToStdString();
  return {source, source == "osm" ? config.Read("OsmGeneration202612", "").ToStdString() : ""};
}
inline void WritePassageSource(TiXmlElement& e, const PassageShoreline& choice) {
  e.SetAttribute("PassageShorelineSource", choice.source.c_str());
  if (choice.source == "osm")
    e.SetAttribute("OsmGeneration202612", choice.generation.c_str());
  else
    e.RemoveAttribute("OsmGeneration202612");
}
inline void WritePassageSource(wxConfigBase& config, const PassageShoreline& choice) {
  config.Write("PassageShorelineSource", wxString::FromUTF8(choice.source.c_str()));
  config.Write("OsmGeneration202612", wxString::FromUTF8(choice.generation.c_str()));
}
inline wxString PassageShorelineSummary(int resolution, bool detect_land,
                                       bool chart_authoritative = false,
                                       const PassageShoreline& choice = {}) {
  if (!detect_land) return _("Land avoidance off");
  if (!chart_authoritative && choice.source == "charts")
    return _("OpenCPN chart/depth checks required");
  if (!chart_authoritative && choice.source == "osm") {
    if (!choice.ValidOsm()) return _("Invalid OpenStreetMap area");
    const auto count = std::count(choice.generation.begin() + 65, choice.generation.end(), '1');
    const auto area = count == 648 ? _("World") :
        wxString::Format(wxPLURAL("%d block", "%d blocks", count), int(count));
    return wxString::Format(_("OpenStreetMap 2026.12 / %s / %s"), area,
        wxString::FromUTF8(choice.generation.substr(0, 8).c_str())) +
        (count == 648 ? wxString() : _(" / GSHHG Low elsewhere"));
  }
  if (!chart_authoritative && choice.source != "gshhg") return _("Unknown shoreline source");
  const auto quality = wxGetTranslation(ShorelineSpecFor(resolution).quality);
  return chart_authoritative
      ? wxString::Format(_("Chart/depth checks enforced; GSHHG %s scout"), quality)
      : wxString::Format(_("GSHHG %s - all routing methods"), quality);
}
}  // namespace weather_routing
