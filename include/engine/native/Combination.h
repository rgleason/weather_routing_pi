// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <new>
#include <numbers>
#include <optional>
#include <span>
#include <type_traits>
#include <vector>

#include "engine/native/RoutingEngineSequence.h"

namespace weather_routing::native::combination {
namespace wr = supercpn::weather_routing;

// Match the established track audit's local crossing geometry and tolerances.
inline unsigned localCrossings(std::span<const wr::RouteLeg> legs) {
  if (legs.empty()) return 0;
  const auto delta = [](wr::GeoPoint a, wr::GeoPoint b) {
    return std::array{60 * wr::normalizeLongitude(b.longitude - a.longitude) *
                      std::cos((a.latitude + b.latitude) * std::numbers::pi / 360),
                      60 * (b.latitude - a.latitude)};
  };
  const auto distance = [&](wr::GeoPoint a, wr::GeoPoint b) {
    const auto d = delta(a, b);
    return std::hypot(d[0], d[1]);
  };
  const auto det = [&](wr::GeoPoint a, wr::GeoPoint b, wr::GeoPoint c) {
    const auto u = delta(a, b);
    const auto v = delta(a, c);
    return u[0] * v[1] - u[1] * v[0];
  };
  std::vector<wr::GeoPoint> points{legs.front().start};
  std::vector<double> lengths;
  for (const auto& leg : legs) {
    const auto length = distance(points.back(), leg.end);
    if (length > .002) {
      lengths.push_back(length);
      points.push_back(leg.end);
    }
  }
  unsigned count{};
  for (std::size_t i = 0; i < lengths.size(); ++i) {
    double walked = lengths[i];
    for (std::size_t j = i + 1; j < lengths.size(); ++j) {
      walked += lengths[j];
      if (walked > 30) break;
      if (j > i + 1 && det(points[i], points[i+1], points[j]) *
                           det(points[i], points[i+1], points[j+1]) < -1e-9 &&
                       det(points[j], points[j+1], points[i]) *
                           det(points[j], points[j+1], points[i+1]) < -1e-9) ++count;
    }
  }
  return count;
}

inline bool sameLeg(const wr::RouteLeg& a, const wr::RouteLeg& b) {
  return a.startTime == b.startTime && a.endTime == b.endTime &&
      wr::distanceNm(a.start, b.start) <= 1e-6 && wr::distanceNm(a.end, b.end) <= 1e-6 &&
      wr::angularDifferenceDegrees(a.headingDegrees, b.headingDegrees) <= 1e-6 &&
      a.tack == b.tack && a.sailPlan == b.sailPlan && a.profileIdentity == b.profileIdentity &&
      a.propulsionMode == b.propulsionMode && a.stationaryWait == b.stationaryWait;
}

struct Policy {
  enum class Refinement { Standard, FinerQuick, AlternativeOffshore };
  enum class Recovery { Standard, Crossings, Coastal };
  enum class CoastalAllowance { ReplaceStandard, ShareStandard, AddWork, ReallocateRecovery, ExpandRecovery };
  bool offshoreWayfinderFirst{};
  bool wayfinderRefinesQuick{};
  std::uint64_t maximumWork{std::numeric_limits<std::uint64_t>::max()};
  bool retryExhaustedQuick{};
  Refinement refinement{Refinement::Standard};
  std::uint64_t refinementWorkOverride{};
  Recovery recovery{Recovery::Standard};
  CoastalAllowance coastalAllowance{CoastalAllowance::ReplaceStandard};
  std::function<bool()> obstructedCoast;
  unsigned enabled{kSelectableEnginesMask};
  std::optional<unsigned> remainingEngines;
  bool continueAuto{};
  bool allowIndependentFallbacks{};
  bool prioritizeCoastalCorridor{};
  bool refineDifficultOnly{};
  std::function<std::optional<wr::RoutingResult>()> recoverFast;
  std::function<bool(const wr::RoutingResult&, const wr::RoutingResult&)> preferGuidedDeparture;
  bool useStandardForGuidedDeparture{};
  bool dedicatedWayfinderHandoff{};
  bool compareCoastalDeparture{};
  std::uint64_t quick2AllowanceAfterQuickExhaustion{};
};

// Each attempt receives a slice of the original passage allowance. Search
// stages run serially and use the same prepared providers and vessel settings.
template <typename Offshore, typename Attempt, typename Observe>
wr::RoutingResult Search(const wr::RoutingRequest& request, const Policy& policy,
                         Offshore&& offshore, Attempt&& attempt, Observe&& observe) {
  const auto distance = wr::distanceNm(request.start, request.destination);
  if (!std::isfinite(distance)) {
    wr::RoutingResult invalid;
    invalid.status = wr::RoutingStatus::InvalidVesselConfiguration;
    invalid.message = "Combination needs finite passage endpoints";
    return invalid;
  }
  const auto work = [&](std::uint64_t base, double perMile, std::uint64_t ceiling) {
    return std::min({ceiling, request.limits.maximumGeneratedStates,
                     base + static_cast<std::uint64_t>(std::ceil(distance * perMile))});
  };
  const auto quickWork = work(800000, 1150, 4500000);
  const auto quick2Work = work(1200000, 1400, 4200000);
  const auto standardWork = work(110000, 300, 500000);
  const auto wayfinderWork = work(350000, 750, 3000000);
  const auto refinementWork = policy.refinementWorkOverride
      ? std::min(policy.refinementWorkOverride, request.limits.maximumGeneratedStates)
      : work(75000, 180, 280000);
  const auto quickRetryWork = std::min<std::uint64_t>(4500000, quickWork * 2);
  // The native request describes one solver's allowance. Cost each stage
  // against that allowance, and share a separate ceiling across the sequence.
  const auto initialAllowance = std::min(policy.maximumWork, std::max(
      quickWork + quick2Work + standardWork + wayfinderWork + refinementWork,
      quickWork + quick2Work + quickRetryWork));
  auto available = initialAllowance;
  const auto remainingMask = policy.remainingEngines.value_or(policy.enabled) &
      ~EngineBit(RoutingEngine::Combination);
  wr::RoutingResult incumbent, failure;
  auto donor = SequenceEngine::Original;
  bool quickWorkExhausted = false;
  bool quickConsumedAllowance = false;
  bool quick2CoastalFailure = false;
  unsigned tried{};
  bool difficultArrival = false;
  RoutingSequenceAudit audit;
  std::vector<wr::RoutingAttempt> history;

  enum class AttemptKind { Component, Quick3, AutoHandoff, AutoFallback, TrackComparison };
  const auto run = [&](SequenceEngine method, const char* stage, std::uint64_t allowance,
                       std::span<const wr::RouteLeg> prefix = {},
                       AttemptKind kind = AttemptKind::Component) {
    const bool fastRecovery = kind == AttemptKind::Quick3;
    const bool remainingMethod = kind == AttemptKind::AutoFallback;
    const bool autoMethod = remainingMethod || kind == AttemptKind::AutoHandoff;
    const auto bit = EngineBit(SequenceRoutingEngine(method));
    if (request.cancellation.cancelled() ||
        (!fastRecovery && !((autoMethod ? remainingMask : policy.enabled) & bit))) return;
    if (!remainingMethod && !fastRecovery) {
      allowance = std::min(allowance, available);
      if (allowance == 0) return;
      available -= allowance;
    }
    if (!fastRecovery && prefix.empty() &&
        (!policy.allowIndependentFallbacks || remainingMethod || method == SequenceEngine::Wayfinder))
      tried |= bit;
    const auto started = std::chrono::steady_clock::now();
    wr::RoutingResult result;
    try {
      if (fastRecovery) {
        auto recovered = policy.recoverFast();
        if (!recovered) return;
        result = std::move(*recovered);
      } else {
        if constexpr (std::is_invocable_v<Attempt&, SequenceEngine, std::uint64_t,
                                         std::span<const wr::RouteLeg>, bool>)
          result = attempt(method, allowance, prefix, kind == AttemptKind::TrackComparison);
        else
          result = attempt(method, allowance, prefix);
      }
    } catch (const std::bad_alloc&) {
      if (!policy.continueAuto && !AcceptedRoute(incumbent)) throw;
      result.status = wr::RoutingStatus::ResourceLimitReached;
      result.message = "Search reached available memory";
    }
    const auto elapsed = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - started).count();
    result.engineIdentity = fastRecovery ? "quick3" : SequenceEngineId(method);
    if (!autoMethod) result.portfolioEngineIdentity = SequenceEngineId(SequenceEngine::Combination);
    const auto crossings = AcceptedRoute(result) ? localCrossings(result.legs) : 0;
    if (method == SequenceEngine::Quick2) {
      // A coastal retry can retain SearchIncomplete even when the method's
      // cumulative proposal allowance has already been spent.
      const bool exhausted = result.diagnostics.generatedStates >= allowance &&
          (result.status == wr::RoutingStatus::ResourceLimitReached ||
           result.status == wr::RoutingStatus::SearchIncomplete);
      quick2CoastalFailure = crossings >= 2 ||
          (policy.recovery == Policy::Recovery::Coastal && exhausted);
    }
    if (AcceptedRoute(result) &&
        (crossings || wr::distanceNm(result.legs.front().start, request.start) > 1e-6 ||
         wr::distanceNm(result.legs.back().end, request.destination) > 1e-6 ||
         result.legs.front().startTime != request.departure ||
         (!prefix.empty() && (result.legs.size() <= prefix.size() ||
          !std::equal(prefix.begin(), prefix.end(), result.legs.begin(), sameLeg))))) {
      result.validation.passed = false;
      result.status = wr::RoutingStatus::ValidationFailure;
      result.message = crossings ? "Combination rejected a local crossing" :
          "Combination rejected an incomplete route or changed prefix";
    }
    if (method == SequenceEngine::Original && !fastRecovery && !AcceptedRoute(incumbent)) {
      const bool spent = result.diagnostics.generatedStates >= allowance;
      quickWorkExhausted = spent && result.status == wr::RoutingStatus::ResourceLimitReached;
      quickConsumedAllowance = spent &&
          (quickWorkExhausted || result.status == wr::RoutingStatus::SearchIncomplete ||
           result.status == wr::RoutingStatus::NoFeasibleRoute);
    }
    const auto accepted = AcceptedRoute(result);
    if (!accepted && (result.status == wr::RoutingStatus::Complete ||
                      result.status == wr::RoutingStatus::CompleteUsingReverseRecovery ||
                      result.status == wr::RoutingStatus::CompleteUsingFrontierRecovery ||
                      result.status == wr::RoutingStatus::CompleteUsingGraphFallback)) {
      result.status = wr::RoutingStatus::ValidationFailure;
      result.validation.passed = false;
      result.message = "Combination requires a validated arrival";
    }
    const bool better = accepted && !request.cancellation.cancelled() &&
        (!AcceptedRoute(incumbent) || (result.legs.back().endTime < incumbent.legs.back().endTime &&
         (kind == AttemptKind::TrackComparison || method != SequenceEngine::Quick2 ||
          !policy.preferGuidedDeparture ||
          policy.preferGuidedDeparture(result, incumbent))));
    const auto auditLine = audit.Record(result.diagnostics, elapsed);
    history.push_back({fastRecovery ? "Quick3 recovery" : SequenceEngineTitle(method), result.status,
                       std::string(stage) + ": " + result.message + "\n" + auditLine});
    observe(method, stage, result, allowance, prefix.size(), crossings, better, auditLine);
    if (better) {
      if (!AcceptedRoute(incumbent))
        difficultArrival = fastRecovery || remainingMethod ||
            (method != SequenceEngine::Original && method != SequenceEngine::Quick2);
      donor = method;
      incumbent = std::move(result);
    } else if (!accepted) {
      failure = std::move(result);
    }
  };
  run(SequenceEngine::Original, "fast", quickWork);
  if (!AcceptedRoute(incumbent)) {
    const auto allowance = quickConsumedAllowance
        ? std::max(quick2Work, std::min(policy.quick2AllowanceAfterQuickExhaustion,
                                      request.limits.maximumGeneratedStates))
        : quick2Work;
    run(SequenceEngine::Quick2, "quick2-fallback", allowance);
  }
  if (!AcceptedRoute(incumbent) && policy.recoverFast)
    run(SequenceEngine::Original, "quick3-recovery", 0, {}, AttemptKind::Quick3);
  auto lastResortWork = wayfinderWork;
  const bool wayfinderFirst = !AcceptedRoute(incumbent) && !request.cancellation.cancelled() &&
      !policy.dedicatedWayfinderHandoff && policy.offshoreWayfinderFirst && offshore();
  if (!AcceptedRoute(incumbent) && wayfinderFirst)
    run(SequenceEngine::Wayfinder, "wayfinder-fallback", wayfinderWork);
  if (!AcceptedRoute(incumbent)) {
    const bool coastal = policy.recovery != Policy::Recovery::Standard &&
        quick2CoastalFailure && policy.obstructedCoast && !request.cancellation.cancelled() &&
        (policy.enabled & EngineBit(RoutingEngine::Corridor)) &&
        policy.obstructedCoast();
    if (coastal) {
      using Allowance = Policy::CoastalAllowance;
      const auto shared = policy.coastalAllowance == Allowance::ShareStandard;
      const auto reallocate = policy.coastalAllowance == Allowance::ReallocateRecovery && !wayfinderFirst;
      const auto expand = policy.coastalAllowance == Allowance::ExpandRecovery;
      const auto extra = policy.coastalAllowance == Allowance::AddWork || expand;
      const auto extraCoastal = reallocate || expand ? wayfinderWork / 2 : 0;
      if (reallocate) lastResortWork -= extraCoastal;
      const auto coastalWork = (shared ? standardWork - standardWork / 3 : standardWork) + extraCoastal;
      if (extra) available += std::min(coastalWork, policy.maximumWork - initialAllowance);
      run(SequenceEngine::Corridor, "coastal-rescue", coastalWork);
      if (!AcceptedRoute(incumbent) && (shared || extra))
        run(SequenceEngine::Quick, "standard-fallback",
            shared ? standardWork - coastalWork : standardWork);
    } else
      run(SequenceEngine::Quick, "standard-fallback", standardWork);
  }
  if (!AcceptedRoute(incumbent) && policy.continueAuto && policy.dedicatedWayfinderHandoff &&
      (remainingMask & EngineBit(RoutingEngine::Wayfinder))) {
    // Use Wayfinder's existing share so a first arrival still leaves work
    // available for refinement. The Auto tail skips attempts already made.
    run(SequenceEngine::Wayfinder, "auto-wayfinder-handoff", lastResortWork, {}, AttemptKind::AutoHandoff);
  }
  const auto corridorBit = EngineBit(RoutingEngine::Corridor);
  if (!AcceptedRoute(incumbent) && !request.cancellation.cancelled() &&
      policy.continueAuto && policy.prioritizeCoastalCorridor &&
      (remainingMask & corridorBit) && !(tried & corridorBit) &&
      policy.obstructedCoast && policy.obstructedCoast())
    run(SequenceEngine::Corridor, "auto-coastal-fallback", 0, {}, AttemptKind::AutoFallback);
  if (!AcceptedRoute(incumbent) && !wayfinderFirst && !policy.dedicatedWayfinderHandoff)
    run(SequenceEngine::Wayfinder, "wayfinder-fallback", lastResortWork);
  if (!AcceptedRoute(incumbent) && policy.continueAuto) {
    const auto remaining = [&](SequenceEngine method) {
      if (!AcceptedRoute(incumbent) && !(tried & EngineBit(SequenceRoutingEngine(method))))
        run(method, "auto-fallback", 0, {}, AttemptKind::AutoFallback);
    };
    for (const auto method : kMethodOrder) remaining(method);
  }
  const bool refineDeparture = !policy.compareCoastalDeparture &&
      AcceptedRoute(incumbent) && !request.cancellation.cancelled() &&
      donor == SequenceEngine::Quick2 && policy.preferGuidedDeparture &&
      policy.obstructedCoast && policy.obstructedCoast();
  if (refineDeparture)
    run(SequenceEngine::Quick2, "guided-departure-refinement",
        policy.useStandardForGuidedDeparture ? standardWork : refinementWork);
  else if (AcceptedRoute(incumbent) && incumbent.legs.size() > 1 &&
           (!policy.refineDifficultOnly || difficultArrival)) {
    if (policy.retryExhaustedQuick && donor == SequenceEngine::Quick2 && quickWorkExhausted &&
        available > quickWork) {
      run(SequenceEngine::Original, "quick-capacity-refinement", quickRetryWork);
    } else if (policy.wayfinderRefinesQuick && donor == SequenceEngine::Original) {
      run(SequenceEngine::Wayfinder, "wayfinder-refinement", refinementWork);
    } else if (policy.refinement == Policy::Refinement::FinerQuick) {
      run(SequenceEngine::Original, "quick-fine-refinement", refinementWork);
    } else if (policy.refinement == Policy::Refinement::AlternativeOffshore) {
      run(SequenceEngine::Alternative, "alternative-offshore-refinement", refinementWork);
    } else {
      const auto count = std::clamp(incumbent.legs.size() * 3 / 5,
                                   std::size_t{1}, incumbent.legs.size() - 1);
      run(SequenceEngine::Quick, "protected-refinement", refinementWork,
          std::span(incumbent.legs).first(count));
    }
  }
  if (policy.compareCoastalDeparture && AcceptedRoute(incumbent) &&
      !request.cancellation.cancelled() &&
      (quick2CoastalFailure || (quickWorkExhausted && donor == SequenceEngine::Quick2)) &&
      policy.obstructedCoast && policy.obstructedCoast()) {
    // Publish the incumbent first and preserve the normal refinement. Only
    // compare the distinct connected-water departure after a difficult search.
    run(SequenceEngine::Quick2, "guided-departure-comparison",
        work(400000, 800, 700000));
  }
  // Protect the normal refinements and their allowances. Compare from the
  // original departure, since the loop may be inside a protected prefix.
  if (donor == SequenceEngine::Original && AcceptedRoute(incumbent) &&
      available && !request.cancellation.cancelled() && wr::poorTrackProgress(incumbent.legs))
    run(SequenceEngine::Quick2, "track-comparison", quick2Work, {}, AttemptKind::TrackComparison);
  auto result = AcceptedRoute(incumbent) ? std::move(incumbent) : std::move(failure);
  if (request.cancellation.cancelled()) CancelRoutingResultKeepingDiagnostics(result);
  result.engineAttempts = std::move(history);
  audit.Finish(result);
  return result;
}
}  // namespace weather_routing::native::combination
