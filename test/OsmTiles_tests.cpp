// SPDX-License-Identifier: GPL-3.0-or-later
#include "OsmTiles.h"
#include "ChartSafetyPolicy.h"
#include "PassageShoreline.h"
#include "RouteSafetyCheck.h"

#include <gtest/gtest.h>
#include <cstdlib>
#include <random>

namespace {
namespace fs = std::filesystem;
namespace osm = weather_routing::osm;

TEST(OsmSelection, ExactEdgesAndOutwardRounding) {
  EXPECT_EQ(osm::selectArea(-90, 8, -58, 28), osm::selectArea(-90, 0, -50, 30));
  EXPECT_EQ(osm::selectArea(-90, 0, -50, 30).count(), 12u);
  EXPECT_EQ(osm::selectArea(-1, -1, 1, 1).count(), 4u);
  for (int x = 0; x < 36; ++x)
    for (int y = 0; y < 18; ++y) {
      const int west = x * 10 - 180, south = y * 10 - 90;
      auto a = osm::selectArea(west, south, west + 10, south + 10);
      ASSERT_EQ(a.count(), 1u);
      EXPECT_TRUE(a[18 * x + y]);
    }
}

TEST(OsmSelection, RejectsInvalidAndInvertedBounds) {
  EXPECT_THROW(osm::selectArea(-181, 0, 10, 10), std::runtime_error);
  EXPECT_THROW(osm::selectArea(0, -91, 10, 10), std::runtime_error);
  EXPECT_THROW(osm::selectArea(0, 0, 181, 10), std::runtime_error);
  EXPECT_THROW(osm::selectArea(0, 0, 10, 91), std::runtime_error);
  EXPECT_THROW(osm::selectArea(0, 0, 0, 10), std::runtime_error);
  EXPECT_THROW(osm::selectArea(0, 10, 10, 10), std::runtime_error);
  EXPECT_THROW(osm::selectArea(170, 0, -170, 10), std::runtime_error);
}

TEST(OsmSelection, ExtendKeepsGapsAndDoesNotCountOverlapsTwice) {
  auto a = osm::selectArea(-90, 0, -80, 10);
  a |= osm::selectArea(-60, 30, -50, 40);
  a |= osm::selectArea(-89, 1, -81, 9);
  EXPECT_EQ(a.count(), 2u);
  EXPECT_TRUE((a & osm::selectArea(-80, 10, -60, 30)).none());
  EXPECT_EQ(
      (osm::selectArea(170, -10, 180, 0) | osm::selectArea(-180, -10, -170, 0))
          .count(),
      2u);
}

TEST(OsmSelection, CatalogHasExplicitWaterEntries) {
  EXPECT_TRUE(osm::selectArea(-180, -90, 180, 90).all());
  unsigned water = 0;
  for (const auto& t : osm::tiles) {
    if (!t.bytes) ++water;
    EXPECT_EQ(t.bytes == 0, t.raw == 0);
    EXPECT_EQ(std::strlen(t.hash), t.bytes ? 64u : 0u);
  }
  EXPECT_EQ(water, 176u);
}

class OsmCache : public testing::Test {
protected:
  fs::path dir = fs::temp_directory_path() /
                 ("wr-osm-" + std::to_string(std::random_device{}()));
  bool created = false;
  void SetUp() override {
    created = fs::create_directory(dir);
    ASSERT_TRUE(created);
  }
  void TearDown() override {
    if (created) {
      std::error_code ec;
      fs::remove_all(dir, ec);
    }
  }
  const osm::Fetch offline = [](const std::string&, const fs::path&) {
    throw std::runtime_error("Unexpected download");
  };
  const osm::Progress tick = [](int, const std::string&) {};
  const osm::Area water = osm::selectArea(-60, 30, -50, 40);
  const osm::Area land = osm::selectArea(-70, 10, -60, 20);

