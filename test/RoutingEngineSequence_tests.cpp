// SPDX-License-Identifier: GPL-3.0-or-later
#include <gtest/gtest.h>
#include <bit>
#include <map>
#include "engine/native/RoutingEngineSequence.h"
#include "engine/native/Combination.h"
#include "engine/native/RoutingMethodExecution.h"
#include "original_routing/Engine.h"
#include "quick2_routing/Engine.h"
#include "supercpn/weather_routing/Engine.h"
#include "supercpn/weather_routing/QuickEngine.h"
#include "supercpn/weather_routing/AlternativeEngine.h"

namespace {
namespace wr = supercpn::weather_routing;
namespace native = weather_routing::native;
using native::SequenceEngine;
using weather_routing::RoutingEngine;

wr::RoutingResult Success(int seconds, bool validated = true) {
  wr::RoutingResult result;
  result.status = wr::RoutingStatus::Complete;
  result.validation.passed = validated;
  wr::RouteLeg leg;
  leg.startTime = wr::TimePoint{wr::Duration{1000}};
  leg.endTime = leg.startTime + wr::Duration{seconds};
  result.legs.push_back(leg);
  result.metrics.elapsed = wr::Duration{seconds};
  return result;
}
wr::RoutingResult Failure(
    wr::RoutingStatus status = wr::RoutingStatus::NoFeasibleRoute) {
  wr::RoutingResult result;
  result.status = status;
  result.message = "fixture failure";
  return result;
}

// Issue 75. Schematic crossing off Libya with the reported endpoints. The
// original GRIB and saved track were not included in the report.
wr::RoutingResult GibraltarTrack() {
  auto route = Success(0);
  route.legs.clear();
  const std::array<wr::GeoPoint, 6> points{{
      {32.099682,34.714650}, {34.,24.}, {33.,22.},
      {34.,22.}, {33.,24.}, {36.059195,-5.346120}}};
  for (std::size_t i = 1; i < points.size(); ++i) {
    auto leg = Success(200).legs.front();
    leg.start = points[i-1];
    leg.end = points[i];
    leg.startTime += wr::Duration{200 * static_cast<int>(i-1)};
    leg.endTime = leg.startTime + wr::Duration{200};
    route.legs.push_back(leg);
  }
  route.metrics.elapsed = wr::Duration{1000};
  return route;
}

TEST(TrackProgress, CrossingsBeyondLocalWindowAndAcrossDateLine) {
  const auto route = GibraltarTrack();
  EXPECT_EQ(native::combination::localCrossings(route.legs), 0u);
  EXPECT_TRUE(wr::poorTrackProgress(route.legs));
  EXPECT_TRUE(wr::crossesSailedLeg({1,179}, {-1,-179}, {-1,179}, {1,-179}));
  EXPECT_FALSE(wr::crossesSailedLeg({1,179}, {-1,-179}, {-1,0}, {1,0}));
  EXPECT_FALSE(wr::crossesSailedLeg({1,179}, {-1,-179}, {-1,-179}, {2,-175}));
  EXPECT_FALSE(wr::crossesSailedLeg({0,1}, {0,5}, {0,3}, {0,6}));
}

TEST(TrackProgress, DistinguishesRepeatedReversalsFromOrdinaryTacks) {
  for (bool backwards : {false, true}) {
    std::vector<wr::RouteLeg> legs;
    for (int i = 0; i < 9; ++i) {
      wr::RouteLeg leg;
      const double step = backwards ? .01 : .2;
      leg.start = {step*i, i%2 ? .2 : 0.};
      leg.end = {step*(i+1), i%2 ? 0. : .2};
      legs.push_back(leg);
    }
    EXPECT_EQ(wr::poorTrackProgress(legs), backwards);
    wr::RouteLeg ocean;
    ocean.start = legs.back().end;
    ocean.end = {30., 20.};
    legs.push_back(ocean);
    EXPECT_EQ(wr::poorTrackProgress(legs), backwards);
    if (backwards) {
      wr::RouteLeg wait;
      wait.start = wait.end = legs[4].start;
      wait.stationaryWait = true;
      legs.insert(legs.begin() + 4, wait);
      EXPECT_FALSE(wr::poorTrackProgress(legs));
    }
  }
}

TEST(RoutingEngineSequence, TelAvivGibraltarCompareOnlyOneEnabledAlternative) {
  for (int seconds : {0, 500, 1000, 1100}) {
    std::vector<SequenceEngine> called;
    const auto result = native::RunRoutingEngineSequence(RoutingEngine::Auto, {},
        [&](SequenceEngine method) {
          called.push_back(method);
          if (method == SequenceEngine::Original) return GibraltarTrack();
          return seconds ? Success(seconds) : Failure();
        });
    EXPECT_EQ(called, (std::vector{SequenceEngine::Original, SequenceEngine::Quick2}));
    EXPECT_EQ(result.engineIdentity, seconds == 500 ? "quick2" : "original");
    EXPECT_EQ(result.metrics.elapsed.count(), seconds == 500 ? 500 : 1000);
  }
  const auto onlyQuick = native::RunRoutingEngineSequence(RoutingEngine::Auto, {},
      [](SequenceEngine method) {
        EXPECT_EQ(method, SequenceEngine::Original);
        return GibraltarTrack();
      }, {}, weather_routing::EngineBit(RoutingEngine::Original));
  EXPECT_TRUE(native::AcceptedRoute(onlyQuick));
}

TEST(CombinationRouting, TelAvivGibraltarComparesAfterOrdinaryRefinement) {
  const auto track = GibraltarTrack();
  wr::RoutingRequest request;
  request.start = track.legs.front().start;
  request.destination = track.legs.back().end;
  request.departure = track.legs.front().startTime;
  for (int seconds : {0, 500, 1000, 1100}) {
    int comparisons = 0;
    const auto result = native::combination::Search(request, {}, [] { return false; },
        [&](SequenceEngine method, auto, std::span<const wr::RouteLeg> prefix, bool comparison) {
          if (method == SequenceEngine::Original) return track;
          if (!comparison) return Failure();
          ++comparisons;
          EXPECT_EQ(method, SequenceEngine::Quick2);
          EXPECT_TRUE(prefix.empty());
          auto other = Success(seconds, seconds != 0);
          other.legs.front().start = request.start;
          other.legs.front().end = request.destination;
          return other;
        }, [](auto&&...) {});
    EXPECT_EQ(comparisons, 1);
    EXPECT_EQ(result.engineIdentity, seconds == 500 ? "quick2" : "original");
    EXPECT_EQ(result.metrics.elapsed.count(), seconds == 500 ? 500 : 1000);
  }
}

TEST(CombinationRouting, PublishesFirstArrivalAndKeepsItOnMemoryPressure) {
  wr::RoutingRequest request;
  request.start = {0., 0.};
  request.destination = {0., 1.};
  request.departure = wr::TimePoint{wr::Duration{1000}};
  request.limits.maximumGeneratedStates = 2000000;
  auto initial = Success(200);
  initial.legs.front().start = request.start;
  initial.legs.front().end = {0., .5};
  auto tail = initial.legs.front();
  tail.start = tail.end;
  tail.end = request.destination;
  tail.startTime = tail.endTime;
  tail.endTime += wr::Duration{200};
  initial.legs.push_back(tail);
  std::vector<bool> published;
  int offshoreChecks = 0;
  const auto result = native::combination::Search(request, {true, true},
      [&] { ++offshoreChecks; return true; },
      [&](SequenceEngine method, std::uint64_t, std::span<const wr::RouteLeg>) {
        if (method == SequenceEngine::Wayfinder) throw std::bad_alloc();
        EXPECT_EQ(method, SequenceEngine::Original);
        return initial;
      }, [&](auto, auto, const auto&, auto, auto, auto, bool publish, const auto&) {
        published.push_back(publish);
      });
  EXPECT_EQ(offshoreChecks, 0);
  EXPECT_EQ(published, (std::vector<bool>{true, false}));
  EXPECT_TRUE(native::AcceptedRoute(result));
  EXPECT_EQ(result.legs.back().endTime, tail.endTime);
}

TEST(CombinationRouting, ConservesPassageAllowanceAndRunsDifferentOffshoreOrder) {
  wr::RoutingRequest request;
  request.start = {0., 0.};
  request.destination = {0., 9.};
  request.limits.maximumGeneratedStates = 3000000;
  std::uint64_t used = 0;
  std::vector<SequenceEngine> methods;
  const auto result = native::combination::Search(request, {true, false, 3800000}, [] { return true; },
      [&](SequenceEngine method, std::uint64_t slice, std::span<const wr::RouteLeg>) {
        methods.push_back(method);
        used += slice;
        return Failure(wr::RoutingStatus::ResourceLimitReached);
      }, [](auto&&...) {});
  EXPECT_EQ(methods, (std::vector{SequenceEngine::Original, SequenceEngine::Quick2, SequenceEngine::Wayfinder}));
  EXPECT_EQ(used, 3800000U);
  EXPECT_EQ(result.status, wr::RoutingStatus::ResourceLimitReached);
}

TEST(CombinationRouting, ComponentCompletionWithoutValidationCannotBeDelivered) {
  wr::RoutingRequest request;
  request.start = {0., 0.};
  request.destination = {0., .1};
  request.limits.maximumGeneratedStates = 1000000;
  const auto result = native::combination::Search(request, {}, [] { return false; },
      [](auto, auto, std::span<const wr::RouteLeg>) { return Success(100, false); },
      [](auto, auto, const auto&, auto, auto, auto, bool publish, const auto&) {
        EXPECT_FALSE(publish);
      });
  EXPECT_EQ(result.status, wr::RoutingStatus::ValidationFailure);
  EXPECT_FALSE(native::AcceptedRoute(result));
}

TEST(CombinationRouting, DedicatedWayfinderRunsOnceBeforeTheOtherAutoFallbacks) {
  wr::RoutingRequest request;
  request.destination = {0., 8.};
  request.departure = wr::TimePoint{wr::Duration{1000}};
  request.limits.maximumGeneratedStates = 3000000;
  native::combination::Policy policy;
  policy.continueAuto = true;
  policy.dedicatedWayfinderHandoff = true;
  policy.prioritizeCoastalCorridor = true;
  policy.obstructedCoast = [] { return true; };
  std::vector<SequenceEngine> attempts;
  const auto result = native::combination::Search(request, policy, [] { return false; },
      [&](SequenceEngine method, std::uint64_t allowance, std::span<const wr::RouteLeg>) {
        attempts.push_back(method);
        if (method == SequenceEngine::Wayfinder) {
          EXPECT_GT(allowance, 0U);
          EXPECT_LE(allowance, request.limits.maximumGeneratedStates);
        }
        if (method != SequenceEngine::Corridor) return Failure();
        auto route = Success(600);
        route.legs.front().start = request.start;
        route.legs.front().end = request.destination;
        return route;
      }, [](auto&&...) {});
  EXPECT_EQ(attempts, (std::vector{SequenceEngine::Original, SequenceEngine::Quick2,
                                  SequenceEngine::Quick, SequenceEngine::Wayfinder,
                                  SequenceEngine::Corridor}));
  EXPECT_TRUE(native::AcceptedRoute(result));
}

TEST(CombinationRouting, ComparesConnectedWaterAfterPublishingTheFirstCleanRoute) {
  wr::RoutingRequest request;
  request.destination = {0., 1.};
  request.departure = wr::TimePoint{wr::Duration{1000}};
  request.limits.maximumGeneratedStates = 3000000;
  native::combination::Policy policy;
  policy.continueAuto = true;
  policy.refineDifficultOnly = true;
  policy.compareCoastalDeparture = true;
  policy.quick2AllowanceAfterQuickExhaustion = 2000000;
  policy.obstructedCoast = [] { return true; };
  auto route = Success(600);
  route.legs.front().start = request.start;
  route.legs.front().end = request.destination;
  for (const int comparisonTime : {500, 700}) {
    std::vector<int> published;
    unsigned quick2Attempts = 0;
    const auto result = native::combination::Search(request, policy, [] { return false; },
        [&](SequenceEngine method, std::uint64_t allowance, std::span<const wr::RouteLeg>) {
          if (method == SequenceEngine::Original) {
            auto exhausted = Failure(wr::RoutingStatus::ResourceLimitReached);
            exhausted.diagnostics.generatedStates = allowance;
            return exhausted;
          }
          EXPECT_EQ(method, SequenceEngine::Quick2);
          if (quick2Attempts++ == 0) {
            EXPECT_EQ(allowance, 2000000U);
            return route;
          }
          EXPECT_EQ(published, (std::vector<int>{600}));
          auto refined = route;
          refined.legs.front().endTime = request.departure + wr::Duration{comparisonTime};
          refined.metrics.elapsed = wr::Duration{comparisonTime};
          return refined;
        }, [&](auto, auto, const auto& candidate, auto, auto, auto, bool publish, const auto&) {
          if (publish) published.push_back(candidate.metrics.elapsed.count());
        });
    EXPECT_EQ(quick2Attempts, 2U);
    EXPECT_TRUE(native::AcceptedRoute(result));
    EXPECT_EQ(result.metrics.elapsed, wr::Duration{std::min(600, comparisonTime)});
    EXPECT_EQ(published.size(), comparisonTime < 600 ? 2U : 1U);
  }
}

TEST(CombinationRouting, CoastalSchedulesShareOrAddOnlyTheStandardAllowance) {
  using Policy = native::combination::Policy;
  wr::RoutingRequest request;
  request.start = {0., 0.};
  request.destination = {0., .5};
  request.limits.maximumGeneratedStates = 1000000;
  const auto allocations = [&](Policy::CoastalAllowance coastalAllowance) {
    Policy policy;
    policy.recovery = Policy::Recovery::Coastal;
    policy.coastalAllowance = coastalAllowance;
    policy.obstructedCoast = [] { return true; };
    std::map<SequenceEngine, std::uint64_t> work;
    native::combination::Search(request, policy, [] { return false; },
        [&](SequenceEngine method, std::uint64_t allowance, std::span<const wr::RouteLeg>) {
          work.emplace(method, allowance);
          auto exhausted = Failure(method == SequenceEngine::Quick2
              ? wr::RoutingStatus::SearchIncomplete : wr::RoutingStatus::ResourceLimitReached);
          exhausted.diagnostics.generatedStates = allowance;
          return exhausted;
        }, [](auto&&...) {});
    return work;
  };
  const auto swap = allocations(Policy::CoastalAllowance::ReplaceStandard);
  const auto shared = allocations(Policy::CoastalAllowance::ShareStandard);
  const auto extra = allocations(Policy::CoastalAllowance::AddWork);
  const auto reallocated = allocations(Policy::CoastalAllowance::ReallocateRecovery);
  const auto expanded = allocations(Policy::CoastalAllowance::ExpandRecovery);
  EXPECT_FALSE(swap.contains(SequenceEngine::Quick));
  EXPECT_EQ(shared.at(SequenceEngine::Quick) + shared.at(SequenceEngine::Corridor),
            swap.at(SequenceEngine::Corridor));
  EXPECT_EQ(extra.at(SequenceEngine::Quick), swap.at(SequenceEngine::Corridor));
  EXPECT_EQ(extra.at(SequenceEngine::Corridor), swap.at(SequenceEngine::Corridor));
  EXPECT_EQ(shared.at(SequenceEngine::Quick2), swap.at(SequenceEngine::Quick2));
  EXPECT_EQ(extra.at(SequenceEngine::Wayfinder), swap.at(SequenceEngine::Wayfinder));
  EXPECT_EQ(reallocated.at(SequenceEngine::Corridor) + reallocated.at(SequenceEngine::Wayfinder),
            swap.at(SequenceEngine::Corridor) + swap.at(SequenceEngine::Wayfinder));
  EXPECT_EQ(expanded.at(SequenceEngine::Corridor), reallocated.at(SequenceEngine::Corridor));
  EXPECT_EQ(expanded.at(SequenceEngine::Wayfinder), swap.at(SequenceEngine::Wayfinder));
}

TEST(CombinationRouting, ValidatedWaitDoesNotTriggerCoastalRecovery) {
  using Policy = native::combination::Policy;
  wr::RoutingRequest request;
  request.start = {0., 0.};
  request.destination = {0., .5};
  request.departure = wr::TimePoint{wr::Duration{1000}};
  request.limits.maximumGeneratedStates = 1000000;
  Policy policy;
  policy.recovery = Policy::Recovery::Coastal;
  int coastalChecks = 0;
  policy.obstructedCoast = [&] { ++coastalChecks; return true; };
  auto clean = Success(100);
  clean.legs.front().start = clean.legs.front().end = request.start;
  clean.legs.front().stationaryWait = true;
  auto sailing = clean.legs.front();
  sailing.startTime = sailing.endTime;
  sailing.endTime += wr::Duration{3600};
  sailing.end = request.destination;
  sailing.stationaryWait = false;
  clean.legs.push_back(sailing);
  const auto result = native::combination::Search(request, policy, [] { return false; },
      [&](SequenceEngine method, auto, std::span<const wr::RouteLeg>) {
        EXPECT_NE(method, SequenceEngine::Corridor);
        return method == SequenceEngine::Quick2 ? clean : Failure();
      }, [](auto&&...) {});
  EXPECT_EQ(coastalChecks, 0);
  ASSERT_TRUE(native::AcceptedRoute(result));
  EXPECT_TRUE(result.legs.front().stationaryWait);
}

TEST(CombinationRouting, RejectsCrossingBeforePublishingAndTriesQuick2) {
  wr::RoutingRequest request;
  request.start = {0., 0.};
  request.destination = {0., .1};
  request.departure = wr::TimePoint{wr::Duration{1000}};
  request.limits.maximumGeneratedStates = 2500000;
  const std::array<wr::GeoPoint,4> positions{{request.start,{.1,.1},{.1,0.},request.destination}};
  auto crossing = Success(200);
  crossing.legs.clear();
  for (std::size_t index=0; index+1<positions.size(); ++index) {
    auto leg=Success(200).legs.front();
    leg.start=positions[index];
    leg.end=positions[index+1];
    leg.startTime += wr::Duration{200*static_cast<long long>(index)};
    leg.endTime += wr::Duration{200*static_cast<long long>(index)};
    crossing.legs.push_back(leg);
  }
  auto direct = Success(800);
  direct.legs.front().start=request.start;
  direct.legs.front().end=request.destination;
  std::vector<SequenceEngine> published;
  const auto result = native::combination::Search(request, {}, [] { return false; },
      [&](SequenceEngine method, auto, std::span<const wr::RouteLeg>) {
        return method == SequenceEngine::Original ? crossing : direct;
      }, [&](auto method, auto, const auto&, auto, auto, auto count, bool better, const auto&) {
        if (method == SequenceEngine::Original) {
          EXPECT_EQ(count, 1U);
        }
        if (better) published.push_back(method);
      });
  EXPECT_EQ(published, (std::vector{SequenceEngine::Quick2}));
  EXPECT_EQ(result.engineIdentity, "quick2");
  EXPECT_EQ(result.portfolioEngineIdentity, "combination");
}

TEST(CombinationRouting, TrialContinuesWithEnabledMethodsWithoutRepeatingTheCore) {
  using namespace weather_routing;
  RoutingEngineSettings settings;
  settings.SetEngineId("auto");
  settings.autoEngines = EngineBit(RoutingEngine::Original) |
      EngineBit(RoutingEngine::Wayfinder) | EngineBit(RoutingEngine::Corridor) |
      EngineBit(RoutingEngine::Atlas);
  settings.allEngines = EngineBit(RoutingEngine::Main);
  EXPECT_EQ(settings.EngineId(), "auto");
  EXPECT_EQ(EngineFromSelection(EngineSelection(settings.engine)), settings.engine);
  EXPECT_EQ(settings.SelectedEngines(), settings.autoEngines);
  wr::RoutingRequest request;
  request.destination = {0., 1.};
  request.departure = wr::TimePoint{wr::Duration{1000}};
  request.limits.maximumGeneratedStates = 3000000;
  native::combination::Policy policy;
  policy.enabled = settings.SelectedEngines();
  policy.continueAuto = true;
  policy.prioritizeCoastalCorridor = true;
  policy.obstructedCoast = [] { return true; };
  std::vector<SequenceEngine> invoked;
  const auto route = native::combination::Search(request, policy, [] { return false; },
      [&](SequenceEngine method, std::uint64_t allowance, std::span<const wr::RouteLeg>) {
        invoked.push_back(method);
        if (method != SequenceEngine::Atlas) return Failure();
        EXPECT_EQ(allowance, 0U);
        auto accepted = Success(500);
        accepted.legs.front().end = request.destination;
        return accepted;
      }, [](auto&&...) {});
  EXPECT_EQ(invoked, (std::vector{SequenceEngine::Original, SequenceEngine::Corridor,
                                SequenceEngine::Wayfinder, SequenceEngine::Atlas}));
  EXPECT_TRUE(native::AcceptedRoute(route));
  EXPECT_EQ(route.engineIdentity, "atlas");
}

TEST(CombinationRouting, AutoCheckboxesAllowOnlySelectedIndependentFallbacks) {
  using namespace weather_routing;
  wr::RoutingRequest request;
  request.destination = {0., 1.};
  request.departure = wr::TimePoint{wr::Duration{1000}};
  request.limits.maximumGeneratedStates = 3000000;
  native::combination::Policy policy;
  policy.enabled = kCombinationEngines;
  policy.remainingEngines = EngineBit(RoutingEngine::Combination) |
      EngineBit(RoutingEngine::Wayfinder) | EngineBit(RoutingEngine::Original) |
      EngineBit(RoutingEngine::Alternative);
  policy.continueAuto = true;
  policy.dedicatedWayfinderHandoff = true;
  policy.allowIndependentFallbacks = true;
  std::vector<SequenceEngine> independent;
  const auto route = native::combination::Search(request, policy, [] { return false; },
      [&](SequenceEngine engine, std::uint64_t allowance, std::span<const wr::RouteLeg>) {
        if (allowance) return Failure();
        independent.push_back(engine);
        if (engine != SequenceEngine::Alternative) return Failure();
        auto accepted = Success(500);
        accepted.legs.front().end = request.destination;
        return accepted;
      }, [](auto&&...) {});
  EXPECT_EQ(independent, (std::vector{SequenceEngine::Original, SequenceEngine::Alternative}));
  EXPECT_TRUE(native::AcceptedRoute(route));
  EXPECT_EQ(route.engineIdentity, "alternative");
  EXPECT_TRUE(route.portfolioEngineIdentity.empty());
}

TEST(CombinationRouting, TrialRetainsFirstArrivalThroughSlowerOrStoppedRefinement) {
  wr::RoutingRequest request;
  request.destination = {0., 1.};
  request.departure = wr::TimePoint{wr::Duration{1000}};
  request.limits.maximumGeneratedStates = 3000000;
  auto initial = Success(200);
  initial.legs.front().end = {0., .5};
  auto tail = initial.legs.front();
  tail.start = tail.end;
  tail.end = request.destination;
  tail.startTime = tail.endTime;
  tail.endTime += wr::Duration{200};
  initial.legs.push_back(tail);
  const auto run = [&](bool stopRefinement, bool cancelRoute) {
    auto current = request;
    native::combination::Policy policy;
    policy.continueAuto = true;
    policy.refineDifficultOnly = true;
    policy.dedicatedWayfinderHandoff = true;
    std::vector<bool> published;
    auto result = native::combination::Search(current, policy, [] { return false; },
        [&](SequenceEngine method, auto, std::span<const wr::RouteLeg> prefix) {
          if (method == SequenceEngine::Wayfinder) return initial;
          if (prefix.empty()) return Failure();
          EXPECT_EQ(published, (std::vector<bool>{false, false, false, true}));
          if (cancelRoute) current.cancellation.cancel();
          if (stopRefinement || cancelRoute) return Failure(wr::RoutingStatus::Cancelled);
          auto slower = initial;
          slower.legs.back().endTime += wr::Duration{1};
          return slower;
        }, [&](auto, auto, const auto&, auto, auto, auto, bool display, const auto&) {
          published.push_back(display);
        });
    EXPECT_EQ(published, (std::vector<bool>{false, false, false, true, false}));
    return result;
  };
  for (bool stop : {false, true}) {
    const auto result = run(stop, false);
    ASSERT_TRUE(native::AcceptedRoute(result));
    EXPECT_EQ(result.legs.back().endTime, tail.endTime);
    EXPECT_EQ(result.engineIdentity, "wayfinder");
    EXPECT_TRUE(result.portfolioEngineIdentity.empty());
  }
  const auto cancelled = run(false, true);
  EXPECT_EQ(cancelled.status, wr::RoutingStatus::Cancelled);
  EXPECT_TRUE(cancelled.legs.empty());
}

TEST(RoutingEngineSequence, AutoAndAllSkipRetiredCowboyInSavedMembership) {
  using namespace weather_routing;
  EXPECT_EQ(kFirstInstallEnginesMask & kRetiredCowboyEngineBit, 0U);
  EXPECT_EQ(EngineBit(RoutingEngine::Wayfinder), 1U << 9);
  EXPECT_EQ(EngineBit(RoutingEngine::QuickOld), 0U);
  const unsigned selected = kRetiredCowboyEngineBit |
      EngineBit(RoutingEngine::Original) | EngineBit(RoutingEngine::Wayfinder);
  for (auto mode : {RoutingEngine::Auto, RoutingEngine::All}) {
    std::vector<SequenceEngine> calls;
    const auto result = native::RunRoutingEngineSequence(mode, {}, [&](auto engine) {
      calls.push_back(engine);
      return engine == SequenceEngine::Wayfinder ? Success(100) : Failure();
    }, {}, selected);
    const auto expected = mode == RoutingEngine::Auto
        ? std::vector{SequenceEngine::Wayfinder}
        : std::vector{SequenceEngine::Wayfinder, SequenceEngine::Original};
    EXPECT_EQ(calls, expected);
    EXPECT_EQ(result.engineIdentity, "wayfinder");
  }
}

TEST(RoutingEngineSequence, CowboyOnlyMembershipUsesCurrentDefaults) {
  std::vector<SequenceEngine> calls;
  const auto result = native::RunRoutingEngineSequence(RoutingEngine::All, {},
      [&](auto engine) {
        calls.push_back(engine);
        return Success(100);
      },
      {}, weather_routing::kRetiredCowboyEngineBit);
  EXPECT_TRUE(native::AcceptedRoute(result));
  EXPECT_TRUE(std::ranges::equal(calls, native::kMethodOrder));
  EXPECT_EQ(result.engineAttempts.size(), native::kMethodOrder.size());
}

TEST(RoutingEngineSequence, AutoStopsAtQuickSuccess) {
  std::vector<SequenceEngine> calls;
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::Auto, {}, [&](auto engine) {
        calls.push_back(engine);
        return Success(100);
      });
  EXPECT_EQ(calls, (std::vector{SequenceEngine::Original}));
  EXPECT_EQ(result.engineIdentity, "original");
}
TEST(RoutingEngineSequence, CompletionIsSkippedAfterAutoSuccess) {
  unsigned recoveries=0;
  auto result=native::RunRoutingEngineSequence(RoutingEngine::Auto,{},
      [](auto) { return Success(100); },{},weather_routing::kSelectableEnginesMask,
      [&]() -> std::optional<wr::RoutingResult> { ++recoveries;return Success(50); });
  EXPECT_TRUE(native::AcceptedRoute(result));
  EXPECT_EQ(recoveries,0U);
}
TEST(RoutingEngineSequence, AutoCanCompleteBeforeRunningTheLaterMethods) {
  std::vector<SequenceEngine> calls;
  auto result=native::RunRoutingEngineSequence(RoutingEngine::Auto,{},
      [&](auto engine) { calls.push_back(engine);return Failure(); },{},
      weather_routing::EngineBit(RoutingEngine::Original) |
          weather_routing::EngineBit(RoutingEngine::Quick2) |
          weather_routing::EngineBit(RoutingEngine::Quick),
      []() -> std::optional<wr::RoutingResult> { return Success(200); });
  EXPECT_TRUE(native::AcceptedRoute(result));
  EXPECT_EQ(result.engineIdentity,"quick3");
  EXPECT_EQ(calls,(std::vector{SequenceEngine::Original,SequenceEngine::Quick2}));
  ASSERT_EQ(result.engineAttempts.size(),3U);
  EXPECT_EQ(result.engineAttempts.back().engine,"Quick3 recovery");
}
TEST(RoutingEngineSequence, CancellationAfterCompletionDiscardsRouteAndKeepsAttemptHistory) {
  wr::CancellationToken cancel;
  auto result=native::RunRoutingEngineSequence(RoutingEngine::Auto,cancel,
      [](auto) { return Failure(); }, {},
      weather_routing::EngineBit(RoutingEngine::Original) |
          weather_routing::EngineBit(RoutingEngine::Quick2),
      [&]() -> std::optional<wr::RoutingResult>{cancel.cancel();return Success(100);});
  EXPECT_EQ(result.status,wr::RoutingStatus::Cancelled);
  EXPECT_TRUE(result.legs.empty());
  EXPECT_EQ(result.engineAttempts.size(),3U);
  EXPECT_EQ(result.attemptFailures.size(),2U);
}
TEST(RoutingEngineSequence, AllRetainsRecoveryAndContinuesItsComparison) {
  unsigned calls=0;
  auto result=native::RunRoutingEngineSequence(RoutingEngine::All,{},
      [&](auto engine) { ++calls;return engine==SequenceEngine::Main?Success(150):Failure(); },{},
      weather_routing::kSelectableEnginesMask,
      []() -> std::optional<wr::RoutingResult> { return Success(200); });
  EXPECT_TRUE(native::AcceptedRoute(result));
  EXPECT_EQ(result.engineIdentity,"main");
  EXPECT_EQ(calls, native::kMethodOrder.size());
  EXPECT_EQ(result.engineAttempts.size(), native::kMethodOrder.size() + 1);
}
TEST(RoutingEngineSequence, FailedRecoveryDoesNotHideACompletedAllResult) {
  auto result=native::RunRoutingEngineSequence(RoutingEngine::All,{},
      [](auto engine) { return engine==SequenceEngine::Quick2?Success(150):Failure(); },{},
      weather_routing::kSelectableEnginesMask,
      []() -> std::optional<wr::RoutingResult> { return Failure(); });
  EXPECT_TRUE(native::AcceptedRoute(result));
  EXPECT_EQ(result.engineIdentity,"quick2");
}
TEST(RoutingEngineSequence, AutoStopsAtValidatedQuick2) {
  std::vector<SequenceEngine> calls;
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::Auto, {}, [&](auto engine) {
        calls.push_back(engine);
        if (engine == SequenceEngine::Original) return Failure();
        if (engine == SequenceEngine::Quick2) return Success(41000);
        if (engine == SequenceEngine::Quick) return Success(19000);
        ADD_FAILURE() << "Auto should stop after accepted Quick2";
        return Failure();
      });
  EXPECT_EQ(calls, (std::vector{SequenceEngine::Original, SequenceEngine::Quick2}));
  EXPECT_EQ(result.engineIdentity, "quick2");
  EXPECT_EQ(result.metrics.elapsed.count(), 41000);
}
TEST(RoutingEngineSequence, AutoDoesNotRunLaterEnginesAfterQuick2) {
  for (bool standardSucceeds : {false, true}) {
    std::vector<SequenceEngine> calls;
    const auto result = native::RunRoutingEngineSequence(
        RoutingEngine::Auto, {}, [&](auto engine) {
          calls.push_back(engine);
          if (engine == SequenceEngine::Quick2) return Success(100);
          if (engine == SequenceEngine::Quick && standardSucceeds) return Success(200);
          return Failure();
        });
    EXPECT_EQ(result.engineIdentity, "quick2");
    EXPECT_TRUE(native::AcceptedRoute(result));
    EXPECT_EQ(std::find(calls.begin(), calls.end(), SequenceEngine::Quick), calls.end());
    EXPECT_EQ(calls.size(), 2U);
  }
}
TEST(RoutingEngineSequence, MembershipSkipsUncheckedAndCanEnableAlternativeInAuto) {
  std::vector<SequenceEngine> calls;
  const auto mask = weather_routing::EngineBit(RoutingEngine::Quick2) |
                    weather_routing::EngineBit(RoutingEngine::Alternative);
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::Auto, {}, [&](auto engine) {
        calls.push_back(engine);
        return Success(engine == SequenceEngine::Quick2 ? 200 : 100);
      }, {}, mask);
  EXPECT_EQ(calls, (std::vector{SequenceEngine::Quick2}));
  EXPECT_EQ(result.engineIdentity, "quick2");
}
TEST(RoutingEngineSequence, EmptyMembershipNeverSilentlyRunsAnEngine) {
  int calls = 0;
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::All, {}, [&](auto) { ++calls; return Success(100); }, {}, 0);
  EXPECT_EQ(calls, 0);
  EXPECT_EQ(result.status, wr::RoutingStatus::InvalidVesselConfiguration);
}
TEST(RoutingEngineSequence, ExperimentalAtlasIsOptInAndPrecedesProfessional) {
  EXPECT_EQ(weather_routing::kAutoEnginesMask, 23U);
  EXPECT_EQ(weather_routing::kAllEnginesMask, 31U);
  const auto atlas = weather_routing::EngineBit(RoutingEngine::Atlas);
  ASSERT_EQ(atlas, 32U);
  EXPECT_EQ(atlas & weather_routing::kAutoEnginesMask, 0U);
  EXPECT_EQ(atlas & weather_routing::kAllEnginesMask, 0U);
  std::vector<SequenceEngine> calls;
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::Auto, {}, [&](auto engine) {
        calls.push_back(engine);
        return Success(100);
      }, {}, atlas | weather_routing::EngineBit(RoutingEngine::Main));
  EXPECT_EQ(calls, (std::vector{SequenceEngine::Atlas}));
  EXPECT_EQ(result.engineIdentity, "atlas");
}
TEST(RoutingEngineSequence, AllCanSelectAtlasForQualityAndRejectItsInvalidRoute) {
  for (bool validated : {false, true}) {
    std::vector<SequenceEngine> calls;
    const auto result = native::RunRoutingEngineSequence(
        RoutingEngine::All, {}, [&](auto engine) {
          calls.push_back(engine);
          auto route = Success(engine == SequenceEngine::Atlas ? 90 : 100,
                               engine != SequenceEngine::Atlas || validated);
          if (engine == SequenceEngine::Combination) route.engineIdentity = "original";
          return route;
        }, {}, weather_routing::kSelectableEnginesMask);
    EXPECT_TRUE(std::ranges::equal(calls, native::kMethodOrder));
    EXPECT_EQ(calls.back(), SequenceEngine::Main);
    EXPECT_EQ(result.engineIdentity, validated ? "atlas" : "original");
  }
}
TEST(RoutingEngineSequence, RejectedAtlasInAutoFallsBackToProfessional) {
  std::vector<SequenceEngine> calls;
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::Auto, {}, [&](auto engine) {
        calls.push_back(engine);
        return Success(100, engine != SequenceEngine::Atlas);
      }, {}, weather_routing::EngineBit(RoutingEngine::Atlas) |
             weather_routing::EngineBit(RoutingEngine::Main));
  EXPECT_EQ(calls, (std::vector{SequenceEngine::Atlas, SequenceEngine::Main}));
  EXPECT_EQ(result.engineIdentity, "main");
}
TEST(RoutingEngineSequence, AutoStopsAtWayfinderWhenCombinationFails) {
  std::vector<SequenceEngine> calls;
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::Auto, {}, [&](auto engine) {
        calls.push_back(engine);
        if (engine == SequenceEngine::Combination)
          return Failure(wr::RoutingStatus::SearchIncomplete);
        return Success(100);
      }, {}, weather_routing::kSelectableEnginesMask);
  EXPECT_EQ(calls, (std::vector{SequenceEngine::Combination, SequenceEngine::Wayfinder}));
  EXPECT_EQ(result.engineIdentity, "wayfinder");
}
TEST(RoutingEngineSequence, AutoFallsBackOnMissingWavesAndStopsAtStandard) {
  std::vector<SequenceEngine> calls;
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::Auto, {}, [&](auto engine) {
        calls.push_back(engine);
        return engine == SequenceEngine::Original || engine == SequenceEngine::Quick2
                   ? Failure(wr::RoutingStatus::WaveDataRequired)
                   : Success(engine == SequenceEngine::Quick2 ? 200 : 100);
      });
  EXPECT_EQ(calls,
            (std::vector{SequenceEngine::Original, SequenceEngine::Quick2, SequenceEngine::Quick}));
  EXPECT_EQ(result.engineIdentity, "quick");
}
TEST(RoutingEngineSequence,
     AutoRetriesRejectedCompleteRoutesAndNeverCallsAlternative) {
  std::vector<SequenceEngine> calls;
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::Auto, {}, [&](auto engine) {
        calls.push_back(engine);
        return engine == SequenceEngine::Main ? Success(300)
                                              : Success(100, false);
      });
  EXPECT_EQ(calls, (std::vector{SequenceEngine::Original, SequenceEngine::Quick2, SequenceEngine::Quick,
                                SequenceEngine::Main}));
  EXPECT_EQ(result.engineIdentity, "main");
  EXPECT_TRUE(result.validation.passed);
}
TEST(RoutingEngineSequence, AllRunsFiveAndChoosesEarliestValidatedArrival) {
  std::vector<SequenceEngine> calls;
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::All, {}, [&](auto engine) {
        calls.push_back(engine);
        if (engine == SequenceEngine::Original) return Success(100, false);
        if (engine == SequenceEngine::Quick) return Success(300);
        if (engine == SequenceEngine::Alternative) return Success(200);
        return Failure(wr::RoutingStatus::ResourceLimitReached);
      });
  EXPECT_EQ(calls,
            (std::vector{SequenceEngine::Original, SequenceEngine::Quick2, SequenceEngine::Quick,
                         SequenceEngine::Alternative, SequenceEngine::Main}));
  EXPECT_EQ(result.engineIdentity, "alternative");
  EXPECT_EQ(result.metrics.elapsed.count(), 200);
}
TEST(RoutingEngineSequence,
     AllComparesArrivalTimesRatherThanUntrustedSummaryMetrics) {
  const auto result =
      native::RunRoutingEngineSequence(RoutingEngine::All, {}, [](auto engine) {
        auto result = Success(engine == SequenceEngine::Main ? 100 : 200);
        result.metrics.elapsed =
            wr::Duration{engine == SequenceEngine::Original ? 1 : 999};
        return result;
      });
  EXPECT_EQ(result.engineIdentity, "main");
}
TEST(RoutingEngineSequence, EqualArrivalsPreferEarlierEngineDeterministically) {
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::All, {}, [](auto) { return Success(100); });
  EXPECT_EQ(result.engineIdentity, "original");
}
TEST(RoutingEngineSequence, CompleteWithoutLegsIsRejected) {
  const auto result =
      native::RunRoutingEngineSequence(RoutingEngine::All, {}, [](auto) {
        auto result = Success(100);
        result.legs.clear();
        return result;
      });
  EXPECT_EQ(result.status, wr::RoutingStatus::ValidationFailure);
}
TEST(RoutingEngineSequence,
     CancellationDiscardsEarlierSuccessAndStopsSequence) {
  wr::CancellationToken token;
  std::vector<SequenceEngine> calls;
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::All, token, [&](auto engine) {
        calls.push_back(engine);
        if (engine == SequenceEngine::Quick) token.cancel();
        return Success(100);
      });
  EXPECT_EQ(calls.size(), 3u);
  EXPECT_EQ(result.status, wr::RoutingStatus::Cancelled);
}
TEST(RoutingEngineSequence, AlreadyCancelledDoesNotStartAnyEngine) {
  wr::CancellationToken token;
  token.cancel();
  int calls = 0;
  const auto result =
      native::RunRoutingEngineSequence(RoutingEngine::Auto, token, [&](auto) {
        ++calls;
        return Success(100);
      });
  EXPECT_EQ(calls, 0);
  EXPECT_EQ(result.status, wr::RoutingStatus::Cancelled);
}
TEST(RoutingEngineSequence, CancellationBetweenMethodsPreservesKnownWork) {
  wr::CancellationToken token;
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::All, token, [](auto) {
        auto route = Success(100);
        route.diagnostics.generatedStates = 123;
        route.diagnostics.retainedStates = 45;
        route.diagnostics.landChecks = 678;
        route.diagnostics.validationSamples = 9;
        return route;
      }, [&](auto, const auto&) { token.cancel(); });
  EXPECT_EQ(result.status, wr::RoutingStatus::Cancelled);
  EXPECT_TRUE(result.legs.empty());
  EXPECT_EQ(result.diagnostics.generatedStates, 123U);
  EXPECT_EQ(result.diagnostics.retainedStates, 45U);
  EXPECT_EQ(result.diagnostics.landChecks, 678U);
  EXPECT_EQ(result.diagnostics.validationSamples, 9U);
  ASSERT_EQ(result.engineAttempts.size(), 1U);
  EXPECT_NE(result.engineAttempts[0].detail.find("Elapsed wall time"), std::string::npos);
}
TEST(RoutingEngineSequence, CancelledMethodIsIncludedWithoutErasingPriorCounts) {
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::Auto, {}, [](auto engine) {
        auto route = Failure(engine == SequenceEngine::Quick2
            ? wr::RoutingStatus::Cancelled : wr::RoutingStatus::ResourceLimitReached);
        route.diagnostics.generatedStates = engine == SequenceEngine::Original ? 100 : 20;
        route.diagnostics.retainedStates = engine == SequenceEngine::Original ? 15 : 10;
        return route;
      });
  EXPECT_EQ(result.status, wr::RoutingStatus::Cancelled);
  EXPECT_EQ(result.diagnostics.generatedStates, 120U);
  EXPECT_EQ(result.diagnostics.retainedStates, 15U); // Peak returned count, not a sum.
  ASSERT_EQ(result.engineAttempts.size(), 2U);
  EXPECT_EQ(result.engineAttempts.back().status, wr::RoutingStatus::Cancelled);
  ASSERT_FALSE(result.diagnostics.stageStopReasons.empty());
  EXPECT_NE(result.diagnostics.stageStopReasons.back().find("generated states 120"), std::string::npos);
}
TEST(RoutingEngineSequence, AllAccountingDoesNotChangeWinningRouteCounters) {
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::All, {}, [](auto engine) {
        auto route = Success(engine == SequenceEngine::Original ? 100 : 200);
        route.diagnostics.generatedStates = engine == SequenceEngine::Original ? 10 : 20;
        return route;
      }, {}, weather_routing::EngineBit(RoutingEngine::Original) |
             weather_routing::EngineBit(RoutingEngine::Quick));
  EXPECT_EQ(result.engineIdentity, "original");
  EXPECT_EQ(result.metrics.elapsed.count(), 100);
  EXPECT_EQ(result.diagnostics.generatedStates, 10U);
  ASSERT_EQ(result.engineAttempts.size(), 2U);
  EXPECT_NE(result.diagnostics.stageStopReasons.back().find("generated states 30"), std::string::npos);
}
TEST(RoutingEngineSequence, FinalCancellationClearsRouteButKeepsDiagnostics) {
  auto result = Success(100);
  result.diagnostics.generatedStates = 123;
  result.diagnostics.stageStopReasons = {"Earlier method work was retained"};
  weather_routing::CancelRoutingResultKeepingDiagnostics(result);
  EXPECT_EQ(result.status, wr::RoutingStatus::Cancelled);
  EXPECT_TRUE(result.legs.empty());
  EXPECT_FALSE(result.validation.passed);
  EXPECT_EQ(result.metrics.elapsed.count(), 0);
  EXPECT_EQ(result.diagnostics.generatedStates, 123U);
  EXPECT_EQ(result.diagnostics.stageStopReasons,
            std::vector<std::string>{"Earlier method work was retained"});
}
TEST(RoutingEngineSequence, FailedSequenceReportsAllAttemptReasons) {
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::Auto, {}, [](auto) { return Failure(); });
  EXPECT_NE(result.message.find("Quick:"), std::string::npos);
  EXPECT_NE(result.message.find("Standard:"), std::string::npos);
  EXPECT_NE(result.message.find("Professional:"), std::string::npos);
  EXPECT_EQ(result.message.find("Alternative:"), std::string::npos);
}
TEST(RoutingEngineSequence,
     AutoProfessionalCeilingDoesNotOverwriteSavedEffort) {
  struct Configuration {
    weather_routing::RoutingEngineSettings EngineSettings;
    int RoutingEffortPercent{150};
  } base;
  base.EngineSettings.engine = RoutingEngine::Auto;
  const auto professional =
      native::ConfigurationForSequenceEngine(base, SequenceEngine::Main);
  EXPECT_EQ(professional.RoutingEffortPercent, 400);
  EXPECT_EQ(professional.EngineSettings.engine, RoutingEngine::Main);
  EXPECT_EQ(base.RoutingEffortPercent, 150);
  EXPECT_EQ(base.EngineSettings.engine, RoutingEngine::Auto);
  base.EngineSettings.engine = RoutingEngine::All;
  EXPECT_EQ(native::ConfigurationForSequenceEngine(base, SequenceEngine::Main)
                .RoutingEffortPercent,
            150);
}

