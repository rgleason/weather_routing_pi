# ---------------------------------------------------------------------------
# Author:      Sean d'Epagnier
# License: GPL v3+   License:  wxWidgets
# ---------------------------------------------------------------------------
# -   Copyright (C) 2010 by Sean d'Epagnier                              *
# -   License:     GPLv3+
# - This program is free software; you can redistribute it and/or modify  *
# - it under the terms of the GNU General Public License as published by  *
# - the Free Software Foundation; either version 2 of the License, or     *
# - (at your option) any later version.                                   *
# - *
# - This program is distributed in the hope that it will be useful,       *
# - but WITHOUT ANY WARRANTY; without even the implied warranty of        *
# - MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
# - GNU General Public License for more details.                          *
# - *
# - You should have received a copy of the GNU General Public License     *
# - along with this program; if not, write to the                         *
# - xxxxxxxxxxxxxxxxxxxxxxxxxxxxxx,                                       *
# - xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx                                       *
# -----------------------------------------------------------------------------
# Frontend2 Author: Jon Gough Testplugin(TP) v1.0.341.0 30/04/2025 DD/MM/YYYY
# format buildCI:yes useODAPI:no validateJSON:no
# ---------------------------------------------------------------------------
## -- When changing this file do NOT change the order of the sections.    -- ##
## -- Make changes only between the section blocks identified             -- ##
## -- The whole configuration process relies on this sequence for success.-- ##
##
## -- Modify section below to include all the details for your plugin.    -- ##

set(CMLOC "CMakeLists: ")

# Option to enable/disable testing
option(OCPN_BUILD_TEST "Build plugin tests" OFF)
set(_xweather_identity_default OFF)
if("$ENV{CIRCLE_PROJECT_REPONAME}" STREQUAL "xweather_routing_pi" OR
   "$ENV{GITHUB_REPOSITORY}" MATCHES "/xweather_routing_pi$")
  set(_xweather_identity_default ON)
endif()
option(WEATHER_ROUTING_XWEATHER_IDENTITY
       "Build the separately installable xWeatherRouting variant"
       ${_xweather_identity_default})
unset(_xweather_identity_default)
set(WEATHER_ROUTING_EXPECTED_WX_VERSION "" CACHE STRING
    "Require this exact wxWidgets version when building a pinned host package")

# define minimum cmake version
cmake_minimum_required(VERSION 3.10)
if(COMMAND cmake_policy)
  if (POLICY CMP0043)
    cmake_policy(SET CMP0043 NEW)
  endif (POLICY CMP0043)
  cmake_policy(SET CMP0048 NEW)
  if (POLICY CMP0068)
    cmake_policy(SET CMP0068 NEW)
  endif (POLICY CMP0068)
  if (POLICY CMP0076)
    cmake_policy(SET CMP0076 NEW)
  endif (POLICY CMP0076)
  if (POLICY CMP0077)
    cmake_policy(SET CMP0077 NEW)
  endif (POLICY CMP0077)
  if (POLICY CMP0079)
    cmake_policy(SET CMP0079 NEW)
  endif (POLICY CMP0079)
  if (POLICY CMP0175)
    cmake_policy(SET CMP0175 NEW)
  endif (POLICY CMP0175)
  if (POLICY CMP0177)
    cmake_policy(SET CMP0177 NEW)
  endif (POLICY CMP0177)
endif (COMMAND cmake_policy)

# set for vscode/vscodium
set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)

# define plugin name, owner and versions
if(WEATHER_ROUTING_XWEATHER_IDENTITY)
  set(VERBOSE_NAME "xWeatherRouting")
  set(COMMON_NAME "xWeatherRouting")
  set(TITLE_NAME "xweatherrouting")
  set(PACKAGE "xweather_routing_pi")
else()
  set(VERBOSE_NAME "WeatherRouting")
  set(COMMON_NAME "WeatherRouting")  # Search "getcommonname"in <plugin_pi>.cpp
  set(TITLE_NAME "weatherrouting")
  set(PACKAGE "weather_routing_pi")
endif()
set(PACKAGE_CONTACT "Sean d'Epagnier; Weather Routing Plugin Team")
set(SHORT_DESCRIPTION
    "Ten routing methods, including Wayfinder and opt-in Cowboy.")
