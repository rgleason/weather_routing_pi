/***************************************************************************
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
 ***************************************************************************/

#ifndef _WEATHER_ROUTING_ROUTE_MAP_OVERLAY_H_
#define _WEATHER_ROUTING_ROUTE_MAP_OVERLAY_H_

#include <atomic>
#include <cmath>
#include <vector>
#include <string>
#include <map>

#include "RoutingWorkerBudget.h"
#include "PlottedRouteValidation.h"
#include "RouteMap.h"
#include "RoutingFootprint.h"
#include "RoutingProgressState.h"
#include "CycloneAssessment.h"
#include "RetainedRouteCandidate.h"
#include "LineBufferOverlay.h"

class PlugIn_ViewPort;
class PlugIn_Route;

class piDC;
class RouteMapOverlay;
class SettingsDialog;
namespace supercpn::weather_routing {
struct RoutingResult;
struct RoutingProgressUpdate;
struct RoutingPreview;
}  // namespace supercpn::weather_routing

struct ModernIsochroneLayer {
  struct Trace {
    std::pair<double, double> endpoint;
    std::vector<std::pair<double, double>> route;
    std::vector<wxDateTime> times;
  };
  wxDateTime time;
  bool reverse{};
  std::vector<std::vector<std::pair<double, double>>> contours;
  std::vector<Trace> traces;
};

/**
 * Thread class for route map overlay calculations.
 * Handles the background processing for weather route generation.
 */
class RouteMapOverlayThread : public wxThread {
public:
  /**
   * Constructor for the thread.
   * @param routemapoverlay Reference to the parent RouteMapOverlay object.
   */
  RouteMapOverlayThread(RouteMapOverlay& routemapoverlay);

  /**
   * Thread entry point that performs the route calculation.
   * @return Thread exit code.
   */
  void* Entry();

private:
  /** Reference to the parent RouteMapOverlay object. */
  RouteMapOverlay& m_RouteMapOverlay;
};

/**
 * The central class for weather routing calculation, visualization, and
 * analysis.
 *
 * RouteMapOverlay extends the core RouteMap calculation engine with rendering
 * capabilities and user interaction features. It serves as a bridge between the
 * mathematical weather routing algorithms and the visual presentation of routes
 * to the user.
 *
 * This class handles multiple complex tasks:
 *
 * 1. Route Computation:
 *    - Spawns and manages background threads to calculate optimal sailing
 * routes
 *    - Interfaces with weather data (GRIB files and/or climatology)
 *    - Implements isochrone propagation algorithms considering wind, currents,
 * and obstacles
 *    - Handles routing constraints (wind, waves, land avoidance, etc.)
 *
 * 2. Visualization:
 *    - Renders calculated routes on the OpenCPN chart display
 *    - Draws weather data visualization (wind barbs, currents)
 *    - Manages color-coding of routes based on data source or sailing
 * conditions
 *    - Provides visual feedback on cursor interaction with routes
 *
 * 3. Route Analysis:
 *    - Provides statistical information about routes (speed, distance, wind
 * exposure)
 *    - Tracks sailing maneuvers (tacks, jibes) and comfort levels
 *    - Extracts route data for plotting and reporting
 *
 * 4. User Interface:
 *    - Responds to cursor movement over calculated routes
 *    - Provides data for position-specific information display
 *    - Manages interactions with route editing features
 *
 * The class maintains multiple data structures for route representation,
 * including isochrones (representing equal-time contours), position lists
 * (representing specific points along routes), and visualization caches (for
 * efficient rendering).
 *
 * Thread safety is managed through mutex locks, ensuring the computational
 * threads don't corrupt data while it's being accessed for display or analysis.
 *
 * @see RouteMap The base class providing core routing algorithms
 * @see WeatherRoute The UI representation of routes calculated by this class
 * @see WeatherRouting The main UI controller that manages multiple
 * RouteMapOverlays
 */
