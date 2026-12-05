// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "supercpn/weather_routing/Engine.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <queue>
#include <vector>

namespace wayfinder {
namespace wr = supercpn::weather_routing;

// Reverse propagation from the perimeter of a local shoreline mesh.
// The seed cost includes the rest of the passage, so opposite ways out of
// the same harbour compete. The field never authorizes a sailing leg.
class DepartureField {
  static constexpr int half = 40;
  static constexpr int width = 2 * half + 1;
  static constexpr double step = .5;
  static constexpr double radians = std::numbers::pi / 180.;
  static constexpr double infinity = std::numeric_limits<double>::infinity();
  wr::GeoPoint start_;
  std::vector<double> costs_;
  std::vector<wr::GeoPoint> points_;

  static int index(int x, int y) { return y * width + x; }

public:
  DepartureField(const wr::RoutingRequest& request, const wr::LandAndBoundaryProvider& land)
      : start_(request.start), costs_(width * width, infinity), points_(costs_.size()) {
    using Entry = std::pair<double, int>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<>> queue;
    const auto margin = request.constraints.landSafetyMarginNm;
    for (int y = 0; y < width; ++y) {
      if (request.cancellation.cancelled()) return;
      for (int x = 0; x < width; ++x) {
        const double east = step * (x - half), north = step * (y - half);
        const auto point = wr::destinationPoint(start_, std::atan2(east, north) / radians,
                                                 std::hypot(east, north));
        const auto id = index(x, y);
        points_[id] = point;
        if (x && y && x + 1 < width && y + 1 < width) continue;
        if (land.segmentForbidden(point, point, margin)) continue;
        const auto remaining = wr::distanceNm(point, request.destination);
        costs_[id] = remaining;
        queue.emplace(remaining, id);
      }
    }
    while (!queue.empty() && !request.cancellation.cancelled()) {
      const auto [cost, from] = queue.top();
      queue.pop();
      if (cost != costs_[from]) continue;
      const int x = from % width, y = from / width;
      for (int row = std::max(0, y - 1); row <= std::min(width - 1, y + 1); ++row) {
        for (int col = std::max(0, x - 1); col <= std::min(width - 1, x + 1); ++col) {
          const int to = index(col, row);
          const auto next = cost + step * std::hypot(col - x, row - y);
          if (next >= costs_[to] || land.segmentForbidden(points_[from], points_[to], margin))
            continue;
          costs_[to] = next;
          queue.emplace(next, to);
        }
      }
    }
  }

  std::pair<double, std::optional<double>> guidance(wr::GeoPoint point, double distance,
                                                    double direct) const {
    const double direction = wr::initialBearingDegrees(start_, point) * radians;
    const double x = half + distance * std::sin(direction) / step;
    const double y = half + distance * std::cos(direction) / step;
    if (x < 1 || x >= width - 2 || y < 1 || y >= width - 2) return {direct, {}};
    double best = infinity;
    std::optional<double> heading;
    for (int row = int(y) - 1; row <= int(y) + 2; ++row) {
      for (int col = int(x) - 1; col <= int(x) + 2; ++col) {
        const auto i = index(col, row);
        const auto offset = step * std::hypot(col - x, row - y);
        const auto cost = costs_[i] + offset;
        if (cost >= best || offset < .15) continue;
        best = cost;
        heading = wr::initialBearingDegrees(point, points_[i]);
      }
    }
    return std::isfinite(best) ? std::pair{std::max(best, direct), heading}
                               : std::pair<double, std::optional<double>>{direct + 20., {}};
  }
};
}  // namespace wayfinder