set(LONG_DESCRIPTION
    "1.50.7 lets Automatic read-only GRIB access share larger decoded forecasts when memory permits. If sharing falls back to the timeline service because of size, the report gives the required memory and the available allowance. 1.50.6 adds bounded Wayfinder retries for shoreline-checked harbour exits and coastal turns. Wayfinder retries from an actual sailing state, keeps the configured shore margin, and validates the complete track. A local harbour exception can relax only the default 120-degree Max Diverted Course until the track rejoins its permitted sector. 1.50.5 improves Wayfinder recovery on offshore routes through narrow straits, keeps valid waypoints when a saved position is malformed, and keeps the route configuration dialog on screen. 1.50.4 helps Wayfinder stop revisiting stalled approaches in climatology and search for an independent path around shoreline barriers. 1.50.3 keeps new routes on forecast wind while the GRIB wind forecast is valid unless coverage-gap fallback is enabled in Advanced settings. Route reports distinguish climatology in forecast gaps from climatology after the forecast ends. Route comparison shows the wind coverage used by each validated candidate. 1.50.2 adds bounded Wayfinder recovery for difficult coastal and offshore approaches, including windward finishes. Wayfinder keeps its independent route validation. 1.50.1 reports rejected Wayfinder arrivals and retries with more varied approaches when it cannot validate a candidate. 1.50.0 adds opt-in read-only GRIB forecast access and an automatic or custom memory allowance in Advanced settings. Compatible xGRIB versions can share one loaded forecast across routing workers. The existing timeline service is used when sharing is unavailable. 1.49.0 updates Quick to recover from repeated failures while replaying an early leg and reject local track crossings. Wayfinder uses connected-water and forecast guidance in a time-layer search. On first use, every engine except Cowboy is enabled for Auto and All. 1.48.7 uses the 120-degree default Max Diverted Course in starter routes and for configurations without a saved angle. Restore routing defaults displays its angle labels consistently on Windows. Cowboy can retry a sail-only track after a failed validation at the switch from GRIB wind to Climatology. 1.48.6 shows the live dashed search preview alongside the solid validated route while routing methods continue. A finished search clears its dashed preview, and final results clear all temporary tracks. 1.48.5 adds Restore routing defaults to route setup, with Basic, Advanced and Both scopes and a preview before applying. Boats, polars, weather and safety settings are preserved. Validated candidates remain available for comparison and export as previous calculations until the next run. 1.48.4 improves Standard coastal routes with Automatic adaptive settings. If a validated route doubles back, Standard replays its earlier legs and uses connected water to guide a bounded retry. It keeps the original route unless the retry passes the same safety checks, arrives earlier and makes fewer reversals. 1.48.3 shows the outcome of each routing engine and keeps validated candidates visible, comparable and exportable during a calculation. Incomplete search previews show their remaining distance. 1.48.2 adds connected-water recovery and a finer final approach when Alternative stalls near a coastal destination. It keeps the earlier validated arrival and shows search time and recent approach progress. It enables all nine current engines in Auto and All on first use, remembers each list independently, and reports a potentially blocked coastal departure before engine search and shows confirmed GRIB expiry while routing when the reader supplies the forecast end. It enables Optimize Tacking in Quick and adds a bounded Newton search pass to Alternative for offshore routes. Alternative re-sails suggested tracks with time-varying weather and retains the fastest independently validated arrival. 1.47.2 places the passage duration limit inside Advanced Engine settings and reports course limits when diagnosing a blocked coastal departure. 1.47.1 applies the passage motoring setting to Cowboy and validates sailing and motor legs with the shared routing rules. 1.47.0 adds Cowboy as an optional contour search with explicit arrival and independent chronological validation. Cowboy runs last when selected in Auto or All. Corridor checks weather-guided approaches on long passages and keeps the fastest validated arrival. 1.46.2 restores a usable height when opening a collapsed Weather Routing Table. 1.46.1 makes the passage duration limit optional and reports if the search reaches it. 1.46.0 adds connected-water departure guidance and validated coastal recovery to Professional, Quick2 and Atlas for departure-time routing. The original methods are available individually as Professional_old, Quick2_old and Atlas_old. Saved settings and Auto and All selections use the updated methods. 1.45.2 gives Corridor more time to retry blocked offshore arrivals within its existing search and safety limits. 1.45.1 adds a bounded Corridor retry for approaches blocked by land. The retry uses a reverse shoreline map to guide the approach and validates the resulting route forward. 1.45.0 adds Corridor as an optional routing method with bounded coastal recovery and offshore weather refinement. Fresh profiles enable Meridian and the six established methods in Auto and All, with Corridor available to select. 1.44.3 fixes optional High and Full shoreline downloads on a fresh profile and explains forecast-wind coverage failures using confirmed end times when available. 1.44.2 restores Cumulative Map and Cumulative - Calms through the legacy isochrone engine. 1.44.1 checks weather throughout tack, gybe, sail-change and propulsion-change time penalties during final validation and includes that time in weather-source and wave-coverage totals. Validation remains bounded by its sample allowance. 1.44.0 adds the opt-in Meridian planner, a separate bounded lazy best-first search with hierarchical coastline guidance, a full-circle heading fan, fine coastal steps and reserved refinement. It leaves the six existing solver implementations and default selections unchanged. All routing methods now apply the complete requested GSHHG shore buffer, retaining bounded endpoint access. Copy diagnostic report refreshes live progress and records configured versus effective nominal steps. Forecast preflight improvements are retained; production decoding is supplied by GRIB or xGRIB. Weather Routing 1.42.0 reduces repeated memory allocations during weather and land checks. Endpoint preflight checks every routing mode before search and preserves coastal leeway for water endpoints inside the shore margin. It shows the installed open-water starting layer and its coverage. It includes bounded parallel search evaluations, concurrent shoreline queries, shared weather preparation and optional isolated chart-tile helpers with detailed final validation. It offers opt-in parallel routing methods, faster chart preparation and shared forecast lookahead. Historical cyclone reports run only on request, with background processing, cancellation and cached results. Corrected Climatology 2.0.3 is required for historical-track assessment and cyclone avoidance. Weather requests wake the service promptly. Routing reports preserve method timings, known work counters and sampled progress on cancellation. Optional automatic adaptive settings choose nominal numerical inputs on calculation-local copies and retain manual values. Route details retain setup errors, coverage warnings, actual fallback use and every engine attempt. Copy a diagnostic report for support without finding logs. Successful routes identify climatology, assumed zero current, missing or estimated waves, endpoint clearance and anchoring assumptions. The boat editor keeps the polar list and its add, edit, remove and reorder controls visible. A separate Wind range page applies low- and high-wind handling to the selected polar, preserving multiple-polars boats, crossover selection and saved XML settings. Desktop tabs and the Android touch page selector provide the same settings. Failed All searches can retain bounded independently replayed prefixes for inspection. Partial results show their actual endpoint and remaining straight-line distance; they do not imply destination arrival or enable completed-passage exports. Live chart progress shows bounded search fronts and a provisional explored path while visible routes are calculating. Previews are labelled as unvalidated and do not change route acceptance. Motoring follows the configured STW threshold: when the best usable sailing performance is below it, motor-only routing can use headings outside sailing-angle limits, including directly into wind. Sailing, motor-sailing and stronger-wind motoring retain those limits; other safety checks still apply. Consistent route visibility: the eye hides all route overlays even when selected, and hidden computations stay hidden at completion. Clear computed results releases courses, contours and result data while preserving route settings for recomputation. Departure optimisation can show only the selected departure, all departures or a manually chosen subset, with matching chart and eye state and no recomputation. Improved optional chart-awareness performance with a compatible enhanced host; stock OpenCPN retains ordinary weather routing and GSHHG land avoidance. Check existing OpenCPN routes for charted land, drying areas, hazards, clearance and optional minimum depth without altering their waypoints. A per-leg report and chart markers distinguish hazards from unavailable coverage or depth; cancellation produces a partial report and route or chart changes invalidate results. Chart checks require a compatible host. Basic routing offers Auto and All (slow), with individual engines and independent Auto/All membership in Advanced. The Atlas engine adds continuous physical connection solving, adaptive spatial decisions and time-dependent weather guidance with independent route validation. The order is Quick, Quick2, Wayfinder, Corridor, Meridian, Atlas, Standard, Alternative, Professional and Cowboy, skipping unchecked engines. When enabled and applicable, Quick3 recovery follows the selected Quick or Quick2 searches. Explicit saved engine memberships are preserved. Serial Auto stops at the first validated route. Parallel Auto can overlap Quick and Quick2 and retain a better route delivered within ten seconds. All compares every selected method. Quick2 is an independent bounded CPU frontier search using the shared motion kernel, original safety providers and authoritative replay; no GPU is required. A bounded extra-search allowance is shared across retained candidates. Optional fastest/comfort alternatives also work with individual engines and Auto, with saved percentage and seconds limits. A retained-route comparison table and slider balance passage time against discomfort exposure while preserving the worst known leg. Wind-only ranking is enabled by default and remembered. Extra comfort limits never reduce the ordinary engines' budgets; All initially selects the earliest validated arrival. Quick uses hardened contour routing with independent chronological validation. Standard provides bounded adaptive search; Professional preserves validated incumbents, uses unrestricted and focused native recovery as appropriate, and enforces the requested arrival horizon. All support plugin-managed GSHHG shorelines; optional chart-backed safety requires a compatible host.")