// Real solvers exercise their shared chronological validator, not just the
// selector's callback contract. A short, uniform open-water passage is bounded.
TEST(RoutingEngineSequenceIntegration,
     FiveRealEnginesReturnEarliestValidatedRoute) {
  wr::RoutingRequest request;
  request.start = {60, 0};
  request.destination = {60, 0.1};
  request.departure = wr::TimePoint{wr::Duration{1784419200}};
  wr::PerformanceProfile profile;
  profile.identity = "sequence-fixture";
  profile.rows = {{5, {{0, 0}, {35, 4}, {90, 6}, {180, 5}}},
                  {20, {{0, 0}, {35, 4}, {90, 6}, {180, 5}}}};
  request.vessel.profiles = {profile};
  request.environment.useCurrent = false;
  request.options.timeStep = std::chrono::minutes{15};
  request.options.minimumTimeStep = std::chrono::minutes{5};
  request.options.headingStepDegrees = 10;
  request.options.maximumSearchAngleDegrees = 180;
  request.limits.maximumRouteDuration = std::chrono::hours{6};
  request.limits.maximumGeneratedStates = 100000;
  request.limits.maximumRetainedStates = 20000;
  wr::UniformWeatherProvider::Configuration weather;
  weather.source = wr::EnvironmentalSource::SyntheticTestField;
  weather.windTowardKnots = wr::speedDirectionToVector(12, 180);
  weather.begins = request.departure;
  weather.ends = request.departure + std::chrono::hours{12};
  wr::WaveSample wave;
  wave.available = true;
  wave.significantHeightMetres = 0.5;
  wave.periodSeconds = 8;
  weather.wave = wave;
  wr::RoutingEnvironment environment;
  environment.grib = std::make_shared<wr::UniformWeatherProvider>(weather);
  environment.landAndBoundaries = std::make_shared<wr::OpenWaterProvider>();
  environment.performance = std::make_shared<wr::PolarPerformanceModel>(request.vessel);
  std::map<SequenceEngine, wr::RoutingResult> candidates;
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::All, request.cancellation, [&](auto engine) {
        wr::RoutingResult candidate;
        if (engine == SequenceEngine::Original)
          candidate = original_routing::Engine{}.route(request, environment);
        else if (engine == SequenceEngine::Quick2)
          candidate = quick2_routing::Engine{}.route(request, environment).route;
        else if (engine == SequenceEngine::Quick)
          candidate =
              wr::QuickRoutingEngine{}.route(request, environment).route;
        else if (engine == SequenceEngine::Alternative)
          candidate =
              wr::AlternativeRoutingEngine{}.route(request, environment).route;
        else
          candidate = wr::RoutingEngine{}.route(request, environment);
        candidates.emplace(engine, candidate);
        return candidate;
      });
  ASSERT_EQ(candidates.size(), 5u);
  ASSERT_TRUE(native::AcceptedRoute(result)) << result.message;
  for (const auto& [engine, candidate] : candidates) {
    ASSERT_TRUE(native::AcceptedRoute(candidate))
        << native::SequenceEngineTitle(engine) << ": "
        << wr::toString(candidate.status) << " legs=" << candidate.legs.size()
        << " validation=" << candidate.validation.passed << " "
        << candidate.message;
    // GoogleTest's chrono formatting uses newer macOS runtime APIs.
    // Comparing the integer ticks preserves the check on the macOS 11 target.
    EXPECT_LE(result.legs.back().endTime.time_since_epoch().count(),
              candidate.legs.back().endTime.time_since_epoch().count());
  }
}
}  // namespace
TEST(RoutingEngineSequence, AllRetainsEveryAttemptIncludingFailuresWithSuccessfulWinner) {
  const auto enabled = weather_routing::EngineBit(RoutingEngine::Original) |
      weather_routing::EngineBit(RoutingEngine::Quick2) |
      weather_routing::EngineBit(RoutingEngine::Quick);
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::All, {}, [](auto engine) {
        return engine == SequenceEngine::Original
            ? Failure(wr::RoutingStatus::CurrentDataRequired)
            : Success(engine == SequenceEngine::Quick2 ? 100 : 200);
      }, {}, enabled);
  EXPECT_EQ(result.engineIdentity, "quick2");
  ASSERT_EQ(result.engineAttempts.size(), 3U);
  EXPECT_EQ(result.engineAttempts.front().engine, "Quick");
  EXPECT_EQ(result.engineAttempts.back().engine, "Standard");
  EXPECT_EQ(result.engineAttempts.back().status, wr::RoutingStatus::Complete);
  ASSERT_EQ(result.attemptFailures.size(), 1U);
  EXPECT_EQ(result.attemptFailures.front().status, wr::RoutingStatus::CurrentDataRequired);
}
TEST(RoutingEngineSequence, AutoWinnerRecordsOnlyFailuresBeforeItsSuccess) {
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::Auto, {}, [](auto engine) {
        return engine == SequenceEngine::Quick2 ? Success(100) : Failure();
      });
  EXPECT_EQ(result.engineIdentity, "quick2");
  EXPECT_EQ(result.engineAttempts.size(), 2U);
  EXPECT_EQ(result.attemptFailures.size(), 1U);
}
TEST(RoutingEngineSequence, RejectedCompleteCandidateIsRecordedAsValidationFailure) {
  const auto mask = weather_routing::EngineBit(RoutingEngine::Original);
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::All, {}, [](auto) { return Success(100, false); }, {}, mask);
  EXPECT_EQ(result.status, wr::RoutingStatus::ValidationFailure);
  ASSERT_EQ(result.engineAttempts.size(), 1U);
  EXPECT_EQ(result.engineAttempts[0].status, wr::RoutingStatus::ValidationFailure);
  ASSERT_EQ(result.attemptFailures.size(), 1U);
  EXPECT_EQ(result.attemptFailures[0].status, wr::RoutingStatus::ValidationFailure);
}

