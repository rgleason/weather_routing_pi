// SPDX-License-Identifier: GPL-3.0-or-later
#include "RouteComparisonDialog.h"
#include "WeatherRouting.h"
#include "weather_routing_pi.h"
#include "TimeZoneDisplay.h"
#include <wx/button.h>
#include <wx/fileconf.h>
#include <wx/sizer.h>
#include <wx/dcmemory.h>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <tuple>
#include <cstdlib>
#ifdef __OCPN__ANDROID__
#include "AndroidDialogHeader.h"
#endif

namespace {
namespace wr = supercpn::weather_routing;

wxString DurationText(std::int64_t seconds) {
  const auto hours = static_cast<long long>(seconds / 3600);
  auto text = wxString::Format("%lld h %02lld min", hours % 24,
                               static_cast<long long>(seconds % 3600 / 60));
  if (hours >= 24) text.Prepend(wxString::Format("%lld d ", hours / 24));
  if (seconds % 60) text += wxString::Format(" %02lld s", static_cast<long long>(seconds % 60));
  return text;
}
wxString TableDuration(std::int64_t seconds) {
  const auto hours = static_cast<long long>(seconds / 3600);
  const auto minutes = static_cast<long long>(seconds % 3600 / 60);
  const auto remainder = static_cast<long long>(seconds % 60);
  if (hours >= 24)
    return wxString::Format("%lldd %02lld:%02lld:%02lld", hours / 24, hours % 24,
                            minutes, remainder);
  return wxString::Format("%lld:%02lld:%02lld", hours, minutes, remainder);
}
wxDateTime WxTime(supercpn::weather_routing::TimePoint time) {
  return wxDateTime(static_cast<time_t>(time.time_since_epoch().count()));
}
wxString UtcText(const wxDateTime& time) {
  return marine_time::FormatInTimeZone(time, "%Y-%m-%d %H:%M:%S", "UTC", false);
}
wxString EngineTitle(const std::string& engine) {
  if (engine == "original") return _("Quick");
  if (engine == "quick2") return _("Quick2");
  if (engine == "cowboy") return _("Cowboy");
  if (engine == "quick3") return _("Quick3 recovery");
  if (engine == "quick") return _("Standard");
  if (engine == "main") return _("Professional");
  if (engine == "alternative") return _("Alternative");
  return wxString::FromUTF8(engine.c_str());
}
wxString WorstKnownText(const weather_routing::RouteComfort& comfort) {
  return comfort.worstCategory > 0 ? wxString::Format("%s %.3f",
      RouteMapOverlay::sailingConditionText(comfort.worstCategory), comfort.worstSeverity)
      : _("Unknown");
}
#ifdef __OCPN__ANDROID__
constexpr int kAndroidSortColumns[] = {4, 6, 7, 8, 9, 10, 11, 12, 2, 3, 1, 0, 14};
#endif
}

RouteComparisonDialog::RouteComparisonDialog(WeatherRouting& routing, bool partials,
                                             RouteMapOverlay* progressRoute)
    : wxDialog(&routing, wxID_ANY, partials ? _("Best partial route - Incomplete") : _("Fastest / Comfort"),
               wxDefaultPosition, wxSize(1750, 800),
               wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER), m_Routing(routing),
      m_ProgressRoute(progressRoute), m_Partials(partials) {
  if (m_Partials) m_SortColumn = 14;
  auto* layout = new wxBoxSizer(wxVERTICAL);
#ifdef __OCPN__ANDROID__
  auto* root = new wxBoxSizer(wxVERTICAL);
  m_AndroidScroll = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition,
      wxDefaultSize, wxVSCROLL | wxTAB_TRAVERSAL);
  m_AndroidScroll->SetScrollRate(0, 24);
  wxWindow* content = m_AndroidScroll;
#else
  wxWindow* content = this;
#endif
  auto* controls = new wxBoxSizer(wxHORIZONTAL);
#ifdef __OCPN__ANDROID__
  controls->Add(new wxStaticText(content, wxID_ANY, _("Fastest")), 1, wxALL, 12);
  controls->Add(new wxStaticText(content, wxID_ANY, _("Comfort")), 0, wxALL, 12);
  layout->Add(controls, 0, wxEXPAND);
  m_Slider = new wxSlider(content, wxID_ANY, 0, 0, 100);
  layout->Add(m_Slider, 0, wxEXPAND | wxLEFT | wxRIGHT, 24);
#else
  controls->Add(new wxStaticText(content, wxID_ANY, _("Fastest")), 0,
                wxALIGN_CENTER_VERTICAL | wxALL, 6);
  m_Slider = new wxSlider(content, wxID_ANY, 0, 0, 100);
  controls->Add(m_Slider, 1, wxEXPAND | wxALL, 6);
  controls->Add(new wxStaticText(content, wxID_ANY, _("Most comfortable")), 0,
                wxALIGN_CENTER_VERTICAL | wxALL, 6);
#endif
  m_Order = new wxChoice(content, wxID_ANY);
  m_Order->Append(_("Fastest first")); m_Order->Append(_("Comfort first"));
#ifdef __OCPN__ANDROID__
  for (const auto& label : {_("Average discomfort"), _("Difficult duration"),
       _("Worst known leg"), _("Longest difficult spell"), _("Wave coverage"),
       _("Missing waves"), _("Departure UTC"), m_Partials ? _("Endpoint time UTC") : _("ETA UTC"), _("Engine"), _("ID")})
    m_Order->Append(label);
  if (m_Partials) m_Order->Append(_("Remaining distance first"));
#endif
  m_Order->SetSelection(0);
#ifdef __OCPN__ANDROID__
  if (m_Partials) m_Order->SetSelection(12);
  layout->Add(m_Order, 0, wxEXPAND | wxALL, 12);
#else
  controls->Add(m_Order, 0, wxALIGN_CENTER_VERTICAL | wxALL, 6);
  layout->Add(controls, 0, wxEXPAND);
#endif
  m_WindOnly = new wxCheckBox(content, wxID_ANY, _("Rank by wind comfort only"));
  auto* config = GetOCPNConfigObject();
  m_WindOnly->SetValue(!config || config->ReadBool(
      "/PlugIns/WeatherRouting/ComfortComparisonWindOnly", true));
  m_WindOnly->SetToolTip(_("Exclude waves from comfort ranking. The worst known leg still includes available waves. Route validation is unchanged."));
  layout->Add(m_WindOnly, 0, wxALL, 6);
  auto* explorationHelp = new wxStaticText(content, wxID_ANY,
      _("Enable additional fastest / comfort alternatives in the routing configuration before computing. Applies to every individual engine, Auto and All."));
  explorationHelp->Wrap(1100);