set(VERSION_MAJOR "1")
set(VERSION_MINOR "50")
set(VERSION_PATCH "7")
set(VERSION_TWEAK "0")
# Keep all five approved source archives for verification and regression tests.
# Packages ship only Crude, Low and Intermediate; High and Full are optional
# checksum-verified downloads shared by both plugin identities.
set(_shoreline_archives
  "poly-c-2.3.7.dat.gz|933d111ff352c8b505181e6a2d2888c093222fcccd5f3b455bfbb6f1df217891"
  "poly-l-2.3.7.dat.gz|51a1ae4874df513f25447d26740221d4b2a984fabbce9d3f84b29b2e25ff4ab9"
  "poly-i-2.3.7.dat.gz|9de2a76bed06711443466c7832798784b45e5a54c752a7c260ee50de00bf0a5e"
  "poly-h-2.3.7.dat.gz|065a10f49c72426cb295ddb076e1d54a1f985d75a759c552a0a93c3d4e1cf71a"
  "poly-f-2.3.7.dat.gz|a36cb8c4fda7d56cfd851d92ed70a315d0a2ff81e10e99e8a0141ce9dc4e6d60"
)
foreach(_archive IN LISTS _shoreline_archives)
  string(REPLACE "|" ";" _parts "${_archive}")
  list(GET _parts 0 _file)
  list(GET _parts 1 _expected)
  file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/data/shoreline/${_file}" _actual)
  if(NOT _actual STREQUAL _expected)
    message(FATAL_ERROR "Bundled GSHHG data is missing or corrupt: ${_file}")
  endif()
