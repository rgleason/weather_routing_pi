// SPDX-License-Identifier: GPL-3.0-or-later
#include <gtest/gtest.h>
#include "engine/native/RouteGust.h"

namespace wr = supercpn::weather_routing;

TEST(RouteGust, SamplesEachLegAtItsOwnStartPositionAndTime) {
  std::vector<wr::RouteLeg> legs(2);
  legs[0].start = {53.3, -4.6};
  legs[1].start = {53.4, -4.2};
  legs[0].startTime = wr::TimePoint{wr::Duration{1000}};
  legs[1].startTime = wr::TimePoint{wr::Duration{2800}};
  int calls = 0;
  weather_routing::native::PopulateRouteGusts(legs,
      [&](wr::GeoPoint position, wr::TimePoint time) {
        const auto& expected = legs[calls++];
        EXPECT_EQ(position, expected.start);
        // Keep diagnostics compatible with the macOS 11 deployment baseline;
        // formatting a chrono time point requires newer libc++ APIs.
        EXPECT_EQ(time.time_since_epoch().count(),
                  expected.startTime.time_since_epoch().count());
        return time == legs[0].startTime ? 24.5 : 31.2;
      });
  EXPECT_EQ(calls, 2);
  EXPECT_DOUBLE_EQ(weather_routing::native::RouteGustKnots(legs[0]), 24.5);
  EXPECT_DOUBLE_EQ(weather_routing::native::RouteGustKnots(legs[1]), 31.2);
}

TEST(RouteGust, PreservesZeroAndKeepsMissingOrInvalidValuesUnavailable) {
  std::vector<wr::RouteLeg> legs(5);
  const double values[] = {0.0, NAN, INFINITY, -1.0, 35.0};
  int index = 0;
  weather_routing::native::PopulateRouteGusts(legs,
      [&](auto, auto) { return values[index++]; });
  EXPECT_DOUBLE_EQ(weather_routing::native::RouteGustKnots(legs[0]), 0.0);
  for (int i : {1, 2, 3})
    EXPECT_TRUE(std::isnan(weather_routing::native::RouteGustKnots(legs[i])));
  EXPECT_DOUBLE_EQ(weather_routing::native::RouteGustKnots(legs[4]), 35.0);
}

TEST(RouteGust, UnsampledLegIsUnavailable) {
  EXPECT_TRUE(std::isnan(weather_routing::native::RouteGustKnots(wr::RouteLeg{})));
}

TEST(RouteGust, RetainedRoutesReuseOnlyExactSuccessfulSamples) {
  std::vector<wr::RouteLeg> winner(5);
  for (auto& leg : winner) leg.windGustKnots = 18.0;
  winner[0].windGustKnots = 0.;
  winner[3].windGustKnots.reset();
  auto retained = winner;
  retained[0].windGustKnots.reset();
  retained[1].start.latitude += 0.000001;
  retained[2].startTime += wr::Duration{1};
  retained[4].windGustKnots.reset();
  retained.emplace_back();
  int calls = 0;
  weather_routing::native::PopulateRouteGusts(retained,
      [&](wr::GeoPoint, wr::TimePoint) {
        ++calls;
        return 24.;
      }, &winner);
  EXPECT_EQ(calls, 4);
  ASSERT_TRUE(retained[0].windGustKnots);
  EXPECT_DOUBLE_EQ(*retained[0].windGustKnots, 0.);
  for (std::size_t i = 1; i < retained.size(); ++i) {
    ASSERT_TRUE(retained[i].windGustKnots);
    EXPECT_DOUBLE_EQ(*retained[i].windGustKnots, i == 4 ? 18. : 24.);
  }
}