class RouteMapOverlay : public RouteMap {
  friend class RouteMapOverlayThread;

public:
  /**
   * Information types available for route analysis.
   */
  enum RouteInfoType {
    DISTANCE,           //!< Total distance of the route
    AVGSPEED,           //!< Average speed through water
    MAXSPEED,           //!< Maximum speed through water
    AVGSPEEDGROUND,     //!< Average speed over ground
    MAXSPEEDGROUND,     //!< Maximum speed over ground
    AVGWIND,            //!< Average wind speed
    MAXWIND,            //!< Maximum wind speed
    MAXWINDGUST,        //!< Maximum wind gust
    AVGCURRENT,         //!< Average current speed
    MAXCURRENT,         //!< Maximum current speed
    AVGSWELL,           //!< Average swell height
    MAXSWELL,           //!< Maximum swell height
    PERCENTAGE_UPWIND,  //!< Percentage of time sailing upwind
    PORT_STARBOARD,     //!< Percentage of time on port tack
    TACKS,              //!< Number of tacks performed
    JIBES,              //!< Number of jibes performed
    SAIL_PLAN_CHANGES,  //!< Number of sail changes performed
    COMFORT             //!< Sailing comfort level
  };

  /**
   * Default constructor.
   * Initializes a new RouteMapOverlay with default values.
   */
  RouteMapOverlay();

  /**
   * Destructor.
   * Cleans up resources and stops any running threads.
   */
  ~RouteMapOverlay();

  /**
   * Updates the cursor position on the route map.
   * @param lat Latitude of the cursor position.
   * @param lon Longitude of the cursor position.
   * @return True if the cursor position changed, false otherwise.
   */
  bool SetCursorLatLon(double lat, double lon);

  /**
   * Renders the route map overlay on the viewport.
   * @param time Current time for boat position rendering.
   * @param settingsdialog Reference to settings dialog for display options.
   * @param dc Device context for drawing.
   * @param vp ViewPort for coordinate transformations.
   * @param justendroute If true, only renders the end route.
   * @param positionOnRoute Optional position to mark on the route.
   */
  void Render(wxDateTime time, SettingsDialog& settingsdialog, piDC& dc,
              PlugIn_ViewPort& vp, bool justendroute,
              RoutePoint* positionOnRoute = nullptr);

  /**
   * Gets a color representing a sailing comfort level.
   * @param level Comfort level (1-3).
   * @return Color corresponding to the comfort level.
   */
  static wxColour sailingConditionColor(int level);

  /**
   * Gets a text description of a sailing comfort level.
   * @param level Comfort level (1-3).
   * @return Text description of the comfort level.
   */
  static wxString sailingConditionText(int level);

  /**
   * Renders wind barbs across the map.
   * @param dc Device context for drawing.
   * @param vp ViewPort for coordinate transformations.
   */
  void RenderWindBarbs(piDC& dc, PlugIn_ViewPort& vp);

  /**
   * Renders current arrows across the map.
   * @param dc Device context for drawing.
   * @param vp ViewPort for coordinate transformations.
   */
  void RenderCurrent(piDC& dc, PlugIn_ViewPort& vp);

  /**
   * Gets the latitude and longitude bounds of the route map.
   * @param latmin Output parameter for minimum latitude.
   * @param latmax Output parameter for maximum latitude.
   * @param lonmin Output parameter for minimum longitude.
   * @param lonmax Output parameter for maximum longitude.
   */
  void GetLLBounds(double& latmin, double& latmax, double& lonmin,
                   double& lonmax);

  /**
   * Requests grib data for a specific time.
   * @param time Time for which to request grib data.
   */
  static void RequestGrib(wxDateTime time, const wxString& requestToken);

  /**
   * Gets plot data for either the cursor route or destination route.
   * @param cursor_route If true, gets data for cursor route, otherwise for
   * destination route.
   * @return Reference to a list of plot data points.
   */
  std::list<PlotData>& GetPlotData(bool cursor_route = false);

  /**
   * Returns the parent chain ending at the frontier position closest to the
   * configured destination.  This is intended for post-computation scout
   * prewarm hints when a scout made progress but did not reach its target.
   * Call only after the route worker has stopped.
   */
  std::vector<std::pair<double, double>> GetClosestFrontierGeometry();

  /**
   * Return every parent edge retained by the reduced/thinned scout
   * isochrones.  This is a prewarm hint, not a chart-safety decision.
   * Call only after the route worker has stopped.
   */
  std::vector<RouteMapFrontierSegment> GetRetainedFrontierSegments();

  /**
   * Gets specific route information based on type.
   * @param type Type of information to retrieve.
   * @param cursor_route If true, gets info for cursor route, otherwise for
   * destination route.
   * @return The requested route information value.
   */
  double RouteInfo(enum RouteInfoType type, bool cursor_route = false);

