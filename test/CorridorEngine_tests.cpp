// SPDX-License-Identifier: GPL-3.0-or-later
#include "Quick2Fixtures.h"
#include "../src/engine/corridor/ArrivalGuide.h"
#include "../src/engine/corridor/ConnectedWaterGuide.h"
#include "../src/engine/corridor/DepartureGuide.h"
#include "../src/engine/corridor/WeatherGuide.h"
#include "engine/corridor/Engine.h"

#include <gtest/gtest.h>

namespace wr = supercpn::weather_routing;

TEST(CorridorEngine, ArrivalGuideFavoursTheClearApproach) {
  auto fixture = quick2_fixtures::make("open");
  const auto target = fixture.request.destination;
  const auto at = [&](double bearing, double distance) {
    return wr::destinationPoint(target, bearing, distance);
  };
  const auto nearEdge = at(0, 4), farEdge = at(0, 8);
  const wr::PolygonBoundaryProvider land({{
      wr::destinationPoint(nearEdge, 90, 4), wr::destinationPoint(farEdge, 90, 4),
      wr::destinationPoint(farEdge, 270, 4), wr::destinationPoint(nearEdge, 270, 4),
  }});
  fixture.request.constraints.landSafetyMarginNm = 0.25;
  const corridor_routing::ArrivalGuide guide(fixture.request, land);
  ASSERT_TRUE(guide.available());
  ASSERT_FALSE(land.pointForbidden(at(0, 12)));
  ASSERT_TRUE(land.segmentForbidden(at(0, 12), target, 0.25));
  ASSERT_FALSE(land.segmentForbidden(at(180, 12), target, 0.25));
  EXPECT_GT(guide.estimate(at(0, 12), 12, 12),
            guide.estimate(at(180, 12), 12, 12));
  EXPECT_DOUBLE_EQ(guide.estimate(at(0, 90), 90, 97), 97);
}

TEST(CorridorEngine, ConnectedWaterRecognisesAnExitAwayFromTheDestination) {
  auto fixture = quick2_fixtures::make("open");
  fixture.request.start = {0, 0};
  fixture.request.destination = {0, 2.5};
  const wr::PolygonBoundaryProvider land({
      {{.06, -.5}, {.12, -.5}, {.12, .25}, {.06, .25}},
      {{-.12, -.5}, {-.06, -.5}, {-.06, .25}, {-.12, .25}},
      {{-.12, .2}, {.12, .2}, {.12, .25}, {-.12, .25}},
  });
  const corridor_routing::ConnectedWaterGuide guide(fixture.request, land);
  ASSERT_TRUE(guide.available());
  const auto estimate = [&](wr::GeoPoint point) {
    const auto direct = wr::distanceNm(point, fixture.request.destination);
    return guide.estimate(point, direct, direct);
  };
  EXPECT_LT(estimate({0, -.12}), estimate({0, .12}));
  EXPECT_GT(estimate(fixture.request.start),
            wr::distanceNm(fixture.request.start, fixture.request.destination));
  const auto departure =
      corridor_routing::BuildDepartureGuide(fixture.request, &land);
  ASSERT_TRUE(departure);
  const auto heading = departure->heading(fixture.request.start);
  ASSERT_TRUE(heading);
  EXPECT_LT(std::abs(wr::angularDifferenceDegrees(*heading, 270)), 20);
  EXPECT_LT(departure->remainingNm({0, -.12}), departure->remainingNm({0, .12}));

  fixture.request.destination = {0, -2.5};
  EXPECT_FALSE(corridor_routing::BuildDepartureGuide(fixture.request, &land));
}

TEST(CorridorEngine, WiderArrivalSamplesANarrowChannelAwayFromTheEndpoint) {
  using Guide = corridor_routing::ConnectedWaterGuide;
  wr::RoutingRequest request;
  request.start = {0., 0.};
  request.destination = {0., 20.};
  request.constraints.landSafetyMarginNm = .2;
  const wr::PolygonBoundaryProvider land({
      {{-8., 17.75}, {-.641, 17.75}, {-.641, 18.15}, {-8., 18.15}},
      {{-.620, 17.75}, {8., 17.75}, {8., 18.15}, {-.620, 18.15}},
  });

  const Guide normal(request, land, Guide::Detail::Budgeted);
  EXPECT_FALSE(normal.available());
  const Guide wider(request, land, Guide::Detail::WiderArrival, normal.queries());
  ASSERT_TRUE(wider.available());
  auto previous = request.start;
  for (const auto& point : wider.route()) {
    EXPECT_FALSE(land.segmentForbidden(previous, point,
                                       request.constraints.landSafetyMarginNm));
    previous = point;
  }
  EXPECT_LT(wr::distanceNm(previous, request.destination), .001);
}

