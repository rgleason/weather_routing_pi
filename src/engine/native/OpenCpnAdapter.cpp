#include <wx/bitmap.h>
#include <wx/colour.h>
#include <wx/datetime.h>
#include <wx/font.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <fstream>
#include <span>
#include <json/json.h>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ConstraintChecker.h"
#include "ModernNativeRoute.h"
#include "ProfessionalQuickPolicy.h"
#include "ValidatedRouteReporting.h"
#include "ForecastTimeBucket.h"
#include "QuickCompletion.h"
#include "RouteMapOverlay.h"
#include "RoutingQualityPolicy.h"
#include "RoutingResourcePolicy.h"
#include "SunCalculator.h"
#include "SystemMemory.h"
#include "CalculationHelperPolicy.h"
#include "WeatherDataProvider.h"
#include "engine/native/ComfortAlternatives.h"
#include "engine/native/Combination.h"
#include "engine/native/CombinationCoast.h"
#include "engine/native/CombinationRefinement.h"
#include "engine/native/ConstraintTime.h"
#include "engine/native/CoordinateNormalization.h"
#include "engine/native/DepartureCoursePreflight.h"
#include "engine/native/RoutingMethodExecution.h"
#include "engine/native/RoutingStepExecutor.h"
#include "engine/native/RoutingEngineSequence.h"
#include "engine/adaptive/Controller.h"
#include "engine/adaptive/AdvisoryWeather.h"
#include "engine/adaptive/NativeFeedback.h"
#include "engine/adaptive/Quick2.h"
#include "engine/corridor/Engine.h"
#include "engine/wayfinder/Engine.h"
#include "../corridor/DepartureGuide.h"
#include "../wayfinder/DepartureExit.h"
#include "../corridor/ArrivalGuide.h"
#include "../corridor/ForecastField.h"
#include "engine/meridian/Engine.h"
#include "engine/meridian/ShorelineHints.h"
#include "engine/adaptive/StandardRecovery.h"
#include "engine/native/RouteGust.h"
#include "engine/native/StandardCoastalCoverage.h"
#include "quick2_routing/Engine.h"
#include "atlas_routing/Engine.h"
#include "engine/native/WeatherCoverage.h"
#include "engine/native/NearbyWaveHeight.h"
#include "original_routing/Engine.h"
#include "original_routing/Offshore.h"
#include "supercpn/weather_routing/AlternativeEngine.h"
#include "supercpn/weather_routing/ArrivalPlanner.h"
#include "supercpn/weather_routing/Engine.h"
#include "supercpn/weather_routing/QuickEngine.h"
#include "supercpn/weather_routing/PartialRoutes.h"

namespace {
namespace wr = supercpn::weather_routing;

wxDateTime ToWx(wr::TimePoint time) {
  return wxDateTime(static_cast<time_t>(time.time_since_epoch().count()));
}

wr::TimePoint ToNative(const wxDateTime& time) {
  return wr::TimePoint{
      wr::Duration{static_cast<std::int64_t>(time.GetTicks())}};
}

bool Complete(wr::RoutingStatus status) {
  return status == wr::RoutingStatus::Complete ||
         status == wr::RoutingStatus::CompleteUsingReverseRecovery ||
         status == wr::RoutingStatus::CompleteUsingFrontierRecovery ||
         status == wr::RoutingStatus::CompleteUsingGraphFallback;
}

std::uint64_t RouteFingerprint(const std::vector<wr::RouteLeg>& legs) {
  if (legs.empty()) return 0;
  std::uint64_t hash = 1469598103934665603ULL;
  constexpr std::uint64_t prime = 1099511628211ULL;
  const auto quantize = [](double value, double scale) {
    return std::isfinite(value)
               ? static_cast<std::int64_t>(std::llround(value * scale))
               : std::numeric_limits<std::int64_t>::min();
  };
  for (const wr::RouteLeg& leg : legs) {
    const std::int64_t values[] = {
        quantize(leg.start.latitude, 1e7),
        quantize(leg.start.longitude, 1e7),
        quantize(leg.end.latitude, 1e7),
        quantize(leg.end.longitude, 1e7),
        leg.startTime.time_since_epoch().count(),
        leg.endTime.time_since_epoch().count(),
        quantize(leg.headingDegrees, 1000.0),
        quantize(leg.courseOverGroundDegrees, 1000.0)};
    for (std::int64_t value : values) {
      std::uint64_t bits = static_cast<std::uint64_t>(value);
      for (int byte = 0; byte < 8; ++byte) {
        hash ^= bits & 0xffU;
        hash *= prime;
        bits >>= 8U;
      }
    }
  }
  return hash;
}

struct OpenCpnSample {
  bool available{};
  double windFromWater{};
  double windSpeedWater{};
  double windFromGround{};
  double windSpeedGround{};
  double currentToward{};
  double currentSpeed{};
  double waveHeight{std::numeric_limits<double>::quiet_NaN()};
  double waveDirection{std::numeric_limits<double>::quiet_NaN()};
  double wavePeriod{std::numeric_limits<double>::quiet_NaN()};
  bool estimatedWaveHeight{};
  int dataMask{};
  wr::TimePoint sampleTime{};
};

struct OpenCpnWeatherCacheKey {
  std::int64_t time{};
  int latitude{};
  int longitude{};
  bool operator==(const OpenCpnWeatherCacheKey&) const = default;
};

struct OpenCpnWeatherCacheKeyHash {
  std::size_t operator()(const OpenCpnWeatherCacheKey& key) const noexcept {
    std::size_t value = std::hash<std::int64_t>{}(key.time);
    value ^= std::hash<int>{}(key.latitude) + 0x9e3779b9U + (value << 6U) +
             (value >> 2U);
    value ^= std::hash<int>{}(key.longitude) + 0x9e3779b9U + (value << 6U) +
             (value >> 2U);
    return value;
  }
};

struct OpenCpnSharedWeatherCache {
  std::mutex mutex;
  std::condition_variable ready;
  std::unordered_map<OpenCpnWeatherCacheKey, OpenCpnSample,
                     OpenCpnWeatherCacheKeyHash>
      samples;
  std::unordered_set<OpenCpnWeatherCacheKey, OpenCpnWeatherCacheKeyHash>
      inFlight;
  using TimeBuckets =
      std::unordered_map<std::int64_t, weather_routing::ForecastBucketDecision>;
  TimeBuckets certifiedTimes;
  std::unordered_set<std::int64_t> checkingTimes;
  std::atomic<std::uint64_t> calls{}, sampleMisses{}, interpolationUs{}, sharedWaitUs{}, frameWaitUs{};
  std::size_t sampleLimit{500000};
  ~OpenCpnSharedWeatherCache() {
    wxLogMessage("WR_SHARED_WEATHER_CACHE calls=%llu sample_build_worker_ms=%.3f "
        "shared_wait_ms=%.3f frame_wait_ms=%.3f resident_samples=%zu time_buckets=%zu",
        static_cast<unsigned long long>(calls.load()), interpolationUs.load()/1000.0,
        sharedWaitUs.load()/1000.0, frameWaitUs.load()/1000.0,
        samples.size(), certifiedTimes.size());
  }
};

std::shared_ptr<OpenCpnSharedWeatherCache> SharedWeatherCacheFor(
    const RouteMapConfiguration& configuration, bool additionalHelpers = false) {
  // A canonical bucket is deterministic only within one route's immutable
  // service context. Reusing populated samples between departure candidates
  // was observed to change the retained native frontier: an 08:00 candidate
  // failed after a 09:00 candidate warmed the family cache but succeeded with
  // an identical state budget in isolation. Each authoritative candidate now
  // owns this bounded cache. The departure scheduler runs native candidates
  // one at a time, so isolation does not multiply the peak working set.
  auto cache = std::make_shared<OpenCpnSharedWeatherCache>();
  cache->sampleLimit = weather_routing::PreparedWeatherSampleLimit(additionalHelpers,
      configuration.IsFastEngine(),weather_routing::AvailablePhysicalMemoryMiB());
  return cache;
}

class OpenCpnWeatherProvider final : public wr::WeatherProvider {
public:
  OpenCpnWeatherProvider(RouteMapOverlay& overlay,
                         RouteMapConfiguration configuration,
                         std::shared_ptr<std::atomic_bool> methodStop = {},
                         std::shared_ptr<OpenCpnSharedWeatherCache> shared = {})
      : overlay_(overlay),
        configuration_(std::move(configuration)),
        methodStop_(std::move(methodStop)),
        sharedCache_(shared ? std::move(shared) : SharedWeatherCacheFor(configuration_,overlay.AdditionalCalculationHelpersEnabled())) {
    // Weather queries need service settings, not boat performance tables or
    // search headings. Preserve independent mutable per-query snapshots.
    if (configuration_.UseGrib && configuration_.EngineSettings.engine ==
                                      weather_routing::RoutingEngine::Wayfinder) {
      windowCache_ = overlay_.GribTimelineCache();
      if (windowCache_) windowCache_->RequestWayfinderWindows();
    }
    configuration_.boat.Polars.clear();
    configuration_.DegreeSteps.clear();
  }

  ~OpenCpnWeatherProvider() override {
    // Each lane owns its hot counters. Publish once to avoid a shared cache
    // line bouncing between workers on every wind/current/wave lookup.
    sharedCache_->calls.fetch_add(cacheCalls_, std::memory_order_relaxed);
  }

  wr::ParameterCoverage windCoverage() const override {
    // A fallback setting alone cannot establish provider readiness. Keep the
    // solver's blended-source policy, but inspect the GRIB bounds separately
    // for the user's setup/coverage report.
    const bool fallbackReady = configuration_.ClimatologyType == RouteMapConfiguration::AVERAGE
        ? RouteMap::ClimatologyData && WeatherDataProvider::CanInvokeClimatology(ClimatologyService::Wind)
        : configuration_.ClimatologyType > RouteMapConfiguration::CURRENTS_ONLY &&
            RouteMap::ClimatologyWindAtlasData && WeatherDataProvider::CanInvokeClimatology(ClimatologyService::WindAtlas);
    if (fallbackReady)
      return {true, {}, {}, {-180.0, -90.0, 180.0, 90.0}, identity()};
    auto coverage = forecastWindCoverage();
    // The generic engine preflight estimates the passage at three knots.
    // Use the confirmed end for display and actual wind queries, since a
    // faster boat can complete within a shorter forecast.
    coverage.ends.reset();
    return coverage;
  }

  // Read each forecast slice once. Avoid populating the full route weather
  // cache with millions of wind-only samples used solely for ranking.
  original_routing::WindHint forecastHint() const {
    return [this, frame = Shared_GribRecordSet{},
            last = std::optional<wr::TimePoint>{}, ready = false](
               wr::GeoPoint p, wr::TimePoint time) mutable -> wr::Vector2 {
      if (!last || time != *last) {
        last = time;
        ready = acquireFrame(ToWx(time), frame);
      }
      const auto* records = ready ? frame.GetGribRecordSet() : nullptr;
      double speed, angle;
      if (!records || !records->m_GribRecordPtrArray[Idx_WIND_VX] ||
          !records->m_GribRecordPtrArray[Idx_WIND_VY] ||
          !GribRecord::getInterpolatedValues(
              speed, angle, records->m_GribRecordPtrArray[Idx_WIND_VX],
              records->m_GribRecordPtrArray[Idx_WIND_VY], p.longitude,
              p.latitude))
        return {};
      return wr::speedDirectionToVector(
          speed * (3.6 / 1.852) * configuration_.WindStrength, angle + 180.);
    };
  }

  wr::ParameterCoverage forecastWindCoverage() const {
    if (windCoverage_) return *windCoverage_;
    wr::ParameterCoverage coverage;
    Shared_GribRecordSet frame;
    std::optional<std::int64_t> windForecastEnd;
    if (configuration_.UseGrib && acquireFrame(
            configuration_.StartTime, frame, &windForecastEnd)) {
      const auto* records = frame.GetGribRecordSet();
      const auto* u = records ? records->m_GribRecordPtrArray[Idx_WIND_VX] : nullptr;
      const auto* v = records ? records->m_GribRecordPtrArray[Idx_WIND_VY] : nullptr;
      if (u && v)
        coverage = weather_routing::native::WindGridCoverage(
            u->getLonMin(), u->getLatMin(), u->getLonMax(), u->getLatMax(),
            u->getDi(), v->getLonMin(), v->getLatMin(), v->getLonMax(),
            v->getLatMax(), v->getDi());
    }
    if (windForecastEnd) coverage.ends = wr::TimePoint{wr::Duration{*windForecastEnd}};
    windCoverage_ = coverage;
    return coverage;
  }

  wr::ParameterCoverage currentCoverage() const override {
    return {configuration_.Currents,
            {},
            {},
            {-180.0, -90.0, 180.0, 90.0},
            identity()};
  }
  wr::ParameterCoverage waveCoverage() const override {
    if (waveCoverage_) return *waveCoverage_;
    wr::ParameterCoverage coverage;
    Shared_GribRecordSet frame;
    if (configuration_.UseGrib && acquireFrame(
            configuration_.StartTime, frame)) {
      const auto* records = frame.GetGribRecordSet();
      const auto* h = records ? records->m_GribRecordPtrArray[Idx_HTSIGW] : nullptr;
      if (h)
        coverage = weather_routing::native::WindGridCoverage(
            h->getLonMin(), h->getLatMin(), h->getLonMax(), h->getLatMax(), h->getDi(),
            h->getLonMin(), h->getLatMin(), h->getLonMax(), h->getLatMax(), h->getDi());
    }
    // This describes the departure frame only. Missing cells and later wave
    // coverage are checked by the same sampler during search and validation.
    waveCoverage_ = coverage;
    return coverage;
  }

  wr::WindSample wind(wr::GeoPoint position,
                      wr::TimePoint time) const override {
    const OpenCpnSample sample = load(position, time);
    wr::WindSample result;
    if (!sample.available) return result;
    result.available = true;
    result.velocity = wr::speedDirectionToVector(sample.windSpeedWater,
                                                 sample.windFromWater + 180.0);
    result.metadata = metadata((sample.dataMask & Position::CLIMATOLOGY_WIND)
                                   ? wr::EnvironmentalSource::Climatology
                                   : wr::EnvironmentalSource::GribForecast,
                               sample.sampleTime);
    if (sample.dataMask & Position::CLIMATOLOGY_WIND_AFTER_FORECAST)
      result.metadata.fallbackReasonCode = wr::TransitionReason::TemporalCoverageEnded;
    else if (sample.dataMask & Position::CLIMATOLOGY_WIND_OUTSIDE_GRID)
      result.metadata.fallbackReasonCode = wr::TransitionReason::GeographicCoverageEnded;
    else if (sample.dataMask & Position::CLIMATOLOGY_WIND_MISSING_CELL)
      result.metadata.fallbackReasonCode = wr::TransitionReason::MissingCell;
    else if (sample.dataMask & Position::CLIMATOLOGY_WIND_NO_FRAME)
      result.metadata.fallbackReasonCode = wr::TransitionReason::ParameterUnavailable;
    return result;
  }

  wr::CurrentSample current(wr::GeoPoint position,
                            wr::TimePoint time) const override {
    const OpenCpnSample sample = load(position, time);
    wr::CurrentSample result;
    if (!configuration_.Currents || !sample.available ||
        !(sample.dataMask &
          (Position::GRIB_CURRENT | Position::CLIMATOLOGY_CURRENT)))
      return result;
    result.available = true;
    result.velocity =
        wr::speedDirectionToVector(sample.currentSpeed, sample.currentToward);
    result.metadata =
        metadata((sample.dataMask & Position::CLIMATOLOGY_CURRENT)
                     ? wr::EnvironmentalSource::XtdCurrentPrediction
                     : wr::EnvironmentalSource::GribForecast,
                 sample.sampleTime);
    if (sample.dataMask & Position::CLIMATOLOGY_CURRENT)
      result.metadata.modelIdentity = "OpenCPN climatology current";
    return result;
  }

  wr::WaveSample waves(wr::GeoPoint position,
                       wr::TimePoint time) const override {
    const OpenCpnSample sample = load(position, time);
    wr::WaveSample result;
    if (!std::isfinite(sample.waveHeight)) return result;
    result.available = true;
    result.significantHeightMetres = sample.waveHeight;
    result.directionFromDegrees = sample.waveDirection;
    result.periodSeconds = sample.wavePeriod;
    result.nearbyHeightEstimate = sample.estimatedWaveHeight;
    result.metadata =
        metadata(wr::EnvironmentalSource::GribForecast, sample.sampleTime);
    if (sample.estimatedWaveHeight)
      result.metadata.fallbackReason = "maximum of nearby connected-water wave-height cells (within 15 NM)";
    return result;
  }

  std::string identity() const override {
    return "OpenCPN GRIB/climatology timeline";
  }

  struct CacheDiagnostics {
    std::uint64_t calls{};
    std::uint64_t immediateHits{};
    std::uint64_t localHits{};
    std::uint64_t sharedHits{};
    std::uint64_t misses{};
    std::uint64_t waits{};
    std::uint64_t interpolationMicroseconds{};
  };

  std::shared_ptr<OpenCpnSharedWeatherCache> SharedCache() const { return sharedCache_; }

  CacheDiagnostics cacheDiagnostics() const {
    return {cacheCalls_,
            cacheImmediateHits_,
            cacheLocalHits_,
            cacheHits_,
            cacheMisses_,
            cacheWaits_,
            cacheInterpolationMicroseconds_};
  }

private:
  mutable std::optional<wr::ParameterCoverage> windCoverage_;
  mutable std::optional<wr::ParameterCoverage> waveCoverage_;

  struct LocalCacheSlot {
    bool valid{};
    OpenCpnWeatherCacheKey key{};
    OpenCpnSample sample{};
  };

  static wr::EnvironmentalSourceMetadata metadata(
      wr::EnvironmentalSource source, wr::TimePoint time) {
    return {
        source, "OpenCPN weather services", "OpenCPN timeline", {}, time, {},
        {}};
  }

  std::int64_t weatherSampleTime(std::int64_t requested) const {
    const auto centre = weather_routing::RoundedWeatherTime(requested);
    if (!configuration_.UseGrib) return centre;
    if (auto found = preciseTimeBuckets_.find(centre);
        found != preciseTimeBuckets_.end())
      return found->second ? requested : centre;
    {
      std::unique_lock<std::mutex> lock(sharedCache_->mutex);
      for (;;) {
        if (methodStop_ && methodStop_->load(std::memory_order_relaxed)) return requested;
        if (auto found = sharedCache_->certifiedTimes.find(centre);
            found != sharedCache_->certifiedTimes.end()) {
          preciseTimeBuckets_.emplace(centre, found->second.precise);
          return found->second.precise ? requested : centre;
        }
        if (sharedCache_->checkingTimes.insert(centre).second) break;
        const auto began = std::chrono::steady_clock::now();
        sharedCache_->ready.wait_for(lock, std::chrono::milliseconds(25));
        sharedCache_->sharedWaitUs.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now()-began).count(), std::memory_order_relaxed);
      }
    }
    struct TimeFlight {
      std::shared_ptr<OpenCpnSharedWeatherCache> cache;
      std::int64_t key;
      ~TimeFlight() {
        { std::lock_guard<std::mutex> lock(cache->mutex); cache->checkingTimes.erase(key); }
        cache->ready.notify_all();
      }
    } timeFlight{sharedCache_, centre};
    weather_routing::ForecastBucketDecision decision;
    {
      // Legacy GRIB providers expose frames, not their dataset time bounds.
      // Certify each bucket once using its edges. Boundary buckets retain
      // exact times; interior buckets keep the established fast sampling.
      const auto mask = [&](std::int64_t time) {
        Shared_GribRecordSet frame;
        std::optional<std::int64_t> windForecastEnd;
        if (!acquireFrame(ToWx(wr::TimePoint{wr::Duration{time}}),
                          frame, &windForecastEnd)) {
          // Even a bucket with no usable frame can straddle forecast expiry.
          constexpr unsigned kAfterWindForecast = 32U;
          return windForecastEnd && time > *windForecastEnd ? kAfterWindForecast : 0U;
        }
        const auto* records = frame.GetGribRecordSet();
        if (!records) return 0U;
        const auto has = [&](int index) {
          return records->m_GribRecordPtrArray[index] != nullptr;
        };
        unsigned fields = has(Idx_WIND_VX) && has(Idx_WIND_VY) ? 1U : 0U;
        if (configuration_.Currents && has(Idx_SEACURRENT_VX) &&
            has(Idx_SEACURRENT_VY)) fields |= 2U;
        if (has(Idx_HTSIGW)) fields |= 4U;
        if (has(Idx_WVDIR)) fields |= 8U;
        if (has(Idx_WVPER)) fields |= 16U;
        return fields;
      };
      const auto before = mask(centre - weather_routing::kWeatherSliceSeconds / 2);
      const auto at = mask(centre);
      const auto after = mask(centre + weather_routing::kWeatherSliceSeconds / 2);
      decision = weather_routing::ClassifyForecastBucket(
          before, at, after, configuration_.Currents);
    }
    if (methodStop_ && methodStop_->load(std::memory_order_relaxed)) return requested;
    {
      std::lock_guard<std::mutex> lock(sharedCache_->mutex);
      sharedCache_->certifiedTimes.emplace(centre, decision);
    }
    preciseTimeBuckets_.emplace(centre, decision.precise);
    return decision.precise ? requested : centre;
  }

  OpenCpnSample load(wr::GeoPoint position, wr::TimePoint requested) const {
    if (methodStop_ && methodStop_->load(std::memory_order_relaxed)) return {};
    ++cacheCalls_;
    // Fifteen-minute weather slices match final validation and avoid a full
    // copied GRIB grid for every sub-second timestamp encountered by graph
    // labels. A 0.01-degree spatial key is roughly 0.36 NM east/west in the
    // Irish Sea and 0.60 NM north/south. This is still 2.5 times finer in each
    // dimension than the 0.025-degree high-resolution Irish Sea fixture (and
    // materially finer than common forecast grids), while avoiding hundreds
    // of thousands of distinct sub-grid interpolations which contain no new
    // forecast information.
    constexpr double kSpatialSlicesPerDegree = 100.0;
    const auto seconds = requested.time_since_epoch().count();
    const auto quantizedSeconds = weatherSampleTime(seconds);
    const OpenCpnWeatherCacheKey key{
        quantizedSeconds,
        static_cast<int>(
            std::llround(position.latitude * kSpatialSlicesPerDegree)),
        static_cast<int>(
            std::llround(position.longitude * kSpatialSlicesPerDegree))};
    // Environment resolution requests wind, current and waves consecutively
    // for the same quantised point/time. Each route owns its provider, so this
    // single-entry hot cache removes two mutex/hash lookups per snapshot
    // without changing the shared cache key or any interpolated value.
    if (lastSampleValid_ && lastSampleKey_ == key) {
      ++cacheImmediateHits_;
      return lastSample_;
    }
    // Search frontiers revisit nearby canonical weather buckets frequently.
    // Keep a small route-local direct-mapped cache in front of the shared
    // route cache so repeated search visits do not serialize millions of
    // read-only hits on its mutex. A collision only loses a cache entry; it
    // cannot change the canonical value returned.
    const std::size_t localIndex =
        OpenCpnWeatherCacheKeyHash{}(key) & (localCache_.size() - 1U);
    LocalCacheSlot& local = localCache_[localIndex];
    if (local.valid && local.key == key) {
      ++cacheLocalHits_;
      lastSampleKey_ = key;
      lastSample_ = local.sample;
      lastSampleValid_ = true;
      return local.sample;
    }
    {
      std::unique_lock<std::mutex> lock(sharedCache_->mutex);
      for (;;) {
        if (methodStop_ && methodStop_->load(std::memory_order_relaxed)) return {};
        const auto found = sharedCache_->samples.find(key);
        if (found != sharedCache_->samples.end()) {
          ++cacheHits_;
          local.valid = true;
          local.key = key;
          local.sample = found->second;
          lastSampleKey_ = key;
          lastSample_ = found->second;
          lastSampleValid_ = true;
          return found->second;
        }
        if (sharedCache_->inFlight.insert(key).second) {
          ++cacheMisses_;
          sharedCache_->sampleMisses.fetch_add(1, std::memory_order_relaxed);
          break;
        }
        ++cacheWaits_;
        const auto began = std::chrono::steady_clock::now();
        sharedCache_->ready.wait_for(lock, std::chrono::milliseconds(25));
        sharedCache_->sharedWaitUs.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now()-began).count(), std::memory_order_relaxed);
      }
    }
    struct Flight {
      std::shared_ptr<OpenCpnSharedWeatherCache> cache;
      OpenCpnWeatherCacheKey key;
      bool active{true};
      ~Flight() {
        if (!active) return;
        { std::lock_guard<std::mutex> lock(cache->mutex); cache->inFlight.erase(key); }
        cache->ready.notify_all();
      }
    } flight{sharedCache_, key};
    const auto interpolationStarted = std::chrono::steady_clock::now();
    const auto publish = [&](const OpenCpnSample& sample) {
      cacheInterpolationMicroseconds_ +=
          std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now() - interpolationStarted)
              .count();
      {
        std::lock_guard<std::mutex> lock(sharedCache_->mutex);
        // A full-quality Irish Sea route can legitimately touch more than
        // 150k fine weather keys. Retaining the working set avoids repeatedly
        // interpolating evicted points; 500k entries remains a bounded cache
        // (roughly tens of MiB for this compact sample).
        const size_t cacheLimit = sharedCache_->sampleLimit;
        if (sharedCache_->samples.size() >= cacheLimit) {
          size_t erase = weather_routing::WeatherSampleEvictionBatch(cacheLimit);
          for (auto it = sharedCache_->samples.begin();
               it != sharedCache_->samples.end() && erase > 0;) {
            it = sharedCache_->samples.erase(it);
            --erase;
          }
        }
        try { sharedCache_->samples.emplace(key, sample); }
        catch (const std::bad_alloc&) {
          // Retaining an optional sample must not discard valid weather.
        }
        sharedCache_->inFlight.erase(key);
        flight.active = false;
      }
      sharedCache_->interpolationUs.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now()-interpolationStarted).count(), std::memory_order_relaxed);
      sharedCache_->ready.notify_all();
      local.valid = true;
      local.key = key;
      local.sample = sample;
      lastSampleKey_ = key;
      lastSample_ = sample;
      lastSampleValid_ = true;
      return sample;
    };

    const wr::TimePoint sampleTime{wr::Duration{quantizedSeconds}};
    // Interpolate at the key's canonical centre, not whichever fine-grained
    // search state happens to populate the bucket first. This makes shared
    // and retained-cache results independent of traversal, thread scheduling
    // and eviction order.
    const wr::GeoPoint samplePosition{key.latitude / kSpatialSlicesPerDegree,
                                      key.longitude / kSpatialSlicesPerDegree};
    using Timeline = weather_routing::GribTimelineFrameCache;
    const bool useWindows = windowCache_ && windowCache_->WindowsActive();
    const auto sampleFrame = [&](const Timeline::Reply* window) -> OpenCpnSample {
      RouteMapConfiguration configuration = configuration_;
      configuration.time = ToWx(sampleTime);
      configuration.grib = nullptr;
      configuration.grib_is_data_deficient = false;
      Shared_GribRecordSet frame;
      if (configuration.UseGrib) {
        std::optional<std::int64_t> windForecastEnd;
        bool acquired = false;
        if (window) {
          frame = window->frame;
          windForecastEnd = window->windForecastEnd;
          acquired = true;
        } else {
          acquired = acquireFrame(configuration.time, frame, &windForecastEnd);
          if (acquired && useWindows)
            windowCache_->StoreSampleWindow(quantizedSeconds, samplePosition.latitude,
                samplePosition.longitude, {frame, Timeline::Status::Available, windForecastEnd});
        }
        configuration.wind_forecast_end = windForecastEnd
            ? ToWx(wr::TimePoint{wr::Duration{*windForecastEnd}}) : wxDateTime{};
        if (!acquired) {
          // A cancelled method cannot poison its still-running peer's weather.
          if (methodStop_ && methodStop_->load(std::memory_order_relaxed)) return {};
          if (configuration.ClimatologyType <=
              RouteMapConfiguration::CURRENTS_ONLY)
            return publish({});
        } else {
          configuration.grib = frame.GetGribRecordSet();
        }
      }

      RoutePoint point(samplePosition.latitude, samplePosition.longitude);
      OpenCpnSample sample;
      sample.sampleTime = sampleTime;
      climatology_wind_atlas atlas{};
      sample.available = WeatherDataProvider::ReadWindAndCurrents(
          configuration, &point, sample.windFromGround, sample.windSpeedGround,
          sample.windFromWater, sample.windSpeedWater, sample.currentToward,
          sample.currentSpeed, atlas, sample.dataMask);
      if (configuration.grib) {
        sample.waveHeight = WeatherDataProvider::GetSwell(
            configuration, samplePosition.latitude, samplePosition.longitude);
        sample.waveDirection = WeatherDataProvider::GetWaveDirection(
            configuration, samplePosition.latitude, samplePosition.longitude);
        sample.wavePeriod = WeatherDataProvider::GetWavePeriod(
            configuration, samplePosition.latitude, samplePosition.longitude);
        const auto* heightGrid = configuration.grib->m_GribRecordPtrArray[Idx_HTSIGW];
        // Use the finest prepared shoreline for wave borrowing in every engine.
        auto waveShoreline = configuration.shoreline_dataset;
        for (auto it = configuration.engine_shorelines.rbegin();
             it != configuration.engine_shorelines.rend(); ++it) {
          if (*it) {
            waveShoreline = *it;
            break;
          }
        }
        if (!std::isfinite(sample.waveHeight) && heightGrid && waveShoreline) {
          const auto height = weather_routing::native::NearbyWaveHeight(*heightGrid,
              samplePosition, [&](wr::GeoPoint a, wr::GeoPoint b) {
                // Never borrow across a shoreline, irrespective of Detect Land.
                // Without prepared shoreline data the height remains unknown.
                return !waveShoreline->CrossesLand(
                    a.latitude, a.longitude, b.latitude, b.longitude);
              });
          if (height) {
            sample.waveHeight = *height;
            sample.estimatedWaveHeight = true;
            // Height-only estimates do not invent direction or period.
          }
        }
      }
      return publish(sample);
    };
    if (useWindows) {
      auto window = windowCache_->SampleWindow(quantizedSeconds);
      if (window.status == Timeline::Status::Available) {
        try {
          return sampleFrame(&window);
        } catch (const GribRecord::OutsideSampleWindow&) {
          // Re-evaluate from scratch, including any nearby-wave search.
        }
      }
    }
    return sampleFrame(nullptr);
  }

  bool acquireFrame(const wxDateTime& time, Shared_GribRecordSet& frame,
                    std::optional<std::int64_t>* windForecastEnd = nullptr) const {
    const auto began = std::chrono::steady_clock::now();
    const auto result = overlay_.AcquireGribTimelineFrame(
        time, frame, 30000, methodStop_.get(), windForecastEnd);
    sharedCache_->frameWaitUs.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now()-began).count(), std::memory_order_relaxed);
    return result;
  }

  RouteMapOverlay& overlay_;
  RouteMapConfiguration configuration_;
  std::shared_ptr<std::atomic_bool> methodStop_;
  std::shared_ptr<OpenCpnSharedWeatherCache> sharedCache_;
  std::shared_ptr<weather_routing::GribTimelineFrameCache> windowCache_;
  mutable std::uint64_t cacheCalls_{};
  mutable std::uint64_t cacheImmediateHits_{};
  mutable std::uint64_t cacheLocalHits_{};
  mutable std::uint64_t cacheHits_{};
  mutable std::uint64_t cacheMisses_{};
  mutable std::uint64_t cacheWaits_{};
  mutable std::uint64_t cacheInterpolationMicroseconds_{};
  mutable bool lastSampleValid_{};
  mutable OpenCpnWeatherCacheKey lastSampleKey_{};
  mutable OpenCpnSample lastSample_{};
  mutable std::unordered_map<std::int64_t, bool> preciseTimeBuckets_;
  // Power-of-two size is required by the inexpensive mask in load().
  mutable std::vector<LocalCacheSlot> localCache_{32768U};
};

