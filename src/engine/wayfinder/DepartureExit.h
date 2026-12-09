// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "supercpn/weather_routing/Engine.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <queue>
#include <vector>

namespace wayfinder {
namespace wr = supercpn::weather_routing;

// A bounded, shoreline-only search for the initial excursion outside a
// destination sector. All actual sailing segments still get full validation.
template <typename CourseAllowed>
std::vector<wr::GeoPoint> FindDepartureExit(
    const wr::RoutingRequest& request, const wr::LandAndBoundaryProvider& land,
    CourseAllowed courseAllowed, double reach = 8.0) {
  constexpr double spacing = 0.5;
  constexpr int half = 40, width = half * 2 + 1;
  constexpr auto count = width * width;
  constexpr auto origin = half * width + half;
  unsigned shoreQueries = 0;
  const auto blocked = [&](wr::GeoPoint start, wr::GeoPoint end, double margin) {
    if (++shoreQueries > 24000 || request.cancellation.cancelled()) return true;
    return land.segmentForbidden(start, end, margin);
  };
  const auto margin = request.constraints.landSafetyMarginNm;
  const auto start = request.start;
  if (wr::distanceNm(start, request.destination) <= 8. ||
      blocked(start, start, margin) ||
      !blocked(start, wr::destinationPoint(start,
          wr::initialBearingDegrees(start, request.destination), 5.), margin))
    return {};

  using Entry = std::pair<double, int>;
  std::priority_queue<Entry, std::vector<Entry>, std::greater<>> queue;
  std::vector<wr::GeoPoint> grid(count);
  std::vector<double> costs(2*count, std::numeric_limits<double>::infinity());
  std::vector<int> parents(2*count, -1);
  for (int y = 0; y < width; ++y) {
    if (request.cancellation.cancelled()) return {};
    for (int x = 0; x < width; ++x) {
      const auto east = x-half, north = y-half;
      grid[y*width+x] = wr::destinationPoint(start,
          std::atan2(east, north)*180./std::acos(-1.),
          spacing*std::hypot(east, north));
    }
  }
  grid[origin] = start;
  costs[origin] = 0.;
  queue.emplace(0., origin);
  while (!queue.empty() && shoreQueries < 24000 && !request.cancellation.cancelled()) {
    const auto [cost, node] = queue.top();
    queue.pop();
    if (cost != costs[node]) continue;
    const auto from = node % count;
    const bool inSector = node >= count;
    const auto point = grid[from];
    if (inSector && cost >= 3. &&
        !blocked(point, wr::destinationPoint(point,
            wr::initialBearingDegrees(point, request.destination), reach), margin)) {
      std::vector<wr::GeoPoint> route;
      bool hasExcursion = false;
      for (auto cursor = node; cursor != -1; cursor = parents[cursor]) {
        hasExcursion |= cursor != origin && cursor < count;
        route.push_back(grid[cursor % count]);
      }
      if (!hasExcursion) return {};
      std::reverse(route.begin(), route.end());
      return route;
    }
    const auto x = from % width, y = from / width;
    for (int row = std::max(0, y-1); row <= std::min(width-1, y+1); ++row) {
      for (int col = std::max(0, x-1); col <= std::min(width-1, x+1); ++col) {
        const auto to = row*width+col;
        if (to == origin || to == from) continue;
        const bool restored = courseAllowed(grid[to]);
        if (inSector && !restored) continue;
        const auto nextNode = to + (restored ? count : 0);
        const auto next = cost + spacing*std::hypot(col-x, row-y);
        if (next >= costs[nextNode] || next > 24.) continue;
        if (blocked(point, grid[to], margin)) continue;
        costs[nextNode] = next;
        parents[nextNode] = node;
        queue.emplace(next, nextNode);
      }
    }
  }
  return {};
}

inline bool NearDepartureExit(wr::GeoPoint point,
                              const std::vector<wr::GeoPoint>& exit) {
  // The mesh points are at most 0.71 NM apart. Their neighbourhood provides
  // room for sailing angles without waiving the independent shoreline margin.
  return std::ranges::any_of(exit, [&](auto node) {
    return wr::distanceNm(node, point) <= 2.;
  });
}
}  // namespace wayfinder