TEST(CorridorEngine, ShortCoastalGuideCanRoundAPeninsula) {
  using Guide = corridor_routing::ConnectedWaterGuide;
  auto fixture = quick2_fixtures::make("open");
  auto& request = fixture.request;
  request.start = {0., 0.};
  request.destination = {0., .15};
  request.constraints.landSafetyMarginNm = .1;
  const wr::PolygonBoundaryProvider land({
      {{-.18, .06}, {.8, .06}, {.8, .09}, {-.18, .09}},
  });
  ASSERT_TRUE(land.segmentForbidden(request.start, request.destination, .1));
  EXPECT_FALSE(Guide(request, land).available());
  const Guide guide(request, land, Guide::Detail::CoastalRecovery);
  ASSERT_TRUE(guide.available());
  EXPECT_LE(guide.queries(), 460000u);
  auto previous = request.start;
  for (const auto& point : guide.route()) {
    EXPECT_FALSE(land.segmentForbidden(previous, point, .1));
    previous = point;
  }
  EXPECT_LT(wr::distanceNm(previous, request.destination), .001);
  EXPECT_FALSE(Guide(request, land, Guide::Detail::CoastalRecovery, 460000).available());
}

TEST(CorridorEngine, ShortCoastalGuideDeclinesAnOffshoreDetour) {
  using Guide = corridor_routing::ConnectedWaterGuide;
  auto fixture = quick2_fixtures::make("open");
  auto& request = fixture.request;
  request.start = {0., 0.};
  request.destination = {0., .5};
  const wr::PolygonBoundaryProvider land({
      {{-.5, .22}, {.8, .22}, {.8, .28}, {-.5, .28}},
  });
  const Guide guide(request, land, Guide::Detail::CoastalRecovery);
  EXPECT_FALSE(guide.available());
  EXPECT_TRUE(guide.route().empty());
}

TEST(CorridorEngine, ShortCoastalGuideHonoursTheDateLineAndCutoff) {
  using Guide = corridor_routing::ConnectedWaterGuide;
  auto fixture = quick2_fixtures::make("open");
  auto& request = fixture.request;
  request.start = {0., 179.95};
  const wr::PolygonBoundaryProvider water({});
  for (double length : {9., 59.99, 60.01}) {
    request.destination = wr::destinationPoint(request.start, 90, length);
    const Guide guide(request, water, Guide::Detail::CoastalRecovery);
    ASSERT_TRUE(guide.available());
    ASSERT_FALSE(guide.route().empty());
    EXPECT_LT(wr::distanceNm(guide.route().back(), request.destination), .001);
    EXPECT_NEAR(guide.estimate(request.start, length, length), length, .1);
  }
}

TEST(CorridorEngine, RecoveryPreservesAnAlreadyValidatedOffshoreRoute) {
  auto fixture = quick2_fixtures::make("open");
  fixture.request.destination = wr::destinationPoint(fixture.request.start, 90, 160);
  corridor_routing::Options options;
  const auto baseline = corridor_routing::search(fixture.request, fixture.environment, options);
  options.recoverCoastal = true;
  options.recoverPassage = true;
  options.exploreWeatherCorridors = true;
  const auto result = corridor_routing::search(fixture.request, fixture.environment, options);
  ASSERT_TRUE(baseline.route.validation.passed);
  ASSERT_TRUE(result.route.validation.passed);
  ASSERT_EQ(result.route.legs.size(), baseline.route.legs.size());
  for (std::size_t i = 0; i < baseline.route.legs.size(); ++i) {
    const auto& before = baseline.route.legs[i];
    const auto& after = result.route.legs[i];
    EXPECT_DOUBLE_EQ(after.end.latitude, before.end.latitude);
    EXPECT_DOUBLE_EQ(after.end.longitude, before.end.longitude);
    EXPECT_EQ(after.endTime.time_since_epoch().count(),
              before.endTime.time_since_epoch().count());
  }
  EXPECT_EQ(result.route.diagnostics.generatedStates, baseline.route.diagnostics.generatedStates);
  EXPECT_EQ(result.weatherGuideSamples, 0U);
}