#ifdef __OCPN__ANDROID__
  explorationHelp->SetLabel(_("Enable alternatives in Plan > Engine before computing. Applies to every individual engine, Auto and All."));
  m_AndroidExplorationHelp = explorationHelp;
#endif
  if (m_Partials) explorationHelp->SetLabel(_("All failed to reach the destination. These retained prefixes passed independent replay and the enabled safety checks against the calculation's inputs. No final connection or destination ETA is implied. Recompute after changing inputs."));
  if (m_Partials) explorationHelp->Wrap(1100);
  layout->Add(explorationHelp, 0, wxLEFT | wxRIGHT | wxBOTTOM | wxEXPAND, 6);
#ifdef __OCPN__ANDROID__
  m_AndroidCandidate = new wxChoice(content, wxID_ANY);
  layout->Add(m_AndroidCandidate, 0, wxEXPAND | wxALL, 12);
  m_AndroidCandidate->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
    const int row = m_AndroidCandidate->GetSelection();
    if (!m_Updating && row >= 0 && row < m_List->GetItemCount())
      Preview(m_List->GetItemData(row));
  });
#endif
  m_Summary = new wxStaticText(content, wxID_ANY, wxEmptyString);
  layout->Add(m_Summary, 0, wxEXPAND | wxALL, 6);
  m_List = new wxListCtrl(this, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                          wxLC_REPORT | wxLC_SINGLE_SEL);
  auto tableFont = m_List->GetFont(); tableFont.SetPointSize(11); m_List->SetFont(tableFont);
  const wxString columns[] = {_("ID"), _("Engine"), _("Departure UTC"), _("ETA UTC"),
      _("Passage"), _("Extra time"), _("Exposure"), _("Average"), _("Difficult"),
      _("Worst known (wind + waves)"), _("Longest difficult"), _("Wave coverage"),
      _("Missing waves"), _("Validation")};
  for (unsigned i = 0; i < std::size(columns); ++i)
    m_List->InsertColumn(i, columns[i], wxLIST_FORMAT_LEFT,
                         i == 2 || i == 3 ? 180 : i == 4 || i == 10 ? 140 : i == 0 ? 75 : 110);
  if (m_Partials) {
    wxListItem heading; heading.SetText(_("Endpoint time UTC")); m_List->SetColumn(3, heading);
    m_List->InsertColumn(14, _("Remaining NM (straight line)"));
    m_List->InsertColumn(15, _("Actual endpoint"));
    m_List->InsertColumn(16, _("Search stage"));
  } else {
    m_List->InsertColumn(14, _("Distance (NM)"));
    m_List->InsertColumn(15, _("GRIB wind"));
    m_List->InsertColumn(16, _("Climatology in GRIB gaps"));
    m_List->InsertColumn(17, _("Climatology after forecast"));
  }
#ifdef __OCPN__ANDROID__
  // Keep the shared row model and selection handlers; present its values as
  // touch-readable details instead of a fourteen-column desktop table.
  m_List->Hide();
  m_AndroidDetails = new wxStaticText(content, wxID_ANY, wxEmptyString);
  layout->Add(m_AndroidDetails, 0, wxEXPAND | wxALL, 12);
#else
  layout->Add(m_List, 1, wxEXPAND | wxALL, 6);
#endif
  auto* note = new wxStaticText(content, wxID_ANY,
#ifdef __OCPN__ANDROID__
      _("Choose a candidate to select its validated route. The slider allows extra passage time for comfort. "
        "With alternatives enabled, any engine can search for up to four useful extra routes per departure. "
        "Wind + wave ranking requires complete wind and wave-height coverage; gaps remain unknown. "
        "Wind-only ranking excludes waves, while the worst known leg still includes available waves."));
  m_AndroidNote = note;
#else
      _("Choose a row to show that validated route immediately. Slider sets an extra-time allowance. "
        "Table durations show days when needed, then hours:minutes:seconds. Exposure accumulates condition severity over time (severity-hours). "
        "Wind + wave ranking requires wind and wave height at every route-leg sample (100% coverage). "
        "Coastal wave-grid gaps can prevent this even when the GRIB contains waves. "
        "Rank by wind comfort only to compare without waves. Worst known leg always includes available waves; "
        "conditions in gaps remain unknown. Coverage and missing-wave duration are weighted by leg duration."));
  note->Wrap(1050);
#endif
  layout->Add(note, 0, wxEXPAND | wxALL, 6);
  if (m_Partials) note->SetLabel(_("Incomplete - destination not reached. The dashed trace ends at its actual endpoint and obeys the route's eye visibility control. Fastest / Comfort selects among endpoints within the independent replay's 0.15 NM positional tolerance of the closest retained prefix. Other retained endpoints remain available for inspection. Unknown waves remain unknown. This is failed-search output, not a completed passage."));
  if (m_Partials) note->Wrap(1050);
  if (!m_Partials) {
    auto* actions = new wxBoxSizer(wxHORIZONTAL);
    auto* refresh = new wxButton(content, wxID_ANY, _("Refresh candidates"));
    m_Export = new wxButton(content, wxID_ANY, _("Export selected GPX"));
    m_Export->Disable();
    actions->Add(refresh, 1, wxALL | wxEXPAND, 5);
    actions->Add(m_Export, 1, wxALL | wxEXPAND, 5);
    layout->Add(actions, 0, wxEXPAND);
    refresh->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { RefreshCandidates(); });
    m_Export->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { ExportSelected(); });
  }
