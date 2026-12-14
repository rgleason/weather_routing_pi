/***************************************************************************
 * Copyright (C) 2026 OpenCPN contributors
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation; either version 2 of the License, or (at your option)
 * any later version.
 ***************************************************************************/

#include "ChartSafetyHost.h"
#include "ChartLongitude.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include <json/json.h>
#include <wx/ffile.h>
#include <wx/filename.h>
#include <wx/log.h>
#include <wx/app.h>
#include <wx/utils.h>
#include <wx/thread.h>

#include "ChartHazardEvaluator.h"
#include "ChartSafetyCache.h"
#include "georef.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace {

void* ResolveHostSymbol(const char* name) {
#ifdef _WIN32
  HMODULE process = GetModuleHandle(nullptr);
  return process ? reinterpret_cast<void*>(GetProcAddress(process, name))
                 : nullptr;
#else
  return dlsym(RTLD_DEFAULT, name);
#endif
}

template <typename T>
T Resolve(const char* name) {
  return reinterpret_cast<T>(ResolveHostSymbol(name));
}

using RegisterFn = bool (*)(
    const PlugInSegmentSafetyTileCacheCallbacks*);
using IdentityFn = bool (*)(char*, int);
using CheckFn = bool (*)(double, double, double, double,
                         const PlugInSegmentSafetyOptions*,
                         PlugInSegmentSafetyResult*);
using QueueHelperTilesFn = int (*)(const long*, const long*, int, int);
using HelperTilePendingFn = bool (*)(long,long);
using RawTilesFn = bool (*)(const long*, const long*, int, int,
                            PlugInSegmentSafetyResult*);
using OpenWaterFn = bool (*)(long, long, const PlugInSegmentSafetyOptions*);
using ImportOpenWaterLayerFn = bool (*)(const char*, bool (*)(void*, int, int),
                                        void*, char*, int);
using RemoveOpenWaterLayerFn = bool (*)();
using SnapshotFn = bool (*)(double, double, double, double, int, int,
                            const PlugInSegmentSafetyOptions*,
                            PlugInSegmentSafetyResult*);
using ServiceFn = bool (*)(int, int,
                           PlugInSegmentSafetyRequestServiceResult*);
using MaskDeliveryProtectionFn = bool (*)();
using ReleaseFn = void (*)();
using SetPersistentFn = bool (*)(int);
using SavePersistentFn = bool (*)();
using ClearPersistentFn = bool (*)();
using ChartInfoCountFn = int (*)();
using ChartInfoFn = bool (*)(int, PlugInSegmentSafetyChartInfoV1*);
using CoverageTilesFn = bool (*)(const int*, int, double, long*, long*, int,
                                 int*, int*);

bool g_additional_helpers_enabled = false;
unsigned g_additional_helper_limit = 0;

struct HostFunctions {
  RegisterFn register_cache{nullptr};
  IdentityFn get_identity{nullptr};
  CheckFn check{nullptr};
  RawTilesFn raw_tiles{nullptr};
  QueueHelperTilesFn queue_helpers{nullptr};
  HelperTilePendingFn helper_pending{nullptr};
  OpenWaterFn open_water{nullptr};
  ImportOpenWaterLayerFn import_open_water_layer{nullptr};
  RemoveOpenWaterLayerFn remove_open_water_layer{nullptr};
  SnapshotFn snapshot{nullptr};
  ServiceFn service{nullptr};
  bool protects_requested_masks{false};
  ReleaseFn release{nullptr};
  SetPersistentFn set_persistent{nullptr};
  SavePersistentFn save_persistent{nullptr};
  ClearPersistentFn clear_persistent{nullptr};
  ChartInfoCountFn chart_info_count{nullptr};
  ChartInfoFn chart_info{nullptr};
  CoverageTilesFn coverage_tiles{nullptr};
  bool available{false};
  bool registered{false};
};

HostFunctions g_host;
weather_routing::ChartSafetyCache* g_cache = nullptr;
std::unique_ptr<weather_routing::ChartHazardEvaluator> g_evaluator;
std::atomic<const std::atomic_bool*> g_prewarm_cancellation{nullptr};
std::atomic<const std::atomic_bool*> g_interactive_prewarm_cancellation{
    nullptr};
std::atomic<std::int64_t> g_prewarm_deadline_ms{0};

bool ConfirmHostIdentity() {
  if (!g_cache || !g_host.get_identity) return false;
  char identity[4096] = {};
  if (!g_host.get_identity(identity, sizeof(identity)) || !identity[0])
    return false;
  g_cache->SetIdentity(identity);
  return true;
}

constexpr double kRawTileDegrees = 0.05;
constexpr double kRawResolutionDegrees = 0.00125;
constexpr int kRawCellsPerTile = 40;
constexpr double kPi = 3.14159265358979323846;

double NormalizeBearing(double bearing) {
  bearing = std::fmod(bearing, 360.0);
  return bearing < 0.0 ? bearing + 360.0 : bearing;
}

std::pair<long, long> TileAt(double lat, double lon) {
  return {static_cast<long>(std::floor(lat / kRawTileDegrees)),
          weather_routing::CanonicalChartLongitudeTile(
              static_cast<long>(std::floor(lon / kRawTileDegrees)))};
}

void AddTileHalo(long lat_tile, long lon_tile, int radius,
                 std::set<std::pair<long, long>>* tiles) {
  for (int dlat = -radius; dlat <= radius; ++dlat)
    for (int dlon = -radius; dlon <= radius; ++dlon)
      tiles->insert({lat_tile + dlat,
                     weather_routing::CanonicalChartLongitudeTile(lon_tile + dlon)});
}