TEST(CorridorEngine, OffshoreForecastGuidesExploreOppositeSides) {
  auto fixture = quick2_fixtures::make("open");
  fixture.request.start = {0., 0.};
  fixture.request.destination = {0., 4.};
  wr::RoutingResult incumbent;
  incumbent.legs.emplace_back();
  incumbent.legs.back().end = {0., 2.};

  using corridor_routing::WeatherGuide;
  using corridor_routing::WeatherGuideSide;
  const WeatherGuide port(fixture.request, fixture.environment, incumbent, nullptr,
                         WeatherGuideSide::Port);
  const WeatherGuide starboard(fixture.request, fixture.environment, incumbent, nullptr,
                              WeatherGuideSide::Starboard);
  ASSERT_TRUE(port.available());
  ASSERT_TRUE(starboard.available());
  const auto north = wr::destinationPoint(incumbent.legs.back().end, 0., 15.);
  const auto south = wr::destinationPoint(incumbent.legs.back().end, 180., 15.);
  EXPECT_LT(port.costs(north).second, port.costs(south).second);
  EXPECT_LT(starboard.costs(south).second, starboard.costs(north).second);
}

TEST(CorridorEngine, ValidatedTracksEndAtTheRequestedDestination) {
  for (const auto name : {"short", "open", "island", "dateline", "tidal"}) {
    SCOPED_TRACE(name);
    auto fixture = quick2_fixtures::make(name);
    fixture.request.limits.maximumGeneratedStates = 250000;
    corridor_routing::Options options;
    options.recoverCoastal = true;
    options.exploreWeatherCorridors = true;
    const auto search = corridor_routing::search(fixture.request, fixture.environment, options);
    const auto& route = search.route;
    ASSERT_TRUE(route.validation.passed) << route.message << " remaining=" << route.diagnostics.closestApproachNm;
    ASSERT_FALSE(route.legs.empty());
    EXPECT_EQ(route.engineIdentity, "corridor");
    EXPECT_LT(wr::distanceNm(route.legs.back().end, fixture.request.destination), 1e-6);
    const wr::PolarPerformanceModel performance(fixture.request.vessel);
    EXPECT_TRUE(wr::RouteValidator{}.validate(fixture.request, fixture.environment,
                                             performance, route.legs).passed);
    EXPECT_LE(route.diagnostics.generatedStates, fixture.request.limits.maximumGeneratedStates);
  }
}

TEST(CorridorEngine, AdvisoryGeometryCannotOverrideLandDepthOrMissingWeather) {
  corridor_routing::Options options;
  options.recoverCoastal = true;
  options.recoverPassage = true;
  options.geography = std::make_shared<wr::PolygonBoundaryProvider>(std::vector<std::vector<wr::GeoPoint>>{});
  for (const auto name : {"land-endpoint", "shallow", "missing-wind"}) {
    SCOPED_TRACE(name);
    const auto fixture = quick2_fixtures::make(name);
    const auto found = corridor_routing::search(fixture.request, fixture.environment, options);
    EXPECT_FALSE(found.route.validation.passed);
    EXPECT_TRUE(found.route.legs.empty());
    EXPECT_EQ(found.coastalRecoveryPasses, 0U);
  }
}

TEST(CorridorEngine, CancellationAndResourceLimitsNeverPublishPartialRoutes) {
  auto fixture = quick2_fixtures::make("open");
  fixture.request.cancellation.cancel();
  auto first = corridor_routing::search(fixture.request, fixture.environment);
  EXPECT_EQ(first.route.status, wr::RoutingStatus::Cancelled);
  EXPECT_TRUE(first.route.legs.empty());

  fixture = quick2_fixtures::make("open");
  fixture.request.destination = wr::destinationPoint(fixture.request.start, 90, 200);
  fixture.request.limits.maximumGeneratedStates = 24;
  corridor_routing::Options options;
  options.recoverCoastal = true;
  options.recoverPassage = true;
  auto limited = corridor_routing::search(fixture.request, fixture.environment, options);
  EXPECT_LE(limited.route.diagnostics.generatedStates, 24U);
  EXPECT_TRUE(limited.route.legs.empty());
  EXPECT_FALSE(limited.route.validation.passed);
}