#ifdef __OCPN__ANDROID__
  layout->AddSpacer(32);
  // wxQt's native scrollbar overlays the reported client area. Reserve its
  // inset just as the existing Android route-setup pages do.
  auto* scrollContent = new wxBoxSizer(wxHORIZONTAL);
  scrollContent->Add(layout, 1, wxEXPAND);
  scrollContent->AddSpacer(40);
  m_AndroidScroll->SetSizer(scrollContent);
  root->Add(m_AndroidScroll, 1, wxEXPAND);
  auto* showChart = new wxButton(this, wxID_ANY, _("Show selected on chart"));
  m_AndroidShowChart = showChart;
  root->Add(showChart, 0, wxEXPAND | wxALL, 8);
  showChart->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
    for (const auto& entry : m_Entries)
      if (entry.metric.id == m_PreviewId) {
        for (const auto& segment : entry.segments) if (!Current(segment)) {
          Preview(&entry - m_Entries.data()); return;
        }
        if (entry.previousCalculation) return;
        m_Routing.ShowAndroidRouteOnChart();
        Destroy(); return;
      }
  });
  SetSizer(root);
  WR_StyleAndroidControls(this);
  m_Slider->SetMinSize(wxSize(0, 72));
  m_Slider->GetHandle()->setStyleSheet(
      "QSlider::groove:horizontal { height: 8px; background: #9fb9c6; border-radius: 4px; } "
      "QSlider::handle:horizontal { width: 34px; margin: -13px 0; background: #176d86; border-radius: 17px; }");
  WR_EnableAndroidSlider(m_Slider, [this]() { if (!m_Updating) Choose(); });
  WR_AddAndroidDoneHeader(this, m_Partials ? _("Best partial route - Incomplete") : _("Fastest / Comfort"), [this]() { Destroy(); });
  const wxWeakRef<RouteComparisonDialog> weakDialog(this);
  Bind(wxEVT_SIZE, [weakDialog](wxSizeEvent& event) {
    if (weakDialog) weakDialog->CallAfter([weakDialog]() {
      if (weakDialog) weakDialog->RefreshAndroidComparison();
    });
    event.Skip();
  });
#else
  auto* close = new wxButton(this, wxID_CLOSE, _("Close"));
  layout->Add(close, 0, wxALIGN_RIGHT | wxALL, 6);
  SetSizer(layout);
  close->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Destroy(); });
#endif
  Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent&) { Destroy(); });
  m_Slider->Bind(wxEVT_SLIDER, [this](wxCommandEvent&) { Choose(); });
  m_WindOnly->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
    if (auto* config = GetOCPNConfigObject()) {
      config->Write("/PlugIns/WeatherRouting/ComfortComparisonWindOnly", m_WindOnly->GetValue());
      config->Flush();
    }
    Populate(); Choose();
  });
  m_Order->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
#ifdef __OCPN__ANDROID__
    m_SortColumn = kAndroidSortColumns[m_Order->GetSelection()];
#else
    m_SortColumn = m_Order->GetSelection() == 0 ? 4 : 6;
#endif
    m_Ascending = true; Populate(); Choose();
  });
  m_List->Bind(wxEVT_LIST_COL_CLICK, [this](wxListEvent& event) {
    if (event.GetColumn() == m_SortColumn) m_Ascending = !m_Ascending;
    else { m_SortColumn = event.GetColumn(); m_Ascending = true; }
    Populate();
  });
  m_List->Bind(wxEVT_LIST_ITEM_SELECTED, [this](wxListEvent& event) {
    if (!m_Updating) Preview(m_List->GetItemData(event.GetIndex()));
  });
  Collect(); Populate(); Choose();
  wxString partialContract;
  if (m_Partials && wxGetEnv("WR_HEADLESS_PARTIAL_CONTRACT", &partialContract) &&
      partialContract == "1" && wxGetEnv("WR_HEADLESS_ROUTE_TEST", &partialContract))
    RunPartialHostContract();
  wxString contract, scenario;
  if (wxGetEnv("WR_HEADLESS_COMFORT_CONTRACT", &contract) &&
      !contract.empty() && wxGetEnv("WR_HEADLESS_SCENARIO", &scenario) && !scenario.empty())
    CallAfter([this, lifecycle = contract == "lifecycle"] { RunHostContract(lifecycle); });
}

void RouteComparisonDialog::RunPartialHostContract() {
  bool passed = m_Partials && !m_Entries.empty();
  wxString output;
  wxGetEnv("WR_HEADLESS_PARTIAL_ARTIFACT_DIR", &output);
  for (long row = 0; row < m_List->GetItemCount(); ++row) {
    wxListEvent event(wxEVT_LIST_ITEM_SELECTED, m_List->GetId());
    event.m_itemIndex = row; m_List->GetEventHandler()->ProcessEvent(event);
    const auto& entry = m_Entries[m_List->GetItemData(row)];
    auto* owner = entry.segments.front().owner;
    passed = passed && owner->HasSelectedPartial() && !owner->ReachedDestination() &&
        owner->Finished() && !owner->EndTime().IsValid() && owner->GetPlotData().empty() &&
        owner->RetainedCandidates().empty() && m_Summary->GetLabel().Contains("Incomplete") &&
        m_List->GetItemText(row, 13).Contains("Incomplete");
  }
  for (bool windOnly : {false, true}) {
    m_WindOnly->SetValue(windOnly); Populate();
    for (int value : {0, 25, 50, 75, 100}) {
      m_Slider->SetValue(value); Choose();
      passed = passed && m_PreviewId == m_Entries[Selection().selected].metric.id;
    }
  }
  if (!m_Entries.empty()) {
    auto* owner = m_Entries.front().segments.front().owner;
    const auto failure = owner->GetDiagnosticError();
    const auto configuration = owner->GetConfiguration();
    owner->CancellationFlag()->store(true);
    passed = passed && owner->PartialCandidates().empty();
    owner->CancellationFlag()->store(false);
    m_Slider->SetValue(0); Choose();
    const auto& chosen = m_Entries[Selection().selected].segments.front().candidate;
    if (!output.empty()) {
      std::ofstream legs((output + "/selected-partial.csv").ToStdString());
      legs << "start_lat,start_lon,end_lat,end_lon,start_epoch,end_epoch\n" << std::setprecision(15);
      for (const auto& leg : chosen.result->legs)
        legs << leg.start.latitude << ',' << leg.start.longitude << ',' << leg.end.latitude << ',' <<
          leg.end.longitude << ',' << leg.startTime.time_since_epoch().count() << ',' <<
          leg.endTime.time_since_epoch().count() << '\n';
    }
    PlugIn_ViewPort vp{};
    const auto end = chosen.result->legs.back().end;
    vp.clat = (configuration.StartLat + end.latitude) / 2;
    vp.clon = configuration.StartLon + weather_routing::wr::normalizeLongitude(end.longitude - configuration.StartLon) / 2;
    vp.pix_width = 1000; vp.pix_height = 700; vp.bValid = true;
    vp.rv_rect = wxRect(0, 0, 1000, 700); vp.m_projection_type = PI_PROJECTION_MERCATOR;
    vp.view_scale_ppm = 500. / std::max(1000., 1852. * weather_routing::wr::distanceNm(
        {configuration.StartLat, configuration.StartLon}, end));
    const auto render = [&](bool visible, const wxString& name) {
      m_Routing.SetRouteVisibility(owner, visible);
      wxBitmap bitmap(1000, 700);
      wxMemoryDC memory(bitmap); memory.SetBackground(*wxWHITE_BRUSH); memory.Clear();
      piDC dc(memory);
      m_Routing.Render(dc, vp);
      memory.SelectObject(wxNullBitmap);
      const auto image = bitmap.ConvertToImage();
      unsigned nonWhite = 0;
      for (int y = 0; y < 700; ++y) for (int x = 0; x < 1000; ++x)
        if (image.GetGreen(x,y) > image.GetRed(x,y) + 40 &&
            image.GetBlue(x,y) > image.GetRed(x,y) + 40) ++nonWhite;
      if (!output.empty()) image.SaveFile(output + "/" + name + ".png", wxBITMAP_TYPE_PNG);
      return nonWhite;
    };
    const auto shown = render(true, "partial-visible"), hidden = render(false, "partial-hidden");
    passed = passed && shown > 10 && hidden == 0 && owner->HasSelectedPartial() &&
        owner->GetDiagnosticError() == failure;
    m_Routing.SetRouteVisibility(owner, true);
    // Configuration edits invalidate the result, including open comparisons.
    owner->SetConfiguration(configuration); Preview(0);
    passed = passed && owner->PartialCandidates().empty() &&
        m_Summary->GetLabel().Contains("Results changed");
    owner->Clear();
    passed = passed && !owner->HasSelectedPartial() && owner->PartialCandidates().empty();
  }
  wxLogMessage("WR_PARTIAL_UI_CONTRACT passed=%d rows=%lu completed_output=0", passed ? 1 : 0,
      static_cast<unsigned long>(m_Entries.size()));
  wxLog::FlushActive();
  if (!passed) std::_Exit(4);
}

