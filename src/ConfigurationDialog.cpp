/***************************************************************************
 *
 * Project:  OpenCPN Weather Routing plugin
 * Author:   Sean D'Epagnier
 *
 ***************************************************************************
 *   Copyright (C) 2015 by Sean D'Epagnier                                 *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 3 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301,  USA.         *
 ***************************************************************************
 *
 */

#include "WeatherRoutingMessageDialog.h"
#include "SystemMemory.h"
#include "ModernNativeRoute.h"
#include "WeatherRoutingWxCompat.h"
#include <wx/wx.h>
#ifndef __OCPN__ANDROID__
#include <wx/display.h>
#endif
#include "WeatherRoutingFileDialog.h"

#include <stdlib.h>
#include <math.h>
#include <time.h>

#include "tinyxml.h"

#include "Utilities.h"
#include "Boat.h"
#include "RouteMapOverlay.h"
#include "DepartureScheduler.h"
#include "RoutingResourcePolicy.h"
#include "RoutingDefaults.h"
#include "RouteWaypointValidation.h"
#include "WaypointChoices.h"
#include <wx/wupdlock.h>
#include "ReadOnlyGribForecastSettings.h"
#include "ConfigurationDialog.h"
#include "ChartSafetyDefaults.h"
#include "BoatDialog.h"
#include "weather_routing_pi.h"
#include "WeatherRouting.h"
#include "ShorelineManager.h"
#include "ShorelineSettings.h"
#include "ShorelineSpec.h"
#include "icons.h"

#ifdef __OCPN__ANDROID__
#include <QAbstractSpinBox>
#include <QDateTimeEdit>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTabBar>
#include <wx/calctrl.h>
#include <QCalendarWidget>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include "AndroidDialogHeader.h"
#endif

#include <algorithm>
#include <iterator>

namespace {

bool IsTriStateChecked(const wxCheckBox* control) {
  return control->Get3StateValue() == wxCHK_CHECKED;
}

#ifdef __OCPN__ANDROID__
void FitTabletConfigurationPage(wxScrolledWindow* page) {
  // wxQt caches the best size of static-box parents before the tablet style
  // enlarges their controls. Invalidate the whole moved control tree before
  // calculating the virtual size, including pages hidden during construction.
  // Reflow the section's help paragraphs at its current visible width.
  page->SendSizeEvent();
  const auto invalidate = [](auto&& self, wxWindow* window) -> void {
    for (auto* child : window->GetChildren()) self(self, child);
    window->InvalidateBestSize();
  };
  invalidate(invalidate, page);
  page->Layout();
  page->FitInside();
}

wxDateTime TabletWallPicker(const wxDateTime& wall) {
  const auto value = QDateTime::fromSecsSinceEpoch(wall.GetTicks(), Qt::UTC);
  return wxDateTime(value.date().day(),
      static_cast<wxDateTime::Month>(value.date().month() - 1),
      value.date().year(), value.time().hour(), value.time().minute(),
      value.time().second());
}

void SetTabletPickerText(wxWindow* control, const wxDateTime& value,
                         bool isDate) {
  if (!value.IsValid()) return;
  auto* text = control->GetHandle()->findChild<QLineEdit*>();
  if (!text) return;
  // The host's generic date picker uses a locale format which can collapse to
  // the year when SetValue is called. Keep the editable value unambiguous.
  const wxString formatted = isDate ? value.FormatISODate()
                                    : value.FormatISOTime();
  const QSignalBlocker blocker(text);
  text->setText(QString::fromUtf8(formatted.utf8_str()));
}

wxDateTime TabletPickerValue(wxWindow* control, bool isDate) {
  auto* edit = qobject_cast<QDateTimeEdit*>(control->GetHandle());
  if (!edit) edit = control->GetHandle()->findChild<QDateTimeEdit*>();
  if (edit && edit->date().isValid() && edit->time().isValid()) {
    const QDate date = edit->date();
    const QTime time = edit->time();
    return wxDateTime(date.day(), static_cast<wxDateTime::Month>(date.month() - 1),
                      date.year(), time.hour(), time.minute(), time.second());
  }
  // This host uses wx's generic composite date/time controls. Their cached
  // value can be invalid while the Qt text editor displays a valid value.
  auto* text = control->GetHandle()->findChild<QLineEdit*>();
  if (!text) return wxDateTime();
  const wxString value = wxString::FromUTF8(text->text().toUtf8().constData());
  wxDateTime parsed;
  if (isDate) parsed.ParseISODate(value);
  else parsed.ParseISOTime(value);
  return parsed;
}

void StyleTabletControls(wxWindow* parent) {
  for (auto node = parent->GetChildren().GetFirst(); node;
       node = node->GetNext()) {
    wxWindow* child = node->GetData();
    int points = 0;
    int minHeight = 0;
    if (wxDynamicCast(child, wxStaticText)) points = 14;
    else if (wxDynamicCast(child, wxButton)) {
      points = 15;
      minHeight = 54;
    } else if (wxDynamicCast(child, wxCheckBox) ||
               wxDynamicCast(child, wxRadioButton)) {
      points = 14;
      minHeight = 46;
    } else if (wxDynamicCast(child, wxChoice) ||
               wxDynamicCast(child, wxComboBox) ||
               wxDynamicCast(child, wxTextCtrl) ||
               wxDynamicCast(child, wxSpinCtrl) ||
               wxDynamicCast(child, wxSpinCtrlDouble)) {
      points = 14;
      minHeight = 49;
    }
    if (points) {
      wxFont font = child->GetFont();
      font.SetPointSize(points);
      child->SetFont(font);
#ifdef __WXQT__
      if (wxDynamicCast(child, wxChoice) || wxDynamicCast(child, wxComboBox)) {
        WR_StyleAndroidCombo(child);
        child->GetHandle()->setStyleSheet(
            "QComboBox { font-size: 16pt; min-height: 52px; } "
            "QAbstractItemView::item { min-height: 56px; padding: 8px; }");
      } else if (wxDynamicCast(child, wxButton))
        child->GetHandle()->setStyleSheet(
            "QPushButton { font-size: 16pt; min-height: 54px; padding: 5px; "
            "border: 1px solid #9fb9c6; border-radius: 8px; "
            "color: #173849; background-color: white; }");
      else if (wxDynamicCast(child, wxCheckBox) || wxDynamicCast(child, wxRadioButton))
        child->GetHandle()->setStyleSheet(
            "QCheckBox, QRadioButton { font-size: 16pt; min-height: 52px; } "
            "QCheckBox::indicator, QRadioButton::indicator { width: 24px; height: 24px; }");
      else if (wxDynamicCast(child, wxStaticText))
        child->GetHandle()->setStyleSheet(child->GetHandle()->styleSheet() +
            " QLabel { font-size: 16pt; }");
#endif
    }
    if (minHeight) {
      wxSize size = child->GetMinSize();
      child->SetMinSize(wxSize(size.x, wxMax(size.y, minHeight)));
    }
    StyleTabletControls(child);
  }
}
#endif

#ifndef __OCPN__ANDROID__
wxRect ConfigurationWorkArea(const wxWindow* dialog, const wxPoint& position) {
  if (!wxDisplay::GetCount()) return {};
  int display = wxDisplay::GetFromPoint(position);
  if (display == wxNOT_FOUND) display = wxDisplay::GetFromWindow(dialog->GetParent());
  return wxDisplay(display == wxNOT_FOUND ? 0 : display).GetClientArea();
}

wxRect ConstrainConfigurationGeometry(const wxWindow* dialog, wxRect bounds) {
  const wxRect workArea = ConfigurationWorkArea(dialog, bounds.GetPosition());
  if (workArea.IsEmpty()) return bounds;
  bounds.width = std::min(bounds.width, workArea.width);
  bounds.height = std::min(bounds.height, workArea.height);
  bounds.x = std::clamp(bounds.x, workArea.x, workArea.GetRight() + 1 - bounds.width);
  bounds.y = std::clamp(bounds.y, workArea.y, workArea.GetBottom() + 1 - bounds.height);
  return bounds;
}

wxSize DefaultConfigurationDialogSize(wxWindow* window, const wxPoint& position) {
  const wxSize best = window->GetBestSize();
  const wxSize preferred = WR_FromDIP(window, wxSize(1320, 900));
  const wxSize desired(std::max(best.x, preferred.x),
                       std::max(best.y, preferred.y));
  const wxRect workArea = ConfigurationWorkArea(window, position);
  if (workArea.IsEmpty()) return desired;
  const int margin = WR_FromDIP(window, 40);
  return wxSize(std::min(desired.x, std::max(1, workArea.width - margin)),
                std::min(desired.y, std::max(1, workArea.height - margin)));
}
#endif

bool GetWaypointByGuid(const wxString& guid, PlugIn_Waypoint* waypoint) {
  return !guid.IsEmpty() && GetSingleWaypoint(guid, waypoint);
}

wxString WaypointNameForGuid(const wxString& guid) {
  PlugIn_Waypoint waypoint;
  if (GetWaypointByGuid(guid, &waypoint)) return waypoint.m_MarkName;
  return wxEmptyString;
}

wxString GetWaypointGuidForSelection(RoutingEndpointChoice* combo) {
  if (!combo || !combo->HasClientObjectData()) return wxEmptyString;

  int selection = combo->GetSelection();
  if (selection >= 0) {
    auto* data = dynamic_cast<wxStringClientData*>(combo->GetClientObject(selection));
    if (data) return data->GetData();
  }

  // Both controls are read-only. An empty selection has no identity.
  // Never substitute the first of several identically named route points.
  return wxEmptyString;
}

void SelectWaypointByGuid(RoutingEndpointChoice* combo, const wxString& guid) {
  if (guid.IsEmpty()) return;
  combo->SetSelection(wxNOT_FOUND);
  for (unsigned i = 0; i < combo->GetCount(); ++i) {
    auto* data = dynamic_cast<wxStringClientData*>(combo->GetClientObject(i));
    if (data && data->GetData() == guid) {
      combo->SetSelection(i);
      return;
    }
  }
}

int RoutingEffortSelection(int percent) {
  switch (weather_routing::NormalizeRoutingEffortPercent(percent)) {
    case 150:
      return 1;
    case 200:
      return 2;
    case 400:
      return 3;
    default:
      return 0;
  }
}

int RoutingEffortPercentForSelection(int selection) {
  static constexpr int kEffortPercent[] = {100, 150, 200, 400};
  if (selection < 0 ||
      selection >= static_cast<int>(WXSIZEOF(kEffortPercent)))
    return weather_routing::kDefaultRoutingEffortPercent;
  return kEffortPercent[selection];
}

}  // namespace

ConfigurationDialog::ConfigurationDialog(WeatherRouting& weatherrouting)
#ifndef __WXOSX__
    : ConfigurationDialogBase(&weatherrouting),
#else
    : ConfigurationDialogBase(&weatherrouting, wxID_ANY,
                              _("WeatherRouting Configuration"),
                              wxDefaultPosition, wxDefaultSize,
                              wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER |
                                  wxSTAY_ON_TOP),
#endif
      m_WeatherRouting(weatherrouting),
      m_bBlockUpdate(false) {
  auto* adaptiveSizer = m_cBasicRoutingMode->GetContainingSizer();
  m_cbAutomaticAdaptiveSettings = new wxCheckBox(
      m_cBasicRoutingMode->GetParent(), wxID_ANY,
      _("Automatic adaptive settings"), wxDefaultPosition, wxDefaultSize,
      wxCHK_3STATE);
  m_cbAutomaticAdaptiveSettings->SetToolTip(
      _("Choose numerical routing settings automatically. Manual values are kept "
        "when enabled and restored when switched off. Each engine keeps its own "
        "local adaptation; Auto stops at the first validated route."));
  adaptiveSizer->Add(m_cbAutomaticAdaptiveSettings, 0, wxEXPAND | wxALL, 4);
  m_cbAutomaticAdaptiveSettings->Bind(wxEVT_CHECKBOX,
      &ConfigurationDialog::OnAdaptiveSettings, this);
  auto* engineSettingsBox = m_cRoutingEngine->GetParent();
  m_cbLimitPassageDuration = new wxCheckBox(engineSettingsBox, wxID_ANY,
      _("Limit passage duration"), wxDefaultPosition, wxDefaultSize, wxCHK_3STATE);
  m_sPassageDurationDays = new wxSpinCtrl(engineSettingsBox, wxID_ANY,
      wxEmptyString, wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 1,
      RouteMapConfiguration::kMaximumPassageDurationDays,
      RouteMapConfiguration::kDefaultPassageDurationDays);
  m_cbLimitPassageDuration->SetToolTip(
      _("Stop extending the route after this many simulated days from departure."));
  m_sPassageDurationDays->SetToolTip(_("Maximum simulated days from departure"));
  m_sPassageDurationDays->Disable();
  m_sizerPassageDuration->Add(m_cbLimitPassageDuration, 0,
                            wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
  m_sizerPassageDuration->Add(m_sPassageDurationDays, 0,
                            wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
  m_sizerPassageDuration->Add(
      new wxStaticText(engineSettingsBox, wxID_ANY, _("days")),
      0, wxALIGN_CENTER_VERTICAL);
  m_cbLimitPassageDuration->Bind(wxEVT_CHECKBOX,
      [this](wxCommandEvent& event) { HandleEngineEdit(event.GetEventObject()); });
  m_sPassageDurationDays->Bind(wxEVT_SPINCTRL,
      [this](wxSpinEvent& event) { HandleEngineEdit(event.GetEventObject()); });
  m_sPassageDurationDays->Bind(wxEVT_TEXT,
      [this](wxCommandEvent& event) { HandleEngineEdit(event.GetEventObject()); });

  auto* coverageBox = new wxStaticBoxSizer(
      wxVERTICAL, engineSettingsBox, _("Wind forecast coverage"));
  auto* coverageParent = coverageBox->GetStaticBox();
  m_cbAllowSpatialWindFallback = new wxCheckBox(
      coverageParent, wxID_ANY, _("Use climatology wind in GRIB coverage gaps"),
      wxDefaultPosition, wxDefaultSize, wxCHK_3STATE);
  m_cbUseGrib->SetToolTip(_("Enable GRIB for this route to use a loaded forecast. "
      "The supplied examples start with GRIB off and use climatology wind."));
  const auto coverageHelp = _("Select GRIB and a Climatology wind mode for this route. "
      "Enable this option to use climatology where forecast wind is missing. "
      "GRIB wind resumes when available. With this option off, climatology "
      "can still take over after the forecast ends.");
  m_cbAllowSpatialWindFallback->SetToolTip(coverageHelp);
  m_cbAllowSpatialWindFallback->Bind(wxEVT_CHECKBOX, &ConfigurationDialog::OnUpdate, this);
  coverageBox->Add(m_cbAllowSpatialWindFallback, 0, wxEXPAND | wxALL, 5);
  auto* coverageText = new wxStaticText(coverageParent, wxID_ANY, coverageHelp);
  coverageText->Wrap(WR_FromDIP(this, 350));
  coverageBox->Add(coverageText, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 5);
  m_pMainEngine->GetContainingSizer()->Add(coverageBox, 0, wxEXPAND | wxALL, 5);

  auto* forecastBox = new wxStaticBoxSizer(
      wxVERTICAL, engineSettingsBox, _("Forecast access"));
  auto* forecastParent = forecastBox->GetStaticBox();
  m_cbReadOnlyGribForecast = new wxCheckBox(
      forecastParent, wxID_ANY, _("Use read-only GRIB forecasts"));
  m_cbReadOnlyGribForecast->SetToolTip(
      _("Share the loaded forecast with routing workers. This setting applies "
        "to all routes from the next calculation. If sharing is unavailable, "
        "routing uses the existing GRIB timeline service."));
  forecastBox->Add(m_cbReadOnlyGribForecast, 0, wxEXPAND | wxALL, 5);
  auto* forecastLimitRow = new wxBoxSizer(wxHORIZONTAL);
  forecastLimitRow->Add(new wxStaticText(forecastParent, wxID_ANY, _("Memory limit")),
                        0, wxALIGN_CENTER_VERTICAL | wxALL, 5);
  m_cReadOnlyGribAllowance = new wxChoice(forecastParent, wxID_ANY);
  m_cReadOnlyGribAllowance->Append(_("Automatic"));
  m_cReadOnlyGribAllowance->Append(_("Custom"));
  m_cReadOnlyGribAllowance->SetToolTip(
      _("Automatic sizes the allowance for the decoded forecast and its views "
        "within available memory. Custom sets a ceiling that available RAM can "
        "reduce."));
  forecastLimitRow->Add(m_cReadOnlyGribAllowance, 0, wxALIGN_CENTER_VERTICAL | wxALL, 5);
  m_sReadOnlyGribLimitMiB = new wxSpinCtrl(
      forecastParent, wxID_ANY, wxEmptyString, wxDefaultPosition,
      wxSize(92, -1), wxSP_ARROW_KEYS,
      weather_routing::kMinimumReadOnlyForecastMiB,
      weather_routing::NormalizeReadOnlyForecastMiB(
          weather_routing::kGribTimelineCacheMaximum64BitMiB));
  forecastLimitRow->Add(m_sReadOnlyGribLimitMiB, 0, wxALIGN_CENTER_VERTICAL | wxALL, 5);
  forecastLimitRow->Add(new wxStaticText(forecastParent, wxID_ANY, _("MiB")),
                        0, wxALIGN_CENTER_VERTICAL | wxALL, 5);
  forecastBox->Add(forecastLimitRow, 0, wxEXPAND);
  m_pMainEngine->GetContainingSizer()->Add(forecastBox, 0, wxEXPAND | wxALL, 5);
  const auto forecastSettings =
      weather_routing::ReadOnlyGribForecastSettings::Load(*GetOCPNConfigObject());
  m_cbReadOnlyGribForecast->SetValue(forecastSettings.enabled);
  m_cReadOnlyGribAllowance->SetSelection(forecastSettings.automatic ? 0 : 1);
  m_sReadOnlyGribLimitMiB->SetValue(forecastSettings.limit_mib);
  m_cReadOnlyGribAllowance->Enable(forecastSettings.enabled);
  m_sReadOnlyGribLimitMiB->Enable(forecastSettings.enabled && !forecastSettings.automatic);
  const auto saveForecast = [this](wxCommandEvent&) { SaveReadOnlyGribForecastSettings(); };
  m_cbReadOnlyGribForecast->Bind(wxEVT_CHECKBOX, saveForecast);
  m_cReadOnlyGribAllowance->Bind(wxEVT_CHOICE, saveForecast);
  m_sReadOnlyGribLimitMiB->Bind(wxEVT_SPINCTRL,
      [this](wxSpinEvent&) { SaveReadOnlyGribForecastSettings(); });
  m_sReadOnlyGribLimitMiB->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& event) {
    SaveReadOnlyGribForecastSettings();
    event.Skip();
  });
  m_cShorelineSource->Bind(wxEVT_CHOICE, [this](wxCommandEvent& event) {
    const auto source = m_cShorelineSource->GetSelection();
    if (source == 1 && !(m_WeatherRouting.HasEnhancedChartSafety() &&
        m_cbUseExperimentalChartSafety->GetValue() &&
        m_cbEnforceExperimentalChartSafety->GetValue())) {
      WR_MessageBox(_("Enable Check loaded charts and Require chart/depth checks "
                      "on a chart-aware OpenCPN host first. This affects all passages."),
                    _("OpenCPN charts"), wxOK | wxICON_INFORMATION, this);
      UpdateEngineControls();
      return;
    }
    if (source == 2 && m_currentOsmKey.empty()) {
      weather_routing::ShorelineManager::Show(this);
      UpdateEngineControls();
      return;  // Downloading alone never changes a passage.
    }
    HandleEngineEdit(event.GetEventObject());
  });
  m_cShorelineResolution->Bind(wxEVT_CHOICE,
      [this](wxCommandEvent& event) {
        const int selection = m_cShorelineResolution->GetSelection();
        if (selection < 0 || selection >=
                static_cast<int>(m_shorelineChoiceResolutions.size())) return;
        const int resolution = m_shorelineChoiceResolutions[selection];
        if (resolution >= 0 && !weather_routing::ShorelineManager::Available(resolution)) {
          WR_MessageBox(_("This shoreline resolution is not installed. "
                         "Use Shoreline data to install the approved "
                         "High or Full dataset before selecting it. Your route "
                         "selection has not changed."),
                       _("Shoreline data"), wxOK | wxICON_INFORMATION, this);
          UpdateEngineControls();
          return;
        }
        HandleEngineEdit(event.GetEventObject());
      });
  m_bShorelineData->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
    weather_routing::ShorelineManager::Show(this);
    UpdateEngineControls();
  });
  m_sQuickHeadingStepDegrees->Bind(wxEVT_SPINCTRLDOUBLE,
      [this](wxSpinDoubleEvent& event) { HandleEngineEdit(event.GetEventObject()); });
  m_cbUseExperimentalChartSafety->Bind(
      wxEVT_CHECKBOX, &ConfigurationDialog::OnChartSafetyChanged, this);
  m_cbEnforceExperimentalChartSafety->Bind(
      wxEVT_CHECKBOX, &ConfigurationDialog::OnChartSafetyChanged, this);
  const wxString detect_land_note =
      _("Detect Land uses the selected shoreline when chart enforcement "
        "is off. Crude, Low and Intermediate are bundled; High and Full can be "
        "installed from Shoreline data. With both chart options "
        "enabled on a compatible host, loaded charts decide route land and "
        "depth safety; GSHHG helps the initial search. Compute checks both "
        "endpoints before search: land stops the calculation; water inside "
        "the shore margin offers Continue with existing coastal access.");
  m_cbDetectLand->SetToolTip(detect_land_note);
  m_sSafetyMarginLand->SetToolTip(
      detect_land_note + _("\n\nSpecify a minimum distance in nautical miles "
                           "to maintain from land during routing "
                           "calculations. Coastal departure/arrival access is "
                           "local: at most twice this margin from the "
                           "endpoint (minimum 0.5 NM, maximum 2 NM). Land and "
                           "minimum-depth checks still apply there."));
  m_sMinimumDepthMeters->SetToolTip(
      _("Reject chart-aware routes through water charted shallower than this "
        "depth in metres. Zero disables the depth constraint. A positive "
        "value requires enabled and enforced chart-aware safety."));
  m_cbUseExperimentalChartSafety->SetToolTip(
      _("Inspect the highest-priority loaded chart, including supported "
        "o-charts, for land and depth diagnostics. Leave the requirement "
        "below off to compare a GSHHS route; that comparison is not "
        "depth-validated."));
  m_cbEnforceExperimentalChartSafety->SetToolTip(
      _("Reject route candidates which fail loaded-chart land, drying or "
        "configured minimum-depth checks. For a manual GSHHS comparison, "
        "uncheck this and set Minimum Depth to 0 m."));

  wxFileConfig* pConf = GetOCPNConfigObject();
  pConf->SetPath(_T( "/PlugIns/WeatherRouting" ));
  m_cbUseExperimentalChartSafety->SetValue(
      (bool)pConf->Read(
          _T("UseExperimentalChartSafety"),
          weather_routing::chart_safety_defaults::kCheckLoadedCharts));
  m_cbEnforceExperimentalChartSafety->SetValue(
      (bool)pConf->Read(
          _T("EnforceExperimentalChartSafety"),
          weather_routing::chart_safety_defaults::kRequireChartDepthChecks));
  if (!m_WeatherRouting.HasEnhancedChartSafety()) {
    const wxString unavailable =
        _("The optional chart-backed safety service is not available in this "
          "stock OpenCPN build. Detect Land continues to use standard GSHHS "
          "shoreline checks.");
    m_cbUseExperimentalChartSafety->SetValue(false);
    m_cbEnforceExperimentalChartSafety->SetValue(false);
    m_cbUseExperimentalChartSafety->Enable(false);
    m_cbEnforceExperimentalChartSafety->Enable(false);
    m_cbUseExperimentalChartSafety->SetToolTip(unavailable);
    m_cbEnforceExperimentalChartSafety->SetToolTip(unavailable);
  }
  const auto timeZones = marine_time::AvailableTimeZones();
  for (size_t i = 0; i < timeZones.GetCount(); ++i)
    m_cTimeZone->Append(timeZones[i]);
  wxString displayZone = marine_time::SystemTimeZone();
  if (m_cTimeZone->FindString(displayZone) == wxNOT_FOUND) {
    displayZone = "UTC";
  }
  m_cTimeZone->SetStringSelection(displayZone);
  m_cbUseLocalTimeZone->SetValue(false);
  m_cTimeZone->Enable(false);
  UpdateRoutingTimeModeControls();

  m_cDepartureChartDisplay->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
    if (m_bBlockUpdate) return;
    const int mode = m_cDepartureChartDisplay->GetSelection();
    if (mode == wxNOT_FOUND) return;
    for (auto* route : m_WeatherRouting.CurrentRouteMaps())
      m_WeatherRouting.SetDepartureChartDisplay(route, mode);
    RefreshDepartureChartDisplayControls();
  });

  auto* footer = new wxBoxSizer(wxHORIZONTAL);
  GetSizer()->Detach(m_bOK);
  footer->Add(m_bOK, 0);
  footer->AddStretchSpacer();
  m_RestoreRoutingDefaults = new wxButton(this, wxID_ANY, _("Restore routing defaults..."));
  m_RestoreRoutingDefaults->Disable();
  m_RestoreRoutingDefaults->Bind(wxEVT_BUTTON, &ConfigurationDialog::OnRestoreRoutingDefaults, this);
  footer->Add(m_RestoreRoutingDefaults, 0);
  GetSizer()->Add(footer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 10);