class OpenCpnPerformanceModel final : public wr::VesselPerformanceModel {
public:
  explicit OpenCpnPerformanceModel(RouteMapConfiguration configuration)
      : configuration_(std::move(configuration)) {}

  std::vector<double> preferredTackingAngles(double tws) const override {
    std::vector<double> angles;
    if (!configuration_.IsOriginal() || !configuration_.OptimizeTacking)
      return angles;
    for (auto& polar : configuration_.boat.Polars) {
      const auto vmg = polar.GetVMGTrueWind(tws);
      for (const auto index : {SailingVMG::STARBOARD_UPWIND,
                               SailingVMG::STARBOARD_DOWNWIND}) {
        const double angle = vmg.values[index];
        if (std::isfinite(angle) && angle > 0 && angle < 180 &&
            std::none_of(angles.begin(), angles.end(), [angle](double other) {
              return std::abs(angle - other) < 0.25;
            }))
          angles.push_back(angle);
      }
    }
    return angles;
  }

  std::optional<double> bestSailingSpeedAt(wr::GeoPoint position,
      wr::TimePoint time, double tws, const wr::WaveSample&,
      double minimumAngle, double maximumAngle) const override {
    const bool night = configuration_.NightCumulativeEfficiency != 1.0 &&
        SunCalculator::GetInstance().GetDayLightStatus(position.latitude,
            position.longitude, ToWx(time)) == DayLightStatus::Night;
    if (tws != bestWind_ || night != bestNight_ ||
        minimumAngle != bestMinimumAngle_ || maximumAngle != bestMaximumAngle_) {
      bestSpeed_ = BestSailingSpeedForRouting(configuration_.boat.Polars,
          tws, minimumAngle, maximumAngle, configuration_.UpwindEfficiency,
          configuration_.DownwindEfficiency,
          night ? configuration_.NightCumulativeEfficiency : 1.0);
      bestWind_ = tws;
      bestNight_ = night;
      bestMinimumAngle_ = minimumAngle;
      bestMaximumAngle_ = maximumAngle;
    }
    return bestSpeed_;
  }

  bool valid(std::string* reason) const override {
    const bool result =
        !configuration_.boat.Polars.empty() ||
        (configuration_.UseMotor && configuration_.MotorSpeed > 0.0);
    if (!result && reason) *reason = "no usable OpenCPN polar or motor speed";
    return result;
  }

  std::vector<wr::PerformanceCandidate> candidates(
      double tws, double twa, const wr::WaveSample& waves,
      wr::PropulsionMode previousMode,
      wr::Duration previousModeDuration) const override {
    return candidatesAt({configuration_.StartLat, configuration_.StartLon},
                        ToNative(configuration_.StartTime), tws, twa, waves,
                        previousMode, previousModeDuration);
  }

  wr::PerformanceCandidate evaluate(
      wr::PropulsionMode mode, wr::ProfileRole role,
      const std::string& identity, double tws, double twa,
      const wr::WaveSample& waves) const override {
    return evaluateAt({configuration_.StartLat, configuration_.StartLon},
                      ToNative(configuration_.StartTime), mode, role, identity,
                      tws, twa, waves);
  }

  std::vector<wr::PerformanceCandidate> candidatesAt(
      wr::GeoPoint position, wr::TimePoint time, double tws, double twa,
      const wr::WaveSample&, wr::PropulsionMode, wr::Duration) const override {
    std::vector<wr::PerformanceCandidate> result;
    for (std::size_t index = 0; index < configuration_.boat.Polars.size();
         ++index) {
      auto candidate = evaluatePolar(index, position, time, tws, twa);
      if (candidate.valid) result.push_back(std::move(candidate));
    }
    if (result.empty() && configuration_.UseMotor &&
        configuration_.MotorSpeed > 0.0) {
      wr::PerformanceCandidate motor;
      motor.valid = true;
      motor.mode = wr::PropulsionMode::Motor;
      motor.role = wr::ProfileRole::MotorOnly;
      motor.profileIdentity = "configured-motor";
      motor.speedThroughWaterKnots = configuration_.MotorSpeed;
      result.push_back(std::move(motor));
    }
    return result;
  }

  wr::PerformanceCandidate evaluateAt(wr::GeoPoint position, wr::TimePoint time,
                                      wr::PropulsionMode mode, wr::ProfileRole,
                                      const std::string& identity, double tws,
                                      double twa,
                                      const wr::WaveSample&) const override {
    if (mode == wr::PropulsionMode::Motor) {
      wr::PerformanceCandidate motor;
      motor.valid = configuration_.UseMotor && configuration_.MotorSpeed > 0.0;
      motor.mode = mode;
      motor.role = wr::ProfileRole::MotorOnly;
      motor.profileIdentity = identity.empty() ? "configured-motor" : identity;
      motor.speedThroughWaterKnots = configuration_.MotorSpeed;
      return motor;
    }
    std::size_t index = 0;
    if (identity.rfind("polar:", 0) == 0) {
      const auto end = identity.find(':', 6);
      try {
        index = static_cast<std::size_t>(std::stoul(identity.substr(
            6, end == std::string::npos ? std::string::npos : end - 6)));
      } catch (...) {
        return {};
      }
    } else {
      for (; index < configuration_.boat.Polars.size(); ++index)
        if (configuration_.boat.Polars[index].FileName.ToStdString() ==
            identity)
          break;
    }
    return evaluatePolar(index, position, time, tws, twa);
  }

private:
  wr::PerformanceCandidate evaluatePolar(std::size_t index,
                                         wr::GeoPoint position,
                                         wr::TimePoint time, double tws,
                                         double twa) const {
    wr::PerformanceCandidate result;
    if (index >= configuration_.boat.Polars.size()) return result;
    PolarSpeedStatus status = POLAR_SPEED_SUCCESS;
    bool estimated = false;
    double speed = PolarSpeedForRouting(configuration_.boat.Polars, index,
        twa, tws, &status,
        configuration_.OptimizeTacking && !configuration_.IsOriginal(),
        &estimated);
    if (!std::isfinite(speed) || speed <= 0.0) return result;
    if (configuration_.UseMotor && speed < configuration_.MotorSpeedThreshold) {
      result.mode = wr::PropulsionMode::Motor;
      result.role = wr::ProfileRole::MotorOnly;
      speed = configuration_.MotorSpeed;
    } else {
      result.mode = wr::PropulsionMode::Sail;
      result.role = wr::ProfileRole::SailOnly;
      speed *= twa <= 90.0 ? configuration_.UpwindEfficiency
                           : configuration_.DownwindEfficiency;
      if (configuration_.NightCumulativeEfficiency != 1.0 &&
          SunCalculator::GetInstance().GetDayLightStatus(
              position.latitude, position.longitude, ToWx(time)) ==
          DayLightStatus::Night)
        speed *= configuration_.NightCumulativeEfficiency;
      speed = std::min(speed, configuration_.boat.Polars[index].MaximumSpeed());
      result.estimatedPolarWind = estimated;
    }
    result.valid = std::isfinite(speed) && speed > 0.0;
    result.sailPlan = static_cast<int>(index);
    result.profileIdentity =
        "polar:" + std::to_string(index) + ":" +
        configuration_.boat.Polars[index].FileName.ToStdString();
    result.speedThroughWaterKnots = speed;
    return result;
  }

  mutable RouteMapConfiguration configuration_;
  mutable double bestWind_{NAN}, bestMinimumAngle_{NAN}, bestMaximumAngle_{NAN};
  mutable bool bestNight_{};
  mutable std::optional<double> bestSpeed_;
};

// Scheduling hints only. The physical/final provider remains OpenCpnLandProvider.
bool AtlasUsesGeographyHints() {
  wxString value;
  return !wxGetEnv("WR_ATLAS_FULL_CHART_GUIDANCE", &value) || value == "0";
}
class AtlasShorelineHints final : public wr::LandAndBoundaryProvider {
public:
  explicit AtlasShorelineHints(std::shared_ptr<weather_routing::ShorelineDataset> data)
      : data_(std::move(data)) {}
  bool pointForbidden(wr::GeoPoint p) const override {
    return data_->CrossesLand(p.latitude,p.longitude,p.latitude,p.longitude);
  }
  bool segmentForbidden(wr::GeoPoint a,wr::GeoPoint b,double margin) const override {
    return data_->WithinLandMargin(a.latitude,a.longitude,b.latitude,b.longitude,margin);
  }
  double distanceToForbiddenNm(wr::GeoPoint p) const override {
    if(pointForbidden(p))return 0;
    double lower=0;
    for(double radius:{.1,.25,.5,1.,2.,5.,10.,20.}) {
      if(segmentForbidden(p,p,radius))break;
      lower=radius;
    }
    return lower;
  }
  std::string identity() const override {return "Atlas shoreline scheduling hints";}
private:
  std::shared_ptr<weather_routing::ShorelineDataset> data_;
};

class OpenCpnLandProvider final : public wr::LandAndBoundaryProvider {
public:
  OpenCpnLandProvider(RouteMapOverlay& overlay,
                      RouteMapConfiguration configuration,
                      std::shared_ptr<std::atomic_bool> methodStop = {})
      : overlay_(overlay), configuration_(std::move(configuration)),
        methodStop_(std::move(methodStop)) {
    // The separate performance provider retains the full boat and polars.
    // Land/depth queries only need settings and shared safety evidence.
    configuration_.boat.Polars.clear();
    configuration_.DegreeSteps.clear();
  }

  std::shared_ptr<const OpenCpnLandProvider> WithFullDivertedCourse() const {
    auto recovery = configuration_;
    recovery.MaxDivertedCourse = 180;
    return std::make_shared<OpenCpnLandProvider>(overlay_, std::move(recovery), methodStop_);
  }

  std::shared_ptr<const OpenCpnLandProvider> WithLocalDepartureAllowance(
      std::vector<wr::GeoPoint> exit) const {
    auto recovery = std::make_shared<OpenCpnLandProvider>(overlay_, configuration_, methodStop_);
    recovery->departureExit_ = std::move(exit);
    return recovery;
  }

  bool pointForbidden(wr::GeoPoint point) const override {
    if (configuration_.IsOriginal() && configuration_.DetectLand &&
        !configuration_.UseChartSafetyForPropagation && configuration_.shoreline_dataset)
      return configuration_.shoreline_dataset->CrossesLand(
          point.latitude, point.longitude, point.latitude, point.longitude);
    if (weather_routing::EngineFamily(configuration_.EngineSettings.engine) == weather_routing::RoutingEngine::Atlas &&
        configuration_.DetectLand && !configuration_.chart_safety_runtime_enforced &&
        configuration_.shoreline_dataset)
      return configuration_.shoreline_dataset->CrossesLand(
          point.latitude, point.longitude, point.latitude, point.longitude);
    // Known start/destination points are allowed to egress from a configured
    // margin. Every actual segment is still chart-checked below and again by
    // independent dense final validation on the UI thread.
    return false;
  }

  bool segmentForbidden(wr::GeoPoint start, wr::GeoPoint end,
                        double margin) const override {
    const auto time = weather_routing::native::ResolveConstraintTime(
        configuration_.time, configuration_.StartTime);
    if (!time) return true;
    return segmentForbiddenAt(start, end, ToNative(*time), margin);
  }

  bool segmentForbiddenAt(wr::GeoPoint start, wr::GeoPoint end,
                          wr::TimePoint time, double margin) const override {
    // A scout keeps this flag false and uses GSHHS solely to discover a broad
    // spatial prefetch footprint. Every production forward, reverse and graph
    // edge has the flag true and is rejected immediately by the shared
    // authoritative raster when it enters land, margin or unsafe depth.
    return segmentForbiddenAtImpl(start, end, time, margin,
                                  configuration_.UseChartSafetyForPropagation);
  }

  bool validationSegmentFromKnownSafeForbiddenAt(wr::GeoPoint start,
                                                 wr::GeoPoint end,
                                                 wr::TimePoint time,
                                                 double margin) const override {
    // Scouts only describe/prewarm a corridor and are never deliverable.
    // Production routes receive a second dense authoritative replay even
    // though their propagation was already chart-aware.
    return segmentForbiddenAtImpl(start, end, time, margin,
                                  !configuration_.chart_safety_scout_preview);
  }

  void prepareValidationRoute(std::span<const wr::RouteLeg> legs,
                              double margin) const override {
    if (configuration_.chart_safety_scout_preview || legs.empty()) return;

    constexpr unsigned kMaximumPreparationRounds = 64;
    unsigned rounds = 0;
    unsigned missing = 0;
    const auto deadline = RouteMap::DataClock::now() + std::chrono::seconds(30);
    for (; rounds < kMaximumPreparationRounds; ++rounds) {
      const auto revision = overlay_.ChartServiceRevision();
      RouteMapConfiguration configuration = configuration_;
      configuration.UseChartSafetyForPropagation = true;
      configuration.SafetyMarginLand = std::max(0.0, margin);
      configuration.chart_safety_missing_tile_rejections = 0;
      for (const auto& leg : legs) {
        configuration.time = ToWx(leg.startTime);
        const double bearing = wr::initialBearingDegrees(leg.start, leg.end);
        // Regional geometry serves the search. Prepare the detailed masks
        // needed by independent final validation before replaying the route.
        (void)ConstraintChecker::CheckLandConstraint(
            configuration, leg.start.latitude, leg.start.longitude,
            leg.end.latitude, leg.end.longitude, bearing,
            true /* allow endpoint margin relaxation */,
            true /* require fine chart */);
      }
      missing = configuration.chart_safety_missing_tile_rejections;
      if (missing == 0) break;
      if (!overlay_.AwaitChartSafetyData(revision, deadline, methodStop_.get())) break;
    }
    wxLogMessage(
        "WR_VALIDATION_TILE_BATCH route=\"%s -> %s\" legs=%lu rounds=%u "
        "remaining_missing=%u authoritative_chart=1",
        configuration_.Start, configuration_.End,
        static_cast<unsigned long>(legs.size()), rounds + 1, missing);
  }

  bool validationFailureRequiresSearchEscalation() const override {
    return !configuration_.UseChartSafetyForPropagation;
  }

private:
  bool allowsDepartureExcursion(const RouteMapConfiguration& configuration,
                                 wr::GeoPoint start, wr::GeoPoint end) const {
    if (departureExit_.empty()) return false;
    // A motion may enter the exception from the berth and stay in it only
    // while outside the configured sector. A branch that rejoins the sector
    // cannot re-enter the exception.
    if (wr::distanceNm(departureExit_.front(), start) > 1e-5 &&
        ConstraintChecker::CheckMaxDivertedCourse(configuration, start.latitude,
                                                  start.longitude))
      return false;
    return wayfinder::NearDepartureExit(start, departureExit_) &&
           wayfinder::NearDepartureExit(end, departureExit_);
  }

  bool segmentForbiddenAtImpl(wr::GeoPoint start, wr::GeoPoint end,
                              wr::TimePoint time, double margin,
                              bool authoritativeChart) const {
    RouteMapConfiguration configuration = configuration_;
    configuration.time = ToWx(time);
    configuration.UseChartSafetyForPropagation = authoritativeChart;
    configuration.SafetyMarginLand = std::max(0.0, margin);
    if (!ConstraintChecker::CheckMaxCourseAngleConstraint(
            configuration, end.latitude, end.longitude) ||
        (!ConstraintChecker::CheckMaxDivertedCourse(configuration, end.latitude,
                                                    end.longitude) &&
         !allowsDepartureExcursion(configuration, start, end)))
      return true;
    const double bearing = wr::initialBearingDegrees(start, end);
    auto deadline = RouteMap::DataClock::time_point{};
    for (;;) {
      const auto revision = overlay_.ChartServiceRevision();
      configuration.chart_safety_missing_tile_rejections = 0;
      const bool safe = ConstraintChecker::CheckLandConstraint(
          configuration, start.latitude, start.longitude, end.latitude,
          end.longitude, bearing, !configuration.IsOriginal());
      if (!configuration.shoreline_error.empty())
        throw weather_routing::ShorelineQueryError(
            configuration.shoreline_error.ToStdString());
      if (!configuration.chart_safety_missing_tile_rejections) {
        if (!safe) return true;
        break;
      }
      if (deadline == RouteMap::DataClock::time_point{})
        deadline = RouteMap::DataClock::now() + std::chrono::seconds(30);
      if (RouteMap::DataClock::now() >= deadline ||
          !overlay_.AwaitChartSafetyData(revision, deadline, methodStop_.get()))
        return true;
    }
    if (configuration.DetectBoundary &&
        RouteMap::ODFindClosestBoundaryLineCrossing) {
      RoutePoint point(start.latitude, start.longitude);
      if (point.EntersBoundary(end.latitude, end.longitude)) return true;
    }
    return !ConstraintChecker::CheckCycloneTrackConstraint(
        configuration, start.latitude, start.longitude, end.latitude,
        end.longitude);
  }

public:
  bool segmentFromKnownSafeForbidden(wr::GeoPoint start, wr::GeoPoint end,
                                     double margin) const override {
    return segmentForbidden(start, end, margin);
  }

  bool segmentFromKnownSafeForbiddenAt(wr::GeoPoint start, wr::GeoPoint end,
                                       wr::TimePoint time,
                                       double margin) const override {
    return segmentForbiddenAt(start, end, time, margin);
  }

  bool visualizationSegmentForbidden(wr::GeoPoint start, wr::GeoPoint end,
                                     double) const override {
    RouteMapConfiguration configuration = configuration_;
    configuration.UseChartSafetyForPropagation = false;
    const double bearing = wr::initialBearingDegrees(start, end);
    if (!ConstraintChecker::CheckLandConstraint(configuration, start.latitude,
                                                start.longitude, end.latitude,
                                                end.longitude, bearing))
      return true;
    if (configuration.DetectBoundary &&
        RouteMap::ODFindClosestBoundaryLineCrossing) {
      RoutePoint point(start.latitude, start.longitude);
      if (point.EntersBoundary(end.latitude, end.longitude)) return true;
    }
    return false;
  }

  double distanceToForbiddenNm(wr::GeoPoint point) const override {
    if (weather_routing::EngineFamily(configuration_.EngineSettings.engine) == weather_routing::RoutingEngine::Atlas &&
        configuration_.DetectLand && !configuration_.chart_safety_runtime_enforced &&
        configuration_.shoreline_dataset) {
      // Spatial planning needs geographical clearance, rather than the host's
      // binary stand-off probe. Use the same conservative ladder as the
      // standalone shoreline provider. Preserve the exact in/out test at the
      // requested margin, so this hint cannot grant extra coastal egress.
      auto& data = *configuration_.shoreline_dataset;
      const double margin = std::max(0.0, configuration_.SafetyMarginLand);
      if (data.CrossesLand(point.latitude, point.longitude,
                           point.latitude, point.longitude)) return 0;
      double lower = 0;
      for (double radius : {.1, .25, .5, 1., 2., 5., 10., 20.}) {
        if (data.WithinLandMargin(point.latitude, point.longitude,
                                 point.latitude, point.longitude, radius)) break;
        lower = radius;
      }
      if (lower < margin && !data.WithinLandMargin(point.latitude, point.longitude,
                            point.latitude, point.longitude, margin)) return margin;
      return lower;
    }
    // The validator only needs to distinguish a point which is already clear
    // of the configured stand-off from one inside that buffer. A zero-length
    // OpenCPN chord has no raster samples and therefore cannot prove this.
    // Tiny radial spokes do exercise the authoritative route mask while
    // remaining much smaller than both the safety margin and a retained route
    // state. While inside the buffer, dense replay uses zero-margin chart
    // checks and may switch back to the full margin only after these probes
    // clear.
    // Probe the actual departure too, with endpoint relaxation disabled.
    // An already offshore start must not acquire a coastal-access waiver.
    auto pointClearAtConfiguredMargin = [&]() {
      RouteMapConfiguration configuration = configuration_;
      configuration.time = configuration.StartTime;
      // The shoreline scout runs before the chart request service is active.
      configuration.UseChartSafetyForPropagation =
          !configuration.chart_safety_scout_preview;
      configuration.SafetyMarginLand =
          std::max(0.0, configuration_.SafetyMarginLand);
      configuration.chart_safety_missing_tile_rejections = 0;
      bool clear = true;
      constexpr double kProbeLengthNm = 0.02;
      for (double bearing = 0.0; bearing < 360.0; bearing += 45.0) {
        const wr::GeoPoint end =
            wr::destinationPoint(point, bearing, kProbeLengthNm);
        if (!ConstraintChecker::CheckLandConstraint(
                configuration, point.latitude, point.longitude, end.latitude,
                end.longitude, bearing,
                false /* endpoint relaxation would make every probe inside the
                         scout-derived reach appear clear */)) {
          clear = false;
          break;
        }
      }
      return std::pair{clear,
                       configuration.chart_safety_missing_tile_rejections};
    };

    auto deadline = RouteMap::DataClock::time_point{};
    for (;;) {
      const auto revision = overlay_.ChartServiceRevision();
      const auto [clear, missing] = pointClearAtConfiguredMargin();
      if (!missing) return clear ? std::numeric_limits<double>::infinity() : 0.0;
      if (deadline == RouteMap::DataClock::time_point{})
        deadline = RouteMap::DataClock::now() + std::chrono::seconds(30);
      if (RouteMap::DataClock::now() >= deadline ||
          !overlay_.AwaitChartSafetyData(revision, deadline, methodStop_.get()))
        return 0.0;
    }
  }
  bool supportsLandRejectionGuidance() const override {
    // This adapter's segment hook also enforces these non-coastline limits.
    // With any of them active, a generic rejection cannot safely be treated
    // as evidence of a shoreline edge.
    return configuration_.MaxDivertedCourse >= 180.0 &&
           configuration_.MaxCourseAngle >= 180.0 &&
           !configuration_.DetectBoundary &&
           !configuration_.offshoreHazards &&
           !configuration_.AvoidCycloneTracks;
  }
  std::string identity() const override {
    return "OpenCPN chart semantics, GSHHS fallback and exclusion boundaries";
  }

private:
  RouteMapOverlay& overlay_;
  RouteMapConfiguration configuration_;
  std::shared_ptr<std::atomic_bool> methodStop_;
  std::vector<wr::GeoPoint> departureExit_;
};

