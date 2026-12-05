// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "RoutingInternal.h"
#include "supercpn/weather_routing/Engine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <optional>
#include <vector>

namespace corridor_routing {
namespace wr = supercpn::weather_routing;

// A bounded backward Bellman approximation over timed offshore positions.
// Estimates influence ordering only. The exact motion kernel and replay use
// the original weather and constraints.
class ForecastField {
  static constexpr int length = 15;
  static constexpr int width = 9;
  static constexpr int layers = 28;
  static constexpr double radians = std::numbers::pi / 180.;
  static constexpr double earthRadiusNm = 3440.065;
  static constexpr double infinity = std::numeric_limits<double>::infinity();

  wr::GeoPoint origin_;
  double bearing_{};
  double spacing_{};
  double west_{};
  double south_{};
  wr::Duration step_{};
  std::vector<double> values_;
  unsigned samples_{};
  bool populated_{};

  static int index(int x, int y, int layer) {
    return (layer * width + y) * length + x;
  }

  std::pair<double, double> coordinates(wr::GeoPoint point) const {
    const double angle = (wr::initialBearingDegrees(origin_, point) - bearing_) * radians;
    const double distance = wr::distanceNm(origin_, point) / earthRadiusNm;
    return {earthRadiusNm * std::atan2(std::sin(distance) * std::cos(angle), std::cos(distance)),
            earthRadiusNm * std::asin(std::clamp(std::sin(distance) * std::sin(angle), -1., 1.))};
  }

  std::optional<double> spatial(wr::GeoPoint point, int layer) const {
    const auto [east, north] = coordinates(point);
    const double x = (east - west_) / spacing_;
    const double y = (north - south_) / spacing_;
    if (!std::isfinite(x) || !std::isfinite(y) ||
        x < 0. || x > length - 1 || y < 0. || y > width - 1)
      return {};
    const int ix = std::min(static_cast<int>(x), length - 2);
    const int iy = std::min(static_cast<int>(y), width - 2);
    const auto v00 = values_[index(ix, iy, layer)];
    const auto v10 = values_[index(ix + 1, iy, layer)];
    const auto v01 = values_[index(ix, iy + 1, layer)];
    const auto v11 = values_[index(ix + 1, iy + 1, layer)];
    if (!std::isfinite(v00) || !std::isfinite(v01) || !std::isfinite(v10) || !std::isfinite(v11))
      return {};
    return std::lerp(std::lerp(v00, v10, x - ix), std::lerp(v01, v11, x - ix), y - iy);
  }

public:
  ForecastField(const wr::RoutingRequest& request, const wr::RoutingEnvironment& environment,
                const wr::VesselPerformanceModel& performance, double referenceSpeed)
      : origin_(request.start), bearing_(wr::initialBearingDegrees(request.start, request.destination)) {
    const double distance = wr::distanceNm(request.start, request.destination);
    const double hours = std::min(1.8 * distance / referenceSpeed,
        std::chrono::duration<double, std::ratio<3600>>(request.limits.maximumRouteDuration).count());
    step_ = wr::Duration{std::clamp(static_cast<long>(hours * 3600 / layers), 1800L, 43200L)};
    spacing_ = distance / (length - 3);
    west_ = -spacing_;
    south_ = -(width / 2) * spacing_;
    std::array<wr::GeoPoint, length * width> points{};
    std::array<double, length * width> direct{};
    values_.assign((layers + 1) * width * length, infinity);
    for (int x = 0; x < length; ++x) {
      const auto along = wr::destinationPoint(origin_, bearing_, west_ + x * spacing_);
      const auto forward = x < length - 2 ? wr::initialBearingDegrees(along, request.destination)
                                          : wr::initialBearingDegrees(along, origin_) + 180.;
      for (int y = 0; y < width; ++y) {
        const int i = index(x, y, 0);
        points[i] = wr::destinationPoint(along, forward + 90., south_ + y * spacing_);
        direct[i] = wr::distanceNm(points[i], request.destination);
        values_[index(x, y, layers)] = direct[i] * 3600. / referenceSpeed;
      }
    }

    for (int layer = layers; layer-- > 0;) {
      const auto time = request.departure + layer * step_;
      for (int y = 0; y < width; ++y) {
        for (int x = 0; x < length; ++x) {
          if (request.cancellation.cancelled()) return;
          const int i = index(x, y, 0);
          auto& value = values_[index(x, y, layer)];
          const auto point = points[i];
          if (direct[i] < .65 * spacing_) {
            value = direct[i] * 3600. / referenceSpeed;
            continue;
          }
          const auto weather = wr::internal::resolveEnvironment(request, environment, point, time);
          ++samples_;
          if (weather.failureStatus != wr::RoutingStatus::Complete) continue;
          const auto& snapshot = weather.snapshot;
          const auto wind = wr::vectorMagnitudeKnots(snapshot.wind.velocity);
          const auto current = snapshot.current.velocity;
          if (!std::isfinite(wind) ||
              (request.constraints.maximumTrueWindKnots && wind > *request.constraints.maximumTrueWindKnots) ||
              (request.constraints.maximumWaveHeightMetres && snapshot.waves.available &&
               snapshot.waves.significantHeightMetres > *request.constraints.maximumWaveHeightMetres))
            continue;

          const auto update = [&](wr::GeoPoint next) {
            if (const auto at = spatial(next, layer + 1))
              value = std::min(value, step_.count() + *at);
          };
          const auto directHeading = wr::initialBearingDegrees(point, request.destination);
          for (int a = 0; a < 12; ++a) {
            const auto heading = wr::normalizeHeading(directHeading + a * 30.);
            const auto twa = wr::trueWindAngleDegrees(snapshot.wind.velocity, heading);
            for (const auto& candidate : performance.candidatesAt(
                     point, time, wind, twa, snapshot.waves, wr::PropulsionMode::Sail, {})) {
              if (!candidate.valid || !wr::sailingAngleAllowed(
                      request, performance, point, time, wind, twa, snapshot.waves,
                      candidate.mode, candidate.role))
                continue;
              auto velocity = wr::speedDirectionToVector(candidate.speedThroughWaterKnots, heading);
              velocity.eastKnots += current.eastKnots;
              velocity.northKnots += current.northKnots;
              update(wr::destinationPoint(point, wr::vectorDirectionToDegrees(velocity),
                  wr::vectorMagnitudeKnots(velocity) * step_.count() / 3600.));
            }
          }
          populated_ |= std::isfinite(value);
        }
      }
    }
  }