void RouteComparisonDialog::RunHostContract(bool lifecycle) {
  bool passed = !m_Entries.empty() && TableDuration(86399) == "23:59:59" &&
      TableDuration(86400) == "1d 00:00:00" &&
      TableDuration(558 * 3600 + 25 * 60 + 4) == "23d 06:25:04" &&
      DurationText(558 * 3600 + 25 * 60 + 4) == "23 d 6 h 25 min 04 s";
  const bool initialWindOnly = m_WindOnly->GetValue();
  wxString expectedWindOnly;
  if (wxGetEnv("WR_HEADLESS_EXPECTED_COMPARISON_WIND_ONLY", &expectedWindOnly))
    passed = passed && initialWindOnly == (expectedWindOnly == "1");
  wxString expectedUtc;
  wxGetEnv("WR_HEADLESS_EXPECTED_COMPARISON_UTC", &expectedUtc);
  for (long row = 0; row < m_List->GetItemCount(); ++row) {
    wxListEvent event(wxEVT_LIST_ITEM_SELECTED, m_List->GetId());
    event.m_itemIndex = row; m_List->GetEventHandler()->ProcessEvent(event);
    const auto& entry = m_Entries[m_List->GetItemData(row)];
    passed = passed && m_PreviewId == entry.metric.id &&
        m_List->GetItemText(row, 4) == TableDuration(entry.metric.elapsedSeconds);
    if (!expectedUtc.empty())
      passed = passed && m_List->GetItemText(row, 2) == expectedUtc;
    for (const auto& segment : entry.segments) {
      const auto& legs = segment.candidate.result->legs;
      passed = passed && segment.owner->SelectedRetainedCandidateId() == segment.candidate.id &&
          segment.owner->EndTime() == WxTime(legs.back().endTime) &&
          segment.owner->GetPlotData().size() == legs.size();
      if (segment.candidate.result->engineIdentity == "quick3")
        passed = passed && entry.engine == _("Quick3 recovery") &&
            segment.owner->GetComputedSearchSettings().selectedEngine == "quick3";
    }
  }
  for (bool windOnly : {initialWindOnly, !initialWindOnly}) {
    m_WindOnly->SetValue(windOnly);
    wxCommandEvent mode(wxEVT_CHECKBOX, m_WindOnly->GetId());
    m_WindOnly->GetEventHandler()->ProcessEvent(mode);
    if (auto* config = GetOCPNConfigObject())
      passed = passed && config->ReadBool(
          "/PlugIns/WeatherRouting/ComfortComparisonWindOnly", !windOnly) == windOnly;
    for (long row = 0; row < m_List->GetItemCount(); ++row) {
      const auto& full = m_Entries[m_List->GetItemData(row)].fullComfort;
      passed = passed && m_List->GetItemText(row, 9) == WorstKnownText(full) &&
          m_List->GetItemText(row, 12) == TableDuration(full.durationSeconds - full.waveCoveredSeconds);
    }
    for (int value = 0; value <= 100; value += 5) {
      m_Slider->SetValue(value);
      wxCommandEvent event(wxEVT_SLIDER, m_Slider->GetId());
      m_Slider->GetEventHandler()->ProcessEvent(event);
      std::vector<weather_routing::RouteComparisonMetric> metrics;
      for (const auto& entry : m_Entries) metrics.push_back(entry.metric);
      const auto selected = weather_routing::SelectComfortCandidate(metrics, value);
      passed = passed && m_PreviewId == metrics[selected.selected].id;
      const auto& full = m_Entries[selected.selected].fullComfort;
      passed = passed && m_Summary->GetLabel().Contains(
          wxString::Format(_("Missing waves: %s."), DurationText(full.durationSeconds - full.waveCoveredSeconds)));
      if (full.worstCategory > 0)
        passed = passed && m_Summary->GetLabel().Contains(wxString::Format(
            _("Worst known leg, including available waves: #%lu, %s, severity %.3f"),
            static_cast<unsigned long>(full.worstLegIndex + 1),
            RouteMapOverlay::sailingConditionText(full.worstCategory), full.worstSeverity));
    }
  }
  for (int column : {4, 6, 9, 12, 2}) {
    wxListEvent sort(wxEVT_LIST_COL_CLICK, m_List->GetId());
    sort.m_col = column; m_List->GetEventHandler()->ProcessEvent(sort);
  }
  if (lifecycle && !m_Entries.empty()) {
    // Dedicated headless fixture only: prove that a dialog holding immutable
    // snapshots never dereferences its removed owner.
    auto* owner = m_Entries.front().segments.front().owner;
    m_Routing.DeleteRouteMaps({owner});
    Preview(0);
    passed = passed && !m_Slider->IsEnabled() &&
        m_Summary->GetLabel().Contains("Results changed");
  }
  wxLogMessage("WR_COMFORT_UI_CONTRACT passed=%d rows=%lu lifecycle=%d initial_wind_only=%d",
      passed ? 1 : 0, static_cast<unsigned long>(m_Entries.size()), lifecycle ? 1 : 0,
      initialWindOnly ? 1 : 0);
  wxLog::FlushActive();
  if (!passed) std::_Exit(4);
}