TEST(RoutingEngineSequence, FailureHeadlineSummarisesEveryAttemptHonestly) {
  const auto result = native::RunRoutingEngineSequence(RoutingEngine::Auto, {}, [](auto engine) {
    auto result = Failure(engine == SequenceEngine::Original ? wr::RoutingStatus::InvalidStart
        : engine == SequenceEngine::Quick ? wr::RoutingStatus::SearchIncomplete
        : wr::RoutingStatus::ResourceLimitReached);
    result.message = engine == SequenceEngine::Quick
        ? "Quick search did not find a validated route within its allowance; try the main engine"
        : "fixture reason";
    return result;
  });
  EXPECT_EQ(result.message.find("No validated route found with the selected settings."), 0U);
  EXPECT_EQ(result.attemptFailures.size(), 4U);
  EXPECT_EQ(result.attemptFailures[2].engine, "Standard");
  EXPECT_EQ(result.attemptFailures[3].status, wr::RoutingStatus::ResourceLimitReached);
  EXPECT_EQ(result.message.find("try the main engine"), std::string::npos);
  EXPECT_NE(result.message.find("invalid_start"), std::string::npos);
  EXPECT_NE(result.message.find("resource_limit"), std::string::npos);
}

TEST(RoutingMethodExecution, DeparturesAndMethodsShareSlots) {
  weather_routing::RoutingWorkerBudget budget;
  budget.SetLimit(2);
  auto departure = budget.TryAcquire();
  auto method = budget.TryAcquire();
  ASSERT_TRUE(departure);
  ASSERT_TRUE(method);
  EXPECT_FALSE(budget.TryAcquire());
  budget.SetLimit(1);
  method.reset();
  EXPECT_FALSE(budget.TryAcquire());
  departure.reset();
  EXPECT_TRUE(budget.TryAcquire());
}

