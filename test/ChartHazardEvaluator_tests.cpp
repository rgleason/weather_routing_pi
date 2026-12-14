#include <gtest/gtest.h>

#include <array>
#include <cstdio>
#include <future>
#include <memory>
#include <vector>

#include "ChartHazardEvaluator.h"
#include "PlottedRouteValidation.h"
#include "ChartSafetyCache.h"

namespace {

constexpr int kSide = 41;
constexpr double kResolution = 0.00125;

void StoreTile(weather_routing::ChartSafetyCache& cache, long lat_tile,
               long lon_tile, int land_row = -1, int land_col = -1,
               int shallow_row = -1, int shallow_col = -1) {
  std::vector<unsigned short> hazards(kSide * kSide, 0);
  std::vector<unsigned char> has_depth(kSide * kSide, 1);
  std::vector<float> depth(kSide * kSide, 20.0f);
  if (land_row >= 0 && land_col >= 0)
    hazards[land_row * kSide + land_col] = 1u << 0;
  if (shallow_row >= 0 && shallow_col >= 0)
    depth[shallow_row * kSide + shallow_col] = 1.0f;

  PlugInSegmentSafetyTile tile = {};
  tile.struct_size = sizeof(tile);
  tile.group_index = 0;
  tile.lat_tile = lat_tile;
  tile.lon_tile = lon_tile;
  tile.resolution = kResolution;
  tile.rows = kSide;
  tile.cols = kSide;
  tile.chart_db_index = 7;
  tile.chart_scale = 20000;
  tile.source = PI_SEGMENT_SAFETY_SOURCE_VECTOR_CHART;
  tile.hazard_summary_flags =
      land_row >= 0 && land_col >= 0 ? 1u << 0 : 0;
  tile.depth_complete = 1;
  std::snprintf(tile.chart_path, sizeof(tile.chart_path), "synthetic.000");
  tile.hazard_flags = hazards.data();
  tile.has_depth = has_depth.data();
  tile.min_depth_m = depth.data();
  tile.cell_capacity = kSide * kSide;
  cache.Store(&tile);
}

PlugInSegmentSafetyOptions Options(double margin_nm = 0.0) {
  PlugInSegmentSafetyOptions options = {};
  options.struct_size = sizeof(options);
  options.check_land = 1;
  options.safety_margin_nm = margin_nm;
  return options;
}

void StoreTileHalo(weather_routing::ChartSafetyCache& cache) {
  for (long lat = -1; lat <= 1; ++lat)
    for (long lon = -1; lon <= 1; ++lon) StoreTile(cache, lat, lon);
}

TEST(ChartHazardEvaluator, AnswersFromPluginOwnedRawTiles) {
  weather_routing::ChartSafetyCache cache;
  cache.Configure("", 64, false);
  cache.SetIdentity("chart-generation-A");
  StoreTile(cache, 0, 0, 16, 16);
  weather_routing::ChartHazardEvaluator evaluator(cache);

  PlugInSegmentSafetyResult land = {};
  land.struct_size = sizeof(land);
  ASSERT_TRUE(evaluator.CheckSegment(0.02, 0.02, 0.02, 0.02, Options(),
                                     &land));
  EXPECT_EQ(land.status, PI_SEGMENT_SAFETY_CROSSES_LAND);
  EXPECT_EQ(land.source, PI_SEGMENT_SAFETY_SOURCE_VECTOR_CHART);

  PlugInSegmentSafetyResult water = {};
  water.struct_size = sizeof(water);
  ASSERT_TRUE(evaluator.CheckSegment(0.01, 0.01, 0.01, 0.01, Options(),
                                     &water));
  EXPECT_EQ(water.status, PI_SEGMENT_SAFETY_SAFE);
}

TEST(ChartHazardEvaluator, MissingRawEvidenceIsNotTreatedAsSafe) {
  weather_routing::ChartSafetyCache cache;
  cache.Configure("", 64, false);
  cache.SetIdentity("chart-generation-A");
  weather_routing::ChartHazardEvaluator evaluator(cache);
  PlugInSegmentSafetyResult result = {};
  result.struct_size = sizeof(result);

  EXPECT_FALSE(evaluator.CheckSegment(0.01, 0.01, 0.01, 0.01, Options(),
                                      &result));
}

TEST(ChartHazardEvaluator, DilatesHazardsUsingCompleteNeighbourTileEvidence) {
  weather_routing::ChartSafetyCache cache;
  cache.Configure("", 64, false);
  cache.SetIdentity("chart-generation-A");
  StoreTileHalo(cache);
  StoreTile(cache, 0, 0, 16, 16);
  weather_routing::ChartHazardEvaluator evaluator(cache);

  PlugInSegmentSafetyResult result = {};
  result.struct_size = sizeof(result);
  ASSERT_TRUE(evaluator.CheckSegment(0.0225, 0.02, 0.0225, 0.02,
                                     Options(0.1), &result));
  EXPECT_EQ(result.status, PI_SEGMENT_SAFETY_WITHIN_LAND_MARGIN);
}

TEST(ChartHazardEvaluator, AppliesMinimumDepthInsidePluginMask) {
  weather_routing::ChartSafetyCache cache;
  cache.Configure("", 64, false);
  cache.SetIdentity("chart-generation-A");
  StoreTile(cache, 0, 0, -1, -1, 16, 16);
  weather_routing::ChartHazardEvaluator evaluator(cache);

  PlugInSegmentSafetyOptions options = Options();
  options.check_depth = 1;
  options.minimum_depth_m = 2.0;
  PlugInSegmentSafetyResult result = {};
  result.struct_size = sizeof(result);
  ASSERT_TRUE(evaluator.CheckSegment(0.02, 0.02, 0.02, 0.02, options,
                                     &result));
  EXPECT_EQ(result.status, PI_SEGMENT_SAFETY_TOO_SHALLOW);
  EXPECT_EQ(result.has_depth, 1);
  EXPECT_DOUBLE_EQ(result.hit_depth_m, 1.0);
  EXPECT_DOUBLE_EQ(result.required_depth_m, 2.0);
  EXPECT_STREQ(result.chart_path, "synthetic.000");
}

TEST(ChartHazardEvaluator, ChartIdentityChangeNeverReusesOldDerivedMask) {
  weather_routing::ChartSafetyCache cache;
  cache.Configure("", 64, false);
  cache.SetIdentity("chart-generation-A");
  StoreTile(cache, 0, 0);
  weather_routing::ChartHazardEvaluator evaluator(cache);

  PlugInSegmentSafetyResult first = {};
  first.struct_size = sizeof(first);
  ASSERT_TRUE(evaluator.CheckSegment(0.01, 0.01, 0.01, 0.01, Options(),
                                     &first));
  ASSERT_EQ(first.status, PI_SEGMENT_SAFETY_SAFE);

  cache.SetIdentity("chart-generation-B");
  PlugInSegmentSafetyResult second = {};
  second.struct_size = sizeof(second);
  EXPECT_FALSE(evaluator.CheckSegment(0.01, 0.01, 0.01, 0.01, Options(),
                                      &second));
}

TEST(ChartHazardEvaluator, ConcurrentReadersShareImmutableDerivedMasks) {
  weather_routing::ChartSafetyCache cache;
  cache.Configure("", 64, false);
  cache.SetIdentity("chart-generation-A");
  StoreTile(cache, 0, 0, 16, 16);
  weather_routing::ChartHazardEvaluator evaluator(cache);

  std::array<std::future<int>, 8> futures;
  for (int index = 0; index < 8; ++index) {
    futures[index] = std::async(std::launch::async, [&evaluator, index] {
      PlugInSegmentSafetyResult result = {};
      result.struct_size = sizeof(result);
      const double coordinate = index % 2 == 0 ? 0.02 : 0.01;
      if (!evaluator.CheckSegment(coordinate, coordinate, coordinate,
                                  coordinate, Options(), &result))
        return -1;
      return result.status;
    });
  }
  for (int index = 0; index < 8; ++index) {
    EXPECT_EQ(futures[index].get(), index % 2 == 0
                                        ? PI_SEGMENT_SAFETY_CROSSES_LAND
                                        : PI_SEGMENT_SAFETY_SAFE);
  }
  EXPECT_EQ(evaluator.DerivedMaskCount(), 1U);
}

}  // namespace