void RouteComparisonDialog::RefreshCandidates(bool selectBest) {
  Collect();
  Populate();
  const auto selected = std::find_if(m_Entries.begin(), m_Entries.end(),
      [&](const auto& entry) { return entry.metric.id == m_PreviewId; });
  if (selected != m_Entries.end()) Preview(selected - m_Entries.begin());
  else if (selectBest || m_Entries.empty()) Choose();
  else {
    m_PreviewId.clear();
    if (m_Export) m_Export->Disable();
    m_Summary->SetLabel(_("Select a candidate to view its details."));
#ifdef __OCPN__ANDROID__
    RefreshAndroidComparison();
#endif
  }
}

void RouteComparisonDialog::Collect() {
  m_Entries.clear();
  auto selected = m_Routing.CurrentRouteMaps();
  if (m_ProgressRoute) {
    selected.clear();
    if (m_Routing.RouteMapIsManaged(m_ProgressRoute)) selected.push_back(m_ProgressRoute);
  }
  if (selected.empty()) return;
  const auto anchor = selected.front()->GetConfiguration();
  if (m_Partials) {
    if (selected.size() != 1) return;
    auto* owner = selected.front();
    for (const auto& candidate : owner->PartialCandidates()) {
      Entry entry;
      entry.segments.push_back({owner, owner->ModernProgressGeneration(), candidate});
      entry.metric = {candidate.id, candidate.result->metrics.elapsed.count(), candidate.comfort};
      entry.fullComfort = candidate.comfort; entry.windComfort = candidate.windOnlyComfort;
      entry.engine = EngineTitle(candidate.result->engineIdentity);
      entry.departure = WxTime(candidate.result->legs.front().startTime);
      entry.eta = WxTime(candidate.result->legs.back().endTime);
      m_Entries.push_back(std::move(entry));
    }
    return;
  }
  const auto addItinerary = [&](const std::vector<RouteMapOverlay*>& routes) {
    Entry entry;
    std::vector<weather_routing::wr::RouteLeg> legs;
    for (auto* owner : routes) {
      const bool previous = owner->HasPreviousCalculationCandidates();
      const auto candidates = previous ? owner->ComparisonCandidates() : owner->RetainedCandidates();
      if (candidates.empty()) return;
      const auto chosen = owner->SelectedRetainedCandidateId();
      const auto it = std::find_if(candidates.begin(), candidates.end(),
          [&](const auto& c) { return c.id == chosen; });
      if (it == candidates.end()) return;
      const auto& next = it->result->legs;
      if (!legs.empty()) {
        if (next.front().startTime < legs.back().endTime) return;
        if (next.front().startTime > legs.back().endTime) {
          weather_routing::wr::RouteLeg gap;
          gap.start = gap.end = legs.back().end;
          gap.startTime = legs.back().endTime; gap.endTime = next.front().startTime;
          gap.wind.eastKnots = std::numeric_limits<double>::quiet_NaN();
          legs.push_back(gap); // Unmodelled stop is unknown, never calm.
        }
      }
      legs.insert(legs.end(), next.begin(), next.end());
      entry.segments.push_back({owner, owner->ModernProgressGeneration(), *it});
      entry.previousCalculation |= previous;
      if (!entry.metric.id.empty()) entry.metric.id += "+";
      entry.metric.id += it->id;
    }
    if (legs.empty()) return;
    entry.fullComfort = weather_routing::CalculateRouteComfort(legs);
    entry.windComfort = weather_routing::CalculateRouteComfort(legs, true);
    entry.metric.comfort = entry.fullComfort;
    entry.metric.elapsedSeconds = (legs.back().endTime - legs.front().startTime).count();
    entry.departure = WxTime(legs.front().startTime); entry.eta = WxTime(legs.back().endTime);
    entry.engine = _("Complete itinerary");
    m_Entries.push_back(std::move(entry));
  };
  if (anchor.IsMultiLegGenerated && !m_ProgressRoute) {
    bool family = false;
    for (const auto& itinerary : m_Routing.m_MultiLegOptimizationCandidates) {
      if (!itinerary.complete || itinerary.routes.empty()) continue;
      bool belongs = false;
      for (auto* owner : itinerary.routes)
        if (std::find(selected.begin(), selected.end(), owner) != selected.end()) belongs = true;
      if (belongs) { family = true; break; }
    }
    if (family) {
      for (const auto& itinerary : m_Routing.m_MultiLegOptimizationCandidates)
        if (itinerary.complete) addItinerary(itinerary.routes);
    } else {
      const auto routes = m_Routing.GetMultiLegGroupRoutes(anchor.MultiLegGroupId);
      addItinerary(routes);
    }
    return;
  }
  const auto add = [&](RouteMapOverlay* owner) {
    for (const auto& candidate : owner->ComparisonCandidates()) {
      Entry entry;
      entry.segments.push_back({owner, owner->ModernProgressGeneration(), candidate});
      entry.previousCalculation = owner->HasPreviousCalculationCandidates();
      entry.metric = {candidate.id, candidate.result->metrics.elapsed.count(), candidate.comfort};
      entry.fullComfort = candidate.comfort;
      entry.windComfort = candidate.windOnlyComfort;
      entry.engine = EngineTitle(candidate.result->engineIdentity);
      if (candidate.result->portfolioEngineIdentity == "combination")
        entry.engine = wxString::Format(_("Combination (%s)"), entry.engine);
      if (candidate.result->searchVariant == "comfort-wind") entry.engine += _(" (comfort: wind)");
      if (candidate.result->searchVariant == "comfort-waves") entry.engine += _(" (comfort: wind + waves)");
      entry.departure = WxTime(candidate.result->legs.front().startTime);
      entry.eta = WxTime(candidate.result->legs.back().endTime);
      m_Entries.push_back(std::move(entry));
    }
  };
  // A departure family is generated from one voyage configuration. Never mix
  // unrelated voyages merely because they happen to be in the main table.
  if (!anchor.DepartureTimeOptimizationGroupId.empty()) {
    for (auto* route : m_Routing.m_WeatherRoutes)
      if (route->routemapoverlay->GetConfiguration().DepartureTimeOptimizationGroupId ==
          anchor.DepartureTimeOptimizationGroupId) add(route->routemapoverlay);
  } else {
    for (auto* owner : selected) {
      const auto c = owner->GetConfiguration();
      if (c.StartLat == anchor.StartLat && c.StartLon == anchor.StartLon &&
          c.EndLat == anchor.EndLat && c.EndLon == anchor.EndLon &&
          c.boatFileName == anchor.boatFileName && c.TimeMode == anchor.TimeMode)
        add(owner);
    }
  }
}