TEST(RoutingMethodExecution, ParallelAllPreservesStableComparisonAndBudgets) {
  using namespace std::chrono_literals;
  weather_routing::RoutingWorkerBudget budget;
  budget.SetLimit(2);
  auto departure = budget.TryAcquire();
  std::promise<void> quickStarted, quick2Started;
  auto quickReady = quickStarted.get_future();
  auto quick2Ready = quick2Started.get_future();
  std::array<std::atomic<unsigned>, weather_routing::kSequenceEngines.size()> calls{};
  const unsigned selected = weather_routing::EngineBit(RoutingEngine::Original) |
      weather_routing::EngineBit(RoutingEngine::Quick2) |
      weather_routing::EngineBit(RoutingEngine::Quick);
  native::ParallelAllMethods batch(selected, 6, [&](auto engine, const auto&, const auto&) {
    ++calls[static_cast<unsigned>(engine)];
    if (engine == SequenceEngine::Original) {
      quickStarted.set_value();
      EXPECT_EQ(quick2Ready.wait_for(2s), std::future_status::ready);
    } else if (engine == SequenceEngine::Quick2) {
      quick2Started.set_value();
      EXPECT_EQ(quickReady.wait_for(2s), std::future_status::ready);
    }
    return Success(100);
  }, [&] { return budget.TryAcquire(); }, [] {}, {});
  EXPECT_EQ(batch.LaneCount(), 2u);
  const auto result = native::RunRoutingEngineSequence(
      RoutingEngine::All, {}, [&](auto engine) { return batch.Take(engine); }, {}, selected);
  EXPECT_EQ(result.engineIdentity, "original");
  EXPECT_EQ(result.engineAttempts.size(), std::popcount(selected));
  for (auto engine : native::kMethodOrder) {
    const bool enabled = selected & weather_routing::EngineBit(native::SequenceRoutingEngine(engine));
    EXPECT_EQ(calls[static_cast<unsigned>(engine)].load(), enabled ? 1u : 0u);
  }
}