TEST(ChartHazardEvaluatorLongitude, EquivalentWesternLongitudesUseLocalTiles) {
  weather_routing::ChartSafetyCache cache;
  cache.Configure("", 64, false);
  cache.SetIdentity("longitude-regression");
  StoreTile(cache, 0, -3480);
  weather_routing::ChartHazardEvaluator evaluator(cache);
  for (const auto endpoints : {std::pair{-173.99, -173.98},
                               std::pair{-173.99, 186.02},
                               std::pair{186.01, -173.98},
                               std::pair{546.01, -533.98}}) {
    PlugInSegmentSafetyResult result = {};
    result.struct_size = sizeof(result);
    ASSERT_TRUE(evaluator.CheckSegment(.01, endpoints.first, .02,
                                       endpoints.second, Options(), &result));
    EXPECT_EQ(result.status, PI_SEGMENT_SAFETY_SAFE);
    EXPECT_LE(result.segment_sample_count, 40);
  }
}

TEST(ChartHazardEvaluatorLongitude, CrossingDateLinePreservesLandAndDepthChecks) {
  for (bool shallow : {false, true}) {
    weather_routing::ChartSafetyCache cache;
    cache.Configure("", 64, false);
    cache.SetIdentity("dateline-regression");
    StoreTile(cache, 0, 3599);
    StoreTile(cache, 0, -3600, shallow ? -1 : 16, shallow ? -1 : 8,
              shallow ? 16 : -1, shallow ? 8 : -1);
    weather_routing::ChartHazardEvaluator evaluator(cache);
    auto options = Options();
    options.check_depth = shallow;
    options.minimum_depth_m = 2;
    for (bool reverse : {false, true}) {
      PlugInSegmentSafetyResult result = {};
      result.struct_size = sizeof(result);
      ASSERT_TRUE(evaluator.CheckSegment(.02, reverse ? -179.98 : 179.99,
                                         .02, reverse ? 179.99 : -179.98,
                                         options, &result));
      EXPECT_EQ(result.status, shallow ? PI_SEGMENT_SAFETY_TOO_SHALLOW
                                      : PI_SEGMENT_SAFETY_CROSSES_LAND);
      EXPECT_NEAR(result.hit_sample_lon, -179.99, 1e-9);
      EXPECT_LT(result.segment_sample_count, 30);
    }
  }
}