  fs::path low() {
    const auto src = fs::path(WR_TEST_SHORELINE_DATA) / "poly-l-2.3.7.dat.gz";
    const auto dst = dir / "low.dat";
    auto bytes = osm::readFile(src);
    osm::Buffer result(weather_routing::ShorelineSpecFor(1).bytes);
    z_stream z{};
    if (inflateInit2(&z, 31) != Z_OK) throw std::runtime_error("gzip init");
    z.next_in = bytes.data();
    z.avail_in = static_cast<uInt>(bytes.size());
    z.next_out = result.data();
    z.avail_out = static_cast<uInt>(result.size());
    int rc = inflate(&z, Z_FINISH);
    inflateEnd(&z);
    if (rc != Z_STREAM_END || z.total_out != result.size())
      throw std::runtime_error("gzip data");
    std::ofstream(dst, std::ios::binary)
        .write(reinterpret_cast<char*>(result.data()), result.size());
    return dst;
  }
};

TEST_F(OsmCache, WaterRequiresNoFileOrNetwork) {
  osm::obtain(dir, water, offline, tick);
  EXPECT_TRUE(fs::is_empty(dir));
  auto base = low(), dest = dir / "water.dat";
  auto hash = osm::assemble(water, dir, base, dest, tick);
  EXPECT_EQ(hash, weather_routing::ShorelineSha256(dest));
  weather_routing::ShorelineDataset dataset(dest);
  EXPECT_FALSE(dataset.CrossesLand(34, -56, 35, -55));
  EXPECT_TRUE(dataset.CrossesLand(48, 9, 48.2, 9.2));
}

TEST_F(OsmCache, MissingOrChangedSavedAreaStopsRouting) {
  auto base = low(), dest = dir / "area.dat";
  const auto hash = osm::assemble(water, dir, base, dest, tick);
  EXPECT_NO_THROW(osm::openVerified(dest, hash, 16777216));
  std::ofstream(dest, std::ios::app) << "corrupt";
  EXPECT_THROW(osm::openVerified(dest, hash, 16777216), std::runtime_error);
  EXPECT_THROW(osm::openVerified(dir / "missing.dat", hash, 16777216), std::runtime_error);
}

TEST_F(OsmCache, OpenWaterCannotOverrideMissingChartsOrHazards) {
  using namespace weather_routing;
  auto base = low(), dest = dir / "water.dat";
  const auto hash = osm::assemble(water, dir, base, dest, tick);
  const PassageShoreline selection{"osm", hash + ":" + water.to_string()};
  ShorelineDataset osmWater(dest);
  ASSERT_FALSE(osmWater.CrossesLand(34, -56, 34, -55.99));
  ASSERT_EQ(selection.Dataset(true, true).source, "gshhg");  // scout
  for (int status : {PI_SEGMENT_SAFETY_NO_DATA, PI_SEGMENT_SAFETY_UNSAFE_AREA,
                     PI_SEGMENT_SAFETY_TOO_SHALLOW}) {
    RouteSafetyCheck check({{"a", "start", 34, -56}, {"b", "end", 34, -55.99}},
        MakeFinalRouteSegmentSafetyOptions(0, 3),
        [status](double, double, double, double, const auto* options, auto* result) {
          EXPECT_FALSE(options->allow_gshhs_fallback);
          EXPECT_TRUE(options->check_depth);
          result->status = status;
          result->source = PI_SEGMENT_SAFETY_SOURCE_VECTOR_CHART;
          return true;
        });
    for (int i = 0; i < 100 && check.State() == RouteCheckState::Running; ++i)
      check.Advance();
    ASSERT_EQ(check.State(), RouteCheckState::Complete);
    EXPECT_FALSE(check.Clear());
    ASSERT_FALSE(check.Findings().empty());
    EXPECT_EQ(check.Findings().front().status, status);
  }
}

TEST_F(OsmCache, DamagedDownloadIsNotPublished) {
  int requests = 0;
  auto bad = [&](const std::string&, const fs::path& p) {
    ++requests;
    std::ofstream(p) << "bad";
  };
  EXPECT_THROW(osm::obtain(dir, land, bad, tick), std::runtime_error);
  EXPECT_EQ(requests, 1);
  EXPECT_TRUE(fs::is_empty(dir));
}

TEST_F(OsmCache, MissingLandNeverBecomesWater) {
  auto base = low(), dest = dir / "missing.dat";
  EXPECT_THROW(osm::assemble(land, dir, base, dest, tick), std::runtime_error);
  EXPECT_FALSE(fs::exists(dest));
  EXPECT_FALSE(fs::exists(dir / "missing.dat.part"));
}

TEST_F(OsmCache, CancellationPreservesExistingFiles) {
  auto base = low(), dest = dir / "cancel.dat";
  auto cancel = [](int, const std::string&) {
    throw std::runtime_error("cancelled");
  };
  EXPECT_THROW(osm::assemble(water, dir, base, dest, cancel),
               std::runtime_error);
  EXPECT_FALSE(fs::exists(dest));
  EXPECT_FALSE(fs::exists(dir / "cancel.dat.part"));
  std::ofstream(dest) << "old";
  EXPECT_THROW(osm::assemble(water, dir, base, dest, tick), std::runtime_error);
  EXPECT_EQ(fs::file_size(dest), 3u);
}

TEST_F(OsmCache, OfflineCaribbeanReference) {
  const char* cache = std::getenv("WR_TEST_OSM_CACHE");
  if (!cache || !*cache)
    GTEST_SKIP() << "Set WR_TEST_OSM_CACHE to a populated 2026.12 cache";
  auto area = osm::selectArea(-90, 0, -50, 40);
  unsigned files = 0;
  // Copy to a disposable directory so a failed assertion cannot affect user
  // data.
  for (size_t i = 0; i < area.size(); ++i)
    if (area[i] && osm::tiles[i].bytes) {
      auto src = osm::file(cache, osm::tiles[i]);
      fs::copy_file(src, dir / src.filename());
      ++files;
    }
  ASSERT_EQ(files, 13u);
  osm::obtain(dir, area, offline, tick);
  auto dest = dir / "caribbean.dat";
  EXPECT_EQ(osm::assemble(area, dir, low(), dest, tick),
            "298479062a6062da3964dc9b1c8c9d757c603841559fb06d6795f3062463dddd");
  weather_routing::ShorelineDataset dataset(dest), lowData(dir / "low.dat");
  for (auto [lat, lon] : {std::pair{14.751449, -61.183588},
                         std::pair{15.290733, -61.400248}}) {
    EXPECT_FALSE(dataset.CrossesLand(lat, lon, lat, lon));
    EXPECT_TRUE(dataset.WithinLandMargin(lat, lon, lat, lon, 1.0));
    EXPECT_TRUE(lowData.CrossesLand(lat, lon, lat, lon));
  }
  // Cross the western boundary through the Gulf of Mexico and through
  // Guatemala. Both directions must see the same land/water classification.
  for (double delta : {-0.2, 0.2}) {
    EXPECT_FALSE(dataset.CrossesLand(25, -90 - delta, 25, -90 + delta));
    EXPECT_TRUE(dataset.CrossesLand(15, -90 - delta, 15, -90 + delta));
  }
  EXPECT_TRUE(dataset.CrossesLand(48, 9, 48.2, 9.2));
}
}  // namespace