TEST(RoutingMethodExecution, StaggeredAutoPublishesThenRetainsImprovement) {
  using namespace std::chrono_literals;
  weather_routing::RoutingWorkerBudget budget;
  auto slot = budget.TryAcquire();
  ASSERT_TRUE(slot);
  std::promise<void> published;
  auto firstPublication = published.get_future();
  std::atomic_bool keep{false};
  std::vector<int> deliveries;
  auto results = native::RunStaggeredFastMethods([&](auto engine, const auto&, const auto& hedge) {
    if (engine == SequenceEngine::Original) {
      hedge();
      EXPECT_EQ(firstPublication.wait_for(2s), std::future_status::ready);
      return Success(80);
    }
    return Success(100);
  }, std::move(*slot), {}, keep, [] {}, [&](const auto& result) {
    deliveries.push_back(result.metrics.elapsed.count());
    if (deliveries.size() == 1) published.set_value();
  }, 1h, 5s);
  ASSERT_TRUE(results.competed());
  EXPECT_EQ(deliveries, (std::vector<int>{100, 80}));
  const auto best = native::RunRoutingEngineSequence(RoutingEngine::Auto, {},
      [&](auto engine) {
        return engine == SequenceEngine::Original ? *results.quick : *results.quick2;
      }, {}, weather_routing::EngineBit(RoutingEngine::Original) |
             weather_routing::EngineBit(RoutingEngine::Quick2), {}, true);
  EXPECT_EQ(best.engineIdentity, "original");
  EXPECT_EQ(best.metrics.elapsed.count(), 80);
}