  /**
   * Counts the number of cyclone track crossings.
   * @param months Optional array to count crossings by month.
   * @return Number of cyclone crossings, or -1 if cyclone data is unavailable.
   */
  int Cyclones(int* months);
  weather_routing::CycloneAssessmentRoute SnapshotCycloneAssessment();

  /**
   * Gets the destination position.
   * @return Pointer to the destination position.
   */
  Position* GetDestination() { return destination_position; }

  /**
   * Checks if the route has been updated.
   * @return True if the route has been updated since last check.
   */
  bool Updated();

  /**
   * Updates the cursor position based on cached lat/lon.
   * Updates the internal cursor position state.
   */
  void UpdateCursorPosition();

  /**
   * Updates the destination position.
   * Calculates the closest reachable position to the destination.
   */
  void UpdateDestination();

  /**
   * Builds a bounded reverse reachability diagnostic when forward propagation
   * collapses before reaching the destination.  This does not change route
   * completion state; it only records/logs whether recent forward frontiers
   * appear connectable to a destination-side reachable funnel.
   */
  bool AnalyzeReverseReachabilityForFrontierCollapse(const wxString& trigger);

  /**
   * Validates the reconstructed destination route against land constraints.
   *
   * This is a final safety net after propagation/direct-to-destination checks.
   */
  bool ValidateDestinationRouteLand(RouteMapConfiguration& configuration);

  /**
   * Validates the exact plotted destination route geometry against land
   * constraints. This catches display/apply paths which use plot data rather
   * than walking only the raw destination parent chain.
   */
  bool ValidatePlottedDestinationRouteLand(
      RouteMapConfiguration& configuration,
      const std::chrono::steady_clock::time_point* deadline = nullptr);
  bool DisplayValidationPending() const { return !!m_DisplayValidation; }

  /**
   * Gets the end time of the route.
   * @return The calculated end time.
   */
  wxDateTime EndTime() { return m_EndTime; }

  /**
   * Clears all route data.
   * Resets the route map to its initial state.
   */
  virtual void Clear();
  bool HasComputedResults();

  /**
   * Locks the route map for thread-safe access.
   */
  virtual void Lock() { routemutex.Lock(); }

  /**
   * Unlocks the route map after thread-safe access.
   */
  virtual void Unlock() { routemutex.Unlock(); }

  /**
   * Checks if the calculation thread is still running.
   * @return True if the thread is running.
   */
  bool Running() {
    return m_Thread && (m_Thread->IsAlive() || m_bUpdatingDestination.load());
  }