namespace {
double CandidateDistance(const auto& entry) {
  return std::accumulate(entry.segments.begin(), entry.segments.end(), 0.0,
      [](double total, const auto& segment) {
        return total + segment.candidate.result->metrics.distanceNm;
      });
}

std::int64_t CandidateWindDuration(const auto& entry,
                                   wr::Duration wr::EnvironmentalSourceUsage::*field) {
  return std::accumulate(entry.segments.begin(), entry.segments.end(), std::int64_t{},
      [field](std::int64_t seconds, const auto& segment) {
        return seconds + (segment.candidate.result->validation.environment.*field).count();
      });
}
} // namespace

void RouteComparisonDialog::Populate() {
  m_Updating = true;
  for (auto& entry : m_Entries)
    entry.metric.comfort = m_WindOnly->GetValue() ? entry.windComfort : entry.fullComfort;
  std::vector<std::size_t> order(m_Entries.size());
  std::iota(order.begin(), order.end(), 0);
  const auto number = [&](const Entry& e) -> double {
    const auto& c = e.metric.comfort;
    switch (m_SortColumn) {
      case 2: return e.departure.GetTicks();
      case 3: return e.eta.GetTicks();
      case 6: return c.comparable() ? c.exposureHours : std::numeric_limits<double>::infinity();
      case 7: return c.comparable() ? c.averageDiscomfort : std::numeric_limits<double>::infinity();
      case 8: return c.categorySeconds[3];
      case 9: return e.fullComfort.worstSeverity;
      case 10: return c.longestDifficultSeconds;
      case 11: return e.fullComfort.durationSeconds > 0 ?
          double(e.fullComfort.waveCoveredSeconds) / e.fullComfort.durationSeconds : 0;
      case 12: return e.fullComfort.durationSeconds - e.fullComfort.waveCoveredSeconds;
      case 14: return m_Partials ? e.segments.front().candidate.remainingNm : CandidateDistance(e);
      case 15:
        if (!m_Partials) return CandidateWindDuration(e, &wr::EnvironmentalSourceUsage::gribWindDuration);
        break;
      case 16:
        if (!m_Partials) return CandidateWindDuration(e, &wr::EnvironmentalSourceUsage::climatologyWindGapDuration);
        break;
      case 17:
        return CandidateWindDuration(e, &wr::EnvironmentalSourceUsage::climatologyWindAfterForecastDuration);
      default: break;
    }
    return e.metric.elapsedSeconds;
  };
  std::stable_sort(order.begin(), order.end(), [&](auto a, auto b) {
    if (m_SortColumn == 0 || m_SortColumn == 1) {
      const auto x = m_SortColumn == 0 ? wxString::FromUTF8(m_Entries[a].metric.id.c_str()) : m_Entries[a].engine;
      const auto y = m_SortColumn == 0 ? wxString::FromUTF8(m_Entries[b].metric.id.c_str()) : m_Entries[b].engine;
      return m_Ascending ? x < y : x > y;
    }
    const double x = number(m_Entries[a]), y = number(m_Entries[b]);
    if (x != y) return m_Ascending ? x < y : x > y;
    if (m_SortColumn == 4 || m_SortColumn == 5) {
      const auto& cx = m_Entries[a].metric.comfort;
      const auto& cy = m_Entries[b].metric.comfort;
      if (cx.comparable() != cy.comparable()) return cx.comparable();
      if (cx.exposureHours != cy.exposureHours) return cx.exposureHours < cy.exposureHours;
    }
    return m_Entries[a].metric.elapsedSeconds < m_Entries[b].metric.elapsedSeconds;
  });
  std::int64_t fastest = std::numeric_limits<std::int64_t>::max();
  for (const auto& e : m_Entries) fastest = std::min(fastest, e.metric.elapsedSeconds);
  m_List->Freeze(); m_List->DeleteAllItems(); m_RowValues.clear();
  for (auto index : order) {
    const auto& e = m_Entries[index]; const auto& c = e.metric.comfort;
    m_RowValues.push_back({wxString::FromUTF8(e.metric.id.c_str()), e.engine,
        UtcText(e.departure), UtcText(e.eta), TableDuration(e.metric.elapsedSeconds),
        TableDuration(e.metric.elapsedSeconds - fastest),
        c.comparable() ? wxString::Format("%.3f", c.exposureHours) : _("Incomplete"),
        c.comparable() ? wxString::Format("%.3f", c.averageDiscomfort) : _("Incomplete"),
        c.comparable() ? TableDuration(c.categorySeconds[3]) : _("Incomplete"),
        WorstKnownText(e.fullComfort),
        c.comparable() ? TableDuration(c.longestDifficultSeconds) : _("Incomplete"),
        wxString::Format("%.0f%%", e.fullComfort.durationSeconds > 0 ?
            100.0 * e.fullComfort.waveCoveredSeconds / e.fullComfort.durationSeconds : 0.0),
        TableDuration(e.fullComfort.durationSeconds - e.fullComfort.waveCoveredSeconds),
        m_Partials ? _("Prefix pass - Incomplete") :
        e.previousCalculation ? _("Previous calculation") : _("Pass")});
    if (m_Partials) {
      const auto& candidate = e.segments.front().candidate;
      const auto end = candidate.result->legs.back().end;
      m_RowValues.back().push_back(wxString::Format("%.3f", candidate.remainingNm));
      m_RowValues.back().push_back(wxString::Format("%.5f, %.5f", end.latitude, end.longitude));
      m_RowValues.back().push_back(wxString::FromUTF8(candidate.partialStage.c_str()));
    } else {
      m_RowValues.back().push_back(wxString::Format("%.1f", CandidateDistance(e)));
      for (auto field : {&wr::EnvironmentalSourceUsage::gribWindDuration,
                         &wr::EnvironmentalSourceUsage::climatologyWindGapDuration,
                         &wr::EnvironmentalSourceUsage::climatologyWindAfterForecastDuration})
        m_RowValues.back().push_back(TableDuration(CandidateWindDuration(e, field)));
    }
    const auto& values = m_RowValues.back();
    const long row = m_List->InsertItem(m_List->GetItemCount(), values.front());
    m_List->SetItemData(row, index);
    for (std::size_t column = 1; column < values.size(); ++column)
      m_List->SetItem(row, column, values[column]);
    if (e.metric.id == m_PreviewId) m_List->SetItemState(row, wxLIST_STATE_SELECTED, wxLIST_STATE_SELECTED);
  }
  for (int column = 0; column < m_List->GetColumnCount(); ++column) {
    wxListItem heading; heading.SetMask(wxLIST_MASK_TEXT); m_List->GetColumn(column, heading);
    int width = m_List->GetTextExtent(heading.GetText()).x;
    for (long row = 0; row < m_List->GetItemCount(); ++row)
      width = std::max(width, m_List->GetTextExtent(m_RowValues[row][column]).x);
    m_List->SetColumnWidth(column, std::min(column == 0 ? 160 : 260, width + 24));
  }
  m_List->Thaw(); m_Updating = false;
#ifdef __OCPN__ANDROID__
  RefreshAndroidComparison();
#endif
}