void AddCorridorTiles(double lat1, double lon1, double lat2, double lon2,
                      double corridor_margin_nm,
                      std::set<std::pair<long, long>>* tiles) {
  if (!tiles || !std::isfinite(lat1) || !std::isfinite(lon1) ||
      !std::isfinite(lat2) || !std::isfinite(lon2))
    return;

  weather_routing::UnwrapChartSegment(lon1, lon2);
  double bearing = 0.0;
  double distance_nm = 0.0;
  ll_gc_ll_reverse(lat1, lon1, lat2, lon2, &bearing, &distance_nm);
  if (!std::isfinite(distance_nm) || distance_nm < 0.0) return;

  if (corridor_margin_nm <= 0.0) {
    long y = std::lround(lat1 / kRawResolutionDegrees);
    long x = std::lround(lon1 / kRawResolutionDegrees);
    const long y1 = std::lround(lat2 / kRawResolutionDegrees);
    const long x1 = std::lround(lon2 / kRawResolutionDegrees);
    const long dx = std::labs(x1 - x);
    const long dy = std::labs(y1 - y);
    const long sx = x < x1 ? 1 : -1;
    const long sy = y < y1 ? 1 : -1;
    long error = dx - dy;
    for (;;) {
      tiles->insert(TileAt(y * kRawResolutionDegrees,
                           x * kRawResolutionDegrees));
      if (x == x1 && y == y1) break;
      const long twice_error = 2 * error;
      if (twice_error > -dy) {
        error -= dy;
        x += sx;
      }
      if (twice_error < dx) {
        error += dx;
        y += sy;
      }
    }
    return;
  }

  const int samples = std::max(
      2, std::min(1024, static_cast<int>(std::ceil(distance_nm / 1.5)) + 1));
  const int offset_count =
      static_cast<int>(std::ceil(2.0 * corridor_margin_nm / 2.0));
  for (int offset_index = 0; offset_index <= offset_count; ++offset_index) {
    const double offset_nm =
        offset_count == 0
            ? 0.0
            : -corridor_margin_nm +
                  2.0 * corridor_margin_nm * offset_index / offset_count;
    for (int sample = 0; sample < samples; ++sample) {
      const double sample_distance =
          distance_nm * sample / static_cast<double>(samples - 1);
      double lat = lat1;
      double lon = lon1;
      if (sample_distance > 0.0)
        ll_gc_ll(lat1, lon1, bearing, sample_distance, &lat, &lon);
      if (std::abs(offset_nm) > 0.0) {
        double offset_lat = lat;
        double offset_lon = lon;
        ll_gc_ll(lat, lon,
                 NormalizeBearing(
                     bearing + (offset_nm < 0.0 ? -90.0 : 90.0)),
                 std::abs(offset_nm), &offset_lat, &offset_lon);
        lat = offset_lat;
        lon = offset_lon;
      }
      tiles->insert(TileAt(lat, lon));
    }
  }

  constexpr int kRadialBearings = 24;
  const int radial_steps =
      std::max(1, static_cast<int>(std::ceil(corridor_margin_nm / 2.0)));
  const double endpoint_lats[2] = {lat1, lat2};
  const double endpoint_lons[2] = {lon1, lon2};
  for (int endpoint = 0; endpoint < 2; ++endpoint) {
    for (int radial_step = 0; radial_step <= radial_steps; ++radial_step) {
      const double radius_nm =
          corridor_margin_nm * radial_step / radial_steps;
      for (int direction = 0; direction < kRadialBearings; ++direction) {
        double lat = endpoint_lats[endpoint];
        double lon = endpoint_lons[endpoint];
        if (radius_nm > 0.0)
          ll_gc_ll(endpoint_lats[endpoint], endpoint_lons[endpoint],
                   360.0 * direction / kRadialBearings, radius_nm, &lat,
                   &lon);
        tiles->insert(TileAt(lat, lon));
      }
    }
  }
}

double NormalizeLongitude(double longitude) {
  longitude = std::fmod(longitude + 180.0, 360.0);
  if (longitude < 0.0) longitude += 360.0;
  return longitude - 180.0;
}

using weather_routing::chart_safety_host::PrewarmOwner;

