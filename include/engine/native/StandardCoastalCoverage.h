// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <chrono>

#include "engine/native/RoutingEngineSequence.h"
#include "supercpn/weather_routing/Engine.h"

namespace weather_routing::native {

inline bool PreferStandardWithEquivalentTerminalWaveGap(
    const supercpn::weather_routing::RoutingRequest& request,
    const supercpn::weather_routing::WeatherProvider& forecast,
    const supercpn::weather_routing::RoutingResult& candidate,
    const supercpn::weather_routing::RoutingResult& baseline) {
  namespace wr = supercpn::weather_routing;
  constexpr auto maximumExtraMissing = std::chrono::seconds{15};
  constexpr auto maximumMissing = std::chrono::minutes{5};
  constexpr double arrivalRadiusNm = .5;
  constexpr double lossSeparationNm = .1;

  if (!request.environment.useWaves ||
      request.environment.missingWaves != wr::MissingWavePolicy::AllowWithWarning ||
      !AcceptedRoute(candidate) || !AcceptedRoute(baseline) ||
      candidate.metrics.elapsed >= baseline.metrics.elapsed)
    return false;

  const auto& before = baseline.validation.environment;
  const auto& after = candidate.validation.environment;
  if (after.currentAssumedZeroDuration > before.currentAssumedZeroDuration ||
      after.climatologyWindDuration > before.climatologyWindDuration ||
      after.estimatedWaveDuration > before.estimatedWaveDuration ||
      before.missingWaveDuration <= wr::Duration::zero() ||
      after.missingWaveDuration > maximumMissing ||
      after.missingWaveDuration <= before.missingWaveDuration ||
      after.missingWaveDuration - before.missingWaveDuration > maximumExtraMissing)
    return false;

  // Look at independent validation's wave transitions. A gap that opens and
  // closes during the passage disqualifies this comparison. The initial
  // sample with coverage must agree on the shared, replayed sailing prefix.
  struct WaveTransitions {
    const wr::EnvironmentalSourceTransition* firstCoverage{};
    const wr::EnvironmentalSourceTransition* terminalLoss{};
  };
  const auto terminalGap = [&](const wr::RoutingResult& route) -> WaveTransitions {
    using Source = wr::EnvironmentalSource;
    WaveTransitions gap;
    for (const auto& change : route.validation.sourceTransitions) {
      if (change.variable != wr::EnvironmentalVariable::Waves) continue;
      if (!gap.firstCoverage && change.previousSource == Source::Missing &&
          change.newSource == Source::GribForecast) {
        gap.firstCoverage = &change;
      } else if (gap.firstCoverage && !gap.terminalLoss &&
                 change.previousSource == Source::GribForecast &&
                 change.newSource == Source::Missing) {
        gap.terminalLoss = &change;
      } else {
        return {};
      }
    }
    if (!gap.terminalLoss ||
        wr::distanceNm(gap.terminalLoss->position, request.destination) > arrivalRadiusNm)
      return {};

    const auto time = gap.terminalLoss->time;
    const auto untilArrival = route.legs.back().endTime - time;
    if (untilArrival < wr::Duration::zero() || untilArrival > maximumMissing ||
        std::any_of(route.legs.begin(), route.legs.end(), [&](const auto& leg) {
          return leg.endTime > time &&
                 (leg.stationaryWait || wr::distanceNm(leg.end, request.destination) > arrivalRadiusNm);
        }))
      return {};
    return gap;
  };

  const auto oldGap = terminalGap(baseline);
  const auto newGap = terminalGap(candidate);
  if (!oldGap.terminalLoss || !newGap.terminalLoss ||
      oldGap.firstCoverage->time != newGap.firstCoverage->time ||
      wr::distanceNm(oldGap.firstCoverage->position, newGap.firstCoverage->position) > .001 ||
      wr::distanceNm(oldGap.terminalLoss->position, newGap.terminalLoss->position) > lossSeparationNm)
    return false;

  // Both positions were missing in validation at their own times. Check them
  // at the other arrival's time as well to exclude a candidate-only time gap.
  return !forecast.waves(newGap.terminalLoss->position, oldGap.terminalLoss->time).available &&
         !forecast.waves(oldGap.terminalLoss->position, newGap.terminalLoss->time).available;
}

}  // namespace weather_routing::native
