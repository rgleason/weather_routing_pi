// Opt-in integration checks run inside a disposable genuine OpenCPN host.
// They exercise the real list event, renderer, reset and computation queues.
#include <wx/wx.h>
#include "RouteMapOverlay.h"
#include "WeatherRouting.h"
#include "RoutingTablePanel.h"
#include "pidc.h"

#include <wx/dcmemory.h>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/image.h>
#include <wx/log.h>
#include <wx/stopwatch.h>
#include <wx/utils.h>
#include <algorithm>
#include <array>

bool WeatherRouting::RunDepartureChartContract(RouteMapOverlay* route) {
  if (!route || !route->Finished() || !route->ReachedDestination()) return false;
  bool passed = true;
  const auto check = [&](bool condition, const char* name) {
    wxLogMessage("WR_DEPARTURE_DISPLAY check=%s passed=%d", name, condition);
    passed &= condition;
  };
  const auto original = route->GetConfiguration();
  const auto end = route->EndTime();
  const auto plotCount = route->GetPlotData().size();
  const wxString id = "departure-display-host-contract";
  Show(true);
  auto base = original;
  base.DepartureTimeOptimizationEnabled = true;
  base.DepartureTimeOptimizationChartDisplay =
      RouteMapConfiguration::SELECTED_DEPARTURE;
  if (!AddConfiguration(base)) return false;
  auto* controller = m_WeatherRoutes.back()->routemapoverlay;
  auto candidate = original;
  candidate.DepartureTimeOptimizationCandidate = true;
  candidate.DepartureTimeOptimizationEnabled = false;
  candidate.DepartureTimeOptimizationGroupId = id;
  candidate.DepartureTimeOptimizationNominalStartTime =
      original.StartTime - wxTimeSpan::Minutes(30);
  candidate.DepartureTimeOptimizationOffsetMinutes = 30;
  route->SetConfigurationPreserveResult(candidate);
  candidate.DepartureTimeOptimizationOffsetMinutes = 0;
  candidate.StartTime = candidate.DepartureTimeOptimizationNominalStartTime;
  if (!AddConfiguration(candidate)) return false;
  auto* nominal = m_WeatherRoutes.back()->routemapoverlay;
  candidate.DepartureTimeOptimizationOffsetMinutes = -30;
  candidate.StartTime -= wxTimeSpan::Minutes(30);
  if (!AddConfiguration(candidate)) return false;
  auto* earlier = m_WeatherRoutes.back()->routemapoverlay;

#ifndef __OCPN__ANDROID__
  // Open the report before the scheduler changes, then copy it with one
  // completed candidate, one active worker and one pending departure.
  m_ReportDialog.SetRouteMapOverlays({route, nominal, earlier});
  const auto copyDiagnostics = [&] {
    auto* button = wxWindow::FindWindowByLabel(_("Copy diagnostic report"), &m_ReportDialog);
    if (!button) return wxString{};
    wxCommandEvent click(wxEVT_BUTTON, button->GetId());
    click.SetEventObject(button);
    button->GetEventHandler()->ProcessEvent(click);
    if (!wxTheClipboard->Open()) return wxString{};
    wxTextDataObject data;
    const bool copied = wxTheClipboard->GetData(data);
    wxTheClipboard->Close();
    return copied ? data.GetText() : wxString{};
  };
  const auto initialReport = copyDiagnostics();
  check(initialReport.Contains(_("Not computed")) &&
            !initialReport.Contains(_("Queued for calculation")),
        "diagnostics_distinguish_unscheduled_departures");
  m_WaitingRouteMaps.push_back(earlier);
  const auto nominalConfiguration = nominal->GetConfiguration();
  auto activeConfiguration = nominalConfiguration;
  activeConfiguration.DetectLand = false;
  activeConfiguration.UseGrib = true;
  activeConfiguration.ClimatologyType = RouteMapConfiguration::DISABLED;
  nominal->SetConfiguration(activeConfiguration);
  wxString diagnosticStartError;
  const bool activeStarted = nominal->Start(diagnosticStartError);
  const auto activeReport = copyDiagnostics();
  const auto lastSeparator = activeReport.rfind("----------------------------------------");
  const auto queuedReport = lastSeparator == wxString::npos
      ? wxString{} : activeReport.Mid(lastSeparator);
  const auto queuedTime = earlier->GetConfiguration().StartTime.Format(
      "%Y-%m-%d %H:%M:%S", wxDateTime::UTC);
  check(activeStarted && activeReport.Contains(_("Calculation is still running")) &&
            activeReport.Contains(_("Complete")) &&
            queuedReport.Contains(_("Queued for calculation")) &&
            queuedReport.Contains(queuedTime + " UTC"),
        "diagnostics_copy_reads_current_batch_states");
  nominal->Stop();
  nominal->DeleteThread();
  nominal->Reset();
  nominal->SetConfiguration(nominalConfiguration);
  m_WaitingRouteMaps.pop_back();
  m_ReportDialog.SetRouteMapOverlays({});
#endif

  InitializeDepartureChartGroup(id, {controller},
                               RouteMapConfiguration::SELECTED_DEPARTURE);
  check(nominal->m_bEndRouteVisible && !earlier->m_bEndRouteVisible &&
            !route->m_bEndRouteVisible, "default_shows_nominal_only");
  UpdateDepartureChartCompletion();
  check(route->m_bEndRouteVisible && !nominal->m_bEndRouteVisible &&
            SelectedDepartureOnChart(nominal) == route,
        "completion_selects_fastest_usable_candidate");

  auto* list = m_panel->m_lWeatherRoutes;
  const auto selectRow = [&](RouteMapOverlay* selected) {
    for (long row = 0; row < list->GetItemCount(); ++row) {
      auto* item = reinterpret_cast<WeatherRoute*>(
          wxUIntToPtr(list->GetItemData(row)));
      list->SetItemState(row, item->routemapoverlay == selected
          ? wxLIST_STATE_SELECTED : 0, wxLIST_STATE_SELECTED);
    }
  };
  selectRow(earlier);
  check(earlier->m_bEndRouteVisible && !route->m_bEndRouteVisible &&
            !nominal->m_bEndRouteVisible,
        "actual_main_list_selection_changes_selected_departure");
  check(controller->m_bEndRouteVisible,
        "unrelated_visibility_unchanged");

  // Exercise the real Configuration choice event, not just a model setter.
  auto* choice = wxDynamicCast(wxWindow::FindWindowByName(
      "DepartureChartDisplay", &m_ConfigurationDialog), wxChoice);
  if (!choice) return false;
  choice->SetSelection(RouteMapConfiguration::ALL_DEPARTURES);
  // Move a named start after computing. Presentation must keep the result's
  // original coordinates rather than re-resolving an updated live position.
  RouteMapPosition* movedStart = nullptr;
  double startLatitude = 0;
  for (auto& position : RouteMap::Positions)
    if (position.Name == original.Start) {
      movedStart = &position;
      startLatitude = position.lat;
      position.lat += 0.5;
      break;
    }
  wxCommandEvent all(wxEVT_CHOICE, choice->GetId());
  all.SetEventObject(choice);
  choice->GetEventHandler()->ProcessEvent(all);
  check(movedStart && route->GetConfiguration().StartLat == original.StartLat,
        "display_change_does_not_refresh_live_start_coordinates");
  if (movedStart) movedStart->lat = startLatitude;
  check(route->m_bEndRouteVisible && nominal->m_bEndRouteVisible &&
            earlier->m_bEndRouteVisible,
        "configuration_choice_shows_all_departures");
  SetRouteVisibility(nominal, false);
  check(route->GetConfiguration().DepartureTimeOptimizationChartDisplay ==
            RouteMapConfiguration::MANUAL_DEPARTURES &&
        choice->GetSelection() == RouteMapConfiguration::MANUAL_DEPARTURES,
        "eye_choice_switches_group_and_control_to_manual");
  selectRow(route);
  OnWeatherRouteSelected();
  UpdateDepartureChartCompletion();
  check(!nominal->m_bEndRouteVisible && earlier->m_bEndRouteVisible &&
            route->m_bEndRouteVisible,
        "manual_subset_survives_selection_refresh_and_completion");
  check(controller->GetConfiguration().DepartureTimeOptimizationChartDisplay ==
            RouteMapConfiguration::MANUAL_DEPARTURES,
        "controller_remembers_mode_for_next_run");
  check(route->Finished() && route->ReachedDestination() &&
            route->EndTime() == end && route->GetPlotData().size() == plotCount,
        "mode_and_selection_changes_preserve_computed_results");

  InitializeDepartureChartGroup(id, {controller},
                               RouteMapConfiguration::SELECTED_DEPARTURE);
  selectRow(earlier);
  UpdateDepartureChartCompletion();
  check(earlier->m_bEndRouteVisible && !route->m_bEndRouteVisible,
        "completion_does_not_replace_user_inspected_departure");
  InitializeDepartureChartGroup(id, {controller},
      RouteMapConfiguration::MANUAL_DEPARTURES, {{-30, true}, {0, false},
                                               {30, true}});
  check(earlier->m_bEndRouteVisible && !nominal->m_bEndRouteVisible &&
            route->m_bEndRouteVisible,
        "repeat_manual_group_restores_matching_departure_choices");

  candidate.DepartureTimeOptimizationOffsetMinutes = 0;
  candidate.IsMultiLegGenerated = true;
  candidate.MultiLegGroupId = "host-contract-chain";
  candidate.MultiLegLegIndex = 1;
  candidate.MultiLegLegCount = 2;
  if (!AddConfiguration(candidate)) return false;
  auto* secondLeg = m_WeatherRoutes.back()->routemapoverlay;
  SetDepartureChartDisplay(nominal, RouteMapConfiguration::SELECTED_DEPARTURE);
  SelectDepartureOnChart(nominal);
  check(nominal->m_bEndRouteVisible && secondLeg->m_bEndRouteVisible &&
            !earlier->m_bEndRouteVisible && !route->m_bEndRouteVisible,
        "selected_departure_shows_all_legs_of_that_candidate");

  route->SetConfigurationPreserveResult(original);
  DeleteRouteMaps({controller, nominal, earlier, secondLeg});
  check(m_DepartureChartGroups.count(id) == 0,
        "deleted_group_releases_presentation_references");
  SetRouteVisibility(route, true, false);
  selectRow(route);
  wxLogMessage("WR_DEPARTURE_DISPLAY result=%s", passed ? "passed" : "failed");
  return passed;
}