endforeach()
unset(_shoreline_archives)
set(VERSION_DATE "09/12/2026") # DD/MM/YYYY format
set(OCPN_MIN_VERSION "ov511")

set(OCPN_API_VERSION_MAJOR "1")
set(OCPN_API_VERSION_MINOR "21")
# Header selection is independent of the minimum host API. Both builds retain
# the opencpn_plugin_121 base class and advertise API 1.21 to older hosts.
set(_wr_api_headers "1.21")
if(DEFINED ENV{WEATHER_ROUTING_API_HEADER_VERSION})
  set(_wr_api_headers "$ENV{WEATHER_ROUTING_API_HEADER_VERSION}")
endif()
set(WEATHER_ROUTING_API_HEADER_VERSION "${_wr_api_headers}" CACHE STRING
    "Stock OpenCPN headers used for compatibility validation: 1.21 or 1.22")
set_property(CACHE WEATHER_ROUTING_API_HEADER_VERSION PROPERTY STRINGS "1.21" "1.22")
if(NOT WEATHER_ROUTING_API_HEADER_VERSION MATCHES "^1\\.(21|22)$")
  message(FATAL_ERROR "WEATHER_ROUTING_API_HEADER_VERSION must be 1.21 or 1.22")
endif()
string(REGEX REPLACE "^1\\." "" WEATHER_ROUTING_API_HEADER_MINOR
       "${WEATHER_ROUTING_API_HEADER_VERSION}")
unset(_wr_api_headers)
set(TP_COMMENT "  * Release using CI")

set(PARENT "opencpn")

#Use to set up a local webserver with git installed.
#Default is github.com. Now set in pluginconfigure.cmake
#set(GIT_REPOSITORY_SERVER "github.com")

## Cloudsmith upload repository suffix for each catalog
set(PROD "prod")   #Standard Repos
set(BETA "beta")   #Standard Repos
set(ALPHA "alpha") #Standard Repos

# Set if  Cloudsmith Base Repository name does not match your Git Repository name.
#set (CLOUDSMITH_BASE_REPOSITORY "${GIT_REPOSITORY_NAME}")
#set (CLOUDSMITH_BASE_REPOSITORY "opencpn-plugins")  # Ricks's customization
set(CLOUDSMITH_BASE_REPOSITORY "weather-routing")
if(WEATHER_ROUTING_XWEATHER_IDENTITY)
  set(PLUGIN_GIT_REPOSITORY "pob220/xweather_routing_pi")
else()
  set(PLUGIN_GIT_REPOSITORY "pob220/weather_routing_pi")
endif()

# Keep validation independent of the OpenCPN publishing repositories.  Alpha
# publication remains a separate, explicitly approved later step.
set(CLOUDSMITH_USER "opencpn")

set(XML_INFO_URL "https://github.com/${PLUGIN_GIT_REPOSITORY}")
set(XML_SUMMARY ${SHORT_DESCRIPTION})
set(XML_DESCRIPTION ${LONG_DESCRIPTION})

## ----- Modify section above to include all the details for your plugin ------- ##
## ----- Modify section below if there are special requirements for the plugin --##

option(PLUGIN_USE_SVG "Use SVG graphics" ON)
option(WEATHER_ROUTING_STANDALONE_API
       "Build against the vendored stock OpenCPN API even inside an OpenCPN source tree"
       OFF)
# Retain the preview build switch as a temporary source-build compatibility
# alias. New automation should use WEATHER_ROUTING_STANDALONE_API.
option(XWEATHER_ROUTING_STANDALONE_API
       "Deprecated alias for WEATHER_ROUTING_STANDALONE_API" OFF)
if(XWEATHER_ROUTING_STANDALONE_API)
  set(WEATHER_ROUTING_STANDALONE_API ON)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Use local version of GLU library requires libs/glu directory
# set(USE_LOCAL_GLU FALSE)
# Prefer libGL.so to libOpenGL.so, see CMP0072
set(OpenGL_GL_PREFERENCE "LEGACY")   #not operational
# For Weatherfax this must be set ON or it fails to compile
option(USE_GL "Enable OpenGL support" ON)
message(STATUS "${CMLOC}USE_GL: ${USE_GL}")