  /**
   * Starts the route calculation thread.
   * @param error Output parameter for error messages.
   * @return True if the thread started successfully.
   */
  bool Start(wxString& error);
  void InstallModernNativeResult(
      const supercpn::weather_routing::RoutingResult& result);
  void SetModernNativeProgress(
      const supercpn::weather_routing::RoutingProgressUpdate& progress,
      std::uint64_t generation, const wxString& engineLabel = wxString());
  bool GetModernNativeProgress(wxString& stage, wxString& detail);
  void RecordEngineOutcome(const wxString& engine,
      const supercpn::weather_routing::RoutingResult& result,
      std::uint64_t previewPhase, std::uint64_t generation);
  wxString EngineOutcomeText();
  wxString DiagnosticReportText(const wxString& scheduledStatus = {});
  std::uint64_t ModernProgressGeneration() const {
    return m_ModernProgress.Read().generation;
  }
  std::uint64_t NextModernPreviewPhase() { return ++m_LivePreviewPhase; }
  std::uint64_t ModernPreviewGeneration() const { return m_LivePreview.Read().generation; }
  void SetModernPreview(std::shared_ptr<const supercpn::weather_routing::RoutingPreview>,
                        std::uint64_t, supercpn::weather_routing::GeoPoint destination);
  void FinishModernPreviewPhase(std::uint64_t phase);
  bool WantsModernPreview() const { return m_LivePreviewWanted.load(std::memory_order_relaxed); }
  void RequestModernPreview(bool value) { m_LivePreviewWanted.store(value, std::memory_order_relaxed); }
  bool ConsumeModernPreview();
  void RenderModernPreview(SettingsDialog&, piDC&, PlugIn_ViewPort&, bool);
  bool UsesModernNativeResult() const { return m_UsesModernNativeResult; }
  bool UsesEstimatedPolarPerformance();
  const wxString& ModernNativeCoverageNotes() const { return m_ModernNativeCoverageNotes; }
  bool HasUnknownWaveHeights() const { return m_ModernNativeMissingWaves; }
  bool HasEstimatedWaveHeights() const { return m_ModernNativeEstimatedWaves; }
  bool HasAnchoringWaits() const { return m_ModernNativeAnchoringWaits; }
  bool HasModernNativeCoastalEndpointLeeway() const {
    return m_ModernNativeCoastalEndpointLeeway;
  }
  std::shared_ptr<std::atomic_bool> ComfortStopFlag() const { return m_ComfortStop; }
  void AdmitRoutingWorker(
      std::shared_ptr<weather_routing::RoutingWorkerBudget> budget,
      weather_routing::RoutingWorkerBudget::Slot slot, unsigned methodLimit,
      bool additionalHelpers = false) {
    m_RoutingWorkerBudget = std::move(budget);
    m_RoutingWorkerSlot = std::move(slot);
    m_ParallelMethodLimit = methodLimit;
    m_AdditionalCalculationHelpers = additionalHelpers;
  }
  void ReleaseRoutingWorker() {
    m_RoutingWorkerSlot.reset();
    m_RoutingWorkerBudget.reset();
    m_ParallelMethodLimit = 0;
  }
  unsigned ParallelMethodLimit() const { return m_ParallelMethodLimit; }
  bool AdditionalCalculationHelpersEnabled() const { return m_AdditionalCalculationHelpers; }
  std::optional<weather_routing::RoutingWorkerBudget::Slot> TryAdmitMethodWorker() {
    return m_RoutingWorkerBudget ? m_RoutingWorkerBudget->TryAcquire() : std::nullopt;
  }
  weather_routing::RetainedRouteCandidate PublishCandidate(
      weather_routing::RetainedRouteCandidate candidate);
  std::vector<weather_routing::RetainedRouteCandidate> ComparisonCandidates();
  void SetRestoredRoutingConfiguration(const RouteMapConfiguration& config);
  bool HasPreviousCalculationCandidates();
  bool ValidatedRouteNeedsRefresh() { return m_ValidatedRouteChanged.exchange(false); }
  bool ExploringMethods() const { return m_ExploringMethods.load(); }
  void SetExploringMethods(bool active) { m_ExploringMethods.store(active); }
  void StopComfortExploration() { m_ComfortStop->store(true); }
  bool ExploringComfort() const { return m_ExploringComfort.load(); }
  void SetExploringComfort(bool active) { m_ExploringComfort.store(active); }
  void SetRetainedCandidates(std::vector<weather_routing::RetainedRouteCandidate> candidates);
  std::vector<weather_routing::RetainedRouteCandidate> RetainedCandidates();
  bool InstallRetainedCandidate(
      const weather_routing::RetainedRouteCandidate& candidate);
  bool SelectRetainedCandidate(const std::string& id);
  void SetPartialCandidates(std::vector<weather_routing::RetainedRouteCandidate> candidates);
  std::vector<weather_routing::RetainedRouteCandidate> PartialCandidates();
  bool SelectPartialCandidate(const std::string& id);
  bool HasSelectedPartial();
  void RenderPartialRoute(piDC&, PlugIn_ViewPort&);
  void RenderIncompleteSearchRoute(piDC&, PlugIn_ViewPort&);
  std::string SelectedRetainedCandidateId() {
    if (Running()) return {};
    Lock();
    const auto id = m_SelectedRetainedCandidateId;
    Unlock();
    return id;
  }

  /**
   * Deletes the calculation thread.
   * Waits for thread completion before deleting.
   */
  void DeleteThread();  // like Stop(), but waits until the thread is deleted

  /**
   * Gets the last cursor position.
   * @return Pointer to the last cursor position.
   */
  Position* GetLastCursorPosition() { return last_cursor_position; }

  /**
   * Gets the time at the last cursor position.
   * @return Time at the last cursor position.
   */
  wxDateTime GetLastCursorTime() { return m_cursor_time; }

  /**
   * Gets the closest route position to a given cursor latitude and longitude.
   * @param cursorLat Cursor latitude.
   * @param cursorLon Cursor longitude.
   * @param posData Output parameter for position data.
   * @return Pointer to the closest route position.
   */
  Position* getClosestRoutePositionFromCursor(double cursorLat,
                                              double cursorLon,
                                              PlotData& posData);

