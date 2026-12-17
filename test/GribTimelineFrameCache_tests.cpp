#include <gtest/gtest.h>

#include <atomic>
#include <future>
#include <thread>

#include "GribTimelineFrameCache.h"

using namespace std::chrono_literals;

namespace {
using Cache = weather_routing::GribTimelineFrameCache;
using Status = Cache::Status;

Cache::Reply Frame(unsigned id) {
  return {Shared_GribRecordSet(std::make_shared<WR_GribRecordSet>(id)),
          Status::Available};
}

bool WaitForLookups(Cache& cache, std::uint64_t count) {
  const auto deadline = std::chrono::steady_clock::now() + 1s;
  while (cache.Stats().lookups < count && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(1ms);
  return cache.Stats().lookups >= count;
}
}  // namespace

TEST(GribTimelineFrameCache, SmallFramesCanUseTheAdmittedBudgetBeyond512Keys) {
  Cache cache;
  cache.Configure(64, true, 32768);
  cache.SetRequestWakeup([&] {
    const auto request = cache.TakePendingRequest();
    ASSERT_TRUE(request);
    EXPECT_TRUE(cache.Publish(*request, Frame(1)));
  });
  for (int pass = 0; pass < 2; ++pass)
    for (std::int64_t key = 0; key < 2048; ++key)
      EXPECT_EQ(cache.Acquire(key, 10, {}).status, Status::Available);
  EXPECT_EQ(cache.Stats().misses, 2048U);
  EXPECT_EQ(cache.Stats().hits, 2048U);
  EXPECT_EQ(cache.Stats().positive_entries, 2048U);
  EXPECT_EQ(cache.Stats().evictions, 0U);
}

TEST(GribTimelineFrameCache, DifferentTimesQueueTogetherAndSameTimeSharesAReply) {
  Cache cache;
  std::promise<void> first, second;
  auto firstWake = first.get_future(), secondWake = second.get_future();
  std::atomic<unsigned> wakeups{};
  cache.SetRequestWakeup([&] {
    const auto count = ++wakeups;
    if (count == 1) first.set_value();
    if (count == 2) second.set_value();
  });

  auto a = std::async(std::launch::async, [&] { return cache.Acquire(100, 2000, {}); });
  ASSERT_EQ(firstWake.wait_for(1s), std::future_status::ready);
  auto b = std::async(std::launch::async, [&] { return cache.Acquire(200, 2000, {}); });
  ASSERT_EQ(secondWake.wait_for(1s), std::future_status::ready);
  auto duplicate = std::async(std::launch::async, [&] {
    return cache.Acquire(100, 2000, {});
  });
  ASSERT_TRUE(WaitForLookups(cache, 3));
  const auto firstRequest = cache.TakePendingRequest();
  const auto secondRequest = cache.TakePendingRequest();
  ASSERT_TRUE(firstRequest);
  ASSERT_TRUE(secondRequest);
  EXPECT_EQ(firstRequest->key, 100);
  EXPECT_EQ(secondRequest->key, 200);
  EXPECT_FALSE(cache.TakePendingRequest());

  EXPECT_TRUE(cache.Publish(*secondRequest, Frame(2)));
  const auto secondFrame = b.get().frame.GetSharedGribRecordSet();
  ASSERT_TRUE(secondFrame);
  EXPECT_EQ(secondFrame->m_ID, 2U);
  EXPECT_EQ(a.wait_for(0ms), std::future_status::timeout);
  EXPECT_TRUE(cache.Publish(*firstRequest, Frame(1)));
  const auto originalFrame = a.get().frame.GetSharedGribRecordSet();
  ASSERT_TRUE(originalFrame);
  EXPECT_EQ(originalFrame->m_ID, 1U);
  EXPECT_EQ(duplicate.get().frame.GetSharedGribRecordSet(), originalFrame);
  EXPECT_EQ(wakeups.load(), 2U);
  EXPECT_EQ(cache.Stats().misses, 2U);
  EXPECT_EQ(cache.Stats().joined_requests, 1U);
  EXPECT_EQ(cache.Stats().peak_pending_requests, 2U);
}

TEST(GribTimelineFrameCache, CancellingFirstCallerPreservesRequestForOtherWorkers) {
  Cache cache;
  std::atomic<bool> cancelled{};
  auto a = std::async(std::launch::async, [&] {
    return cache.Acquire(100, 2000, [&] { return cancelled.load(); });
  });
  ASSERT_TRUE(WaitForLookups(cache, 1));
  auto b = std::async(std::launch::async, [&] { return cache.Acquire(100, 2000, {}); });
  ASSERT_TRUE(WaitForLookups(cache, 2));
  cancelled.store(true);
  cache.NotifyAll();
  ASSERT_EQ(a.wait_for(250ms), std::future_status::ready);
  EXPECT_EQ(a.get().status, Status::NoResult);
  const auto request = cache.TakePendingRequest();
  ASSERT_TRUE(request);
  EXPECT_TRUE(cache.Publish(*request, Frame(5)));
  EXPECT_EQ(b.get().status, Status::Available);
  EXPECT_EQ(cache.Stats().misses, 1U);
}

TEST(GribTimelineFrameCache, LateReplyCannotCompleteNewRequestForTheSameTime) {
  Cache cache;
  std::optional<Cache::Request> oldRequest;
  cache.SetRequestWakeup([&] { oldRequest = cache.TakePendingRequest(); });
  EXPECT_EQ(cache.Acquire(100, 10, {}).status, Status::NoResult);
  ASSERT_TRUE(oldRequest);
  EXPECT_EQ(cache.Stats().timeouts, 1U);
  EXPECT_EQ(cache.Stats().negative_entries, 0U);

  cache.SetRequestWakeup([&] {
    const auto request = cache.TakePendingRequest();
    ASSERT_TRUE(request);
    EXPECT_NE(request->id, oldRequest->id);
    EXPECT_TRUE(cache.Publish(*oldRequest, Frame(1)));
    Shared_GribRecordSet resident;
    EXPECT_FALSE(cache.TryResident(100, &resident));
    EXPECT_TRUE(cache.Publish(*request, Frame(2)));
  });
  const auto reply = cache.Acquire(100, 100, {});
  ASSERT_EQ(reply.status, Status::Available);
  EXPECT_EQ(reply.frame.GetGribRecordSet()->m_ID, 2U);
}

TEST(GribTimelineFrameCache, PreCancelledLookupDoesNotEnqueue) {
  Cache cache;
  EXPECT_EQ(cache.Acquire(100, 100, [] { return true; }).status, Status::NoResult);
  EXPECT_FALSE(cache.TakePendingRequest());
}

TEST(GribTimelineFrameCache, RetainsMissingMonthAcrossEngineAttempts) {
  Cache cache;
  cache.Configure(2048, false, 32768);
  unsigned requests = 0;
  cache.SetRequestWakeup([&] {
    const auto request = cache.TakePendingRequest();
    ASSERT_TRUE(request);
    ++requests;
    // Use the host's record-handling path for a confirmed missing frame.
    cache.PublishFrame(*request, nullptr);
  });
  constexpr std::int64_t kSlices = 30 * 24 * 4;
  for (int attempt = 0; attempt < 3; ++attempt) {
    for (std::int64_t slice = 0; slice < kSlices; ++slice) {
      const auto reply = cache.Acquire(slice * 900, 100, {});
      EXPECT_EQ(reply.status, Status::NoFrame);
      EXPECT_EQ(reply.frame.GetGribRecordSet(), nullptr);
    }
  }
  EXPECT_EQ(requests, unsigned(kSlices));
  EXPECT_EQ(cache.Stats().negative_hits, 2U * kSlices);
  EXPECT_EQ(cache.Stats().negative_entries, std::size_t(kSlices));
  EXPECT_EQ(cache.Stats().evictions, 0U);
  EXPECT_EQ(cache.TotalWeight(), 0U);
}

TEST(GribTimelineFrameCache, UnansweredServiceIsRetriedInANewBatch) {
  Cache cache;
  unsigned requests = 0;
  cache.SetRequestWakeup([&] {
    const auto request = cache.TakePendingRequest();
    ASSERT_TRUE(request);
    ++requests;
    cache.PublishUnavailable(*request);
  });
  EXPECT_EQ(cache.Acquire(100, 100, {}).status, Status::NoReply);
  EXPECT_EQ(cache.Acquire(200, 100, {}).status, Status::NoResult);
  EXPECT_EQ(requests, 1U);
  EXPECT_EQ(cache.Stats().unavailable_skips, 1U);
  EXPECT_EQ(cache.Size(), 0U);
  cache.Clear();
  EXPECT_EQ(cache.Acquire(100, 100, {}).status, Status::NoReply);
  EXPECT_EQ(requests, 2U);
}

TEST(GribTimelineFrameCache, BoundedLookaheadYieldsToDemandAndSurvivesClear) {
  Cache cache;
  cache.SetAdditionalPrefetchEnabled(true);
  cache.Configure(64, true, 32768);
  GribRecordSet records(1);
  GribRecord wind;
  records.m_GribRecordPtrArray[Idx_WIND_VX] = &wind;
  records.m_GribRecordPtrArray[Idx_WIND_VY] = &wind;
  cache.SetRequestWakeup([&] {
    const auto request = cache.TakePendingRequest();
    ASSERT_TRUE(request);
    cache.PublishFrame(*request, &records);
  });
  EXPECT_EQ(cache.Acquire(0, 100, {}).status, Status::Available);
  EXPECT_FALSE(cache.TakePendingRequest());
  for (int n = 1; n <= 3; ++n) {
    const auto request = cache.TakePendingRequest(true);
    ASSERT_TRUE(request);
    EXPECT_EQ(request->key, n * 900);
    EXPECT_TRUE(request->prefetch);
    cache.PublishFrame(*request, nullptr);
  }
  EXPECT_FALSE(cache.TakePendingRequest(true));
  cache.Clear();
  EXPECT_EQ(cache.Acquire(3600, 100, {}).status, Status::Available);
  cache.Clear();
  EXPECT_FALSE(cache.TakePendingRequest(true));
}

TEST(GribTimelineFrameCache, NoSpeculativeRequestsWithoutOptIn) {
  Cache cache; cache.Configure(64,true,32768);
  std::promise<void> queued;
  cache.SetRequestWakeup([&] { queued.set_value(); });
  auto future=std::async(std::launch::async,[&] { return cache.Acquire(900,2000,{}); });
  ASSERT_EQ(queued.get_future().wait_for(1s),std::future_status::ready);
  auto request=cache.TakePendingRequest(); ASSERT_TRUE(request);
  GribRecordSet records(1); GribRecord wind;
  records.m_GribRecordPtrArray[Idx_WIND_VX]=&wind;
  records.m_GribRecordPtrArray[Idx_WIND_VY]=&wind;
  cache.PublishFrame(*request,&records);
  EXPECT_EQ(future.get().status,Status::Available);
  EXPECT_FALSE(cache.TakePendingRequest(true));
}

TEST(GribTimelineFrameCache, PreservesConfirmedEndForMissingWind) {
  Cache cache;
  cache.SetRequestWakeup([&] {
    const auto request = cache.TakePendingRequest();
    ASSERT_TRUE(request);
    GribRecordSet empty(0);
    cache.PublishFrame(*request, &empty, 200);
  });
  EXPECT_EQ(cache.Acquire(199, 100, {}).windForecastEnd, 200);
  EXPECT_EQ(cache.Acquire(200, 100, {}).windForecastEnd, 200);
  EXPECT_EQ(cache.Acquire(201, 100, {}).windForecastEnd, 200);
  EXPECT_EQ(cache.Acquire(201, 100, {}).windForecastEnd, 200);
}

namespace {

class TestGribGrid : public GribRecord {
public:
  TestGribGrid(double value, bool missing_corner = false) {
    Ni = Nj = 3;
    Lo1 = lonMin = 0;
    La1 = latMin = 0;
    Lo2 = lonMax = 2;
    La2 = latMax = 2;
    Di = Dj = 1;
    isAdjacentI = true;
    ok = true;
    data = new double[9];
    for (int cell = 0; cell < 9; ++cell) data[cell] = value + cell;
    if (missing_corner) data[8] = GRIB_NOTDEF;
  }
};

}  // namespace

TEST(GribTimelineFrameCache, ForecastSourceMatchesMaterializationWithoutHostRequests) {
  Cache cache;
  cache.Configure(64, true, 32768);
  cache.SetRequestWakeup([] { ADD_FAILURE() << "Snapshot read entered the host broker"; });
  struct Forecast {
    TestGribGrid u1{16}, v1{1}, u2{1}, v2{16}, waves1{3}, waves2{5, true};
    GribRecordSet earlier{1}, later{1};
  };
  const auto forecast = std::make_shared<Forecast>();
  auto& [u1, v1, u2, v2, waves1, waves2, earlier, later] = *forecast;
  earlier.m_Reference_Time = 0;
  later.m_Reference_Time = 3600;
  earlier.m_GribRecordPtrArray[Idx_WIND_VX] = &u1;
  earlier.m_GribRecordPtrArray[Idx_WIND_VY] = &v1;
  earlier.m_GribRecordPtrArray[Idx_HTSIGW] = &waves1;
  later.m_GribRecordPtrArray[Idx_WIND_VX] = &u2;
  later.m_GribRecordPtrArray[Idx_WIND_VY] = &v2;
  later.m_GribRecordPtrArray[Idx_HTSIGW] = &waves2;
  const GribRecordSet* rows[] = {&earlier, &later};
  ASSERT_TRUE(cache.ImportSource(rows, 2, forecast, 64, 0).admitted);
  GribRecord* y = nullptr;
  const std::unique_ptr<GribRecord> expectedX(
      GribRecord::Interpolated2DRecord(y, u1, v1, u2, v2, .5));
  const std::unique_ptr<GribRecord> expectedY(y);
  const std::unique_ptr<GribRecord> expectedWaves(
      GribRecord::InterpolatedRecord(waves1, waves2, .5));
  ASSERT_TRUE(expectedX && expectedY && expectedWaves);
  const auto reply = cache.Acquire(1800, 10, {});
  ASSERT_EQ(reply.status, Status::Available);
  const auto* frame = reply.frame.GetGribRecordSet();
  for (int j = 0; j < 3; ++j)
    for (int i = 0; i < 3; ++i) {
      EXPECT_DOUBLE_EQ(frame->m_GribRecordPtrArray[Idx_WIND_VX]->getValue(i, j),
                       expectedX->getValue(i, j));
      EXPECT_DOUBLE_EQ(frame->m_GribRecordPtrArray[Idx_WIND_VY]->getValue(i, j),
                       expectedY->getValue(i, j));
      EXPECT_DOUBLE_EQ(frame->m_GribRecordPtrArray[Idx_HTSIGW]->getValue(i, j),
                       expectedWaves->getValue(i, j));
    }
  EXPECT_EQ(cache.Acquire(3601, 10, {}).status, Status::NoWind);
  EXPECT_EQ(cache.Stats().timeouts, 0U);
}

TEST(GribTimelineFrameCache, BorrowedForecastKeepsNativeAndDeferredRecordsAlive) {
  struct Forecast {
    TestGribGrid u{11}, v{5};
    GribRecordSet a{1}, b{1};

    Forecast() {
      for (auto* row : {&a, &b}) {
        row->m_GribRecordPtrArray[Idx_WIND_VX] = &u;
        row->m_GribRecordPtrArray[Idx_WIND_VY] = &v;
      }
      a.m_Reference_Time = 0;
      b.m_Reference_Time = 3600;
    }
  };
  Cache cache;
  cache.Configure(64, true, 32768);
  auto forecast = std::make_shared<Forecast>();
  std::weak_ptr<Forecast> alive = forecast;
  const GribRecordSet* rows[] = {&forecast->a, &forecast->b};
  EXPECT_FALSE(cache.ImportSource(rows, 2, {}, 64, 0).admitted);
  const auto refusal =
      cache.ImportSource(rows, 2, forecast, 64, 60 * 1024 * 1024);
  EXPECT_FALSE(refusal.admitted);
  EXPECT_EQ(refusal.required_mib, 69U);
  EXPECT_EQ(refusal.allowance_mib, 64);
  EXPECT_EQ(cache.SourceBytes(), 0U);
  EXPECT_EQ(cache.EffectiveMiB(), 64);
  const auto automatic =
      cache.ImportSource(rows, 2, forecast, 384, 60 * 1024 * 1024, true);
  ASSERT_TRUE(automatic.admitted);
  EXPECT_EQ(automatic.allowance_mib, 69);
  EXPECT_EQ(cache.EffectiveMiB(), 69);
  EXPECT_GT(cache.SourceBytes(), 60U * 1024 * 1024);
  auto native = cache.Acquire(0, 100, {}).frame;
  ASSERT_TRUE(native.GetGribRecordSet());
  EXPECT_EQ(native.GetGribRecordSet()->m_GribRecordPtrArray[Idx_WIND_VX],
            &forecast->u);
  auto deferred = cache.Acquire(1800, 100, {}).frame;
  ASSERT_TRUE(deferred.GetGribRecordSet());
  forecast.reset();
  cache.Clear();
  EXPECT_FALSE(alive.expired());
  EXPECT_DOUBLE_EQ(native.GetGribRecordSet()->m_GribRecordPtrArray[Idx_WIND_VX]->getValue(0, 0), 11);
  native.SetGribRecordSet(nullptr);
  EXPECT_FALSE(alive.expired());
  EXPECT_DOUBLE_EQ(deferred.GetGribRecordSet()->m_GribRecordPtrArray[Idx_WIND_VX]->getValue(0, 0), 11);
  deferred.SetGribRecordSet(nullptr);
  EXPECT_TRUE(alive.expired());
}

namespace {
class PacificGrid : public GribRecord {
 public:
  PacificGrid(int side = 80) {
    Ni = Nj = side;
    Lo1 = lonMin = 170.;
    La1 = latMax = 10.;
    Di = .25;
    Dj = -.25;
    Lo2 = lonMax = Lo1 + (side - 1) * Di;
    La2 = latMin = La1 + (side - 1) * Dj;
    isAdjacentI = true;
    ok = true;
    data = new double[side * side];
    for (int k = 0; k < side * side; ++k) data[k] = k / 91.;
    data[41 * side + 42] = GRIB_NOTDEF;
  }
};
}

TEST(GribTimelineFrameCache, PointWindowPreservesGridCoordinatesAndMissingData) {
  PacificGrid source;
  auto view = source.SampleWindow(0., -179.9);
  ASSERT_TRUE(view);
  EXPECT_EQ(source.getNi(), view->getNi());
  EXPECT_EQ(source.getValue(40, 39), view->getValue(40, 39));
  EXPECT_EQ(GRIB_NOTDEF, view->getValue(42, 41));
  EXPECT_THROW(view->getValue(0, 0), GribRecord::OutsideSampleWindow);
  EXPECT_FALSE(source.SampleWindow(-40., -179.9));
  EXPECT_FALSE(source.SampleWindow(0., 0.));
  for (double lon : {179.9, -179.9, 180., 180.1}) {
    double a{}, b{}, c{}, d{};
    ASSERT_TRUE(GribRecord::getInterpolatedValues(a,b,&source,&source,lon,.36));
    ASSERT_TRUE(GribRecord::getInterpolatedValues(c,d,view.get(),view.get(),lon,.36));
    EXPECT_EQ(a,c);
    EXPECT_EQ(b,d);
  }
}

TEST(GribTimelineFrameCache, SampleWindowOwnsItsCellsAfterFrameRelease) {
  auto view = PacificGrid().SampleWindow(0., 180.);
  ASSERT_TRUE(view);
  EXPECT_EQ((80 * 40 + 40) / 91., view->getValue(40, 40));
}

TEST(GribTimelineFrameCache, PointWindowsRequirePressureAndStayWithinBatch) {
  Cache cache;
  cache.Configure(64, true, 32768);
  PacificGrid grid(384);
  GribRecordSet records(1);
  records.m_GribRecordPtrArray[Idx_WIND_VX] = &grid;
  records.m_GribRecordPtrArray[Idx_WIND_VY] = &grid;
  cache.SetRequestWakeup([&] {
    const auto request = cache.TakePendingRequest();
    ASSERT_TRUE(request);
    cache.PublishFrame(*request, &records, 80000);
  });
  for (int k = 0; k < 90; ++k)
    ASSERT_EQ(cache.Acquire((k % 48) * 900, 5000, {}).status, Status::Available);
  EXPECT_GE(cache.Stats().reloads_after_eviction, 24u);
  EXPECT_FALSE(cache.WindowsActive());
  cache.RequestWayfinderWindows();
  const auto seed = cache.Acquire(45000, 5000, {});
  ASSERT_TRUE(cache.WindowsActive());
  cache.StoreSampleWindow(45000, 0., -179.9, seed);
  EXPECT_LE(cache.TotalWeight() + cache.WindowReserveBytes(), 64u * 1024 * 1024);
  const auto local = cache.SampleWindow(45000);
  ASSERT_EQ(local.status, Status::Available);
  EXPECT_EQ(local.windForecastEnd, 80000);
  EXPECT_EQ(cache.SampleWindow(45001).status, Status::NoResult);
  EXPECT_EQ(cache.SampleWindow(45000 + 64 * 900).status, Status::NoResult);
  cache.Clear();
  EXPECT_FALSE(cache.WindowsActive());
  EXPECT_EQ(cache.WindowReserveBytes(), 0u);
  EXPECT_EQ(cache.SampleWindow(45000).status, Status::NoResult);
  EXPECT_EQ(local.frame.GetGribRecordSet()->m_GribRecordPtrArray[Idx_WIND_VX]
                ->getValue(40, 40), grid.getValue(40, 40));
}
