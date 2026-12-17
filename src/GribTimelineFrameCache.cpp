/***************************************************************************
 * Copyright (C) 2026 OpenCPN contributors
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation; either version 3, or (at your option) any later version.
 ***************************************************************************/

#include "GribTimelineFrameCache.h"

#include <algorithm>
#include <array>
#include <vector>
#include <chrono>
#include <limits>

#include <wx/log.h>

#include "SystemMemory.h"

namespace {

constexpr std::uint64_t kMiB = 1024ULL * 1024ULL;

std::int64_t MonotonicMilliseconds() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::size_t MiBToBytes(std::uint64_t mib) {
  if (mib > std::numeric_limits<std::size_t>::max() / kMiB)
    return std::numeric_limits<std::size_t>::max();
  return static_cast<std::size_t>(mib * kMiB);
}

std::uint64_t RoundUpMiB(std::uint64_t bytes) {
  return bytes / kMiB + (bytes % kMiB != 0);
}

}  // namespace

namespace weather_routing {

namespace {

constexpr std::array routing_fields{
    Idx_WIND_VX, Idx_WIND_VY, Idx_SEACURRENT_VX, Idx_SEACURRENT_VY,
    Idx_HTSIGW, Idx_WVDIR, Idx_WVPER, Idx_WIND_GUST, Idx_AIR_TEMP, Idx_CAPE,
    Idx_CLOUD_TOT, Idx_HUMID_RE, Idx_PRECIP_TOT, Idx_SEA_TEMP, Idx_PRESSURE,
    Idx_COMP_REFL};

}  // namespace

class GribTimelineFrameCache::ForecastSource {
public:
  struct Field {
    std::int64_t time{};
    std::shared_ptr<const GribRecord> grid;
    std::shared_ptr<const GribRecord> partner;
  };

  static std::optional<std::uint64_t> Measure(
      const GribRecordSet* const* records, std::size_t count,
      std::size_t provider_bytes) {
    // The lease can keep the whole provider forecast alive after a reload.
    // Charge the larger of the provider estimate and the exposed data.
    constexpr auto max_bytes = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t grid_bytes = 0;
    std::uint64_t index_bytes = 0;
    for (std::size_t i = 0; i < count; ++i) {
      if (!records[i] ||
          (i && records[i]->m_Reference_Time < records[i - 1]->m_Reference_Time))
        return std::nullopt;
      for (const auto index : routing_fields) {
        const auto* grid = records[i]->m_GribRecordPtrArray[index];
        if (!grid) continue;
        const auto storage = grid->StorageBytes();
        if (storage > max_bytes - grid_bytes) return std::nullopt;
        grid_bytes += storage;
        index_bytes += sizeof(Field) + 64;
      }
    }
    const auto retained_bytes = std::max<std::uint64_t>(grid_bytes, provider_bytes);
    if (index_bytes > max_bytes - retained_bytes) return std::nullopt;
    return retained_bytes + index_bytes;
  }

  bool Import(const GribRecordSet* const* records, std::size_t count,
              const std::shared_ptr<const void>& lease) {
    first_ = records[0]->m_Reference_Time;
    id_ = records[0]->m_ID;
    for (std::size_t i = 0; i < count; ++i) {
      const auto& row = *records[i];
      std::array<std::shared_ptr<const GribRecord>, Idx_COUNT> grids;
      for (const auto index : routing_fields) {
        const auto* grid = row.m_GribRecordPtrArray[index];
        if (!grid) continue;
        grids[index] = std::shared_ptr<const GribRecord>(lease, grid);
      }
      for (const auto index : routing_fields) {
        if (!grids[index]) continue;
        const auto partner = index == Idx_WIND_VX ? grids[Idx_WIND_VY] :
                             index == Idx_SEACURRENT_VX ? grids[Idx_SEACURRENT_VY] : nullptr;
        fields_[index].push_back({row.m_Reference_Time, grids[index], partner});
      }
    }
    if (fields_[Idx_WIND_VX].empty() || fields_[Idx_WIND_VY].empty()) return false;
    last_wind_ = std::min(fields_[Idx_WIND_VX].back().time,
                          fields_[Idx_WIND_VY].back().time);
    return true;
  }