TEST(RoutingMethodExecution, StaggeredAutoDrainsCompletionArrivingDuringPublication) {
  using namespace std::chrono_literals;
  for (int run = 0; run < 32; ++run) {
    weather_routing::RoutingWorkerBudget budget;
    auto slot = budget.TryAcquire();
    ASSERT_TRUE(slot);
    std::promise<void> published;
    auto firstPublication = published.get_future();
    std::atomic_bool keep{false};
    std::vector<int> deliveries;
    const auto results = native::RunStaggeredFastMethods(
        [&](auto engine, const auto&, const auto& hedge) {
          if (engine == SequenceEngine::Original) {
            hedge();
            firstPublication.wait();
            return Success(80);
          }
          return Success(100);
        }, std::move(*slot), {}, keep, [] {}, [&](const auto& result) {
          deliveries.push_back(result.metrics.elapsed.count());
          if (deliveries.size() == 1) {
            published.set_value();
            // Model a GUI publication callback while the other method finishes.
            std::this_thread::sleep_for(2ms);
          }
        }, 1h, 5s);
    ASSERT_TRUE(results.quick);
    ASSERT_TRUE(results.quick2);
    EXPECT_EQ(results.quick->metrics.elapsed.count(), 80);
    EXPECT_EQ(deliveries, (std::vector<int>{100, 80}));
  }
}