bool RequestRawTiles(const std::set<std::pair<long, long>>& raw_tiles,
                     const PlugInSegmentSafetyOptions* options,
                     PlugInSegmentSafetyResult* result,
                     const weather_routing::chart_safety_host::
                         PrewarmProgressCallback& progress,
                     bool allow_open_water = false,
                     PrewarmOwner owner = PrewarmOwner::Route) {
  if (raw_tiles.empty() || !options || !ConfirmHostIdentity()) return false;

  std::vector<long> lat_tiles;
  std::vector<long> lon_tiles;
  lat_tiles.reserve(raw_tiles.size());
  lon_tiles.reserve(raw_tiles.size());
  std::size_t cached_tiles = 0;
  for (const auto& tile : raw_tiles) {
    if (g_cache->EnsureResident(tile.first, tile.second,
                                options->check_depth != 0)) {
      ++cached_tiles;
      continue;
    }
    lat_tiles.push_back(tile.first);
    lon_tiles.push_back(tile.second);
  }
  // Mutable host chart extraction must stay on its calling GUI thread.
  // Bound each request to one tile so cancellation/deadlines are checked
  // between extractions, including ordinary headless preparation.
  constexpr std::size_t kExternalPrewarmBatchTiles = 1;
  PlugInSegmentSafetyResult totals = {};
  PlugInSegmentSafetyResult batch_result = {};
  std::size_t geometry_tiles = 0;
  const bool try_open_water = allow_open_water && g_host.open_water &&
                              options->check_land &&
                              !options->force_authoritative_fine_validation;
  const std::size_t requested_tiles = raw_tiles.size();
  if (progress) progress(cached_tiles, requested_tiles);
  // Certify the starting-layer shortcut before scheduling detailed work. A
  // bounded lookahead window gives helpers useful work while preserving the
  // one-tile cancellation/fallback cadence of older hosts and providers.
  const bool helpers = g_host.queue_helpers && g_host.helper_pending;
  std::vector<signed char> open_water_state(lat_tiles.size(), -1);
  for (std::size_t offset = 0; offset < lat_tiles.size();
       offset += kExternalPrewarmBatchTiles) {
    if (weather_routing::chart_safety_host::PrewarmCancellationRequested(owner))
      return false;
    const std::size_t count =
        std::min(kExternalPrewarmBatchTiles, lat_tiles.size() - offset);
    if (helpers) {
      std::vector<long> upcoming_lat, upcoming_lon;
      const auto last = std::min(lat_tiles.size(), offset+32);
      for (auto next=offset; next<last; ++next) {
        if (weather_routing::chart_safety_host::PrewarmCancellationRequested(owner)) return false;
        if (open_water_state[next] < 0) {
          open_water_state[next] = try_open_water &&
              g_host.open_water(lat_tiles[next],lon_tiles[next],options) ? 1 : 0;
          if (progress) progress(cached_tiles+offset, requested_tiles);
        }
        if (!open_water_state[next]) {
          upcoming_lat.push_back(lat_tiles[next]); upcoming_lon.push_back(lon_tiles[next]);
        }
      }
      if (!upcoming_lat.empty()) g_host.queue_helpers(upcoming_lat.data(),upcoming_lon.data(),
          static_cast<int>(upcoming_lat.size()), options->check_depth != 0 ? 1 : 0);
    }
    if ((helpers && open_water_state[offset] == 1) || (!helpers && try_open_water &&
        g_host.open_water(lat_tiles[offset], lon_tiles[offset], options))) {
      ++geometry_tiles;
      if (progress) progress(cached_tiles + offset + 1, requested_tiles);
      continue;
    }
    // Poll the small completion queue, rather than repeating full catalogue
    // confirmation and extraction while the worker is still busy. A declined
    // or failed helper naturally reaches the ordinary one-tile host path.
    while (helpers && g_host.helper_pending(lat_tiles[offset],lon_tiles[offset])) {
      if (weather_routing::chart_safety_host::PrewarmCancellationRequested(owner)) return false;
      if (progress) progress(cached_tiles+offset,requested_tiles);
      wxYieldIfNeeded(); wxMilliSleep(2);
    }
    if (weather_routing::chart_safety_host::PrewarmCancellationRequested(owner)) return false;
    batch_result = {}; batch_result.struct_size = sizeof(batch_result);
    if (!g_host.raw_tiles(lat_tiles.data()+offset,lon_tiles.data()+offset,
        static_cast<int>(count), options->check_depth != 0 ? 1 : 0, &batch_result)) return false;
    totals.prewarm_base_tiles_built += batch_result.prewarm_base_tiles_built;
    totals.prewarm_base_tiles_reused += batch_result.prewarm_base_tiles_reused;
    totals.prewarm_masks_built += batch_result.prewarm_masks_built;
    totals.prewarm_masks_reused += batch_result.prewarm_masks_reused;
    totals.prewarm_fine_tiles_avoided += batch_result.prewarm_fine_tiles_avoided;
    totals.grid_build_ms += batch_result.grid_build_ms;
    totals.grid_cells_total += batch_result.grid_cells_total;
    totals.grid_cells_land += batch_result.grid_cells_land;
    totals.grid_cells_water += batch_result.grid_cells_water;
    totals.grid_cells_drying += batch_result.grid_cells_drying;
    totals.grid_cells_unknown += batch_result.grid_cells_unknown;
    totals.water_tile_shortcuts += batch_result.water_tile_shortcuts;
    if (progress) progress(cached_tiles + offset + count, requested_tiles);
  }
  if (result) {
    *result = {};
    result->struct_size = sizeof(*result);
    result->status = PI_SEGMENT_SAFETY_SAFE;
    result->diagnostic_reason = PI_SEGMENT_SAFETY_DIAG_CHART_GEOMETRY_CLEAR;
    if (batch_result.struct_size) *result = batch_result;
    result->prewarm_base_tiles_built = totals.prewarm_base_tiles_built;
    result->prewarm_base_tiles_reused =
        totals.prewarm_base_tiles_reused + static_cast<int>(cached_tiles);
    result->prewarm_masks_built = totals.prewarm_masks_built;
    result->prewarm_masks_reused = totals.prewarm_masks_reused;
    result->prewarm_fine_tiles_avoided =
        totals.prewarm_fine_tiles_avoided + static_cast<int>(geometry_tiles);
    result->prewarm_requested_tiles = static_cast<int>(requested_tiles);
    result->grid_build_ms = totals.grid_build_ms;
    result->grid_cells_total = totals.grid_cells_total;
    result->grid_cells_land = totals.grid_cells_land;
    result->grid_cells_water = totals.grid_cells_water;
    result->grid_cells_drying = totals.grid_cells_drying;
    result->grid_cells_unknown = totals.grid_cells_unknown;
    result->water_tile_shortcuts = totals.water_tile_shortcuts;
  }
  if (geometry_tiles)
    wxLogMessage("WR_OPEN_WATER_PREWARM fine_tiles_avoided=%zu requested=%zu",
                 geometry_tiles, requested_tiles);
  return !weather_routing::chart_safety_host::PrewarmCancellationRequested(owner);
}