  /** Flag indicating if the overlay needs to be updated. */
  bool m_UpdateOverlay;

  /** Flag indicating if the end route should be visible. */
  // Master visibility for all chart output, including selection previews.
  bool m_bEndRouteVisible;

  /**
   * Performs route analysis on a predefined route.
   * @param proute Pointer to the route to analyze.
   */
  void RouteAnalysis(PlugIn_Route* proute);

  /**
   * Calculates the sailing comfort level for a given plot position.
   * @param plot The plot data to analyze.
   * @return Comfort level (1-3).
   */
  int sailingConditionLevel(const PlotData& plot) const;

private:
  /**
   * Renders an alternate route.
   * @param r Pointer to the route to render.
   * @param each_parent If true, renders each parent.
   * @param dc Device context for drawing.
   * @param vp ViewPort for coordinate transformations.
   */
  void RenderAlternateRoute(IsoRoute* r, bool each_parent, piDC& dc,
                            PlugIn_ViewPort& vp);

  /**
   * Renders a single isochron route.
   * @param r Pointer to the route to render.
   * @param time The currently selected time in the GRIB timeline.
   * @param grib_color Color for grib-based segments.
   * @param climatology_color Color for climatology-based segments.
   * @param dc Device context for drawing.
   * @param vp ViewPort for coordinate transformations.
   */
  void RenderIsoRoute(IsoRoute* r, wxDateTime time, wxColour& grib_color,
                      wxColour& climatology_color, piDC& dc,
                      PlugIn_ViewPort& vp);

  /**
   * Renders markers at points where the polar changes.
   * @param cursor_route If true, renders for cursor route, otherwise for
   * destination route.
   * @param dc Device context for drawing.
   * @param vp ViewPort for coordinate transformations.
   */
  void RenderPolarChangeMarks(bool cursor_route, piDC& dc, PlugIn_ViewPort& vp);

  /**
   * Renders the boat position on the course at a given time.
   * @param cursor_route If true, renders for cursor route, otherwise for
   * destination route.
   * @param time Time at which to render the boat.
   * @param dc Device context for drawing.
   * @param vp ViewPort for coordinate transformations.
   */
  void RenderBoatOnCourse(bool cursor_route, wxDateTime time, piDC& dc,
                          PlugIn_ViewPort& vp);

  /**
   * Renders the calculated course.
   * @param cursor_route If true, renders cursor route, otherwise destination
   * route.
   * @param dc Device context for drawing.
   * @param vp ViewPort for coordinate transformations.
   * @param comfortRoute If true, colors the route by sailing comfort.
   */
  void RenderCourse(bool cursor_route, piDC& dc, PlugIn_ViewPort& vp,
                    bool comfortRoute = false);

  /**
   * Renders wind barbs along the route.
   * @param dc Device context for drawing.
   * @param vp ViewPort for coordinate transformations.
   * @param lineWidth Width of the wind barb lines.
   * @param apparentWind If true, shows apparent wind, otherwise true wind.
   */
  void RenderWindBarbsOnRoute(piDC& dc, PlugIn_ViewPort& vp, int lineWidth,
                              bool apparentWind);

  /**
   * Checks if the route calculation should be aborted.
   * @return True if the calculation should be aborted.
   */
  virtual bool TestAbort() { return Finished(); }

  /** Pointer to the calculation thread. */
  RouteMapOverlayThread* m_Thread;