// Advisory samples only. Search/validation continue to use the ordinary
// provider. Pin the decoded source and never request/copy a forecast frame.
class AdaptiveWeatherProbe final : public wr::WeatherProvider {
public:
  AdaptiveWeatherProbe(RouteMapOverlay& overlay, RouteMapConfiguration configuration)
      : overlay_(overlay), configuration_(std::move(configuration)),
        deadline_(std::chrono::steady_clock::now() + std::chrono::milliseconds{500}) {}
  wr::ParameterCoverage windCoverage() const override { return {}; }
  wr::ParameterCoverage currentCoverage() const override { return {}; }
  wr::ParameterCoverage waveCoverage() const override { return {}; }
  wr::WindSample wind(wr::GeoPoint p, wr::TimePoint t) const override { return sample(p,t).wind; }
  wr::CurrentSample current(wr::GeoPoint p, wr::TimePoint t) const override { return sample(p,t).current; }
  wr::WaveSample waves(wr::GeoPoint p, wr::TimePoint t) const override { return sample(p,t).waves; }
  std::string identity() const override { return "resident data / permitted prepared Climatology estimates"; }
private:
  struct Samples { wr::WindSample wind; wr::CurrentSample current; wr::WaveSample waves; };
  Samples read(RouteMapConfiguration c, wr::GeoPoint p) const {
    Samples out;
    // Prepared callbacks may share scratch storage. Advisory work never waits
    // for them; a busy service remains unknown while resident GRIB stays usable.
    std::unique_lock<std::recursive_mutex> guard(
        ClimatologyThreadGuard::InvocationMutex(), std::defer_lock);
    if (c.ClimatologyType != RouteMapConfiguration::DISABLED && !guard.try_lock())
      c.ClimatologyType = RouteMapConfiguration::DISABLED;
    RoutePoint point(p.latitude, p.longitude);
    double groundDir{}, groundSpeed{}, waterDir{}, waterSpeed{}, currentDir{}, currentSpeed{};
    int mask = 0; climatology_wind_atlas atlas{};
    if (WeatherDataProvider::ReadWindAndCurrents(c, &point, groundDir, groundSpeed,
          waterDir, waterSpeed, currentDir, currentSpeed, atlas, mask)) {
      out.wind.available = true;
      out.wind.velocity = wr::speedDirectionToVector(waterSpeed, waterDir + 180.);
    }
    if (c.Currents && (mask & (Position::GRIB_CURRENT | Position::CLIMATOLOGY_CURRENT))) {
      out.current.available = true;
      out.current.velocity = wr::speedDirectionToVector(currentSpeed, currentDir);
    }
    return out;
  }
  Samples prepared(RouteMapConfiguration c, wr::GeoPoint p) const {
    if (c.ClimatologyType == RouteMapConfiguration::DISABLED) return {};
    // This is only an advisory estimate using an already permitted fallback.
    // It neither marks a forecast missing/ready nor inserts a provider reply.
    c.UseGrib = false; c.grib = nullptr; c.output_grib_point_queries = false;
    return read(c, p);
  }
  Samples sample(wr::GeoPoint p, wr::TimePoint t) const {
    if (valid_ && p.latitude == position_.latitude && p.longitude == position_.longitude && t == time_)
      return samples_;
    Samples out;
    if (std::chrono::steady_clock::now() >= deadline_ ||
        overlay_.CancellationFlag()->load(std::memory_order_relaxed)) return out;
    auto c = configuration_;
    c.time = ToWx(t); c.grib = nullptr; c.output_grib_point_queries = false;
    c.grib_is_data_deficient = false;
    {
      Shared_GribRecordSet frame;
      // An absent/busy frame stays unknown to the authoritative provider. An
      // explicitly permitted prepared fallback can still estimate search cost.
      if (c.UseGrib && !overlay_.TryResidentGribTimelineFrame(c.time, frame))
        out = prepared(c, p);
      else {
        c.grib = frame.GetGribRecordSet();
        out = read(c, p);
      }
    }
    position_ = p; time_ = t; samples_ = out; valid_ = true;
    return out;
  }
  RouteMapOverlay& overlay_;
  RouteMapConfiguration configuration_;
  std::chrono::steady_clock::time_point deadline_;
  mutable bool valid_{};
  mutable wr::GeoPoint position_;
  mutable wr::TimePoint time_;
  mutable Samples samples_;
};

bool AcceptAdaptiveGeometry(const RouteMapConfiguration& configuration,
                           const wr::RoutingRequest& request, wr::RoutingResult& route) {
  if (!weather_routing::native::AcceptedRoute(route)) return false;
  if (!configuration.DetectLand || configuration.chart_safety_scout_preview) return true;
  for (const auto& leg : route.legs) {
    auto segment = configuration; segment.time = ToWx(leg.startTime);
    wxString reason;
    if (!ConstraintChecker::CheckFinalRouteLandConstraint(segment,
          leg.start.latitude, leg.start.longitude, leg.end.latitude, leg.end.longitude,
          wr::initialBearingDegrees(leg.start, leg.end), &reason,
          leg.coastalDepartureEgress, wr::distanceNm(leg.end, request.destination) <= 1e-6)) {
      route.status = wr::RoutingStatus::ValidationFailure;
      route.validation.passed = false;
      route.message = reason.empty() ? "Final route geometry rejected by host validation" : reason.ToStdString();
      return false;
    }
  }
  return true;
}

struct StandardBacktracking {
  unsigned reversals{};
  wr::TimePoint firstReversal{};
};

StandardBacktracking StandardRouteBacktracking(const wr::RoutingResult& route) {
  StandardBacktracking observed;
  const wr::RouteLeg* previous = nullptr;
  for (const auto& leg : route.legs) {
    if (leg.stationaryWait || wr::distanceNm(leg.start, leg.end) <= .25) {
      previous = nullptr;
      continue;
    }
    if (previous) {
      const auto outgoing = wr::initialBearingDegrees(leg.start, leg.end);
      const auto incoming = wr::initialBearingDegrees(previous->start, previous->end);
      if (std::abs(wr::angularDifferenceDegrees(incoming, outgoing)) > 150.) {
        if (observed.reversals == 0) observed.firstReversal = leg.startTime;
        ++observed.reversals;
      }
    }
    previous = &leg;
  }
  return observed;
}

wr::RoutingResult RefineStandardCoastal(
    RouteMapOverlay& overlay, const RouteMapConfiguration& settings,
    const wr::RoutingRequest& request, const wr::RoutingEnvironment& environment,
    wr::RoutingResult incumbent) {
  if (!settings.AutomaticAdaptiveSettings || settings.chart_safety_scout_preview ||
      settings.TimeMode != RouteMapConfiguration::ROUTE_BY_DEPARTURE_TIME ||
      !settings.DetectLand || !settings.shoreline_dataset ||
      request.cancellation.cancelled() ||
      !weather_routing::native::AcceptedRoute(incumbent) ||
      wr::distanceNm(request.start, request.destination) > 300. ||
      (request.objective.kind != wr::ObjectiveKind::Fastest &&
       request.objective.kind != wr::ObjectiveKind::FastestUnderSafetyLimits))
    return incumbent;

  const auto backtracking = StandardRouteBacktracking(incumbent);
  if (backtracking.reversals == 0) return incumbent;
  // Leave room to choose a different approach before the first U-turn. This
  // refinement needs a real sailing prefix and never restarts at departure.
  const auto cutoff = backtracking.firstReversal - std::chrono::hours{6};
  const auto tail = std::find_if(incumbent.legs.begin(), incumbent.legs.end(),
      [&](const auto& leg) { return leg.endTime > cutoff; });
  if (tail == incumbent.legs.begin()) return incumbent;

  const auto started = std::chrono::steady_clock::now();
  overlay.FinishModernPreviewPhase(request.previewPhase);
  try {
    auto trial = request;
    trial.limits.maximumRouteDuration = std::min(trial.limits.maximumRouteDuration,
                                                 incumbent.metrics.elapsed);
    trial.passageDurationLimit.reset();
    trial.partials.reset();
    trial.preview = {};
    trial.cancellation = request.cancellation.bounded(started + std::chrono::seconds{65}, {});
    trial.progress = [&overlay, generation = overlay.ModernProgressGeneration()](const auto& progress) {
      overlay.SetModernNativeProgress(progress, generation, _("Standard coastal refinement"));
    };
    trial.progress({wr::RoutingProgressStage::Preflight});

    wr::QuickRoutingOptions options;
    options.memoryBudgetMiB = settings.EngineSettings.quick.memoryBudgetMiB;
    options.offshoreStep = std::chrono::minutes{30};
    options.headingStepDegrees = 10.;
    options.maximumGeneratedStates = std::min<std::uint64_t>(
        450000, trial.limits.maximumGeneratedStates);
    options.refinementPrefix = {incumbent.legs.data(),
                                static_cast<std::size_t>(tail - incumbent.legs.begin())};

    const meridian_routing::ShorelineHints shore(settings.shoreline_dataset);
    const corridor_routing::ConnectedWaterGuide water(trial, shore);
    if (water.available())
      options.connectedWaterRemaining = [&](wr::GeoPoint point, double direct) {
        return std::lerp(direct, water.estimate(point, direct, direct), .65);
      };

    auto candidate = wr::QuickRoutingEngine{}.route(trial, environment, options).route;
    const auto remainingReversals = StandardRouteBacktracking(candidate).reversals;
    const bool earlierWithCoverage = corridor_routing::PreferGuidedDeparture(candidate, incumbent);
    const bool equivalentTerminalGap = !earlierWithCoverage &&
        !trial.cancellation.cancelled() && backtracking.reversals >= 3 &&
        remainingReversals == 0 && environment.grib &&
        weather_routing::native::PreferStandardWithEquivalentTerminalWaveGap(
            request, *environment.grib, candidate, incumbent);
    const bool improved = !trial.cancellation.cancelled() &&
        (earlierWithCoverage || equivalentTerminalGap) &&
        remainingReversals < backtracking.reversals &&
        AcceptAdaptiveGeometry(settings, request, candidate) && !trial.cancellation.cancelled();
    wxLogMessage("WR_STANDARD_COASTAL guided=%d improved=%d earlier_with_coverage=%d equivalent_terminal_wave_gap=%d status=%s baseline_s=%lld refined_s=%lld reversals=%u/%u generated=%llu prefix_legs=%llu elapsed_ms=%lld",
                 water.available(), improved, earlierWithCoverage, equivalentTerminalGap,
                 wxString::FromUTF8(wr::toString(candidate.status).c_str()),
                 static_cast<long long>(incumbent.metrics.elapsed.count()),
                 static_cast<long long>(candidate.metrics.elapsed.count()),
                 backtracking.reversals, remainingReversals,
                 static_cast<unsigned long long>(candidate.diagnostics.generatedStates),
                 static_cast<unsigned long long>(options.refinementPrefix.size()),
                 static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - started).count()));
    if (improved) {
      candidate.searchVariant = "connected-water-standard-refinement";
      candidate.diagnostics.stageStopReasons.emplace_back(
          "Standard replayed the route before a reversal and found an earlier arrival.");
      if (equivalentTerminalGap)
        candidate.diagnostics.stageStopReasons.emplace_back(
            "Both arrivals had the same short gap in wave coverage on the final approach.");
      weather_routing::UseValidatedSourceReporting(candidate);
      return candidate;
    }
    incumbent.diagnostics.stageStopReasons.emplace_back(
        "Standard kept the validated route after trying a shorter coastal approach.");
  } catch (const std::exception& error) {
    wxLogMessage("WR_STANDARD_COASTAL kept incumbent after refinement error: %s",
                 wxString::FromUTF8(error.what()));
  }
  return incumbent;
}

void EnableStepWorkers(RouteMapOverlay& overlay,
    const RouteMapConfiguration& configuration,
    const std::shared_ptr<std::atomic_bool>& stop,
    wr::RoutingEnvironment& environment,
    std::shared_ptr<OpenCpnSharedWeatherCache> shared) {
  if (!overlay.AdditionalCalculationHelpersEnabled() ||
      configuration.DetectBoundary || configuration.chart_safety_scout_preview)
    return;
  wxString serial;
  if (wxGetEnv("WR_STEP_WORKERS", &serial) && serial == "0") return;
  auto executor = std::make_shared<weather_routing::native::RoutingStepExecutor>(
      [&overlay, configuration, stop, shared] {
        wr::RoutingEnvironment lane;
        lane.grib = std::make_shared<OpenCpnWeatherProvider>(overlay, configuration, stop, shared);
        lane.landAndBoundaries = std::make_shared<OpenCpnLandProvider>(overlay, configuration, stop);
        lane.performance = std::make_shared<OpenCpnPerformanceModel>(configuration);
        return lane;
      }, [&overlay] { return overlay.TryAdmitMethodWorker(); });
  static std::atomic<std::uint64_t> nextIdentity{0};
  const auto identity = ++nextIdentity;
  environment.canParallelize = [executor] { return executor->CanParallelize(); };
  environment.parallelFor = [executor, identity,
      use = configuration.chart_safety_runtime_available && configuration.DetectLand,
      enforce = configuration.chart_safety_runtime_enforced](std::size_t count,
          const std::function<void(std::size_t, const wr::RoutingEnvironment&)>& task) {
    executor->Run(count, [&](std::size_t index, const wr::RoutingEnvironment& lane) {
      static thread_local std::uint64_t initialized = 0;
      if (initialized != identity) {
        ConstraintChecker::ResetSegmentSafetyDiagnostics(use, enforce);
        ConstraintChecker::SetSegmentSafetyDiagnosticContext("parallel search evaluation");
        initialized = identity;
      }
      task(index, lane);
    });
  };
}

wr::RoutingRequest BuildRequest(RouteMapOverlay& overlay,
                                const RouteMapConfiguration& configuration) {
  wr::RoutingRequest request;
  request.start = weather_routing::native::NativeEnginePoint(
      configuration.StartLat, configuration.StartLon);
  request.destination = weather_routing::native::NativeEnginePoint(
      configuration.EndLat, configuration.EndLon);
  request.departure = ToNative(configuration.StartTime);
  request.vessel.upwindEfficiency = 1.0;
  request.vessel.downwindEfficiency = 1.0;
  request.vessel.tackPenalty = wr::Duration{
      static_cast<std::int64_t>(std::llround(configuration.TackingTime))};
  request.vessel.gybePenalty = wr::Duration{
      static_cast<std::int64_t>(std::llround(configuration.JibingTime))};
  request.vessel.sailPlanChangePenalty = wr::Duration{static_cast<std::int64_t>(
      std::llround(configuration.SailPlanChangeTime))};
  request.vessel.propulsion.allowSailing = true;
  request.vessel.propulsion.allowMotor = configuration.UseMotor;
  request.vessel.propulsion.motorBelowSailingSpeedKnots =
      configuration.MotorSpeedThreshold;
  request.vessel.propulsion.configuredMotorSpeedKnots =
      configuration.MotorSpeed;

  request.environment.useWind = true;
  request.environment.useCurrent = configuration.Currents;
  request.environment.useWaves = configuration.UseGrib || configuration.RequireWaveCoverage ||
      configuration.MaxSwellMeters > 0.0;
  request.environment.climatology =
      wr::ClimatologyFallbackPolicy::AllowWithWarning;
  request.environment.climatologyAcknowledged = true;
  request.environment.missingCurrent =
      wr::MissingCurrentPolicy::AllowAssumedZero;
  request.environment.zeroCurrentAcknowledged = true;
  request.options.allowWaiting = configuration.Anchoring;
  request.environment.missingWaves = configuration.RequireWaveCoverage
      ? wr::MissingWavePolicy::RequireExplicitAcknowledgement
      : wr::MissingWavePolicy::AllowWithWarning;
  request.environment.missingWavesAcknowledged = !configuration.RequireWaveCoverage;
  if (configuration.IsOriginal()) {
    // Preserve the current-data policy. Wave coverage and anchoring follow
    // the same explicit configuration for every engine, including incumbents.
    request.environment.missingCurrent = wr::MissingCurrentPolicy::Disallow;
    request.environment.zeroCurrentAcknowledged = false;

  }

  if (configuration.MaxTrueWindKnots > 0.0)
    request.constraints.maximumTrueWindKnots = configuration.MaxTrueWindKnots;
  if (configuration.MaxApparentWindKnots > 0.0)
    request.constraints.maximumApparentWindKnots =
        configuration.MaxApparentWindKnots;
  if (configuration.MaxSwellMeters > 0.0)
    request.constraints.maximumWaveHeightMetres = configuration.MaxSwellMeters;
  if (configuration.WindVSCurrent > 0.0)
    request.constraints.maximumOpposingWindCurrent =
        configuration.WindVSCurrent;
  request.constraints.minimumTrueWindAngleDegrees = configuration.FromDegree;
  request.constraints.maximumTrueWindAngleDegrees = configuration.ToDegree;
  request.constraints.landSafetyMarginNm = configuration.SafetyMarginLand;
  request.constraints.maximumLatitudeDegrees = configuration.MaxLatitude;

  const double routeDistance =
      wr::distanceNm(request.start, request.destination);
  wxString previewValue;
  const bool preview =
      configuration.chart_safety_scout_preview ||
      (wxGetEnv("WR_ROUTING_PREVIEW", &previewValue) && previewValue != "0");
  const weather_routing::RoutingQualityPolicy quality =
      weather_routing::SelectRoutingQualityPolicy(
          preview, configuration.ByDegrees,
          static_cast<std::int64_t>(std::llround(configuration.DeltaTime)));
  const std::int64_t baseStep = quality.time_step_seconds;
  request.options.timeStep = wr::Duration{quality.time_step_seconds};
  request.options.minimumTimeStep = wr::Duration{10 * 60};
  request.options.headingStepDegrees = quality.heading_step_degrees;
  request.options.refinedHeadingStepDegrees =
      quality.refined_heading_step_degrees;
  request.options.maximumSearchAngleDegrees = configuration.IsQuick()
      ? configuration.EngineSettings.quick.maximumSearchAngle : configuration.MaxSearchAngle;
  request.options.destinationToleranceNm = 0.35;
  const double nominalDistance =
      std::max(0.5, configuration.MotorSpeed > 0.0
                        ? configuration.MotorSpeed * baseStep / 10800.0
                        : baseStep / 1800.0);
  request.options.spatialCellNm = std::clamp(nominalDistance, 1.0, 5.0);
  request.options.labelsPerCell = quality.labels_per_cell;
  request.options.adaptiveTimeStep = true;
  request.options.adaptiveHeadings = true;
  request.options.adaptiveFrontierDensity = true;
  request.options.useReverseRecovery =
      configuration.UseReverseReachabilityRecovery ||
      configuration.TimeMode ==
          RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME;
  request.options.useFrontierRecovery = true;
  request.options.useGraphFallback = true;
  request.options.useWideForwardRecovery = configuration.DetectLand &&
      !configuration.chart_safety_scout_preview;
  request.options.retryStages = quality.retry_stages;
  request.options.reverseLayers = static_cast<unsigned>(
      std::max(8, configuration.ReverseReachabilitySearchBackIsochrones));
  request.options.reverseHorizon = wr::Duration{static_cast<std::int64_t>(
      std::max(24.0, configuration.ReverseReachabilityHorizonHours) * 3600.0)};
  request.options.graphCorridorWidthNm =
      weather_routing::SelectInitialGraphCorridorWidthNm(routeDistance);
  // The inexpensive first graph phase remains tightly focused. If it cannot
  // solve the passage, widen to the complete user-configured
  // MaxDivertedCourse envelope. ConstraintChecker is authoritative for that
  // envelope on every admitted segment, so infinity here removes only the
  // graph's formerly independent cross-track restriction. MaxDivertedCourse,
  // chart safety, weather constraints and resource limits still apply.
  request.options.maximumGraphCorridorWidthNm =
      std::numeric_limits<double>::infinity();
  request.options.graphHeadingStepDegrees =
      request.options.refinedHeadingStepDegrees;
  // With currents enabled there is no declared upper bound on favourable COG,
  // so zero deliberately selects Dijkstra instead of an inadmissible A* bound.
  request.options.heuristicMaximumSpeedKnots = 0.0;
  request.options.preserveRouteFamilies = quality.preserve_route_families;
  request.options.routingEffortPercent = static_cast<unsigned>(
      weather_routing::NormalizeRoutingEffortPercent(
          configuration.RoutingEffortPercent));

  const weather_routing::RoutingResourcePolicy resources =
      weather_routing::SelectRoutingResourcePolicy(
          routeDistance, configuration.IsFastEngine() ? 100 : configuration.RoutingEffortPercent,
          configuration.chart_safety_scout_preview);
  request.limits.maximumGeneratedStates = resources.maximum_generated_states;
  request.limits.maximumCoastalEndpointGeneratedStates =
      resources.maximum_coastal_endpoint_generated_states;
  request.limits.maximumForwardGeneratedStates =
      resources.maximum_forward_generated_states;
  if (!configuration.IsFastEngine() && !configuration.chart_safety_scout_preview) {
    request.limits.maximumForwardArrivalGeneratedStates =
        resources.maximum_forward_generated_states / 10;
    request.limits.maximumGeneratedStates +=
        request.limits.maximumForwardArrivalGeneratedStates;
  }
  request.limits.maximumReverseCandidates =
      resources.maximum_reverse_candidates;
  request.limits.maximumReverseBridgeAttempts =
      resources.maximum_reverse_bridge_attempts;
  request.limits.maximumFrontierRecoveryGeneratedStates =
      resources.maximum_frontier_recovery_generated_states;
  request.limits.maximumFrontierRecoveryLabels =
      resources.maximum_frontier_recovery_labels;
  request.limits.maximumGraphGeneratedStates =
      resources.maximum_graph_generated_states;
  request.limits.maximumRetainedStates = resources.maximum_retained_states;
  if (configuration.IsOriginal()) {
    const auto& settings = configuration.EngineSettings.original;
    request.options.timeStep = wr::Duration{
        weather_routing::QuickTimeStepSeconds(configuration.DeltaTime)};
    request.options.headingStepDegrees = settings.headingStepDegrees;
    request.options.maximumSearchAngleDegrees = settings.maximumSearchAngle;
    request.options.routingEffortPercent = 100;
    // Conservative state allowance, not a claim to bound host/GRIB memory.
    // Contour vertices, retained parent traces and validation candidates are
    // independently bounded; leave headroom for transient geometry storage.
    request.limits.maximumRetainedStates =
        static_cast<std::uint64_t>(settings.memoryBudgetMiB) * 1024 * 1024 / 4096;
    request.limits.maximumGeneratedStates = 20000000;
  }
  request.limits.maximumGraphLabels = resources.maximum_graph_labels;
  if (configuration.chart_safety_scout_preview) {
    request.options.routingEffortPercent = 100;
    request.options.useReverseRecovery = false;
    request.options.useFrontierRecovery = false;
    request.options.useGraphFallback = false;
    request.options.retryStages = 1;
  }
  request.limits.maximumRouteDuration = wr::kNoPassageDurationLimit;
  if (configuration.LimitPassageDuration) {
    request.limits.maximumRouteDuration = std::chrono::days{
        std::clamp(configuration.PassageDurationDays, 1,
                   RouteMapConfiguration::kMaximumPassageDurationDays)};
    request.passageDurationLimit = std::make_shared<wr::RoutingRequest::PassageDurationLimit>();
    request.passageDurationLimit->duration = request.limits.maximumRouteDuration;
  }
  request.limits.maximumExplorationDistanceNm =
      std::max(500.0, routeDistance * 5.0);
  request.cancellation = wr::CancellationToken(overlay.CancellationFlag());
  request.progress = [&overlay, generation = overlay.ModernProgressGeneration()](
                         const wr::RoutingProgressUpdate& progress) {
    overlay.SetModernNativeProgress(progress, generation);
  };
  wxString livePreview;
  if (!configuration.chart_safety_scout_preview &&
      (!wxGetEnv("WR_LIVE_ROUTE_PREVIEW", &livePreview) || livePreview != "0")) {
    request.previewPhase = overlay.NextModernPreviewPhase();
    request.previewWanted = [&overlay] { return overlay.WantsModernPreview(); };
    request.preview = [&overlay, generation = overlay.ModernPreviewGeneration(),
                       destination = request.destination](auto value) {
      overlay.SetModernPreview(std::move(value), generation, destination);
    };
  }
  return request;
}

}  // namespace

bool ModernNativeRouteEnabled(const RouteMapConfiguration& configuration) {
  wxString legacyValue;
  const bool forceLegacy =
      wxGetEnv("WR_USE_LEGACY_ENGINE", &legacyValue) && legacyValue != "0";
  const bool cumulativeClimatology =
      configuration.ClimatologyType == RouteMapConfiguration::CUMULATIVE_MAP ||
      configuration.ClimatologyType ==
          RouteMapConfiguration::CUMULATIVE_MINUS_CALMS;
  return !forceLegacy && !cumulativeClimatology &&
         configuration.RouteGUID.IsEmpty();
}

bool ModernNativeRouteRequiresSerialHostServices(
    const RouteMapConfiguration& configuration) {
  if (!ModernNativeRouteEnabled(configuration)) return false;

  // GRIB frames and chart masks are immutable snapshots. GSHHS pins its
  // lifetime for a complete query, while climatology and cyclone callbacks
  // are admitted only after main-thread preparation and serialize at the
  // callback boundary. The boundary plugin has neither contract, so it alone
  // retains the deterministic whole-route lane.
  return configuration.DetectBoundary;
}