  Reply FrameAt(std::int64_t time) const {
    if (time > last_wind_) return {{}, Status::NoWind, last_wind_};

    auto result = std::make_shared<WR_GribRecordSet>(id_);
    result->m_Reference_Time = time;
    for (const auto index : routing_fields) {
      if (result->m_GribRecordPtrArray[index]) continue;
      const auto& field = fields_[index];
      const auto after = std::lower_bound(field.begin(), field.end(), time,
          [](const Field& a, std::int64_t b) { return a.time < b; });
      if (after == field.end()) continue;
      if (after->time == time) {
        result->SetSharedGribRecord(index, after->grid);
        continue;
      }
      if (after == field.begin()) continue;
      const auto before = std::prev(after);
      const auto start = (before->time - first_) / 60;
      const auto end = (after->time - first_) / 60;
      const auto now = (time - first_) / 60;
      if (end < start || now < start || now > end) continue;
      if (start == end) {
        result->SetSharedGribRecord(index, before->grid);
        continue;
      }
      const auto fraction = static_cast<double>(now - start) / (end - start);
      if (index == Idx_WIND_VY || index == Idx_SEACURRENT_VY) continue;
      if ((index == Idx_WIND_VX || index == Idx_SEACURRENT_VX) &&
          before->partner && after->partner) {
        GribRecord* y = nullptr;
        auto* x = GribRecord::DeferredVector(
            y, before->grid, before->partner, after->grid, after->partner, fraction);
        const auto y_index = index == Idx_WIND_VX ? Idx_WIND_VY : Idx_SEACURRENT_VY;
        result->SetUnRefGribRecord(index, x);
        result->SetUnRefGribRecord(y_index, y);
      } else {
        const auto direction = index == Idx_WVDIR;
        result->SetUnRefGribRecord(index,
            GribRecord::DeferredScalar(before->grid, after->grid, fraction, direction));
      }
    }
    if (!result->m_GribRecordPtrArray[Idx_WIND_VX] ||
        !result->m_GribRecordPtrArray[Idx_WIND_VY])
      return {{}, Status::NoWind, last_wind_};
    return {Shared_GribRecordSet(std::move(result)), Status::Available, last_wind_};
  }

private:
  std::array<std::vector<Field>, Idx_COUNT> fields_;
  std::int64_t first_{};
  std::int64_t last_wind_{};
  unsigned int id_{};
};

GribTimelineFrameCache::ForecastImport GribTimelineFrameCache::ImportSource(
    const GribRecordSet* const* records, std::size_t count,
    std::shared_ptr<const void> lease, int allowance_mib,
    std::size_t provider_bytes, bool automatic) {
  ForecastImport result{false, 0, allowance_mib};
  if (!records || !count || count > kFrameCapacity || !lease ||
      !configured_ || allowance_mib < kMinimumReadOnlyForecastMiB)
    return result;

  constexpr int minimum_views_mib = 8;
  const auto source_bytes = ForecastSource::Measure(records, count, provider_bytes);
  if (!source_bytes) return result;
  const auto view_target_mib =
      std::clamp<std::uint64_t>(minimum_views_mib + count / 6, minimum_views_mib, 64);
  const auto source_mib = RoundUpMiB(*source_bytes);
  result.required_mib = std::max<std::uint64_t>(
      kMinimumReadOnlyForecastMiB, source_mib + minimum_views_mib);
  if (result.required_mib > static_cast<std::uint64_t>(allowance_mib))
    return result;
  if (automatic)
    allowance_mib = static_cast<int>(std::min<std::uint64_t>(
        allowance_mib, std::max(result.required_mib, source_mib + view_target_mib)));

  try {
    auto source = std::make_shared<ForecastSource>();
    if (!source->Import(records, count, lease)) return result;
    source_bytes_ = static_cast<std::size_t>(*source_bytes);
    source_ = std::move(source);
    effective_mib_ = current_limit_mib_ = allowance_mib;
    required_reserve_mib_ = kGribTimelineCacheBaseReserveMiB + 2ULL * allowance_mib;
    const auto views_available = MiBToBytes(allowance_mib) - source_bytes_;
    // Most views hold references and interpolation metadata. The weight
    // limit also bounds the materialized views of mixed-resolution grids.
    source_view_limit_bytes_ = std::min(views_available, MiBToBytes(view_target_mib));
    cache_.SetMaximumWeight(source_view_limit_bytes_);
    result.admitted = true;
    result.allowance_mib = allowance_mib;
  } catch (const std::bad_alloc&) {
    return result;
  }
  return result;
}

GribTimelineFrameCache::GribTimelineFrameCache()
    : cache_(kFrameCapacity,
             MiBToBytes(kMainGribTimelineCacheDefaultMiB),
             [](const Reply& reply) {
               return reply.frame.EstimatedMemoryBytes();
             }, kMissingFrameCapacity) {}

GribTimelineCacheAdmission GribTimelineFrameCache::Configure(
    int requested_mib, bool quick, std::uint64_t available_mib) {
  const auto admission = EvaluateGribTimelineCacheAdmission(
      requested_mib, quick, available_mib);
  requested_mib_ = admission.requested_mib;
  effective_mib_ = admission.effective_mib;
  current_limit_mib_ = effective_mib_;
  standard_mib_ = GribTimelineCacheFallbackMiB(quick);
  required_reserve_mib_ = kGribTimelineCacheBaseReserveMiB +
                          2ULL * effective_mib_;
  // A reduced allowance may still exceed the historical floor and needs the
  // same runtime guard as a fully admitted request.
  runtime_guard_enabled_ = true;
  configured_ = true;
  next_memory_check_milliseconds_ = 0;
  cache_.SetMaximumWeight(MiBToBytes(effective_mib_));
  return admission;
}

GribTimelineFrameCache::Reply GribTimelineFrameCache::Acquire(
    std::int64_t key, long timeout_milliseconds,
    const std::function<bool()>& cancelled, bool* cache_hit,
    std::atomic<unsigned>* waiters) {
  Reply reply;
  cache_.AcquireRequest(key, &reply, timeout_milliseconds,
      [this](const Request& request) {
        if (source_) {
          const auto started = std::chrono::steady_clock::now();
          try {
            Publish(request, source_->FrameAt(request.key));
          } catch (const std::bad_alloc&) {
            PublishOutOfMemory(request);
          }
          local_build_microseconds_.fetch_add(
              std::chrono::duration_cast<std::chrono::microseconds>(
                  std::chrono::steady_clock::now() - started).count(),
              std::memory_order_relaxed);
          return;
        }
        std::function<void()> wakeup;
        {
          std::lock_guard<std::mutex> guard(queue_mutex_);
          requests_.push_back(request);
          wakeup = request_wakeup_;
        }
        if (wakeup) wakeup();
      }, cancelled, cache_hit, waiters);
  return reply;
}

std::optional<GribTimelineFrameCache::Request>
GribTimelineFrameCache::TakePendingRequest(bool allowPrefetch) {
  std::lock_guard<std::mutex> guard(queue_mutex_);
  while (!requests_.empty()) {
    const auto request = requests_.front();
    requests_.pop_front();
    if (cache_.IsPending(request)) return request;
  }
  for (auto it = next_slices_.begin(); it != next_slices_.end();) {
    if (!cache_.IsPending(*it)) { it = next_slices_.erase(it); continue; }
    if ((allowPrefetch && prefetch_enabled_.load()) || cache_.HasWaiters(*it)) {
      const auto request = *it;
      next_slices_.erase(it);
      return request;
    }
    ++it;
  }
  return std::nullopt;
}

void GribTimelineFrameCache::WakeHost() {
  std::function<void()> wakeup;
  {
    std::lock_guard<std::mutex> guard(queue_mutex_);
    wakeup = request_wakeup_;
  }
  if (wakeup) wakeup();
}

void GribTimelineFrameCache::PrefetchNextSlice(const Request& request, std::size_t bytes) {
  // At most three upcoming canonical slices, with demand priority and
  // space reserved for ordinary replies. This never changes requested times
  // or promotes an unavailable forecast to available weather.
  constexpr std::int64_t cadence = 15 * 60;
  if (!prefetch_enabled_.load() || request.prefetch || request.key % cadence || !configured_) return;
  const auto limit = MiBToBytes(current_limit_mib_);
  if (bytes > limit / 6 || cache_.TotalWeight() > limit - 6 * bytes) return;
  try {
    std::lock_guard<std::mutex> guard(queue_mutex_);
    for (auto it = next_slices_.begin(); it != next_slices_.end();)
      if (!cache_.IsPending(*it)) it = next_slices_.erase(it); else ++it;
    for (unsigned n = 1; n <= 3 && next_slices_.size() < 3; ++n)
      if (const auto next = cache_.Prefetch(request.key + n * cadence))
        next_slices_.push_back(*next);
  } catch (const std::bad_alloc&) {
    // Preparation is optional; the ordinary demand path remains authoritative.
  }
}

void GribTimelineFrameCache::SetRequestWakeup(std::function<void()> wakeup) {
  std::lock_guard<std::mutex> guard(queue_mutex_);
  request_wakeup_ = std::move(wakeup);
}

bool GribTimelineFrameCache::TryResident(std::int64_t key,
                                         Shared_GribRecordSet* value) const {
  Reply reply;
  if (!value || !cache_.TryResident(key, &reply)) return false;
  *value = std::move(reply.frame);
  return true;
}

bool GribTimelineFrameCache::Publish(const Request& request,
                                     const Reply& reply) {
  ApplyRuntimeMemoryGuard();
  return cache_.Publish(request, reply, reply.status == Status::Available,
                        {{}, Status::OutOfMemory});
}

void GribTimelineFrameCache::PublishFrame(
    const Request& request, const GribRecordSet* grib,
    std::optional<std::int64_t> windForecastEnd) {
  if (!grib || !grib->m_GribRecordPtrArray[Idx_WIND_VX] ||
      !grib->m_GribRecordPtrArray[Idx_WIND_VY]) {
    PublishMissingFrame(request, grib != nullptr, windForecastEnd);
    return;
  }

  const auto* wind = grib->m_GribRecordPtrArray[Idx_WIND_VX];
  // The ABI does not expose the provider's record-set ID.
  const unsigned int id = static_cast<unsigned int>(wind->getRecordRefDate()) ^
      (static_cast<unsigned int>(wind->getIdCenter()) << 24) ^
      (static_cast<unsigned int>(wind->getNi()) << 16);
  /* copy the grib record set */
  try {
    auto copied = std::make_shared<WR_GribRecordSet>(id);
    copied->m_Reference_Time = grib->m_Reference_Time;
    for (const auto i : routing_fields) {
      if (grib->m_GribRecordPtrArray[i]) {
        copied->SetUnRefGribRecord(i, new GribRecord(*grib->m_GribRecordPtrArray[i]));
      }
    }
    Shared_GribRecordSet frame(std::move(copied));
    const auto bytes = frame.EstimatedMemoryBytes();
    // A 12-hour Wayfinder step visits 48 quarter-hour frames repeatedly.
    // Only reserve space when a large grid is already being reloaded.
    if (windows_requested_.load(std::memory_order_relaxed) &&
        !source_ && !WindowsActive() && !request.prefetch &&
        current_limit_mib_ >= 32 && bytes > MiBToBytes(current_limit_mib_) / 64 &&
        cache_.Stats().reloads_after_eviction >= 24) {
      cache_.SetMaximumWeight(MiBToBytes(current_limit_mib_ - kWindowBudgetMiB));
      windows_active_.store(true, std::memory_order_relaxed);
    }
    if (request.prefetch) {
      ApplyRuntimeMemoryGuard();
      const auto limit = MiBToBytes(current_limit_mib_);
      if ((bytes > limit || cache_.TotalWeight() > limit - bytes) &&
          cache_.DiscardUnusedPrefetch(request))
        return;
    }
    if (windForecastEnd && *windForecastEnd < request.key) windForecastEnd.reset();
    if (Publish(request, {frame, Status::Available, windForecastEnd}))
      PrefetchNextSlice(request, bytes);
  } catch (const std::bad_alloc&) {
    PublishOutOfMemory(request);
  }
}

void GribTimelineFrameCache::PublishMissingFrame(
    const Request& request, bool hasFrame,
    std::optional<std::int64_t> windForecastEnd) {
  if (!cache_.DiscardUnusedPrefetch(request))
    Publish(request, {{}, hasFrame ? Status::NoWind : Status::NoFrame,
                      windForecastEnd});
}

void GribTimelineFrameCache::PublishUnavailable(const Request& request) {
  if (!cache_.DiscardUnusedPrefetch(request))
    cache_.PublishUnavailable(request, {{}, Status::NoReply});
}

void GribTimelineFrameCache::PublishOutOfMemory(const Request& request) {
  cache_.Abandon(request, {{}, Status::OutOfMemory});
}

GribTimelineFrameCache::Reply GribTimelineFrameCache::SampleWindow(std::int64_t key) {
  if (!WindowsActive() || key < 0) return {};
  std::lock_guard<std::mutex> lock(windows_mutex_);
  const auto& slot = windows_[(key / 900) % windows_.size()];
  return slot.key == key ? slot.reply : Reply{};
}

void GribTimelineFrameCache::StoreSampleWindow(std::int64_t key, double lat, double lon,
                                               const Reply& frame) {
  const auto* input = frame.frame.GetGribRecordSet();
  if (!WindowsActive() || key < 0 || !input || frame.status != Status::Available) return;
  try {
    auto copy = std::make_shared<WR_GribRecordSet>(input->m_ID);
    copy->m_Reference_Time = input->m_Reference_Time;
    // Only fields consumed by OpenCpnWeatherProvider::load. Do not
    // serve coverage checks, gust extraction or other whole-grid users.
    for (auto field : {Idx_WIND_VX, Idx_WIND_VY, Idx_SEACURRENT_VX, Idx_SEACURRENT_VY,
                       Idx_HTSIGW, Idx_WVDIR, Idx_WVPER}) {
      const auto* grid = input->m_GribRecordPtrArray[field];
      if (!grid) continue;
      auto window = grid->SampleWindow(lat, lon);
      if (!window) return;
      copy->SetUnRefGribRecord(field, window.release());
    }
    std::lock_guard<std::mutex> lock(windows_mutex_);
    windows_[(key / 900) % windows_.size()] =
        {key, {Shared_GribRecordSet(std::move(copy)), Status::Available, frame.windForecastEnd}};
  } catch (const std::bad_alloc&) {
    // The caller retains its full frame and can continue normally.
  }
}

void GribTimelineFrameCache::NotifyAll() { cache_.NotifyAll(); }

std::size_t GribTimelineFrameCache::Clear(bool reset_statistics) {
  const std::size_t released = cache_.TotalWeight();
  std::lock_guard<std::mutex> guard(queue_mutex_);
  requests_.clear();
  next_slices_.clear();
  cache_.Clear(reset_statistics);
  windows_requested_.store(false, std::memory_order_relaxed);
  windows_active_.store(false, std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lock(windows_mutex_);
    for (auto& w : windows_) w = Window{};
  }
  source_.reset();
  source_bytes_ = 0;
  source_view_limit_bytes_ = 0;
  local_build_microseconds_ = 0;
  next_memory_check_milliseconds_ = 0;
  return released;
}

std::size_t GribTimelineFrameCache::TotalWeight() const {
  return cache_.TotalWeight();
}

std::size_t GribTimelineFrameCache::Size() const { return cache_.Size(); }

GribTimelineFrameCache::Statistics GribTimelineFrameCache::Stats() const {
  return cache_.Stats();
}

void GribTimelineFrameCache::ApplyRuntimeMemoryGuard() {
  if (!runtime_guard_enabled_) return;
  std::lock_guard<std::mutex> guard(memory_mutex_);
  const std::int64_t now = MonotonicMilliseconds();
  if (now < next_memory_check_milliseconds_) return;
  next_memory_check_milliseconds_ = now + 1000;

  const std::uint64_t available_mib = AvailablePhysicalMemoryMiB();
  if (!available_mib) return;
  const std::uint64_t current_mib = (cache_.TotalWeight() + source_bytes_ + WindowReserveBytes() + kMiB - 1) / kMiB;
  const std::uint64_t growable_mib =
      available_mib > required_reserve_mib_
          ? available_mib - required_reserve_mib_
          : 0;
  const std::uint64_t safe_mib = std::min<std::uint64_t>(
      effective_mib_, current_mib + growable_mib);
  int guarded_mib = static_cast<int>(std::max<std::uint64_t>(
      standard_mib_, safe_mib));
  guarded_mib = std::min(guarded_mib, current_limit_mib_);
  if (available_mib < kGribTimelineCacheBaseReserveMiB)
    guarded_mib = PressureCacheLimitMiB(current_limit_mib_, available_mib);
  if (guarded_mib != current_limit_mib_) {
    wxLogMessage(
        "WR_GRIB_TIMELINE_CACHE_GUARD previous_limit_mib=%d "
        "new_limit_mib=%d retained_mib=%llu available_mib=%llu "
        "required_reserve_mib=%llu",
        current_limit_mib_, guarded_mib,
        static_cast<unsigned long long>(current_mib),
        static_cast<unsigned long long>(available_mib),
        static_cast<unsigned long long>(required_reserve_mib_));
    current_limit_mib_ = guarded_mib;
  }
  const auto bytes = MiBToBytes(guarded_mib);
  const auto reserved = source_bytes_ + WindowReserveBytes();
  const auto available = bytes > reserved ? bytes - reserved : 0;
  cache_.SetMaximumWeight(source_ ? std::min(available, source_view_limit_bytes_) : available);
}

}  // namespace weather_routing