if ("${CMAKE_BUILD_TYPE}" STREQUAL "")
  set(CMAKE_BUILD_TYPE
      "Release"
      CACHE STRING "Choose the type of build" FORCE
  )
endif ("${CMAKE_BUILD_TYPE}" STREQUAL "")
set_property(
  CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS "" "Debug" "Release" "RelWithDebInfo"
                                  "MinSizeRel"
)
message(STATUS "${CMLOC}Build type: ${CMAKE_BUILD_TYPE}")

# ----- Statements below used to setup standard variables required by the CMAKE---##
# ----- process -- Do not remove -##

project(${PACKAGE})

# MSVC otherwise reports the historical 199711L value for __cplusplus even
# when /std:c++20 is active.  Frontend2's bundled JsonCpp uses __cplusplus to
# choose unique_ptr rather than the removed auto_ptr, and plugin code uses the
# same feature-test contract.
if(MSVC)
  add_compile_options(/Zc:__cplusplus)
endif()

set(CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

##========================================================

include("PluginSetup")

##========================================================
## ----- Above sets up standard variables required by CMAKE - Do not remove -----##
## ----- Modify section below if there are special requirements for the plugin --##

set(CMAKE_VERBOSE_MAKEFILE "Activate verbose mode for make files" ON)

option(Plugin_CXX11 "Use c++11" OFF)

## ----- Modify section above if there are special requirements for the plugin --##
## ----- Do not change next section - needed to configure build process ---------##
##===========================================================

include("PluginConfigure")

if(PLUGIN_USE_SVG)
  add_compile_definitions(PLUGIN_USE_SVG)
endif()

##===========================================================
## ----- Do not change section above - needed to configure build process --------##
## ----- Change below to match project requirements for source, headers, etc. ---##

add_definitions(-DUSE_S57)

## ---- Sources and Headers  - Add your project SET(SRCS and SET(HDRS  etc..


SET(SRCS
            src/ShorelineDataset.cpp
            src/ShorelineManager.cpp
            src/AppendOnlyCache.cpp
            src/ChartSafetyCache.cpp
            src/ClimatologyCompatibility.cpp
            src/PluginWaypointLists.cpp
            src/ChartSafetyAtlas.cpp
            src/ChartHazardEvaluator.cpp
            src/ChartSafetyHost.cpp
            src/OffshoreHazards.cpp
            src/RouteSafetyCheck.cpp
            src/RouteSafetyDialog.cpp
            src/OceanPrewarmPolicy.cpp
            src/ReachabilityPrewarmPolicy.cpp
            src/ExternalPlanningProvider.cpp
            src/AddressSpaceMonitor.cpp
            src/SystemMemory.cpp
            src/GribTimelineFrameCache.cpp
            src/weather_routing_pi.cpp
            src/WeatherRouting.cpp
            src/SunCalculator.cpp
            src/TimeZoneDisplay.cpp
            src/ConfigurationDialog.cpp
            src/SettingsDialog.cpp
            src/PlotDialog.cpp
            src/BoatDialog.cpp
            src/StatisticsDialog.cpp
            src/ReportDialog.cpp
            src/CycloneAssessment.cpp
            src/RouteDiagnostics.cpp
            src/QuickCompletion.cpp
            src/FilterRoutesDialog.cpp
            src/ConfigurationBatchDialog.cpp
            src/EditPolarDialog.cpp
            src/AboutDialog.cpp
            src/ConstraintChecker.cpp
            src/ClimatologyThreadGuard.cpp
            src/Polar.cpp
            src/Boat.cpp
            src/RouteMap.cpp
            src/RouteMapOverlay.cpp
            src/RouteWaypointExtractor.cpp
            src/RouteWaypointValidation.cpp
            src/MultiLegRouteOutput.cpp
            src/RouteSimplifier.cpp
            src/StabilityRouteAdapter.cpp
            src/StabilityCorridorLifecycle.cpp
            src/RoutingTablePanel.cpp
            src/RouteComparisonDialog.cpp
            src/Utilities.cpp
            src/LineBufferOverlay.cpp
            src/PolygonRegion.cpp
            src/WeatherRoutingUI.cpp
            src/icons.cpp
            src/zuFile.cpp
            src/georef.cpp
            src/cutil.cpp
            src/GribRecord.cpp
            src/navobj_util.cpp
            src/WeatherDataProvider.cpp
            src/RoutePoint.cpp
            src/Position.cpp
            src/IsoRoute.cpp
            src/headless/HeadlessRouteRunner.cpp
            src/headless/RouteLifecycleContract.cpp
            src/DepartureChartDisplay.cpp
            src/headless/RoutingScenarioJson.cpp
            src/engine/StabilityCorridorCalculator.cpp
            vendor/weather-routing-engine/src/ArrivalPlanner.cpp
            vendor/weather-routing-engine/src/Geometry.cpp
            vendor/weather-routing-engine/src/Providers.cpp
            vendor/weather-routing-engine/src/Polar.cpp
            vendor/weather-routing-engine/src/EnvironmentResolver.cpp
            vendor/weather-routing-engine/src/Engine.cpp
            vendor/weather-routing-engine/src/QuickEngine.cpp
            vendor/weather-routing-engine/src/AlternativeEngine.cpp
            src/engine/adaptive/Quick2.cpp
            src/engine/meridian/Engine.cpp
            src/engine/corridor/Engine.cpp
            src/engine/wayfinder/Wayfinder.cpp
            src/engine/adaptive/StandardRecovery.cpp
            vendor/quick2-routing-engine/src/Engine.cpp
            vendor/atlas-routing-engine/src/Engine.cpp
            vendor/original-routing-engine/src/Engine.cpp
            vendor/original-routing-engine/src/Contour.cpp
            # Pinned Cowboy 1.15.45.9 proposer, revision 64ca7af0655c32ed4005973cee9ae7993c220efd.
            vendor/cowboy/src/RouteMap.cpp
            vendor/cowboy/src/IsoRoute.cpp
            vendor/cowboy/src/Position.cpp
            vendor/cowboy/src/RoutePoint.cpp
            vendor/cowboy/src/ConstraintChecker.cpp
            vendor/cowboy/src/WeatherDataProvider.cpp
            vendor/cowboy/src/Boat.cpp
            vendor/cowboy/src/Polar.cpp
            vendor/cowboy/src/PolygonRegion.cpp
            vendor/cowboy/src/Utilities.cpp
            vendor/cowboy/src/GribRecord.cpp
            vendor/cowboy/src/SunCalculator.cpp
            vendor/weather-routing-engine/src/Validator.cpp
            vendor/weather-routing-engine/src/Ensemble.cpp
            src/engine/native/Cowboy.cpp
            src/engine/native/OpenCpnAdapter.cpp
)

if(QT_ANDROID)
  list(APPEND SRCS src/AndroidWeatherRouting.cpp)
endif()

SET (HDRS
            include/AppendOnlyCache.h
            include/ChartSafetyCache.h
            include/ChartHazardEvaluator.h
            include/ChartSafetyHost.h
            include/OffshoreHazards.h
            include/RouteSafetyCheck.h
            include/RouteSafetyDialog.h
            include/headless/HeadlessRouteMonitor.h
            include/OptionalChartSafetyApi.h
            include/OceanPrewarmPolicy.h
            include/ReachabilityPrewarmPolicy.h
            include/ExternalPlanningProvider.h
            include/ProcessAddressSpace.h
            include/GribTimelineCachePolicy.h
            include/SystemMemory.h
            include/DeviceMemoryPolicy.h
            include/DirectLegCourseSolver.h
            include/RoutingTimePersistence.h
            include/WeatherRoutingBrowser.h
            include/WeatherRoutingFileDialog.h
            include/WeatherRoutingMessageDialog.h
            include/WeatherRoutingProgressDialog.h
            include/GribTimelineFrameCache.h
            include/AddressSpaceMonitor.h
            include/ChartSafetyDefaults.h
            include/ClimatologyThreadGuard.h
            include/weather_routing_pi.h
            include/WeatherRouting.h
            include/SunCalculator.h
            include/ConfigurationDialog.h
            include/SettingsDialog.h
            include/PlotDialog.h
            include/BoatDialog.h
            include/StatisticsDialog.h
            include/ReportDialog.h
            include/FilterRoutesDialog.h
            include/ConfigurationBatchDialog.h
            include/ConstraintChecker.h
            include/MultiLegRouteOutput.h
            include/RouteSimplifier.h
            include/StabilityRouteAdapter.h
            include/StabilityCorridorLifecycle.h
            include/EditPolarDialog.h
            include/AboutDialog.h
            include/Polar.h
            include/Boat.h
            include/ChartSafetyAtlas.h
            include/RouteMap.h
            include/RouteMapOverlay.h
            include/RouteComfort.h
            include/RetainedRouteCandidate.h
            include/RouteComparisonDialog.h
            include/DepartureScheduler.h
            include/RoutingQualityPolicy.h
            include/RoutingFootprint.h
            include/RouteWaypointExtractor.h
            include/RouteWaypointValidation.h
            include/RoutingTablePanel.h
            include/Utilities.h
            include/LineBufferOverlay.h
            include/PolygonRegion.h
            include/WeatherRoutingUI.h
            include/icons.h
            include/zuFile.h
            include/georef.h
            include/cutil.h
            include/GribRecord.h
            include/navobj_util.h
            include/WeatherDataProvider.h
            include/RoutePoint.h
            include/Position.h
            include/IsoRoute.h
            include/weather_routing_engine/RoutingDiagnostics.h
            include/weather_routing_engine/RoutingResult.h
            include/weather_routing_engine/RoutingScenario.h
            include/weather_routing_engine/StabilityCorridor.h
            vendor/weather-routing-engine/include/supercpn/weather_routing/Types.h
            vendor/weather-routing-engine/include/supercpn/weather_routing/ArrivalPlanner.h
            vendor/weather-routing-engine/include/supercpn/weather_routing/Providers.h
            vendor/weather-routing-engine/include/supercpn/weather_routing/Engine.h
            vendor/weather-routing-engine/src/RoutingInternal.h
            include/ModernNativeRoute.h
            src/headless/HeadlessRouteRunner.h
            src/headless/RoutingScenarioJson.h
)


## ----- Section above - Add your project SET(SRCS and SET(HDRS  etc.-------##
## ----- If using JSON validation in plugin section below is needed --------##

# Do not need Json Schema Validation

## ----- If using JSON validation in plugin section above is needed --------##


##=============================================================
## Change as required to collect all the set( headers and SRCS
## This add_library  can be used in conditionals below.
##=============================================================

set(SRC ${SRCS} ${HDRS} )

##=============================================================
## Modify/configure 'Include' Directories below for the Plugin
##=============================================================

include_directories(BEFORE
  vendor/quick2-routing-engine/include
  vendor/atlas-routing-engine/include
  vendor/original-routing-engine/include
  vendor/weather-routing-engine/src
  ${PROJECT_SOURCE_DIR}/vendor/weather-routing-engine/include
  ${PROJECT_SOURCE_DIR}/include
  ${PROJECT_SOURCE_DIR}/src)

## Change target_sources to match your project needs.
##==============================================================

target_sources(${PACKAGE_NAME} PUBLIC ${SRC} )

# Installed packages resolve their assets through OpenCPN's plugin data path.
# An in-tree developer build has no installed weather_routing_pi data
# directory, so give that build an explicit source-only fallback.
if(NOT CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
  target_compile_definitions(${PACKAGE_NAME} PRIVATE
    WEATHER_ROUTING_SOURCE_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
endif()

if(CMAKE_DL_LIBS)
  target_link_libraries(${PACKAGE_NAME} PRIVATE ${CMAKE_DL_LIBS})
endif()


if (NOT OCPN_FLATPAK_CONFIG)
  # Build environment not available when flatpak is being configured so
  # following statements will not work
  message(STATUS "${CMLOC}Adding target link libraries to ${PACKAGE_NAME}")

  if (WIN32)
    add_subdirectory(opencpn-libs/WindowsHeaders)
    target_link_libraries(${PACKAGE_NAME} PRIVATE windows::headers)
  endif (WIN32)

  if(NOT OCPN_IN_TREE_SOURCE_DIR)
    get_filename_component(OCPN_IN_TREE_SOURCE_DIR
      "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
  endif()
  if (NOT WEATHER_ROUTING_STANDALONE_API
      AND EXISTS "${OCPN_IN_TREE_SOURCE_DIR}/include/ocpn_plugin.h")
    add_library(OCPN_API_LOCAL INTERFACE)
    add_library(ocpn::api ALIAS OCPN_API_LOCAL)
    target_include_directories(OCPN_API_LOCAL INTERFACE
      "${OCPN_IN_TREE_SOURCE_DIR}/include")
  elseif (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/opencpn-libs/api-${WEATHER_ROUTING_API_HEADER_MINOR}/CMakeLists.txt")
    if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8)
      if(NOT EXISTS "${WEATHER_ROUTING_WINDOWS_IMPORT_LIBRARY}")
        message(FATAL_ERROR "Windows x64 requires WEATHER_ROUTING_WINDOWS_IMPORT_LIBRARY from the matching AMD64 host")
      endif()
      add_library(OCPN_API_LOCAL INTERFACE)
      add_library(ocpn::api ALIAS OCPN_API_LOCAL)
      target_include_directories(OCPN_API_LOCAL INTERFACE
        "${CMAKE_CURRENT_SOURCE_DIR}/opencpn-libs/api-${WEATHER_ROUTING_API_HEADER_MINOR}")
      target_link_libraries(OCPN_API_LOCAL INTERFACE
        "${WEATHER_ROUTING_WINDOWS_IMPORT_LIBRARY}")
      target_compile_definitions(OCPN_API_LOCAL INTERFACE UNICODE)
    else()
      add_subdirectory(opencpn-libs/api-${WEATHER_ROUTING_API_HEADER_MINOR})
    endif()
    # The enhanced chart-safety service is optional and resolved dynamically.
    # Stock API headers intentionally do not declare its ABI-only structures,
    # so make the plugin-local declarations available to every target in this
    # directory, including the standalone regression tests.
    add_compile_definitions(
      WEATHER_ROUTING_DECLARE_OPTIONAL_CHART_SAFETY_ABI=1)
  elseif (EXISTS "${CMAKE_SOURCE_DIR}/include/ocpn_plugin.h")
    add_library(OCPN_API_LOCAL INTERFACE)
    add_library(ocpn::api ALIAS OCPN_API_LOCAL)
    target_include_directories(OCPN_API_LOCAL INTERFACE "${CMAKE_SOURCE_DIR}/include")
  else ()
    message(FATAL_ERROR "Missing opencpn-libs/api-${OCPN_API_VERSION_MINOR}")
  endif ()
  target_link_libraries(${PACKAGE_NAME} PRIVATE ocpn::api)

  add_subdirectory(opencpn-libs/tinyxml)
  target_link_libraries(${PACKAGE_NAME} PRIVATE ocpn::tinyxml)

  add_subdirectory(opencpn-libs/odapi)
  target_link_libraries(${PACKAGE_NAME} PRIVATE ocpn::odapi)

  add_subdirectory(opencpn-libs/jsonlib)
  target_link_libraries(${PACKAGE_NAME} PRIVATE ocpn::jsonlib)

  add_subdirectory(opencpn-libs/plugin_dc)
  include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/SoftwareDrawingContext.cmake")
  wr_guard_software_drawing_context()
  if(TARGET _DC_UTILS AND TARGET wx::core)
    target_link_libraries(_DC_UTILS PRIVATE wx::core)
  endif()
  target_link_libraries(${PACKAGE_NAME} PRIVATE ocpn::plugin-dc)

  add_subdirectory(opencpn-libs/pugixml)
  target_link_libraries(${PACKAGE_NAME} PRIVATE ocpn::pugixml)

  # @todo Why would this not be required on UNIX?  
  # @todo@ On macos the build fails without it, and macos is UNIX
  # @todo See https://cmake.org/cmake/help/latest/variable/UNIX.html
  
  add_subdirectory(opencpn-libs/bzip2)
  target_link_libraries(${PACKAGE_NAME} PRIVATE ocpn::bzip2)

  if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    if(NOT EXISTS "${WEATHER_ROUTING_WINDOWS_ZLIB_LIBRARY}")
      message(FATAL_ERROR "Windows x64 requires WEATHER_ROUTING_WINDOWS_ZLIB_LIBRARY from the matching AMD64 SDK")
    endif()
    add_library(WR_ZLIB INTERFACE)
    add_library(ocpn::zlib ALIAS WR_ZLIB)
    target_include_directories(WR_ZLIB INTERFACE
      "${CMAKE_CURRENT_SOURCE_DIR}/opencpn-libs/zlib/include")
    target_link_libraries(WR_ZLIB INTERFACE "${WEATHER_ROUTING_WINDOWS_ZLIB_LIBRARY}")
  else()
    add_subdirectory(opencpn-libs/zlib)
  endif()
  target_link_libraries(${PACKAGE_NAME} PRIVATE ocpn::zlib)

  add_subdirectory(opencpn-libs/libtess2)
  target_link_libraries(${PACKAGE_NAME} PRIVATE ocpn::libtess2)

endif(NOT OCPN_FLATPAK_CONFIG)

add_definitions(-DTIXML_USE_STL)

##
## ----- If using JSON validation section below is needed ---------------##
##

# Do not need Json Schema Validation


##------- Change below to match project requirements --------------

# Needed for android builds
if (QT_ANDROID)
  include_directories(BEFORE ${qt_android_include})
  target_link_options(${PACKAGE_NAME} PRIVATE
    "-Wl,-z,max-page-size=16384" "-Wl,-z,common-page-size=16384")
endif (QT_ANDROID)

## Needed for all builds Do not change - needed to build app -------------##
##===============================================================

include("PluginInstall")
include("PluginLocalization")
include("PluginPackage")

##================================================================
## Diagnostics
##================================================================

message(STATUS "${CMLOC}include directories: ")
get_property(
  dirs
  DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
  PROPERTY INCLUDE_DIRECTORIES
)
foreach (dir ${dirs})
  message(STATUS "${CMLOC}dir='${dir}'")
endforeach ()

# Add the test directory if testing is enabled
if(OCPN_BUILD_TEST)
    message(STATUS "Building with tests enabled")
    enable_testing()
    if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8)
      # Fail early on DLL/STL boundary problems before the full plugin build.
      add_library(wr_wx_sdk_link_probe SHARED
        test/WindowsWxSdkLinkProbe.cpp
        src/TimeZoneDisplay.cpp src/PluginWaypointLists.cpp src/cutil.cpp)
      target_include_directories(wr_wx_sdk_link_probe PRIVATE include)
      target_compile_features(wr_wx_sdk_link_probe PRIVATE cxx_std_20)
      target_link_libraries(wr_wx_sdk_link_probe PRIVATE
        ocpn::api wx::base wx::core wx::net wx::xml wx::html wx::adv wx::aui)
    endif()
    add_subdirectory(test)
endif()