bool PrewarmRawTiles(
    const double* latitudes, const double* longitudes,
    const int* point_counts, int polyline_count, double corridor_margin_nm,
    int fine_tile_halo, const PlugInSegmentSafetyOptions* options,
    PlugInSegmentSafetyResult* result,
    const weather_routing::chart_safety_host::PrewarmProgressCallback&
        progress) {
  if (!g_host.available || !g_host.raw_tiles || !latitudes || !longitudes ||
      !point_counts || polyline_count <= 0 || !options)
    return false;

  std::set<std::pair<long, long>> route_tiles;
  int point_offset = 0;
  for (int polyline = 0; polyline < polyline_count; ++polyline) {
    const int count = point_counts[polyline];
    if (count < 0 || count > 1000000 - point_offset) return false;
    if (count == 1) {
      AddCorridorTiles(latitudes[point_offset], longitudes[point_offset],
                       latitudes[point_offset], longitudes[point_offset],
                       std::max(0.0, corridor_margin_nm), &route_tiles);
    } else {
      for (int point = 1; point < count; ++point)
        AddCorridorTiles(latitudes[point_offset + point - 1],
                         longitudes[point_offset + point - 1],
                         latitudes[point_offset + point],
                         longitudes[point_offset + point],
                         std::max(0.0, corridor_margin_nm), &route_tiles);
    }
    point_offset += count;
  }
  if (route_tiles.empty()) return false;

  fine_tile_halo = std::clamp(fine_tile_halo, 0, 8);
  if (fine_tile_halo > 0) {
    const auto exact = route_tiles;
    for (const auto& tile : exact)
      AddTileHalo(tile.first, tile.second, fine_tile_halo, &route_tiles);
  }

  std::set<std::pair<long, long>> raw_tiles;
  for (const auto& tile : route_tiles) {
    const double mid_lat =
        tile.first * kRawTileDegrees + kRawTileDegrees / 2.0;
    const double cell_nm =
        std::min(kRawResolutionDegrees * 60.0,
                 kRawResolutionDegrees * 60.0 *
                     std::max(0.1, std::abs(std::cos(mid_lat * kPi / 180.0))));
    int cell_halo =
        options->safety_margin_nm > 0.0
            ? static_cast<int>(std::ceil(options->safety_margin_nm /
                                         std::max(0.01, cell_nm)))
            : 0;
    cell_halo = std::min(cell_halo, 128);
    const int margin_tile_halo =
        (cell_halo + kRawCellsPerTile - 1) / kRawCellsPerTile;
    AddTileHalo(tile.first, tile.second, margin_tile_halo, &raw_tiles);
  }

  return RequestRawTiles(raw_tiles, options, result, progress, true);
}

}  // namespace