  std::unique_ptr<weather_routing::PlottedRouteValidation> m_DisplayValidation;
  bool m_UsesModernNativeResult{false};
  bool m_ModernNativeCoastalEndpointLeeway{false};
  bool m_ModernNativeEstimatedPolar{false};
  bool m_ModernNativeMissingWaves{false};
  bool m_ModernNativeEstimatedWaves{false};
  bool m_ModernNativeAnchoringWaits{false};
  wxString m_ModernNativeCoverageNotes;
  std::shared_ptr<std::atomic_bool> m_ComfortStop{std::make_shared<std::atomic_bool>(false)};
  std::atomic_bool m_ExploringComfort{false};
  std::vector<weather_routing::RetainedRouteCandidate> m_RetainedCandidates;
  bool m_PreviousCalculationCandidates{false};
  std::string m_SelectedRetainedCandidateId;
  std::vector<weather_routing::RetainedRouteCandidate> m_PartialCandidates;
  std::string m_SelectedPartialCandidateId;
  std::vector<Position*> m_ModernRoutePositions;
  std::vector<Position*> m_ModernCursorRoutePositions;
  std::vector<ModernIsochroneLayer> m_ModernIsochrones;
  std::size_t m_ModernCursorLayer{std::numeric_limits<std::size_t>::max()};
  std::size_t m_ModernCursorTrace{std::numeric_limits<std::size_t>::max()};
  std::shared_ptr<weather_routing::RoutingWorkerBudget> m_RoutingWorkerBudget;
  std::optional<weather_routing::RoutingWorkerBudget::Slot> m_RoutingWorkerSlot;
  unsigned m_ParallelMethodLimit{};
  bool m_AdditionalCalculationHelpers{false};
  using LivePreview = std::shared_ptr<const supercpn::weather_routing::RoutingPreview>;
  LivePreview m_IncompleteSearchRoute;
  double m_IncompleteSearchRemainingNm{std::numeric_limits<double>::infinity()};
  std::map<std::uint64_t, std::pair<LivePreview, double>> m_ClosestSearchPreviews;
  wxString m_EngineOutcomes;
  std::vector<weather_routing::RetainedRouteCandidate> m_LiveCandidates;
  std::string m_SelectedLiveCandidateId;
  std::atomic<bool> m_ValidatedRouteChanged{false};
  std::atomic<bool> m_ExploringMethods{false};
  weather_routing::RoutingProgressState<LivePreview> m_LivePreview;
  std::atomic<bool> m_LivePreviewWanted{false};
  std::atomic<std::uint64_t> m_LivePreviewPhase{0};
  std::atomic<unsigned> m_LivePreviewPublished{0}, m_LivePreviewRendered{0};
  std::atomic<unsigned> m_LivePreviewDrawCalls{0};
  std::atomic<std::uint64_t> m_LivePreviewDrawUs{0}, m_LivePreviewMaxDrawUs{0};
  std::uint64_t m_LivePreviewSequence{};
  std::vector<LivePreview> m_LivePreviewFrames;
  struct ProgressText { wxString stage, detail; };
  weather_routing::RoutingProgressState<ProgressText> m_ModernProgress;

  std::atomic<bool> m_bUpdatingDestination;

  struct ReverseSegmentFeasibility {
    bool feasible;
    double dt;
    double heading;
    int data_mask;
    wxString failure_reason;

    ReverseSegmentFeasibility()
        : feasible(false), dt(NAN), heading(NAN), data_mask(0) {}
  };

  ReverseSegmentFeasibility CanSailSegment(Position* start, double end_lat,
                                           double end_lon,
                                           IsoChron* start_isochron,
                                           const wxDateTime& target_time,
                                           RouteMapConfiguration configuration);
  bool TryReverseReachabilityRecovery(RouteMapConfiguration& configuration,
                                      int isochrons_considered);

  struct ReverseReachabilityDebugPoint {
    double lat;
    double lon;
    int layer;
    bool connected;

    ReverseReachabilityDebugPoint()
        : lat(NAN), lon(NAN), layer(0), connected(false) {}
    ReverseReachabilityDebugPoint(double latitude, double longitude,
                                  int layer_index, bool is_connected)
        : lat(latitude),
          lon(longitude),
          layer(layer_index),
          connected(is_connected) {}
  };

  void RenderReverseReachabilityDiagnostics(piDC& dc, PlugIn_ViewPort& vp);
  std::vector<ReverseReachabilityDebugPoint> m_reverseReachabilityDebugPoints;

  /** Mutex for thread-safe access to route data. */
  wxMutex routemutex;

  struct DestinationUpdateGuard {
    explicit DestinationUpdateGuard(RouteMapOverlay& overlay)
        : m_overlay(overlay) {
      m_overlay.m_bUpdatingDestination.store(true);
    }
    ~DestinationUpdateGuard() { m_overlay.m_bUpdatingDestination.store(false); }
    RouteMapOverlay& m_overlay;
  };

  /**
   * Sets the point color based on position data.
   * @param dc Device context for drawing.
   * @param p Position to get the color for.
   */
  void SetPointColor(piDC& dc, Position* p);

