// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "original_routing/Offshore.h"
#include <array>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace original_routing::detail {
// Rank positions by estimated distance left at forecast expiry. Only the
// normal motion kernel and validator can produce or approve an actual leg.
class OffshoreField {
  static constexpr double rad = std::numbers::pi / 180.;
  static constexpr int hours = 3;
  static constexpr double scale = 10.;
  int nx{}, ny{}, layers{};
  double south{}, west{};
  std::vector<float> cost;
  wr::TimePoint start{};
  double sample(int t, double x, double y) const {
    int i = static_cast<int>(x), j = static_cast<int>(y);
    const float* p = cost.data() + (t * ny + j) * nx + i;
    return std::lerp(std::lerp(p[0], p[1], x - i),
                     std::lerp(p[nx], p[nx + 1], x - i), y - j);
  }

public:
  double estimate(wr::GeoPoint p, wr::TimePoint t, double direct) const {
    double z = (t - start).count() / (3600. * hours);
    double x = wr::normalizeLongitude(p.longitude - west) * scale;
    double y = (p.latitude - south) * scale;
    if (!(x >= 0 && x < nx - 1 && y >= 0 && y < ny - 1 && z >= 0 && z < layers))
      return direct;
    int k = static_cast<int>(z);
    return std::lerp(sample(k, x, y), sample(k + 1, x, y), z - k);
  }
  bool build(const wr::RoutingRequest& r, const wr::RoutingEnvironment& e,
             wr::TimePoint end, const WindHint& hint) {
    if (!e.grib || !e.performance || !r.environment.useWind ||
        r.cancellation.cancelled())
      return false;
    auto a = r.start, b = r.destination;
    double length = wr::distanceNm(a, b);
    if (!(length > 450. && length <= 3500.) ||
        !(std::abs(a.latitude) < 68 && std::abs(b.latitude) < 68))
      return false;
    start = r.departure;
    const auto horizon = std::min(end - start, r.limits.maximumRouteDuration);
    if (horizon < std::chrono::hours(24)) return false;
    layers = static_cast<int>(
        std::min<std::int64_t>(120, horizon.count() / (hours * 3600)));
    a.longitude = wr::normalizeLongitude(a.longitude);
    b.longitude =
        a.longitude + wr::normalizeLongitude(b.longitude - a.longitude);
    double fringe = std::min(8., length / 270.);
    // Reduce the margin for very long diagonals before declining the search.
    for (;; fringe -= 1.) {
      south = std::floor(std::min(a.latitude, b.latitude) - fringe / 2);
      west = std::floor(std::min(a.longitude, b.longitude) - fringe);
      nx = 1 +
           int(scale *
               (std::ceil(std::max(a.longitude, b.longitude) + fringe) - west));
      ny = 1 + int(scale *
                   (std::ceil(std::max(a.latitude, b.latitude) + fringe / 2) -
                    south));
      if (nx * ny <= 138000 || fringe <= 2.) break;
    }
    // Bound the table to 64 MiB and weather queries to about 2.7 million.
    if (nx < 2 || ny < 2 || nx * ny > 138000 || nx > 901 || ny > 801)
      return false;
    const int wx = 1 + (nx - 1) * 2 / 5, wy = 1 + (ny - 1) * 2 / 5;
    std::vector<wr::Vector2> wind(wx * wy);
    cost.resize((layers + 1) * nx * ny);
    std::vector<double> direct(nx * ny);
    for (int j = 0; j < ny; ++j) {
      double lat = south + j / scale;
      for (int i = 0; i < nx; ++i) {
        double dx = (west + i / scale - b.longitude) *
                    std::cos(.5 * (lat + b.latitude) * rad);
        cost[layers * nx * ny + j * nx + i] = direct[j * nx + i] =
            60. * std::hypot(b.latitude - lat, dx);
      }
    }
    // A coarse speed table is only a heuristic. It uses this vessel and
    // ignores future sail changes, currents, waves and shore obstacles.
    std::array<double, 19> cs{}, sn{};
    std::vector<double> speed(180 * 19);
    for (int k = 0; k < 19; ++k) {
      cs[k] = std::cos(k * 10 * rad);
      sn[k] = std::sin(k * 10 * rad);
      for (int w = 0; w < 180; ++w) {
        if (r.cancellation.cancelled()) return false;
        for (const auto& v :
             e.performance->candidatesAt(r.start, start, w * .25, k * 10., {},
                                         wr::PropulsionMode::Sail, {})) {
          if (v.valid && std::isfinite(v.speedThroughWaterKnots) &&
              v.speedThroughWaterKnots > 0 &&
              (v.mode == wr::PropulsionMode::Sail
                   ? r.vessel.propulsion.allowSailing
                   : r.vessel.propulsion.allowMotor))
            speed[w * 19 + k] =
                std::max(speed[w * 19 + k],
                         v.speedThroughWaterKnots * hours * scale / 60.);
        }
      }
    }
    bool hasWind = false;
    for (int t = layers - 1; t >= 0; --t) {
      auto time =
          start + std::chrono::seconds((t * hours * 3600) + hours * 1800);
      for (int j = 0; j < wy; ++j) {
        if (r.cancellation.cancelled()) return false;
        for (int i = 0; i < wx; ++i) {
          const wr::GeoPoint pos{south + j * .25,
                                 wr::normalizeLongitude(west + i * .25)};
          if (hint) {
            wind[j * wx + i] = hint(pos, time);
            continue;
          }
          auto v = e.grib->wind(pos, time);
          wind[j * wx + i] =
              v.available &&
                      v.metadata.source == wr::EnvironmentalSource::GribForecast
                  ? v.velocity
                  : wr::Vector2{};
        }
      }
      for (int j = 0; j < ny; ++j) {
        if (r.cancellation.cancelled()) return false;
        double f = std::cos((south + j / scale) * rad);
        int y = std::min(wy - 2, j * 2 / 5);
        for (int i = 0; i < nx; ++i) {
          int x = std::min(wx - 2, i * 2 / 5);
          auto component = [&](auto field) {
            auto row = [&](int k) {
              return std::lerp(wind[k * wx + x].*field,
                               wind[k * wx + x + 1].*field, i * .4 - x);
            };
            return std::lerp(row(y), row(y + 1), j * .4 - y);
          };
          double u = component(&wr::Vector2::eastKnots),
                 v = component(&wr::Vector2::northKnots);
          double s = std::hypot(u, v);
          double best = direct[j * nx + i];
          if (best > 20 && std::isfinite(s) && s > 0.001) {
            hasWind = true;
            int w = int(std::min(179., s * 4 + .5));
            u /= -s;
            v /= -s;
            best = 1e8;
            for (int k = 0; k < 19; ++k)
              for (int sign : {1, -1}) {
                double d = speed[w * 19 + k];
                double xx = i + d * (u * cs[k] + sign * v * sn[k]) / f,
                       yy = j + d * (v * cs[k] - sign * u * sn[k]);
                if (xx >= 0 && xx < nx - 1 && yy >= 0 && yy < ny - 1)
                  best = std::min(best, sample(t + 1, xx, yy));
              }
            if (best == 1e8) best = direct[j * nx + i];
          }
          cost[(t * ny + j) * nx + i] = float(best);
        }
      }
    }
    return hasWind && !r.cancellation.cancelled();
  }
};
}  // namespace original_routing::detail