#ifdef __OCPN__ANDROID__
  // Route settings keep the shared immediate-save behaviour. Done commits any
  // text still being edited by Qt before returning to the workspace.
  WR_AddAndroidDoneHeader(this, _("Route setup"), [this]() {
    // wxQt does not always emit a spin update when a value is typed with the
    // Android keyboard. Commit the visible editor values before closing.
    bool typedSpinValue = false;
    bool typedPassageDuration = false;
    for (auto* spin : GetHandle()->findChildren<QAbstractSpinBox*>()) {
      if (auto* editor = spin->findChild<QLineEdit*>()) {
        if (static_cast<QWidget*>(spin) != m_sReadOnlyGribLimitMiB->GetHandle())
          typedSpinValue |= editor->isModified();
        if (static_cast<QWidget*>(spin) == m_sPassageDurationDays->GetHandle())
          typedPassageDuration = editor->isModified();
      }
      spin->interpretText();
    }
    if (typedPassageDuration) HandleEngineEdit(m_sPassageDurationDays);
    SaveReadOnlyGribForecastSettings();
    // Display choices use their own presentation setter. An unchanged Done
    // must not apply all hidden controls (including rounded/clamped values)
    // and invalidate an already computed departure candidate.
    if (typedSpinValue || !m_edited_controls.empty()) Update();
    Hide();
  });
  auto* navigation = new wxPanel(this, wxID_ANY);
  auto* navigationSizer = new wxBoxSizer(wxHORIZONTAL);
  auto* sectionPicker = new wxChoice(navigation, wxID_ANY);
  for (size_t i = 0; i < m_notebook7->GetPageCount(); ++i)
    sectionPicker->Append(m_notebook7->GetPageText(i));
  sectionPicker->SetSelection(0);
  sectionPicker->SetMinSize(wxSize(240, 64));
  navigationSizer->Add(sectionPicker, 1, wxEXPAND | wxALL, 8);
  sectionPicker->Bind(wxEVT_CHOICE, [this, sectionPicker](wxCommandEvent&) {
    m_notebook7->SetSelection(sectionPicker->GetSelection());
  });
  m_notebook7->Bind(wxEVT_NOTEBOOK_PAGE_CHANGED,
      [this, sectionPicker](wxBookCtrlEvent& event) {
        sectionPicker->SetSelection(event.GetSelection());
        if (event.GetSelection() == 5) UpdateAndroidMemoryStatus();
        CallAfter([this]() {
          FitTabletConfigurationPage(static_cast<wxScrolledWindow*>(
              m_notebook7->GetCurrentPage()));
        });
        event.Skip();
      });
  if (auto* tabs = qobject_cast<QTabWidget*>(m_notebook7->GetHandle()))
    tabs->tabBar()->hide();
  navigation->SetSizer(navigationSizer);
  GetSizer()->Insert(1, navigation, 0, wxEXPAND);
  wxFlexGridSizer* boatRow =
      static_cast<wxFlexGridSizer*>(m_tBoat->GetContainingSizer());
  boatRow->Detach(m_bBoatFilename);
  boatRow->Detach(m_bEditBoat);
  boatRow->Detach(m_tBoat);
  m_tBoat->Hide();
  m_androidBoatName = new wxStaticText(m_tBoat->GetParent(), wxID_ANY,
      _("Choose a boat file"));
  boatRow->Add(m_androidBoatName, 0, wxEXPAND | wxALL, 8);
  boatRow->SetRows(0);
  boatRow->SetCols(1);
  wxBoxSizer* boatActions = new wxBoxSizer(wxHORIZONTAL);
  m_bBoatFilename->SetLabel(_("Choose boat file"));
  m_bEditBoat->SetLabel(_("Edit boat and polars"));
  for (auto* button : {m_bBoatFilename, m_bEditBoat})
    button->SetMinSize(wxSize(350, 72));
  boatActions->Add(m_bBoatFilename, 1, wxEXPAND | wxALL, 5);
  boatActions->Add(m_bEditBoat, 1, wxEXPAND | wxALL, 5);
  boatRow->Add(boatActions, 0, wxEXPAND);
  // wxQt measures checkbox text too narrowly in the generated horizontal
  // sizers. Reserve the complete labels without changing the desktop grid.
  m_cbUseCurrentTime->SetMinSize(WR_FromDIP(this, wxSize(285, 46)));
  m_staticTextDepartureStep->SetMinSize(wxSize(350, 72));
  m_staticTextDepartureRange->SetMinSize(wxSize(350, 72));
  m_cbUseLocalTimeZone->SetMinSize(WR_FromDIP(this, wxSize(320, 46)));
  m_cbDepartureTimeOptimizationEnabled->SetMinSize(
      WR_FromDIP(this, wxSize(370, 46)));
  m_cbUseExperimentalChartSafety->SetMinSize(
      WR_FromDIP(this, wxSize(750, 40)));
  m_cbEnforceExperimentalChartSafety->SetMinSize(
      WR_FromDIP(this, wxSize(700, 40)));
  m_cbUseGrib->SetMinSize(WR_FromDIP(this, wxSize(110, 40)));
  m_cbAllowDataDeficient->SetMinSize(WR_FromDIP(this, wxSize(440, 40)));
  m_cbUseReverseReachabilityRecovery->SetLabel(_("Recover final approach"));
  m_cbUseReverseReachabilityRecovery->SetMinSize(
      WR_FromDIP(this, wxSize(350, 40)));
  m_cbAvoidCycloneTracks->SetMinSize(WR_FromDIP(this, wxSize(430, 40)));
  m_cbUseMotor->SetMinSize(WR_FromDIP(this, wxSize(340, 40)));
  m_cbUseOptimalAngles->SetMinSize(WR_FromDIP(this, wxSize(310, 40)));
  m_cbInvertedRegions->SetMinSize(WR_FromDIP(this, wxSize(300, 40)));
  m_cbAnchoring->SetMinSize(WR_FromDIP(this, wxSize(240, 40)));
  m_cbRequireWaveCoverage->SetMinSize(WR_FromDIP(this, wxSize(340, 40)));
  m_cRoutingEffortPercent->Clear();
  for (const wxString& label : {_("100% / Standard"), _("150% / Extended"),
                                _("200% / Thorough"), _("400% / Exhaustive")})
    m_cRoutingEffortPercent->Append(label);
  m_cRoutingEffortPercent->SetSelection(0);
  m_cRoutingEffortPercent->SetMinSize(wxSize(340, 72));
  m_pBasic->Layout();
  m_pAdvanced->Layout();
  m_pAdvanced->FitInside();
  auto* enginePage = m_notebook7->GetPage(5);
  m_androidMemoryStatus = new wxStaticText(enginePage, wxID_ANY,
      _("Checking available memory…"));
  wxFont memoryFont = m_androidMemoryStatus->GetFont();
  memoryFont.SetPointSize(16);
  m_androidMemoryStatus->SetFont(memoryFont);
  // Each page's outer horizontal sizer adds the scrollbar inset. Put status
  // above the controls in its inner vertical sizer, not beside that column.
  enginePage->GetSizer()->GetItem(static_cast<size_t>(0))->GetSizer()->Insert(
      0, m_androidMemoryStatus, 0, wxEXPAND | wxALL, 12);

  for (auto* endpoint : {m_cStart, m_cEnd}) {
    auto* combo = qobject_cast<QComboBox*>(endpoint->GetHandle());
    if (!combo) combo = endpoint->GetHandle()->findChild<QComboBox*>();
    if (combo) combo->setEditable(false);
  }
  WR_StyleAndroidControls(this);
  // This host's wxQt does not consistently forward values typed into spin
  // controls. Use the native value signal while preserving edited-field
  // semantics for a multi-route selection.
  const auto connectSpins = [this](auto&& self, wxWindow* parent) -> void {
    for (auto* child : parent->GetChildren()) {
      const auto changed = [this, child]() {
        if (m_bBlockUpdate) return;
        if (child == m_sReadOnlyGribLimitMiB) {
          SaveReadOnlyGribForecastSettings();
          return;
        }
        wxCommandEvent event;
        event.SetEventObject(child);
        OnUpdate(event);
      };
      if (wxDynamicCast(child, wxSpinCtrl)) {
        auto* spin = qobject_cast<QSpinBox*>(child->GetHandle());
        if (!spin) spin = child->GetHandle()->findChild<QSpinBox*>();
        if (spin) QObject::connect(spin,
            static_cast<void (QSpinBox::*)(int)>(&QSpinBox::valueChanged),
            child->GetHandle(), [changed](int) { changed(); });
      } else if (wxDynamicCast(child, wxSpinCtrlDouble)) {
        auto* spin = qobject_cast<QDoubleSpinBox*>(child->GetHandle());
        if (!spin) spin = child->GetHandle()->findChild<QDoubleSpinBox*>();
        if (spin) QObject::connect(spin,
            static_cast<void (QDoubleSpinBox::*)(double)>(&QDoubleSpinBox::valueChanged),
            child->GetHandle(), [changed](double) { changed(); });
      }
      self(self, child);
    }
  };
  connectSpins(connectSpins, this);
  if (auto* calendar = m_dpStartDate->GetCalendar()) {
    wxFont calendarFont = calendar->GetFont();
    calendarFont.SetPointSize(16);
    calendar->SetFont(calendarFont);
    calendar->SetMinSize(wxSize(600, 480));
    calendar->GetHandle()->setStyleSheet(
        "QCalendarWidget { font-size: 16pt; min-width: 580px; min-height: 460px; } "
        "QCalendarWidget QToolButton { min-height: 60px; font-size: 16pt; } "
        "QCalendarWidget QAbstractItemView { font-size: 16pt; }");
  }
  m_pBasic->SetMinSize(wxSize(0, 0));
  for (size_t i = 0; i < m_notebook7->GetPageCount(); ++i)
    FitTabletConfigurationPage(static_cast<wxScrolledWindow*>(
        m_notebook7->GetPage(i)));
  Bind(wxEVT_SHOW, [this](wxShowEvent& event) {
    if (event.IsShown()) CallAfter([this]() {
      FitTabletConfigurationPage(static_cast<wxScrolledWindow*>(
          m_notebook7->GetCurrentPage()));
    });
    event.Skip();
  });

  wxSize sz = ::wxGetDisplaySize();
  SetSize(0, 0, sz.x, sz.y - 40);
#else
  wxPoint position = GetPosition();
  pConf->Read("/PlugIns/WeatherRouting/ConfigurationX", &position.x, position.x);
  pConf->Read("/PlugIns/WeatherRouting/ConfigurationY", &position.y, position.y);
  const wxSize defaultSize = DefaultConfigurationDialogSize(this, position);
  wxSize size;
  pConf->Read("/PlugIns/WeatherRouting/ConfigurationWidth", &size.x, defaultSize.x);
  pConf->Read("/PlugIns/WeatherRouting/ConfigurationHeight", &size.y, defaultSize.y);
  if (size.x <= 0) size.x = defaultSize.x;
  if (size.y <= 0) size.y = defaultSize.y;
  m_normalWindowGeometry = ConstrainConfigurationGeometry(this, wxRect(position, size));
  SetSize(m_normalWindowGeometry);
  Bind(wxEVT_MOVE, [this](wxMoveEvent& event) {
    RememberWindowGeometry();
    event.Skip();
  });
  Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
    RememberWindowGeometry();
    event.Skip();
  });
#endif
}

void ConfigurationDialog::SaveReadOnlyGribForecastSettings() {
  const weather_routing::ReadOnlyGribForecastSettings settings{
      m_cbReadOnlyGribForecast->GetValue(),
      m_cReadOnlyGribAllowance->GetSelection() != 1,
      m_sReadOnlyGribLimitMiB->GetValue()};
  m_cReadOnlyGribAllowance->Enable(settings.enabled);
  m_sReadOnlyGribLimitMiB->Enable(settings.enabled && !settings.automatic);
  auto* config = GetOCPNConfigObject();
  settings.Save(*config);
  config->Flush();
}

#ifdef __OCPN__ANDROID__
void ConfigurationDialog::SetAndroidEndpoint(bool start, const wxString& name) {
  if (!CanEditSelection()) return;
  auto* choice = start ? m_cStart : m_cEnd;
  if (start) {
    m_rbStartFromBoat->SetValue(false);
    m_rbStartWaypointSelection->SetValue(false);
    m_rbStartPositionSelection->SetValue(true);
  } else {
    m_rbEndWaypointSelection->SetValue(false);
    m_rbEndPositionSelection->SetValue(true);
  }
  AddPositions(start);
  choice->SetStringSelection(name);
  m_edited_controls.push_back(start ? static_cast<wxObject*>(m_rbStartPositionSelection)
                                    : static_cast<wxObject*>(m_rbEndPositionSelection));
  m_edited_controls.push_back(choice);
  Update();
  ShowAndroidSection(0);
}

void ConfigurationDialog::ShowAndroidSection(size_t section) {
  if (section < m_notebook7->GetPageCount()) m_notebook7->SetSelection(section);
  wxWindow* canvas = GetCanvasByIndex(0);
  const wxSize size = canvas ? canvas->GetClientSize() : ::wxGetDisplaySize();
  SetSize(20, 15, size.x - 40, size.y - 30);
  if (section == 5) UpdateAndroidMemoryStatus();
  RefreshEditAvailability();
  Show();
  Raise();
}

void ConfigurationDialog::UpdateAndroidMemoryStatus() {
  if (!m_androidMemoryStatus) return;
  const auto routes = m_WeatherRouting.CurrentRouteMaps(false);
  if (routes.empty()) return;
  const auto config = routes.front()->GetConfiguration();
  const auto available = weather_routing::AvailablePhysicalMemoryMiB();
  const auto cache = weather_routing::EvaluateGribTimelineCacheAdmission(
      config.SelectedGribTimelineCacheMiB(), config.IsFastEngine(), available);
  const wxString text = available
      ? wxString::Format(_("Available RAM: %llu MiB. GRIB cache allowance now: %d MiB.\nCache retention and concurrent routes adapt to RAM; forecast resolution and routing effort are preserved."),
          static_cast<unsigned long long>(available), cache.effective_mib)
      : _("RAM information unavailable. Conservative Android cache and concurrency limits apply.");
  WR_WrapAndroidText(m_androidMemoryStatus, text,
      wxMax(350, GetClientSize().x - 80));
  m_androidMemoryStatus->Show();
  m_androidMemoryStatus->GetParent()->Layout();
  if (auto* page = wxDynamicCast(m_androidMemoryStatus->GetParent(), wxScrolledWindow))
    page->FitInside();
}

