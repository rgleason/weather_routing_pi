#include <gtest/gtest.h>

#include "PlottedRouteValidation.h"

namespace {
using Validation = weather_routing::PlottedRouteValidation;
using Result = Validation::Result;

Validation::Input Passage() {
  return {{{1, 2, false}, {3, 4, true}, {3, 4, false}, {5, 6, false}},
          0.4, 3, {}, "charts", 1};
}

TEST(PlottedRouteValidation, OneTurnAndSlicedHaveIdenticalDirectedChecks) {
  for (int reject = 0; reject <= 3; ++reject) {
    for (bool sliced : {false, true}) {
      Validation job;
      auto route = Passage();
      int calls = 0, turns = 0;
      Result result;
      do {
        ++turns;
        result = job.Run(route, [&](auto from, auto to, bool last) {
          EXPECT_EQ(from, route.points.at(calls));
          EXPECT_EQ(to, route.points.at(++calls));
          EXPECT_EQ(last, calls == 3);
          return calls != reject;
        }, [=] { return sliced; });
        ASSERT_LE(turns, 3);
      } while (result == Result::Pending);
      EXPECT_EQ(result, reject ? Result::Rejected : Result::Passed);
      EXPECT_EQ(calls, reject ? reject : 3);
      EXPECT_EQ(turns, sliced ? calls : 1);
    }
  }
}

TEST(PlottedRouteValidation, ChangedInputsInvalidateCheckedPrefix) {
  auto verify = [](auto change) {
    Validation job;
    auto route = Passage();
    auto yield = [] { return true; };
    ASSERT_EQ(job.Run(route, [](auto, auto, bool) { return true; }, yield),
              Result::Pending);
    change(route);
    EXPECT_EQ(job.Run(route, [&](auto from, auto, bool) {
      EXPECT_EQ(from, route.points.front());
      return false;
    }, yield), Result::Rejected);
  };
  verify([](auto& r) { r.points[1].lat += 1; });
  verify([](auto& r) { r.points[1].egress = false; });
  verify([](auto& r) { r.points.pop_back(); });
  verify([](auto& r) { r.margin += 0.1; });
  verify([](auto& r) { r.depth += 1; });
  verify([](auto& r) { r.hazards = std::make_shared<int>(1); });
  verify([](auto& r) { r.identity = "other"; });
  verify([](auto& r) { ++r.revision; });
  verify([](auto& r) { ++r.startReach; });
  verify([](auto& r) { ++r.endReach; });
}

TEST(PlottedRouteValidation, CancellationDiscardsPrefix) {
  auto job = std::make_unique<Validation>();
  auto accept = [](auto, auto, bool) { return true; };
  ASSERT_EQ(job->Run(Passage(), accept, [] { return true; }), Result::Pending);
  job.reset();
  job = std::make_unique<Validation>();
  int calls = 0;
  EXPECT_EQ(job->Run(Passage(), [&](auto, auto, bool) {
    ++calls;
    return true;
  }, [] { return false; }), Result::Passed);
  EXPECT_EQ(calls, 3);
}

TEST(PlottedRouteValidation, SharedBudgetMakesProgressAndStopsOnOverrun) {
  Validation job;
  auto route = Passage();
  int ms = 0;
  auto check = [&](auto, auto, bool) { ms += 3; return true; };
  auto expired = [&] { return ms >= 4; };
  EXPECT_EQ(job.Run(route, check, expired), Result::Pending);
  EXPECT_EQ(ms, 6);
  EXPECT_EQ(job.Run(route, check, expired), Result::Passed);
  EXPECT_EQ(ms, 9);
}
}  // namespace

TEST(PlottedRouteValidation, ConfirmsCatalogueOnlyAtBoundariesAndRestartsOnChange) {
  Validation job;
  unsigned revision = 1;
  auto version = [&] { return revision; };
  int scans = 0, calls = 0;
  auto confirm = [&] {
    if (++scans == 2) ++revision;  // same group, changed catalogue at release
    return std::string("charts");
  };
  for (int i = 0; i < 6; ++i) {
    auto route = Passage();
    job.Begin(route, confirm, version);
    auto result = job.Run(route, [&](auto from, auto, bool) {
      const auto expected = Passage();
      EXPECT_EQ(from, expected.points.at(calls % 3));
      ++calls;
      return true;
    }, [] { return true; });
    EXPECT_EQ(job.Finish(result, i != 0, confirm, version),
              i == 5 ? Result::Passed : Result::Pending);
  }
  EXPECT_EQ(scans, 4);
  EXPECT_EQ(calls, 6);
}

TEST(PlottedRouteValidation, UnavailableIdentityBlocksResumedResult) {
  Validation job;
  EXPECT_EQ(job.Run(Passage(), [](auto, auto, bool) { return true; },
                    [] { return false; }), Result::Passed);
  EXPECT_EQ(job.Finish(Result::Passed, true, [] { return std::string{}; },
                       [] { return 1u; }), Result::Rejected);
}