void RouteComparisonDialog::Choose() {
  if (m_Entries.empty()) {
    m_PreviewId.clear();
    if (m_Export) m_Export->Disable();
    m_Summary->SetLabel(m_Partials ? _("No validated partial candidates. Complete an unsuccessful departure-time All run first.") : _("No completed validated candidates. Compute All, or select completed departure results."));
    m_Slider->Disable();
#ifdef __OCPN__ANDROID__
    RefreshAndroidComparison();
#endif
    return;
  }
  std::vector<weather_routing::RouteComparisonMetric> metrics;
  for (const auto& entry : m_Entries) metrics.push_back(entry.metric);
  const auto selection = Selection();
  m_Slider->Enable(selection.tradeOffAvailable);
  Preview(selection.selected);
}

weather_routing::RouteComparisonSelection RouteComparisonDialog::Selection() const {
  std::vector<weather_routing::RouteComparisonMetric> metrics;
  std::vector<double> remaining;
  for (std::size_t i = 0; i < m_Entries.size(); ++i) {
    metrics.push_back(m_Entries[i].metric);
    if (m_Partials) remaining.push_back(m_Entries[i].segments.front().candidate.remainingNm);
  }
  return m_Partials ? weather_routing::SelectPartialComfortCandidate(metrics, remaining,
      m_Slider->GetValue(), weather_routing::wr::kReplayEndpointToleranceNm) :
      weather_routing::SelectComfortCandidate(metrics, m_Slider->GetValue());
}

bool RouteComparisonDialog::Current(const Segment& segment) const {
  bool alive = false;
  for (auto* route : m_Routing.m_WeatherRoutes)
    if (route->routemapoverlay == segment.owner) { alive = true; break; }
  if (!alive) return false;
  if (segment.owner->ModernProgressGeneration() != segment.generation)
    return false;
  for (const auto& c : (m_Partials ? segment.owner->PartialCandidates() :
                                   segment.owner->ComparisonCandidates()))
    if (c.id == segment.candidate.id) return true;
  return false;
}

void RouteComparisonDialog::Preview(std::size_t index) {
  if (index >= m_Entries.size()) return;
  const auto& entry = m_Entries[index];
  for (const auto& segment : entry.segments)
    if (!Current(segment)) {
      m_Summary->SetLabel(_("Results changed or were removed. Refresh candidates."));
      m_Slider->Disable();
      if (m_Export) m_Export->Disable();
#ifdef __OCPN__ANDROID__
      RefreshAndroidComparison();
#endif
      return;
    }
  const auto started = std::chrono::steady_clock::now();
  const bool previous = std::any_of(entry.segments.begin(), entry.segments.end(),
      [](const auto& segment) { return segment.owner->HasPreviousCalculationCandidates(); });
  if (previous) {
    m_PreviewId = entry.metric.id;
  } else if (m_PreviewId != entry.metric.id) {
    m_Routing.m_positionOnRoute = nullptr;
    for (const auto& segment : entry.segments) {
      if (!(m_Partials ? segment.owner->SelectPartialCandidate(segment.candidate.id) :
                         segment.owner->SelectRetainedCandidate(segment.candidate.id))) return;
      if (!segment.owner->Running()) m_Routing.UpdateRouteMap(segment.owner);
    }
    m_PreviewId = entry.metric.id;
    m_Routing.m_bSkipUpdateCurrentItems = true;
    auto* list = m_Routing.m_panel->m_lWeatherRoutes;
    for (long row = 0; row < list->GetItemCount(); ++row) {
      auto* route = reinterpret_cast<WeatherRoute*>(wxUIntToPtr(list->GetItemData(row)));
      const bool selected = std::any_of(entry.segments.begin(), entry.segments.end(),
          [&](const Segment& s) { return s.owner == route->routemapoverlay; });
      list->SetItemState(row, selected ? wxLIST_STATE_SELECTED : 0, wxLIST_STATE_SELECTED);
    }
    m_Routing.m_bSkipUpdateCurrentItems = false;
    m_Routing.OnWeatherRouteSelected();
    RequestRefresh(m_Routing.m_weather_routing_pi.GetParentWindow());
    wxLogMessage("WR_COMFORT_PREVIEW id=%s refresh_ms=%.3f search_restarted=0",
        wxString::FromUTF8(entry.metric.id.c_str()), std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - started).count());
  }
  if (m_Export) m_Export->Enable(entry.segments.size() == 1);
  const auto& c = entry.metric.comfort;
  std::vector<weather_routing::RouteComparisonMetric> metrics;
  for (const auto& e : m_Entries) metrics.push_back(e.metric);
  const auto selection = Selection();
  wxString text = wxString::Format(_("%lu validated candidates. Allow up to %s extra. Selected %s (%s): passage %s.\n"),
      static_cast<unsigned long>(m_Entries.size()), DurationText(selection.allowanceSeconds),
      wxString::FromUTF8(entry.metric.id.c_str()), entry.engine, DurationText(entry.metric.elapsedSeconds));
  if (m_Partials) {
    const auto& candidate = entry.segments.front().candidate;
    const auto end = candidate.result->legs.back().end;
    text = wxString::Format(_("Incomplete - destination not reached. %s: endpoint %.5f, %.5f at %s UTC; elapsed %s; %.3f NM remaining (straight line).\n"),
        entry.engine, end.latitude, end.longitude, UtcText(entry.eta),
        DurationText(entry.metric.elapsedSeconds), candidate.remainingNm);
  }
  if (!m_Partials) {
    const Entry* fastest = &entry;
    const Entry* shortest = &entry;
    for (const auto& candidate : m_Entries) {
      if (candidate.departure != entry.departure) continue;
      if (candidate.metric.elapsedSeconds < fastest->metric.elapsedSeconds)
        fastest = &candidate;
      if (CandidateDistance(candidate) < CandidateDistance(*shortest))
        shortest = &candidate;
    }
    if (CandidateDistance(*shortest) + 0.05 < CandidateDistance(*fastest)) {
      const auto describe = [](const Entry& candidate) {
        return wxString::Format(_("%s, %s passage, %.1f NM, %s on GRIB wind, "
                                 "%s on climatology in coverage gaps, %s on climatology after forecast"),
            candidate.engine, DurationText(candidate.metric.elapsedSeconds),
            CandidateDistance(candidate),
            DurationText(CandidateWindDuration(candidate, &wr::EnvironmentalSourceUsage::gribWindDuration)),
            DurationText(CandidateWindDuration(candidate, &wr::EnvironmentalSourceUsage::climatologyWindGapDuration)),
            DurationText(CandidateWindDuration(candidate, &wr::EnvironmentalSourceUsage::climatologyWindAfterForecastDuration)));
      };
      text += wxString::Format(_("Fastest for this departure: %s.\nShortest for this departure: %s.\n"),
                               describe(*fastest), describe(*shortest));
    }
  }
  if (previous) text.Prepend(_("Previous calculation. Compute again to apply the restored settings.\n"));
  const auto& full = entry.fullComfort;
  text += wxString::Format(_("Wave coverage: %.0f%%. Missing waves: %s.\n"),
      full.durationSeconds > 0 ? 100.0 * full.waveCoveredSeconds / full.durationSeconds : 0.0,
      DurationText(full.durationSeconds - full.waveCoveredSeconds));
  if (c.comparable()) text += wxString::Format(_("Exposure %.3f; average %.3f. Good %s; Bumpy %s; Difficult %s.\n"),
      c.exposureHours, c.averageDiscomfort, DurationText(c.categorySeconds[1]),
      DurationText(c.categorySeconds[2]), DurationText(c.categorySeconds[3]));
  else if (!m_WindOnly->GetValue() && entry.windComfort.comparable()) {
    text += _("Wind + wave comfort is incomplete: wave height is required at every route-leg sample. "
              "Tick Rank by wind comfort only to compare without waves.\n");
  } else text += _("Comfort comparison incomplete: wind conditions are missing for part of this route.\n");
  if (full.worstCategory > 0) text += wxString::Format(
      _("Worst known leg, including available waves: #%lu, %s, severity %.3f, %s UTC for %s, %.4f / %.4f.\n"),
      static_cast<unsigned long>(full.worstLegIndex + 1), RouteMapOverlay::sailingConditionText(full.worstCategory),
      full.worstSeverity, UtcText(WxTime(full.worstLegStartTime)),
      DurationText((full.worstLegEndTime - full.worstLegStartTime).count()),
      full.worstLegStart.latitude, full.worstLegStart.longitude);
  else text += _("Worst known leg, including available waves: unknown; no leg has both wind and wave-height data.\n");
  if (!selection.comfortAvailable)
    text += _("Comfort slider unavailable until comparable condition data are available.");
  else if (!selection.tradeOffAvailable)
    text += _("No fastest / comfort trade-off available among comparable candidates.");
  if (m_WindOnly->GetValue()) text += _(" Wind-only ranking: waves excluded from ranking; worst known leg still includes available waves.");
  if (!text.EndsWith("\n")) text += "\n";
  if (!m_Partials) text += _("Extra search retains up to 4 useful alternatives per departure, within 50% extra passage time (maximum 12 h). Computation limits are set in routing configuration. The original valid route is kept.");
  m_Summary->SetLabel(text);