TEST(RoutingMethodExecution, AutoLoserCancellationDoesNotCancelValidatedRoute) {
  using namespace std::chrono_literals;
  weather_routing::RoutingWorkerBudget budget;
  auto slot = budget.TryAcquire();
  ASSERT_TRUE(slot);
  std::atomic_bool keep{false};
  auto results = native::RunStaggeredFastMethods([&](auto engine, const auto& stop, const auto& hedge) {
    if (engine == SequenceEngine::Original) {
      hedge();
      const auto deadline = native::MethodClock::now() + 2s;
      while (!stop->load() && native::MethodClock::now() < deadline)
        std::this_thread::sleep_for(1ms);
      EXPECT_TRUE(stop->load());
      return Failure(wr::RoutingStatus::Cancelled);
    }
    return Success(100);
  }, std::move(*slot), {}, keep, [] {}, [](const auto&) {}, 1h, 5ms);
  ASSERT_TRUE(results.competed());
  const auto best = native::RunRoutingEngineSequence(RoutingEngine::Auto, {},
      [&](auto engine) {
        return engine == SequenceEngine::Original ? *results.quick : *results.quick2;
      }, {}, weather_routing::EngineBit(RoutingEngine::Original) |
             weather_routing::EngineBit(RoutingEngine::Quick2), {}, true);
  EXPECT_EQ(best.engineIdentity, "quick2");
  EXPECT_TRUE(native::AcceptedRoute(best));
  EXPECT_TRUE(best.attemptFailures.empty());
}