namespace weather_routing {
namespace chart_safety_host {
bool RunTileWorker(const wxString& directory) {
  const auto run = Resolve<bool (*)(const char*)>("PlugIn_RunSegmentSafetyTileWorker");
  return run && run(directory.ToUTF8().data());
}


namespace {
std::atomic<unsigned long long> dependency_revision{0};
void DependenciesChangedCallback(void*) {
  InvalidateDerivedMasks();
}
}  // namespace

bool Initialize(ChartSafetyCache* cache) {
  Shutdown();
  g_cache = cache;
  g_host.register_cache = Resolve<RegisterFn>(
      "PlugIn_RegisterSegmentSafetyTileCache");
  g_host.get_identity = Resolve<IdentityFn>(
      "PlugIn_GetSegmentSafetyChartIdentity");
  g_host.check = Resolve<CheckFn>("PlugIn_CheckSegmentSafety");
  g_host.raw_tiles = Resolve<RawTilesFn>(
      "PlugIn_PrewarmSegmentSafetyRawTiles");
  g_host.queue_helpers = Resolve<QueueHelperTilesFn>("PlugIn_QueueSegmentSafetyRawTileHelpers");
  g_host.helper_pending = Resolve<HelperTilePendingFn>("PlugIn_SegmentSafetyRawTileHelperPending");
  g_host.open_water = Resolve<OpenWaterFn>(
      "PlugIn_PrewarmSegmentSafetyOpenWater");
  g_host.import_open_water_layer = Resolve<ImportOpenWaterLayerFn>(
      "PlugIn_ImportSegmentSafetyOpenWaterLayer");
  g_host.remove_open_water_layer = Resolve<RemoveOpenWaterLayerFn>(
      "PlugIn_RemoveSegmentSafetyOpenWaterLayer");
  g_host.snapshot = Resolve<SnapshotFn>(
      "PlugIn_PrewarmSegmentSafetyHazardSnapshot");
  g_host.service = Resolve<ServiceFn>(
      "PlugIn_ServicePendingSegmentSafetyRequests");
  const auto protects_requested_masks = Resolve<MaskDeliveryProtectionFn>(
      "PlugIn_SegmentSafetyProtectsRequestedMasks");
  g_host.protects_requested_masks =
      protects_requested_masks && protects_requested_masks();
  g_host.release = Resolve<ReleaseFn>(
      "PlugIn_ReleaseSegmentSafetyRouteMaskPins");
  g_host.set_persistent = Resolve<SetPersistentFn>(
      "PlugIn_SetSegmentSafetyPersistentCacheEnabled");
  g_host.save_persistent = Resolve<SavePersistentFn>(
      "PlugIn_SaveSegmentSafetyPersistentCache");
  g_host.clear_persistent = Resolve<ClearPersistentFn>(
      "PlugIn_ClearSegmentSafetyPersistentCache");
  g_host.chart_info_count = Resolve<ChartInfoCountFn>(
      "PlugIn_GetSegmentSafetyChartInfoCount");
  g_host.chart_info = Resolve<ChartInfoFn>(
      "PlugIn_GetSegmentSafetyChartInfo");
  g_host.coverage_tiles = Resolve<CoverageTilesFn>(
      "PlugIn_GetSegmentSafetyChartCoverageTiles");

  g_host.available =
      cache && g_host.register_cache && g_host.get_identity && g_host.check &&
      g_host.raw_tiles && g_host.snapshot && g_host.service && g_host.release;
  if (!g_host.available) return false;

  PlugInSegmentSafetyTileCacheCallbacks callbacks = {};
  callbacks.struct_size = sizeof(callbacks);
  callbacks.context = cache;
  callbacks.lookup = &ChartSafetyCache::LookupCallback;
  callbacks.store = &ChartSafetyCache::StoreCallback;
  callbacks.identity_changed = [](void* context, const char* identity) {
    ChartSafetyCache::IdentityCallback(context, identity);
    // Detect even an A -> B -> A group change between timer callbacks.
    ++dependency_revision;
  };
  callbacks.dependencies_changed = &DependenciesChangedCallback;
  if (!g_host.register_cache(&callbacks)) {
    g_host.available = false;
    return false;
  }
  g_host.registered = true;
  if (const auto limit = Resolve<void (*)(int)>("PlugIn_SetSegmentSafetyHelperProcessLimit"))
    limit(static_cast<int>(g_additional_helper_limit));
  if (const auto enable = Resolve<void (*)(int)>("PlugIn_EnableSegmentSafetyTileHelpers"))
    enable(g_additional_helpers_enabled ? 1 : 0);

  // Registration immediately reports the core's current identity. Treat it
  // as provisional because later-loaded chart providers (notably o-charts)
  // are not necessarily registered yet. The first main-thread prewarm
  // confirms the post-load identity before persistent storage is touched.
  g_evaluator =
      std::make_unique<weather_routing::ChartHazardEvaluator>(*cache);
  return true;
}

void SetAdditionalHelpersEnabled(bool enabled, unsigned routingWorkerLimit) {
  g_additional_helpers_enabled = enabled;
  g_additional_helper_limit = enabled && routingWorkerLimit > 1
      ? std::min(6u,routingWorkerLimit-1) : 0;
  if (g_host.registered)
    if (const auto limit = Resolve<void (*)(int)>("PlugIn_SetSegmentSafetyHelperProcessLimit"))
      limit(static_cast<int>(g_additional_helper_limit));
  if (g_host.registered)
    if (const auto set = Resolve<void (*)(int)>("PlugIn_EnableSegmentSafetyTileHelpers"))
      set(enabled ? 1 : 0);
}

void Shutdown() {
  if (g_host.registered)
    if (const auto enable = Resolve<void (*)(int)>("PlugIn_EnableSegmentSafetyTileHelpers"))
      enable(0);
  g_evaluator.reset();
  if (g_host.registered && g_host.register_cache)
    g_host.register_cache(nullptr);
  g_host = HostFunctions();
  g_cache = nullptr;
}

bool Available() { return g_host.available; }

std::string ConfirmedIdentity() {
  if (!ConfirmHostIdentity() || !g_cache) return std::string();
  return g_cache->Identity();
}

std::vector<ChartSafetyAtlasChart> AtlasCharts() {
  std::vector<ChartSafetyAtlasChart> charts;
  if (!g_host.chart_info_count || !g_host.chart_info) return charts;
  const int count = g_host.chart_info_count();
  if (count <= 0 || count > 1000000) return charts;
  charts.reserve(static_cast<std::size_t>(count));
  for (int ordinal = 0; ordinal < count; ++ordinal) {
    PlugInSegmentSafetyChartInfoV1 info = {};
    info.struct_size = sizeof(info);
    if (!g_host.chart_info(ordinal, &info) ||
        info.abi_version != PI_SEGMENT_SAFETY_CHART_INFO_ABI_V1 ||
        !info.available || !info.in_active_group || !info.chart_path[0])
      continue;
    ChartSafetyAtlasChart chart;
    chart.db_index = info.db_index;
    chart.chart_scale = info.chart_scale;
    chart.source = info.source;
    chart.edition_time = info.edition_time;
    chart.file_time = info.file_time;
    chart.min_lat = info.min_lat;
    chart.min_lon = info.min_lon;
    chart.max_lat = info.max_lat;
    chart.max_lon = info.max_lon;
    chart.path = info.chart_path;
    charts.push_back(std::move(chart));
  }
  return charts;
}

std::vector<std::pair<long, long>> AtlasCoverageTiles(
    const std::vector<ChartSafetyAtlasChart>& charts,
    const std::set<std::string>& selected_paths, bool all_charts,
    std::uint64_t maximum_tiles, bool* complete) {
  if (complete) *complete = false;
  std::vector<std::pair<long, long>> result;
  if (!g_host.coverage_tiles || maximum_tiles == 0 ||
      maximum_tiles > 2000000)
    return result;
  std::vector<int> indexes;
  indexes.reserve(charts.size());
  for (const auto& chart : charts)
    if (all_charts || selected_paths.count(chart.path))
      indexes.push_back(chart.db_index);
  if (indexes.empty()) {
    if (complete) *complete = true;
    return result;
  }
  std::vector<long> lat_tiles(static_cast<std::size_t>(maximum_tiles));
  std::vector<long> lon_tiles(static_cast<std::size_t>(maximum_tiles));
  int tile_count = 0;
  int host_complete = 0;
  if (!g_host.coverage_tiles(
          indexes.data(), static_cast<int>(indexes.size()),
          kChartSafetyAtlasTileDegrees, lat_tiles.data(), lon_tiles.data(),
          static_cast<int>(maximum_tiles), &tile_count, &host_complete) ||
      tile_count < 0 ||
      static_cast<std::uint64_t>(tile_count) > maximum_tiles)
    return result;
  result.reserve(static_cast<std::size_t>(tile_count));
  for (int index = 0; index < tile_count; ++index)
    result.emplace_back(lat_tiles[index], lon_tiles[index]);
  if (complete) *complete = host_complete != 0;
  return OrderChartSafetyAtlasTiles(result);
}

std::string Status() {
  return Available()
             ? "Full chart-aware safety available; plugin RAM and disk cache "
               "active."
             : "Enhanced chart-safety host capability is unavailable.";
}

bool FlushCache() {
  bool plugin_ok = true;
  if (g_cache) {
    plugin_ok = g_cache->Flush(false);
    const ChartSafetyCacheStats stats = g_cache->Stats();
    wxLogMessage(
        "WR_PLUGIN_CHART_CACHE flush_ok=%d ram_hits=%llu disk_hits=%llu "
        "misses=%llu stores=%llu evictions=%llu ram_entries=%llu "
        "ram_mib=%.1f budget_mib=%.1f disk_entries=%llu "
        "disk_read_mib=%.1f disk_written_mib=%.1f disk_file_mib=%.1f "
        "dirty=%llu flushes=%llu",
        plugin_ok ? 1 : 0, static_cast<unsigned long long>(stats.ram_hits),
        static_cast<unsigned long long>(stats.disk_hits),
        static_cast<unsigned long long>(stats.misses),
        static_cast<unsigned long long>(stats.stores),
        static_cast<unsigned long long>(stats.evictions),
        static_cast<unsigned long long>(stats.ram_entries),
        stats.ram_bytes / (1024.0 * 1024.0),
        stats.ram_budget_bytes / (1024.0 * 1024.0),
        static_cast<unsigned long long>(stats.disk_entries),
        stats.disk_bytes_read / (1024.0 * 1024.0),
        stats.disk_bytes_written / (1024.0 * 1024.0),
        stats.disk_file_bytes / (1024.0 * 1024.0),
        static_cast<unsigned long long>(stats.dirty_entries),
        static_cast<unsigned long long>(stats.flushes));
  }
  const bool host_ok = !g_host.save_persistent || g_host.save_persistent();
  return plugin_ok && host_ok;
}

bool SetPersistentCacheEnabled(bool enabled) {
  return !g_host.set_persistent || g_host.set_persistent(enabled ? 1 : 0);
}

bool SavePersistentCache() {
  return !g_host.save_persistent || g_host.save_persistent();
}

bool ClearPersistentCache() {
  return !g_host.clear_persistent || g_host.clear_persistent();
}

bool HasOpenWaterLayerImport() {
  return g_host.available && g_host.import_open_water_layer &&
         g_host.remove_open_water_layer;
}

wxString DescribeOpenWaterLayer(const wxString& data_dir, bool* saved) {
  wxFileName path(data_dir, "chart_open_water_layer.json");
  path.AppendDir("weather_routing");
  *saved = path.FileExists();
  if (!*saved) return _("No starting layer installed.");

  const wxString unreadable = _("Starting layer file found. Its details could not be read.");
  const auto length = path.GetSize();
  if (length == wxInvalidSize || !length.GetValue() ||
      length.GetValue() > 4 * 1024 * 1024)
    return unreadable;
  wxFFile file(path.GetFullPath(), "rb");
  std::string bytes(static_cast<size_t>(length.GetValue()), '\0');
  if (!file.IsOpened() || file.Read(bytes.data(), bytes.size()) != bytes.size())
    return unreadable;

  Json::Value document;
  Json::Reader reader;
  if (!reader.parse(bytes, document, false) || !document.isObject() ||
      !document["version"].isInt() || document["version"].asInt() != 1)
    return unreadable;
  const auto& rows = document["regions"];
  if (!rows.isArray() || rows.empty() || rows.size() > 65536) return unreadable;

  int south = 1400, north = -1400, west = 3600, east = -3600, proven = 0;
  for (const auto& row : rows) {
    if (!row.isArray() || row.size() != 5 || !row[0].isInt() ||
        !row[1].isInt() || !row[2].isInt() || !row[3].isInt() ||
        !row[4].isNumeric())
      return unreadable;
    const int size = row[0].asInt(), lat = row[1].asInt(), lon = row[2].asInt();
    if ((size != 4 && size != 20) || lat < -1400 || lat >= 1400 ||
        lon < -3600 || lon >= 3600 || lat % size || lon % size)
      return unreadable;
    south = std::min(south, lat);
    north = std::max(north, lat + size);
    west = std::min(west, lon);
    east = std::max(east, lon + size);
    const int source = row[3].asInt();
    if (source != PI_SEGMENT_SAFETY_SOURCE_NONE &&
        source != PI_SEGMENT_SAFETY_SOURCE_CM93 &&
        source != PI_SEGMENT_SAFETY_SOURCE_VECTOR_CHART)
      return unreadable;
    proven += source != PI_SEGMENT_SAFETY_SOURCE_NONE;
  }

  const auto query_active =
      Resolve<bool (*)()>("PlugIn_IsSegmentSafetyOpenWaterLayerActive");
  const bool inactive = query_active && !query_active();
  wxString text = _("Starting layer installed.");
  if (query_active)
    text = inactive ? _("Starting layer installed and inactive.")
                    : _("Starting layer installed and active.");
  const auto& name = document["name"];
  if (name.isString() && !name.asString().empty())
    text += "\n" + wxString::FromUTF8(name.asString().c_str()).Left(120);
  const auto& release = document["release"];
  const int version = document["version"].asInt();
  if (release.isString() && !release.asString().empty())
    text += "\n" + wxString::Format(_("Version %s (file format %d)"),
        wxString::FromUTF8(release.asString().c_str()).Left(120), version);
  else
    text += "\n" + wxString::Format(_("File format %d"), version);

  const int total = static_cast<int>(rows.size());
  text += "\n" + wxString::Format(
      inactive ? _("%d regions (%d verified at import, %d deferred)")
               : _("%d regions (%d verified, %d use detailed checks)"),
      total, proven, total - proven);
  const auto angle = [](int value, bool latitude) {
    if (value == 0) return wxString::Format(_("%.1f°"), 0.0);
    const wxString format = latitude
        ? (value < 0 ? _("%.1f° S") : _("%.1f° N"))
        : (value < 0 ? _("%.1f° W") : _("%.1f° E"));
    return wxString::Format(format, std::abs(value) * 0.05);
  };
  text += "\n" + wxString::Format(_("Bounds %s to %s, %s to %s"),
      angle(south, true), angle(north, true), angle(west, false), angle(east, false));
  return text;
}

bool ImportOpenWaterLayer(const wxString& path, wxString* message,
                          OpenWaterLayerProgress progress) {
  if (!HasOpenWaterLayerImport()) {
    *message = _("This OpenCPN build cannot install an open-water layer.");
    return false;
  }
  const auto report = [](void* context, int done, int total) {
    return (*static_cast<OpenWaterLayerProgress*>(context))(done, total);
  };
  const auto utf8 = path.ToUTF8();
  char detail[512]{};
  // Older hosts have no resource-policy API. Their existing recursion guard
  // also provides a serial import path, so opting out never launches helpers.
  struct SerialVerifierScope {
    wxString previous;
    bool had{}, changed{};
    explicit SerialVerifierScope(bool serial) : changed(serial) {
      if (changed) { had=wxGetEnv("OCPN_OPEN_WATER_VERIFIER_CHILD",&previous);
        wxSetEnv("OCPN_OPEN_WATER_VERIFIER_CHILD","1"); }
    }
    ~SerialVerifierScope() { if (changed) {
      if (had) wxSetEnv("OCPN_OPEN_WATER_VERIFIER_CHILD",previous);
      else wxUnsetEnv("OCPN_OPEN_WATER_VERIFIER_CHILD");
    } }
  } serial(!g_additional_helpers_enabled || !g_additional_helper_limit ||
      !Resolve<void (*)(int)>("PlugIn_SetSegmentSafetyHelperProcessLimit"));
  const bool ok = g_host.import_open_water_layer(
      utf8.data(), progress ? +report : nullptr, &progress, detail, sizeof(detail));
  *message = wxString::FromUTF8(detail);
  return ok;
}

bool RemoveOpenWaterLayer() {
  return HasOpenWaterLayerImport() && g_host.remove_open_water_layer();
}

unsigned long long DependencyRevision() { return dependency_revision.load(); }

void InvalidateDerivedMasks() {
  ++dependency_revision;
  if (g_evaluator) g_evaluator->ClearDerivedMasks();
}

void SetPrewarmCancellationFlag(const std::atomic_bool* flag) {
  g_prewarm_cancellation.store(flag, std::memory_order_release);
}

void SetInteractivePrewarmCancellationFlag(const std::atomic_bool* flag) {
  g_interactive_prewarm_cancellation.store(flag, std::memory_order_release);
}

void SetPrewarmDeadline(std::chrono::steady_clock::time_point deadline) {
  g_prewarm_deadline_ms.store(std::chrono::duration_cast<
      std::chrono::milliseconds>(deadline.time_since_epoch()).count(),
      std::memory_order_release);
}

bool PrewarmCancellationRequested(PrewarmOwner owner) {
  const auto* flag =
      g_prewarm_cancellation.load(std::memory_order_acquire);
  const auto* interactive_flag =
      g_interactive_prewarm_cancellation.load(std::memory_order_acquire);
  const auto deadline = g_prewarm_deadline_ms.load(std::memory_order_acquire);
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  // StopAll also runs after normal completion. Its flag must remain set
  // while nested preparation unwinds, but does not belong to the idle atlas.
  return (flag && flag->load(std::memory_order_relaxed)) ||
         (owner == PrewarmOwner::Route && interactive_flag &&
          interactive_flag->load(std::memory_order_relaxed)) ||
         (deadline != 0 && now >= deadline);
}

bool CheckSegment(double lat1, double lon1, double lat2, double lon2,
                  const PlugInSegmentSafetyOptions* options,
                  PlugInSegmentSafetyResult* result) {
  if (!options || !result) return false;
  const auto parts = weather_routing::SplitChartSegment(lat1, lon1, lat2, lon2);
  if (parts.count == 0) return false;
  int samples = 0;
  for (unsigned i = 0; i < parts.count; ++i) {
    const auto& part = parts.segments[i];
    const bool evaluated = g_evaluator && g_evaluator->CheckSegment(
        part.lat1, part.lon1, part.lat2, part.lon2, *options, result);
    if (!evaluated && !(g_host.available && g_host.check(
            part.lat1, part.lon1, part.lat2, part.lon2, options, result)))
      return false;
    if (result->hit_sample_count > 0)
      result->hit_sample_lon = weather_routing::CanonicalChartLongitude(result->hit_sample_lon);
    if (result->status != PI_SEGMENT_SAFETY_SAFE) return true;
    samples += result->segment_sample_count;
  }
  result->segment_sample_count = samples;
  return true;
}

bool ReviewSegment(double lat1, double lon1, double lat2, double lon2,
                   const PlugInSegmentSafetyOptions* options,
                   PlugInSegmentSafetyResult* result) {
  if (!wxThread::IsMain() || !g_host.available || !options || !result)
    return false;
  auto review_options = *options;
  review_options.struct_size = sizeof(review_options);
  review_options.allow_gshhs_fallback = 0;
  review_options.force_authoritative_fine_validation = 1;
  const auto parts = weather_routing::SplitChartSegment(lat1, lon1, lat2, lon2);
  if (!parts.count) return false;
  for (unsigned i = 0; i < parts.count; ++i) {
    const auto& part = parts.segments[i];
    if (!g_host.check(part.lat1, part.lon1, part.lat2, part.lon2,
                      &review_options, result)) return false;
    if (result->hit_sample_count > 0)
      result->hit_sample_lon = weather_routing::CanonicalChartLongitude(result->hit_sample_lon);
    if (result->status != PI_SEGMENT_SAFETY_SAFE) return true;
  }
  return true;
}

bool PrewarmHazardSnapshot(double min_lat, double min_lon, double max_lat,
                           double max_lon, int enable_fast_path,
                           int shadow_compare,
                           const PlugInSegmentSafetyOptions* options,
                           PlugInSegmentSafetyResult* result) {
  return g_host.available && ConfirmHostIdentity() &&
         g_host.snapshot(min_lat, min_lon, max_lat, max_lon, enable_fast_path,
                         shadow_compare, options, result);
}

bool PrewarmRouteMaskForSegment(
    double lat1, double lon1, double lat2, double lon2,
    double corridor_margin_nm, const PlugInSegmentSafetyOptions* options,
    PlugInSegmentSafetyResult* result,
    const PrewarmProgressCallback& progress) {
  const double latitudes[2] = {lat1, lat2};
  const double longitudes[2] = {lon1, lon2};
  const int point_count = 2;
  return PrewarmRawTiles(latitudes, longitudes, &point_count, 1,
                         corridor_margin_nm, 0, options, result, progress);
}

bool PrewarmReachabilityEnvelope(
    double start_lat, double start_lon, double end_lat, double end_lon,
    double maximum_path_length_nm,
    const PlugInSegmentSafetyOptions* options,
    PlugInSegmentSafetyResult* result,
    const PrewarmProgressCallback& progress) {
  if (!g_host.available || !g_host.raw_tiles || !options ||
      !std::isfinite(start_lat) || !std::isfinite(start_lon) ||
      !std::isfinite(end_lat) || !std::isfinite(end_lon) ||
      !std::isfinite(maximum_path_length_nm))
    return false;

  double bearing = 0.0;
  double direct_distance_nm = 0.0;
  ll_gc_ll_reverse(start_lat, start_lon, end_lat, end_lon, &bearing,
                   &direct_distance_nm);
  if (!std::isfinite(direct_distance_nm) || direct_distance_nm < 0.0 ||
      maximum_path_length_nm + 1e-6 < direct_distance_nm)
    return false;

  // Work in an unwrapped longitude interval so passages near the date line
  // do not accidentally request almost the whole world.
  start_lon = NormalizeLongitude(start_lon);
  end_lon = NormalizeLongitude(end_lon);
  while (end_lon - start_lon > 180.0) end_lon -= 360.0;
  while (end_lon - start_lon < -180.0) end_lon += 360.0;

  const double safety_margin_nm = std::max(0.0, options->safety_margin_nm);
  const double semi_major_nm = maximum_path_length_nm * 0.5;
  const double latitude_radius_deg =
      (semi_major_nm + safety_margin_nm + 3.0) / 60.0;
  const double min_lat =
      std::max(-89.95, std::min(start_lat, end_lat) - latitude_radius_deg);
  const double max_lat =
      std::min(89.95, std::max(start_lat, end_lat) + latitude_radius_deg);
  const double extreme_lat =
      std::min(89.0, std::max(std::abs(min_lat), std::abs(max_lat)));
  const double longitude_radius_deg =
      latitude_radius_deg /
      std::max(0.05, std::cos(extreme_lat * kPi / 180.0));
  const double min_lon = std::min(start_lon, end_lon) - longitude_radius_deg;
  const double max_lon = std::max(start_lon, end_lon) + longitude_radius_deg;

  const long min_lat_tile =
      static_cast<long>(std::floor(min_lat / kRawTileDegrees));
  const long max_lat_tile =
      static_cast<long>(std::floor(max_lat / kRawTileDegrees));
  const long min_lon_tile =
      static_cast<long>(std::floor(min_lon / kRawTileDegrees));
  const long max_lon_tile =
      static_cast<long>(std::floor(max_lon / kRawTileDegrees));
  const std::uint64_t candidate_count =
      static_cast<std::uint64_t>(max_lat_tile - min_lat_tile + 1) *
      static_cast<std::uint64_t>(max_lon_tile - min_lon_tile + 1);
  constexpr std::uint64_t kMaximumEnvelopeCandidates = 2000000;
  constexpr std::size_t kMaximumEnvelopeTiles = 100000;
  if (candidate_count == 0 || candidate_count > kMaximumEnvelopeCandidates)
    return false;

  std::set<std::pair<long, long>> tiles;
  for (long lat_tile = min_lat_tile; lat_tile <= max_lat_tile; ++lat_tile) {
    const double centre_lat =
        lat_tile * kRawTileDegrees + kRawTileDegrees * 0.5;
    const double half_height_nm = kRawTileDegrees * 30.0;
    const double half_width_nm =
        half_height_nm *
        std::max(0.0, std::cos(centre_lat * kPi / 180.0));
    const double half_diagonal_nm =
        std::hypot(half_height_nm, half_width_nm);
    const double inclusion_limit_nm = maximum_path_length_nm +
                                      2.0 * safety_margin_nm +
                                      2.0 * half_diagonal_nm;
    for (long unwrapped_lon_tile = min_lon_tile;
         unwrapped_lon_tile <= max_lon_tile; ++unwrapped_lon_tile) {
      const double centre_lon = NormalizeLongitude(
          unwrapped_lon_tile * kRawTileDegrees + kRawTileDegrees * 0.5);
      double unused = 0.0;
      double from_start_nm = 0.0;
      double to_end_nm = 0.0;
      ll_gc_ll_reverse(start_lat, start_lon, centre_lat, centre_lon, &unused,
                       &from_start_nm);
      ll_gc_ll_reverse(centre_lat, centre_lon, end_lat,
                       NormalizeLongitude(end_lon), &unused, &to_end_nm);
      if (!std::isfinite(from_start_nm) || !std::isfinite(to_end_nm) ||
          from_start_nm + to_end_nm > inclusion_limit_nm)
        continue;
      const long canonical_lon_tile = static_cast<long>(
          std::floor(centre_lon / kRawTileDegrees));
      tiles.insert({lat_tile, canonical_lon_tile});
      if (tiles.size() > kMaximumEnvelopeTiles) return false;
    }
  }
  return RequestRawTiles(tiles, options, result, progress);
}

bool PrewarmAtlasTiles(
    const std::vector<std::pair<long, long>>& tiles,
    const PlugInSegmentSafetyOptions* options,
    PlugInSegmentSafetyResult* result,
    const PrewarmProgressCallback& progress) {
  if (tiles.empty()) return true;
  return RequestRawTiles(
      std::set<std::pair<long, long>>(tiles.begin(), tiles.end()), options,
      result, progress, false, PrewarmOwner::IdleAtlas);
}

bool PrewarmRouteMaskForPolylinesWithTileHalo(
    const double* latitudes, const double* longitudes,
    const int* point_counts, int polyline_count, double corridor_margin_nm,
    int fine_tile_halo, const PlugInSegmentSafetyOptions* options,
    PlugInSegmentSafetyResult* result,
    const PrewarmProgressCallback& progress) {
  return PrewarmRawTiles(latitudes, longitudes, point_counts, polyline_count,
                         corridor_margin_nm, fine_tile_halo, options, result,
                         progress);
}

bool ServicePendingRequests(
    int max_requests, int max_milliseconds,
    PlugInSegmentSafetyRequestServiceResult* result) {
  return g_host.available &&
         g_host.service(max_requests, max_milliseconds, result);
}

bool ServiceInteractivePendingRequests(
    PlugInSegmentSafetyRequestServiceResult* result) {
  // Older hosts can evict a demand while prefetching its neighbour. Service
  // one demand at a time with minimal lookahead on those hosts.
  return g_host.protects_requested_masks
             ? ServicePendingRequests(16, 50, result)
             : ServicePendingRequests(1, 1, result);
}

void ReleaseRouteMaskPins() {
  if (g_host.available) g_host.release();
}

}  // namespace chart_safety_host
}  // namespace weather_routing