#ifndef __OCPN__ANDROID__
  m_Summary->Wrap(std::max(300, GetClientSize().x - 24));
#endif
  m_Updating = true;
  for (long row = 0; row < m_List->GetItemCount(); ++row) {
    const bool selected = m_List->GetItemData(row) == index;
    m_List->SetItemState(row, selected ? wxLIST_STATE_SELECTED : 0, wxLIST_STATE_SELECTED);
    if (selected) m_List->EnsureVisible(row);
  }
  m_Updating = false; Layout();
#ifdef __OCPN__ANDROID__
  RefreshAndroidComparison();
#endif
}

#ifdef __OCPN__ANDROID__
void RouteComparisonDialog::RefreshAndroidComparison() {
  if (!m_AndroidCandidate) return;
  m_Updating = true;
  m_AndroidCandidate->Clear();
  wxString details;
  bool previous = false;
  for (long row = 0; row < m_List->GetItemCount(); ++row) {
    m_AndroidCandidate->Append(wxString::Format(_("Candidate %ld | %s | %s"),
        row + 1, m_RowValues[row][1], m_RowValues[row][4]));
    const auto index = m_List->GetItemData(row);
    if (m_Entries[index].metric.id != m_PreviewId) continue;
    previous = m_Entries[index].previousCalculation;
    m_AndroidCandidate->SetSelection(row);
    for (int column = 0; column < m_List->GetColumnCount(); ++column) {
      wxListItem heading;
      heading.SetMask(wxLIST_MASK_TEXT);
      m_List->GetColumn(column, heading);
      if (!details.empty()) details += "\n\n";
      // wxQt GetItemText(row, column) returns column zero in this host.
      // Keep the presented values independently of the hidden desktop list.
      details += heading.GetText() + ": " + m_RowValues[row][column];
    }
  }
  m_AndroidCandidate->Enable(!m_Entries.empty());
  m_AndroidShowChart->Enable(!m_PreviewId.empty() && !previous);
  const int width = std::max(160, m_AndroidScroll->GetClientSize().x - 80);
  WR_WrapAndroidText(m_Summary, m_Summary->GetLabel(), width);
  WR_WrapAndroidText(m_AndroidDetails, details, width);
  WR_WrapAndroidText(m_AndroidNote, m_AndroidNote->GetLabel(), width);
  WR_WrapAndroidText(m_AndroidExplorationHelp,
      m_AndroidExplorationHelp->GetLabel(), width);
  m_AndroidScroll->Layout();
  m_AndroidScroll->FitInside();
  m_Updating = false;
}
#endif

void RouteComparisonDialog::ExportSelected() {
  const auto selected = std::find_if(m_Entries.begin(), m_Entries.end(),
      [&](const auto& entry) { return entry.metric.id == m_PreviewId; });
  if (m_Partials || selected == m_Entries.end() || selected->segments.size() != 1) return;
  const auto& segment = selected->segments.front();
  if (!Current(segment)) {
    Preview(selected - m_Entries.begin());
    return;
  }
  m_Routing.ExportCandidateGpx(segment.candidate);
}

void WeatherRouting::ShowRouteComparison(bool partials, RouteMapOverlay* progressRoute) {
  auto* dialog = new RouteComparisonDialog(*this, partials, progressRoute);
  dialog->Show();
}