void ConfigurationDialog::UpdateAndroidBoatName() {
  if (!m_androidBoatName) return;
  const wxString filename = wxFileName(m_tBoat->GetValue()).GetFullName();
  WR_WrapAndroidText(m_androidBoatName,
      filename.empty() ? _("Choose a boat file") : filename,
      wxMax(350, GetClientSize().x - 120));
  m_androidBoatName->GetParent()->Layout();
}
#endif

void ConfigurationDialog::RefreshTimeZoneControls() {
  wxString displayZone =
      m_WeatherRouting.m_SettingsDialog.DisplayTimeZone();
  if (m_cTimeZone->FindString(displayZone) == wxNOT_FOUND) {
    displayZone = marine_time::SystemTimeZone();
  }
  if (m_cTimeZone->FindString(displayZone) == wxNOT_FOUND) displayZone = "UTC";
  m_cTimeZone->SetStringSelection(displayZone);
  m_cbUseLocalTimeZone->SetValue(
      m_WeatherRouting.m_SettingsDialog.UseLocalTimeZone());
  m_cTimeZone->Enable(m_cbUseLocalTimeZone->GetValue());
}

void ConfigurationDialog::ShowDivertedCourseSetting() {
  for (auto* parent = m_sMaxDivertedCourse->GetParent(); parent;
       parent = parent->GetParent()) {
    const auto page = m_notebook7->FindPage(parent);
    if (page == wxNOT_FOUND) continue;
#ifdef __OCPN__ANDROID__
    ShowAndroidSection(page);
#else
    m_notebook7->SetSelection(page);
    Show();
    Raise();
#endif
    m_sMaxDivertedCourse->SetFocus();
    return;
  }
}

ConfigurationDialog::~ConfigurationDialog() {
#ifndef __OCPN__ANDROID__
  if (!IsShown()) return;
#endif
  SaveWindowGeometry();
}

#ifndef __OCPN__ANDROID__
bool ConfigurationDialog::Show(bool show) {
  if (show) RefreshEditAvailability();
  if (show && !IsShown() && !IsMaximized() && !IsIconized()) {
    const wxRect current = GetRect();
    m_normalWindowGeometry = ConstrainConfigurationGeometry(this, current);
    if (m_normalWindowGeometry != current) SetSize(m_normalWindowGeometry);
  } else if (!show && IsShown()) {
    SaveWindowGeometry();
  }
  return ConfigurationDialogBase::Show(show);
}

void ConfigurationDialog::RememberWindowGeometry() {
  if (IsShown() && !IsMaximized() && !IsIconized())
    m_normalWindowGeometry = GetRect();
}
#endif

void ConfigurationDialog::SaveWindowGeometry() {
  if (getenv("WR_HEADLESS_ROUTE_TEST")) return;
  auto* config = GetOCPNConfigObject();
  if (!config) return;
#ifdef __OCPN__ANDROID__
  const wxRect bounds = GetRect();
#else
  RememberWindowGeometry();
  const wxRect bounds = ConstrainConfigurationGeometry(this, m_normalWindowGeometry);
#endif
  config->Write("/PlugIns/WeatherRouting/ConfigurationX", bounds.x);
  config->Write("/PlugIns/WeatherRouting/ConfigurationY", bounds.y);
  config->Write("/PlugIns/WeatherRouting/ConfigurationWidth", bounds.width);
  config->Write("/PlugIns/WeatherRouting/ConfigurationHeight", bounds.height);
#ifndef __OCPN__ANDROID__
  config->Flush();
#endif
}

void ConfigurationDialog::EditBoat() {
  if (!CanEditSelection()) return;
  m_WeatherRouting.m_BoatDialog.LoadPolar(m_tBoat->GetValue());
  m_WeatherRouting.m_BoatDialog.Show();
}
void ConfigurationDialog::OnGribTime(wxCommandEvent& event) {
  SetStartDateTime(m_GribTimelineTime);
  Update();
}

void ConfigurationDialog::OnCurrentTime(wxCommandEvent& event) {
  SetStartDateTime(wxDateTime::Now());
  Update();
}

void ConfigurationDialog::OnUseCurrentTime(wxCommandEvent& event) {
  if (m_cbUseCurrentTime->IsChecked() &&
      m_rbRouteByDepartureTime->GetValue())
    SetStartDateTime(wxDateTime::Now());
  UpdateRoutingTimeModeControls();
  Update();
}

void ConfigurationDialog::OnTimeZoneDisplay(wxCommandEvent& event) {
  const std::list<RouteMapOverlay*> routes =
      m_WeatherRouting.CurrentRouteMaps();
  wxDateTime selectedTime;
  if (!routes.empty()) {
    const RouteMapConfiguration configuration =
        routes.front()->GetConfiguration();
    selectedTime = m_rbRouteByArrivalTime->GetValue()
                       ? configuration.PlannedArrivalTime
                       : configuration.StartTime;
  }
  if (m_rbRouteByDepartureTime->GetValue() &&
      m_cbUseCurrentTime->IsChecked())
    selectedTime = wxDateTime::Now();
  if (!selectedTime.IsValid()) selectedTime = wxDateTime::Now();

  wxString zone = m_cTimeZone->GetStringSelection();
  if (!marine_time::IsTimeZoneAvailable(zone)) {
    zone = marine_time::SystemTimeZone();
    if (!marine_time::IsTimeZoneAvailable(zone)) zone = "UTC";
    m_cTimeZone->SetStringSelection(zone);
  }
  m_WeatherRouting.m_SettingsDialog.SetDisplayTimeZone(
      m_cbUseLocalTimeZone->GetValue(), zone);
  m_cTimeZone->Enable(m_cbUseLocalTimeZone->GetValue());

  m_bBlockUpdate = true;
  SetStartDateTime(selectedTime);
  m_bBlockUpdate = false;
  m_WeatherRouting.UpdateColumns();
  m_WeatherRouting.UpdateDisplaySettings();
  Update();
}

void ConfigurationDialog::OnRoutingTimeMode(wxCommandEvent& event) {
#ifdef __OCPN__ANDROID__
  if (m_bBlockUpdate) return;
  OnValueChange(event);
#endif
  const bool arrival = m_rbRouteByArrivalTime->GetValue();
  std::list<RouteMapOverlay*> routes = m_WeatherRouting.CurrentRouteMaps();
  if (!routes.empty()) {
    const RouteMapConfiguration configuration =
        routes.front()->GetConfiguration();
    wxDateTime selectedTime =
        arrival ? configuration.PlannedArrivalTime : configuration.StartTime;
    if (!selectedTime.IsValid())
      selectedTime = arrival ? wxDateTime::Now() + wxTimeSpan::Hours(24)
                             : wxDateTime::Now();
    m_bBlockUpdate = true;
    SetStartDateTime(selectedTime);
    m_sDepartureTimeOptimizationRangeHours->SetValue(
        arrival ? std::max(1, configuration.ArrivalSearchHorizonMinutes / 60)
                : std::max(
                      0,
                      configuration.DepartureTimeOptimizationRangeMinutes /
                          60));
    m_sArrivalSafetyMarginMinutes->SetValue(
        std::max(0, configuration.ArrivalSafetyMarginMinutes));
    m_cbUseCurrentTime->SetValue(
        !arrival && configuration.UseCurrentTime);
    m_cbDepartureTimeOptimizationEnabled->SetValue(
        arrival || configuration.DepartureTimeOptimizationEnabled);
    m_bBlockUpdate = false;
  }
  OnValueChange(event);
  UpdateRoutingTimeModeControls();
  Update();
}

void ConfigurationDialog::RefreshDepartureChartDisplayControls() {
  const auto routes = m_WeatherRouting.CurrentRouteMaps();
  int mode = wxNOT_FOUND;
  bool first = true;
  bool enabled = !routes.empty();
  for (auto* route : routes) {
    const auto configuration = route->GetConfiguration();
    if (first) mode = configuration.DepartureTimeOptimizationChartDisplay;
    else if (mode != configuration.DepartureTimeOptimizationChartDisplay)
      mode = wxNOT_FOUND;
    first = false;
    enabled &= configuration.TimeMode ==
                   RouteMapConfiguration::ROUTE_BY_DEPARTURE_TIME &&
               (configuration.DepartureTimeOptimizationEnabled ||
                configuration.DepartureTimeOptimizationCandidate);
  }
  m_cDepartureChartDisplay->SetSelection(mode);
  m_cDepartureChartDisplay->Enable(enabled);
}

void ConfigurationDialog::UpdateRoutingTimeModeControls() {
  const bool arrival = m_rbRouteByArrivalTime->GetValue();
  m_staticTextPlannedTime->SetLabel(
#ifdef __OCPN__ANDROID__
      arrival ? _("Arrival deadline") : _("Departure"));
#else
      arrival ? _("Planned Arrival Time") : _("Planned Departure Time"));
#endif
  m_dpStartDate->SetToolTip(
      arrival ? _("Select the required destination arrival date.")
              : _("Select the departure date for weather routing."));
  m_tpTime->SetToolTip(
      arrival ? _("Select the required destination arrival time.")
              : _("Select the departure time for weather routing."));
  m_cbUseCurrentTime->Enable(!arrival);
  if (arrival) m_cbUseCurrentTime->SetValue(false);
  const bool manualTime = arrival || !m_cbUseCurrentTime->IsChecked();
  m_dpStartDate->Enable(manualTime);
  m_tpTime->Enable(manualTime);
  m_bGribTime->Enable(manualTime);
  m_bCurrentTime->Enable(!arrival && manualTime);

  m_cbDepartureTimeOptimizationEnabled->Enable(!arrival);
  if (arrival) m_cbDepartureTimeOptimizationEnabled->SetValue(true);
  m_cDepartureChartDisplay->Enable(
      !arrival && IsTriStateChecked(m_cbDepartureTimeOptimizationEnabled));
  m_staticTextDepartureRange->SetLabel(
#ifdef __OCPN__ANDROID__
      arrival ? _("Search before arrival") : _("Departure window +/-"));
#else
      arrival ? _("Search departures up to")
              : _("Range before/after departure +/-"));
#endif
  m_staticTextDepartureStep->SetLabel(
      arrival ? _("Initial search interval") : _("Step"));
  m_sDepartureTimeOptimizationRangeHours->SetToolTip(
      arrival
          ? _("Maximum number of hours before the planned arrival time in "
              "which the engine may search for a departure.")
          : _("Hours before and after the nominal departure time to test."));
  m_sDepartureTimeOptimizationStepHours->SetToolTip(
      arrival
          ? _("Initial interval between arrival-planning departure probes. "
              "The engine refines promising times automatically.")
          : _("Hours between alternative departure time calculations."));
  m_sDepartureTimeOptimizationStepMinutes->SetToolTip(
      arrival
          ? _("Initial interval between arrival-planning departure probes. "
              "The engine refines promising times automatically.")
          : _("Minutes between alternative departure time calculations."));
  m_staticTextArrivalSafetyMargin->Show(arrival);
  m_sArrivalSafetyMarginMinutes->Show(arrival);
  m_staticTextArrivalSafetyMarginMinutes->Show(arrival);
  m_tArrivalPlanningHint->Show(arrival);
#ifdef __OCPN__ANDROID__
  const wxSize current_size = GetSize();
  Layout();
  Fit();
  const wxSize fitted_size = GetSize();
  SetSize(wxSize(std::max(current_size.x, fitted_size.x),
                 std::max(current_size.y, fitted_size.y)));
#else
  m_pBasic->FitInside();
  Layout();
#endif
}

void ConfigurationDialog::OnStartFromBoat(wxCommandEvent& event) {
#ifdef __OCPN__ANDROID__
  if (m_bBlockUpdate) return;
  OnValueChange(event);
#endif
  m_cStart->Enable(!m_rbStartFromBoat->GetValue());
  Update();
}

void ConfigurationDialog::OnStartFromPosition(wxCommandEvent& event) {
#ifdef __OCPN__ANDROID__
  if (m_bBlockUpdate) return;
#endif
  AddPositions(true);
#ifdef __OCPN__ANDROID__
  m_edited_controls.push_back(m_cStart);
  OnValueChange(event);
#endif
  m_cStart->Enable(m_rbStartPositionSelection->GetValue());
  Update();
}

void ConfigurationDialog::OnStartFromWaypoint(wxCommandEvent& event) {
#ifdef __OCPN__ANDROID__
  if (m_bBlockUpdate) return;
#endif
  AddWaypoints(true);
#ifdef __OCPN__ANDROID__
  m_edited_controls.push_back(m_cStart);
  OnValueChange(event);
#endif
  m_cStart->Enable(m_rbStartWaypointSelection->GetValue());
  Update();
}

void ConfigurationDialog::OnEndAtPosition(wxCommandEvent& event) {
#ifdef __OCPN__ANDROID__
  if (m_bBlockUpdate) return;
#endif
  AddPositions(false);
#ifdef __OCPN__ANDROID__
  m_edited_controls.push_back(m_cEnd);
  OnValueChange(event);
#endif
  m_cEnd->Enable(m_rbEndPositionSelection->GetValue());
  Update();
}

void ConfigurationDialog::OnEndAtWaypoint(wxCommandEvent& event) {
#ifdef __OCPN__ANDROID__
  if (m_bBlockUpdate) return;
#endif
  AddWaypoints(false);
#ifdef __OCPN__ANDROID__
  m_edited_controls.push_back(m_cEnd);
  OnValueChange(event);
#endif
  m_cEnd->Enable(m_rbEndWaypointSelection->GetValue());
  Update();
}

void ConfigurationDialog::OnAvoidCyclones(wxCommandEvent& event) { Update(); }

void ConfigurationDialog::OnUseMotor(wxCommandEvent& event) {
  const bool enabled = m_cbUseMotor->IsChecked();
  m_sMotorSpeedThreshold->Enable(enabled);
  m_sMotorSpeed->Enable(enabled);
  OnValueChange(event);
  Update();
}

void ConfigurationDialog::OnUseOptimalAngles(wxCommandEvent& event) {
  // Optimal angles refine the user's configured course envelope; they never
  // widen or overwrite it.
  Update();
}

void ConfigurationDialog::OnBoatFilename(wxCommandEvent& event) {
  WR_FileDialog openDialog(
      this, _("Select Boat File"), wxFileName(m_tBoat->GetValue()).GetPath(),
      wxT(""), wxT("xml (*.xml)|*.XML;*.xml|All files (*.*)|*.*"), wxFD_OPEN);

  if (openDialog.ShowModal() == wxID_OK) SetBoatFilename(openDialog.GetPath());
}

#define SET_CHECKBOX_FIELD(FIELD, VALUE)                          \
  do {                                                            \
    bool alltrue = true, allfalse = true;                         \
    for (std::list<RouteMapConfiguration>::iterator it =          \
             configurations.begin();                              \
         it != configurations.end(); it++)                        \
      if (VALUE)                                                  \
        allfalse = false;                                         \
      else                                                        \
        alltrue = false;                                          \
    m_cb##FIELD->Set3StateValue(alltrue    ? wxCHK_CHECKED        \
                                : allfalse ? wxCHK_UNCHECKED      \
                                           : wxCHK_UNDETERMINED); \
  } while (0)

#define SET_CHECKBOX(FIELD) SET_CHECKBOX_FIELD(FIELD, (*it).FIELD)

#define SET_CONTROL_VALUE(VALUE, CONTROL, SETTER, TYPE, NULLVALUE)          \
  do {                                                                      \
    bool allsame = true;                                                    \
    std::list<RouteMapConfiguration>::iterator it = configurations.begin(); \
    TYPE value = (VALUE);                                                   \
    for (it++; it != configurations.end(); it++) {                          \
      if (value != (VALUE)) {                                               \
        allsame = false;                                                    \
        break;                                                              \
      }                                                                     \
    }                                                                       \
    CONTROL->SETTER(allsame ? value : TYPE(NULLVALUE));                     \
    wxSize s(CONTROL->GetSize());                                           \
    if (allsame)                                                            \
      CONTROL->SetForegroundColour(wxColour(0, 0, 0));                      \
    else                                                                    \
      CONTROL->SetForegroundColour(wxColour(180, 180, 180));                \
    CONTROL->Fit();                                                         \
    CONTROL->SetSize(s);                                                    \
  } while (0)

#define SET_CONTROL(FIELD, CONTROL, SETTER, TYPE, NULLVALUE) \
  SET_CONTROL_VALUE((*it).FIELD, CONTROL, SETTER, TYPE, NULLVALUE)

template <typename Choice>
static void SetConfigurationChoiceValue(Choice* combo,
                                        const wxString& value) {
  combo->SetSelection(value.empty() ? wxNOT_FOUND
                                   : combo->FindString(value, true));
}