  unsigned samples() const { return samples_; }
  bool available() const { return populated_; }

  std::optional<double> estimate(wr::GeoPoint point, wr::Duration elapsed) const {
    if (!available() || elapsed < wr::Duration{}) return {};
    const double fraction = double(elapsed.count()) / step_.count();
    if (fraction >= layers) return {};
    const int layer = static_cast<int>(fraction);
    const auto before = spatial(point, layer);
    const auto after = spatial(point, layer + 1);
    if (!before || !after) return {};
    return std::lerp(*before, *after, fraction - layer);
  }
};

inline std::function<double(wr::GeoPoint, wr::TimePoint)> ContourForecastAdjustment(
    const wr::RoutingRequest& request, const wr::RoutingEnvironment& environment) {
  if (!environment.performance || !environment.grib || !request.environment.useWind ||
      wr::distanceNm(request.start, request.destination) < 500.) return {};
  return [&request, &environment, field = std::optional<ForecastField>{}]
         (wr::GeoPoint point, wr::TimePoint time) mutable {
    const double direct = wr::distanceNm(point, request.destination);
    if (direct < 80. || wr::distanceNm(request.start, point) < 45.) return 0.;
    if (!field) {
      double maximum = 0.;
      for (const auto& profile : request.vessel.profiles)
        for (const auto& row : profile.rows)
          for (const auto& polar : row.points)
            maximum = std::max(maximum, polar.boatSpeedKnots);
      field.emplace(request, environment, *environment.performance,
                    std::clamp(maximum * .65, 3., 15.));
    }
    const auto seconds = field->estimate(point, time - request.departure);
    return seconds ? .6 * std::clamp(*seconds / 540. - direct, -.38 * direct, .7 * direct) : 0.;
  };
}
}  // namespace corridor_routing
