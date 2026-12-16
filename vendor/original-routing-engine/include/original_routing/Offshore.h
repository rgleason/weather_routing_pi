// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <optional>
#include "original_routing/Engine.h"

namespace original_routing {
// Optional host fast path for the ranking field only.
using WindHint = std::function<wr::Vector2(wr::GeoPoint, wr::TimePoint)>;
// A separate search, run only after the caller has secured its normal result.
// The caller must perform the same final host checks as for any other route.
std::optional<wr::RoutingResult> offshoreCandidate(
    wr::RoutingRequest request, const wr::RoutingEnvironment& environment,
    Options options, wr::TimePoint forecastEnd, const WindHint& hint = {});

inline bool improvesArrival(const wr::RoutingRequest& request,
                            const wr::RoutingResult& baseline,
                            const wr::RoutingResult& candidate) {
  if (request.cancellation.cancelled() ||
      baseline.status == wr::RoutingStatus::Cancelled ||
      candidate.status != wr::RoutingStatus::Complete ||
      !candidate.validation.passed || candidate.legs.empty() ||
      candidate.legs.front().startTime != request.departure ||
      !(wr::distanceNm(candidate.legs.front().start, request.start) <= 1e-6) ||
      !(wr::distanceNm(candidate.legs.back().end, request.destination) <=
        1e-6) ||
      candidate.metrics.elapsed <= wr::Duration::zero() ||
      candidate.metrics.elapsed !=
          candidate.legs.back().endTime - request.departure)
    return false;
  if (candidate.metrics.elapsed > request.limits.maximumRouteDuration)
    return false;
  if (!baseline.validation.passed && baseline.legs.empty()) return true;
  return !baseline.legs.empty() &&
         candidate.legs.back().endTime < baseline.legs.back().endTime &&
         candidate.metrics.elapsed < baseline.metrics.elapsed;
}
}  // namespace original_routing