bool WeatherRouting::RunRouteLifecycleContract(RouteMapOverlay* route) {
  bool passed = true;
  const auto check = [&](bool condition, const char* name) {
    wxLogMessage("WR_ROUTE_LIFECYCLE check=%s passed=%d", name, condition);
    passed &= condition;
  };
  if (!route) return false;
  check(route->Finished() && route->ReachedDestination(), "completed_fixture");
  if (!passed) return false;
  const auto original = route->GetConfiguration();
  Show(true);
  SetSize(wxSize(1200, 650));
  Layout();
  wxYield();
  auto* list = m_panel->m_lWeatherRoutes;
  long selectedRow = -1;
  for (long row = 0; row < list->GetItemCount(); ++row) {
    auto* item =
        reinterpret_cast<WeatherRoute*>(wxUIntToPtr(list->GetItemData(row)));
    const bool selected = item->routemapoverlay == route;
    list->SetItemState(row, selected ? wxLIST_STATE_SELECTED : 0,
                       wxLIST_STATE_SELECTED);
    if (selected) selectedRow = row;
  }
  if (selectedRow < 0) return false;
  list->EnsureVisible(selectedRow);
  OnWeatherRouteSelected();

  const std::list<RouteMapOverlay*> selection{route};
  const auto pagesEditable = [this]() {
    for (auto* child : m_ConfigurationDialog.GetChildren()) {
      if (auto* notebook = wxDynamicCast(child, wxNotebook))
        return notebook->IsEnabled() && notebook->GetPage(0)->IsEnabled();
    }
    return false;
  };
  check(CanEditRouteConfigurations(selection) && pagesEditable(),
        "idle_configuration_editable");
  m_WaitingRouteMaps.push_back(route);
  m_ConfigurationDialog.RefreshEditAvailability();
  check(HasActiveRouteComputations() && !CanEditRouteConfigurations(selection) &&
            !pagesEditable(),
        "queued_configuration_readonly");
  m_WaitingRouteMaps.pop_back();
  m_RunningRouteMaps.push_back(route);
  check(!CanEditRouteConfigurations(selection), "worker_retained_configuration_readonly");
  m_RunningRouteMaps.pop_back();
  m_ConfigurationDialog.RefreshEditAvailability();
  check(CanEditRouteConfigurations(selection) && pagesEditable(),
        "configuration_editable_after_worker_cleanup");

#ifndef __OCPN__ANDROID__
  wxCommandEvent tableEvent;
  OnWeatherTable(tableEvent);
  wxYield();
  auto* manager = GetFrameAuiManager();
  auto& pane = manager->GetPane(m_RoutingTablePanel);
  if (!pane.IsOk() || !pane.frame) return false;
  const wxSize defaultSize = pane.frame->GetSize();
#if wxCHECK_VERSION(3, 3, 1)
  const int floatingWidth = pane.frame->GetClientSize().x;
  const auto setFloatingHeight = [&](int height) {
    pane.FloatingClientSize(floatingWidth, height);
  };
#else
  const auto setFloatingHeight = [&](int height) {
    pane.FloatingSize(defaultSize.x, height);
  };
#endif
  setFloatingHeight(pane.frame->FromDIP(260));
  manager->Update();
  wxYield();
  const wxSize userSize = pane.frame->GetSize();
  OnWeatherTable(tableEvent);
  wxYield();
  check(userSize.y < defaultSize.y && pane.frame->GetSize() == userSize,
        "weather_table_preserves_usable_size");

  // Simulate a caption-only size retained by the docking manager.
  const wxPoint floatingPosition = pane.frame->GetPosition();
  const int captionHeight = pane.frame->FromDIP(35);
  setFloatingHeight(captionHeight);
  OnWeatherTable(tableEvent);
  wxYield();
  auto* grid = m_RoutingTablePanel->m_gridWeatherTable;
  // GTK can deliver the frame resize and grid layout in separate turns.
  // Wait only in this opt-in contract, retaining every geometry check.
  const auto restored = [&] {
    return pane.frame && pane.frame->GetSize().y > userSize.y &&
           pane.frame->GetSize().x == userSize.x &&
           pane.frame->GetPosition() == floatingPosition &&
           grid->GetNumberRows() > 0 &&
           grid->GetGridWindow()->GetClientSize().y >= grid->GetRowSize(0);
  };
  wxStopWatch layoutTimer;
  while (!restored() && layoutTimer.Time() < 500) {
    wxMilliSleep(5);
    wxYield();
  }
  check(restored(),
        "weather_table_restores_collapsed_floating_height");

  pane.Hide();
  manager->Update();
  setFloatingHeight(captionHeight);
  OnWeatherTable(tableEvent);
  wxYield();
  check(pane.IsShown() && pane.frame && pane.frame->GetSize().y > userSize.y,
        "weather_table_recovers_collapsed_height_when_reopened");

  pane.Bottom().Dock().MinSize(wxDefaultSize);
  manager->Update();
  OnWeatherTable(tableEvent);
  wxYield();
  check(pane.IsDocked() &&
            m_RoutingTablePanel->GetClientSize().y >=
                m_RoutingTablePanel->FromDIP(150),
        "weather_table_restores_minimum_for_older_docked_layout");
  pane.Float().Hide();
  manager->Update();
#endif

  // Measure actual pixels, so a successful flag change cannot mask a
  // selection-driven redraw which still paints the hidden route.
  PlugIn_ViewPort vp{};
  vp.clat = (original.StartLat + original.EndLat) / 2;
  vp.clon = (original.StartLon + original.EndLon) / 2;
  vp.view_scale_ppm = 0.01;
  vp.chart_scale = 1000000;
  vp.pix_width = 640;
  vp.pix_height = 480;
  vp.rv_rect = wxRect(0, 0, 640, 480);
  vp.m_projection_type = 1;  // Mercator
  vp.lat_min = vp.clat - 1;
  vp.lat_max = vp.clat + 1;
  vp.lon_min = vp.clon - 1;
  vp.lon_max = vp.clon + 1;
  vp.bValid = true;
  const auto renderImage = [&](const auto& paint) {
    wxBitmap bitmap(640, 480, 24);
    wxMemoryDC memory(bitmap);
    memory.SetBackground(*wxWHITE_BRUSH);
    memory.Clear();
    piDC dc(memory);
    paint(dc);
    memory.SelectObject(wxNullBitmap);
    return bitmap.ConvertToImage();
  };
  const auto paintedPixels = [&]() {
    const auto image = renderImage([&](piDC& dc) { Render(dc, vp); });
    const unsigned char* data = image.GetData();
    unsigned int painted = 0;
    for (int i = 0; i < 640 * 480; ++i)
      if (data[3 * i] != 255 || data[3 * i + 1] != 255 ||
          data[3 * i + 2] != 255)
        ++painted;
    return painted;
  };
  {
    namespace wr = supercpn::weather_routing;
    RouteMapOverlay previewRoute;
    previewRoute.SetConfigurationPreserveResult(original);
    previewRoute.RequestModernPreview(true);
    wr::RoutingResult validated;
    validated.status = wr::RoutingStatus::Complete;
    validated.validation.passed = true;
    const wr::GeoPoint start{vp.clat - 0.07, vp.clon - 0.12};
    const wr::GeoPoint end{vp.clat - 0.07, vp.clon + 0.12};
    auto& leg = validated.legs.emplace_back();
    leg.start = start;
    leg.end = end;
    leg.startTime = wr::TimePoint{wr::Duration{original.StartTime.GetTicks()}};
    leg.endTime = leg.startTime + std::chrono::hours{2};
    validated.metrics.elapsed = leg.endTime - leg.startTime;
    previewRoute.PublishCandidate(weather_routing::RetainRouteCandidate(validated, original));

    const auto publishSearch = [&](std::uint64_t phase) {
      auto preview = std::make_shared<wr::RoutingPreview>();
      preview->phase = phase;
      preview->time = leg.endTime;
      preview->path = {{vp.clat + 0.07, vp.clon - 0.12},
                       {vp.clat + 0.07, vp.clon + 0.07}};
      previewRoute.SetModernPreview(preview, previewRoute.ModernPreviewGeneration(), end);
    };
    const auto courses = [&]() {
      const auto image = renderImage([&](piDC& dc) {
        previewRoute.RenderModernPreview(m_SettingsDialog, dc, vp, true);
      });
      std::array<unsigned, 2> painted{};
      const auto* data = image.GetData();
      for (int y = 0; y < 480; ++y) {
        for (int x = 0; x < 640; ++x) {
          const auto* pixel = data + 3 * (640 * y + x);
          if (pixel[0] != 255 || pixel[1] != 255 || pixel[2] != 255)
            ++painted[y / 240];
        }
      }
      return painted;
    };
    const int savedThickness = m_SettingsDialog.m_sRouteThickness->GetValue();
    m_SettingsDialog.m_sRouteThickness->SetValue(4);
    const auto first = previewRoute.NextModernPreviewPhase();
    publishSearch(first);
    previewRoute.ConsumeModernPreview();
    const auto both = courses();
    check(both[0] > 0 && both[1] > 0, "active_search_and_validated_route_are_drawn_together");

    const auto second = previewRoute.NextModernPreviewPhase();
    publishSearch(second);
    previewRoute.RecordEngineOutcome("first method", validated, first,
                                     previewRoute.ModernProgressGeneration());
    check(previewRoute.ConsumeModernPreview() && courses() == both,
          "ending_one_method_preserves_another_methods_queued_preview");
    previewRoute.RecordEngineOutcome("second method", validated, second,
                                     previewRoute.ModernProgressGeneration());
    const auto incumbent = courses();
    check(!previewRoute.ConsumeModernPreview() && incumbent[0] == 0 && incumbent[1] > 0,
          "finished_method_clears_its_preview_only");

    publishSearch(previewRoute.NextModernPreviewPhase());
    previewRoute.ConsumeModernPreview();
    previewRoute.InstallModernNativeResult(validated);
    check(!previewRoute.ConsumeModernPreview() && courses() == std::array<unsigned, 2>{},
          "installing_final_route_clears_all_temporary_courses");
    m_SettingsDialog.m_sRouteThickness->SetValue(savedThickness);
  }
  SetRouteVisibility(route, true);
  check(paintedPixels() > 0, "visible_selected_route_paints");
  wxRect bounds;
  list->GetItemRect(selectedRow, bounds);
  wxMouseEvent click(wxEVT_LEFT_DOWN);
  click.SetPosition(wxPoint(14, bounds.y + bounds.height / 2));
  // Generic GTK hit testing distinguishes the actual icon/text from blank
  // cell padding. Find a point on the first-column item, as a user would.
  for (int y = 0; y < list->GetClientSize().y; ++y) {
    bool found = false;
    for (int x = 0; x < list->GetColumnWidth(columns[VISIBLE]); ++x) {
      int flags = 0;
      long column = -1;
      if (list->HitTest(wxPoint(x, y), flags, &column) == selectedRow &&
          column == columns[VISIBLE]) {
        click.SetPosition(wxPoint(x, y));
        found = true;
        break;
      }
    }
    if (found) break;
  }
  int hitFlags = 0;
  wxLogMessage(
      "WR_ROUTE_LIFECYCLE eye_geometry row=%ld bounds=%d,%d,%d,%d hit=%ld "
      "visible_column=%d width=%d shown=%d",
      selectedRow, bounds.x, bounds.y, bounds.width, bounds.height,
      list->HitTest(click.GetPosition(), hitFlags), columns[VISIBLE],
      columns[VISIBLE] >= 0 ? list->GetColumnWidth(columns[VISIBLE]) : -1,
      list->IsShownOnScreen());
  list->GetEventHandler()->ProcessEvent(click);
  check(!route->m_bEndRouteVisible, "eye_event_hides_selected_route");
  check(FirstCurrentRouteMap() == route, "eye_keeps_selection_for_inspection");
  check(paintedPixels() == 0, "hidden_selected_route_paints_nothing");
  list->GetEventHandler()->ProcessEvent(click);
  check(route->m_bEndRouteVisible && paintedPixels() > 0,
        "eye_event_reversibly_restores_route");
  SetRouteVisibility(route, false);

  auto otherConfiguration = original;
  wxString pass;
  wxGetEnv("WR_HEADLESS_LIFECYCLE_CONTRACT", &pass);
  otherConfiguration.End = "Lifecycle second route " + pass;
  AddPosition(otherConfiguration.EndLat, otherConfiguration.EndLon,
              otherConfiguration.End);
  if (!AddConfiguration(otherConfiguration)) return false;
  RouteMapOverlay* other = m_WeatherRoutes.back()->routemapoverlay;
  Start(other);
  check(RouteComputationActive(other), "second_route_queued");
  check(!CanClearComputedResults({other}), "queued_results_cannot_be_cleared");
  m_PreparingChartSafetyRoutes.insert(route);
  check(!CanClearComputedResults({route}),
        "preparing_results_cannot_be_cleared");
  m_PreparingChartSafetyRoutes.erase(route);
  check(CanClearComputedResults({route}),
        "finished_route_clearable_during_other_job");

  if (m_RoutingTablePanel) m_RoutingTablePanel->SetRouteMap(route);
  wxCommandEvent clear(wxEVT_MENU, m_mClearResults->GetId());
  m_mConfiguration->ProcessEvent(clear);
  check(!route->HasComputedResults() && !route->Finished() &&
            !route->ReachedDestination() &&
            route->GetDestination() == nullptr && !route->EndTime().IsValid() &&
            route->GetPlotData().empty() && route->RetainedCandidates().empty(),
        "all_computed_result_data_released");
  check(!route->m_bEndRouteVisible, "clearing_preserves_visibility_choice");
  check(RouteComputationActive(other), "clearing_does_not_cancel_other_job");
  const auto after = route->GetConfiguration();
  check(after.Start == original.Start && after.End == original.End &&
            after.StartTime == original.StartTime &&
            after.StartLat == original.StartLat &&
            after.EndLon == original.EndLon &&
            after.boatFileName == original.boatFileName &&
            after.DeltaTime == original.DeltaTime &&
            after.EngineSettings.EngineId() ==
                original.EngineSettings.EngineId() &&
            after.DetectLand == original.DetectLand &&
            after.UseGrib == original.UseGrib,
        "route_settings_preserved");
  if (pass == "1") {
    if (!AddConfiguration(otherConfiguration)) return false;
    auto* target = m_WeatherRoutes.back()->routemapoverlay;
    const auto select = [&](const std::list<RouteMapOverlay*>& selected) {
      for (long row = 0; row < list->GetItemCount(); ++row) {
        auto* item = reinterpret_cast<WeatherRoute*>(
            wxUIntToPtr(list->GetItemData(row)));
        list->SetItemState(row, std::find(selected.begin(), selected.end(),
                                         item->routemapoverlay) != selected.end()
                                   ? wxLIST_STATE_SELECTED : 0,
                           wxLIST_STATE_SELECTED);
      }
      OnWeatherRouteSelected();
    };
    Start(target);
    select({target});
    wxCommandEvent stop(wxEVT_MENU, m_mStop->GetId());
    m_mConfiguration->ProcessEvent(stop);
    check(!RouteMapIsWaitingOrRunning(target) &&
              RouteMapIsWaitingOrRunning(other),
          "stop_unschedules_only_selected_route");
    Start(target);
    wxListEvent del(wxEVT_LIST_KEY_DOWN, list->GetId());
    del.m_code = WXK_DELETE;
    list->GetEventHandler()->ProcessEvent(del);
    check(!RouteMapIsManaged(target) && RouteMapIsWaitingOrRunning(other),
          "delete_key_keeps_unselected_route_queued");

#ifndef __OCPN__ANDROID__
    const auto compute = m_panel->m_bCompute->GetScreenRect();
    const auto stopButton = m_panel->m_bStopSelected->GetScreenRect();
    const auto deleteButton = m_panel->m_bDeleteSelected->GetScreenRect();
    check(compute.GetTop() == stopButton.GetTop() &&
              stopButton.GetTop() == deleteButton.GetTop() &&
              compute.GetRight() < stopButton.GetLeft() &&
              stopButton.GetRight() < deleteButton.GetLeft(),
          "stop_and_delete_buttons_are_beside_compute");
    const auto tick = [&] {
      if (m_tCompute.IsRunning()) m_tCompute.Stop();
      wxTimerEvent timer(m_tCompute);
      OnComputationTimer(timer);
      if (m_tCompute.IsRunning()) m_tCompute.Stop();
    };
    const auto untilIdle = [&] {
      wxStopWatch watch;
      while ((!m_RunningRouteMaps.empty() || !m_WaitingRouteMaps.empty()) &&
             watch.Time() < 12000) {
        tick();
        wxYield();
        wxMilliSleep(5);
      }
      return m_RunningRouteMaps.empty() && m_WaitingRouteMaps.empty();
    };
    const auto add = [&]() -> RouteMapOverlay* {
      if (!AddConfiguration(otherConfiguration)) return nullptr;
      return m_WeatherRoutes.back()->routemapoverlay;
    };
    const auto click = [](wxButton* button) {
      wxCommandEvent event(wxEVT_BUTTON, button->GetId());
      event.SetEventObject(button);
      button->GetEventHandler()->ProcessEvent(event);
    };
    UpdateComputeState();
    check(untilIdle() && other->ReachedDestination(),
          "unselected_departure_completes_after_keyboard_delete");
    auto* unrelated = add();
    auto* queued = add();
    if (!unrelated || !queued) return false;
    Start(unrelated);
    UpdateComputeState();
    tick();
    Start(queued);
    select({other, queued});
    check(m_panel->m_bDeleteSelected->IsEnabled() &&
              RouteMapIsWaitingOrRunning(unrelated),
          "delete_button_enabled_for_mixed_departures");
    click(m_panel->m_bDeleteSelected);
    check(!RouteMapIsManaged(other) && !RouteMapIsManaged(queued) &&
              RouteMapIsWaitingOrRunning(unrelated) && untilIdle() &&
              unrelated->ReachedDestination(),
          "delete_button_removes_only_selected_departures_and_keeps_worker");
    auto* active = add();
    if (!active) return false;
    const auto start = [&] {
      Start(active);
      UpdateComputeState();
      tick();
    };
    start();
    const wxDateTime completedEta = unrelated->EndTime();
    select({active, unrelated});
    check(m_panel->m_bStopSelected->IsEnabled(), "stop_button_enabled_for_worker");
    click(m_panel->m_bStopSelected);
    check(IsStoppingRoute(active) && RouteMapIsManaged(active) &&
              untilIdle() && !IsStoppingRoute(active) &&
              (active->GetDiagnostics().cancelled || active->ReachedDestination()) &&
              unrelated->ReachedDestination() && unrelated->EndTime() == completedEta,
          "stop_button_finishes_asynchronously_and_keeps_completed_result");
    const auto validated = unrelated->RetainedCandidates();
    check(!validated.empty(), "validated_route_available_for_stop_fixture");
    if (!validated.empty()) {
      start();
      // Use a route which passed the fixture's full validation for these
      // same inputs. Publish it while the duplicate is still scheduled.
      const auto& candidate = validated.front();
      const auto candidateEta = wxDateTime(static_cast<time_t>(
          candidate.result->legs.back().endTime.time_since_epoch().count()));
      active->PublishCandidate(candidate);
      select({active});
      click(m_panel->m_bStopSelected);
      check(untilIdle() && active->ReachedDestination() &&
                active->EndTime() == candidateEta,
            "stop_keeps_a_validated_result_from_the_active_calculation");
      check(ClearComputedResults({active}),
            "clear_retained_result_before_testing_a_new_worker");
    }
    start();
    select({active});
    click(m_panel->m_bDeleteSelected);
    check(IsStoppingRoute(active) && RouteMapIsManaged(active) &&
              untilIdle() && !RouteMapIsManaged(active),
          "delete_button_waits_for_selected_worker_without_blocking");
    check(std::any_of(RouteMap::Positions.begin(), RouteMap::Positions.end(),
                      [&](const auto& position) {
                        return position.Name == otherConfiguration.End;
                      }),
          "deleting_departures_preserves_shared_position");
    DeleteRouteMaps({unrelated});
#else
    DeleteRouteMaps({other});
    --m_RoutesToRun;
#endif
    select({route});
  } else {
    DeleteRouteMaps({other});
    --m_RoutesToRun;
  }
  if (m_RoutingTablePanel)
    check(m_RoutingTablePanel->GetRouteMap() != route ||
              route->GetPlotData().empty(),
          "result_table_has_no_stale_data");
  check(paintedPixels() == 0, "cleared_route_paints_nothing");

  // Failed preflight and stopped calculations must also be clearable.
  route->SetError("Lifecycle synthetic preflight failure");
  check(CanClearComputedResults({route}) && ClearComputedResults({route}) &&
            !route->HasComputedResults(),
        "failed_preflight_results_clearable");
  wxLogMessage("WR_ROUTE_LIFECYCLE result=%s", passed ? "passed" : "failed");
  return passed;
}