bool RunModernNativeRoute(RouteMapOverlay& overlay, wxString& error) {
  const auto started = std::chrono::steady_clock::now();
  const RouteMapConfiguration configuration = overlay.GetConfiguration();
  // Runtime availability/enforcement is independent from the phase-specific
  // propagation flag.  In particular, a GSHHS scout keeps propagation false,
  // while a production validation copy can turn it on and must then actually
  // reach the authoritative evaluator.  Deriving these switches from the
  // original propagation flag made the former "authoritative" dense replay
  // silently execute GSHHS instead.
  const bool useChartSafety =
      configuration.DetectLand &&
      configuration.chart_safety_runtime_available;
  const bool enforceChartSafety =
      useChartSafety && configuration.chart_safety_runtime_enforced;
  ConstraintChecker::ResetSegmentSafetyDiagnostics(useChartSafety,
                                                    enforceChartSafety);
  ConstraintChecker::SetSegmentSafetyDiagnosticContext(wxString::Format(
      "native route=\"%s to %s\" group=%s candidate_offset=%d",
      configuration.Start, configuration.End,
      configuration.DepartureTimeOptimizationGroupId,
      configuration.DepartureTimeOptimizationOffsetMinutes));
  auto weather =
      std::make_shared<OpenCpnWeatherProvider>(overlay, configuration);
  auto land = std::make_shared<OpenCpnLandProvider>(overlay, configuration);
  auto performance = std::make_shared<OpenCpnPerformanceModel>(configuration);
  wr::RoutingEnvironment environment;
  environment.grib = weather;
  environment.landAndBoundaries = land;
  environment.performance = performance;
  environment.memberIdentity = "OpenCPN native deterministic";
  EnableStepWorkers(overlay, configuration, {}, environment, weather->SharedCache());
  const wr::RoutingRequest request = BuildRequest(overlay, configuration);
  wr::RoutingEngine engine;
  wr::RoutingResult result;
  auto setup = overlay.GetDiagnostics();
  const bool fallbackReady = configuration.ClimatologyType == RouteMapConfiguration::AVERAGE
      ? RouteMap::ClimatologyData && WeatherDataProvider::CanInvokeClimatology(ClimatologyService::Wind)
      : configuration.ClimatologyType > RouteMapConfiguration::CURRENTS_ONLY &&
          RouteMap::ClimatologyWindAtlasData && WeatherDataProvider::CanInvokeClimatology(ClimatologyService::WindAtlas);
  if (configuration.UseGrib &&
      configuration.TimeMode == RouteMapConfiguration::ROUTE_BY_DEPARTURE_TIME) {
    const auto coverage = weather_routing::CheckForecastWindCoverage(
        weather->forecastWindCoverage(), request.start, request.destination,
        request.departure, fallbackReady, configuration.AllowSpatialWindFallback);
    setup = overlay.GetDiagnostics();
    for (const auto& item : coverage.items) setup.Add(item);
  }
  if (request.cancellation.cancelled()) {
    result.status = wr::RoutingStatus::Cancelled;
    result.message = "Routing stopped";
    overlay.InstallModernNativeResult(result);
    error = overlay.GetDiagnostics().Summary();
    return false;
  }
  if (configuration.DetectLand) {
    if (weather_routing::IsCombinedEngine(configuration.EngineSettings.engine)) {
      for (const auto selected : weather_routing::kRoutingEngineOrder) {
        if (selected == weather_routing::RoutingEngine::Combination ||
            !(configuration.EngineSettings.PreparedEngines() & weather_routing::EngineBit(selected))) continue;
        auto effective = configuration;
        effective.EngineSettings.engine = selected;
        setup.context += "\n" + wxGetTranslation(weather_routing::EngineTitle(selected)) + ": " +
            configuration.engine_shoreline_descriptions[effective.EffectiveShorelineResolution()];
      }
    } else setup.context += "\n" + configuration.shoreline_description;
  }
  if (!setup.HasErrors() && configuration.DetectLand &&
      configuration.shoreline_dataset && !configuration.chart_safety_scout_preview &&
      configuration.TimeMode == RouteMapConfiguration::ROUTE_BY_DEPARTURE_TIME &&
      configuration.MaxDivertedCourse < 180.0) {
    try {
      const meridian_routing::ShorelineHints shoreline(configuration.shoreline_dataset);
      if (weather_routing::native::DepartureCourseMayBlockExit(
              request, shoreline, [&](wr::GeoPoint point) {
                return ConstraintChecker::CheckMaxDivertedCourse(
                    configuration, point.latitude, point.longitude);
              })) {
        setup.Add({"search.departure_course", weather_routing::DiagnosticSeverity::Notice,
            _("Max Diverted Course may block the departure"),
            wxString::Format(
                _("Land blocks the direct departure. The clear directions sampled from the start fall outside the configured %.0f° limit."),
                configuration.MaxDivertedCourse),
            wxString::Format(
                _("Review Max Diverted Course in Configuration > Basic > Constraints. The default is %d°."),
                weather_routing::kDefaultMaxDivertedCourse),
            {}, true});
        wxLogMessage("WR_DEPARTURE_COURSE_ADVISORY route=\"%s to %s\" max_diverted_course=%.0f",
                     configuration.Start, configuration.End, configuration.MaxDivertedCourse);
      }
    } catch (const weather_routing::ShorelineQueryError&) {
      // The advisory uses the selected shoreline only. The engine reports
      // any authoritative data or safety failure independently.
    }
  }
  overlay.SetDiagnostics(setup);
  if (setup.HasErrors()) {
    result.status = overlay.ResourceExhausted() ? wr::RoutingStatus::ResourceLimitReached
                                               : wr::RoutingStatus::WindForecastRequired;
    for (const auto& item : setup.items) {
      if (item.code == "setup.start_land") result.status = wr::RoutingStatus::InvalidStart;
      if (item.code == "setup.destination_land") result.status = wr::RoutingStatus::InvalidDestination;
    }
    result.message = setup.Summary().ToStdString();
    overlay.InstallModernNativeResult(result);
    error = overlay.GetDiagnostics().Summary();
    overlay.SetFailureReason(error);
    return false;
  }
  const bool combinationRoute = configuration.EngineSettings.UsesCombination();
  const bool combinationFirstAuto = combinationRoute &&
      configuration.EngineSettings.engine == weather_routing::RoutingEngine::Auto;
  const bool portfolioCombination = combinationRoute &&
      configuration.EngineSettings.engine != weather_routing::RoutingEngine::Combination;
  bool runningCombination = false;
  const bool combinationWorkBoundRecovery = portfolioCombination ||
      (combinationRoute && wxGetEnv("WR_HEADLESS_ROUTE_TEST", nullptr) &&
       wxGetEnv("WR_LAB_COMBINATION_WORK_BOUND_RECOVERY", nullptr));
  const bool combinationQuick2Alternatives = combinationRoute &&
      wxGetEnv("WR_HEADLESS_ROUTE_TEST", nullptr) &&
      wxGetEnv("WR_LAB_COMBINATION_QUICK2_ALTERNATIVES", nullptr);
  const bool quickTrialTrace = wxGetEnv("WR_HEADLESS_ROUTE_TEST", nullptr) &&
      wxGetEnv("WR_LAB_QUICK_TRACE", nullptr);
  wxString combinationTrial;
  if (portfolioCombination && wxGetEnv("WR_HEADLESS_ROUTE_TEST", nullptr))
    wxGetEnv("WR_LAB_COMBINATION_AUTO_TRIAL", &combinationTrial);
  const bool coastalComparisonTrial = portfolioCombination &&
      (combinationTrial.empty() || combinationTrial == "yield-wayfinder-coastal");
  const auto quickTrialOptions = [&](original_routing::Options& limits) {
    if (runningCombination && coastalComparisonTrial) limits.prefixBridgeOperations = 500000;
    if (!quickTrialTrace) return;
    wxString budget;
    unsigned long long states{};
    if (runningCombination && (combinationTrial == "bridge" || combinationTrial == "yield" ||
         combinationTrial == "yield-wayfinder" || coastalComparisonTrial) &&
        wxGetEnv("WR_LAB_PREFIX_BRIDGE_OPERATIONS", &budget) &&
        budget.ToULongLong(&states) && states > 0)
      limits.prefixBridgeOperations = std::min<std::uint64_t>(states, 2000000);
    limits.phaseObserver = [](const char* phase, const wr::RoutingResult& r, double seconds) {
      wxLogMessage("WR_QUICK_LAB_PHASE phase=%s status=%s passage_s=%lld "
                   "generated=%llu weather=%llu land=%llu wall_s=%.3f message=%s",
          wxString::FromUTF8(phase), wxString::FromUTF8(wr::toString(r.status).c_str()),
          static_cast<long long>(r.metrics.elapsed.count()),
          static_cast<unsigned long long>(r.diagnostics.generatedStates),
          static_cast<unsigned long long>(r.diagnostics.weatherSamples),
          static_cast<unsigned long long>(r.diagnostics.landChecks),
          seconds, wxString::FromUTF8(r.message.c_str()));
      for (const auto& note : r.diagnostics.stageStopReasons)
        if (note.starts_with("Quick prefix bridge"))
          wxLogMessage("WR_QUICK_LAB_PHASE_NOTE %s", wxString::FromUTF8(note.c_str()));
    };
  };
  std::uint64_t quickGenerated = 0;
  std::atomic<std::uint64_t> originalGenerated{0};
  std::uint64_t quick2Generated = 0;
  std::uint64_t atlasGenerated = 0;
  const bool showEngineResults = !configuration.chart_safety_scout_preview &&
      configuration.TimeMode == RouteMapConfiguration::ROUTE_BY_DEPARTURE_TIME;
  const auto progressGeneration = overlay.ModernProgressGeneration();
  const auto alternativeSearch = [&](const wr::RoutingRequest& input,
                                      const wr::RoutingEnvironment& providers,
                                      const RouteMapConfiguration& settings) {
    const wr::AlternativeRoutingEngine solver;
    if (configuration.chart_safety_scout_preview)
      return solver.route(input, providers).route;
    if (configuration.DetectLand && configuration.shoreline_dataset &&
        wr::distanceNm(input.start, input.destination) < 300. &&
        (input.objective.kind == wr::ObjectiveKind::Fastest ||
         input.objective.kind == wr::ObjectiveKind::FastestUnderSafetyLimits)) {
      wr::AlternativeRoutingOptions options;
      options.recoverCoastalApproach = [&](wr::TimePoint frontierTime) {
        auto trial = input;
        trial.partials.reset();
        trial.passageDurationLimit.reset();
        // Limit the extra search relative to the stalled frontier. The
        // incumbent search keeps its own duration and work allowances.
        trial.limits.maximumRouteDuration = std::min(
            input.limits.maximumRouteDuration,
            frontierTime - input.departure + std::chrono::hours{12});
        trial.progress = [&overlay, generation = overlay.ModernProgressGeneration()](
                             const wr::RoutingProgressUpdate& progress) {
          overlay.SetModernNativeProgress(progress, generation,
                                         _("Alternative coastal recovery"));
        };
        const auto checked = [&](const wr::AlternativeRoutingOptions& coastal) {
          auto candidate = solver.route(trial, providers, coastal).route;
          if (!weather_routing::native::AcceptedRoute(candidate))
            return candidate;
          for (const auto& leg : candidate.legs) {
            auto segment = configuration;
            segment.time = ToWx(leg.startTime);
            if (!ConstraintChecker::CheckFinalRouteLandConstraint(
                    segment, leg.start.latitude, leg.start.longitude,
                    leg.end.latitude, leg.end.longitude,
                    wr::initialBearingDegrees(leg.start, leg.end), nullptr,
                    leg.coastalDepartureEgress,
                    wr::distanceNm(leg.end, input.destination) <= 1e-6)) {
              candidate.status = wr::RoutingStatus::ValidationFailure;
              candidate.validation.passed = false;
              break;
            }
          }
          return candidate;
        };
        wr::AlternativeRoutingOptions coastal;
        coastal.shortApproachStep = std::chrono::minutes{15};
        auto candidate = checked(coastal);
        bool guided = false;
        if (!weather_routing::native::AcceptedRoute(candidate) &&
            !trial.cancellation.cancelled()) {
          const meridian_routing::ShorelineHints shore(configuration.shoreline_dataset);
          const corridor_routing::ConnectedWaterGuide guide(
              trial, shore, corridor_routing::ConnectedWaterGuide::Detail::CoastalRecovery);
          if (guide.available() && !trial.cancellation.cancelled()) {
            coastal.connectedWaterRemaining = [&](wr::GeoPoint point, double direct) {
              return guide.estimate(point, direct, direct);
            };
            guided = true;
            candidate = checked(coastal);
          }
        }
        wxLogMessage("WR_ALTERNATIVE_COASTAL status=%s guided=%d frontier_s=%lld passage_s=%lld",
                     wxString::FromUTF8(wr::toString(candidate.status).c_str()),
                     guided,
                     static_cast<long long>((frontierTime - input.departure).count()),
                     static_cast<long long>(candidate.metrics.elapsed.count()));
        return candidate;
      };
      return solver.route(input, providers, options).route;
    }
    const auto reportPass = [&](unsigned pass, const wr::RoutingResult& result) {
      if (!showEngineResults || input.cancellation.cancelled()) return;
      const wxString labels[] = {_("Alternative sector pass"),
                                 _("Alternative Newton pass"),
                                 _("Alternative offshore pass")};
      if (weather_routing::native::AcceptedRoute(result)) {
        auto checked = result;
        if (AcceptAdaptiveGeometry(settings, input, checked))
          overlay.PublishCandidate(weather_routing::RetainRouteCandidate(checked, settings));
        overlay.RecordEngineOutcome(labels[pass - 1], checked,
                                    input.previewPhase, progressGeneration);
      } else {
        overlay.RecordEngineOutcome(labels[pass - 1], result,
                                    input.previewPhase, progressGeneration);
      }
    };
    return solver.routeWithOffshoreRefinement(
        input, providers, std::chrono::hours{3}, 10.0, reportPass).route;
  };
  const auto corridorOptions = [](const RouteMapConfiguration& selected, bool refine) {
    corridor_routing::Options options;
    options.recoverCoastal = true;
    options.exploreWeatherCorridors = refine;
    options.recoverPassage = refine;
    if (selected.DetectLand && selected.shoreline_dataset)
      options.geography = std::make_shared<meridian_routing::ShorelineHints>(selected.shoreline_dataset);
    return options;
  };
  const auto configureQuickRecovery = [](original_routing::Options& options,
      const wr::RoutingRequest& request, const wr::RoutingEnvironment& environment,
      const RouteMapConfiguration& selected) {
    options.recoverRepeatedPrefix = true;
    options.compareFinalApproaches = !selected.chart_safety_scout_preview;
    options.acceptTrackAlternative = [&selected, &request](wr::RoutingResult& route) {
      return AcceptAdaptiveGeometry(selected, request, route);
    };
    options.reanchorContours = true;
    options.rejectLocalCrossings = true;
    auto geography = environment.landAndBoundaries;
    if (selected.DetectLand && selected.shoreline_dataset)
      geography = std::make_shared<meridian_routing::ShorelineHints>(selected.shoreline_dataset);
    options.arrivalRemaining = corridor_routing::GuidedArrivalDistance(request, std::move(geography));
    options.forecastAdjustment = corridor_routing::ContourForecastAdjustment(request, environment);
    options.departureRemaining = [&request, &environment,
        guide = std::optional<meridian_routing::HierarchicalGuide>{}](wr::GeoPoint point) mutable {
      if (!guide) guide.emplace(request, environment.landAndBoundaries.get());
      return guide->estimate(point);
    };
  };
  auto solveSingleImplementation = [&](const wr::RoutingRequest& solveRequest,
                         const wr::RoutingEnvironment& solveEnvironment,
                         const RouteMapConfiguration& selectedConfiguration,
                         const wr::RoutingResult* coastalIncumbent = nullptr) {
    if (selectedConfiguration.EngineSettings.engine == weather_routing::RoutingEngine::Wayfinder) {
      auto labeled = solveRequest;
      labeled.progress = [&overlay, generation = overlay.ModernProgressGeneration()](const auto& progress) {
        overlay.SetModernNativeProgress(progress, generation, _("Wayfinder"));
      };
      if (selectedConfiguration.DetectLand && selectedConfiguration.shoreline_dataset) {
        const AtlasShorelineHints shoreline(selectedConfiguration.shoreline_dataset);
        if (selectedConfiguration.chart_safety_scout_preview ||
            selectedConfiguration.MaxDivertedCourse != weather_routing::kDefaultMaxDivertedCourse)
          return wayfinder::route(labeled, solveEnvironment, &shoreline).route;
        const auto staysInCourse = [&](wr::GeoPoint p) {
          return ConstraintChecker::CheckMaxDivertedCourse(selectedConfiguration, p.latitude,
                                                          p.longitude);
        };
        auto trial = labeled;
        std::vector<wr::GeoPoint> exit, excursion;
        bool departureChecked = false;
        const auto hasCheckedDeparture = [&] {
          if (departureChecked) return !excursion.empty();
          departureChecked = true;
          if (!selectedConfiguration.AutomaticAdaptiveSettings) return false;
          trial.cancellation = labeled.cancellation.bounded(
              std::chrono::steady_clock::now() + std::chrono::seconds{120}, {});
          exit = wayfinder::FindDepartureExit(trial, shoreline, staysInCourse);
          if (exit.empty()) return false;
          excursion = wayfinder::FindDepartureExit(trial, shoreline, staysInCourse, 5.);
          if (excursion.empty()) {
            const auto reentry = std::find_if(exit.begin() + 1, exit.end(), staysInCourse);
            if (reentry == exit.end() || reentry == exit.begin() + 1) return false;
            excursion.assign(exit.begin(), std::next(reentry));
          }
          return true;
        };
        const std::function<bool()> channelBeforeDeparture = [&] { return !hasCheckedDeparture(); };
        auto normal = wayfinder::routeWithChannelRecovery(labeled, solveEnvironment, &shoreline,
                                                          staysInCourse, &channelBeforeDeparture).route;
        if (normal.status != wr::RoutingStatus::SearchIncomplete ||
            labeled.cancellation.cancelled() || !selectedConfiguration.AutomaticAdaptiveSettings ||
            normal.diagnostics.generatedStates >= labeled.limits.maximumGeneratedStates ||
            normal.diagnostics.validationSamples >= labeled.limits.maximumValidationSamples)
          return normal;

        const auto native = std::dynamic_pointer_cast<const OpenCpnLandProvider>(
            solveEnvironment.landAndBoundaries);
        if (!native) return normal;
        if (!hasCheckedDeparture()) return normal;
        auto guided = std::make_shared<wr::RoutingRequest::DepartureGuide>();
        guided->heading = [exit](wr::GeoPoint point) -> std::optional<double> {
          if (!wayfinder::NearDepartureExit(point, exit) ||
              wr::distanceNm(point, exit.back()) < .35) return {};
          auto nearest = std::min_element(exit.begin(), exit.end(), [&](auto a, auto b) {
            return wr::distanceNm(point, a) < wr::distanceNm(point, b);
          });
          const auto target = nearest + std::min<std::ptrdiff_t>(3, exit.end() - nearest - 1);
          return wr::initialBearingDegrees(point, *target);
        };
        std::vector<double> remaining(exit.size(), wr::distanceNm(exit.back(), labeled.destination));
        for (auto i = exit.size() - 1; i > 0; --i)
          remaining[i-1] = remaining[i] + wr::distanceNm(exit[i-1], exit[i]);
        guided->remainingNm = [exit, remaining = std::move(remaining),
                               target = labeled.destination](wr::GeoPoint point) {
          const auto direct = wr::distanceNm(point, target);
          if (wr::distanceNm(point, exit.front()) > wr::distanceNm(exit.front(), exit.back()) + 3.)
            return direct;
          double nearestDistance = std::numeric_limits<double>::infinity();
          std::size_t nearest = 0;
          for (std::size_t i = 0; i < exit.size(); ++i) {
            const auto distance = wr::distanceNm(point, exit[i]);
            if (distance < nearestDistance) {
              nearest = i;
              nearestDistance = distance;
            }
          }
          if (nearest + 1 == exit.size()) return direct;
          return std::max(direct, remaining[nearest] + 4. * nearestDistance);
        };
        auto recovery = solveEnvironment;
        recovery.landAndBoundaries = native->WithLocalDepartureAllowance(std::move(excursion));
        const auto generatedBudget = std::min<std::uint64_t>(185000,
            trial.limits.maximumGeneratedStates - normal.diagnostics.generatedStates);
        const auto validationBudget = std::min<std::uint64_t>(32000,
            trial.limits.maximumValidationSamples - normal.diagnostics.validationSamples);
        trial.limits.maximumGeneratedStates = std::min<std::uint64_t>(75000, generatedBudget);
        trial.limits.maximumValidationSamples = validationBudget;
        // The established departure searches get their turn before an
        // offshore stall retry can produce a new route.
        auto retry = wayfinder::route(trial, recovery, &shoreline,
                                      /*allowClimatologyRetry=*/false).route;
        const auto spent = retry.diagnostics.generatedStates;
        const auto validation = retry.diagnostics.validationSamples;
        if (!weather_routing::native::AcceptedRoute(retry) && !trial.cancellation.cancelled() &&
            spent < generatedBudget && validation < validationBudget) {
          trial.limits.maximumGeneratedStates = generatedBudget - spent;
          trial.limits.maximumValidationSamples = validationBudget - validation;
          trial.departureGuide = std::move(guided);
          retry = wayfinder::routeWithChannelRecovery(trial, recovery, &shoreline, staysInCourse).route;
          retry.diagnostics.generatedStates += spent;
          retry.diagnostics.validationSamples += validation;
        }
        wxLogMessage("WF_EXIT_BUDGET proposed=%llu/%llu validation=%llu/%llu expired=%d passed=%d",
            static_cast<unsigned long long>(retry.diagnostics.generatedStates),
            static_cast<unsigned long long>(generatedBudget),
            static_cast<unsigned long long>(retry.diagnostics.validationSamples),
            static_cast<unsigned long long>(validationBudget),
            int(trial.cancellation.cancelled() && !labeled.cancellation.cancelled()),
            int(weather_routing::native::AcceptedRoute(retry)));
        retry.diagnostics.generatedStates += normal.diagnostics.generatedStates;
        retry.diagnostics.validationSamples += normal.diagnostics.validationSamples;
        if (!weather_routing::native::AcceptedRoute(retry) && !labeled.cancellation.cancelled()) {
          normal.diagnostics.generatedStates = retry.diagnostics.generatedStates;
          normal.diagnostics.validationSamples = retry.diagnostics.validationSamples;
          normal.diagnostics.stageStopReasons.emplace_back(
              "Wayfinder retried a shoreline-checked departure outside the default diverted course without a validated arrival");
          normal.diagnostics.stageStopReasons.push_back(retry.message);
          normal.diagnostics.stageStopReasons.emplace_back(
              "Departure retry closest NM: " + std::to_string(retry.diagnostics.closestApproachNm));
          normal.diagnostics.stageStopReasons.insert(normal.diagnostics.stageStopReasons.end(),
              retry.diagnostics.stageStopReasons.begin(), retry.diagnostics.stageStopReasons.end());
          return normal;
        }
        retry.diagnostics.stageStopReasons.emplace_back(
            "Wayfinder used a shoreline-checked departure outside the default 120-degree diverted course and restored the limit when the track rejoined the sector");
        return retry;
      }
      return wayfinder::route(labeled, solveEnvironment).route;
    }
    if (selectedConfiguration.EngineSettings.engine == weather_routing::RoutingEngine::Corridor) {
      auto labeled = solveRequest;
      labeled.progress = [&overlay, generation = overlay.ModernProgressGeneration()](const auto& progress) {
        overlay.SetModernNativeProgress(progress, generation, _("Corridor"));
      };
      auto options = corridorOptions(selectedConfiguration, !selectedConfiguration.chart_safety_scout_preview);
      if (options.recoverPassage && selectedConfiguration.MaxDivertedCourse ==
              weather_routing::kDefaultMaxDivertedCourse) {
        if (const auto native = std::dynamic_pointer_cast<const OpenCpnLandProvider>(
                solveEnvironment.landAndBoundaries))
          options.departureRecoveryProvider = [native] { return native->WithFullDivertedCourse(); };
      }
      auto found = corridor_routing::search(labeled, solveEnvironment, options);
      return std::move(found.route);
    }
    if (selectedConfiguration.EngineSettings.engine == weather_routing::RoutingEngine::Meridian) {
      meridian_routing::Options options;
      if (selectedConfiguration.DetectLand && selectedConfiguration.shoreline_dataset)
        options.geography = std::make_shared<meridian_routing::ShorelineHints>(selectedConfiguration.shoreline_dataset);
      options.attemptStarted = [&](unsigned attempt, wr::Duration coastal,
                                   wr::Duration offshore, std::uint64_t allowance) {
        overlay.AppendDiagnosticContext(wxString::Format(
            "\nMeridian attempt %u: full-circle heading fan; coastal step up to %lld s; offshore step up to %lld s; proposal allowance %llu",
            attempt, static_cast<long long>(coastal.count()),
            static_cast<long long>(offshore.count()),
            static_cast<unsigned long long>(allowance)));
      };
      auto labeled = solveRequest;
      labeled.progress = [&overlay, generation = overlay.ModernProgressGeneration(),
          logged = std::chrono::steady_clock::time_point{}](const auto& progress) mutable {
        overlay.SetModernNativeProgress(progress, generation, _("Meridian"));
        const auto now = std::chrono::steady_clock::now();
        if (now - logged >= std::chrono::seconds(5)) {
          logged = now;
          wxLogMessage("WR_MERIDIAN_PROGRESS attempt=%u proposals=%llu retained=%llu land_checks=%llu closest_nm=%.3f",
              progress.attempt, static_cast<unsigned long long>(progress.generatedStates),
              static_cast<unsigned long long>(progress.retainedStates),
              static_cast<unsigned long long>(progress.landChecks), progress.closestApproachNm);
        }
      };
      return meridian_routing::Engine{}.route(labeled, solveEnvironment, options);
    }
    if (selectedConfiguration.EngineSettings.engine == weather_routing::RoutingEngine::Atlas) {
      atlas_routing::Options options;
      options.coastalIncumbent = coastalIncumbent;
      if(AtlasUsesGeographyHints() && selectedConfiguration.DetectLand && selectedConfiguration.chart_safety_runtime_enforced &&
          selectedConfiguration.shoreline_dataset)
        options.geographyGuidance=std::make_shared<AtlasShorelineHints>(selectedConfiguration.shoreline_dataset);
      if (selectedConfiguration.TimeMode == RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME) {
        if (atlasGenerated >= 90000) {
          wr::RoutingResult exhausted;
          exhausted.status = wr::RoutingStatus::ResourceLimitReached;
          exhausted.message = "Atlas arrival search allowance reached";
          return exhausted;
        }
        options.maximumEdgeAttempts = std::min<std::uint64_t>(options.maximumEdgeAttempts, 90000 - atlasGenerated);
      }
      auto searched = atlas_routing::Engine{}.route(solveRequest, solveEnvironment, options);
      atlasGenerated += searched.atlas.edgeAttempts;
      wxLogMessage("WR_ATLAS_SUMMARY edges=%llu integrations=%llu waypoints=%llu geometry_queries=%llu guidance_geometry_queries=%llu first_valid_ms=%.3f total_ms=%.3f status=%s",
          static_cast<unsigned long long>(searched.atlas.edgeAttempts),
          static_cast<unsigned long long>(searched.atlas.shootingIntegrations),
          static_cast<unsigned long long>(searched.atlas.waypoints),
          static_cast<unsigned long long>(searched.atlas.geometryQueries),
          static_cast<unsigned long long>(searched.atlas.guidanceGeometryQueries),
          searched.atlas.firstValidMs, searched.atlas.totalMs,
          wxString::FromUTF8(wr::toString(searched.route.status).c_str()));
      return std::move(searched.route);
    }
    if (selectedConfiguration.EngineSettings.engine == weather_routing::RoutingEngine::Alternative)
      return alternativeSearch(solveRequest, solveEnvironment, selectedConfiguration);
    if (selectedConfiguration.EngineSettings.engine == weather_routing::RoutingEngine::Quick2) {
      auto bounded = solveRequest;
      quick2_routing::Options options;
      options.step = std::clamp(solveRequest.options.timeStep, wr::Duration{60}, wr::Duration{21600});
      options.maximumLayers = 4096;
      if (selectedConfiguration.TimeMode == RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME) {
        if (quick2Generated >= 6000000) {
          wr::RoutingResult exhausted;
          exhausted.status = wr::RoutingStatus::ResourceLimitReached;
          exhausted.message = "Quick2 arrival search allowance reached";
          return exhausted;
        }
        options.maximumProposals = std::min<std::uint64_t>(2000000, 6000000 - quick2Generated);
      }
      auto searched = quick2_routing::Engine{}.route(bounded, solveEnvironment, options);
      quick2Generated += searched.frontier.proposals;
      wxLogMessage("WR_QUICK2_SUMMARY proposals=%llu motions=%llu prepared=%llu lineage=%llu layers=%u status=%s",
          static_cast<unsigned long long>(searched.frontier.proposals),
          static_cast<unsigned long long>(searched.frontier.exactMotions),
          static_cast<unsigned long long>(searched.frontier.preparedMotions),
          static_cast<unsigned long long>(searched.frontier.lineageNodes), searched.frontier.layers,
          wxString::FromUTF8(wr::toString(searched.route.status).c_str()));
      return std::move(searched.route);
    }
    if (selectedConfiguration.EngineSettings.engine ==
        weather_routing::RoutingEngine::Main) {
      if (coastalIncumbent)
        return wr::ProfessionalEngine{}.route(solveRequest, solveEnvironment, coastalIncumbent);
      if (selectedConfiguration.chart_safety_scout_preview)
        return wr::ProfessionalEngine{}.route(solveRequest, solveEnvironment);
      // Quick here is the original contour engine. The class named
      // QuickRoutingEngine implements the UI's Standard mode.
      RouteMapConfiguration quickConfiguration = selectedConfiguration;
      quickConfiguration.EngineSettings.engine =
          weather_routing::RoutingEngine::Original;
      quickConfiguration.EngineSettings.originalShorelineResolution =
          selectedConfiguration.ShorelineResolution;
      quickConfiguration.StartTime = ToWx(solveRequest.departure);
      const auto quickMemory = weather_routing::SelectProfessionalQuickAdmission(
          static_cast<unsigned>(std::max(
              1, selectedConfiguration.EngineSettings.original.memoryBudgetMiB)),
          weather_routing::AvailablePhysicalMemoryMiB());
      quickConfiguration.EngineSettings.original.memoryBudgetMiB =
          static_cast<int>(quickMemory.effectiveMiB);
      wr::RoutingRequest quickRequest = BuildRequest(overlay, quickConfiguration);
      quickRequest.passageDurationLimit = solveRequest.passageDurationLimit;
      quickRequest.partials = solveRequest.partials;
      // Professional's contour candidate uses the same configured nominal
      // timestep as standalone Quick, including its endpoint reductions.
      auto quickWeather = std::make_shared<OpenCpnWeatherProvider>(
          overlay, quickConfiguration);
      auto quickLand = std::make_shared<OpenCpnLandProvider>(
          overlay, quickConfiguration);
      auto quickPerformance = std::make_shared<OpenCpnPerformanceModel>(
          quickConfiguration);
      wr::RoutingEnvironment quickEnvironment;
      quickEnvironment.grib = quickWeather;
      quickEnvironment.landAndBoundaries = quickLand;
      quickEnvironment.performance = quickPerformance;
      quickEnvironment.memberIdentity = "Professional Quick incumbent";
      original_routing::Options quickOptions;
      quickOptions.captureVisualization = true;
      quickOptions.allowCoastalEndpointLeeway = true;
      quickOptions.allowProfessionalInterimBridge = true;
      if (quickMemory.effectiveMiB >= 2 * quickMemory.savedMiB) {
        quickRequest.limits.maximumGeneratedStates = 40000000;
        quickOptions.maximumGeometryOperations = 400000000;
        quickOptions.maximumWeatherQueries = 40000000;
      }
      wxLogMessage(
          "WR_PROFESSIONAL_QUICK_BUDGET saved_mib=%u target_mib=%u "
          "effective_mib=%u available_mib=%llu required_before_mib=%llu "
          "generated_limit=%llu time_step_s=%lld",
          quickMemory.savedMiB, quickMemory.targetMiB,
          quickMemory.effectiveMiB,
          static_cast<unsigned long long>(quickMemory.availableMiB),
          static_cast<unsigned long long>(quickMemory.requiredBeforeMiB),
          static_cast<unsigned long long>(
              quickRequest.limits.maximumGeneratedStates),
          static_cast<long long>(quickRequest.options.timeStep.count()));
      wr::RoutingResult quick;
      if (quickMemory.effectiveMiB == 0) {
        quick.status = wr::RoutingStatus::ResourceLimitReached;
        quick.message = "Professional Quick skipped: insufficient free memory";
      } else if (selectedConfiguration.TimeMode ==
                 RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME) {
        if (originalGenerated >= 20000000) {
          quick.status = wr::RoutingStatus::ResourceLimitReached;
          quick.message = "Professional Quick arrival allowance reached";
        } else {
          quickRequest.limits.maximumGeneratedStates =
              std::min<std::uint64_t>(
                  quickRequest.limits.maximumGeneratedStates,
                  20000000 - originalGenerated);
        }
      }
      if (quick.status != wr::RoutingStatus::ResourceLimitReached) {
        quick = original_routing::Engine{}.route(
            quickRequest, quickEnvironment, quickOptions);
        originalGenerated += quick.diagnostics.generatedStates;
      }
      overlay.FinishModernPreviewPhase(quickRequest.previewPhase);
      wxLogMessage(
          "WR_PROFESSIONAL_QUICK status=%s validated=%d passage_s=%lld "
          "generated=%llu closest_nm=%.3f weather_samples=%llu "
          "land_checks=%llu message=\"%s\"",
          wxString::FromUTF8(wr::toString(quick.status).c_str()),
          quick.validation.passed ? 1 : 0,
          static_cast<long long>(quick.metrics.elapsed.count()),
          static_cast<unsigned long long>(quick.diagnostics.generatedStates),
          quick.diagnostics.closestApproachNm,
          static_cast<unsigned long long>(quick.diagnostics.weatherSamples),
          static_cast<unsigned long long>(quick.diagnostics.landChecks),
          wxString::FromUTF8(quick.message.c_str()));
      for (const auto& reason : quick.diagnostics.stageStopReasons)
        wxLogMessage("WR_PROFESSIONAL_QUICK_DIAGNOSTIC %s",
                     wxString::FromUTF8(reason.c_str()));
      if (quick.status == wr::RoutingStatus::Cancelled) return quick;
      if (!weather_routing::native::AcceptedRoute(quick) &&
          configuration.EngineSettings.engine != weather_routing::RoutingEngine::ProfessionalOld &&
          selectedConfiguration.AutomaticAdaptiveSettings &&
          selectedConfiguration.TimeMode ==
              RouteMapConfiguration::ROUTE_BY_DEPARTURE_TIME &&
          selectedConfiguration.DetectLand &&
          selectedConfiguration.shoreline_dataset && solveEnvironment.performance &&
          wr::distanceNm(solveRequest.start, solveRequest.destination) <= 300.0 &&
          !solveRequest.cancellation.cancelled()) {
        // Seek a checked coastal route before investing in an unrestricted
        // search. Its arrival gives the refinement a useful bound.
        const auto coast = std::make_shared<meridian_routing::ShorelineHints>(
            selectedConfiguration.shoreline_dataset);
        auto coastalRequest = solveRequest;
        coastalRequest.cancellation = solveRequest.cancellation.bounded(
            std::chrono::steady_clock::now() + std::chrono::seconds{90}, {});
        coastalRequest.partials.reset();
        coastalRequest.departureGuide =
            corridor_routing::BuildDepartureGuide(coastalRequest, coast.get());
        if (coastalRequest.departureGuide ||
            corridor_routing::BlockedCoastalDeparture(coastalRequest, coast.get())) {
          auto seed = corridor_routing::CoastalIncumbent(
              coastalRequest, solveEnvironment, coast);
          if (AcceptAdaptiveGeometry(selectedConfiguration, solveRequest, seed)) {
            seed.validation = wr::RouteValidator{}.validate(
                solveRequest, solveEnvironment, *solveEnvironment.performance,
                seed.legs, &seed.diagnostics);
            seed.diagnostics.validationSamples += seed.validation.samples;
            if (seed.validation.passed && !solveRequest.cancellation.cancelled()) {
              wxLogMessage("WR_PROFESSIONAL_COASTAL_INCUMBENT method=%s passage_s=%lld",
                           wxString::FromUTF8(seed.engineIdentity.c_str()),
                           static_cast<long long>(seed.metrics.elapsed.count()));
              seed.searchVariant = "coastal-professional-incumbent";
              auto result = wr::ProfessionalEngine{}.route(
                  solveRequest, solveEnvironment, &seed);
              if (weather_routing::native::AcceptedRoute(result)) {
                result.searchVariant = seed.searchVariant;
                result.engineIdentity = selectedConfiguration.EngineSettings.EngineId();
                return result;
              }
              if (solveRequest.cancellation.cancelled()) return result;
            }
          }
        }
      }
      return wr::ProfessionalEngine{}.route(
          solveRequest, solveEnvironment, &quick);
    }
    if (selectedConfiguration.IsOriginal()) {
      auto bounded = solveRequest;
      if (selectedConfiguration.TimeMode ==
          RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME) {
        if (originalGenerated >= 20000000) {
          wr::RoutingResult exhausted;
          exhausted.status = wr::RoutingStatus::ResourceLimitReached;
          exhausted.message = "Quick arrival search allowance reached";
          return exhausted;
        }
        bounded.limits.maximumGeneratedStates =
            std::min<std::uint64_t>(bounded.limits.maximumGeneratedStates,
                                    20000000 - originalGenerated);
      }
      original_routing::Options originalOptions;
      originalOptions.captureVisualization = true;
      originalOptions.workBoundSearch = runningCombination && combinationWorkBoundRecovery;
      // Match the other engines' bounded harbour access. Search and replay
      // retain full clearance outside the fixed endpoint areas.
      originalOptions.allowCoastalEndpointLeeway = true;
      originalOptions.optimizeTacking = selectedConfiguration.OptimizeTacking;
      if (selectedConfiguration.EngineSettings.engine == weather_routing::RoutingEngine::Original) {
        originalOptions.rejectLocalCrossings = true;
        originalOptions.recoverRepeatedPrefix = true;
        if (selectedConfiguration.TimeMode != RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME &&
            !selectedConfiguration.chart_safety_scout_preview) {
          configureQuickRecovery(originalOptions, bounded, solveEnvironment, selectedConfiguration);
          originalOptions.retryDiverseDeparture = true;
        }
      }
      auto original = original_routing::Engine{}.route(
          bounded, solveEnvironment, originalOptions);
      originalGenerated += original.diagnostics.generatedStates;
      return original;
    }
    if (!selectedConfiguration.IsQuick())
      return engine.route(solveRequest, solveEnvironment);
    wr::QuickRoutingOptions quickOptions;
    quickOptions.memoryBudgetMiB = static_cast<unsigned>(
        selectedConfiguration.EngineSettings.quick.memoryBudgetMiB);
    quickOptions.offshoreStep = std::chrono::minutes(
        selectedConfiguration.EngineSettings.quick.offshoreStepMinutes);
    quickOptions.headingStepDegrees =
        selectedConfiguration.EngineSettings.quick.headingStepDegrees;
    if (selectedConfiguration.TimeMode ==
        RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME) {
      if (quickGenerated >= 1800000) {
        wr::RoutingResult exhausted;
        exhausted.status = wr::RoutingStatus::ResourceLimitReached;
        exhausted.message = "Quick arrival search allowance reached";
        return exhausted;
      }
      quickOptions.maximumGeneratedStates =
          std::min<std::uint64_t>(600000, 1800000 - quickGenerated);
    }
    auto quick = wr::QuickRoutingEngine{}.route(solveRequest, solveEnvironment,
                                                quickOptions);
    quickGenerated += quick.route.diagnostics.generatedStates;
    wxLogMessage(
        "WR_QUICK_SUMMARY policy=1 budget_mib=%u peak_search_bytes=%llu "
        "weather_calls=%llu attempted_motions=%llu attempts=%u generated=%llu "
        "closest_nm=%.3f status=%s",
        quick.quick.memoryBudgetMiB,
        static_cast<unsigned long long>(quick.quick.peakSearchBytes),
        static_cast<unsigned long long>(quick.quick.weatherCalls),
        static_cast<unsigned long long>(quick.quick.attemptedMotions),
        quick.quick.attempts,
        static_cast<unsigned long long>(
            quick.route.diagnostics.generatedStates),
        quick.route.diagnostics.closestApproachNm,
        wxString::FromUTF8(wr::toString(quick.route.status).c_str()));
    return std::move(quick.route);
  };
  auto solveSingle = [&](const wr::RoutingRequest& solveRequest,
                         const wr::RoutingEnvironment& solveEnvironment,
                         const RouteMapConfiguration& selectedConfiguration) {
    const auto selected = selectedConfiguration.EngineSettings.engine;
    if (selected != weather_routing::RoutingEngine::Atlas &&
        selected != weather_routing::RoutingEngine::Meridian &&
        selected != weather_routing::RoutingEngine::Wayfinder) {
      const auto nominal = selectedConfiguration.IsQuick()
          ? selectedConfiguration.EngineSettings.quick.offshoreStepMinutes * 60LL
          : solveRequest.options.timeStep.count();
      const auto effective = selected == weather_routing::RoutingEngine::Corridor
          ? std::clamp<long long>(nominal, 60, 21600)
          : selected == weather_routing::RoutingEngine::Quick2
          ? std::min<long long>(nominal, 21600) : nominal;
      overlay.AppendDiagnosticContext(wxString::Format(
          "\n%s settings: configured nominal step %.0f s; effective nominal step %lld s; local reductions may apply",
          wxGetTranslation(weather_routing::EngineTitle(selected)),
          selectedConfiguration.IsQuick()
              ? selectedConfiguration.EngineSettings.quick.offshoreStepMinutes * 60.0
              : selectedConfiguration.DeltaTime,
          static_cast<long long>(effective)));
    }
    auto solved = solveSingleImplementation(solveRequest, solveEnvironment,
                                            selectedConfiguration);
    weather_routing::UseValidatedSourceReporting(solved);
    return solved;
  };
  auto solveAdaptive = [&](const wr::RoutingRequest& solveRequest,
                           const wr::RoutingEnvironment& solveEnvironment,
                           const RouteMapConfiguration& selectedConfiguration,
                           const weather_routing::native::MethodStop& methodStop = {},
                           const std::function<void()>& onRepair = {}) {
    namespace adaptive = weather_routing::adaptive;
    using weather_routing::RoutingEngine;
    const auto selected = weather_routing::EngineFamily(selectedConfiguration.EngineSettings.engine);
    const bool legacyQuick = selectedConfiguration.EngineSettings.engine == RoutingEngine::QuickOld;
    // Off is the existing computation path, before any new analysis, variant,
    // resource policy, cache inspection or configuration-copy adjustments.
    if (!selectedConfiguration.AutomaticAdaptiveSettings ||
        selectedConfiguration.chart_safety_scout_preview ||
        (selected != RoutingEngine::Original && selected != RoutingEngine::Quick2 &&
         selected != RoutingEngine::Quick))
      return solveSingle(solveRequest, solveEnvironment, selectedConfiguration);
    auto probeConfiguration = selectedConfiguration;
    probeConfiguration.StartTime = ToWx(solveRequest.departure);
    auto probeEnvironment = solveEnvironment;
    probeEnvironment.grib = std::make_shared<AdaptiveWeatherProbe>(overlay, probeConfiguration);
    adaptive::Features features;
    if (selectedConfiguration.shoreline_dataset) {
      AtlasShorelineHints polygons(selectedConfiguration.shoreline_dataset);
      features = adaptive::Characterize(solveRequest, probeEnvironment, polygons);
    } else if (!selectedConfiguration.DetectLand) {
      wr::PolygonBoundaryProvider openWater({});
      features = adaptive::Characterize(solveRequest, probeEnvironment, openWater);
    } else {
      features.directNm = wr::distanceNm(solveRequest.start, solveRequest.destination);
      features.path = {solveRequest.start, solveRequest.destination};
    }
    adaptive::Options options;
    options.engine = selected;
    options.objective = configuration.EngineSettings.engine == RoutingEngine::All && !runningCombination
        ? adaptive::Objective::BestCompleted : adaptive::Objective::FirstAccepted;
    wxString handoffSwitch;
    options.yieldBeforeOffshoreFine = runningCombination && portfolioCombination &&
        selected == RoutingEngine::Original &&
        (coastalComparisonTrial || (quickTrialTrace &&
         (combinationTrial == "yield" || combinationTrial == "yield-wayfinder")));
    options.handoffAfterRepeatedRepair = selected == RoutingEngine::Original &&
        configuration.EngineSettings.engine == RoutingEngine::Auto &&
        (configuration.EngineSettings.SelectedEngines() &
         weather_routing::EngineBit(RoutingEngine::Quick2)) &&
        features.offshore && features.directNm >= 800 &&
        wxGetEnv("WR_QUICK_HANDOFF_PROTOTYPE",&handoffSwitch) && handoffSwitch == "1";
    options.nativeAllowance = selected == RoutingEngine::Quick ? 600000ULL :
        selected == RoutingEngine::Quick2 ? 2000000ULL : solveRequest.limits.maximumGeneratedStates;
    if (runningCombination) {
      options.hardWorkCeiling = solveRequest.limits.maximumGeneratedStates;
      options.nativeAllowance = std::min(options.nativeAllowance, options.hardWorkCeiling);
    }
    options.standardStep = std::chrono::minutes(selectedConfiguration.EngineSettings.quick.offshoreStepMinutes);
    options.standardHeading = selectedConfiguration.EngineSettings.quick.headingStepDegrees;
    const auto available = weather_routing::AvailablePhysicalMemoryMiB();
    options.memory.known = available != 0;
    options.memory.availableMiB = available;
    options.memory.reserveMiB = std::clamp<std::uint64_t>(available / 10, 256, 2048);
    options.memory.sharedCacheMiB = std::max(0, overlay.GribTimelineCacheBudgetMiB()) +
        selectedConfiguration.adaptive_chart_cache_mib + 64;
    options.memory.searchMiB = selected == RoutingEngine::Quick2 ? 128 :
        std::max(1, selectedConfiguration.EngineSettings.FastSettings().memoryBudgetMiB);
    options.availableMemoryMiB = weather_routing::AvailablePhysicalMemoryMiB;
    options.userCancelled = [&overlay, methodStop] {
      return overlay.CancellationFlag()->load(std::memory_order_relaxed) ||
             (methodStop && methodStop->load(std::memory_order_relaxed));
    };
    const bool arrival = selectedConfiguration.TimeMode == RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME;
    if (arrival) {
      const auto spent = selected == RoutingEngine::Quick ? quickGenerated :
          selected == RoutingEngine::Quick2 ? quick2Generated : originalGenerated.load();
      const std::uint64_t ceiling = selected == RoutingEngine::Quick ? 1800000ULL :
          selected == RoutingEngine::Quick2 ? 6000000ULL : 20000000ULL;
      options.nativeAllowance = std::min(options.nativeAllowance, ceiling - std::min(ceiling, spent));
      // Preserve the native per-departure slice and the cross-departure ledger.
      // Numerical adaptation is permitted; spending later departure slices is not.
      options.hardWorkCeiling = options.nativeAllowance;
    }
    auto planned = adaptive::Run(options, solveRequest, features,
        [&](const wr::RoutingRequest& input, const adaptive::Recipe& recipe,
            std::uint64_t allowance, std::uint64_t firstPhase,
            const adaptive::StepSchedule& schedule) {
          if (onRepair && recipe.role == adaptive::Role::ReplayRecovery) onRepair();
          auto bounded = input;
          bounded.limits.maximumGeneratedStates = allowance;
          overlay.AppendDiagnosticContext(wxString::Format(
              "\nAutomatic %s attempt: nominal step %lld s; proposal/state allowance %llu; coastal reductions may apply",
              wxGetTranslation(weather_routing::EngineTitle(selectedConfiguration.EngineSettings.engine)),
              static_cast<long long>((selected == RoutingEngine::Quick
                  ? (recipe.standardStep == wr::Duration{} ? options.standardStep : recipe.standardStep)
                  : input.options.timeStep).count()),
              static_cast<unsigned long long>(allowance)));
          adaptive::AttemptResult out;
          if (selected == RoutingEngine::Original) {
            original_routing::Options limits;
            limits.captureVisualization = true;
            limits.allowCoastalEndpointLeeway = true;
            limits.optimizeTacking = selectedConfiguration.OptimizeTacking;
            limits.recoverRepeatedPrefix = !legacyQuick;
            limits.rejectLocalCrossings = !legacyQuick;
            limits.compareFinalApproaches = !legacyQuick && !arrival &&
                !selectedConfiguration.chart_safety_scout_preview;
            limits.workBoundSearch = runningCombination && combinationWorkBoundRecovery;
            quickTrialOptions(limits);
            out.route = original_routing::Engine{}.route(bounded, solveEnvironment, limits);
            out.quotaUsed = out.route.diagnostics.generatedStates;
            originalGenerated += *out.quotaUsed;
          } else if (selected == RoutingEngine::Quick2) {
            quick2_adaptive::Options limits;
            limits.step = std::clamp(input.options.timeStep, wr::Duration{60}, wr::Duration{21600});
            limits.maximumLayers = 4096;
            limits.maximumProposals = allowance;
            if (combinationQuick2Alternatives)
              limits.countLocalCrossings = weather_routing::native::combination::localCrossings;
            if (!schedule.empty()) limits.localStepCap = [&schedule](wr::GeoPoint p) { return schedule.cap(p); };
            auto searched = quick2_adaptive::Engine{}.route(bounded, solveEnvironment, limits);
            out.quotaUsed = searched.frontier.proposals;
            quick2Generated += *out.quotaUsed;
            out.route = std::move(searched.route);
          } else {
            wr::QuickRoutingOptions limits;
            limits.memoryBudgetMiB = selectedConfiguration.EngineSettings.quick.memoryBudgetMiB;
            limits.offshoreStep = recipe.standardStep == wr::Duration{} ? options.standardStep : recipe.standardStep;
            limits.headingStepDegrees = recipe.standardHeading ? recipe.standardHeading : options.standardHeading;
            limits.maximumGeneratedStates = allowance;
            if (firstPhase) {
              wr::AdaptiveStandardOptions phases;
              phases.memoryBudgetMiB = limits.memoryBudgetMiB;
              phases.offshoreStep = limits.offshoreStep;
              phases.headingStepDegrees = limits.headingStepDegrees;
              phases.maximumGeneratedStates = limits.maximumGeneratedStates;
              phases.initialPhaseAbsoluteStates = firstPhase;
              out.route = wr::AdaptiveStandardEngine{}.route(bounded, solveEnvironment, phases).route;
            } else out.route = wr::QuickRoutingEngine{}.route(bounded, solveEnvironment, limits).route;
            out.quotaUsed = out.route.diagnostics.generatedStates;
            quickGenerated += *out.quotaUsed;
          }
          out.stopCause = adaptive::NativeStopCause(out.route,options.handoffAfterRepeatedRepair);
          return out;
        }, [&](wr::RoutingResult& candidate) {
          return AcceptAdaptiveGeometry(selectedConfiguration, solveRequest, candidate);
        });
    const bool yielded = options.yieldBeforeOffshoreFine &&
        planned.stopReason == "Quick yielded its optional finer offshore search";
    if (yielded)
      overlay.AppendDiagnosticContext("\nQuick yielded its optional finer offshore search to the next enabled engine");
    if (selected == RoutingEngine::Original && !legacyQuick && !arrival && !yielded &&
        (!weather_routing::native::AcceptedRoute(planned.route) ||
         wr::poorTrackProgress(planned.route.legs)) &&
        !solveRequest.cancellation.cancelled() && !planned.attempts.empty()) {
      auto retryRequest = solveRequest;
      const auto& recipe = planned.attempts.back().recipe;
      retryRequest.options.timeStep = recipe.step;
      retryRequest.options.headingStepDegrees = std::min(recipe.heading,
          solveRequest.options.headingStepDegrees);
      original_routing::Options recovery;
      recovery.allowCoastalEndpointLeeway = true;
      recovery.optimizeTacking = selectedConfiguration.OptimizeTacking;
      recovery.workBoundSearch = runningCombination && combinationWorkBoundRecovery;
      quickTrialOptions(recovery);
      configureQuickRecovery(recovery, retryRequest, solveEnvironment, selectedConfiguration);
      planned.route.diagnostics.generatedStates = std::max<std::uint64_t>(
          planned.route.diagnostics.generatedStates, planned.spent);
      const auto used = planned.route.diagnostics.generatedStates;
      planned.route = original_routing::Engine{}.refineDeparture(
          retryRequest, solveEnvironment, recovery, std::move(planned.route));
      originalGenerated += planned.route.diagnostics.generatedStates - used;
      if (planned.route.searchVariant == "vquick-confirmed-contour")
        AcceptAdaptiveGeometry(selectedConfiguration, retryRequest, planned.route);
    }
    const wxString id = wxString::FromUTF8(selectedConfiguration.EngineSettings.EngineId().c_str());
    wxLogMessage("WR_ADAPTIVE_PLAN policy=%u engine=%s objective=%s distance_nm=%.3f estimated_hours=%.3f preflight_ms=%.3f geometry_queries=%u weather_samples=%u allowance=%llu spent=%llu sampled_current_max_mps=%.3f sampled_current_change_mps_per_hour=%.3f current_samples=%u missing_current_samples=%u",
        adaptive::kPolicyRevision, id,
        options.objective == adaptive::Objective::FirstAccepted ? "first_accepted" : "best_completed",
        features.directNm, features.hours, features.milliseconds, features.geometryQueries,
        features.weatherSamples, static_cast<unsigned long long>(planned.allowance),
        static_cast<unsigned long long>(planned.spent), features.currentKnots / 1.9438444924406,
        features.currentChange1h / 1.9438444924406, features.currentSamples, features.currentMissingSamples);
    for (const auto& attempt : planned.attempts)
      wxLogMessage("WR_ADAPTIVE_ATTEMPT engine=%s step_s=%lld request_heading_deg=%.2f standard_step_s=%lld standard_heading_deg=%.2f status=%s accepted=%d became_incumbent=%d quota=%llu elapsed_ms=%.3f",
          id, static_cast<long long>(attempt.recipe.step.count()), attempt.recipe.heading,
          static_cast<long long>((attempt.recipe.standardStep == wr::Duration{} ? options.standardStep : attempt.recipe.standardStep).count()),
          attempt.recipe.standardHeading ? attempt.recipe.standardHeading : options.standardHeading,
          wxString::FromUTF8(wr::toString(attempt.status).c_str()), attempt.accepted, attempt.selected,
          static_cast<unsigned long long>(attempt.quota), attempt.milliseconds);
    if (planned.selected) {
      const auto& chosen = *planned.selected;
      const auto step = selected == RoutingEngine::Quick ?
          (chosen.standardStep == wr::Duration{} ? options.standardStep : chosen.standardStep) : chosen.step;
      const auto heading = selected == RoutingEngine::Quick ?
          (chosen.standardHeading ? chosen.standardHeading : options.standardHeading) : chosen.heading;
      if (selected == RoutingEngine::Quick2)
        overlay.AppendDiagnosticContext(wxString::Format("\nAutomatic settings (%s, policy %u): nominal step %lld s; heading fan managed by Quick2; %lu attempt(s)",
            id, adaptive::kPolicyRevision, static_cast<long long>(step.count()),
            static_cast<unsigned long>(planned.attempts.size())));
      else
        overlay.AppendDiagnosticContext(wxString::Format("\nAutomatic settings (%s, policy %u): nominal step %lld s, heading %.1f degrees; %lu attempt(s)",
            id, adaptive::kPolicyRevision, static_cast<long long>(step.count()), heading,
            static_cast<unsigned long>(planned.attempts.size())));
    }
    if (runningCombination)
      planned.route.diagnostics.generatedStates = std::max(planned.route.diagnostics.generatedStates, planned.spent);
    weather_routing::UseValidatedSourceReporting(planned.route);
    return std::move(planned.route);
  };
  OpenCpnWeatherProvider::CacheDiagnostics sequenceWeatherCache;
  std::mutex sequenceMetadata;
  std::vector<weather_routing::RetainedRouteCandidate> retainedCandidates;
  std::vector<weather_routing::RetainedRouteCandidate> partialCandidates;
  struct PartialContext {
    RouteMapConfiguration configuration;
    wr::RoutingRequest request;
    wr::RoutingEnvironment environment;
    std::shared_ptr<wr::PartialRouteArchive> archive;
  };
  std::vector<PartialContext> partialContexts;
  std::optional<RouteMapConfiguration> recoveryConfiguration;
  // Bounded completion is part of Automatic settings. Manual operation keeps
  // the existing path. The environment switch provides a paired test control.
  wxString completionSwitch;
  const bool quick3Prototype = configuration.AutomaticAdaptiveSettings &&
      (!wxGetEnv("WR_QUICK3_PROTOTYPE", &completionSwitch) || completionSwitch != "0");
  const bool capturePartials = (configuration.EngineSettings.engine == weather_routing::RoutingEngine::All ||
      (quick3Prototype && (configuration.EngineSettings.engine == weather_routing::RoutingEngine::Auto ||
                           combinationRoute))) &&
      configuration.TimeMode != RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME &&
      !configuration.chart_safety_scout_preview;
  // One small payload allowance for the whole All transaction, partitioned
  // between selected engines. Never borrow from a solver's node/work budget.
  const auto partialBytes = static_cast<std::size_t>(std::clamp(
      configuration.EngineSettings.quick.memoryBudgetMiB / 64, 1, 16)) * 1024 * 1024;
  const auto partialEngineCount = std::max(1, std::popcount(configuration.EngineSettings.PreparedEngines()));
  auto solveSelected = [&](const wr::RoutingRequest& solveRequest,
                           const wr::RoutingEnvironment& solveEnvironment,
                           const RouteMapConfiguration& settings,
                           const weather_routing::native::MethodStop& methodStop = {},
                           const std::function<void()>& onRepair = {}) {
    using namespace weather_routing;
    const auto selected = settings.EngineSettings.engine;
    const auto family = EngineFamily(selected);
    if (selected == RoutingEngine::QuickOld) {
      auto original = solveAdaptive(solveRequest, solveEnvironment, settings, methodStop, onRepair);
      original.engineIdentity = settings.EngineSettings.EngineId();
      return original;
    }
    if (family != selected) {
      auto originalSettings = settings;
      originalSettings.EngineSettings.engine = family;
      auto original = solveAdaptive(solveRequest, solveEnvironment, originalSettings,
                                    methodStop, onRepair);
      original.engineIdentity = settings.EngineSettings.EngineId();
      return original;
    }

    auto regular = solveAdaptive(solveRequest, solveEnvironment, settings, methodStop, onRepair);
    if (selected == RoutingEngine::Quick)
      return RefineStandardCoastal(overlay, settings, solveRequest,
                                   solveEnvironment, std::move(regular));
    if (regular.searchVariant == "coastal-professional-incumbent" ||
        (runningCombination && weather_routing::native::AcceptedRoute(regular)) ||
        !HasCoastalRecovery(selected) || settings.chart_safety_scout_preview ||
        settings.TimeMode == RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME ||
        !settings.DetectLand || !settings.shoreline_dataset ||
        solveRequest.cancellation.cancelled())
      return regular;

    const auto title = wxGetTranslation(weather_routing::EngineTitle(selected));
    overlay.SetModernNativeProgress({wr::RoutingProgressStage::Preflight},
                                    overlay.ModernProgressGeneration(), title);
    const auto coast = std::make_shared<meridian_routing::ShorelineHints>(
        settings.shoreline_dataset);
    auto guidedRequest = solveRequest;
    // Quick2 can reach the final channel just as the coastal timer expires
    // on a loaded host. When still seeking an arrival, use the existing
    // work-bounded recovery and keep the caller's cancellation token.
    const bool recoverQuick2 = selected == RoutingEngine::Quick2 &&
        !weather_routing::native::AcceptedRoute(regular);
    if (runningCombination) {
      auto& allowance = guidedRequest.limits.maximumGeneratedStates;
      allowance -= std::min(allowance, regular.diagnostics.generatedStates);
      if (!allowance) return regular;
    } else if (!recoverQuick2) {
      guidedRequest.cancellation = solveRequest.cancellation.bounded(
          std::chrono::steady_clock::now() + std::chrono::seconds{90}, {});
    }
    guidedRequest.departureGuide =
        corridor_routing::BuildDepartureGuide(guidedRequest, coast.get());
    if (!guidedRequest.departureGuide &&
        (weather_routing::native::AcceptedRoute(regular) ||
         !corridor_routing::BlockedCoastalDeparture(guidedRequest, coast.get())))
      return regular;
    if (onRepair && !weather_routing::native::AcceptedRoute(regular)) onRepair();
    if (selected != weather_routing::RoutingEngine::Atlas) {
      guidedRequest.options.timeStep = std::clamp(
          guidedRequest.options.timeStep, wr::Duration{900}, wr::Duration{3600});
    }
    guidedRequest.progress =
        [&overlay, generation = overlay.ModernProgressGeneration(), title](const auto& progress) {
          overlay.SetModernNativeProgress(progress, generation, title);
        };
    auto coastal = corridor_routing::CoastalIncumbent(
        guidedRequest, solveEnvironment, coast, runningCombination,
        recoverQuick2 || (runningCombination && combinationWorkBoundRecovery));
    const bool coastalAccepted = AcceptAdaptiveGeometry(settings, guidedRequest, coastal);
    if (runningCombination)
      for (const auto& reason : coastal.diagnostics.stageStopReasons)
        if (reason.starts_with("Corridor wall-clock stop:"))
          overlay.AppendDiagnosticContext("\n" + wxString::FromUTF8(reason.c_str()));
    auto guided = std::move(coastal);
    if (selected != weather_routing::RoutingEngine::Quick2 &&
        !guidedRequest.cancellation.cancelled()) {
      // Preserve the validated sailing candidate if refinement exhausts
      // its time or its own search allowance.
      auto refinement = guidedRequest;
      if (coastalAccepted)
        refinement.cancellation = guidedRequest.cancellation.bounded(
            std::chrono::steady_clock::now() + std::chrono::seconds{12}, {});
      auto refined = solveSingleImplementation(
          refinement, solveEnvironment, settings, coastalAccepted ? &guided : nullptr);
      const auto refinedStatus = wr::toString(refined.status);
      if (AcceptAdaptiveGeometry(settings, guidedRequest, refined) &&
          corridor_routing::PreferGuidedDeparture(refined, guided)) {
        guided = std::move(refined);
      } else if (!coastalAccepted) {
        guided = std::move(refined);
      } else {
        guided.diagnostics.stageStopReasons.push_back(
            "Kept the coastal " + guided.engineIdentity +
            " incumbent after refinement (" + refinedStatus + ")");
      }
    }
    AcceptAdaptiveGeometry(settings, solveRequest, regular);
    const bool improved = !solveRequest.cancellation.cancelled() &&
        corridor_routing::PreferGuidedDeparture(guided, regular);
    const auto choice = improved ? _("selected")
        : weather_routing::native::AcceptedRoute(regular)
            ? _("kept a validated route") : _("ended without a validated route");
    overlay.AppendDiagnosticContext(wxString::Format(
        "\n%s coastal search %s. Original engine %s. Coastal attempt %s (%s). Generated states %llu / %llu.",
        title, choice,
        wxString::FromUTF8(wr::toString(regular.status).c_str()),
        wxString::FromUTF8(wr::toString(guided.status).c_str()),
        wxString::FromUTF8(guided.engineIdentity.c_str()),
        static_cast<unsigned long long>(regular.diagnostics.generatedStates),
        static_cast<unsigned long long>(guided.diagnostics.generatedStates)));
    if (!improved) {
      if (runningCombination)
        regular.diagnostics.generatedStates += guided.diagnostics.generatedStates;
      return regular;
    }
    if (runningCombination)
      guided.diagnostics.generatedStates += regular.diagnostics.generatedStates;
    guided.engineIdentity = settings.EngineSettings.EngineId();
    if (guided.searchVariant != "coastal-quick2-incumbent" &&
        guided.searchVariant != "coastal-corridor-incumbent")
      guided.searchVariant = "connected-water-departure";
    weather_routing::UseValidatedSourceReporting(guided);
    return guided;
  };
  std::shared_ptr<OpenCpnSharedWeatherCache> portfolioWeather;
  OpenCpnSharedWeatherCache::TimeBuckets offshoreBuckets;
  auto solve = [&](const wr::RoutingRequest& solveRequest,
                   const wr::RoutingEnvironment& solveEnvironment) {
    if (!weather_routing::IsCombinedEngine(configuration.EngineSettings.engine))
      return solveSelected(solveRequest, solveEnvironment, configuration);
    using namespace weather_routing::native;
    using weather_routing::RoutingEngine;
    // Sharing is limited to the methods for this one departure/service
    // snapshot. Independent departure and arrival probes get a fresh family.
    auto methodWeather = SharedWeatherCacheFor(configuration,overlay.AdditionalCalculationHelpersEnabled());
    if (showEngineResults && combinationRoute && configuration.UseGrib &&
        configuration.AutomaticAdaptiveSettings &&
        configuration.EngineSettings.engine != RoutingEngine::All)
      portfolioWeather = methodWeather;
    const auto routeThread = std::this_thread::get_id();
    std::uint64_t combinationPreviewPhase = 0;
    using Refinement = combination::Policy::Refinement;
    auto combinationRefinement = Refinement::Standard;
    bool hasCombinationArrival = false;
    auto runAttempt = [&](SequenceEngine selectedEngine, const MethodStop& methodStop = {},
                          const std::function<void()>& onRepair = {},
                          std::uint64_t workLimit = 0,
                          std::span<const wr::RouteLeg> prefix = {}, bool trackComparison = false) {
      if (std::this_thread::get_id() != routeThread) {
        ConstraintChecker::ResetSegmentSafetyDiagnostics(useChartSafety, enforceChartSafety);
        ConstraintChecker::SetSegmentSafetyDiagnosticContext(wxString::Format(
            "parallel method route=\"%s to %s\"", configuration.Start, configuration.End));
      }
      auto candidateConfiguration =
          weather_routing::native::ConfigurationForSequenceEngine(
              configuration, selectedEngine);
      const bool alternative = selectedEngine == SequenceEngine::Alternative;
      candidateConfiguration.StartTime = ToWx(solveRequest.departure);
      wr::RoutingResult candidateResult;
      std::uint64_t previewPhase = 0;
      const wxString title = wxGetTranslation(wxString::FromUTF8(
          weather_routing::native::SequenceEngineTitle(selectedEngine)));
      const auto attemptStarted = std::chrono::steady_clock::now();
      try {
        if (candidateConfiguration.DetectLand) {
          const int resolution =
              candidateConfiguration.EffectiveShorelineResolution();
          candidateConfiguration.shoreline_dataset =
              configuration.chart_safety_scout_preview
                  ? configuration.shoreline_dataset
                  : configuration.engine_shorelines.at(resolution);
          if (!candidateConfiguration.shoreline_dataset) {
            candidateResult.status =
                wr::RoutingStatus::InvalidVesselConfiguration;
            candidateResult.message =
                configuration.engine_shoreline_errors.at(resolution)
                    .ToStdString();
            if (candidateResult.message.empty())
              candidateResult.message =
                  "Selected shoreline snapshot was not prepared";
            if (showEngineResults)
              overlay.RecordEngineOutcome(title, candidateResult, 0, progressGeneration);
            return candidateResult;
          }
        }
        auto candidateWeather = std::make_shared<OpenCpnWeatherProvider>(
            overlay, candidateConfiguration, methodStop, methodWeather);
        auto candidateLand = std::make_shared<OpenCpnLandProvider>(
            overlay, candidateConfiguration, methodStop);
        auto candidatePerformance =
            std::make_shared<OpenCpnPerformanceModel>(candidateConfiguration);
        wr::RoutingEnvironment candidateEnvironment;
        candidateEnvironment.grib = candidateWeather;
        candidateEnvironment.landAndBoundaries = candidateLand;
        candidateEnvironment.performance = candidatePerformance;
        candidateEnvironment.memberIdentity = "OpenCPN native deterministic";
        EnableStepWorkers(overlay, candidateConfiguration, methodStop, candidateEnvironment, candidateWeather->SharedCache());
        auto candidateRequest = BuildRequest(overlay, candidateConfiguration);
        previewPhase = candidateRequest.previewPhase;
        if (runningCombination) combinationPreviewPhase = previewPhase;
        if (workLimit) {
          candidateRequest.limits.maximumGeneratedStates = std::min(
              candidateRequest.limits.maximumGeneratedStates, workLimit);
        }
        candidateRequest.departure = solveRequest.departure;
        candidateRequest.passageDurationLimit = solveRequest.passageDurationLimit;
        if (methodStop)
          candidateRequest.cancellation = solveRequest.cancellation.bounded(
              MethodClock::time_point::max(), methodStop);
        if (capturePartials &&
            (!runningCombination || (!hasCombinationArrival &&
             (selectedEngine == SequenceEngine::Original || selectedEngine == SequenceEngine::Quick2)))) {
          try {
          auto archive = std::make_shared<wr::PartialRouteArchive>(candidateRequest.start,
              candidateRequest.destination, candidateRequest.departure,
              candidateRequest.limits.maximumRouteDuration, partialBytes / partialEngineCount,16,
              (configuration.EngineSettings.engine == weather_routing::RoutingEngine::Auto ||
               runningCombination) ? 40.0 : std::numeric_limits<double>::infinity());
          auto replayRequest = candidateRequest;
          replayRequest.progress = {}; replayRequest.preview = {}; replayRequest.previewWanted = {};
          // Only recovery needs live providers. Failed All partial reporting
          // recreates its own providers later, as before.
          auto recoveryEnvironment = quick3Prototype &&
              (selectedEngine == SequenceEngine::Original || selectedEngine == SequenceEngine::Quick2)
              ? candidateEnvironment : wr::RoutingEnvironment{};
          std::lock_guard<std::mutex> lock(sequenceMetadata);
          partialContexts.push_back({candidateConfiguration, std::move(replayRequest),
              std::move(recoveryEnvironment), archive});
          candidateRequest.partials = std::move(archive);
          } catch (const std::bad_alloc&) {
            wxLogMessage("WR_PARTIAL_CAPTURE unavailable: memory pressure; search continues unchanged");
          }
        }
        candidateRequest.progress =
            [&overlay, title, generation = overlay.ModernProgressGeneration()](
                const wr::RoutingProgressUpdate& progress) {
              overlay.SetModernNativeProgress(progress, generation, title);
            };
        if (runningCombination && workLimit && hasCombinationArrival && !trackComparison &&
            selectedEngine == SequenceEngine::Quick2) {
          wr::RoutingResult guided;
          guided.status = wr::RoutingStatus::SearchIncomplete;
          guided.message = "No connected-water departure guide available";
          if (candidateConfiguration.DetectLand && candidateConfiguration.shoreline_dataset &&
              !candidateRequest.cancellation.cancelled()) {
            const auto coast = std::make_shared<meridian_routing::ShorelineHints>(
                candidateConfiguration.shoreline_dataset);
            candidateRequest.departureGuide =
                corridor_routing::BuildDepartureGuide(candidateRequest, coast.get());
            if (candidateRequest.departureGuide)
              guided = corridor_routing::CoastalIncumbent(
                  candidateRequest, candidateEnvironment, coast, true, true);
          }
          candidateResult = std::move(guided);
        } else if (workLimit && hasCombinationArrival && !trackComparison &&
            combinationRefinement == Refinement::FinerQuick) {
          candidateResult = combination::RefineQuick(
              candidateRequest, candidateEnvironment, candidateConfiguration.OptimizeTacking,
              combinationWorkBoundRecovery);
        } else if (workLimit && hasCombinationArrival && !trackComparison &&
                   combinationRefinement == Refinement::AlternativeOffshore) {
          candidateResult = combination::RefineAlternative(candidateRequest, candidateEnvironment);
        } else if (workLimit && selectedEngine == SequenceEngine::Corridor) {
          auto options = corridorOptions(candidateConfiguration, false);
          options.recoverPassage = true;
          options.workBoundRecovery = true;
          candidateResult = corridor_routing::search(candidateRequest, candidateEnvironment, options).route;
        } else if (workLimit && selectedEngine == SequenceEngine::Quick) {
          wr::QuickRoutingOptions options;
          options.memoryBudgetMiB = std::min(128, candidateConfiguration.EngineSettings.quick.memoryBudgetMiB);
          options.headingStepDegrees = 10.;
          options.offshoreStep = std::chrono::hours{
              wr::distanceNm(candidateRequest.start, candidateRequest.destination) >= 300. ? 3 : 1};
          options.maximumGeneratedStates = candidateRequest.limits.maximumGeneratedStates;
          options.refinementPrefix = prefix;
          candidateResult = wr::QuickRoutingEngine{}.route(candidateRequest, candidateEnvironment, options).route;
        } else if (workLimit && selectedEngine != SequenceEngine::Quick2) {
          candidateResult = solveAdaptive(candidateRequest, candidateEnvironment,
                                          candidateConfiguration, methodStop, onRepair);
        } else if (alternative) {
          candidateResult = alternativeSearch(candidateRequest, candidateEnvironment, candidateConfiguration);
        } else {
          candidateResult = solveSelected(candidateRequest, candidateEnvironment,
                                          candidateConfiguration, methodStop, onRepair);
        }
        weather_routing::UseValidatedSourceReporting(candidateResult);
        {
        std::lock_guard<std::mutex> lock(sequenceMetadata);
        const auto cache = candidateWeather->cacheDiagnostics();
        sequenceWeatherCache.calls += cache.calls;
        sequenceWeatherCache.immediateHits += cache.immediateHits;
        sequenceWeatherCache.localHits += cache.localHits;
        sequenceWeatherCache.sharedHits += cache.sharedHits;
        sequenceWeatherCache.misses += cache.misses;
        sequenceWeatherCache.waits += cache.waits;
        sequenceWeatherCache.interpolationMicroseconds +=
            cache.interpolationMicroseconds;
        }
        // Check the delivered plotting chords before selecting a winner,
        // so a host rejection can fall back to another candidate.
        AcceptAdaptiveGeometry(candidateConfiguration, candidateRequest, candidateResult);
      } catch (const std::bad_alloc&) {
        throw;
      } catch (const std::exception& exception) {
        candidateResult.status = wr::RoutingStatus::InternalError;
        candidateResult.message = exception.what();
      }
        if (showEngineResults && !runningCombination) {
        candidateResult.engineIdentity = SequenceEngineId(selectedEngine);
        if (!solveRequest.cancellation.cancelled() && AcceptedRoute(candidateResult))
          overlay.PublishCandidate(
              weather_routing::RetainRouteCandidate(candidateResult, candidateConfiguration));
        overlay.RecordEngineOutcome(title, candidateResult, previewPhase, progressGeneration);
      }
      wxLogMessage(
          "WR_ENGINE_ATTEMPT mode=%s engine=%s status=%s validated=%d "
          "elapsed_ms=%lld passage_s=%lld",
          wxString::FromUTF8(configuration.EngineSettings.EngineId().c_str()),
          title,
          wxString::FromUTF8(wr::toString(candidateResult.status).c_str()),
          candidateResult.validation.passed ? 1 : 0,
          static_cast<long long>(
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - attemptStarted)
                  .count()),
          static_cast<long long>(candidateResult.metrics.elapsed.count()));
      return candidateResult;
    };
    const auto recoverQuick3 = [&]() -> std::optional<wr::RoutingResult> {
      if (!quick3Prototype) return {};
      std::vector<PartialContext> recoveryContexts;
      {
        std::lock_guard<std::mutex> lock(sequenceMetadata);
        for (const auto& saved : partialContexts)
          if (saved.configuration.IsOriginal() ||
              saved.configuration.EngineSettings.engine == weather_routing::RoutingEngine::Quick2)
            recoveryContexts.push_back(saved);
      }
      std::stable_sort(recoveryContexts.begin(), recoveryContexts.end(),
          [](const auto& a, const auto& b) {
            return a.configuration.IsOriginal() && !b.configuration.IsOriginal();
          });
      std::vector<const wr::PartialRouteArchive::Entry*> traces;
      const PartialContext* context = nullptr;
      for (const auto& saved : recoveryContexts) {
        context = &saved;
        for (const auto& entry : saved.archive->entries())
          if (entry.seed.remainingNm <= 40) traces.push_back(&entry);
      }
      if (!context || traces.empty()) return {};
      recoveryConfiguration = context->configuration;
      auto options = weather_routing::QuickCompletionOptions{};
      const auto c = context->configuration;
      options.deliveredLegAllowed = [c](const wr::RouteLeg& leg) {
        if (!c.DetectLand) return true;
        auto segment = c; segment.time = ToWx(leg.startTime);
        wxString reason;
        return ConstraintChecker::CheckFinalRouteLandConstraint(segment,
            leg.start.latitude,leg.start.longitude,leg.end.latitude,leg.end.longitude,
            wr::initialBearingDegrees(leg.start,leg.end),&reason,
            leg.coastalDepartureEgress,
            wr::distanceNm(leg.end,{c.EndLat,c.EndLon}) <= 1e-6);
      };
      auto recoveryRequest = context->request;
      const auto generation = overlay.ModernProgressGeneration();
      recoveryRequest.progress = [&overlay,generation](const wr::RoutingProgressUpdate& update) {
        overlay.SetModernNativeProgress(update,generation,_("Quick3 recovery"));
      };
      recoveryRequest.progress({wr::RoutingProgressStage::ReverseRecovery,0,
          static_cast<unsigned>(options.maximumSeeds),0,0,0,traces.front()->seed.remainingNm,100});
      auto recovered = weather_routing::CompleteQuickPrefixes(
          recoveryRequest,context->environment,traces,options);
      if (runningCombination)
        AcceptAdaptiveGeometry(context->configuration, recoveryRequest, recovered.route);
      if (showEngineResults && !runningCombination)
        overlay.RecordEngineOutcome(_("Quick3 recovery"), recovered.route,
                                    0, progressGeneration);
      wxLogMessage("WR_QUICK3_SUMMARY traces=%u rejected_prefixes=%u seeds=%u motion_calls=%llu replayed=%u allowance_reached=%d elapsed_ms=%.3f accepted=%d",
          recovered.tracesExamined,recovered.prefixesRejected,recovered.seedsTried,
          (unsigned long long)recovered.motionCalls,recovered.candidatesReplayed,
          recovered.allowanceReached?1:0,recovered.milliseconds,
          weather_routing::native::AcceptedRoute(recovered.route)?1:0);
      return std::move(recovered.route);
    };
    const auto runCombination = [&]() {
      combination::Policy policy;
      std::ofstream trace;
      if (portfolioCombination) {
        policy.enabled = weather_routing::kCombinationEngines;
        policy.remainingEngines = configuration.EngineSettings.SelectedEngines();
        policy.continueAuto = combinationFirstAuto;
        policy.allowIndependentFallbacks = combinationFirstAuto;
        policy.refineDifficultOnly = true;
        policy.recovery = combination::Policy::Recovery::Coastal;
        policy.coastalAllowance = combination::Policy::CoastalAllowance::ShareStandard;
        if (capturePartials) policy.recoverFast = recoverQuick3;
        if (coastalComparisonTrial) {
          policy.dedicatedWayfinderHandoff = true;
          policy.quick2AllowanceAfterQuickExhaustion = 2000000;
          policy.compareCoastalDeparture =
              configuration.TimeMode != RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME;
          if (policy.compareCoastalDeparture)
            policy.preferGuidedDeparture = corridor_routing::PreferGuidedDeparture;
        }
      }
      if (wxGetEnv("WR_HEADLESS_ROUTE_TEST", nullptr)) {
        wxString value;
        if (wxGetEnv("WR_LAB_COMBINATION_REFINEMENT", &value)) {
          policy.wayfinderRefinesQuick = value == "wayfinder";
          policy.retryExhaustedQuick = value == "quick-capacity";
          if (value == "quick-fine") policy.refinement = Refinement::FinerQuick;
          if (value == "alternative-offshore") policy.refinement = Refinement::AlternativeOffshore;
        }
        if (combinationFirstAuto && wxGetEnv("WR_LAB_COMBINATION_AUTO_TRIAL", &value)) {
          if (value == "yield-wayfinder") policy.dedicatedWayfinderHandoff = true;
          if (value == "coast-first") policy.prioritizeCoastalCorridor = true;
          if (value == "guided" || value == "guided-reserve")
            policy.preferGuidedDeparture = corridor_routing::PreferGuidedDeparture;
          if (value == "guided-reserve") policy.useStandardForGuidedDeparture = true;
          if (value == "standard-refine" || value == "fine" || value == "alternative")
            policy.refineDifficultOnly = false;
          if (value == "fine") policy.refinement = Refinement::FinerQuick;
          if (value == "alternative") policy.refinement = Refinement::AlternativeOffshore;
        }
        if (wxGetEnv("WR_LAB_COMBINATION_COASTAL_RECOVERY", &value)) {
          if (value == "crossings") policy.recovery = combination::Policy::Recovery::Crossings;
          if (value == "coastal" || value == "shared" || value == "extra" ||
              value == "reallocated" || value == "expanded")
            policy.recovery = combination::Policy::Recovery::Coastal;
          if (value == "shared")
            policy.coastalAllowance = combination::Policy::CoastalAllowance::ShareStandard;
          if (value == "extra")
            policy.coastalAllowance = combination::Policy::CoastalAllowance::AddWork;
          if (value == "reallocated")
            policy.coastalAllowance = combination::Policy::CoastalAllowance::ReallocateRecovery;
          if (value == "expanded")
            policy.coastalAllowance = combination::Policy::CoastalAllowance::ExpandRecovery;
        }
        policy.offshoreWayfinderFirst = wxGetEnv("WR_LAB_COMBINATION_OFFSHORE_FIRST", &value) && value == "1";
        unsigned long long refinementWork{};
        if (wxGetEnv("WR_LAB_COMBINATION_REFINEMENT_WORK", &value) &&
            value.ToULongLong(&refinementWork))
          policy.refinementWorkOverride = refinementWork;
        if (wxGetEnv("WR_LAB_COMBINATION_EVENTS", &value))
          trace.open(value.ToStdString(), std::ios::app);
      }
      const auto offshore = [&] {
        return wr::distanceNm(solveRequest.start, solveRequest.destination) > 450. &&
            (!solveEnvironment.landAndBoundaries || !solveEnvironment.landAndBoundaries->segmentForbidden(
              solveRequest.start, solveRequest.destination, solveRequest.constraints.landSafetyMarginNm));
      };
      policy.obstructedCoast = [&] {
        if (!configuration.DetectLand || !configuration.shoreline_dataset) return false;
        // The host validation provider reports a margin predicate, not
        // geographic clearance. Use the shoreline snapshot for dispatch.
        const meridian_routing::ShorelineHints shoreline(configuration.shoreline_dataset);
        return combination::ObstructedCoast(solveRequest, &shoreline);
      };
      struct StopRefinementIndicator {
        RouteMapOverlay& overlay;
        bool& active;
        ~StopRefinementIndicator() {
          overlay.SetExploringMethods(false);
          active = false;
        }
      } indicator{overlay, runningCombination};
      runningCombination = true;
      combinationRefinement = policy.refinement;
      return combination::Search(solveRequest, policy, offshore,
          [&](SequenceEngine method, std::uint64_t allowance, std::span<const wr::RouteLeg> prefix,
              bool trackComparison) {
            combinationPreviewPhase = 0;
            return runAttempt(method, hasCombinationArrival ? overlay.ComfortStopFlag() : MethodStop{},
                              {}, allowance, prefix, trackComparison);
          }, [&](SequenceEngine method, const char* stage, const wr::RoutingResult& candidate,
                 std::uint64_t allowance, std::size_t prefixLegs, unsigned crossings, bool better,
                 const std::string& auditLine) {
            const bool recovered = candidate.engineIdentity == "quick3";
            const auto title = recovered ? _("Quick3 recovery") :
                wxGetTranslation(wxString::FromUTF8(SequenceEngineTitle(method)));
            hasCombinationArrival |= better;
            if (showEngineResults) {
              overlay.RecordEngineOutcome(title, candidate, combinationPreviewPhase, progressGeneration);
              if (better) {
                auto settings = recovered && recoveryConfiguration ? *recoveryConfiguration :
                    ConfigurationForSequenceEngine(configuration, method);
                settings.StartTime = ToWx(solveRequest.departure);
                if (settings.DetectLand) {
                  const auto resolution = settings.EffectiveShorelineResolution();
                  settings.shoreline_dataset = configuration.engine_shorelines.at(resolution);
                  settings.shoreline_description = configuration.engine_shoreline_descriptions.at(resolution);
                }
                retainedCandidates.push_back(overlay.PublishCandidate(
                    weather_routing::RetainRouteCandidate(candidate, settings)));
                overlay.SetExploringMethods(true);
              }
            }
            overlay.AppendDiagnosticContext(wxString::Format("\nCombination %s (%s): %s. %s",
                wxString::FromUTF8(stage), title, wxString::FromUTF8(candidate.message.c_str()),
                wxString::FromUTF8(auditLine.c_str())));
            if (!trace.is_open() || !trace) return;
            Json::Value item;
            item["stage"] = stage;
            item["method"] = recovered ? "Quick3 recovery" : SequenceEngineTitle(method);
            item["status"] = wr::toString(candidate.status);
            item["accepted"] = AcceptedRoute(candidate);
            item["published"] = better && showEngineResults;
            item["message"] = candidate.message;
            item["generated"] = Json::UInt64(candidate.diagnostics.generatedStates);
            item["work_limit"] = Json::UInt64(allowance);
            item["prefix_legs"] = Json::UInt64(prefixLegs);
            item["local_crossings"] = Json::UInt64(crossings);
            for (const auto& reason : candidate.diagnostics.stageStopReasons) {
              if (reason.starts_with("Corridor wall-clock stop:"))
                item["corridor_clock_stops"].append(reason);
              if (reason.starts_with("Quick2 rejected candidate with "))
                item["quick2_crossing_rejections"].append(reason);
            }
            item["timestamp_unix_s"] = std::chrono::duration<double>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            if (AcceptedRoute(candidate)) {
              item["passage_s"] = Json::Int64((candidate.legs.back().endTime - solveRequest.departure).count());
              const auto append = [&](wr::GeoPoint point) {
                Json::Value row;
                row.append(point.latitude);
                row.append(point.longitude);
                item["track"].append(std::move(row));
              };
              append(candidate.legs.front().start);
              for (const auto& leg : candidate.legs) append(leg.end);
            }
            if (std::isfinite(candidate.diagnostics.closestApproachNm))
              item["closest_nm"] = candidate.diagnostics.closestApproachNm;
            trace << Json::FastWriter{}.write(item);
            trace.flush();
          });
    };
    const auto mode = configuration.EngineSettings.engine;
    if (combinationRoute && mode != RoutingEngine::All &&
        !configuration.chart_safety_scout_preview)
      return runCombination();
    // A prewarm scout is only a geometry probe, not the All comparison itself.
    if (configuration.chart_safety_scout_preview) {
      for (const auto engine : kMethodOrder) {
        if (!(configuration.EngineSettings.SelectedEngines() &
              weather_routing::EngineBit(weather_routing::native::SequenceRoutingEngine(engine))))
          continue;
        const auto scout = engine == SequenceEngine::Combination ? SequenceEngine::Original : engine;
        auto candidate = runAttempt(scout);
        candidate.engineIdentity = weather_routing::native::SequenceEngineId(scout);
        return candidate;
      }
      wr::RoutingResult empty;
      empty.status = wr::RoutingStatus::InvalidVesselConfiguration;
      empty.message = "Select at least one routing engine in Advanced";
      return empty;
    }
    const unsigned selectedMethods = configuration.EngineSettings.SelectedEngines();
    const unsigned methodLimit = configuration.TimeMode == RouteMapConfiguration::ROUTE_BY_DEPARTURE_TIME
        ? overlay.ParallelMethodLimit() : 0;
    AutoFastResults fast;
    std::optional<ParallelAllMethods> comparison;
    if (methodLimit >= 2 && mode == RoutingEngine::All && !combinationRoute) {
      comparison.emplace(selectedMethods, methodLimit, runAttempt,
          [&] { return overlay.TryAdmitMethodWorker(); },
          [&] { overlay.NotifyDataWaiters(); }, solveRequest.cancellation);
      wxLogMessage("WR_PARALLEL_ALL workers=%zu", comparison->LaneCount());
    }
    const unsigned fastPair = EngineBit(RoutingEngine::Original) |
                                  EngineBit(RoutingEngine::Quick2);
    if (methodLimit >= 2 && mode == RoutingEngine::Auto &&
        (selectedMethods & fastPair) == fastPair &&
        !(selectedMethods & EngineBit(RoutingEngine::Wayfinder))) {
      if (auto slot = overlay.TryAdmitMethodWorker()) {
        struct StopComparing {
          RouteMapOverlay& overlay;
          ~StopComparing() { overlay.SetExploringMethods(false); }
        } stopComparing{overlay};
        fast = RunStaggeredFastMethods(runAttempt, std::move(*slot),
            solveRequest.cancellation, *overlay.ComfortStopFlag(),
            [&] { overlay.NotifyDataWaiters(); },
            [&](const wr::RoutingResult& accepted) {
              wxLogMessage("WR_PARALLEL_AUTO route_available legs=%zu", accepted.legs.size());
              overlay.SetExploringMethods(true);
            });
        wxLogMessage("WR_PARALLEL_AUTO quick2_started=%d", fast.competed());
      }
    }
    auto takeAttempt = [&](SequenceEngine engine) {
      if (engine == SequenceEngine::Combination) return runCombination();
      if (comparison) return comparison->Take(engine);
      if (engine == SequenceEngine::Original && fast.quick) return std::move(*fast.quick);
      if (engine == SequenceEngine::Quick2 && fast.quick2) return std::move(*fast.quick2);
      return runAttempt(engine);
    };
    return weather_routing::native::RunRoutingEngineSequence(
        configuration.EngineSettings.engine, solveRequest.cancellation,
        takeAttempt, [&](SequenceEngine engine, const wr::RoutingResult& accepted) {
          // Arrival-planning probes are internal evaluations, not a collection
          // of interchangeable deadline-valid results. Retain its winner only.
          if (configuration.TimeMode == RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME)
            return;
          if (engine == SequenceEngine::Combination && showEngineResults) return;
          auto candidateConfiguration =
              accepted.engineIdentity == "quick3" && recoveryConfiguration
                  ? *recoveryConfiguration
                  : weather_routing::native::ConfigurationForSequenceEngine(configuration, engine);
          if (engine == SequenceEngine::Combination && accepted.engineIdentity != "quick3")
            candidateConfiguration.EngineSettings.SetEngineId(accepted.engineIdentity);
          candidateConfiguration.StartTime = ToWx(solveRequest.departure);
          if (candidateConfiguration.DetectLand) {
            const int resolution = candidateConfiguration.EffectiveShorelineResolution();
            candidateConfiguration.shoreline_dataset = configuration.engine_shorelines.at(resolution);
            candidateConfiguration.shoreline_description = configuration.engine_shoreline_descriptions.at(resolution);
          }
          auto retained = weather_routing::RetainRouteCandidate(accepted, candidateConfiguration);
          retainedCandidates.push_back(showEngineResults
              ? overlay.PublishCandidate(std::move(retained)) : std::move(retained));
        }, selectedMethods, combinationRoute
            ? std::function<std::optional<wr::RoutingResult>()>{} : recoverQuick3,
        fast.competed(), [&](SequenceEngine engine) -> std::optional<double> {
          if (comparison) return comparison->Seconds(engine);
          if (engine == SequenceEngine::Original && fast.quick) return fast.seconds[0];
          if (engine == SequenceEngine::Quick2 && fast.quick2) return fast.seconds[1];
          return {};
        });
  };
  OpenCpnWeatherProvider::CacheDiagnostics arrivalWeatherCache;
  std::optional<wr::ArrivalPlanningResult> arrivalPlan;
  // A chart-safety scout is one deliberately coarse geometry probe used only
  // to prewarm immutable chart masks.  Do not recursively run the complete
  // arrival-time departure search for that probe; the authoritative route
  // below performs arrival planning with full-quality forward validation.
  const bool planArrival =
      configuration.TimeMode == RouteMapConfiguration::ROUTE_BY_ARRIVAL_TIME &&
      !configuration.chart_safety_scout_preview;
  if (planArrival) {
    if (!configuration.PlannedArrivalTime.IsValid()) {
      error = _("Invalid planned arrival time");
      return false;
    }
    wr::ArrivalPlanningOptions options;
    options.plannedArrival = ToNative(configuration.PlannedArrivalTime);
    if (configuration.StartType ==
        RouteMapConfiguration::START_FROM_BOAT)
      options.earliestAllowedDeparture = ToNative(wxDateTime::Now());
    options.safetyMargin = wr::Duration{
        std::max(0, configuration.ArrivalSafetyMarginMinutes) * 60LL};
    options.searchHorizon = wr::Duration{
        std::max(1, configuration.ArrivalSearchHorizonMinutes) * 60LL};
    options.initialSearchStep = wr::Duration{
        std::max(1, configuration.DepartureTimeOptimizationStepMinutes) *
        60LL};
    options.refinementStep =
        std::max(wr::Duration{60},
                 std::min(wr::Duration{15 * 60},
                          options.initialSearchStep / 4));
    options.arrivalTolerance = wr::Duration{60};
    const int effort = weather_routing::NormalizeRoutingEffortPercent(
        configuration.RoutingEffortPercent);
    options.maximumRouteEvaluations = configuration.IsFastEngine() ? 6U :
        effort >= 400 ? 32U : effort >= 200 ? 24U : effort >= 150 ? 20U : 16U;
    options.retainOnlyBestResult = configuration.IsFastEngine();
    wxString headlessMaximumEvaluations;
    wxString headlessMode;
    const bool headless =
        wxGetEnv("WR_HEADLESS_ROUTE_TEST", &headlessMode) ||
        wxGetEnv("WR_HEADLESS_SCENARIO", &headlessMode);
    if (headless &&
        wxGetEnv("WR_HEADLESS_ARRIVAL_MAX_EVALUATIONS",
                 &headlessMaximumEvaluations)) {
      long requested = 0;
      if (headlessMaximumEvaluations.ToLong(&requested))
        options.maximumRouteEvaluations = static_cast<unsigned>(
            std::max(1L, std::min(64L, requested)));
    }
    options.nominalPassageSpeedKnots =
        configuration.UseMotor && configuration.MotorSpeed > 0.0
            ? std::max(3.0, configuration.MotorSpeed)
            : 5.0;
    wr::ArrivalPlanner planner;
    arrivalPlan = planner.plan(
        request, options, [&](wr::TimePoint departure) {
          wr::RoutingRequest candidate = request;
          candidate.departure = departure;
          // A departure probe is a complete authoritative route transaction.
          // Do not let provider cache history or any mutable service state
          // leak from one departure into another: that was previously shown
          // to change hard-route frontier retention.
          RouteMapConfiguration candidateConfiguration = configuration;
          candidateConfiguration.StartTime = ToWx(departure);
          auto candidateWeather = std::make_shared<OpenCpnWeatherProvider>(
              overlay, candidateConfiguration);
          auto candidateLand =
              std::make_shared<OpenCpnLandProvider>(overlay, configuration);
          auto candidatePerformance =
              std::make_shared<OpenCpnPerformanceModel>(configuration);
          wr::RoutingEnvironment candidateEnvironment;
          candidateEnvironment.grib = candidateWeather;
          candidateEnvironment.landAndBoundaries = candidateLand;
          candidateEnvironment.performance = candidatePerformance;
          candidateEnvironment.memberIdentity =
              "OpenCPN native deterministic arrival probe";
          const wr::RoutingResult candidateResult =
              solve(candidate, candidateEnvironment);
          const OpenCpnWeatherProvider::CacheDiagnostics diagnostics =
              candidateWeather->cacheDiagnostics();
          arrivalWeatherCache.calls += diagnostics.calls;
          arrivalWeatherCache.immediateHits += diagnostics.immediateHits;
          arrivalWeatherCache.localHits += diagnostics.localHits;
          arrivalWeatherCache.sharedHits += diagnostics.sharedHits;
          arrivalWeatherCache.misses += diagnostics.misses;
          arrivalWeatherCache.waits += diagnostics.waits;
          arrivalWeatherCache.interpolationMicroseconds +=
              diagnostics.interpolationMicroseconds;
          return candidateResult;
        });
    if (arrivalPlan->route) {
      result = std::move(*arrivalPlan->route);
      if (arrivalPlan->diagnostics.evaluationBudgetExhausted)
        result.warnings.push_back({wr::RoutingWarningCode::SearchIncomplete,
            "Arrival-time evaluation allowance was exhausted; the selected schedule is among tested validated departures"});
    } else {
      result.status = arrivalPlan->status == wr::ArrivalPlanningStatus::Cancelled
          ? wr::RoutingStatus::Cancelled
          : arrivalPlan->status == wr::ArrivalPlanningStatus::InvalidRequest
              ? wr::RoutingStatus::InvalidVesselConfiguration
              : arrivalPlan->diagnostics.evaluationBudgetExhausted
                  ? wr::RoutingStatus::SearchIncomplete : wr::RoutingStatus::NoFeasibleRoute;
      result.message = arrivalPlan->message;
      for (const auto& candidate : arrivalPlan->candidates)
        result.message += "\nDeparture " + weather_routing::DiagnosticTimeUtc(candidate.departure).ToStdString() +
            " UTC: " + wr::toString(candidate.routingStatus) + ": " + candidate.message;
    }
  } else {
    result = solve(request, environment);
    // A partial route can retain a reference to the weather cache.
    // Copy only this departure's uniform, wind-covered time decisions.
    if (portfolioWeather) {
      try {
        std::lock_guard<std::mutex> lock(portfolioWeather->mutex);
        for (const auto& [time, decision] : portfolioWeather->certifiedTimes)
          if (decision.reusable(configuration.Currents))
            offshoreBuckets.emplace(time, decision);
      } catch (const std::bad_alloc&) {
        // The offshore pass can always check coverage for itself.
        offshoreBuckets.clear();
      }
    }
    portfolioWeather.reset();
  }
  const auto operationAttempts = result.engineAttempts;
  const auto operationFailures = result.attemptFailures;
  if (capturePartials && configuration.EngineSettings.engine == weather_routing::RoutingEngine::All &&
      !Complete(result.status) && result.status != wr::RoutingStatus::Cancelled && !request.cancellation.cancelled()) {
    if (configuration.DetectLand) {
      ConstraintChecker::LogSegmentSafetyDiagnostics(_("All search before partial replay"));
      ConstraintChecker::ResetSegmentSafetyDiagnostics(useChartSafety, enforceChartSafety);
      ConstraintChecker::SetSegmentSafetyDiagnosticContext(_("Failed All partial replay"));
    }
    const auto validationStarted = std::chrono::steady_clock::now();
    const auto deadline = validationStarted + std::chrono::seconds{60};
    struct Pending { const PartialContext* context; const wr::PartialRouteArchive::Entry* entry; };
    std::vector<Pending> pending;
    for (auto& context : partialContexts) {
      context.environment.grib = std::make_shared<OpenCpnWeatherProvider>(overlay, context.configuration);
      context.environment.landAndBoundaries = std::make_shared<OpenCpnLandProvider>(overlay, context.configuration);
      context.environment.performance = std::make_shared<OpenCpnPerformanceModel>(context.configuration);
      wxLogMessage("WR_PARTIAL_CAPTURE engine=%s candidates=%lu payload_bytes=%lu peak_bytes=%lu captures=%lu rejected=%lu",
          wxString::FromUTF8(context.configuration.EngineSettings.EngineId().c_str()),
          static_cast<unsigned long>(context.archive->entries().size()),
          static_cast<unsigned long>(context.archive->bytes()),
          static_cast<unsigned long>(context.archive->peakBytes()),
          static_cast<unsigned long>(context.archive->captures()),
          static_cast<unsigned long>(context.archive->rejected()));
      for (const auto& entry : context.archive->entries()) pending.push_back({&context, &entry});
    }
    std::stable_sort(pending.begin(), pending.end(), [](const auto& a, const auto& b) {
      return std::tuple{a.entry->seed.remainingNm, a.entry->seed.time} <
             std::tuple{b.entry->seed.remainingNm, b.entry->seed.time};
    });
    unsigned checked = 0, replayPassed = 0;
    std::size_t retainedPartialBytes = 0;
    for (const auto& candidate : pending) {
      if (request.cancellation.cancelled() || std::chrono::steady_clock::now() >= deadline) break;
      const auto& context = *candidate.context;
      overlay.SetModernNativeProgress({wr::RoutingProgressStage::Validation,
          checked + 1, static_cast<unsigned>(pending.size()), 0, 0, 0,
          candidate.entry->seed.remainingNm, 100}, overlay.ModernProgressGeneration(),
          _("Retained partial routes"));
      auto replayRequest = context.request;
      replayRequest.cancellation = request.cancellation.bounded(deadline, {});
      const auto candidateStarted = std::chrono::steady_clock::now();
      wr::RoutingResult prefix;
      try {
        prefix = wr::ValidatePartialRoute(replayRequest, context.environment, candidate.entry->trace,
            [&](const wr::RouteLeg& leg) {
              if (!context.configuration.DetectLand) return true;
              auto segment = context.configuration;
              segment.time = ToWx(leg.startTime);
              return ConstraintChecker::CheckFinalRouteLandConstraint(segment,
                  leg.start.latitude, leg.start.longitude, leg.end.latitude, leg.end.longitude,
                  wr::initialBearingDegrees(leg.start, leg.end), nullptr,
                  leg.coastalDepartureEgress, false);
            });
      } catch (const std::exception& exception) {
        prefix.validation.failureReason = exception.what();
      }
      ++checked;
      const double remaining = prefix.legs.empty() ? candidate.entry->seed.remainingNm :
          wr::distanceNm(prefix.legs.back().end, replayRequest.destination);
      wxLogMessage("WR_PARTIAL_VALIDATION engine=%s stage=%s passed=%d legs=%lu remaining_nm=%.6f elapsed_ms=%lld reason=%s",
          wxString::FromUTF8(context.configuration.EngineSettings.EngineId().c_str()),
          wxString::FromUTF8(candidate.entry->seed.stage.c_str()), prefix.validation.passed ? 1 : 0,
          static_cast<unsigned long>(prefix.legs.size()), remaining,
          static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now() - candidateStarted).count()),
          wxString::FromUTF8(prefix.validation.failureReason.c_str()));
      if (!prefix.validation.passed || prefix.legs.empty()) continue;
      ++replayPassed;
      const auto bytes = wr::PartialLegBytes(prefix.legs);
      if (bytes > partialBytes) continue;
      const auto fingerprint = RouteFingerprint(prefix.legs);
      if (std::any_of(partialCandidates.begin(), partialCandidates.end(), [&](const auto& old) {
            return RouteFingerprint(old.result->legs) == fingerprint;
          })) continue;
      prefix.engineIdentity = context.configuration.EngineSettings.EngineId();
      auto retained = weather_routing::RetainRouteCandidate(prefix, context.configuration);
      retained.remainingNm = remaining;
      retained.partialStage = candidate.entry->seed.stage;
      retained.partialBytes = bytes;
      partialCandidates.push_back(std::move(retained));
      retainedPartialBytes += bytes;
      while (partialCandidates.size() > 32 || retainedPartialBytes > partialBytes) {
        std::array<weather_routing::PartialRetentionMetric, 33> metrics;
        for (std::size_t i = 0; i < partialCandidates.size(); ++i) {
          const auto& c = partialCandidates[i];
          metrics[i] = {c.remainingNm, c.result->metrics.elapsed.count(), c.comfort, c.windOnlyComfort};
        }
        const auto discard = weather_routing::PartialCandidateToDiscard(
            std::span{metrics.data(), partialCandidates.size()}, wr::kReplayEndpointToleranceNm);
        retainedPartialBytes -= partialCandidates[discard].partialBytes;
        partialCandidates.erase(partialCandidates.begin() + discard);
      }
    }
    wxLogMessage("WR_PARTIAL_SUMMARY offered=%lu checked=%u replay_passed=%u validated=%lu retained_bytes=%lu elapsed_ms=%lld complete=0",
        static_cast<unsigned long>(pending.size()), checked, replayPassed,
        static_cast<unsigned long>(partialCandidates.size()), static_cast<unsigned long>(retainedPartialBytes),
        static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - validationStarted).count()));
  }
  partialContexts.clear(); // release replay actions and providers before display
  if (result.engineIdentity.empty())
    result.engineIdentity = configuration.EngineSettings.EngineId();
  const auto deliveredAccepted = [&](const wr::RoutingResult& candidate,
                                     const RouteMapConfiguration& c) {
    if (!weather_routing::native::AcceptedRoute(candidate)) return false;
    if (!c.DetectLand) return true;
    for (const auto& leg : candidate.legs) {
      auto segment = c;
      segment.time = ToWx(leg.startTime);
      if (!ConstraintChecker::CheckFinalRouteLandConstraint(
              segment, leg.start.latitude, leg.start.longitude, leg.end.latitude, leg.end.longitude,
              wr::initialBearingDegrees(leg.start, leg.end), nullptr,
              leg.coastalDepartureEgress,
              wr::distanceNm(leg.end, request.destination) <= 1e-6))
        return false;
    }
    return true;
  };
  try {
    if (!planArrival && !configuration.chart_safety_scout_preview &&
        configuration.ExploreComfortAlternatives && result.engineIdentity != "meridian" &&
        weather_routing::native::AcceptedRoute(result)) {
      auto selectedConfiguration = result.engineIdentity == "quick3" && recoveryConfiguration
          ? *recoveryConfiguration : configuration;
      if (!result.engineIdentity.empty() && result.engineIdentity != "quick3")
        selectedConfiguration.EngineSettings.SetEngineId(result.engineIdentity);
      if ((configuration.EngineSettings.engine == weather_routing::RoutingEngine::Auto ||
           combinationFirstAuto) &&
          result.engineIdentity == "main")
        selectedConfiguration.RoutingEffortPercent = 400;
      if (weather_routing::IsCombinedEngine(configuration.EngineSettings.engine)) {
        const auto resolution = selectedConfiguration.EffectiveShorelineResolution();
        selectedConfiguration.shoreline_dataset = configuration.engine_shorelines.at(resolution);
        selectedConfiguration.shoreline_description =
            configuration.engine_shoreline_descriptions.at(resolution);
      }
      if (deliveredAccepted(result, selectedConfiguration)) {
        // Baseline is secured before the extra timer starts. For All it is the
        // completed selected-engine winner; Auto can retain Quick2 and Standard.
        const auto initial = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started);
        if (retainedCandidates.empty())
          retainedCandidates.push_back(
              weather_routing::RetainRouteCandidate(result, selectedConfiguration));
        if (showEngineResults)
          for (auto& candidate : retainedCandidates)
            candidate = overlay.PublishCandidate(std::move(candidate));
        const auto baseCandidates = retainedCandidates;
        weather_routing::native::ComfortSearchOptions options;
        options.additionalPercent = configuration.ComfortAdditionalPercent;
        options.maximumSeconds = configuration.ComfortMaximumSeconds;
        options.windOnly = configuration.ComfortExplorationWindOnly;
        wxString scenarioPath, testLimit;
        long workLimit = 0;
        if (wxGetEnv("WR_HEADLESS_SCENARIO", &scenarioPath) && !scenarioPath.empty() &&
            wxGetEnv("WR_HEADLESS_COMFORT_WORK_LIMIT", &testLimit) &&
            testLimit.ToLong(&workLimit) && workLimit > 0) {
          options.maximumGeneratedStates =
              std::min<std::uint64_t>(options.maximumGeneratedStates, workLimit);
          options.maximumWeatherCalls =
              std::min<std::uint64_t>(options.maximumWeatherCalls, workLimit);
        }
        const auto totalAllowance = weather_routing::native::ComfortAllowance(initial, options);
        const auto extraStarted = std::chrono::steady_clock::now();
        overlay.SetExploringComfort(true);
        struct EndExploration {
          RouteMapOverlay& overlay;
          ~EndExploration() { overlay.SetExploringComfort(false); }
        } endExploration{overlay};
        unsigned totalAccepted = 0;
        std::uint64_t generatedUsed = 0, weatherUsed = 0;
        // One shared allowance per departure, never multiplied by All engines.
        unsigned enginesRemaining = static_cast<unsigned>(baseCandidates.size());
        for (const auto& base : baseCandidates) {
          const auto used = std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now() - extraStarted);
          if (used >= totalAllowance || totalAccepted >= 4 ||
              generatedUsed >= options.maximumGeneratedStates ||
              weatherUsed >= options.maximumWeatherCalls || overlay.ComfortStopFlag()->load() ||
              request.cancellation.cancelled())
            break;
          auto c = base.configuration;
          auto provider = std::make_shared<OpenCpnWeatherProvider>(overlay, c);
          wr::RoutingEnvironment env;
          env.grib = provider;
          env.landAndBoundaries = std::make_shared<OpenCpnLandProvider>(overlay, c);
          env.performance = std::make_shared<OpenCpnPerformanceModel>(c);
          auto next = BuildRequest(overlay, c);
          const auto fairSlice = (totalAllowance - used) / std::max(1U, enginesRemaining--);
          const auto deadline =
              std::min(extraStarted + totalAllowance, std::chrono::steady_clock::now() + fairSlice);
          next.cancellation = request.cancellation;
          next.progress = [&overlay, generation = overlay.ModernProgressGeneration()](
                              const wr::RoutingProgressUpdate& progress) {
            overlay.SetModernNativeProgress(
                progress, generation,
                wxString::Format(_("First valid route secured; comfort alternatives")));
          };
          const auto family = weather_routing::EngineFamily(c.EngineSettings.engine);
          auto solver = [&](const wr::RoutingRequest& r, const wr::RoutingEnvironment& e,
                            bool directed) {
            std::vector<wr::RoutingResult> results;
            if (family == weather_routing::RoutingEngine::Atlas ||
                base.result->engineIdentity == "atlas") {
              atlas_routing::Options limits;
              if(AtlasUsesGeographyHints() && c.DetectLand && c.chart_safety_runtime_enforced && c.shoreline_dataset)
                limits.geographyGuidance=std::make_shared<AtlasShorelineHints>(c.shoreline_dataset);
              limits.maximumEdgeAttempts = std::min<std::uint64_t>(limits.maximumEdgeAttempts, options.maximumGeneratedStates);
              limits.maximumWeatherQueries = options.maximumWeatherCalls;
              results.push_back(atlas_routing::Engine{}.route(r, e, limits).route);
            } else if (family == weather_routing::RoutingEngine::Wayfinder) {
              results.push_back(wayfinder::route(r, e).route);
            } else if (family == weather_routing::RoutingEngine::Corridor) {
              results.push_back(corridor_routing::search(r, e, corridorOptions(c, false)).route);
            } else if (base.result->engineIdentity == "alternative") {
              results.push_back(wr::AlternativeRoutingEngine{}.route(r, e).route);
            } else if (family == weather_routing::RoutingEngine::Original) {
              original_routing::Options limits;
              limits.maximumWeatherQueries = options.maximumWeatherCalls;
              limits.maximumValidatedCandidates = 24;
              if (c.EngineSettings.engine == weather_routing::RoutingEngine::Original) {
                limits.rejectLocalCrossings = true;
                limits.recoverRepeatedPrefix = true;
              }
              results.push_back(original_routing::Engine{}.route(r, e, limits));
            } else if (family == weather_routing::RoutingEngine::Quick2) {
              quick2_routing::Options limits;
              limits.step = std::clamp(r.options.timeStep, wr::Duration{60}, wr::Duration{21600});
              limits.maximumProposals = options.maximumGeneratedStates;
              limits.maximumLayers = 4096;
              if (directed) limits.objective = quick2_routing::Objective::Comfortable;
              limits.comfortWindOnly = options.windOnly;
              results.push_back(quick2_routing::Engine{}.route(r, e, limits).route);
            } else if (family == weather_routing::RoutingEngine::Quick) {
              wr::QuickRoutingOptions limits;
              limits.memoryBudgetMiB = std::min(64, c.EngineSettings.quick.memoryBudgetMiB);
              limits.maximumGeneratedStates =
                  std::min(r.limits.maximumGeneratedStates, options.maximumGeneratedStates);
              limits.maximumWeatherCalls = options.maximumWeatherCalls;
              limits.offshoreStep =
                  std::max(std::chrono::minutes{10},
                           std::chrono::minutes{c.EngineSettings.quick.offshoreStepMinutes / 2});
              limits.headingStepDegrees =
                  std::max(5.0, c.EngineSettings.quick.headingStepDegrees / 2);
              if (directed) {
                limits.comfortWeight = 1;
                limits.comfortWindOnly = options.windOnly;
                limits.maximumValidatedCandidates = 24;
              }
              auto searched = wr::QuickRoutingEngine{}.route(r, e, limits);
              results = std::move(searched.alternatives);
              if (results.empty())
                results.push_back(std::move(searched.route));
              else
                results.front().diagnostics = std::move(searched.route.diagnostics);
            } else {
              results.push_back(wr::ProfessionalEngine{}.route(r, e));
            }
            overlay.FinishModernPreviewPhase(r.previewPhase);
            return results;
          };
          auto perEngine = options;
          perEngine.deadline = deadline;
          perEngine.nativeComfortLanes =
              family == weather_routing::RoutingEngine::Quick ||
              family == weather_routing::RoutingEngine::Quick2;
          perEngine.maximumGeneratedStates = options.maximumGeneratedStates - generatedUsed;
          perEngine.maximumWeatherCalls = options.maximumWeatherCalls - weatherUsed;
          perEngine.maximumAlternatives = 4 - totalAccepted;
          auto explored = weather_routing::native::ExploreComfortAlternatives(
              next, env, *base.result, initial, perEngine, solver,
              [&](const auto& candidate) { return deliveredAccepted(candidate, c); },
              overlay.ComfortStopFlag());
          generatedUsed += explored.generated;
          weatherUsed += explored.weatherCalls;
          for (auto& candidate : explored.alternatives) {
            weather_routing::UseValidatedSourceReporting(candidate);
            candidate.engineIdentity = base.result->engineIdentity == "quick3"
                ? c.EngineSettings.EngineId() : base.result->engineIdentity;
            candidate.portfolioEngineIdentity = base.result->portfolioEngineIdentity;
            candidate.searchVariant = options.windOnly ? "comfort-wind" : "comfort-waves";
            const auto fingerprint = RouteFingerprint(candidate.legs);
            if (std::any_of(retainedCandidates.begin(), retainedCandidates.end(),
                            [&](const auto& other) {
                              return RouteFingerprint(other.result->legs) == fingerprint;
                            }))
              continue;
            const auto dominates = [&](const wr::RoutingResult& a, const wr::RoutingResult& b) {
              const auto x = wr::routeDiscomfortSeconds(a.legs, options.windOnly);
              const auto y = wr::routeDiscomfortSeconds(b.legs, options.windOnly);
              return std::isfinite(x) && std::isfinite(y) &&
                     a.metrics.elapsed <= b.metrics.elapsed && x <= y + 1e-8;
            };
            if (std::any_of(retainedCandidates.begin(), retainedCandidates.end(),
                            [&](const auto& other) { return dominates(*other.result, candidate); }))
              continue;
            std::erase_if(retainedCandidates, [&](const auto& other) {
              return !other.result->searchVariant.empty() && dominates(candidate, *other.result);
            });
            auto retained = weather_routing::RetainRouteCandidate(candidate, c);
            retainedCandidates.push_back(showEngineResults
                ? overlay.PublishCandidate(std::move(retained)) : std::move(retained));
            ++totalAccepted;
            const auto candidateExposure = wr::routeDiscomfortSeconds(candidate.legs, options.windOnly);
            const auto selectedExposure = wr::routeDiscomfortSeconds(result.legs, options.windOnly);
            if (candidate.metrics.elapsed < result.metrics.elapsed ||
                (candidate.metrics.elapsed == result.metrics.elapsed &&
                 std::isfinite(candidateExposure) &&
                 (!std::isfinite(selectedExposure) || candidateExposure < selectedExposure)))
              result = candidate;
          }
          const auto cache = provider->cacheDiagnostics();
          sequenceWeatherCache.calls += cache.calls;
          sequenceWeatherCache.immediateHits += cache.immediateHits;
          sequenceWeatherCache.localHits += cache.localHits;
          sequenceWeatherCache.sharedHits += cache.sharedHits;
          sequenceWeatherCache.misses += cache.misses;
          sequenceWeatherCache.waits += cache.waits;
          sequenceWeatherCache.interpolationMicroseconds += cache.interpolationMicroseconds;
          if ((explored.exhausted || explored.stopped) && Complete(result.status))
            result.warnings.push_back({wr::RoutingWarningCode::SearchIncomplete,
                explored.stopped
                    ? "Additional alternatives search was stopped; the retained route remains validated"
                    : "Additional alternatives search reached its allowance; the retained route remains validated"});
          wxLogMessage(
              "WR_COMFORT_SEARCH engine=%s wind_only=%d initial_ms=%lld allowance_ms=%lld "
              "elapsed_ms=%lld attempts=%u generated=%llu weather_calls=%llu validated=%u "
              "accepted=%lu stopped=%d exhausted=%d",
              wxString::FromUTF8(base.result->engineIdentity.c_str()), options.windOnly ? 1 : 0,
              static_cast<long long>(initial.count()),
              static_cast<long long>(totalAllowance.count()),
              static_cast<long long>(explored.elapsed.count()), explored.attempts,
              static_cast<unsigned long long>(explored.generated),
              static_cast<unsigned long long>(explored.weatherCalls), explored.validated,
              static_cast<unsigned long>(explored.alternatives.size()), explored.stopped ? 1 : 0,
              explored.exhausted ? 1 : 0);
        }
      }
    }
  } catch (const std::exception& exception) {
    wxLogMessage("WR_COMFORT_SEARCH skipped reason=%s", wxString::FromUTF8(exception.what()));
  }
  // Run only after the normal portfolio (including any comfort alternatives)
  // has finished. Never consume work reserved for a route we already find.
  wxString offshoreFlag;
  const auto offshoreDistance = wr::distanceNm(request.start, request.destination);
  if (showEngineResults && !planArrival && configuration.UseGrib &&
      configuration.AutomaticAdaptiveSettings &&
      (configuration.EngineSettings.engine ==
           weather_routing::RoutingEngine::Original ||
       (combinationRoute && configuration.EngineSettings.engine !=
                                weather_routing::RoutingEngine::All)) &&
      !request.cancellation.cancelled() &&
      result.status != wr::RoutingStatus::Cancelled &&
      offshoreDistance > 450. && offshoreDistance <= 3500. &&
      std::abs(request.start.latitude) < 68. &&
      std::abs(request.destination.latitude) < 68. &&
      (!wxGetEnv("WR_QUICK_OFFSHORE", &offshoreFlag) || offshoreFlag != "0")) {
    using namespace weather_routing::native;
    try {
      auto settings = ConfigurationForSequenceEngine(configuration,
                                                     SequenceEngine::Original);
      settings.StartTime = ToWx(request.departure);
      if (combinationRoute && settings.DetectLand) {
        const int resolution = settings.EffectiveShorelineResolution();
        settings.shoreline_dataset =
            configuration.engine_shorelines.at(resolution);
        settings.shoreline_description =
            configuration.engine_shoreline_descriptions.at(resolution);
      }
      if (!settings.DetectLand || settings.shoreline_dataset) {
        const auto stop = overlay.ComfortStopFlag();
        auto provider =
            std::make_shared<OpenCpnWeatherProvider>(overlay, settings, stop);
        // The offshore pass has its own weather samples and validation.
        // Reuse only verified coverage for this route's service snapshot.
        if (settings.Currents == configuration.Currents)
          provider->SharedCache()->certifiedTimes.swap(offshoreBuckets);
        wxLogMessage("WR_OFFSHORE reused_buckets=%zu",
                     provider->SharedCache()->certifiedTimes.size());
        auto coverage = provider->forecastWindCoverage();
        // Some plugin providers supply no expiry timestamp. Bound the
        // estimate by actual forecast samples, never climatology.
        if (!coverage.ends) {
          for (int h = 3;
               h <= 360 && !stop->load() && !request.cancellation.cancelled();
               h += 3) {
            auto t = request.departure + std::chrono::hours(h);
            auto sample = provider->wind(request.start, t);
            if (!sample.available ||
                sample.metadata.source != wr::EnvironmentalSource::GribForecast)
              break;
            coverage.ends = t;
          }
        }
        wxLogMessage(
            "WR_OFFSHORE baseline_s=%lld horizon=%lld",
            static_cast<long long>(result.metrics.elapsed.count()),
            static_cast<long long>(
                coverage.ends ? (*coverage.ends - request.departure).count()
                              : 0));
        if (coverage.ends && !stop->load()) {
          auto input = BuildRequest(overlay, settings);
          input.departure = request.departure;
          input.passageDurationLimit = request.passageDurationLimit;
          input.cancellation = request.cancellation.bounded(
              std::chrono::steady_clock::time_point::max(), stop);
          wr::RoutingEnvironment providers;
          providers.grib = provider;
          providers.performance =
              std::make_shared<OpenCpnPerformanceModel>(settings);
          providers.landAndBoundaries =
              std::make_shared<OpenCpnLandProvider>(overlay, settings, stop);
          providers.memberIdentity = "OpenCPN native deterministic";
          original_routing::Options options;
          options.captureVisualization = true;
          options.allowCoastalEndpointLeeway = true;
          options.optimizeTacking = settings.OptimizeTacking;
          const auto began = std::chrono::steady_clock::now();
          options.compareFinalApproaches = true;
          auto alt = original_routing::offshoreCandidate(
              input, providers, options, *coverage.ends,
              provider->forecastHint());
          bool better =
              alt && original_routing::improvesArrival(input, result, *alt) &&
              !combination::localCrossings(alt->legs) &&
              AcceptAdaptiveGeometry(settings, input, *alt) &&
              !input.cancellation.cancelled();
          wxLogMessage(
              "WR_OFFSHORE candidate_s=%lld improved=%d elapsed_ms=%lld "
              "message=%s",
              static_cast<long long>(alt ? alt->metrics.elapsed.count() : 0),
              better,
              static_cast<long long>(
                  std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - began)
                      .count()),
              wxString::FromUTF8(alt ? alt->message.c_str() : "no candidate"));
          if (better) {
            weather_routing::UseValidatedSourceReporting(*alt);
            auto retained =
                weather_routing::RetainRouteCandidate(*alt, settings);
            if (!input.cancellation.cancelled()) {
              retainedCandidates.push_back(
                  overlay.PublishCandidate(std::move(retained)));
              result = std::move(*alt);
            }
          }
        }
      }
    } catch (const std::exception& ex) {
      wxLogMessage("WR_OFFSHORE skipped reason=%s",
                   wxString::FromUTF8(ex.what()));
    }
  }
  if (request.cancellation.cancelled()) {
    weather_routing::CancelRoutingResultKeepingDiagnostics(result);
  }
  if (!operationAttempts.empty()) {
    result.engineAttempts = operationAttempts;
    result.attemptFailures = operationFailures;
  }
  RouteMapConfiguration resultConfiguration = overlay.GetConfiguration();
  if (arrivalPlan) {
    resultConfiguration.ArrivalPlanningEvaluatedRoutes =
        static_cast<int>(arrivalPlan->diagnostics.forwardRoutesEvaluated);
    resultConfiguration.ArrivalPlanningFeasibleRoutes =
        static_cast<int>(arrivalPlan->diagnostics.feasibleRoutes);
    resultConfiguration.ArrivalPlanningScheduleMarginSeconds =
        static_cast<long>(arrivalPlan->scheduleMargin.count());
    if (arrivalPlan->departure)
      resultConfiguration.StartTime = ToWx(*arrivalPlan->departure);
    wxLogMessage(
        "WR_ARRIVAL_PLAN route=\"%s -> %s\" status=%s planned_arrival=\"%s\" "
        "effective_deadline=\"%s\" selected_departure=\"%s\" eta=\"%s\" "
        "margin_seconds=%lld evaluated=%u complete=%u feasible=%u "
        "reverse_projections=%u bracket_refinements=%u budget_exhausted=%d",
        configuration.Start, configuration.End,
        wxString::FromUTF8(wr::toString(arrivalPlan->status).c_str()),
        configuration.PlannedArrivalTime.FormatISOCombined(),
        ToWx(arrivalPlan->diagnostics.effectiveDeadline).FormatISOCombined(),
        arrivalPlan->departure
            ? ToWx(*arrivalPlan->departure).FormatISOCombined()
            : wxString("N/A"),
        arrivalPlan->arrival
            ? ToWx(*arrivalPlan->arrival).FormatISOCombined()
            : wxString("N/A"),
        static_cast<long long>(arrivalPlan->scheduleMargin.count()),
        arrivalPlan->diagnostics.forwardRoutesEvaluated,
        arrivalPlan->diagnostics.completeRoutes,
        arrivalPlan->diagnostics.feasibleRoutes,
        arrivalPlan->diagnostics.reverseProjections,
        arrivalPlan->diagnostics.bracketRefinements,
        arrivalPlan->diagnostics.evaluationBudgetExhausted ? 1 : 0);
  }
  if (result.attemptFailures.empty() && result.engineIdentity == "quick" &&
      result.message.find("Quick search did not find") == 0)
    result.message = "Standard search allowance exhausted before finding a validated route; try Professional or review the settings.";
  auto reportingConfiguration = resultConfiguration;
  auto reportingRequest = request;
  if (!result.engineIdentity.empty()) {
    if (result.engineIdentity == "quick3" && recoveryConfiguration)
      reportingConfiguration = *recoveryConfiguration;
    else
      reportingConfiguration.EngineSettings.SetEngineId(result.engineIdentity);
    if ((configuration.EngineSettings.engine == weather_routing::RoutingEngine::Auto ||
         combinationFirstAuto) &&
        result.engineIdentity == "main")
      reportingConfiguration.RoutingEffortPercent = 400;
    reportingRequest = BuildRequest(overlay, reportingConfiguration);
    if (reportingConfiguration.DetectLand && !configuration.chart_safety_scout_preview &&
        weather_routing::IsCombinedEngine(configuration.EngineSettings.engine)) {
      const int resolution =
          reportingConfiguration.EffectiveShorelineResolution();
      resultConfiguration.shoreline_description =
          configuration.engine_shoreline_descriptions.at(resolution);
      resultConfiguration.shoreline_dataset =
          configuration.engine_shorelines.at(resolution);
    }
  }
  resultConfiguration.routing_generated_states =
      result.diagnostics.generatedStates;
  resultConfiguration.routing_generated_state_limit =
      reportingRequest.limits.maximumGeneratedStates;
  resultConfiguration.routing_retained_states =
      result.diagnostics.retainedStates;
  resultConfiguration.routing_retained_state_limit =
      reportingRequest.limits.maximumRetainedStates;
  resultConfiguration.routing_graph_labels = result.diagnostics.graphLabels;
  resultConfiguration.routing_graph_label_limit =
      reportingRequest.limits.maximumGraphLabels;
  overlay.SetConfigurationPreserveResult(resultConfiguration);
  const OpenCpnWeatherProvider::CacheDiagnostics weatherCache =
      weather_routing::IsCombinedEngine(configuration.EngineSettings.engine)
          ? sequenceWeatherCache : arrivalPlan ? arrivalWeatherCache : weather->cacheDiagnostics();
  const auto elapsedMilliseconds =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - started)
          .count();
  const wxString status = wxString::FromUTF8(wr::toString(result.status).c_str());
  const wxString solver = result.engineIdentity == "meridian" || result.engineIdentity == "corridor"
      ? wxString::FromUTF8(result.engineIdentity.c_str())
      : wxString::FromUTF8(wr::toString(result.solverPath).c_str());
  wxLogMessage(
      "WR_MODERN_NATIVE_SUMMARY route=\"%s -> %s\" status=%s solver=%s "
      "candidate_offset=%d departure=\"%s\" "
      "elapsed_ms=%lld legs=%llu generated=%llu retained=%llu "
      "graph_labels=%llu wait_states=%llu land_checks=%llu "
      "land_rejections=%llu land_guided_layers=%llu "
      "land_guided_generated=%llu land_guided_port=%llu "
      "land_guided_starboard=%llu constraint_rejections=%llu "
      "validation_samples=%llu closest_nm=%.3f effort=%d "
      "completed_effort=%u cumulative_generated=%llu "
      "generated_limit=%llu retained_limit=%llu graph_label_limit=%llu "
      "scout=%d route_fingerprint=%016llx",
      configuration.Start, configuration.End, status, solver,
      configuration.DepartureTimeOptimizationOffsetMinutes,
      resultConfiguration.StartTime.IsValid()
          ? resultConfiguration.StartTime.FormatISOCombined()
          : wxString("invalid"),
      static_cast<long long>(elapsedMilliseconds),
      static_cast<unsigned long long>(result.legs.size()),
      static_cast<unsigned long long>(result.diagnostics.generatedStates),
      static_cast<unsigned long long>(result.diagnostics.retainedStates),
      static_cast<unsigned long long>(result.diagnostics.graphLabels),
      static_cast<unsigned long long>(result.diagnostics.waitStates),
      static_cast<unsigned long long>(result.diagnostics.landChecks),
      static_cast<unsigned long long>(result.diagnostics.landRejections),
      static_cast<unsigned long long>(
          result.diagnostics.landGuidedRecoveryLayers),
      static_cast<unsigned long long>(
          result.diagnostics.landGuidedGeneratedStates),
      static_cast<unsigned long long>(
          result.diagnostics.landGuidedPortStates),
      static_cast<unsigned long long>(
          result.diagnostics.landGuidedStarboardStates),
      static_cast<unsigned long long>(result.diagnostics.constraintRejections),
      static_cast<unsigned long long>(result.diagnostics.validationSamples),
      result.diagnostics.closestApproachNm,
      weather_routing::NormalizeRoutingEffortPercent(
          reportingConfiguration.RoutingEffortPercent),
      result.diagnostics.completedEffortPercent,
      static_cast<unsigned long long>(
          result.diagnostics.cumulativeGeneratedStates),
      static_cast<unsigned long long>(reportingRequest.limits.maximumGeneratedStates),
      static_cast<unsigned long long>(reportingRequest.limits.maximumRetainedStates),
      static_cast<unsigned long long>(reportingRequest.limits.maximumGraphLabels),
      configuration.chart_safety_scout_preview ? 1 : 0,
      static_cast<unsigned long long>(RouteFingerprint(result.legs)));
  wxLogMessage(
      "WR_MODERN_NATIVE_RESOURCES route=\"%s -> %s\" "
      "endpoint_generated=%llu forward_generated=%llu reverse_nodes=%llu "
      "reverse_bridges=%llu "
      "frontier_generated=%llu frontier_labels=%llu "
      "global_graph_generated=%llu endpoint_limit=%llu forward_limit=%llu "
      "arrival_limit=%llu "
      "reverse_candidate_limit=%llu reverse_bridge_limit=%llu "
      "frontier_limit=%llu frontier_label_limit=%llu "
      "global_graph_limit=%llu",
      configuration.Start, configuration.End,
      static_cast<unsigned long long>(
          result.diagnostics.coastalEndpointGeneratedStates),
      static_cast<unsigned long long>(
          result.diagnostics.forwardGeneratedStates),
      static_cast<unsigned long long>(result.diagnostics.reverseNodes),
      static_cast<unsigned long long>(
          result.diagnostics.reverseCandidateBridges),
      static_cast<unsigned long long>(
          result.diagnostics.frontierRecoveryGeneratedStates),
      static_cast<unsigned long long>(
          result.diagnostics.frontierRecoveryLabels),
      static_cast<unsigned long long>(result.diagnostics.graphGeneratedStates),
      static_cast<unsigned long long>(
          reportingRequest.limits.maximumCoastalEndpointGeneratedStates),
      static_cast<unsigned long long>(
          reportingRequest.limits.maximumForwardGeneratedStates),
      static_cast<unsigned long long>(
          reportingRequest.limits.maximumForwardArrivalGeneratedStates),
      static_cast<unsigned long long>(reportingRequest.limits.maximumReverseCandidates),
      static_cast<unsigned long long>(
          reportingRequest.limits.maximumReverseBridgeAttempts),
      static_cast<unsigned long long>(
          reportingRequest.limits.maximumFrontierRecoveryGeneratedStates),
      static_cast<unsigned long long>(
          reportingRequest.limits.maximumFrontierRecoveryLabels),
      static_cast<unsigned long long>(
          reportingRequest.limits.maximumGraphGeneratedStates));
  wxLogMessage(
      "WR_MODERN_NATIVE_ENVIRONMENT route=\"%s -> %s\" "
      "candidate_offset=%d grib_wind_s=%lld climatology_wind_s=%lld "
      "grib_current_s=%lld xtd_current_s=%lld assumed_zero_current_s=%lld "
      "grib_wave_s=%lld missing_wave_s=%lld source_transitions=%llu",
      configuration.Start, configuration.End,
      configuration.DepartureTimeOptimizationOffsetMinutes,
      static_cast<long long>(result.environment.gribWindDuration.count()),
      static_cast<long long>(
          result.environment.climatologyWindDuration.count()),
      static_cast<long long>(result.environment.gribCurrentDuration.count()),
      static_cast<long long>(result.environment.xtdCurrentDuration.count()),
      static_cast<long long>(
          result.environment.currentAssumedZeroDuration.count()),
      static_cast<long long>(result.environment.gribWaveDuration.count()),
      static_cast<long long>(result.environment.missingWaveDuration.count()),
      static_cast<unsigned long long>(result.sourceTransitions.size()));
  wxLogMessage(
      "WR_MODERN_WEATHER_CACHE route=\"%s -> %s\" calls=%llu "
      "immediate_hits=%llu local_hits=%llu shared_hits=%llu misses=%llu "
      "waits=%llu "
      "interpolation_us=%llu",
      configuration.Start, configuration.End,
      static_cast<unsigned long long>(weatherCache.calls),
      static_cast<unsigned long long>(weatherCache.immediateHits),
      static_cast<unsigned long long>(weatherCache.localHits),
      static_cast<unsigned long long>(weatherCache.sharedHits),
      static_cast<unsigned long long>(weatherCache.misses),
      static_cast<unsigned long long>(weatherCache.waits),
      static_cast<unsigned long long>(weatherCache.interpolationMicroseconds));
  for (const auto& reason : result.diagnostics.stageStopReasons)
    wxLogMessage("WR_MODERN_NATIVE_STAGE route=\"%s -> %s\" %s",
                 configuration.Start, configuration.End,
                 wxString::FromUTF8(reason.c_str()));
  if (configuration.DetectLand)
    ConstraintChecker::LogSegmentSafetyDiagnostics(
        wxString::Format("native candidate offset=%d",
                         configuration.DepartureTimeOptimizationOffsetMinutes));
  if (!Complete(result.status))
    error = weather_routing::DescribeRoutingResult(result).Summary();

  if (!result.engineIdentity.empty() && Complete(result.status)) {
    overlay.CaptureSearchSettings(reportingConfiguration, true,
                                  configuration.EngineSettings.EngineId(),
                                  result.engineIdentity,
                                  result.portfolioEngineIdentity);
    wxLogMessage(
        "WR_ENGINE_SELECTED mode=%s engine=%s passage_s=%lld validated=%d portfolio=%s",
        wxString::FromUTF8(configuration.EngineSettings.EngineId().c_str()),
        wxString::FromUTF8(result.engineIdentity.c_str()),
        static_cast<long long>(result.metrics.elapsed.count()),
        result.validation.passed ? 1 : 0,
        result.portfolioEngineIdentity.empty() ? wxString("-") :
            wxString::FromUTF8(result.portfolioEngineIdentity.c_str()));
  }
  if (!Complete(result.status) || configuration.chart_safety_scout_preview)
    retainedCandidates.clear();
  {
    std::set<const weather_routing::ShorelineDataset*> reported;
    for (const auto& shoreline : configuration.engine_shorelines) {
      if (!shoreline || !reported.insert(shoreline.get()).second) continue;
      const auto stats = shoreline->Stats();
      wxLogMessage("WR_SHORELINE_PERF tile_lookups=%llu hits=%llu misses=%llu "
          "cache_wait_ms=%.3f tile_build_ms=%.3f",
          static_cast<unsigned long long>((stats.cacheHits+stats.cacheMisses)),
          static_cast<unsigned long long>(stats.cacheHits),
          static_cast<unsigned long long>(stats.cacheMisses),
          stats.lockWaitMicroseconds/1000.0, stats.tileBuildMicroseconds/1000.0);
    }
  }
  // The solvers retain wind/current/waves, but gusts are optional output data.
  // Capture them before releasing the worker's GRIB service, including every
  // retained alternative so later GUI selection cannot use a different file.
  auto gustConfiguration = configuration;
  const auto sampleGust = [&](wr::GeoPoint position, wr::TimePoint time) {
    gustConfiguration.grib = nullptr;
    gustConfiguration.time = ToWx(time);
    Shared_GribRecordSet frame;
    if (!configuration.UseGrib ||
        !overlay.AcquireGribTimelineFrame(gustConfiguration.time, frame))
      return std::numeric_limits<double>::quiet_NaN();
    gustConfiguration.grib = frame.GetGribRecordSet();
    if (!gustConfiguration.grib)
      return std::numeric_limits<double>::quiet_NaN();
    return WeatherDataProvider::GetGust(
        gustConfiguration, position.latitude, position.longitude);
  };
  weather_routing::native::PopulateRouteGusts(result.legs, sampleGust);
  const auto captureCandidateGusts = [&](auto& candidates) {
    for (auto& candidate : candidates) {
      auto captured = std::make_shared<wr::RoutingResult>(*candidate.result);
      weather_routing::native::PopulateRouteGusts(
          captured->legs, sampleGust, &result.legs);
      candidate.result = std::move(captured);
    }
  };
  if (showEngineResults && weather_routing::native::AcceptedRoute(result)) {
    if (retainedCandidates.empty())
      retainedCandidates.push_back(overlay.PublishCandidate(
          weather_routing::RetainRouteCandidate(result, reportingConfiguration)));
    for (auto& candidate : overlay.ComparisonCandidates()) {
      if (std::none_of(retainedCandidates.begin(), retainedCandidates.end(),
          [&](const auto& saved) { return saved.id == candidate.id; }))
        retainedCandidates.push_back(std::move(candidate));
    }
  }
  if (showEngineResults && !weather_routing::IsCombinedEngine(configuration.EngineSettings.engine))
    overlay.RecordEngineOutcome(wxGetTranslation(weather_routing::EngineTitle(
        configuration.EngineSettings.engine)), result, request.previewPhase, progressGeneration);
  captureCandidateGusts(retainedCandidates);
  captureCandidateGusts(partialCandidates);
  for (auto& candidate : retainedCandidates) {
    auto captured = std::make_shared<wr::RoutingResult>(*candidate.result);
    captured->attemptFailures = result.attemptFailures;
    captured->engineAttempts = result.engineAttempts;
    candidate.result = std::move(captured);
  }
  overlay.SetRetainedCandidates(std::move(retainedCandidates));
  if (!Complete(result.status) && result.status != wr::RoutingStatus::Cancelled &&
      request.passageDurationLimit &&
      request.passageDurationLimit->reached.load(std::memory_order_relaxed))
    overlay.AddDiagnostic(weather_routing::PassageDurationLimitDiagnostic(
        configuration.PassageDurationDays));
  overlay.InstallModernNativeResult(result);
  if (Complete(result.status) || result.status == wr::RoutingStatus::Cancelled ||
      request.cancellation.cancelled()) partialCandidates.clear();
  overlay.SetPartialCandidates(std::move(partialCandidates));
  if (!Complete(result.status)) {
    error = overlay.GetDiagnostics().Summary();
    overlay.SetFailureReason(error);
  }
  return Complete(result.status);
}