TEST(RoutingEngineSequence, MeridianRunsBeforeAtlasAndStandard) {
  std::vector<SequenceEngine> calls;
  const auto selected = weather_routing::EngineBit(RoutingEngine::Atlas) |
      weather_routing::EngineBit(RoutingEngine::Meridian) |
      weather_routing::EngineBit(RoutingEngine::Quick);
  const auto result = native::RunRoutingEngineSequence(RoutingEngine::Auto, {},
      [&](auto engine) { calls.push_back(engine); return engine == SequenceEngine::Meridian
          ? Success(100) : Failure(); }, {}, selected);
  EXPECT_EQ(calls, (std::vector{SequenceEngine::Meridian}));
  EXPECT_EQ(result.engineIdentity, "meridian");
  EXPECT_TRUE(native::AcceptedRoute(result));
}
TEST(RoutingEngineSequence, InvalidMeridianFallsThroughAndAllKeepsArrivalOrdering) {
  const auto selected = weather_routing::EngineBit(RoutingEngine::Atlas) |
      weather_routing::EngineBit(RoutingEngine::Meridian) |
      weather_routing::EngineBit(RoutingEngine::Quick);
  for (bool valid : {false,true}) {
    std::vector<SequenceEngine> calls;
    const auto result = native::RunRoutingEngineSequence(RoutingEngine::All, {},
        [&](auto engine) { calls.push_back(engine); return Success(
            engine == SequenceEngine::Meridian ? 50 : 100,
            engine != SequenceEngine::Meridian || valid); }, {}, selected);
    EXPECT_EQ(calls, (std::vector{SequenceEngine::Meridian, SequenceEngine::Atlas, SequenceEngine::Quick}));
    EXPECT_EQ(result.engineIdentity, valid ? "meridian" : "atlas");
  }
  std::vector<SequenceEngine> calls;
  const auto result = native::RunRoutingEngineSequence(RoutingEngine::Auto, {},
      [&](auto engine) { calls.push_back(engine); return engine == SequenceEngine::Atlas
          ? Failure() : Success(100, engine != SequenceEngine::Meridian); }, {}, selected);
  EXPECT_EQ(calls, (std::vector{SequenceEngine::Meridian, SequenceEngine::Atlas, SequenceEngine::Quick}));
  EXPECT_EQ(result.engineIdentity,"quick");
}
TEST(RoutingEngineSequence, MeridianCanBeTheOnlySelectedMethodAndHonoursCancellation) {
  const auto selected = weather_routing::EngineBit(RoutingEngine::Meridian);
  for (auto mode : {RoutingEngine::Auto,RoutingEngine::All}) {
    unsigned calls=0;
    auto result=native::RunRoutingEngineSequence(mode,{},[&](auto engine) {
      ++calls;EXPECT_EQ(engine,SequenceEngine::Meridian);return Success(100);
    },{},selected);
    EXPECT_EQ(calls,1U);EXPECT_EQ(result.engineIdentity,"meridian");
    wr::CancellationToken cancel;
    result=native::RunRoutingEngineSequence(mode,cancel,[&](auto) {
      cancel.cancel();return Success(100);
    },{},selected);
    EXPECT_EQ(result.status,wr::RoutingStatus::Cancelled);EXPECT_TRUE(result.legs.empty());
  }
}
TEST(RoutingMethodExecution, DisplayAndParallelOrdersMatchSerialMembership) {
  ASSERT_EQ(native::kMethodOrder.size(),weather_routing::kRoutingEngineOrder.size());
  for (std::size_t i=0;i<native::kMethodOrder.size();++i)
    EXPECT_EQ(native::SequenceRoutingEngine(native::kMethodOrder[i]),weather_routing::kRoutingEngineOrder[i]);
  EXPECT_EQ(native::kMethodOrder, (std::array{
      SequenceEngine::Combination, SequenceEngine::Wayfinder, SequenceEngine::Original,
      SequenceEngine::Quick2,
      SequenceEngine::Corridor, SequenceEngine::Meridian, SequenceEngine::Atlas,
      SequenceEngine::Quick, SequenceEngine::Alternative, SequenceEngine::Main}));
}

TEST(RoutingEngineSequence, CorridorPrecedesStandardAndCanWinAutoOrAll) {
  const auto selected = weather_routing::EngineBit(RoutingEngine::Quick) |
      weather_routing::EngineBit(RoutingEngine::Corridor) |
      weather_routing::EngineBit(RoutingEngine::Alternative) |
      weather_routing::EngineBit(RoutingEngine::Main);
  for (const auto mode : {RoutingEngine::Auto, RoutingEngine::All}) {
    std::vector<SequenceEngine> calls;
    const auto result = native::RunRoutingEngineSequence(mode, {}, [&](auto engine) {
      calls.push_back(engine);
      if (engine == SequenceEngine::Quick) return Failure();
      return Success(engine == SequenceEngine::Corridor ? 90 : 100);
    }, {}, selected);
    if (mode == RoutingEngine::Auto)
      EXPECT_EQ(calls, (std::vector{SequenceEngine::Corridor}));
    else
      EXPECT_EQ(calls, (std::vector{SequenceEngine::Corridor, SequenceEngine::Quick,
                                  SequenceEngine::Alternative, SequenceEngine::Main}));
    EXPECT_EQ(result.engineIdentity, "corridor");
    EXPECT_TRUE(native::AcceptedRoute(result));
  }
}
