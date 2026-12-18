// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "Engine.h"
#include <algorithm>
#include <cmath>
#include <span>
#include <vector>

namespace supercpn::weather_routing {

// A reason to compare alternatives, never a navigation or validation failure.
// Use one unwrapped longitude frame per pair, including at the date line.
inline bool crossesSailedLeg(GeoPoint a, GeoPoint b, GeoPoint c, GeoPoint d) {
  if (std::max(a.latitude, b.latitude) < std::min(c.latitude, d.latitude) ||
      std::max(c.latitude, d.latitude) < std::min(a.latitude, b.latitude)) return false;
  const double bx = normalizeLongitude(b.longitude - a.longitude);
  const double cx = normalizeLongitude(c.longitude - a.longitude);
  const double dx = cx + normalizeLongitude(d.longitude - c.longitude);
  if (std::max(0., bx) < std::min(cx, dx) || std::max(cx, dx) < std::min(0., bx))
    return false;
  const double by = b.latitude - a.latitude;
  const double cy = c.latitude - a.latitude;
  const double dy = d.latitude - a.latitude;
  const double u = bx * cy - by * cx, v = bx * dy - by * dx;
  const double w = cx * dy - cy * dx;
  // Strict interior intersections only. Shared vertices and collinear
  // backtracking are not crossings.
  return u * v < -1e-16 && w * (w + u - v) < -1e-16;
}

inline bool poorTrackProgress(std::span<const RouteLeg> legs) {
  if (legs.size() < 3) return false;
  struct Segment { double south, north; std::size_t index; };
  std::vector<Segment> segments;
  segments.reserve(legs.size());
  double miles = 0, previous = 0;
  unsigned reversals = 0, consecutive = 0;
  double previousLength = 0, confinedMiles = 0;
  GeoPoint confinedStart{};
  for (std::size_t i = 0; i < legs.size(); ++i) {
    const auto& leg = legs[i];
    if (leg.stationaryWait) {
      previousLength = 0;
      consecutive = 0;
      continue;
    }
    const auto length = distanceNm(leg.start, leg.end);
    if (length <= .002) continue;
    const double course = initialBearingDegrees(leg.start, leg.end);
    // A short stretch of back-and-forth sailing inside an inlet can be
    // invisible in the distance ratio of a long passage. Measure that stretch
    // separately, ignoring tiny manoeuvres and deliberate stationary waits.
    if (previousLength >= .04 && length >= .04 &&
        std::abs(angularDifferenceDegrees(previous, course)) >= 150.) {
      ++reversals;
      if (!consecutive) {
        confinedStart = legs[segments.back().index].start;
        confinedMiles = previousLength;
      }
      confinedMiles += length;
      if (++consecutive >= 6 && confinedMiles > 2.5 * distanceNm(confinedStart, leg.end))
        return true;
    } else {
      consecutive = 0;
    }
    previous = course;
    previousLength = length;
    miles += length;
    segments.push_back({std::min(leg.start.latitude, leg.end.latitude),
                        std::max(leg.start.latitude, leg.end.latitude), i});
  }
  // As in Wayfinder, require repeated near-reversals as well as a large
  // detour. A long trip around land or ordinary tacking alone is insufficient.
  const auto direct = distanceNm(legs.front().start, legs.back().end);
  if (reversals >= 6 && miles > std::max(2.5 * direct, direct + 8.)) return true;

  std::sort(segments.begin(), segments.end(),
            [](auto a, auto b) { return a.south < b.south; });
  // Bound optional work even for thousands of legs at the same latitude.
  std::size_t remaining = 256 * segments.size();
  for (std::size_t i = 0; i < segments.size(); ++i) {
    const auto& a = legs[segments[i].index];
    for (auto j = i+1; j < segments.size() && segments[j].south <= segments[i].north; ++j) {
      if (!remaining--) return false;
      const auto& b = legs[segments[j].index];
      if (crossesSailedLeg(a.start, a.end, b.start, b.end)) return true;
    }
  }
  return false;
}
}  // namespace supercpn::weather_routing