TEST(ChartHazardEvaluator, ContinuousChordCannotSkipObservedCoastalCell) {
  for (bool shallow : {false, true}) {
    weather_routing::ChartSafetyCache cache;
    cache.Configure("", 64, false);
    cache.SetIdentity("coastal-chord-regression");
    StoreTile(cache, 1069, -93, shallow ? -1 : 2, shallow ? -1 : 6,
              shallow ? 2 : -1, shallow ? 6 : -1);
    StoreTile(cache, 1069, -92);
    weather_routing::ChartHazardEvaluator evaluator(cache);
    auto options = Options();
    options.check_depth = shallow;
    options.minimum_depth_m = 3;
    for (bool reverse : {false, true}) {
      PlugInSegmentSafetyResult result{};
      result.struct_size = sizeof(result);
      ASSERT_TRUE(evaluator.CheckSegment(
          reverse ? 53.47071793941519 : 53.45195161660605,
          reverse ? -4.598902252876599 : -4.644820676740181,
          reverse ? 53.45195161660605 : 53.47071793941519,
          reverse ? -4.644820676740181 : -4.598902252876599,
          options, &result));
      EXPECT_EQ(result.status, shallow ? PI_SEGMENT_SAFETY_TOO_SHALLOW
                                      : PI_SEGMENT_SAFETY_CROSSES_LAND);
    }
  }
}

TEST(ChartHazardEvaluator, DiagonalCornerAndBoundaryKeepAdjacentHazards) {
  for (bool boundary : {false, true}) {
    weather_routing::ChartSafetyCache cache;
    cache.Configure("", 64, false);
    cache.SetIdentity("cell-edge-regression");
    StoreTile(cache, 0, 0, boundary ? 10 : 11, 10);
    weather_routing::ChartHazardEvaluator evaluator(cache);
    PlugInSegmentSafetyResult result{};
    result.struct_size = sizeof(result);
    ASSERT_TRUE(evaluator.CheckSegment(
        (boundary ? 10.5 : 10.) * kResolution, 10 * kResolution,
        (boundary ? 10.5 : 12.) * kResolution, 12 * kResolution,
        Options(), &result));
    EXPECT_EQ(result.status, PI_SEGMENT_SAFETY_CROSSES_LAND);
  }
}

TEST(ChartHazardEvaluator, ResumedDisplayCheckRejectsMissingAndUnsafeFinalLegs) {
  using Validation = weather_routing::PlottedRouteValidation;
  using Result = Validation::Result;
  for (int hazard : {0, 1, 2, 3}) {
    weather_routing::ChartSafetyCache cache;
    cache.Configure("", 64, false);
    cache.SetIdentity("charts");
    StoreTile(cache, 0, 0);
    if (hazard != 3)
      StoreTile(cache, 0, 1, hazard == 1 ? 16 : -1, 16,
                hazard == 2 ? 16 : -1, 16);
    weather_routing::ChartHazardEvaluator evaluator(cache);
    Validation job;
    Validation::Input route{{{.02, .01, false}, {.02, .03, false},
                             {.02, .08, false}}, 0, 3, {}, "charts", 1};
    auto options = Options();
    options.check_depth = 1;
    options.minimum_depth_m = 3;
    auto validate = [&](auto from, auto to, bool) {
      PlugInSegmentSafetyResult result{};
      result.struct_size = sizeof(result);
      return evaluator.CheckSegment(from.lat, from.lon, to.lat, to.lon,
                                    options, &result) &&
             result.status == PI_SEGMENT_SAFETY_SAFE;
    };
    auto yield = [] { return true; };
    ASSERT_EQ(job.Run(route, validate, yield), Result::Pending);
    EXPECT_EQ(job.Run(route, validate, yield),
              hazard ? Result::Rejected : Result::Passed) << hazard;
  }
}