  /**
   * Draws a line between two route points.
   * @param p1 First point.
   * @param p2 Second point.
   * @param dc Device context for drawing.
   * @param vp ViewPort for coordinate transformations.
   */
  void DrawLine(RoutePoint* p1, RoutePoint* p2, piDC& dc, PlugIn_ViewPort& vp);

  /**
   * Draws a line between two route points with color gradation.
   * @param p1 First point.
   * @param color1 Color for the first point.
   * @param p2 Second point.
   * @param color2 Color for the second point.
   * @param dc Device context for drawing.
   * @param vp ViewPort for coordinate transformations.
   */
  void DrawLine(RoutePoint* p1, wxColour& color1, RoutePoint* p2,
                wxColour& color2, piDC& dc, PlugIn_ViewPort& vp);

  /** Last cursor latitude. */
  double last_cursor_lat;

  /** Last cursor longitude. */
  double last_cursor_lon;

  /**
   * Position on the route closest to where the user's cursor is hovering.
   *
   * This variable tracks which position on the computed route is nearest to the
   * current cursor location on the chart. It's used to display
   * position-specific data in the Cursor Position dialog and for visual
   * highlighting on the chart.
   *
   * @see UpdateCursorPositionDialog() For updating the UI with this position's
   * data
   */
  Position* last_cursor_position;

  /**
   * The final computed position that exactly matches the destination
   * coordinates.
   *
   * This position is created and set only when route propagation successfully
   * reaches the exact destination point. If the route calculation reaches the
   * area but can't precisely hit the destination (due to land barriers, etc.),
   * this will remain null while last_destination_position will be set to the
   * closest reachable position.
   *
   * @see UpdateDestination() Where this is set upon successful route completion
   */
  Position* destination_position;

  /**
   * Best position reached toward the destination during route calculation.
   *
   * This stores either:
   * 1. The exact destination position (destination_position) if reached
   * successfully
   * 2. The closest calculated position to the destination if exact arrival
   * isn't possible
   *
   * It's always set regardless of whether the exact destination is reached,
   * making it the reliable reference for the route's endpoint in the UI and
   * reporting functions.
   *
   * @see UpdateDestination() For the logic determining which position to use
   */
  Position* last_destination_position;

  /**
   * The timestamp when the cursor position is at the given point on the route.
   *
   * When the user hovers over a point on the calculated route, this variable
   * stores the projected time when the vessel would reach that specific
   * position according to the route calculation. This time value is used in the
   * CursorPositionDialog to display temporal information alongside spatial
   * coordinates.
   *
   * This time is retrieved from the RouteMapOverlay during cursor interaction
   * via the GetLastCursorTime() method and is updated whenever the cursor moves
   * to a different position on the route.
   *
   * The value is only valid when last_cursor_position is non-null, indicating
   * that the cursor is currently over a valid position on the route.
   */
  wxDateTime m_cursor_time;

  /** End time of the route. */
  wxDateTime m_EndTime;

  /** Flag indicating if the route has been updated. */
  bool m_bUpdated;

  /** Display list for OpenGL rendering. */
  int m_overlaylist;

  /** Projection type for the current display list. */
  int m_overlaylist_projection;

  /** Flag indicating if destination plot data should be cleared. Should be
   * volatile. */
  bool clear_destination_plotdata;

  /** Plot data for the destination route. */
  std::list<PlotData> last_destination_plotdata;

  /** Plot data for the cursor route. */
  std::list<PlotData> last_cursor_plotdata;

  /** Line buffer for wind barb caching. */
  LineBuffer wind_barb_cache;

  /** Scale factor for wind barb cache. */
  double wind_barb_cache_scale;

  /** Original size of the origin list when the wind barb cache was created. */
  size_t wind_barb_cache_origin_size;

  /** Projection type for the wind barb cache. */
  int wind_barb_cache_projection;

  /** Line buffer for wind barbs along the route. */
  LineBuffer wind_barb_route_cache;

  /** Line buffer for climatology-sourced wind barbs along the route. */
  LineBuffer climatology_wind_barb_route_cache;

  /** Current sailing comfort level. */
  int m_sailingComfort;

  /** Line buffer for current arrow caching. */
  LineBuffer current_cache;

  /** Scale factor for current cache. */
  double current_cache_scale;

  /** Original size of the origin list when the current cache was created. */
  size_t current_cache_origin_size;

  /** Projection type for the current cache. */
  int current_cache_projection;
};

#endif