#define SET_CHOICE_VALUE(FIELD, VALUE)                                        \
  do {                                                                        \
    bool allsame = true;                                                      \
    std::list<RouteMapConfiguration>::iterator it = configurations.begin();   \
    wxString value = VALUE;                                                   \
    for (it++; it != configurations.end(); it++) {                            \
      if (value != VALUE) {                                                   \
        allsame = false;                                                      \
        break;                                                                \
      }                                                                       \
    }                                                                         \
    if (allsame)                                                              \
      SetConfigurationChoiceValue(m_c##FIELD, value);                        \
    else                                                                      \
      m_c##FIELD->SetSelection(wxNOT_FOUND);                                  \
  } while (0)
#define SET_CHOICE(FIELD) SET_CHOICE_VALUE(FIELD, (*it).FIELD)

#define SET_SPIN_VALUE(FIELD, VALUE) \
  SET_CONTROL_VALUE(VALUE, m_s##FIELD, SetValue, int, value)

#define SET_SPIN(FIELD) SET_SPIN_VALUE(FIELD, (*it).FIELD)

#define SET_SPIN_DOUBLE_VALUE(FIELD, VALUE) \
  SET_CONTROL_VALUE(VALUE, m_s##FIELD, SetValue, double, value)

#define SET_SPIN_DOUBLE(FIELD) SET_SPIN_DOUBLE_VALUE(FIELD, (*it).FIELD)

#define NO_EDITED_CONTROLS 0

void ConfigurationDialog::SetConfigurations(
    std::list<RouteMapConfiguration> configurations) {
  m_bBlockUpdate = true;

  m_edited_controls.clear();

  if (configurations.empty()) {
    m_bBlockUpdate = false;
    RefreshEditAvailability();
    return;
  }

  std::list<RouteMapConfiguration>::iterator it = configurations.begin();

  const bool routeByArrival =
      it->TimeMode == RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME;
  wxDateTime displayedTime =
      routeByArrival ? it->PlannedArrivalTime : it->StartTime;
  if (!routeByArrival && it->UseCurrentTime)
    displayedTime = wxDateTime::Now();
  if (!displayedTime.IsValid()) displayedTime = it->StartTime;
  const wxDateTime wall =
      m_WeatherRouting.m_SettingsDialog.ToDisplayWallClock(displayedTime);
#ifdef __OCPN__ANDROID__
  wxDateTime timeValue = TabletWallPicker(wall);
#else
  wxDateTime timeValue(
      wall.GetDay(wxDateTime::UTC), wall.GetMonth(wxDateTime::UTC),
      wall.GetYear(wxDateTime::UTC), wall.GetHour(wxDateTime::UTC),
      wall.GetMinute(wxDateTime::UTC), wall.GetSecond(wxDateTime::UTC));
#endif
  wxDateTime dateValue = timeValue.GetDateOnly();
  SET_CONTROL_VALUE(dateValue, m_dpStartDate, SetValue, wxDateTime,
                    wxDateTime());
  SET_CONTROL_VALUE(timeValue, m_tpTime, SetValue, wxDateTime, wxDateTime());
#ifdef __OCPN__ANDROID__
  SetTabletPickerText(m_dpStartDate, dateValue, true);
  SetTabletPickerText(m_tpTime, timeValue, false);
#endif

  m_rbRouteByDepartureTime->SetValue(!routeByArrival);
  m_rbRouteByArrivalTime->SetValue(routeByArrival);
  m_cbUseLocalTimeZone->SetValue(
      m_WeatherRouting.m_SettingsDialog.UseLocalTimeZone());
  m_cTimeZone->SetStringSelection(
      m_WeatherRouting.m_SettingsDialog.DisplayTimeZone());
  m_cTimeZone->Enable(m_cbUseLocalTimeZone->GetValue());
  SET_CHECKBOX(UseCurrentTime);
  SET_CHECKBOX(DepartureTimeOptimizationEnabled);
  int chartDisplay = it->DepartureTimeOptimizationChartDisplay;
  for (const auto& configuration : configurations)
    if (configuration.DepartureTimeOptimizationChartDisplay != chartDisplay)
      chartDisplay = wxNOT_FOUND;
  m_cDepartureChartDisplay->SetSelection(chartDisplay);
  if (routeByArrival) {
    m_cbUseCurrentTime->SetValue(false);
    m_cbDepartureTimeOptimizationEnabled->SetValue(true);
  }
  SET_SPIN_VALUE(DepartureTimeOptimizationRangeHours,
                 routeByArrival
                     ? (*it).ArrivalSearchHorizonMinutes / 60
                     : (*it).DepartureTimeOptimizationRangeMinutes / 60);
  SET_SPIN_VALUE(DepartureTimeOptimizationStepHours,
                 (*it).DepartureTimeOptimizationStepMinutes / 60);
  SET_SPIN_VALUE(DepartureTimeOptimizationStepMinutes,
                 (*it).DepartureTimeOptimizationStepMinutes % 60);
  bool sameShoreline = true;
  for (const auto& config : configurations)
    sameShoreline = sameShoreline && config.SelectedShorelineResolution() == it->SelectedShorelineResolution();
  const int shorelineValue = sameShoreline ? it->SelectedShorelineResolution() : wxNOT_FOUND;
  const auto shorelineChoice = std::find(m_shorelineChoiceResolutions.begin(),
                                        m_shorelineChoiceResolutions.end(), shorelineValue);
  m_cShorelineResolution->SetSelection(shorelineChoice == m_shorelineChoiceResolutions.end()
      ? wxNOT_FOUND : static_cast<int>(shorelineChoice - m_shorelineChoiceResolutions.begin()));
  const auto firstEngine = it->EngineSettings.engine;
  const bool firstAdaptive = it->AutomaticAdaptiveSettings;
  const bool sameAdaptive = std::all_of(configurations.begin(), configurations.end(),
      [&](const auto& c) { return c.AutomaticAdaptiveSettings == firstAdaptive; });
  m_cbAutomaticAdaptiveSettings->Set3StateValue(!sameAdaptive ? wxCHK_UNDETERMINED :
      firstAdaptive ? wxCHK_CHECKED : wxCHK_UNCHECKED);
  const bool sameDurationLimit = std::all_of(configurations.begin(), configurations.end(),
      [&](const auto& c) { return c.LimitPassageDuration == it->LimitPassageDuration; });
  m_cbLimitPassageDuration->Set3StateValue(!sameDurationLimit ? wxCHK_UNDETERMINED :
      it->LimitPassageDuration ? wxCHK_CHECKED : wxCHK_UNCHECKED);
  const bool sameDurationDays = std::all_of(configurations.begin(), configurations.end(),
      [&](const auto& c) { return c.PassageDurationDays == it->PassageDurationDays; });
  m_sPassageDurationDays->SetValue(it->PassageDurationDays);
  m_sPassageDurationDays->SetForegroundColour(sameDurationDays
      ? wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT) : wxColour(150, 110, 0));
  bool sameEngine = true;
  for (const auto& config : configurations)
    sameEngine = sameEngine && config.EngineSettings.engine == firstEngine;
  m_cRoutingEngine->SetSelection(!sameEngine ? wxNOT_FOUND :
      weather_routing::EngineSelection(firstEngine));
  m_cBasicRoutingMode->SetSelection(!sameEngine ? wxNOT_FOUND :
      firstEngine == weather_routing::RoutingEngine::Auto ? 0 :
      firstEngine == weather_routing::RoutingEngine::All ? 1 : wxNOT_FOUND);
  for (unsigned i = 0; i < m_cbAutoEngines.size(); ++i) {
    const auto bit = weather_routing::EngineBit(weather_routing::kSequenceEngines[i]);
    for (bool all : {false, true}) {
      auto* check = all ? m_cbAllEngines[i] : m_cbAutoEngines[i];
      const auto mask = all ? it->EngineSettings.allEngines : it->EngineSettings.autoEngines;
      const bool value = (weather_routing::MigrateRetiredEngineMask(mask) & bit) != 0;
      bool same = true;
      for (const auto& config : configurations) {
        const auto otherMask = all ? config.EngineSettings.allEngines : config.EngineSettings.autoEngines;
        same &= ((weather_routing::MigrateRetiredEngineMask(otherMask) & bit) != 0) == value;
      }
      check->Set3StateValue(same ? (value ? wxCHK_CHECKED : wxCHK_UNCHECKED) : wxCHK_UNDETERMINED);
    }
  }
  m_sQuickOffshoreStepMinutes->SetRange(it->IsQuick() ? 10 : 1,
                                      it->IsQuick() ? 360 : 60060);
  SET_SPIN_VALUE(QuickMemoryBudgetMiB, (*it).EngineSettings.FastSettings().memoryBudgetMiB);
  SET_SPIN(MainGribTimelineCacheMiB);
  SET_SPIN_VALUE(QuickGribTimelineCacheMiB, (*it).FastGribTimelineCacheMiB());
  SET_SPIN_VALUE(QuickOffshoreStepMinutes, (*it).IsQuick()
      ? (*it).EngineSettings.quick.offshoreStepMinutes
      : static_cast<int>(weather_routing::QuickTimeStepSeconds((*it).DeltaTime) / 60));
  SET_SPIN_DOUBLE_VALUE(QuickHeadingStepDegrees, (*it).EngineSettings.FastSettings().headingStepDegrees);
  SET_SPIN_VALUE(QuickMaximumSearchAngle, (*it).EngineSettings.FastSettings().maximumSearchAngle);
  SET_SPIN(ArrivalSafetyMarginMinutes);
  SET_SPIN(DepartureTimeOptimizationConcurrentRoutes);
  const int firstRoutingEffort =
      weather_routing::NormalizeRoutingEffortPercent(it->RoutingEffortPercent);
  bool allRoutingEffortSame = true;
  for (auto compare = std::next(it); compare != configurations.end();
       ++compare) {
    if (weather_routing::NormalizeRoutingEffortPercent(
            compare->RoutingEffortPercent) != firstRoutingEffort) {
      allRoutingEffortSame = false;
      break;
    }
  }
  m_cRoutingEffortPercent->SetSelection(
      allRoutingEffortSame ? RoutingEffortSelection(firstRoutingEffort)
                           : wxNOT_FOUND);
  m_cRoutingEffortPercent->SetForegroundColour(
      allRoutingEffortSame ? wxColour(0, 0, 0) : wxColour(180, 180, 180));
  m_sChartSafetyRamCacheMiB->SetValue(
      m_WeatherRouting.ChartSafetyRamCacheMiB());
  UpdateChartSafetyRamLabel();

  SET_SPIN_VALUE(TimeStepHours, (int)((*it).DeltaTime / 3600));
  SET_SPIN_VALUE(TimeStepMinutes, ((int)(*it).DeltaTime / 60) % 60);


  SET_CONTROL(boatFileName, m_tBoat, SetValue, wxString, wxString());
#ifdef __OCPN__ANDROID__
  UpdateAndroidBoatName();
#endif
  long l = m_tBoat->GetValue().Length();
  m_tBoat->SetSelection(l, l);

  // if there's a Route GUID it's an OpenCPN route, in that case disable start
  // and end.
  bool oRoute = false;
  bool allStartFromBoat = true;
  bool allStartFromPosition = true;
  bool allStartFromWaypoint = true;
  bool allEndAtPosition = true;
  bool allEndAtWaypoint = true;
  for (auto it : configurations) {
    if (!it.RouteGUID.IsEmpty()) {
      oRoute = true;
      break;
    }
    if (it.StartType != RouteMapConfiguration::START_FROM_BOAT)
      allStartFromBoat = false;
    if (it.StartType != RouteMapConfiguration::START_FROM_POSITION)
      allStartFromPosition = false;
    if (it.StartType != RouteMapConfiguration::START_FROM_WAYPOINT)
      allStartFromWaypoint = false;
    if (it.EndType != RouteMapConfiguration::END_AT_POSITION)
      allEndAtPosition = false;
    if (it.EndType != RouteMapConfiguration::END_AT_WAYPOINT)
      allEndAtWaypoint = false;
  }

  if (allStartFromWaypoint)
    AddWaypoints(true);
  else
    AddPositions(true);
  if (allEndAtWaypoint)
    AddWaypoints(false);
  else
    AddPositions(false);

  wxString start = (*it).Start;
  if (allStartFromWaypoint && !(*it).StartGUID.IsEmpty()) {
    wxString waypoint_name = WaypointNameForGuid((*it).StartGUID);
    if (!waypoint_name.IsEmpty()) start = waypoint_name;
  }
  SET_CHOICE_VALUE(Start, start);
  if (allStartFromWaypoint) SelectWaypointByGuid(m_cStart, (*it).StartGUID);

  wxString end = (*it).End;
  if (allEndAtWaypoint && !(*it).EndGUID.IsEmpty()) {
    wxString waypoint_name = WaypointNameForGuid((*it).EndGUID);
    if (!waypoint_name.IsEmpty()) end = waypoint_name;
  }
  SET_CHOICE_VALUE(End, end);
  if (allEndAtWaypoint) SelectWaypointByGuid(m_cEnd, (*it).EndGUID);

  const bool sharedPassage = configurations.size() > 1 &&
      !it->MultiLegGroupId.IsEmpty() &&
      std::all_of(configurations.begin(), configurations.end(), [&](const auto& config) {
        return config.IsMultiLegGenerated && config.MultiLegGroupId == it->MultiLegGroupId;
      });
  m_endpointLocked = oRoute || sharedPassage;
#ifdef __OCPN__ANDROID__
  if (auto* title = wxDynamicCast(FindWindowByName("wr-android-title", this), wxStaticText))
    title->SetLabel(sharedPassage
        ? wxString::Format(_("Passage setup (%lu legs)"),
                           static_cast<unsigned long>(configurations.size()))
        : _("Route setup"));
#endif
  m_rbStartFromBoat->Enable(!m_endpointLocked);
  m_rbStartPositionSelection->Enable(!m_endpointLocked);
  m_rbStartWaypointSelection->Enable(!m_endpointLocked);
  m_rbEndPositionSelection->Enable(!m_endpointLocked);
  m_rbEndWaypointSelection->Enable(!m_endpointLocked);
  m_rbStartFromBoat->SetValue(allStartFromBoat);
  m_rbStartPositionSelection->SetValue(allStartFromPosition);
  m_rbStartWaypointSelection->SetValue(allStartFromWaypoint);
  m_rbEndPositionSelection->SetValue(allEndAtPosition);
  m_rbEndWaypointSelection->SetValue(allEndAtWaypoint);

  m_cStart->Enable(!m_endpointLocked && !m_rbStartFromBoat->GetValue());
  m_cEnd->Enable(!m_endpointLocked);

  UpdateRoutingTimeModeControls();

  SET_SPIN(FromDegree);
  SET_SPIN(ToDegree);
  SET_CHECKBOX(UseOptimalAngles);
  SET_SPIN_DOUBLE(ByDegrees);


  SET_CHECKBOX(UseMotor);
  SET_SPIN_DOUBLE(MotorSpeedThreshold);
  SET_SPIN_DOUBLE(MotorSpeed);
  const bool motorEnabled = m_cbUseMotor->IsChecked();
  m_sMotorSpeedThreshold->Enable(motorEnabled);
  m_sMotorSpeed->Enable(motorEnabled);

  SET_CHOICE_VALUE(Integrator,
                   ((*it).Integrator == RouteMapConfiguration::RUNGE_KUTTA
                        ? _T("Runge Kutta")
                        : _T("Newton")));

  SET_SPIN(MaxDivertedCourse);
  SET_SPIN(MaxCourseAngle);
  SET_SPIN(MaxSearchAngle);
  SET_SPIN(MaxTrueWindKnots);
  SET_SPIN(MaxApparentWindKnots);

  SET_SPIN_DOUBLE(MaxSwellMeters);
  SET_SPIN(MaxLatitude);
  SET_SPIN(TackingTime);
  SET_SPIN(JibingTime);
  SET_SPIN(SailPlanChangeTime);
  SET_SPIN(WindVSCurrent);

  SET_CHECKBOX(AvoidCycloneTracks);
  SET_SPIN(CycloneMonths);
  SET_SPIN(CycloneDays);
  SET_SPIN_DOUBLE(SafetyMarginLand);
  SET_SPIN_DOUBLE(MinimumDepthMeters);

  SET_CHECKBOX(DetectLand);
  SET_CHECKBOX(DetectBoundary);
  SET_CHECKBOX(Currents);
  SET_CHECKBOX(OptimizeTacking);
  SET_CHECKBOX(ExploreComfortAlternatives);
  SET_SPIN(ComfortAdditionalPercent);
  SET_SPIN(ComfortMaximumSeconds);

  SET_CHECKBOX(InvertedRegions);
  SET_CHECKBOX(UseReverseReachabilityRecovery);
  SET_CHECKBOX(Anchoring);
  SET_CHECKBOX(RequireWaveCoverage);

  SET_CHECKBOX(UseGrib);
  SET_CHECKBOX(AllowSpatialWindFallback);
  SET_CONTROL(ClimatologyType, m_cClimatologyType, SetSelection, int, -1);
  SET_CHECKBOX(AllowDataDeficient);
  SET_SPIN_VALUE(WindStrength, (int)((*it).WindStrength * 100));

  SET_SPIN_VALUE(UpwindEfficiency, (int)((*it).UpwindEfficiency * 100));
  SET_SPIN_VALUE(DownwindEfficiency, (int)((*it).DownwindEfficiency * 100));
  SET_SPIN_VALUE(NightCumulativeEfficiency,
                 (int)((*it).NightCumulativeEfficiency * 100));

  UpdateEngineControls();
#ifdef __OCPN__ANDROID__
  m_cEnginePreset->SetMinSize(wxSize(220, 72));
#endif
  RefreshEnginePresetStatus();
  RefreshDepartureChartDisplayControls();
  m_bBlockUpdate = false;
  RefreshEditAvailability();
}

void ConfigurationDialog::AddSource(wxString name) {
  if (m_rbStartPositionSelection->GetValue()) m_cStart->Append(name);
  if (m_rbEndPositionSelection->GetValue()) m_cEnd->Append(name);
}

void ConfigurationDialog::RemoveSource(wxString name) {
  int i = m_cStart->FindString(name, true);
  if (i >= 0) m_cStart->Delete(i);
  i = m_cEnd->FindString(name, true);
  if (i >= 0) m_cEnd->Delete(i);
}

void ConfigurationDialog::RenameSource(const wxString& oldName,
                                       const wxString& newName) {
  int i = m_cStart->FindString(oldName, true);
  if (i >= 0) m_cStart->SetString(i, newName);
  i = m_cEnd->FindString(oldName, true);
  if (i >= 0) m_cEnd->SetString(i, newName);
}

void ConfigurationDialog::ClearSources() {
  m_cStart->Clear();
  m_cEnd->Clear();
}

void ConfigurationDialog::AddWaypoints(const bool toStart) {
  RoutingEndpointChoice* combo = toStart ? m_cStart : m_cEnd;
  wxString value = combo->GetValue();
  const auto previous = GetWaypointGuidForSelection(combo);
  const auto choices = weather_routing::ReadWaypointChoices();
  wxWindowUpdateLocker lock(combo);
  combo->Clear();
  wxArrayString labels;
  labels.Alloc(choices.size());
  for (const auto& point : choices) {
    wxString label = weather_routing::HasPositionName(point.name)
        ? point.name : _("Unnamed waypoint");
#ifdef __OCPN__ANDROID__
    label = wxString::Format("%s  (%+.4f, %+.4f)", label, point.lat, point.lon);
#endif
    labels.Add(label);
  }
  if (!labels.empty()) combo->Append(labels);
  if (combo->GetCount() != choices.size()) {
    combo->Clear();
    return;
  }
  for (size_t i = 0; i < choices.size(); ++i)
    combo->SetClientObject(i, new wxStringClientData(choices[i].guid));

  if (!previous.empty()) {
    SelectWaypointByGuid(combo, previous);
    return;
  }

#ifdef __OCPN__ANDROID__
  if (combo->GetCount()) {
    const int selected = combo->FindString(value, true);
    combo->SetSelection(selected >= 0 ? selected : 0);
  }
#else
  combo->SetSelection(value.empty() ? wxNOT_FOUND
                                    : combo->FindString(value, true));
#endif
}

void ConfigurationDialog::AddPositions(const bool toStart) {
  RoutingEndpointChoice* combo = toStart ? m_cStart : m_cEnd;
  wxString value = combo->GetValue();
  combo->Clear();

  for (const auto& position : RouteMap::Positions)
    if (weather_routing::HasPositionName(position.Name))
      combo->Append(position.Name);

#ifdef __OCPN__ANDROID__
  if (combo->GetCount()) {
    const int selected = combo->FindString(value, true);
    combo->SetSelection(selected >= 0 ? selected : 0);
  }
#else
  combo->SetSelection(value.empty() ? wxNOT_FOUND
                                    : combo->FindString(value, true));
#endif
}

void ConfigurationDialog::SetBoatFilename(wxString path) {
  if (!CanEditSelection()) return;
  m_tBoat->SetValue(path);
#ifdef __OCPN__ANDROID__
  UpdateAndroidBoatName();
#endif
  long l = m_tBoat->GetValue().Length();
  m_tBoat->SetSelection(l, l);

  Update();
}

bool ConfigurationDialog::HandleEngineEdit(wxObject* control) {
  const bool mainField = control == m_sTimeStepHours || control == m_sTimeStepMinutes ||
      control == m_sByDegrees || control == m_cRoutingEffortPercent ||
      control == m_sMaxSearchAngle || control == m_cbUseReverseReachabilityRecovery;
  const bool quickField = control == m_sQuickOffshoreStepMinutes ||
      control == m_sQuickHeadingStepDegrees || control == m_sQuickMaximumSearchAngle;
  const bool durationField = control == m_cbLimitPassageDuration ||
      control == m_sPassageDurationDays;
  bool memberField = false;
  for (unsigned i = 0; i < m_cbAutoEngines.size(); ++i)
    memberField |= control == m_cbAutoEngines[i] || control == m_cbAllEngines[i];
  if (!mainField && !quickField && !memberField && !durationField &&
      control != m_cBasicRoutingMode && control != m_cRoutingEngine &&
      control != m_sQuickMemoryBudgetMiB && control != m_cbExploreComfortAlternatives &&
      control != m_sComfortAdditionalPercent && control != m_sComfortMaximumSeconds &&
      control != m_sMainGribTimelineCacheMiB && control != m_sQuickGribTimelineCacheMiB &&
      control != m_cShorelineSource && control != m_cShorelineResolution &&
      control != m_cbAllowSpatialWindFallback)
    return false;
  if (m_bBlockUpdate || !CanEditSelection()) return true;
  // A text/spin event queued before a mode change must not overwrite saved
  // manual inputs after the control has become policy-managed or disabled.
  if (auto* window = wxDynamicCast(control, wxWindow);
      window && !window->IsEnabled()) return true;
  // Engine edits must not round-trip unrelated controls: some old controls
  // display rounded percentages or mixed values. Keep their exact saved data.
  for (auto* route : m_WeatherRouting.CurrentRouteMaps(false)) {
    auto config = route->GetConfiguration();
    if (control == m_cbLimitPassageDuration) {
      if (m_cbLimitPassageDuration->Get3StateValue() == wxCHK_UNDETERMINED)
        continue;
      config.LimitPassageDuration = IsTriStateChecked(m_cbLimitPassageDuration);
    }
    if (control == m_cbAllowSpatialWindFallback) {
      if (m_cbAllowSpatialWindFallback->Get3StateValue() == wxCHK_UNDETERMINED)
        continue;
      config.AllowSpatialWindFallback = IsTriStateChecked(m_cbAllowSpatialWindFallback);
    }
    if (control == m_sPassageDurationDays) {
      config.PassageDurationDays = m_sPassageDurationDays->GetValue();
      m_sPassageDurationDays->SetForegroundColour(
          wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT));
    }
    if (control == m_cShorelineSource) {
      switch (m_cShorelineSource->GetSelection()) {
        case 0: config.passageShoreline = {}; break;
        case 1: config.passageShoreline = {"charts", {}}; break;
        case 2:
          if (m_currentOsmKey.empty()) continue;
          config.passageShoreline = {"osm", m_currentOsmKey};
          break;
        default: continue;  // Display-only entry for an older saved area.
      }
    }
    if (control == m_cShorelineResolution) {
      const int selection = m_cShorelineResolution->GetSelection();
      if (selection < 0 || selection >=
              static_cast<int>(m_shorelineChoiceResolutions.size())) continue;
      const int resolution = m_shorelineChoiceResolutions[selection];
      if (!weather_routing::ShorelineManager::Available(resolution)) continue;
      const bool chartMode = m_WeatherRouting.HasEnhancedChartSafety() &&
          m_cbUseExperimentalChartSafety->GetValue() && m_cbEnforceExperimentalChartSafety->GetValue();
      if (chartMode) config.ChartShorelineResolution = resolution;
      else config.ShorelineResolution = resolution;
    }
    if (control == m_cShorelineSource || control == m_cShorelineResolution) {
      config.engine_shorelines = {};
      config.engine_shoreline_descriptions = {};
      config.engine_shoreline_errors = {};
      config.shoreline_dataset.reset();
      config.shoreline_description.clear();
      config.shoreline_error.clear();
    }
    if (control == m_cbExploreComfortAlternatives &&
        m_cbExploreComfortAlternatives->Get3StateValue() != wxCHK_UNDETERMINED)
      config.ExploreComfortAlternatives = IsTriStateChecked(m_cbExploreComfortAlternatives);
    if (control == m_sComfortAdditionalPercent)
      config.ComfortAdditionalPercent = std::clamp(m_sComfortAdditionalPercent->GetValue(), 0, 400);
    if (control == m_sComfortMaximumSeconds)
      config.ComfortMaximumSeconds = std::clamp(m_sComfortMaximumSeconds->GetValue(), 0, 3600);
    for (unsigned i = 0; i < m_cbAutoEngines.size(); ++i) {
      const auto bit = weather_routing::EngineBit(weather_routing::kSequenceEngines[i]);
      for (bool all : {false, true}) {
        auto* check = all ? m_cbAllEngines[i] : m_cbAutoEngines[i];
        if (control != check || check->Get3StateValue() == wxCHK_UNDETERMINED) continue;
        auto& mask = all ? config.EngineSettings.allEngines : config.EngineSettings.autoEngines;
        mask = weather_routing::MigrateRetiredEngineMask(mask);
        if (IsTriStateChecked(check)) mask |= bit;
        else mask &= ~bit;
      }
    }
    if (control == m_cBasicRoutingMode) {
      const auto choice = m_cBasicRoutingMode->GetSelection();
      if (choice == wxNOT_FOUND) continue;
      config.EngineSettings.SetEngineId(choice == 0 ? "auto" : "all");
    }
    if (control == m_cRoutingEngine) {
      if (m_cRoutingEngine->GetSelection() == wxNOT_FOUND) continue;
      config.EngineSettings.engine = weather_routing::EngineFromSelection(m_cRoutingEngine->GetSelection());
      config.EngineSettings.unsupportedId.clear();
    }
    if (control == m_sTimeStepHours || control == m_sTimeStepMinutes) {
      // Preserve the other component for mixed selections unless it was edited.
      const int hours = control == m_sTimeStepHours ? m_sTimeStepHours->GetValue()
          : static_cast<int>(config.DeltaTime) / 3600;
      const int minutes = control == m_sTimeStepMinutes ? m_sTimeStepMinutes->GetValue()
          : (static_cast<int>(config.DeltaTime) / 60) % 60;
      config.DeltaTime = 3600 * hours + 60 * minutes;
    }
    if (control == m_sByDegrees) config.ByDegrees = m_sByDegrees->GetValue();
    if (control == m_cRoutingEffortPercent &&
        config.EngineSettings.engine != weather_routing::RoutingEngine::Auto)
      config.RoutingEffortPercent = RoutingEffortPercentForSelection(m_cRoutingEffortPercent->GetSelection());
    if (control == m_sMaxSearchAngle) config.MaxSearchAngle = m_sMaxSearchAngle->GetValue();
    if (control == m_cbUseReverseReachabilityRecovery)
      config.UseReverseReachabilityRecovery = IsTriStateChecked(m_cbUseReverseReachabilityRecovery);
    if (control == m_sQuickMemoryBudgetMiB)
      config.EngineSettings.FastSettings().memoryBudgetMiB = m_sQuickMemoryBudgetMiB->GetValue();
    if (control == m_sMainGribTimelineCacheMiB)
      config.MainGribTimelineCacheMiB =
          weather_routing::NormalizeGribTimelineCacheMiB(
              m_sMainGribTimelineCacheMiB->GetValue(), false);
    if (control == m_sQuickGribTimelineCacheMiB)
      config.FastGribTimelineCacheMiB() =
          weather_routing::NormalizeGribTimelineCacheMiB(
              m_sQuickGribTimelineCacheMiB->GetValue(), true);
    if (control == m_sQuickOffshoreStepMinutes) {
      if (config.IsQuick())
        config.EngineSettings.quick.offshoreStepMinutes = m_sQuickOffshoreStepMinutes->GetValue();
      else {
        config.DeltaTime = 60 * m_sQuickOffshoreStepMinutes->GetValue();
        config.EngineSettings.mainPreset = {};
      }
    }
    if (control == m_sQuickHeadingStepDegrees)
      config.EngineSettings.FastSettings().headingStepDegrees = m_sQuickHeadingStepDegrees->GetValue();
    if (control == m_sQuickMaximumSearchAngle)
      config.EngineSettings.FastSettings().maximumSearchAngle = m_sQuickMaximumSearchAngle->GetValue();
    if (mainField) config.EngineSettings.mainPreset = {};
    if (control == m_sTimeStepHours || control == m_sTimeStepMinutes)
      config.EngineSettings.original.preset = {};
    if (quickField) config.EngineSettings.FastSettings().preset = {};
    route->SetConfiguration(config);
    m_WeatherRouting.SaveLastUsedConfigurationDefaults(config);
  }
  if (control == m_cRoutingEngine || control == m_cBasicRoutingMode) {
    std::list<RouteMapConfiguration> selected;
    for (auto* route : m_WeatherRouting.CurrentRouteMaps(false))
      selected.push_back(route->GetConfiguration());
    SetConfigurations(selected);
  } else {
    UpdateEngineControls();
    RefreshEnginePresetStatus();
  }
  m_WeatherRouting.UpdateCurrentConfigurations();
  m_WeatherRouting.ScheduleAutoSave();
  return true;
}

void ConfigurationDialog::OnAdaptiveSettings(wxCommandEvent&) {
  if (m_bBlockUpdate || !CanEditSelection() || !m_cbAutomaticAdaptiveSettings ||
      m_cbAutomaticAdaptiveSettings->Get3StateValue() == wxCHK_UNDETERMINED) return;
  const bool enabled = IsTriStateChecked(m_cbAutomaticAdaptiveSettings);
  bool changed = false;
  for (auto* route : m_WeatherRouting.CurrentRouteMaps(false)) {
    auto configuration = route->GetConfiguration();
    configuration.AutomaticAdaptiveSettings = enabled;
    route->SetConfiguration(configuration);
    changed = true;
  }
  if (changed) {
    m_WeatherRouting.RememberAdaptiveSettingsChoice(enabled);
    m_WeatherRouting.UpdateCurrentConfigurations();
    m_WeatherRouting.ScheduleAutoSave();
  }
  UpdateEngineControls();
}

void ConfigurationDialog::UpdateEngineControls() {
  const auto engine = weather_routing::EngineFamily(
      weather_routing::EngineFromSelection(m_cRoutingEngine->GetSelection()));
  const bool combined = weather_routing::IsCombinedEngine(engine) &&
                        engine != weather_routing::RoutingEngine::Combination;
  const int climatology = m_cClimatologyType->GetSelection();
  [[maybe_unused]] const bool warningChanged = m_tCumulativeClimatologyWarning->Show(
      climatology == RouteMapConfiguration::CUMULATIVE_MAP ||
      climatology == RouteMapConfiguration::CUMULATIVE_MINUS_CALMS);
#ifdef __OCPN__ANDROID__
  // The tablet keeps both mode and individual settings on one Engine page.
  // An individual selection has no Auto/All item; avoid an empty picker.
  m_cBasicRoutingMode->Show(combined);
#endif
  const bool atlas = engine == weather_routing::RoutingEngine::Atlas;
  const bool meridian = engine == weather_routing::RoutingEngine::Meridian;
  const bool corridor = engine == weather_routing::RoutingEngine::Corridor;
  const bool wayfinder = engine == weather_routing::RoutingEngine::Wayfinder;
  const bool fixedSearchPolicy = meridian || corridor || wayfinder;
  bool nativeSettings = true;
  for (auto* route : m_WeatherRouting.CurrentRouteMaps(false)) {
    const auto c = route->GetConfiguration();
    nativeSettings &= c.RouteGUID.IsEmpty() &&
        c.ClimatologyType != RouteMapConfiguration::CUMULATIVE_MAP &&
        c.ClimatologyType != RouteMapConfiguration::CUMULATIVE_MINUS_CALMS;
  }
  const bool automatic = m_cbAutomaticAdaptiveSettings &&
      m_cbAutomaticAdaptiveSettings->Get3StateValue() == wxCHK_CHECKED;
  m_pMainEngine->Show(engine == weather_routing::RoutingEngine::Main || combined ||
      engine == weather_routing::RoutingEngine::Quick2 || engine == weather_routing::RoutingEngine::Alternative ||
      engine == weather_routing::RoutingEngine::Atlas || fixedSearchPolicy);
  m_pQuickEngine->Show(engine == weather_routing::RoutingEngine::Original ||
                       engine == weather_routing::RoutingEngine::Quick ||
                       engine == weather_routing::RoutingEngine::Main);
  const bool standard = engine == weather_routing::RoutingEngine::Quick;
  // Professional/Auto already show the route's nominal timestep above.
  m_tFastTimeStep->Show(engine != weather_routing::RoutingEngine::Main);
  m_sQuickOffshoreStepMinutes->Show(engine != weather_routing::RoutingEngine::Main);
  m_tFastTimeStep->SetLabel(standard ? _("Offshore time step (minutes)")
                                   : _("Nominal time step (minutes)"));
  m_sQuickOffshoreStepMinutes->SetRange(standard ? 10 : 1, standard ? 360 : 60060);
  m_sQuickOffshoreStepMinutes->SetToolTip(standard
      ? _("Standard's nominal offshore step. Routes under 120 NM are capped at one hour; departure and destination search use smaller steps.")
      : _("Quick uses the configured nominal time step and reduces it near departure and destination. Larger steps must be selected explicitly."));
  m_bResetAdvanced->Enable(engine != weather_routing::RoutingEngine::Unsupported);
  m_cEnginePreset->Enable(engine != weather_routing::RoutingEngine::Unsupported && !atlas && !fixedSearchPolicy);
  if (atlas || fixedSearchPolicy) m_bResetAdvanced->Enable(false);
  bool running = false;
  for (auto* route : m_WeatherRouting.CurrentRouteMaps(false)) running |= route->Running();
  m_cRoutingEngine->Enable(!running);
  m_cBasicRoutingMode->Enable(!running);
  for (unsigned i = 0; i < m_cbAutoEngines.size(); ++i) {
    m_cbAutoEngines[i]->Enable(!running);
    m_cbAllEngines[i]->Enable(!running);
  }
  const bool departureMode = m_rbRouteByDepartureTime->GetValue();
  m_cbExploreComfortAlternatives->Enable(!running && departureMode && !meridian);
  m_sComfortAdditionalPercent->Enable(!running && departureMode && !meridian &&
                                      IsTriStateChecked(m_cbExploreComfortAlternatives));
  m_sComfortMaximumSeconds->Enable(!running && departureMode && !meridian &&
                                   IsTriStateChecked(m_cbExploreComfortAlternatives));
  const bool chartAuthoritative = m_WeatherRouting.HasEnhancedChartSafety() &&
      m_cbUseExperimentalChartSafety->GetValue() && m_cbEnforceExperimentalChartSafety->GetValue();
  int shoreline = wxNOT_FOUND;
  weather_routing::PassageShoreline source;
  bool mixed = false;
  bool first = true;
  for (auto* route : m_WeatherRouting.CurrentRouteMaps(false)) {
    const auto config = route->GetConfiguration();
    const int value = chartAuthoritative ? config.ChartShorelineResolution : config.SelectedShorelineResolution();
    if (first) {
      shoreline = value;
      source = config.passageShoreline;
    } else {
      if (shoreline != value) shoreline = wxNOT_FOUND;
      if (!(source == config.passageShoreline)) mixed = true;
    }
    first = false;
  }
  m_tShorelineSource->SetLabel(chartAuthoritative ? _("Saved source (charts enforced)")
                                                   : _("Land check source"));
  m_cShorelineSource->Clear();
  m_cShorelineSource->Append(_("GSHHG"));
  m_cShorelineSource->Append(_("Require OpenCPN charts"));
  m_currentOsmKey = weather_routing::ShorelineManager::LatestOsmKey();
  int selectedSource = wxNOT_FOUND;
#ifdef WR_OSM_SHORELINE
  m_cShorelineSource->Append(m_currentOsmKey.empty() ? _("OpenStreetMap (download...)") :
      wxString::Format(_("OpenStreetMap / %s"), wxString::FromUTF8(m_currentOsmKey.substr(0, 8).c_str())));
#endif
  if (!mixed && !first) {
    if (source.source == "gshhg") selectedSource = 0;
    else if (source.source == "charts") selectedSource = 1;
    else if (source.ValidOsm() && source.generation == m_currentOsmKey) selectedSource = 2;
    else if (source.ValidOsm())
      selectedSource = m_cShorelineSource->Append(wxString::Format(_("Saved OSM / %s"),
          wxString::FromUTF8(source.generation.substr(0, 8).c_str())));
    else selectedSource = m_cShorelineSource->Append(_("Invalid source"));
  }
  m_cShorelineSource->SetSelection(selectedSource);
  m_cShorelineSource->Enable(!running);
  wxString help = _("Enforced charts take priority for every passage. Require OpenCPN charts "
                    "also prevents this passage running without enforcement.");
  if (!mixed && source.ValidOsm())
    help += "\n" + weather_routing::PassageShorelineSummary(shoreline, true, false, source);
  m_cShorelineSource->SetToolTip(help);
  m_tShorelineResolution->SetLabel(chartAuthoritative ? _("GSHHG scout") : _("GSHHG resolution"));
  m_cShorelineResolution->Clear();
  m_shorelineChoiceResolutions.clear();
  int selectedIndex = wxNOT_FOUND;
  for (int q = 0; q < 5; ++q) {
    const bool available = weather_routing::ShorelineManager::Available(q);
    // Keep missing optional levels visible so installation is discoverable.
#ifdef __OCPN__ANDROID__
    wxString label = wxString::Format("%d / %s", q,
        wxGetTranslation(weather_routing::kShorelineSpecs[q].quality));
#else
    wxString label = wxString::Format("%d - %s", q,
        wxGetTranslation(weather_routing::kShorelineSpecs[q].quality));
#endif
    label += available ? _(" (available)") : _(" (not installed)");
    if (q == shoreline) selectedIndex = static_cast<int>(m_shorelineChoiceResolutions.size());
    m_shorelineChoiceResolutions.push_back(q);
    m_cShorelineResolution->Append(label);
  }
  m_cShorelineResolution->SetSelection(selectedIndex);
  m_cShorelineResolution->Enable(!running &&
      (chartAuthoritative || (!mixed && source.source == "gshhg")));
  m_cShorelineResolution->SetToolTip(chartAuthoritative
      ? _("Chart geometry and depth checks are authoritative. This separately saved shoreline choice controls preliminary scouting. It starts at Crude; increase it for finer coastal detail.")
      : _("One GSHHG shoreline resolution applies to every routing method, including Auto and All. Install High or Full in Shoreline data, then select it for this passage. Lower resolutions omit small islands. The OpenCPN background map uses separate OSM data."));
  m_pMainEngine->Enable(!running);
  const bool managedStep = automatic && nativeSettings && (combined ||
      engine == weather_routing::RoutingEngine::Original ||
      engine == weather_routing::RoutingEngine::Quick2);
  m_cbAutomaticAdaptiveSettings->Enable(!running && nativeSettings && !fixedSearchPolicy);
  m_cbLimitPassageDuration->Enable(!running);
  m_cbAllowSpatialWindFallback->Enable(!running);
  m_sPassageDurationDays->Enable(!running &&
      m_cbLimitPassageDuration->Get3StateValue() == wxCHK_CHECKED);
  m_sTimeStepHours->Enable(!running && !atlas && !managedStep);
  m_sTimeStepMinutes->Enable(!running && !atlas && !managedStep);
  m_sMaxSearchAngle->Enable(!running && !atlas && !fixedSearchPolicy);
  const bool autoMode = engine == weather_routing::RoutingEngine::Auto;
  m_cRoutingEffortPercent->Enable(!running && !autoMode &&
                                 engine != weather_routing::RoutingEngine::Quick2 && !atlas && !fixedSearchPolicy);
  m_sByDegrees->Enable(!running && engine != weather_routing::RoutingEngine::Quick2 && !atlas && !fixedSearchPolicy &&
      !managedStep);
  m_cbUseReverseReachabilityRecovery->Enable(!running && engine != weather_routing::RoutingEngine::Quick2 && !atlas && !fixedSearchPolicy);
  if (autoMode)
    m_cRoutingEffortPercent->SetSelection(RoutingEffortSelection(400));
  m_pQuickEngine->Enable(!running);
  m_sQuickOffshoreStepMinutes->Enable(!running &&
      !managedStep);
  m_sQuickHeadingStepDegrees->Enable(!running &&
      !managedStep);
  if (running) m_bResetAdvanced->Enable(false);
  m_tRoutingEngineDescription->SetLabel(engine == weather_routing::RoutingEngine::Auto
      ? _("Auto: finds a validated route using the engines selected in Advanced. Enable alternatives to compare passage time and comfort.")
      : engine == weather_routing::RoutingEngine::All
      ? _("All (slow): compares every engine selected in Advanced and keeps the earliest validated arrival. Enable alternatives to compare passage time and comfort.")
      : engine == weather_routing::RoutingEngine::Combination
      ? _("Combination: finds a validated route, then uses a bounded search to improve it.")
      : meridian
      ? _("Meridian: standalone time-dependent best-first search with a full-circle heading fan, finer coastal steps and reserved refinement. Runs after Corridor in Auto and All. Uses the same weather and safety checks.")
      : corridor
      ? _("Corridor: tries different coastal approaches and can refine an offshore route using the forecast.")
      : wayfinder
      ? _("Wayfinder: searches time layers using connected water and forecast guidance, then validates the complete track.")
      : engine == weather_routing::RoutingEngine::Quick2
      ? _("Advanced selection: Quick2 CPU frontier. Bounded search may miss routes or return detours. Auto stops when it supplies the first validated route.")
      : engine == weather_routing::RoutingEngine::Alternative
      ? _("Advanced selection: Alternative search. Uses the shared route, vessel, weather and safety settings.")
      : engine == weather_routing::RoutingEngine::Atlas
      ? _("Atlas: adaptive spatial search with explicit arrival and waiting choices. Uses the shared vessel, weather and safety checks. Global optimality and completeness are not established.")
      : engine == weather_routing::RoutingEngine::Main
      ? _("Advanced selection: Professional keeps a validated Quick candidate, then searches for a faster route with broader recovery. The Quick controls below tune its integrated candidate.")
      : engine == weather_routing::RoutingEngine::Quick ? _("Advanced selection: Standard bounded adaptive search with recovery.")
      : engine == weather_routing::RoutingEngine::Original ? _("Advanced selection: Quick fast contour search with independently validated arrival; may miss a feasible route.")
      : _("Mixed or unsupported engines. Select Auto, Quick, Standard, Professional or All (slow)."));
  if (combined) {
    int count = -1;
    for (auto* route : m_WeatherRouting.CurrentRouteMaps(false)) {
      unsigned mask = route->GetConfiguration().EngineSettings.SelectedEngines();
      int value = 0;
      for (auto method : weather_routing::kSequenceEngines)
        value += (mask & weather_routing::EngineBit(method)) != 0;
      if (count == -1) count = value;
      else if (count != value) { count = -2; break; }
    }
    if (count >= 0) m_tRoutingEngineDescription->SetLabel(m_tRoutingEngineDescription->GetLabel() +
        wxString::Format(_(" Selected engines: %d."), count) +
        (count == 0 ? _(" Select at least one engine in Advanced before computing.") : wxString()));
  }
  // These legacy controls do not tune either native engine. Preserve their
  // saved values for compatibility without suggesting that they affect search.
  bool allNative = true;
  for (auto* route : m_WeatherRouting.CurrentRouteMaps(false))
    allNative = allNative && ModernNativeRouteEnabled(route->GetConfiguration());
  m_cbInvertedRegions->Enable(!allNative);
  m_cbOptimizeTacking->Enable(!running);
  m_cbOptimizeTacking->SetToolTip(
      _("Quick tests the polar's best upwind and downwind angles and validates each tack or gybe as a sailing leg."));
  m_cIntegrator->Enable(!allNative);
  // Departure concurrency is a scheduler setting shared by all three engines.
  m_sDepartureTimeOptimizationConcurrentRoutes->Enable(!running);
  m_pAdvanced->Layout();
  m_pAdvanced->FitInside();
  m_pBasic->SendSizeEvent();
  m_pBasic->Layout();
#ifdef __OCPN__ANDROID__
  // Engine panels are reparented to the Android Engine page. Refit that
  // page after switching modes so newly shown Professional controls and
  // the longer Auto/All descriptions contribute to its scrolling geometry.
  auto* page = static_cast<wxScrolledWindow*>(m_notebook7->GetPage(5));
  WR_WrapAndroidText(m_tRoutingEngineDescription,
      m_tRoutingEngineDescription->GetLabel(),
      wxMax(200, wxMax(page->GetClientSize().x, GetClientSize().x) - 100));
  FitTabletConfigurationPage(page);
  if (warningChanged)
    FitTabletConfigurationPage(static_cast<wxScrolledWindow*>(m_notebook7->GetPage(3)));
#endif
}

void ConfigurationDialog::RefreshEnginePresetStatus() {
  wxString status;
  const auto engine = weather_routing::EngineFamily(
      weather_routing::EngineFromSelection(m_cRoutingEngine->GetSelection()));
  const bool combined = weather_routing::IsCombinedEngine(engine) &&
                        engine != weather_routing::RoutingEngine::Combination;
  for (auto* route : m_WeatherRouting.CurrentRouteMaps(false)) {
    const auto config = route->GetConfiguration();
    const auto& preset = (engine == weather_routing::RoutingEngine::Original || engine == weather_routing::RoutingEngine::Quick) ? config.EngineSettings.FastSettings().preset
                                    : config.EngineSettings.mainPreset;
    wxString label = preset.id == "balanced"
        ? wxString::Format(_("Balanced (revision %d)"), preset.revision)
        : _("Custom");
    if (combined && (config.EngineSettings.original.preset != preset ||
                     config.EngineSettings.quick.preset != preset)) label = _("Custom");
    if (status.empty()) status = label;
    else if (status != label) { status = _("Mixed"); break; }
  }
  if (engine == weather_routing::RoutingEngine::Unsupported) status = _("Mixed or unsupported");
  if (engine == weather_routing::RoutingEngine::Atlas) status = _("Atlas defaults");
  if (engine == weather_routing::RoutingEngine::Corridor) status = _("Corridor defaults");
#ifdef __OCPN__ANDROID__
  WR_WrapAndroidText(m_tEnginePresetStatus, _("Current settings: ") + status,
      wxMax(300, m_pAdvanced->GetClientSize().x - 100));
  m_tEnginePresetStatus->GetContainingSizer()->GetItem(m_tEnginePresetStatus)->SetFlag(wxEXPAND | wxALL);
  m_pAdvanced->Layout();
#else
  m_tEnginePresetStatus->SetLabel(_("Current settings: ") + status);
#endif
}

void ConfigurationDialog::RefreshRoutingDefaultsButton() {
  if (!m_RestoreRoutingDefaults) return;
  m_RestoreRoutingDefaults->Enable(m_WeatherRouting.CanRestoreRoutingDefaults(
      m_WeatherRouting.CurrentRouteMaps(false)));
}

bool ConfigurationDialog::CanEditSelection() {
  return m_WeatherRouting.CanEditRouteConfigurations(
      m_WeatherRouting.CurrentRouteMaps(false));
}

void ConfigurationDialog::RefreshEditAvailability() {
  const bool editable = CanEditSelection();
  bool changed = false;
  // Keep the notebook itself enabled so the settings can still be inspected.
  for (size_t page = 0; page < m_notebook7->GetPageCount(); ++page)
    changed |= m_notebook7->GetPage(page)->Enable(editable);
  if (editable && changed) UpdateEngineControls();
  RefreshRoutingDefaultsButton();
}

void ConfigurationDialog::OnRestoreRoutingDefaults(wxCommandEvent&) {
  using weather_routing::RoutingDefaultsScope;
  const auto routes = m_WeatherRouting.CurrentRouteMaps(false);
  if (!m_WeatherRouting.CanRestoreRoutingDefaults(routes)) return;

  wxDialog dialog(this, wxID_ANY, _("Restore routing defaults"), wxDefaultPosition,
                  wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
  auto* layout = new wxBoxSizer(wxVERTICAL);
  auto* scope = new wxChoice(&dialog, wxID_ANY);
  scope->Append(_("Basic routing settings"));
  scope->Append(_("Advanced routing settings"));
  scope->Append(_("Basic and Advanced routing settings"));
#ifdef __OCPN__ANDROID__
  scope->SetSelection(m_notebook7->GetSelection() == 5 ? 1 : 0);
  const int width = std::max(260, std::min(650, GetClientSize().x - 40));
#else
  scope->SetSelection(m_notebook7->GetSelection() == 1 ? 1 : 0);
  const int width = FromDIP(520);
#endif
  layout->Add(scope, 0, wxEXPAND | wxALL, 10);
  auto* preview = new wxTextCtrl(&dialog, wxID_ANY, wxEmptyString, wxDefaultPosition,
      wxSize(width, WR_FromDIP(&dialog, 223)), wxTE_MULTILINE | wxTE_READONLY | wxTE_WORDWRAP);
  layout->Add(preview, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 10);
  auto* kept = new wxStaticText(&dialog, wxID_ANY,
      _("Keeps the boat, polars, sailing and motoring settings, endpoints, dates, "
        "weather sources, and passage safety settings."));
  kept->Wrap(width);
  layout->Add(kept, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 10);
  auto* remember = new wxCheckBox(&dialog, wxID_ANY, _("Use these defaults for new routes too"));
  remember->Enable(GetOCPNConfigObject() != nullptr);
  layout->Add(remember, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
  auto* actions = new wxStdDialogButtonSizer();
  auto* apply = new wxButton(&dialog, wxID_OK, _("Restore defaults"));
  auto* cancel = new wxButton(&dialog, wxID_CANCEL);
  actions->AddButton(apply);
  actions->AddButton(cancel);
  actions->Realize();
  layout->Add(actions, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 10);

  const auto selectedScope = [scope] {
    return static_cast<RoutingDefaultsScope>(scope->GetSelection());
  };
  const auto refresh = [&] {
    const auto selected = selectedScope();
    wxString text;
    if (selected != RoutingDefaultsScope::Advanced)
      text += wxString::Format(_("Basic: Auto, Max Diverted Course %d degrees, "
          "extra fastest / comfort alternatives off, Optimize Tacking off.\n\n"),
          weather_routing::kDefaultMaxDivertedCourse);
    if (selected != RoutingDefaultsScope::Basic)
      text += _("Advanced: Automatic adaptive settings on. All current engines enabled for Auto and All. "
          "Balanced search (1-hour nominal step, Standard 3-hour offshore step, 10-degree headings, "
          "120-degree Max Search Angle, 100% configured effort, reverse reachability recovery off). "
          "Passage duration limit off (30 days if enabled). "
          "Climatology wind in GRIB coverage gaps off.\n\n");
    unsigned changed = 0;
    text += _("Routes to update:\n");
    if (m_WeatherRouting.CanRestoreRoutingDefaults(routes)) {
      for (auto* route : routes) {
        auto config = route->GetConfiguration();
        if (!weather_routing::RestoreRoutingDefaults(config, selected)) continue;
        ++changed;
        text += wxString::Format(_("%s to %s"), config.Start, config.End);
        const bool arrival = config.TimeMode == RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME;
        const auto time = arrival ? config.PlannedArrivalTime : config.StartTime;
        if (time.IsValid())
          text += wxString::Format(arrival ? _(" (arrive %s UTC)") : _(" (depart %s UTC)"),
              time.Format("%Y-%m-%d %H:%M", wxDateTime::UTC));
        text += "\n";
      }
    }
    if (changed == 0) text += _("No selected route needs these defaults.");
    preview->ChangeValue(text);
    preview->SetInsertionPoint(0);
    apply->Enable(changed != 0 || remember->IsChecked());
  };
  scope->Bind(wxEVT_CHOICE, [&](wxCommandEvent&) { refresh(); });
  remember->Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) { refresh(); });
  refresh();
#ifdef __OCPN__ANDROID__
  WR_StyleAndroidControls(&dialog);
#endif
  dialog.SetSizerAndFit(layout);
  dialog.CentreOnParent();
  cancel->SetFocus();
  if (dialog.ShowModal() != wxID_OK) return;
  if (!m_WeatherRouting.RestoreSelectedRoutingDefaults(routes, selectedScope(), remember->IsChecked()))
    WR_MessageBox(_("The route selection or calculation state changed. Review the selected routes and try again."),
                  _("Restore routing defaults"), wxOK | wxICON_INFORMATION, this);
}

void ConfigurationDialog::OnResetAdvanced(wxCommandEvent&) {
  const auto engine = weather_routing::EngineFamily(
      weather_routing::EngineFromSelection(m_cRoutingEngine->GetSelection()));
  const bool combined = weather_routing::IsCombinedEngine(engine) &&
                        engine != weather_routing::RoutingEngine::Combination;
  if (m_bBlockUpdate || engine == weather_routing::RoutingEngine::Unsupported ||
      engine == weather_routing::RoutingEngine::Atlas ||
      engine == weather_routing::RoutingEngine::Corridor ||
      engine == weather_routing::RoutingEngine::Wayfinder ||
      m_cEnginePreset->GetSelection() != 0)
    return;
  const auto routes = m_WeatherRouting.CurrentRouteMaps(false);
  if (routes.empty() || !m_WeatherRouting.CanEditRouteConfigurations(routes))
    return;
  // The configuration editor applies changes immediately. Previewing the
  // explicit reset gives it an Apply/Cancel boundary without changing that
  // established workflow or modifying routes before the user accepts.
  const wxString values = combined
      ? _("Auto / All - Balanced\nReset the shared Quick / Professional nominal time step to 1 hour. Standard keeps its 3-hour adaptive offshore step. Reset headings to 10 degrees and Professional effort to 100%. Auto always allows Professional up to 400% effort.")
      : engine == weather_routing::RoutingEngine::Quick2
      ? _("Quick2 - Balanced\nTime step: 1 hour\nFixed bounded frontier and heading policy\nMaximum search angle: 120 degrees")
      : engine == weather_routing::RoutingEngine::Alternative
      ? _("Alternative - Balanced\nTime step: 1 hour\nHeading separation: 10 degrees\nMaximum search angle: 120 degrees")
      : engine == weather_routing::RoutingEngine::Main
      ? _("Professional - Balanced\nTime step: 1 hour\nHeading separation: 10 degrees\nRouting effort: 100%\nMaximum search angle: 120 degrees\nOptional reverse reachability recovery: off")
      : engine == weather_routing::RoutingEngine::Original
      ? _("Quick - Balanced\nNominal time step: 1 hour (reduced near departure and destination)\nHeading separation: 10 degrees\nMaximum search angle: 120 degrees")
      : _("Standard - Balanced\nOffshore time step: 3 hours (adaptive)\nHeading separation: 10 degrees (adaptive)\nMaximum search angle: 120 degrees");
  WR_MessageDialog preview(this, values +
      _("\n\nApplies to all selected routes. Memory and GRIB cache budgets, vessel, weather and safety settings are preserved."),
      _("Reset engine to preset"), wxOK | wxCANCEL);
  preview.SetOKLabel(_("Apply preset"));
  if (preview.ShowModal() != wxID_OK) return;
  if (routes != m_WeatherRouting.CurrentRouteMaps(false) ||
      !m_WeatherRouting.CanEditRouteConfigurations(routes))
    return;
  std::list<RouteMapConfiguration> configurations;
  for (auto* route : routes) {
    auto config = route->GetConfiguration();
    if (combined) {
      weather_routing::ResetMainToBalanced(config);
      config.EngineSettings.ResetOriginalToBalanced();
      config.EngineSettings.ResetQuickToBalanced();
    }
    else if (engine == weather_routing::RoutingEngine::Main ||
             engine == weather_routing::RoutingEngine::Quick2 ||
             engine == weather_routing::RoutingEngine::Alternative) weather_routing::ResetMainToBalanced(config);
    else if (engine == weather_routing::RoutingEngine::Original) weather_routing::ResetOriginalToBalanced(config);
    else config.EngineSettings.ResetQuickToBalanced();
    route->SetConfiguration(config);
    m_WeatherRouting.SaveLastUsedConfigurationDefaults(config);
    configurations.push_back(config);
  }
  SetConfigurations(configurations);
  m_WeatherRouting.UpdateCurrentConfigurations();
  m_WeatherRouting.ScheduleAutoSave();
}

void ConfigurationDialog::UpdateChartSafetyRamLabel() {
  const int effective = m_WeatherRouting.EffectiveChartSafetyRamCacheMiB();
  m_tChartSafetyRamEffective->SetLabel(
      m_sChartSafetyRamCacheMiB->GetValue() == 0
          ? wxString::Format(_("MiB; Auto = %d"), effective)
          : wxString::Format(_("MiB; active = %d"), effective));
}

void ConfigurationDialog::SetStartDateTime(wxDateTime datetime) {
  if (datetime.IsValid()) {
    const wxDateTime wall =
        m_WeatherRouting.m_SettingsDialog.ToDisplayWallClock(datetime);
#ifdef __OCPN__ANDROID__
    wxDateTime pickerValue = TabletWallPicker(wall);
#else
    wxDateTime pickerValue(
        wall.GetDay(wxDateTime::UTC), wall.GetMonth(wxDateTime::UTC),
        wall.GetYear(wxDateTime::UTC), wall.GetHour(wxDateTime::UTC),
        wall.GetMinute(wxDateTime::UTC), wall.GetSecond(wxDateTime::UTC));
#endif
    m_dpStartDate->SetValue(pickerValue);
    m_tpTime->SetValue(pickerValue);
#ifdef __OCPN__ANDROID__
    SetTabletPickerText(m_dpStartDate, pickerValue, true);
    SetTabletPickerText(m_tpTime, pickerValue, false);
#endif
    m_edited_controls.push_back(m_tpTime);
    m_edited_controls.push_back(m_dpStartDate);
  } else {
    WR_MessageDialog mdlg(this, _("Invalid Date Time."),
                         wxString(_("Weather Routing"), wxOK | wxICON_WARNING));
    mdlg.ShowModal();
  }
}

#define GET_CHECKBOX(FIELD)                                  \
  do {                                                       \
    if (m_cb##FIELD->Get3StateValue() == wxCHK_UNCHECKED)    \
      configuration.FIELD = false;                           \
    else if (m_cb##FIELD->Get3StateValue() == wxCHK_CHECKED) \
      configuration.FIELD = true;                            \
  } while (0)

#define GET_SPIN(FIELD)                                              \
  if (NO_EDITED_CONTROLS ||                                          \
      std::find(m_edited_controls.begin(), m_edited_controls.end(),  \
                (wxObject*)m_s##FIELD) != m_edited_controls.end()) { \
    configuration.FIELD = m_s##FIELD->GetValue();                    \
    m_s##FIELD->SetForegroundColour(wxColour(0, 0, 0));              \
  }

#define GET_CHOICE(FIELD)                                                     \
  if (NO_EDITED_CONTROLS ||                                                   \
      std::find(m_edited_controls.begin(), m_edited_controls.end(),           \
                (wxObject*)m_c##FIELD) != m_edited_controls.end())            \
    if (m_c##FIELD->GetValue() != wxEmptyString)                              \
      configuration.FIELD = m_c##FIELD->GetValue();

void ConfigurationDialog::OnChartSafetyChanged(wxCommandEvent&) {
  if (m_bBlockUpdate || !CanEditSelection() ||
      !m_WeatherRouting.HasEnhancedChartSafety())
    return;
  m_WeatherRouting.ApplyChartSafetySettings(
      m_cbUseExperimentalChartSafety->GetValue(),
      m_cbEnforceExperimentalChartSafety->GetValue());
  UpdateEngineControls();
}

void ConfigurationDialog::Update() {
  if (m_bBlockUpdate) return;
  auto currentroutemaps = m_WeatherRouting.CurrentRouteMaps(false);
  if (!m_WeatherRouting.CanEditRouteConfigurations(currentroutemaps)) {
    m_edited_controls.clear();
    std::list<RouteMapConfiguration> saved;
    for (auto* route : currentroutemaps) saved.push_back(route->GetConfiguration());
    SetConfigurations(std::move(saved));
    return;
  }

  if (std::find(m_edited_controls.begin(), m_edited_controls.end(),
                (wxObject*)m_sChartSafetyRamCacheMiB) !=
      m_edited_controls.end()) {
    m_WeatherRouting.SetChartSafetyRamCacheMiB(
        m_sChartSafetyRamCacheMiB->GetValue());
    m_sChartSafetyRamCacheMiB->SetForegroundColour(wxColour(0, 0, 0));
    UpdateChartSafetyRamLabel();
  }

  m_cStart->Enable(!m_endpointLocked && !m_rbStartFromBoat->GetValue());
  m_cEnd->Enable(!m_endpointLocked);

  bool refresh = false;
  RouteMapConfiguration configuration;
  for (std::list<RouteMapOverlay*>::iterator it = currentroutemaps.begin();
       it != currentroutemaps.end(); it++) {
    configuration = (*it)->GetConfiguration();

#ifdef __OCPN__ANDROID__
    const auto endpointEdited = [&](wxObject* control) {
      return std::find(m_edited_controls.begin(), m_edited_controls.end(), control)
          != m_edited_controls.end();
    };
    const bool startTypeEdited = endpointEdited(m_rbStartFromBoat) ||
        endpointEdited(m_rbStartPositionSelection) || endpointEdited(m_rbStartWaypointSelection);
    const bool endTypeEdited = endpointEdited(m_rbEndPositionSelection) ||
        endpointEdited(m_rbEndWaypointSelection);
    const bool timeModeEdited = endpointEdited(m_rbRouteByDepartureTime) ||
        endpointEdited(m_rbRouteByArrivalTime);
#else
    const bool startTypeEdited = true, endTypeEdited = true, timeModeEdited = true;
#endif
    if (startTypeEdited) {
    if (m_rbStartFromBoat->GetValue()) {
      configuration.StartType = RouteMapConfiguration::START_FROM_BOAT;
      configuration.StartGUID = wxEmptyString;
    } else if (m_rbStartWaypointSelection->GetValue()) {
      configuration.StartType = RouteMapConfiguration::START_FROM_WAYPOINT;
      GET_CHOICE(Start);
      configuration.StartGUID = GetWaypointGuidForSelection(m_cStart);
    } else {
      configuration.StartType = RouteMapConfiguration::START_FROM_POSITION;
      GET_CHOICE(Start);
      configuration.StartGUID = wxEmptyString;
    }

    } else {
      GET_CHOICE(Start);
      if (configuration.StartType == RouteMapConfiguration::START_FROM_WAYPOINT &&
          m_cStart->GetValue() == configuration.Start)
        configuration.StartGUID = GetWaypointGuidForSelection(m_cStart);
    }

    if (endTypeEdited) {
    if (m_rbEndWaypointSelection->GetValue()) {
      configuration.EndType = RouteMapConfiguration::END_AT_WAYPOINT;
      GET_CHOICE(End);
      configuration.EndGUID = GetWaypointGuidForSelection(m_cEnd);
    } else {
      configuration.EndType = RouteMapConfiguration::END_AT_POSITION;
      GET_CHOICE(End);
      configuration.EndGUID = wxEmptyString;
    }

    } else {
      GET_CHOICE(End);
      if (configuration.EndType == RouteMapConfiguration::END_AT_WAYPOINT &&
          m_cEnd->GetValue() == configuration.End)
        configuration.EndGUID = GetWaypointGuidForSelection(m_cEnd);
    }

    // The Android picker adds coordinates for disambiguation. Keep only the
    // actual waypoint name in the model; its identity is the attached GUID.
    if (configuration.StartType == RouteMapConfiguration::START_FROM_WAYPOINT &&
        !configuration.StartGUID.IsEmpty())
      configuration.Start = WaypointNameForGuid(configuration.StartGUID);
    if (configuration.EndType == RouteMapConfiguration::END_AT_WAYPOINT &&
        !configuration.EndGUID.IsEmpty())
      configuration.End = WaypointNameForGuid(configuration.EndGUID);

    if (timeModeEdited) configuration.TimeMode =
        m_rbRouteByArrivalTime->GetValue() ? RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME
                       : RouteMapConfiguration::ROUTE_BY_DEPARTURE_TIME;
    const bool routeByArrival = configuration.TimeMode ==
        RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME;
    if (!routeByArrival) {
      GET_CHECKBOX(UseCurrentTime);
      GET_CHECKBOX(DepartureTimeOptimizationEnabled);
    }
    if (weather_routing::
            ShouldPromoteDepartureOptimizationCandidateForTimeMode(
                routeByArrival,
                configuration.DepartureTimeOptimizationEnabled,
                configuration.DepartureTimeOptimizationCandidate)) {
      wxLogMessage(
          "WR_DEPARTURE_PROMOTE source=configuration transition=%s "
          "old_group=\"%s\" old_offset_minutes=%d start=\"%s\" end=\"%s\".",
          routeByArrival ? wxString("arrival")
                         : wxString("departure-optimization"),
          configuration.DepartureTimeOptimizationGroupId,
          configuration.DepartureTimeOptimizationOffsetMinutes,
          configuration.Start, configuration.End);
      configuration.PromoteDepartureTimeOptimizationCandidate();
    }
    if (NO_EDITED_CONTROLS ||
        std::find(m_edited_controls.begin(), m_edited_controls.end(),
                  (wxObject*)m_sDepartureTimeOptimizationRangeHours) !=
            m_edited_controls.end()) {
      if (routeByArrival)
        configuration.ArrivalSearchHorizonMinutes =
            60 * m_sDepartureTimeOptimizationRangeHours->GetValue();
      else
        configuration.DepartureTimeOptimizationRangeMinutes =
            60 * m_sDepartureTimeOptimizationRangeHours->GetValue();
      m_sDepartureTimeOptimizationRangeHours->SetForegroundColour(
          wxColour(0, 0, 0));
    }
    if (NO_EDITED_CONTROLS ||
        std::find(m_edited_controls.begin(), m_edited_controls.end(),
                  (wxObject*)m_sDepartureTimeOptimizationStepHours) !=
            m_edited_controls.end() ||
        std::find(m_edited_controls.begin(), m_edited_controls.end(),
                  (wxObject*)m_sDepartureTimeOptimizationStepMinutes) !=
            m_edited_controls.end()) {
      configuration.DepartureTimeOptimizationStepMinutes =
          60 * m_sDepartureTimeOptimizationStepHours->GetValue() +
          m_sDepartureTimeOptimizationStepMinutes->GetValue();
      m_sDepartureTimeOptimizationStepHours->SetForegroundColour(
          wxColour(0, 0, 0));
      m_sDepartureTimeOptimizationStepMinutes->SetForegroundColour(
          wxColour(0, 0, 0));
    }

    if (NO_EDITED_CONTROLS ||
        std::find(m_edited_controls.begin(), m_edited_controls.end(),
                  (wxObject*)m_dpStartDate) != m_edited_controls.end() ||
        std::find(m_edited_controls.begin(), m_edited_controls.end(),
                  (wxObject*)m_tpTime) != m_edited_controls.end()) {
#ifdef __OCPN__ANDROID__
      const wxDateTime controlDate = TabletPickerValue(m_dpStartDate, true);
      const wxDateTime controlTime = TabletPickerValue(m_tpTime, false);
#else
      const wxDateTime controlDate = m_dpStartDate->GetDateCtrlValue();
      const wxDateTime controlTime = m_tpTime->GetTimeCtrlValue();
#endif
      if (!controlDate.IsValid() || !controlTime.IsValid()) {
        m_dpStartDate->SetForegroundColour(*wxRED);
        m_tpTime->SetForegroundColour(*wxRED);
      } else {
        const marine_time::WallClockConversion conversion =
            m_WeatherRouting.m_SettingsDialog.DisplayWallClockToUtc(
                controlDate.GetYear(),
                static_cast<int>(controlDate.GetMonth()) + 1,
                controlDate.GetDay(), controlTime.GetHour(),
                controlTime.GetMinute(), controlTime.GetSecond());
        if (!conversion.utc.IsValid()) {
        const wxString error =
            conversion.status == marine_time::WallClockStatus::Nonexistent
                ? _("This local time does not exist because the clocks move "
                    "forward. Select another time.")
                : _("This date and time is invalid for the selected time "
                    "zone.");
        m_dpStartDate->SetForegroundColour(*wxRED);
        m_tpTime->SetForegroundColour(*wxRED);
        m_tpTime->SetToolTip(error);
        } else {
          const wxDateTime time = conversion.utc;

          if (routeByArrival)
            configuration.PlannedArrivalTime = time;
          else
            configuration.StartTime = time;
          if (std::find(m_edited_controls.begin(), m_edited_controls.end(),
                        (wxObject*)m_dpStartDate) != m_edited_controls.end())
            m_dpStartDate->SetForegroundColour(wxColour(0, 0, 0));
          if (std::find(m_edited_controls.begin(), m_edited_controls.end(),
                        (wxObject*)m_tpTime) != m_edited_controls.end())
            m_tpTime->SetForegroundColour(wxColour(0, 0, 0));
          if (conversion.status == marine_time::WallClockStatus::Ambiguous) {
            m_tpTime->SetToolTip(
                _("This time occurs twice when the clocks move back. The earlier "
                  "occurrence is used."));
          } else {
            m_tpTime->SetToolTip(
                _("Select the starting time for weather routing"));
          }
        }
      }
    }

    if (!m_tBoat->GetValue().empty()) {
      configuration.boatFileName = m_tBoat->GetValue();
      m_tBoat->SetForegroundColour(wxColour(0, 0, 0));
    }

    if (NO_EDITED_CONTROLS ||
        std::find(m_edited_controls.begin(), m_edited_controls.end(),
                  (wxObject*)m_sTimeStepHours) != m_edited_controls.end() ||
        std::find(m_edited_controls.begin(), m_edited_controls.end(),
                  (wxObject*)m_sTimeStepMinutes) != m_edited_controls.end()) {
      configuration.DeltaTime = 60 * (60 * m_sTimeStepHours->GetValue() +
                                      m_sTimeStepMinutes->GetValue());
      m_sTimeStepHours->SetForegroundColour(wxColour(0, 0, 0));
      m_sTimeStepMinutes->SetForegroundColour(wxColour(0, 0, 0));
    }

    if (m_cIntegrator->GetValue() == _T("Newton"))
      configuration.Integrator = RouteMapConfiguration::NEWTON;
    else if (m_cIntegrator->GetValue() == _T("Runge Kutta"))
      configuration.Integrator = RouteMapConfiguration::RUNGE_KUTTA;

    GET_SPIN(MaxDivertedCourse);
    GET_SPIN(MaxCourseAngle);
    GET_SPIN(MaxSearchAngle);
    GET_SPIN(MaxTrueWindKnots);
    GET_SPIN(MaxApparentWindKnots);

    GET_SPIN(MaxSwellMeters);
    GET_SPIN(MaxLatitude);
    GET_SPIN(TackingTime);
    GET_SPIN(JibingTime);
    GET_SPIN(SailPlanChangeTime);
    GET_SPIN(WindVSCurrent);

    if (m_sWindStrength->IsEnabled())
      configuration.WindStrength = m_sWindStrength->GetValue() / 100.0;

    if (m_sUpwindEfficiency->IsEnabled())
      configuration.UpwindEfficiency = m_sUpwindEfficiency->GetValue() / 100.0;
    if (m_sDownwindEfficiency->IsEnabled())
      configuration.DownwindEfficiency =
          m_sDownwindEfficiency->GetValue() / 100.0;
    if (m_sNightCumulativeEfficiency->IsEnabled())
      configuration.NightCumulativeEfficiency =
          m_sNightCumulativeEfficiency->GetValue() / 100.0;

    GET_CHECKBOX(AvoidCycloneTracks);
    GET_SPIN(CycloneMonths);
    GET_SPIN(CycloneDays);
    GET_SPIN(SafetyMarginLand);
    GET_SPIN(MinimumDepthMeters);

    GET_CHECKBOX(DetectLand);
    GET_CHECKBOX(DetectBoundary);
    GET_CHECKBOX(Currents);
    GET_CHECKBOX(OptimizeTacking);
    const auto edited = [&](wxObject* control) {
      return std::find(m_edited_controls.begin(), m_edited_controls.end(), control)
          != m_edited_controls.end();
    };
    if (edited(m_cRoutingEngine) && m_cRoutingEngine->GetSelection() != wxNOT_FOUND) {
      configuration.EngineSettings.engine = weather_routing::EngineFromSelection(m_cRoutingEngine->GetSelection());
      configuration.EngineSettings.unsupportedId.clear();
    }
    if (edited(m_sQuickMemoryBudgetMiB))
      configuration.EngineSettings.FastSettings().memoryBudgetMiB = m_sQuickMemoryBudgetMiB->GetValue();
    if (edited(m_sMainGribTimelineCacheMiB))
      configuration.MainGribTimelineCacheMiB =
          weather_routing::NormalizeGribTimelineCacheMiB(
              m_sMainGribTimelineCacheMiB->GetValue(), false);
    if (edited(m_sQuickGribTimelineCacheMiB))
      configuration.FastGribTimelineCacheMiB() =
          weather_routing::NormalizeGribTimelineCacheMiB(
              m_sQuickGribTimelineCacheMiB->GetValue(), true);
    if (edited(m_sQuickOffshoreStepMinutes)) {
      if (configuration.IsQuick())
        configuration.EngineSettings.quick.offshoreStepMinutes = m_sQuickOffshoreStepMinutes->GetValue();
      else {
        configuration.DeltaTime = 60 * m_sQuickOffshoreStepMinutes->GetValue();
        configuration.EngineSettings.mainPreset = {};
      }
    }
    if (edited(m_sTimeStepHours) || edited(m_sTimeStepMinutes))
      configuration.EngineSettings.original.preset = {};
    if (edited(m_sQuickHeadingStepDegrees))
      configuration.EngineSettings.FastSettings().headingStepDegrees = m_sQuickHeadingStepDegrees->GetValue();
    if (edited(m_sQuickMaximumSearchAngle))
      configuration.EngineSettings.FastSettings().maximumSearchAngle = m_sQuickMaximumSearchAngle->GetValue();
    if (edited(m_sQuickOffshoreStepMinutes) || edited(m_sQuickHeadingStepDegrees) ||
        edited(m_sQuickMaximumSearchAngle))
      configuration.EngineSettings.FastSettings().preset = {};
    if (edited(m_sTimeStepHours) || edited(m_sTimeStepMinutes) ||
        edited(m_sByDegrees) || edited(m_cRoutingEffortPercent) ||
        edited(m_sMaxSearchAngle) || edited(m_cbUseReverseReachabilityRecovery))
      configuration.EngineSettings.mainPreset = {};

    GET_CHECKBOX(InvertedRegions);
    GET_CHECKBOX(UseReverseReachabilityRecovery);
    GET_CHECKBOX(Anchoring);
    GET_CHECKBOX(RequireWaveCoverage);
    if (configuration.EngineSettings.engine != weather_routing::RoutingEngine::Auto &&
        (NO_EDITED_CONTROLS ||
         std::find(m_edited_controls.begin(), m_edited_controls.end(),
                   static_cast<wxObject*>(m_cRoutingEffortPercent)) !=
             m_edited_controls.end())) {
      configuration.RoutingEffortPercent = RoutingEffortPercentForSelection(
          m_cRoutingEffortPercent->GetSelection());
      m_cRoutingEffortPercent->SetForegroundColour(wxColour(0, 0, 0));
    }
    GET_SPIN(DepartureTimeOptimizationConcurrentRoutes);
    if (routeByArrival) {
      GET_SPIN(ArrivalSafetyMarginMinutes);
    }

    GET_CHECKBOX(UseGrib);
    if (m_cClimatologyType->GetSelection() != -1)
      configuration.ClimatologyType =
          (RouteMapConfiguration::ClimatologyDataType)
              m_cClimatologyType->GetSelection();
    GET_CHECKBOX(AllowDataDeficient);
    if (m_sWindStrength->IsEnabled())
      configuration.WindStrength = m_sWindStrength->GetValue() / 100.0;

    GET_SPIN(FromDegree);
    GET_SPIN(ToDegree);
    GET_CHECKBOX(UseOptimalAngles);
    GET_SPIN(ByDegrees);

    GET_CHECKBOX(UseMotor);
    if (NO_EDITED_CONTROLS ||
        std::find(m_edited_controls.begin(), m_edited_controls.end(),
                  (wxObject*)m_sMotorSpeedThreshold) !=
            m_edited_controls.end()) {
      configuration.MotorSpeedThreshold =
          m_sMotorSpeedThreshold->GetValue();
    }
    if (NO_EDITED_CONTROLS ||
        std::find(m_edited_controls.begin(), m_edited_controls.end(),
                  (wxObject*)m_sMotorSpeed) != m_edited_controls.end()) {
      configuration.MotorSpeed = m_sMotorSpeed->GetValue();
    }

    m_WeatherRouting.PreserveMultiLegLegFieldsForDialog(*it, configuration);
    (*it)->SetConfiguration(configuration);
    m_WeatherRouting.SaveLastUsedConfigurationDefaults(configuration);

    /* if the start position changed, we must reset the route */
    RouteMapConfiguration newc = (*it)->GetConfiguration();
    if (newc.StartLat != configuration.StartLat ||
        newc.StartLon != configuration.StartLon) {
      (*it)->Reset();
      refresh = true;
    } else if (newc.EndLat != configuration.EndLat ||
               newc.EndLon != configuration.EndLon)
      refresh = true;  // update drawing
  }

  double by = m_sByDegrees->GetValue();
  if (m_cRoutingEngine->GetSelection() == weather_routing::EngineSelection(weather_routing::RoutingEngine::Main) &&
      m_sToDegree->GetValue() - m_sFromDegree->GetValue() < 2 * by) {
    WR_MessageDialog mdlg(
        this, _("Warning: less than 4 different degree steps specified\n"),
        wxString(_("Weather Routing"), wxOK | wxICON_WARNING));
    mdlg.ShowModal();
  }

  m_WeatherRouting.UpdateCurrentConfigurations();

  wxFileConfig* pConf = GetOCPNConfigObject();
  pConf->SetPath(_T( "/PlugIns/WeatherRouting" ));
  // Disabled stock-host controls show the effective state (off), but must not
  // erase preferences saved for a compatible enhanced host using the same
  // profile.
  if (m_WeatherRouting.HasEnhancedChartSafety()) {
    pConf->Write(_T("UseExperimentalChartSafety"),
                 m_cbUseExperimentalChartSafety->GetValue());
    pConf->Write(_T("EnforceExperimentalChartSafety"),
                 m_cbEnforceExperimentalChartSafety->GetValue());
  }

  if (refresh) m_WeatherRouting.GetParent()->Refresh();

  m_edited_controls.clear();
  UpdateEngineControls();
  RefreshEnginePresetStatus();

  // Schedule auto-save to persist any configuration changes
  m_WeatherRouting.ScheduleAutoSave();
}

// Invoked only by an explicit disposable headless scenario in the host.
bool ConfigurationDialog::RunEngineHostContract() {
  auto routes = m_WeatherRouting.CurrentRouteMaps(false);
  if (routes.size() != 1 || routes.front()->Running()) return false;
  const auto saved = routes.front()->GetConfiguration();
  SetConfigurations({saved});
  const auto choose = [&](wxChoice* control, int selection) {
    control->SetSelection(selection);
    wxCommandEvent event(wxEVT_CHOICE, control->GetId());
    event.SetEventObject(control);
    control->GetEventHandler()->ProcessEvent(event);
  };
  const auto tick = [&](wxCheckBox* control, bool value) {
    control->SetValue(value);
    wxCommandEvent event(wxEVT_CHECKBOX, control->GetId());
    event.SetEventObject(control);
    control->GetEventHandler()->ProcessEvent(event);
  };
  choose(m_cBasicRoutingMode, 0);
  bool passed = routes.front()->GetConfiguration().EngineSettings.engine == weather_routing::RoutingEngine::Auto;
#ifndef __OCPN__ANDROID__
  // Simulate a previously wide layout without requiring a large monitor.
  const int oldPage = m_notebook7->GetSelection();
  const auto checkLayout = [&](wxScrolledWindow* page, wxWindow* first,
                               wxWindow* last) {
    m_notebook7->ChangeSelection(m_notebook7->FindPage(page));
    const wxSize oldSize = page->GetSize();
    for (int width : {4400, 1864, 820, 1864}) {
      page->SetSize(WR_FromDIP(this, wxSize(width, 780)));
      page->SendSizeEvent();
      const int visible = page->GetClientSize().x;
      const int content = page->GetVirtualSize().x;
      const auto fits = [&](wxWindow* field) {
        const int left = field->GetScreenPosition().x - page->GetScreenPosition().x;
        return left >= 0 && field->GetSize().x > 0 &&
               left + field->GetSize().x <= visible;
      };
      const bool ok = content <= visible && fits(first) && fits(last);
      wxLogMessage("WR_CONFIGURATION_LAYOUT tab=%s passed=%d visible=%d content=%d",
                   page == m_pBasic ? wxString("Basic") : wxString("Advanced"),
                   ok, visible, content);
      passed &= ok;
    }
    page->SetSize(oldSize);
  };
  checkLayout(m_pBasic, m_cStart, m_cEnd);
  // A long entry used to make the closed dropdown as wide as its popup.
  const int startSelection = m_cStart->GetSelection();
  const int endSelection = m_cEnd->GetSelection();
  const wxString longName('W', 160);
  const int startIndex = m_cStart->Append(longName);
  const int endIndex = m_cEnd->Append(longName);
  m_cStart->SetSelection(startIndex);
  m_cEnd->SetSelection(endIndex);
  checkLayout(m_pBasic, m_cStart, m_cEnd);
  passed &= m_cStart->GetValue() == longName && m_cEnd->GetValue() == longName;
  m_cStart->Delete(startIndex);
  m_cEnd->Delete(endIndex);
  m_cStart->SetSelection(startSelection);
  m_cEnd->SetSelection(endSelection);
  checkLayout(m_pAdvanced, m_sSafetyMarginLand, m_sMinimumDepthMeters);
  m_notebook7->ChangeSelection(oldPage);
#endif
  tick(m_cbAutoEngines[1], true);
  tick(m_cbAutoEngines[2], true);
  tick(m_cbAutoEngines[3], false);
  tick(m_cbAllEngines[3], true);
  const auto wayfinderIndex = weather_routing::kSequenceEngines.size() - 2;
  tick(m_cbAutoEngines[wayfinderIndex], true);
  tick(m_cbAllEngines[wayfinderIndex], false);
  tick(m_cbAutoEngines.back(), true);
  tick(m_cbAllEngines.back(), false);
  const auto changed = routes.front()->GetConfiguration();
  const auto wayfinderBit = weather_routing::EngineBit(weather_routing::RoutingEngine::Wayfinder);
  passed &= (changed.EngineSettings.autoEngines & 6U) == 6U &&
            !(changed.EngineSettings.autoEngines & 8U) &&
            (changed.EngineSettings.allEngines & 8U) &&
            (changed.EngineSettings.autoEngines & wayfinderBit) &&
            !(changed.EngineSettings.allEngines & wayfinderBit);
  passed &= changed.StartTime == saved.StartTime && changed.DeltaTime == saved.DeltaTime &&
            changed.SafetyMarginLand == saved.SafetyMarginLand &&
            changed.MinimumDepthMeters == saved.MinimumDepthMeters &&
            changed.ExploreComfortAlternatives == saved.ExploreComfortAlternatives;
  const auto combinationBit = weather_routing::EngineBit(weather_routing::RoutingEngine::Combination);
  passed &= changed.EngineSettings.EngineId() == "auto" &&
            (changed.EngineSettings.SelectedEngines() & combinationBit) &&
            !(changed.EngineSettings.allEngines & combinationBit) &&
            m_cbAutomaticAdaptiveSettings->IsEnabled();
  choose(m_cBasicRoutingMode, 1);
  passed &= m_cRoutingEngine->GetSelection() == weather_routing::EngineSelection(weather_routing::RoutingEngine::All);
  choose(m_cRoutingEngine, weather_routing::EngineSelection(weather_routing::RoutingEngine::Quick2));
  passed &= routes.front()->GetConfiguration().EngineSettings.EngineId() == "quick2" &&
            m_cBasicRoutingMode->GetSelection() == wxNOT_FOUND;
  SetConfigurations({routes.front()->GetConfiguration()});
  passed &= IsTriStateChecked(m_cbAutoEngines[1]) && IsTriStateChecked(m_cbAutoEngines[2]) &&
            m_cbAutoEngines[3]->Get3StateValue() == wxCHK_UNCHECKED &&
            IsTriStateChecked(m_cbAllEngines[3]) &&
            IsTriStateChecked(m_cbAutoEngines[wayfinderIndex]) &&
            m_cbAllEngines[wayfinderIndex]->Get3StateValue() == wxCHK_UNCHECKED &&
            IsTriStateChecked(m_cbAutoEngines.back()) &&
            m_cbAllEngines.back()->Get3StateValue() == wxCHK_UNCHECKED;
  if (auto* config = GetOCPNConfigObject()) {
    passed &= config->ReadLong("/PlugIns/WeatherRouting/LastUsedConfiguration/AutoEngineMask", -1) ==
              changed.EngineSettings.autoEngines;
    passed &= config->ReadLong("/PlugIns/WeatherRouting/LastUsedConfiguration/AllEngineMask", -1) ==
              changed.EngineSettings.allEngines;
  } else passed = false;
  choose(m_cRoutingEngine, weather_routing::EngineSelection(weather_routing::RoutingEngine::Atlas));
  tick(m_cbAutoEngines[5], true);
  passed &= routes.front()->GetConfiguration().EngineSettings.EngineId() == "atlas" &&
            (routes.front()->GetConfiguration().EngineSettings.autoEngines & 32U) &&
            !m_sByDegrees->IsEnabled() && !m_sTimeStepHours->IsEnabled();

  auto* durationRow = m_cbLimitPassageDuration->GetContainingSizer();
  bool durationPassed =
      m_cRoutingEngine->GetContainingSizer()->GetItem(durationRow) != nullptr &&
      m_cbLimitPassageDuration->GetParent() == m_cRoutingEngine->GetParent() &&
      m_cbLimitPassageDuration->Get3StateValue() == wxCHK_UNCHECKED &&
      !m_sPassageDurationDays->IsEnabled();
  tick(m_cbLimitPassageDuration, true);
  m_sPassageDurationDays->SetValue(42);
  wxSpinEvent durationEdit(wxEVT_SPINCTRL, m_sPassageDurationDays->GetId());
  durationEdit.SetEventObject(m_sPassageDurationDays);
  m_sPassageDurationDays->GetEventHandler()->ProcessEvent(durationEdit);
  const auto limited = routes.front()->GetConfiguration();
  SetConfigurations({limited});
  durationPassed &= limited.LimitPassageDuration && limited.PassageDurationDays == 42 &&
      IsTriStateChecked(m_cbLimitPassageDuration) && m_sPassageDurationDays->IsEnabled() &&
      m_sPassageDurationDays->GetValue() == 42;
  if (auto* config = GetOCPNConfigObject()) {
    durationPassed &= config->ReadBool(
        "/PlugIns/WeatherRouting/LastUsedConfiguration/LimitPassageDuration", false);
    durationPassed &= config->ReadLong(
        "/PlugIns/WeatherRouting/LastUsedConfiguration/PassageDurationDays", 0) == 42;
  } else {
    durationPassed = false;
  }
  tick(m_cbLimitPassageDuration, false);
  durationPassed &= !routes.front()->GetConfiguration().LimitPassageDuration &&
      routes.front()->GetConfiguration().PassageDurationDays == 42 &&
      !m_sPassageDurationDays->IsEnabled();
  passed &= durationPassed;
  wxLogMessage("WR_PASSAGE_DURATION_CONFIGURATION_CONTRACT passed=%d",
               durationPassed ? 1 : 0);

  tick(m_cbAllowSpatialWindFallback, true);
  auto coverage = routes.front()->GetConfiguration();
  SetConfigurations({coverage});
  bool coveragePassed = coverage.AllowSpatialWindFallback &&
      IsTriStateChecked(m_cbAllowSpatialWindFallback);
  tick(m_cbAllowSpatialWindFallback, false);
  coverage = routes.front()->GetConfiguration();
  coveragePassed &= !coverage.AllowSpatialWindFallback &&
      saved.UseGrib == coverage.UseGrib &&
      saved.ClimatologyType == coverage.ClimatologyType;
  if (auto* config = GetOCPNConfigObject()) {
    coveragePassed &= !config->ReadBool(
        "/PlugIns/WeatherRouting/LastUsedConfiguration/AllowSpatialWindFallback", true);
  } else {
    coveragePassed = false;
  }
  wxLogMessage("WR_WIND_COVERAGE_CONFIGURATION_CONTRACT passed=%d",
               coveragePassed ? 1 : 0);
  passed &= coveragePassed;

  const auto engineBeforeCumulative = routes.front()->GetConfiguration().EngineSettings;
  choose(m_cClimatologyType, RouteMapConfiguration::MOST_LIKELY);
  const bool mostLikelyHidden = !m_tCumulativeClimatologyWarning->IsShown();
  choose(m_cClimatologyType, RouteMapConfiguration::CUMULATIVE_MAP);
  const bool mapWarning = m_tCumulativeClimatologyWarning->IsShown();
  choose(m_cClimatologyType, RouteMapConfiguration::CUMULATIVE_MINUS_CALMS);
  const bool calmsWarning = m_tCumulativeClimatologyWarning->IsShown();
  const auto cumulative = routes.front()->GetConfiguration();
  choose(m_cClimatologyType, RouteMapConfiguration::AVERAGE);
  const bool averageHidden = !m_tCumulativeClimatologyWarning->IsShown();
  SetConfigurations({cumulative});
  const bool savedWarning = m_tCumulativeClimatologyWarning->IsShown();
  const bool cumulativePassed = mostLikelyHidden && mapWarning && calmsWarning &&
      averageHidden && savedWarning && cumulative.UsesCumulativeClimatology() &&
      cumulative.EngineSettings == engineBeforeCumulative &&
      routes.front()->GetConfiguration().EngineSettings == engineBeforeCumulative;
  passed &= cumulativePassed;
  wxLogMessage("WR_CUMULATIVE_CLIMATOLOGY_WARNING_CONTRACT passed=%d",
               cumulativePassed ? 1 : 0);
  routes.front()->SetConfiguration(saved);
  m_WeatherRouting.SaveLastUsedConfigurationDefaults(saved);
  SetConfigurations({saved});
  Show();
  Raise();
  wxLogMessage("WR_ENGINE_CONFIGURATION_CONTRACT passed=%d", passed ? 1 : 0);
  return passed;
}

bool ConfigurationDialog::RunAdaptiveHostContract() {
  auto routes = m_WeatherRouting.CurrentRouteMaps(false);
  if (routes.size() != 1 || routes.front()->Running()) return false;
  const auto saved = routes.front()->GetConfiguration();
  bool preferencePassed = true;
  wxString expectedPreference;
  if (wxGetEnv("WR_HEADLESS_ADAPTIVE_PREFERENCE_EXPECTED", &expectedPreference)) {
    RouteMapConfiguration fresh;
    m_WeatherRouting.ApplyNewAdaptiveSettingsChoice(fresh);
    preferencePassed = fresh.AutomaticAdaptiveSettings == (expectedPreference == "1");
  }
  auto manual = saved;
  manual.EngineSettings.engine = weather_routing::RoutingEngine::Original;
  manual.DeltaTime = 5370; // Deliberately not representable by minute spinners.
  manual.ByDegrees = 7.25;
  manual.EngineSettings.original.headingStepDegrees = 7.25;
  manual.AutomaticAdaptiveSettings = false;
  routes.front()->SetConfiguration(manual);
  SetConfigurations({manual});
  const auto tick = [&](bool value) {
    m_cbAutomaticAdaptiveSettings->SetValue(value);
    wxCommandEvent event(wxEVT_CHECKBOX, m_cbAutomaticAdaptiveSettings->GetId());
    event.SetEventObject(m_cbAutomaticAdaptiveSettings);
    m_cbAutomaticAdaptiveSettings->GetEventHandler()->ProcessEvent(event);
  };
  wxString xmlPrefix;
  wxGetEnv("WR_HEADLESS_ADAPTIVE_XML_PREFIX", &xmlPrefix);
  tick(true);
  if (!xmlPrefix.empty() && wxFileName(xmlPrefix).IsAbsolute())
    m_WeatherRouting.SaveAdaptiveHostContractSnapshot(xmlPrefix + "-automatic.xml");
  const auto enabled = routes.front()->GetConfiguration();
  bool passed = preferencePassed && enabled.AutomaticAdaptiveSettings &&
      !m_sTimeStepHours->IsEnabled() && !m_sQuickHeadingStepDegrees->IsEnabled() &&
      m_sQuickMemoryBudgetMiB->IsEnabled();
  passed &= enabled.DeltaTime == manual.DeltaTime && enabled.ByDegrees == manual.ByDegrees &&
      enabled.EngineSettings.original.headingStepDegrees == manual.EngineSettings.original.headingStepDegrees &&
      enabled.StartTime == manual.StartTime && enabled.MaxTrueWindKnots == manual.MaxTrueWindKnots;
  tick(false);
  if (!xmlPrefix.empty() && wxFileName(xmlPrefix).IsAbsolute())
    m_WeatherRouting.SaveAdaptiveHostContractSnapshot(xmlPrefix + "-manual.xml");
  const auto disabled = routes.front()->GetConfiguration();
  passed &= !disabled.AutomaticAdaptiveSettings && m_sTimeStepHours->IsEnabled() &&
      m_sQuickHeadingStepDegrees->IsEnabled() && disabled.DeltaTime == manual.DeltaTime &&
      disabled.EngineSettings.original.headingStepDegrees == manual.EngineSettings.original.headingStepDegrees;
  // Exercise the real mouse handlers, not just the state immediately after
  // ticking the checkbox. Legacy handlers used to re-enable these spinners.
  for (const auto engine : {weather_routing::RoutingEngine::Original,
                           weather_routing::RoutingEngine::Quick2,
                           weather_routing::RoutingEngine::Auto,
                           weather_routing::RoutingEngine::All}) {
    auto mode = manual;
    mode.EngineSettings.engine = engine;
    mode.EngineSettings.autoEngines = weather_routing::kSelectableEnginesMask;
    mode.EngineSettings.allEngines = weather_routing::kSelectableEnginesMask;
    routes.front()->SetConfiguration(mode);
    SetConfigurations({mode});
    tick(true);
    for (const auto mouseType : {wxEVT_MOTION, wxEVT_LEFT_DOWN, wxEVT_LEFT_UP}) {
      wxMouseEvent mouse(mouseType);
      mouse.SetEventObject(m_sTimeStepHours);
      EnableSpin(mouse);
      mouse.SetEventObject(m_sTimeStepMinutes);
      EnableSpin(mouse);
      mouse.SetEventObject(m_sByDegrees);
      EnableSpinDouble(mouse);
    }
    // Repeat the refresh/tab sequence used when reopening Advanced.
    m_notebook7->SetSelection(0);
    m_notebook7->SetSelection(1);
    UpdateEngineControls();
    passed &= !m_sTimeStepHours->IsEnabled() &&
        !m_sTimeStepMinutes->IsEnabled() && !m_sByDegrees->IsEnabled() &&
        m_sMaxSearchAngle->IsEnabled() && m_sQuickMemoryBudgetMiB->IsEnabled();
    // Stale numeric events are ignored while the values are managed.
    m_sTimeStepHours->SetValue(9);
    wxSpinEvent spin(wxEVT_SPINCTRL, m_sTimeStepHours->GetId());
    spin.SetEventObject(m_sTimeStepHours);
    OnUpdateSpin(spin);
    m_sByDegrees->SetValue(3.5);
    wxCommandEvent text(wxEVT_TEXT, m_sByDegrees->GetId());
    text.SetEventObject(m_sByDegrees);
    OnUpdate(text);
    const auto unchanged = routes.front()->GetConfiguration();
    passed &= unchanged.DeltaTime == manual.DeltaTime &&
        unchanged.ByDegrees == manual.ByDegrees &&
        unchanged.EngineSettings.original.headingStepDegrees ==
            manual.EngineSettings.original.headingStepDegrees;
    tick(false);
    SetConfigurations({routes.front()->GetConfiguration()});
    passed &= m_sTimeStepHours->IsEnabled() && m_sTimeStepMinutes->IsEnabled() &&
        (engine == weather_routing::RoutingEngine::Quick2 || m_sByDegrees->IsEnabled()) &&
        routes.front()->GetConfiguration().DeltaTime == manual.DeltaTime &&
        routes.front()->GetConfiguration().ByDegrees == manual.ByDegrees;
  }
  RouteMapConfiguration next;
  m_WeatherRouting.ApplyNewAdaptiveSettingsChoice(next);
  passed &= !next.AutomaticAdaptiveSettings;
  // Merely opening a route with another mode cannot overwrite the preference.
  SetConfigurations({enabled});
  m_WeatherRouting.ApplyNewAdaptiveSettingsChoice(next);
  passed &= !next.AutomaticAdaptiveSettings;
  routes.front()->SetConfiguration(saved);
  SetConfigurations({saved});
  wxLogMessage("WR_ADAPTIVE_CONFIGURATION_CONTRACT passed=%d modes=Quick,Quick2,Auto,All mouse_policy=1 manual_step_s=%.0f manual_heading=%.2f",
               passed ? 1 : 0, disabled.DeltaTime, disabled.EngineSettings.original.headingStepDegrees);
  wxString showConfiguration;
  if (passed && wxGetEnv("WR_HEADLESS_ADAPTIVE_SHOW_CONFIGURATION", &showConfiguration) &&
      showConfiguration == "1") { Show(); Raise(); }
  return passed;
}

bool ConfigurationDialog::RunComfortHostContract() {
  auto routes = m_WeatherRouting.CurrentRouteMaps(false);
  if (routes.size() != 1 || routes.front()->Running()) return false;
  const auto saved = routes.front()->GetConfiguration();
  SetConfigurations({saved});
  const auto checkbox = [&](bool value) {
    m_cbExploreComfortAlternatives->SetValue(value);
    wxCommandEvent event(wxEVT_CHECKBOX, m_cbExploreComfortAlternatives->GetId());
    event.SetEventObject(m_cbExploreComfortAlternatives);
    m_cbExploreComfortAlternatives->GetEventHandler()->ProcessEvent(event);
  };
  const auto spin = [&](wxSpinCtrl* control, int value) {
    control->SetValue(value);
    wxSpinEvent event(wxEVT_SPINCTRL, control->GetId());
    event.SetEventObject(control);
    control->GetEventHandler()->ProcessEvent(event);
  };
  checkbox(false);
  bool passed = !routes.front()->GetConfiguration().ExploreComfortAlternatives &&
                !m_sComfortAdditionalPercent->IsEnabled();
  checkbox(true);
  spin(m_sComfortAdditionalPercent, 400);
  spin(m_sComfortMaximumSeconds, 3);
  const auto changed = routes.front()->GetConfiguration();
  passed = passed && changed.ExploreComfortAlternatives &&
           changed.ComfortAdditionalPercent == 400 && changed.ComfortMaximumSeconds == 3 &&
           m_sComfortAdditionalPercent->IsEnabled();
  passed = passed && changed.StartTime == saved.StartTime && changed.DeltaTime == saved.DeltaTime &&
           changed.MaxSwellMeters == saved.MaxSwellMeters &&
           changed.RequireWaveCoverage == saved.RequireWaveCoverage &&
           changed.EngineSettings.engine == saved.EngineSettings.engine;
  SetConfigurations({changed});
  passed = passed && IsTriStateChecked(m_cbExploreComfortAlternatives) &&
           m_sComfortAdditionalPercent->GetValue() == 400 &&
           m_sComfortMaximumSeconds->GetValue() == 3;
  if (auto* config = GetOCPNConfigObject()) {
    passed =
        passed &&
        config->ReadBool("/PlugIns/WeatherRouting/LastUsedConfiguration/ExploreComfortAlternatives",
                         false) &&
        config->ReadLong("/PlugIns/WeatherRouting/LastUsedConfiguration/ComfortAdditionalPercent",
                         0) == 400 &&
        config->ReadLong("/PlugIns/WeatherRouting/LastUsedConfiguration/ComfortMaximumSeconds",
                         0) == 3;
  } else
    passed = false;
  checkbox(saved.ExploreComfortAlternatives);
  spin(m_sComfortAdditionalPercent, saved.ComfortAdditionalPercent);
  spin(m_sComfortMaximumSeconds, saved.ComfortMaximumSeconds);
  Show();
  Raise();
  wxLogMessage("WR_COMFORT_CONFIGURATION_CONTRACT passed=%d", passed ? 1 : 0);
  return passed;
}
