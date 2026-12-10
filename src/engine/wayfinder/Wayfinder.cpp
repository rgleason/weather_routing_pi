// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine/wayfinder/Engine.h"

#include "../corridor/ArrivalGuide.h"
#include "../corridor/ConnectedWaterGuide.h"
#include "DepartureField.h"
#include "../corridor/ForecastField.h"
#include "WayfinderGeography.h"
#include "MotionKernel.h"
#include "RoutingInternal.h"
#include "supercpn/weather_routing/Preview.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <numbers>
#include <set>
#include <sstream>

namespace wayfinder {
namespace {
namespace in = wr::internal;
using Seconds = wr::Duration;
using Clock = std::chrono::steady_clock;
constexpr auto root = std::numeric_limits<std::size_t>::max();
constexpr double radians = std::numbers::pi / 180.;

struct Label {
  in::MotionState state;
  std::size_t parent{root};
  wr::RouteLeg leg;
  double remaining{};
  double score{};
  double sailed{};
  unsigned reversals{};
  std::size_t checkedRejections{};
  bool invalidPrefix{};
  bool approachRetried{};
  bool triedTwoTacks{};
};

struct Resolution {
  Seconds quantum;
  Seconds coastalStep;
  Seconds openStep;
  unsigned width;
  unsigned headingSpacing;
  double forecastWeight{};
  unsigned offshoreChoices{10};
  bool thoroughCoastal{};
  bool fineTiming{};
  bool recovery{};
  bool localFinish{};
};

bool valid(wr::GeoPoint point) {
  return std::isfinite(point.latitude) && std::abs(point.latitude) <= 85. &&
         std::isfinite(point.longitude) && std::abs(point.longitude) <= 180.;
}

// Compare the new segment to its own lineage. Course towards the destination
// plays no part in this check, so a tack or sailing out of a bay is admissible.
bool loops(const std::vector<Label>& labels, std::size_t at, const wr::RouteLeg& leg) {
  const auto length = wr::distanceNm(leg.start, leg.end);
  if (length < .002 || leg.stationaryWait) return false;
  const auto bearing = wr::initialBearingDegrees(leg.start, leg.end);
  const auto coordinates = [&](wr::GeoPoint point) {
    const double theta = (wr::initialBearingDegrees(leg.start, point) - bearing) * radians;
    const double distance = wr::distanceNm(leg.start, point);
    return std::pair{distance * std::cos(theta), distance * std::sin(theta)};
  };
  unsigned inspected = 0;
  double sailed = length;
  bool adjacent = true;
  for (; labels[at].parent != root && inspected < 40; at = labels[at].parent, ++inspected) {
    const auto& prior = labels[at].leg;
    if (prior.stationaryWait) continue;
    const auto distance = wr::distanceNm(prior.start, prior.end);
    sailed += distance;
    const auto tolerance = std::clamp(.06 * std::min(length, distance), .007, .09);
    const auto [ax, ay] = coordinates(prior.start);
    const auto [bx, by] = coordinates(prior.end);
    if (ax > tolerance && ax < length + tolerance && bx < ax - tolerance &&
        std::max(std::abs(ay), std::abs(by)) <= tolerance) return true;
    if (!adjacent && ((ay > .00005 && by < -.00005) || (ay < -.00005 && by > .00005))) {
      const auto cross = std::lerp(ax, bx, ay / (ay - by));
      if (cross > .00005 && cross < length - .00005) return true;
    }
    adjacent = false;
    if (sailed > 65.) break;
  }
  return false;
}

// Check the delivered geometry again independent of the expansion history.
// A loop can contain many tiny legs and extend beyond the search's fixed
// ancestry window. Check the complete sequence of sailed chords here.
bool crossesTrack(const std::vector<wr::RouteLeg>& legs, const wr::CancellationToken& cancellation) {
  const auto offset = [](wr::GeoPoint a, wr::GeoPoint b) {
    return std::pair{60. * wr::normalizeLongitude(b.longitude - a.longitude) *
                          std::cos((a.latitude + b.latitude) * radians * .5),
                     60. * (b.latitude - a.latitude)};
  };
  const auto orientation = [&](wr::GeoPoint a, wr::GeoPoint b, wr::GeoPoint c) {
    const auto [x, y] = offset(a, b);
    const auto [u, v] = offset(a, c);
    return x * v - y * u;
  };
  std::vector<const wr::RouteLeg*> sailed;
  std::vector<double> lengths;
  for (const auto& leg : legs) {
    if (leg.stationaryWait) continue;
    const auto length = wr::distanceNm(leg.start, leg.end);
    if (length < .002) continue;
    sailed.push_back(&leg);
    lengths.push_back(length);
  }
  for (std::size_t i = 0; i < sailed.size(); ++i) {
    if (cancellation.cancelled()) return true;
    const auto& a = *sailed[i];
    for (std::size_t j = i + 2; j < sailed.size(); ++j) {
      const auto& b = *sailed[j];
      const auto reach = lengths[i] + lengths[j] + .01;
      if (std::abs(b.start.latitude - a.start.latitude) * 60. > reach ||
          wr::distanceNm(a.start, b.start) > reach) continue;
      if (orientation(a.start, a.end, b.start) * orientation(a.start, a.end, b.end) < -1e-9 &&
          orientation(b.start, b.end, a.start) * orientation(b.start, b.end, a.end) < -1e-9)
        return true;
    }
  }
  return false;
}

class Search {
  const wr::RoutingRequest& request_;
  const wr::RoutingEnvironment& environment_;
  const wr::LandAndBoundaryProvider* land_;
  const wr::LandAndBoundaryProvider* shorelineHints_;
  wr::PolarPerformanceModel fallback_;
  const wr::VesselPerformanceModel& performance_;
  const Clock::time_point began_{Clock::now()};
  const double length_;
  const double bearing_;
  Result result_;
  wr::RoutingResult& route_{result_.route};
  wr::RoutingDiagnostics& diagnostics_{route_.diagnostics};
  wr::RoutingStatus dataFailure_{wr::RoutingStatus::SearchIncomplete};
  std::optional<corridor_routing::WayfinderGeography> guide_;
  std::optional<DepartureField> departure_;
  std::optional<corridor_routing::ArrivalGuide> arrival_;
  std::optional<corridor_routing::ForecastField> forecast_;
  std::optional<corridor_routing::ConnectedWaterGuide> connected_;
  std::optional<corridor_routing::ChannelGuide> channel_;
  std::vector<wr::GeoPoint> visibility_;
  std::vector<Label> visibilityPrefix_;
  std::vector<double> polarAngles_;
  std::vector<Label> labels_;
  std::map<long long, std::vector<std::size_t>> layers_;
  const Resolution* resolution_{};
  Seconds best_{};
  Seconds closestTime_{};
  wr::GeoPoint closestPosition_{};
  std::size_t closestLabel_{root};
  unsigned blockedProbes_{};
  double bestQuality_{std::numeric_limits<double>::infinity()};
  wr::RoutingPreviewPublisher preview_{request_};
  Clock::time_point lastProgress_{};
  unsigned attempt_{};
  unsigned rejectedApproaches_{};
  unsigned rejectedReplays_{};
  std::string firstReplayRejection_;
  std::size_t rejectionRevision_{};
  std::optional<Seconds> firstRejectedInSweep_;
  std::map<wr::TimePoint, std::vector<wr::RouteLeg>> rejectedMotions_;
  std::vector<std::size_t> prefixCheck_;
  std::optional<Resolution> memoryRetry_;
  std::uint64_t retryCeiling_{};
  double memoryRetryProgress_{};
  double sweepClosest_{};
  unsigned stagnantClimatologySweeps_{};
  std::uint64_t loopRejectedMotions_{};
  std::size_t labelsCompacted_{};
  bool detourRanking_{};
  bool allowClimatologyRetry_{};
  // The retry reserves room for a small sailing prefix inside the same label
  // allowance. Geometry alone never adds a sailing leg.
  const std::function<bool(wr::GeoPoint)>* strictCourse_{};
  const std::function<bool()>* retryAllowed_{};
  const std::uint64_t channelReserve_{};
  const std::uint64_t prefixReserve_{};
  std::vector<Label> channelPrefix_;
  std::optional<corridor_routing::ChannelGuide> repairChannel_;
  bool channelActive_{};
  bool propagatingFromChannel_{};
  double checkpointRemaining_{std::numeric_limits<double>::infinity()};

  std::uint64_t liveLimit() const {
    return request_.limits.maximumRetainedStates - prefixReserve_;
  }

  bool ordinaryWorkSpent() const {
    return channelReserve_ && !channelActive_ &&
        diagnostics_.generatedStates >= request_.limits.maximumGeneratedStates - channelReserve_;
  }

  void keepChannelPrefix() {
    if (!strictCourse_ || channelActive_ || !route_.legs.empty() || closestLabel_ == root ||
        !shorelineHints_ || request_.cancellation.cancelled() ||
        hasRejectedPrefix(closestLabel_))
      return;
    const auto& label = labels_[closestLabel_];
    const auto& point = label.state.position;
    if (label.remaining >= checkpointRemaining_ || label.remaining > 150. ||
        label.remaining < .25 || !(*strictCourse_)(point) ||
        wr::distanceNm(request_.start, point) < 1.)
      return;
    std::vector<std::size_t> chain;
    for (auto at = closestLabel_; at != root && chain.size() < prefixReserve_;
         at = labels_[at].parent) chain.push_back(at);
    if (chain.empty() || labels_[chain.back()].parent != root) return;
    channelPrefix_.clear();
    channelPrefix_.reserve(chain.size());
    for (auto at = chain.rbegin(); at != chain.rend(); ++at)
      channelPrefix_.push_back(labels_[*at]);
    for (std::size_t i = 1; i < channelPrefix_.size(); ++i)
      channelPrefix_[i].parent = i - 1;
    checkpointRemaining_ = label.remaining;
  }

  void recoverThroughChannel(Resolution resolution) {
    if (channelPrefix_.size() < 2 || !route_.legs.empty() || request_.cancellation.cancelled() ||
        !shorelineHints_ || !land_ || diagnostics_.generatedStates >= request_.limits.maximumGeneratedStates)
      return;
    if (retryAllowed_ && !(*retryAllowed_)()) return;
    channelActive_ = true;
    // The geometry is looked up from a sailing state on a retained branch.
    // Back up to earlier states if the leading state can't sail the first turn.
    const auto anchor = channelPrefix_.back().state.position;
    std::vector<std::size_t> starts{channelPrefix_.size() - 1};
    for (double back : {4., 9.}) {
      for (auto i = channelPrefix_.size()-1; i > 0; --i) {
        const auto point = channelPrefix_[i].state.position;
        if (wr::distanceNm(anchor, point) >= back && (*strictCourse_)(point)) {
          if (!std::ranges::count(starts, i)) starts.push_back(i);
          break;
        }
      }
    }
    // Keep a long continuation within the same short retry allowance.
    // Closer approaches keep more alternatives for the final tack.
    if (checkpointRemaining_ > 60.) {
      resolution.width = 5;
      resolution.headingSpacing = 20;
    }
    const auto originalStalls = stagnantClimatologySweeps_;
    stagnantClimatologySweeps_ = 0;
    const auto allowance = std::min(channelReserve_, request_.limits.maximumGeneratedStates -
                                                       diagnostics_.generatedStates);
    const auto hardStop = diagnostics_.generatedStates + allowance;
    unsigned tested = 0;
    const auto beginWork = diagnostics_.generatedStates;
    resolution.recovery = true;
    resolution.localFinish = true;
    resolution.forecastWeight = 0.;
    for (const auto index : starts) {
      if (request_.cancellation.cancelled() || diagnostics_.generatedStates >= hardStop) break;
      if (std::any_of(channelPrefix_.begin()+1, channelPrefix_.begin()+index+1,
          [&](const auto& label) { return rejectedMotion(label.leg); }))
        continue;
      auto local = request_;
      local.start = channelPrefix_[index].state.position;
      if (!(*strictCourse_)(local.start) || wr::distanceNm(local.start, local.destination) > 150. ||
          !shorelineHints_->segmentForbidden(local.start, local.destination,
                                             request_.constraints.landSafetyMarginNm))
        continue;
      repairChannel_.emplace(local, *shorelineHints_);
      if (!repairChannel_->available()) continue;
      ++tested;
      const auto stoppedAt = diagnostics_.generatedStates;
      const auto ways = repairChannel_->waypoints();
      std::ostringstream detail;
      detail << "Wayfinder channel retry seed " << tested << " at " << local.start.latitude
             << "," << local.start.longitude << " forecast hour "
             << (channelPrefix_[index].state.time-request_.departure).count()/3600.
             << " with " << ways.size() << " guide turns";
      diagnostics_.stageStopReasons.push_back(detail.str());
      // Keep work for the other seeds if this one keeps returning to the same bank.
      const auto unused = hardStop - stoppedAt;
      retryCeiling_ = stoppedAt + (tested < starts.size() ? std::max<std::uint64_t>(1, unused * 2 / 3) : unused);
      visibility_ = ways;
      channelConnections_ = 0;
      sweep(resolution, 4, index);
      diagnostics_.stageStopReasons.emplace_back("Wayfinder channel retry used " +
          std::to_string(diagnostics_.generatedStates-stoppedAt) + " proposals and sailed " +
          std::to_string(channelConnections_) + " checked guide connections");
      retryCeiling_ = 0;
      if (!route_.legs.empty()) break;
      stagnantClimatologySweeps_ = 0;
    }
    repairChannel_.reset();
    propagatingFromChannel_ = false;
    channelActive_ = false;
    if (route_.legs.empty()) stagnantClimatologySweeps_ = originalStalls;
    if (tested) diagnostics_.stageStopReasons.emplace_back("Wayfinder channel work " +
        std::to_string(diagnostics_.generatedStates-beginWork) + "/" + std::to_string(allowance) +
        " proposals on " + std::to_string(tested) + " retained branches");
  }
  unsigned channelConnections_{};

  void publishLayer(wr::TimePoint time) {
    const auto now = Clock::now();
    if (request_.progress && now - lastProgress_ >= std::chrono::milliseconds{500}) {
      lastProgress_ = now;
      request_.progress({wr::RoutingProgressStage::ForwardIsochrone, attempt_, 0,
          diagnostics_.generatedStates, labels_.size(), diagnostics_.landChecks,
          diagnostics_.closestApproachNm, request_.options.routingEffortPercent,
          time});
    }
    preview_.publish([&] {
      wr::RoutingPreview view;
      view.time = time;
      for (auto at = closestLabel_; at != root &&
           view.path.size() < wr::RoutingPreviewPublisher::maximumPathPoints;
           at = labels_[at].parent)
        view.path.push_back(labels_[at].state.position);
      std::reverse(view.path.begin(), view.path.end());
      return view;
    });
  }

  bool allowanceExhausted() const {
    return request_.cancellation.cancelled() ||
           ordinaryWorkSpent() ||
           stagnantClimatologySweeps_ >= 2 ||
           diagnostics_.generatedStates >= request_.limits.maximumGeneratedStates ||
           (retryCeiling_ && diagnostics_.generatedStates >= retryCeiling_);
  }

  bool stopped() const {
    return allowanceExhausted() ||
           labels_.size() >= liveLimit();
  }

  void recordArrivalRejection(Seconds elapsed) {
    if (!firstRejectedInSweep_ || elapsed < *firstRejectedInSweep_)
      firstRejectedInSweep_ = elapsed;
  }

  bool hasRejectedPrefix(std::size_t index) {
    if (!rejectionRevision_) return false;
    prefixCheck_.clear();
    for (; !labels_[index].invalidPrefix &&
           labels_[index].checkedRejections != rejectionRevision_;
         index = labels_[index].parent) {
      labels_[index].checkedRejections = rejectionRevision_;
      prefixCheck_.push_back(index);
      if (labels_[index].parent == root) break;
    }
    const bool invalid = labels_[index].invalidPrefix;
    for (auto at : prefixCheck_) labels_[at].invalidPrefix = invalid;
    return invalid;
  }

  bool rejectedMotion(const wr::RouteLeg& leg) const {
    const auto found = rejectedMotions_.find(leg.startTime);
    if (found == rejectedMotions_.end()) return false;
    return std::ranges::any_of(found->second, [&](const auto& prior) {
      return prior.endTime == leg.endTime && prior.start == leg.start && prior.end == leg.end &&
             prior.courseThroughWaterDegrees == leg.courseThroughWaterDegrees &&
             prior.propulsionMode == leg.propulsionMode && prior.profileRole == leg.profileRole &&
             prior.profileIdentity == leg.profileIdentity && prior.sailPlan == leg.sailPlan &&
             prior.tackTransition == leg.tackTransition && prior.gybeTransition == leg.gybeTransition &&
             prior.propulsionTransition == leg.propulsionTransition &&
             prior.integrationMaximumSlice == leg.integrationMaximumSlice;
    });
  }

  double score(const in::MotionState& state, double remaining) const {
    double estimate = guide_ ? guide_->estimate(state.position, remaining, true) : remaining;
    if (departure_) estimate = departure_->guidance(state.position,
        wr::distanceNm(request_.start, state.position), estimate).first;
    if (request_.departureGuide && request_.departureGuide->remainingNm)
      estimate = request_.departureGuide->remainingNm(state.position);
    if (arrival_) estimate = arrival_->estimate(state.position, remaining, estimate);
    if (connected_ && connected_->available() && remaining > 12. &&
        wr::distanceNm(request_.start, state.position) > 20.) {
      const auto water = connected_->estimate(state.position, remaining, remaining);
      estimate = std::max(estimate, detourRanking_ ? water
          : std::min(1.18 * remaining + 16., water));
    }
    if (repairChannel_ && propagatingFromChannel_)
      estimate = repairChannel_->estimate(state.position, remaining);
    if (forecast_ && resolution_->forecastWeight != 0. && remaining > 60. &&
        wr::distanceNm(request_.start, state.position) > 30.) {
      if (const auto seconds = forecast_->estimate(state.position, state.time - request_.departure))
        estimate += resolution_->forecastWeight *
            std::clamp(*seconds / 540. - remaining, -.38 * remaining, .7 * remaining);
    }
    // Time layers already account for elapsed time. A small tie-breaker avoids
    // zigzagging when neighbouring positions are almost equally promising.
    return estimate + .015 * state.manoeuvres;
  }

  bool retain(std::size_t parent, in::MotionCandidate candidate) {
    if (labels_.size() >= liveLimit() ||
        hasRejectedPrefix(parent) || rejectedMotion(candidate.leg))
      return false;
    const auto& state = candidate.state;
    if (propagatingFromChannel_ && !(*strictCourse_)(state.position)) return false;
    if (state.time >= request_.departure + request_.limits.maximumRouteDuration)
      request_.notePassageDurationBoundary();
    if (!valid(state.position) ||
        wr::distanceNm(request_.start, state.position) > request_.limits.maximumExplorationDistanceNm ||
        state.time >= request_.departure + best_)
      return false;
    if (loops(labels_, parent, candidate.leg)) {
      ++result_.rejectedLoops;
      ++loopRejectedMotions_;
      return false;
    }
    const auto toGo = wr::distanceNm(state.position, request_.destination);
    sweepClosest_ = std::min(sweepClosest_, toGo);
    if (toGo < diagnostics_.closestApproachNm) {
      diagnostics_.closestApproachNm = toGo;
      closestTime_ = state.time - request_.departure;
      closestPosition_ = state.position;
      closestLabel_ = labels_.size();
    }
    const auto index = (state.time - request_.departure).count() / resolution_->quantum.count();
    layers_[index].push_back(labels_.size());
    const auto& previous = labels_[parent];
    const auto legLength = wr::distanceNm(candidate.leg.start, candidate.leg.end);
    const auto sailed = previous.sailed + legLength;
    const auto departureDistance = wr::distanceNm(request_.start, state.position);
    auto reversals = previous.reversals;
    if (previous.parent != root && !previous.leg.stationaryWait &&
        !candidate.leg.stationaryWait && legLength >= .04 &&
        wr::distanceNm(previous.leg.start, previous.leg.end) >= .04 &&
        std::abs(wr::angularDifferenceDegrees(candidate.leg.courseOverGroundDegrees,
            previous.leg.courseOverGroundDegrees)) >= 150.) ++reversals;
    const double mileageWeight = resolution_->recovery ? .65 : length_ > 450. ? .23 : .08;
    const double reversalWeight = resolution_->recovery ? .9 : length_ > 450. ? .35 : .15;
    const auto ranking = score(state, toGo) +
        mileageWeight * std::max(0., sailed - departureDistance) + reversalWeight * reversals;
    labels_.push_back({std::move(candidate.state), parent, std::move(candidate.leg),
                       toGo, ranking, sailed, reversals});
    diagnostics_.retainedStates = std::max<std::uint64_t>(diagnostics_.retainedStates, labels_.size());
    return true;
  }

  bool arrived(std::size_t at, in::MotionCandidate final) {
    const auto elapsed = final.state.time - request_.departure;
    if (elapsed > best_ || wr::distanceNm(final.state.position, request_.destination) > .001)
      return false;
    if (hasRejectedPrefix(at)) return false;
    if (loops(labels_, at, final.leg)) {
      ++result_.rejectedLoops;
      ++rejectedApproaches_;
      recordArrivalRejection(elapsed);
      return false;
    }
    const auto reversals = labels_[at].reversals;
    std::vector<wr::RouteLeg> legs;
    std::vector<std::size_t> ancestry;
    legs.push_back(std::move(final.leg));
    double trackLength = wr::distanceNm(legs.back().start, legs.back().end);
    for (; labels_[at].parent != root; at = labels_[at].parent) {
      const auto& leg = labels_[at].leg;
      trackLength += wr::distanceNm(leg.start, leg.end);
      legs.push_back(leg);
      ancestry.push_back(at);
    }
    const auto quality = elapsed.count() + 35. * final.state.manoeuvres +
                        8. * std::max(0., trackLength - length_);
    if (elapsed == best_ && quality >= bestQuality_) return false;
    std::reverse(legs.begin(), legs.end());
    const auto waterDistance = guide_ ? guide_->estimate(request_.start, length_, true) : length_;
    // A series of near reversals can double back on parallel chords without
    // crossing them. Allow genuine shape-changing detours and ordinary tacks.
    const bool repeatedlyBacktracks = reversals >= 6 &&
        trackLength > std::max(2.5 * waterDistance, waterDistance + 8.);
    if (repeatedlyBacktracks || crossesTrack(legs, request_.cancellation)) {
      ++result_.rejectedLoops;
      ++rejectedApproaches_;
      recordArrivalRejection(elapsed);
      return false;
    }
    if (diagnostics_.validationSamples >= request_.limits.maximumValidationSamples)
      return false;
    auto replay = request_;
    replay.limits.maximumValidationSamples -= diagnostics_.validationSamples;
    if (land_) land_->prepareValidationRoute(legs, request_.constraints.landSafetyMarginNm);
    auto validation = wr::RouteValidator{}.validate(replay, environment_, performance_, legs);
    diagnostics_.validationSamples += validation.samples;
    if (!validation.passed) {
      if (request_.cancellation.cancelled()) return false;
      ++rejectedReplays_;
      recordArrivalRejection(elapsed);
      const auto failed = validation.acceptedPrefixLegs;
      if (rejectedReplays_ == 1) {
        std::ostringstream reason;
        reason << "First Wayfinder arrival rejected during replay at leg " << failed + 1
               << " (sailing hour "
               << (legs[std::min(failed, legs.size() - 1)].startTime -
                   request_.departure).count() / 3600.
               << "): " << validation.failureReason;
        firstReplayRejection_ = reason.str();
        diagnostics_.stageStopReasons.push_back(firstReplayRejection_);
      }
      // A replay failure of an already sailed leg invalidates routes sharing
      // that exact motion. Keep all other motions from its parent.
      if (failed < ancestry.size() &&
          (validation.failureReason == "route violates hard true-wind-angle bounds" ||
           validation.failureReason.find("requires a trajectory that forward replay misses") !=
               std::string::npos)) {
        auto& label = labels_[ancestry[ancestry.size() - 1 - failed]];
        label.invalidPrefix = true;
        if (rejectionRevision_ < 64 && !rejectedMotion(label.leg))
          rejectedMotions_[label.leg.startTime].push_back(label.leg);
        ++rejectionRevision_;
      }
      return false;
    }
    if (!result_.firstArrivalSeconds) {
      result_.firstArrivalSeconds = std::chrono::duration<double>(Clock::now() - began_).count();
      result_.firstPassage = elapsed;
    }
    best_ = elapsed;
    bestQuality_ = quality;
    route_.legs = std::move(legs);
    route_.validation = std::move(validation);
    route_.status = wr::RoutingStatus::Complete;
    route_.message = "Independently validated arrival";
    return true;
  }

  bool probe(std::size_t at, Seconds window) {
    if (stopped()) return false;
    const auto& state = labels_[at].state;
    const auto remaining = wr::distanceNm(state.position, request_.destination);
    if (at != 0 && remaining > 1. && !request_.environment.useCurrent && land_ &&
        land_->supportsLandRejectionGuidance() &&
        land_->segmentForbidden(state.position, request_.destination, 0.) && ++blockedProbes_ % 8)
      return false;
    ++result_.checkedArrivals;
    auto candidate = in::checkedConnection(request_, environment_, performance_, state,
        std::min(window, request_.departure + best_ - state.time), diagnostics_);
    if (!candidate) return false;
    const auto previousRejections = rejectedApproaches_;
    if (arrived(at, std::move(*candidate))) return true;
    if (!resolution_ || !resolution_->recovery || rejectedApproaches_ == previousRejections)
      return false;

    // A late turn back to the waypoint can cross the existing approach. Try
    // connecting before that turn while preserving the full track checks.
    for (unsigned i = 0; i < 3 && labels_[at].parent != root && !stopped(); ++i) {
      at = labels_[at].parent;
      auto& prior = labels_[at];
      if (prior.approachRetried || prior.remaining > 15. || hasRejectedPrefix(at)) break;
      prior.approachRetried = true;
      ++result_.checkedArrivals;
      auto shorter = in::checkedConnection(request_, environment_, performance_, prior.state,
          std::min(window * 2, request_.departure + best_ - prior.state.time), diagnostics_);
      if (shorter && arrived(at, std::move(*shorter))) return true;
    }
    return false;
  }

  void tryTwoLegs() {
    if (length_ > 70. || stopped()) return;
    const auto from = labels_.front().state;
    const auto weather = in::resolveEnvironment(request_, environment_, from.position, from.time);
    ++diagnostics_.weatherSamples;
    if (weather.failureStatus != wr::RoutingStatus::Complete) return;
    tryTwoBoards(0, weather.snapshot, Seconds{43200}, false);
  }

  bool tryTwoBoards(std::size_t at, const wr::EnvironmentalSnapshot& snapshot,
                    Seconds window, bool localFinish) {
    const auto from = labels_[at].state;
    const auto remaining = wr::distanceNm(from.position, request_.destination);
    const auto windFrom = wr::vectorDirectionToDegrees(snapshot.wind.velocity) + 180.;
    const auto tws = wr::vectorMagnitudeKnots(snapshot.wind.velocity);
    const auto bearing = wr::initialBearingDegrees(from.position, request_.destination);
    const auto axis = wr::speedDirectionToVector(1., bearing);
    const bool upwind = std::abs(wr::angularDifferenceDegrees(windFrom, bearing)) < 50.;
    const bool downwind = std::abs(wr::angularDifferenceDegrees(windFrom, bearing)) > 140.;
    if (!upwind && (!downwind || localFinish)) return false;
    struct Course {
      double heading{}, along{}, across{};
    };
    std::array<Course, 2> courses{};
    for (double angle = request_.constraints.minimumTrueWindAngleDegrees;
         angle <= request_.constraints.maximumTrueWindAngleDegrees; angle += .5) {
      for (const auto& performance : performance_.candidatesAt(from.position, from.time, tws,
              angle, snapshot.waves, from.mode, from.modeDuration)) {
        if (!performance.valid || performance.mode != wr::PropulsionMode::Sail) continue;
        if (localFinish && !wr::sailingAngleAllowed(request_, performance_, from.position,
                from.time, tws, angle, snapshot.waves, performance.mode, performance.role))
          continue;
        for (const auto heading : {windFrom + angle, windFrom - angle}) {
          const auto water = wr::speedDirectionToVector(performance.speedThroughWaterKnots, heading);
          const auto east = water.eastKnots + snapshot.current.velocity.eastKnots;
          const auto north = water.northKnots + snapshot.current.velocity.northKnots;
          const auto along = east * axis.eastKnots + north * axis.northKnots;
          const auto across = east * axis.northKnots - north * axis.eastKnots;
          auto& course = courses[across < 0.];
          if (std::abs(across) > .1 && along > course.along) course = {heading, along, across};
        }
      }
    }
    const auto [one, other] = courses;
    if (one.along <= 0. || other.along <= 0.) return false;
    for (const auto [first, second] : {std::pair{one, other}, std::pair{other, one}}) {
      const double hours = remaining / (first.along - first.across * second.along / second.across);
      for (double factor : {1., .94, 1.06, .80, 1.20}) {
        if (stopped()) return false;
        const double seconds = hours * 3600. * factor;
        if (!std::isfinite(seconds) || seconds >= best_.count()) continue;
        const Seconds duration{static_cast<long>(std::lround(seconds))};
        if (duration < Seconds{30} || duration >= best_) continue;
        if (localFinish && (duration >= window ||
            from.time + duration >= request_.departure + best_))
          continue;
        ++diagnostics_.generatedStates;
        auto motions = in::checkedMotion(request_, environment_, performance_, from, first.heading,
            duration, Seconds{300}, diagnostics_, &dataFailure_);
        for (auto& motion : motions) {
          if (stopped()) break;
          if (localFinish && loops(labels_, at, motion.leg)) continue;
          labels_.push_back({std::move(motion.state), at, std::move(motion.leg), 0., 0.});
          const auto turn = labels_.size() - 1;
          bool linked = false;
          if (localFinish) {
            const auto& turnState = labels_[turn].state;
            labels_[turn].reversals = labels_[at].reversals;
            ++result_.checkedArrivals;
            auto last = in::checkedConnection(request_, environment_, performance_, turnState,
                std::min(window - duration, request_.departure + best_ - turnState.time), diagnostics_);
            linked = last && arrived(turn, std::move(*last));
          } else {
            probe(turn, window);
          }
          labels_.pop_back();
          if (localFinish && linked) {
            diagnostics_.stageStopReasons.emplace_back("Wayfinder2 validated a two-tack final approach");
            return true;
          }
        }
      }
    }
    return false;
  }

  bool shore(wr::GeoPoint at, double buffer) const {
    const auto* coast = request_.departureGuide && shorelineHints_ ? shorelineHints_ : land_;
    return coast && coast->supportsLandRejectionGuidance() &&
        coast->segmentForbidden(at, at, request_.constraints.landSafetyMarginNm + buffer);
  }

  Seconds step(const Label& label) const {
    const auto& state = label.state;
    auto period = resolution_->openStep;
    if (propagatingFromChannel_ && repairChannel_->heading(state.position))
      period = std::min(period, resolution_->coastalStep);
    if (request_.departureGuide && request_.departureGuide->heading &&
        request_.departureGuide->heading(state.position))
      period = resolution_->quantum;
    else if (resolution_->fineTiming || label.remaining < (length_ > 300. ? 30. : 6.) ||
        (length_ > 300. && wr::distanceNm(request_.start, state.position) < 12.) ||
        shore(state.position, length_ > 300. ? 9. : 3.)) {
      period = resolution_->coastalStep;
      if (label.remaining < 3. || shore(state.position, 1.2))
        period = resolution_->quantum;
    }
    if (label.remaining < period.count() / 270.)
      period = std::max(resolution_->quantum, period / 2);
    // Offshore labels rendezvous at common times even if their coastal
    // departure took a different number of short moves.
    const auto elapsed = state.time - request_.departure;
    auto duration = period - elapsed % period;
    if (duration < resolution_->quantum) duration += period;
    return std::min(duration, request_.departure + best_ - state.time);
  }

  std::vector<double> headings(const in::MotionState& state,
                               const wr::EnvironmentalSnapshot& weather) const {
    std::vector<double> result;
    const auto add = [&](double heading) {
      heading = wr::normalizeHeading(heading);
      if (std::ranges::none_of(result, [&](double prior) {
            return std::abs(wr::angularDifferenceDegrees(prior, heading)) < .45;
          })) result.push_back(heading);
    };
    const auto direct = wr::initialBearingDegrees(state.position, request_.destination);
    if (guide_) {
      if (const auto channel = guide_->channelHeading(state.position)) add(*channel);
    }
    if (channel_) {
      if (const auto heading = channel_->heading(state.position)) add(*heading);
    }
    if (departure_) {
      const auto [estimate, launch] = departure_->guidance(state.position,
          wr::distanceNm(request_.start, state.position),
          wr::distanceNm(state.position, request_.destination));
      if (launch) add(*launch);
    }
    if (request_.departureGuide && request_.departureGuide->heading)
      if (const auto exitHeading = request_.departureGuide->heading(state.position))
        add(*exitHeading);
    if (repairChannel_ && propagatingFromChannel_)
      if (const auto heading = repairChannel_->heading(state.position)) add(*heading);
    add(direct);
    if (state.time != request_.departure) add(state.incomingHeading);
    const auto windFrom = wr::vectorDirectionToDegrees(weather.wind.velocity) + 180.;
    const auto tws = wr::vectorMagnitudeKnots(weather.wind.velocity);
    std::array<double, 2> velocity{-1., -1.}, angles{};
    for (double angle : polarAngles_) {
      if (angle < request_.constraints.minimumTrueWindAngleDegrees ||
          angle > request_.constraints.maximumTrueWindAngleDegrees) continue;
      for (const auto& speed : performance_.candidatesAt(state.position, state.time, tws, angle,
              weather.waves, state.mode, state.modeDuration)) {
        if (!speed.valid) continue;
        const auto projected = speed.speedThroughWaterKnots * std::cos(angle * radians);
        const auto side = unsigned(projected < 0.);
        if (std::abs(projected) > velocity[side]) {
          velocity[side] = std::abs(projected);
          angles[side] = angle;
        }
      }
    }
    for (unsigned side = 0; side < angles.size(); ++side) {
      if (velocity[side] <= 0.) continue;
      add(windFrom + angles[side]);
      add(windFrom - angles[side]);
    }
    for (unsigned offset = resolution_->headingSpacing; offset <= 180;
         offset += resolution_->headingSpacing) {
      add(direct + offset);
      add(direct - offset);
    }
    if (length_ > 450.) {
      for (double offset : {5., 10., 15., 25., 35.}) {
        add(direct + offset);
        add(direct - offset);
      }
    }
    return result;
  }

  void expand(std::size_t at) {
    const auto state = labels_[at].state;
    const auto remaining = labels_[at].remaining;
    const auto duration = step(labels_[at]);
    if (duration < resolution_->quantum) return;
    const auto weather = in::resolveEnvironment(request_, environment_, state.position, state.time);
    ++diagnostics_.weatherSamples;
    if (weather.failureStatus != wr::RoutingStatus::Complete) {
      dataFailure_ = weather.failureStatus;
      return;
    }
    const double trialDistance = duration.count() / 300.;
    if (remaining <= std::max(7., std::min(100., trialDistance * 2.))) {
      const auto window = std::max(duration * 2, Seconds{7200});
      if (!probe(at, window) && resolution_->localFinish && route_.legs.empty() &&
          remaining <= trialDistance && !labels_[at].triedTwoTacks) {
        labels_[at].triedTwoTacks = true;
        tryTwoBoards(at, weather.snapshot, window, true);
      }
    }
    unsigned edges = 0;
    const bool useWaterDistance = detourRanking_ &&
        connected_ && connected_->available();
    const auto repairActive = repairChannel_ && propagatingFromChannel_;
    const auto estimate = [&](wr::GeoPoint position, double direct) {
      if (repairActive) return repairChannel_->estimate(position, direct);
      return useWaterDistance ? connected_->estimate(position, direct, direct) : direct;
    };
    const auto distanceRemaining = estimate(state.position, remaining);
    for (const auto point : visibility_) {
      const auto distance = wr::distanceNm(state.position, point);
      if (distance < .12 || distance > std::max(5., trialDistance * 1.25)) continue;
      const auto directRemaining = wr::distanceNm(point, request_.destination);
      const auto waypointRemaining = estimate(point, directRemaining);
      if (waypointRemaining > distanceRemaining - .045 ||
          land_->segmentForbidden(state.position, point, request_.constraints.landSafetyMarginNm))
        continue;
      ++diagnostics_.generatedStates;
      auto connection = in::checkedWaypointConnection(request_, environment_, performance_,
          state, point, std::max(Seconds{7200}, duration * 2), diagnostics_);
      if (connection) {
        if (wr::distanceNm(connection->state.position, request_.destination) <= .001)
          arrived(at, std::move(*connection));
        else if (connection->state.time - state.time >= resolution_->quantum &&
                 retain(at, std::move(*connection)) && repairActive)
          ++channelConnections_;
      }
      if (++edges >= 2 || stopped()) break;
    }

    const auto allHeadings = headings(state, weather.snapshot);
    const auto slice = std::min(Seconds{600}, std::max(Seconds{120}, duration / 4));
    const auto tws = wr::vectorMagnitudeKnots(weather.snapshot.wind.velocity);
    const auto current = weather.snapshot.current.velocity;
    struct Trial {
      double heading, rank, course;
    };
    std::vector<Trial> trials;
    const bool startingArea = wr::distanceNm(request_.start, state.position) < 14.;
    const bool openWater = duration >= Seconds{5400} && remaining > 20. &&
        !startingArea && !shore(state.position, 7.);
    const bool selectiveCoast = !openWater && !resolution_->thoroughCoastal &&
        length_ > 10. && (startingArea || remaining > 4.);
    for (const auto heading : allHeadings) {
      const auto twa = wr::trueWindAngleDegrees(weather.snapshot.wind.velocity, heading);
      const auto speeds = performance_.candidatesAt(state.position, state.time, tws, twa,
          weather.snapshot.waves, state.mode, state.modeDuration);
      double speed = 0.;
      for (const auto& candidate : speeds)
        if (candidate.valid) speed = std::max(speed, candidate.speedThroughWaterKnots);
      if (speed <= .05) continue;
      if (!openWater && !selectiveCoast) {
        trials.push_back({heading, 0., heading});
        continue;
      }
      const auto water = wr::speedDirectionToVector(speed, heading);
      const wr::Vector2 ground{water.eastKnots + current.eastKnots, water.northKnots + current.northKnots};
      const auto course = wr::vectorDirectionToDegrees(ground);
      auto projected = state;
      projected.position = wr::destinationPoint(state.position, course,
          wr::vectorMagnitudeKnots(ground) * duration.count() / 3600.);
      projected.time += duration;
      const auto rank = score(projected, wr::distanceNm(projected.position, request_.destination));
      trials.push_back({heading, rank, course});
    }
    if (openWater || selectiveCoast)
      std::stable_sort(trials.begin(), trials.end(), [](const auto& a, const auto& b) {
        return a.rank < b.rank;
      });
    const auto direct = wr::initialBearingDegrees(state.position, request_.destination);
    std::array<unsigned, 3> sectors{};
    unsigned accepted = 0;
    for (const auto& trial : trials) {
      if (stopped()) return;
      const auto offset = wr::angularDifferenceDegrees(trial.course, direct);
      const unsigned sector = offset < -22. ? 0 : offset > 22. ? 2 : 1;
      if (openWater && sectors[sector] >= (resolution_->offshoreChoices + 2) / 3) continue;
      if (selectiveCoast && sectors[sector] >= 3) continue;
      ++diagnostics_.generatedStates;
      auto motions = in::checkedMotion(request_, environment_, performance_, state, trial.heading,
          duration, slice, diagnostics_, &dataFailure_);
      const bool producedMotion = !motions.empty();
      bool retainedMotion = false;
      for (auto& motion : motions)
        retainedMotion = retain(at, std::move(motion)) || retainedMotion;
      if (detourRanking_ ? retainedMotion : producedMotion) {
        ++sectors[sector];
        ++accepted;
      }
      if (openWater && accepted >= resolution_->offshoreChoices) break;
      if (selectiveCoast && accepted >= 8) break;
    }
    if (request_.options.allowWaiting && !stopped()) {
      const auto hold = std::min({resolution_->coastalStep,
          request_.options.maximumWait - state.waitDuration, duration});
      if (hold >= resolution_->quantum) {
        ++diagnostics_.generatedStates;
        if (auto waiting = in::checkedWait(request_, environment_, state, hold, diagnostics_))
          retain(at, std::move(*waiting));
      }
    }
  }

  // Spatial coarsening is an approximation within a single future layer.
  // It cannot use an earlier arrival to suppress a later weather opportunity.
  // Keep both tacks and protect distinct modes and timed holds inside cells.
  std::vector<std::size_t> select(std::vector<std::size_t> layer) {
    const auto rank = [&](auto a, auto b) {
      return std::pair{labels_[a].score, a} < std::pair{labels_[b].score, b};
    };
    std::stable_sort(layer.begin(), layer.end(), rank);
    std::vector<std::size_t> selected, reserve;
    const auto grid = std::clamp(resolution_->openStep.count() / 2100., .045, 15.);
    using Key = std::tuple<int, int, wr::PropulsionMode, wr::ProfileRole,
                           wr::Tack, int, bool, bool, int>;
    std::set<Key> cells;
    std::map<int, unsigned> sides;
    const auto regionWidth = length_ > 450. ? 38. : std::max(2. * grid, .15);
    const auto perRegion = length_ > 450. ? std::max(3u, resolution_->width / 5)
                                        : (resolution_->width * 2 + 2) / 3;
    for (auto index : layer) {
      if (hasRejectedPrefix(index)) continue;
      const auto& label = labels_[index];
      const auto& state = label.state;
      const auto theta = (wr::initialBearingDegrees(request_.start, state.position) - bearing_) * radians;
      const auto distance = wr::distanceNm(request_.start, state.position);
      const double across = distance * std::sin(theta);
      const double along = distance * std::cos(theta);
      const auto scale = std::min({grid, std::clamp(label.remaining * .07, .05, grid),
          length_ > 120. && distance < 30. ? .28 : grid});
      const auto x = int(std::floor(along / scale)), y = int(std::floor(across / scale));
      const auto elapsed = (state.time - request_.departure).count() % resolution_->quantum.count();
      const Key key{x, y, state.mode, state.role, state.tack, state.sailPlan,
                    label.leg.stationaryWait, state.departureEgressActive,
                    int(2 * elapsed / resolution_->quantum.count())};
      if (!cells.insert(key).second) {
        ++diagnostics_.pruned.duplicate;
        continue;
      }
      const auto side = int(std::floor(across / regionWidth + .5));
      const auto region = length_ > 450. && distance > 30. && label.remaining > 35.
          ? side : std::clamp(side, -2, 2);
      if (++sides[region] > perRegion) {
        reserve.push_back(index);
        continue;
      }
      selected.push_back(index);
      if (selected.size() >= resolution_->width) break;
    }
    for (auto index : reserve) {
      if (selected.size() >= resolution_->width) break;
      selected.push_back(index);
    }
    return selected;
  }

  // Once a layer is processed, only queued states and their ancestors can
  // participate in another route. Keep the closest prefix for diagnostics.
  // Compact in place so a longer passage can reuse its original label budget.
  void compactInactiveLabels() {
    const auto size = labels_.size();
    std::vector<std::size_t> mapped(size, root);
    const auto mark = [&](std::size_t index) {
      while (index != root && mapped[index] == root) {
        mapped[index] = 0;
        index = labels_[index].parent;
      }
    };
    for (const auto& [time, layer] : layers_)
      for (auto index : layer) mark(index);
    mark(closestLabel_);

    std::size_t kept = 0;
    for (std::size_t index = 0; index < size; ++index) {
      if (mapped[index] == root) continue;
      mapped[index] = kept;
      if (index != kept) labels_[kept] = std::move(labels_[index]);
      auto& parent = labels_[kept].parent;
      if (parent != root) parent = mapped[parent];
      ++kept;
    }
    for (auto& [time, layer] : layers_)
      for (auto& index : layer) index = mapped[index];
    if (closestLabel_ != root) closestLabel_ = mapped[closestLabel_];
    labels_.resize(kept);
    labelsCompacted_ += size - kept;
  }

  void sweep(const Resolution& resolution, unsigned improvementLayers,
             std::size_t channelSeed = root) {
    resolution_ = &resolution;
    layers_.clear();
    labels_.clear();
    closestLabel_ = root;
    sweepClosest_ = length_;
    firstRejectedInSweep_.reset();
    const auto rejectionsAtStart = rejectedApproaches_ + rejectedReplays_;
    in::MotionState start;
    start.position = request_.start;
    start.time = request_.departure;
    start.departureEgressActive = land_ && request_.constraints.landSafetyMarginNm > 0 &&
        land_->distanceToForbiddenNm(start.position) < request_.constraints.landSafetyMarginNm;
    propagatingFromChannel_ = channelSeed != root;
    if (propagatingFromChannel_) {
      labels_.assign(channelPrefix_.begin(), channelPrefix_.begin()+channelSeed+1);
      const auto elapsed = labels_.back().state.time - request_.departure;
      layers_[elapsed.count()/resolution.quantum.count()].push_back(labels_.size()-1);
    } else {
      labels_.push_back({std::move(start), root, {}, length_, length_});
      layers_[0].push_back(0);
    }
    if (!propagatingFromChannel_ && !resolution.recovery && !visibilityPrefix_.empty() &&
        std::ranges::none_of(visibilityPrefix_, [&](const auto& label) {
          return label.invalidPrefix || rejectedMotion(label.leg);
        }) &&
        visibilityPrefix_.size() < liveLimit() &&
        visibilityPrefix_.back().state.time < request_.departure + best_) {
      for (const auto& label : visibilityPrefix_) labels_.push_back(label);
      const auto& state = labels_.back().state;
      const auto elapsed = state.time - request_.departure;
      layers_[elapsed.count() / resolution.quantum.count()].push_back(labels_.size() - 1);
    }
    ++attempt_;
    const bool guard = !request_.passageDurationLimit && (detourRanking_ || length_ > 450.);
    struct ProgressWindow {
      Seconds began;
      std::uint64_t generated;
      double remaining;
      std::uint64_t loopRejections;
    };
    std::optional<ProgressWindow> seasonalWindow;
    unsigned afterArrival = 0;
    const auto labelLimit = liveLimit();
    const auto compactionThreshold = labelLimit - labelLimit / 8;
    auto nextCompaction = compactionThreshold;
    const bool hadArrival = !route_.legs.empty();
    while (!layers_.empty() && !stopped()) {
      auto layer = layers_.extract(layers_.begin());
      const auto elapsed = Seconds{layer.key() * resolution.quantum.count()};
      if (elapsed >= best_) break;
      // Give promising approaches time to change weather or tack. If this
      // sweep keeps returning rejected arrivals, try a different resolution.
      if (length_ >= 100. && route_.legs.empty() && firstRejectedInSweep_ &&
          rejectedApproaches_ + rejectedReplays_ - rejectionsAtStart >= 24 &&
          elapsed > *firstRejectedInSweep_ +
              (resolution.recovery ? std::chrono::hours{18} : std::chrono::hours{12}))
        break;
      ++result_.layers;
      const auto selected = select(std::move(layer.mapped()));
      for (const auto index : selected) {
        if (stopped()) break;
        if (hasRejectedPrefix(index)) continue;
        expand(index);
      }
      publishLayer(request_.departure + elapsed);
      if (guard && route_.legs.empty()) {
        const bool seasonalFrontier = !selected.empty() &&
            (detourRanking_ || sweepClosest_ <= length_ * .65) &&
            std::ranges::all_of(selected, [&](std::size_t index) {
              const auto& leg = labels_[index].leg;
              return !leg.stationaryWait &&
                     leg.windSource.source == wr::EnvironmentalSource::Climatology;
            });
        auto remaining = sweepClosest_;
        if (seasonalFrontier && detourRanking_ &&
            connected_ && connected_->available()) {
          remaining = std::numeric_limits<double>::infinity();
          for (auto index : selected) {
            const auto& label = labels_[index];
            remaining = std::min(remaining, connected_->estimate(
                label.state.position, label.remaining, label.remaining));
          }
        }
        const auto progressDistance = detourRanking_
            ? std::clamp(length_ * .01, .05, 5.) : 5.;
        if (!seasonalFrontier) {
          seasonalWindow.reset();
        } else if (!seasonalWindow || seasonalWindow->remaining - remaining >= progressDistance) {
          seasonalWindow = ProgressWindow{elapsed, diagnostics_.generatedStates, remaining,
                                          loopRejectedMotions_};
        } else if (elapsed - seasonalWindow->began >= std::chrono::days{7} &&
                   diagnostics_.generatedStates - seasonalWindow->generated >= 12000 &&
                   loopRejectedMotions_ > seasonalWindow->loopRejections) {
          ++stagnantClimatologySweeps_;
          diagnostics_.stageStopReasons.emplace_back(
              "Wayfinder yielded after at least seven simulated days and 12000 proposals "
              "without meaningful progress in climatology wind");
          break;
        }
      }
      if (!hadArrival && !route_.legs.empty() && ++afterArrival >= improvementLayers)
        break;
      if (detourRanking_ &&
          labels_.size() >= nextCompaction && !layers_.empty()) {
        compactInactiveLabels();
        const auto growth = std::max<std::uint64_t>(1, labelLimit / 16);
        nextCompaction = std::max(compactionThreshold,
            std::min<std::uint64_t>(labelLimit, labels_.size() + growth));
      }
    }
    diagnostics_.retainedStates = std::max<std::uint64_t>(
        diagnostics_.retainedStates, labels_.size() + channelPrefix_.size());
    if (route_.legs.empty() && labels_.size() >= liveLimit() &&
        resolution.width > 1 && length_ > 0.) {
      const auto progress = 1. - sweepClosest_ / length_;
      if (progress > memoryRetryProgress_) {
        memoryRetry_ = resolution;
        memoryRetryProgress_ = progress;
      }
    }
    if (closestLabel_ != root) {
      result_.closestTrack.clear();
      for (auto at = closestLabel_; at != root; at = labels_[at].parent)
        result_.closestTrack.push_back(labels_[at].state.position);
      std::reverse(result_.closestTrack.begin(), result_.closestTrack.end());
    }
    keepChannelPrefix();
    resolution_ = nullptr;
    propagatingFromChannel_ = false;
  }

  void retryWithoutForecastRanking(const Resolution& fallback) {
    if (!route_.legs.empty() || allowanceExhausted() ||
        !(memoryRetry_ || (forecast_ && forecast_->available()) ||
          (length_ > 0. && diagnostics_.closestApproachNm < .15 * length_)))
      return;

    auto retry = memoryRetry_.value_or(fallback);
    if (memoryRetry_) {
      // A sweep owns its labels. Narrow the next sweep in proportion to the
      // useful distance covered before that memory filled, keeping beam
      // allocations within the original per-sweep limit.
      const auto width = static_cast<unsigned>(retry.width * .8 * memoryRetryProgress_);
      retry.width = std::clamp(width, 1u, retry.width - 1);
      retry.offshoreChoices = std::min(retry.offshoreChoices, retry.width + 1);
      diagnostics_.stageStopReasons.emplace_back(
          "Wayfinder2 restarting a full sweep with a narrower beam");
    }
    if (forecast_ && forecast_->available())
      diagnostics_.stageStopReasons.emplace_back(
          "Wayfinder2 trying geographic ranking with live weather on every leg");
    retry.forecastWeight = 0.;
    retry.recovery = true;
    retry.localFinish = true;
    retryCeiling_ = diagnostics_.generatedStates + std::min(
        request_.limits.maximumGeneratedStates - diagnostics_.generatedStates,
        std::max<std::uint64_t>(1, request_.limits.maximumGeneratedStates / 3));
    sweep(retry, 4);
    if (route_.legs.empty() && diagnostics_.generatedStates >= retryCeiling_)
      diagnostics_.stageStopReasons.emplace_back("Wayfinder2 recovery reached its search allowance");
    retryCeiling_ = 0;
  }

  void recoverAroundLand(Resolution retry) {
    if (!route_.legs.empty())
      return;
    if (!loopRejectedMotions_ || request_.cancellation.cancelled() ||
        diagnostics_.generatedStates >= request_.limits.maximumGeneratedStates) {
      return;
    }
    const auto* shoreline = shorelineHints_ ? shorelineHints_ : land_;
    if (!shoreline || !shoreline->supportsLandRejectionGuidance()) {
      return;
    }
    if (!shoreline->segmentForbidden(request_.start, request_.destination,
                                    request_.constraints.landSafetyMarginNm)) {
      return;
    }
    using Detail = corridor_routing::ConnectedWaterGuide::Detail;
    connected_.emplace(request_, *shoreline, Detail::Budgeted);
    if (!connected_->available() && length_ > 450. && !request_.cancellation.cancelled()) {
      const auto priorQueries = connected_->queries();
      connected_.emplace(request_, *shoreline, Detail::WiderArrival, priorQueries);
      if (connected_->available())
        diagnostics_.stageStopReasons.emplace_back(
            "Wayfinder found a shoreline detour after extending detailed arrival coverage");
    }
    if (!connected_->available()) {
      if (!request_.cancellation.cancelled())
        diagnostics_.stageStopReasons.emplace_back(
            "Wayfinder could not link the endpoints within its shoreline guidance mesh");
      return;
    }
    detourRanking_ = true;
    visibility_ = connected_->route();
    // After a change of guide, allow one fresh progress window.
    stagnantClimatologySweeps_ = std::min(stagnantClimatologySweeps_, 1u);
    diagnostics_.stageStopReasons.emplace_back(
        "Wayfinder recovery prioritised distance around shoreline barriers");
    retry.localFinish = true;
    retry.recovery = true;
    retryCeiling_ = diagnostics_.generatedStates + std::min(
        request_.limits.maximumGeneratedStates - diagnostics_.generatedStates,
        std::max<std::uint64_t>(1, request_.limits.maximumGeneratedStates / 3));
    sweep(retry, 4);
    retryCeiling_ = 0;
  }

  void tryVisibilityRoute() {
    if (!land_ || !land_->supportsLandRejectionGuidance() || stopped()) return;
    const auto margin = request_.constraints.landSafetyMarginNm;
    const bool obstacle = land_->segmentForbidden(request_.start, request_.destination, margin);
    std::vector<wr::GeoPoint> skeleton;
    if (obstacle && length_ <= 105.) {
      channel_.emplace(request_, *land_);
      skeleton = channel_->waypoints();
      visibility_ = skeleton;
    } else if (obstacle && connected_ && connected_->available()) {
      skeleton = connected_->route();
      visibility_ = skeleton;
    } else if (!obstacle && length_ > 65.) {
      const auto divisions = int(std::ceil(length_ / 50.));
      for (int i = 1; i < divisions; ++i)
        skeleton.push_back(wr::destinationPoint(request_.start, bearing_, length_ * i / divisions));
    }
    if (skeleton.empty()) return;
    if (wr::distanceNm(skeleton.back(), request_.destination) > .001)
      skeleton.push_back(request_.destination);

    // Pull each visible chord as far along the static trace as it can reach.
    // The resulting skeleton is tried with the live forecast and actual boat.
    std::size_t parent = 0;
    for (std::size_t next = 0; next < skeleton.size() && !stopped();) {
      const auto state = labels_[parent].state;
      for (auto far = skeleton.size(); far-- > next;) {
        if (wr::distanceNm(state.position, skeleton[far]) <= 65. &&
            !land_->segmentForbidden(state.position, skeleton[far], margin)) {
          next = far;
          break;
        }
      }
      const auto finish = next + 1 == skeleton.size();
      if (finish && probe(parent, Seconds{57600})) {
        diagnostics_.stageStopReasons.emplace_back("Chronological visibility route validated");
        labels_.resize(1);
        return;
      }
      if (finish) break;
      ++diagnostics_.generatedStates;
      auto edge = in::checkedWaypointConnection(request_, environment_, performance_, state,
          skeleton[next], Seconds{57600}, diagnostics_);
      if (!edge || loops(labels_, parent, edge->leg) || edge->state.time >= request_.departure + best_)
        break;
      const auto remaining = wr::distanceNm(edge->state.position, request_.destination);
      const auto sailed = labels_[parent].sailed + wr::distanceNm(edge->leg.start, edge->leg.end);
      labels_.push_back({std::move(edge->state), parent, std::move(edge->leg),
                         remaining, remaining, sailed});
      parent = labels_.size() - 1;
      ++next;
    }
    if (parent != 0) {
      visibilityPrefix_.assign(labels_.begin() + 1, labels_.end());
      diagnostics_.stageStopReasons.emplace_back("Checked visibility prefix seeded a time layer");
    }
    labels_.resize(1);
  }

public:
  Search(const wr::RoutingRequest& request, const wr::RoutingEnvironment& environment,
         const wr::LandAndBoundaryProvider* shorelineHints,
         const std::function<bool(wr::GeoPoint)>* strictCourse = nullptr,
         const std::function<bool()>* retryAllowed = nullptr,
         bool allowClimatologyRetry = true)
      : request_(request), environment_(environment), land_(environment.landAndBoundaries.get()),
        shorelineHints_(shorelineHints),
        fallback_(request.vessel), performance_(environment.performance ? *environment.performance : fallback_),
        length_(wr::distanceNm(request.start, request.destination)),
        bearing_(wr::initialBearingDegrees(request.start, request.destination)),
        best_(request.limits.maximumRouteDuration), allowClimatologyRetry_(allowClimatologyRetry),
        strictCourse_(strictCourse), retryAllowed_(retryAllowed),
        channelReserve_(strictCourse ? std::min<std::uint64_t>(30000, request.limits.maximumGeneratedStates / 4) : 0),
        prefixReserve_(strictCourse ? std::min<std::uint64_t>(512, request.limits.maximumRetainedStates / 32) : 0) {}

  Result run() {
    const auto finish = [&](wr::RoutingStatus status, std::string message) {
      diagnostics_.retainedStates = std::max<std::uint64_t>(
          diagnostics_.retainedStates, labels_.size() + channelPrefix_.size());
      if (request_.cancellation.cancelled()) {
        route_.legs.clear();
        route_.validation = {};
        status = wr::RoutingStatus::Cancelled;
        message = "Time-layer search cancelled";
      }
      if (route_.legs.empty()) {
        route_.status = status;
        route_.message = std::move(message);
        if (closestTime_ > Seconds{})
          diagnostics_.stageStopReasons.emplace_back("Closest approach at sailing hour " +
              std::to_string(double(closestTime_.count()) / 3600.) + ", latitude " +
              std::to_string(closestPosition_.latitude) + ", longitude " +
              std::to_string(closestPosition_.longitude));
      } else {
        diagnostics_.closestApproachNm = 0.;
        result_.closestTrack.clear();
        in::summariseRoute(route_);
      }
      if (rejectedReplays_ || rejectedApproaches_)
        diagnostics_.stageStopReasons.emplace_back("Wayfinder rejected " +
            std::to_string(rejectedReplays_) + " candidate arrivals in chronological replay and " +
            std::to_string(rejectedApproaches_) + " for loops or repeated backtracking");
      if (loopRejectedMotions_)
        diagnostics_.stageStopReasons.emplace_back("Wayfinder rejected " +
            std::to_string(loopRejectedMotions_) +
            " moving proposals that crossed or retraced their own track");
      if (labelsCompacted_)
        diagnostics_.stageStopReasons.emplace_back("Wayfinder reused space from " +
            std::to_string(labelsCompacted_) + " labels outside the active search");
      return std::move(result_);
    };
    route_.engineIdentity = "wayfinder";
    if (!valid(request_.start) || (land_ && land_->pointForbidden(request_.start)))
      return finish(wr::RoutingStatus::InvalidStart, "Start is forbidden");
    if (!valid(request_.destination) || (land_ && land_->pointForbidden(request_.destination)))
      return finish(wr::RoutingStatus::InvalidDestination, "Destination is forbidden");
    if (request_.objective.kind != wr::ObjectiveKind::Fastest &&
        request_.objective.kind != wr::ObjectiveKind::FastestUnderSafetyLimits)
      return finish(wr::RoutingStatus::InvalidVesselConfiguration, "Unsupported routing objective");
    route_.preflight = wr::RoutingEngine{}.preflight(request_, environment_);
    route_.warnings = route_.preflight->warnings;
    if (!route_.preflight->canRoute)
      return finish(in::failedPreflightStatus(*route_.preflight), "Weather or vessel preflight failed");
    if (environment_.xtdCurrent && request_.environment.useCurrent &&
        route_.preflight->coverage.currentFallbackNeeded)
      return finish(wr::RoutingStatus::CurrentDataRequired, "Prepare current prediction coverage");
    if (stopped() || best_ <= Seconds{})
      return finish(wr::RoutingStatus::ResourceLimitReached, "No search allowance");
    for (double angle = 0.; angle <= 180.; angle += 5.) polarAngles_.push_back(angle);
    for (const auto& profile : request_.vessel.profiles)
      for (const auto& row : profile.rows)
        for (const auto& point : row.points) polarAngles_.push_back(point.trueWindAngleDegrees);
    std::sort(polarAngles_.begin(), polarAngles_.end());
    polarAngles_.erase(std::unique(polarAngles_.begin(), polarAngles_.end()), polarAngles_.end());
    diagnostics_.closestApproachNm = length_;
    in::MotionState start;
    start.position = request_.start;
    start.time = request_.departure;
    start.departureEgressActive = land_ && request_.constraints.landSafetyMarginNm > 0 &&
        land_->distanceToForbiddenNm(start.position) < request_.constraints.landSafetyMarginNm;
    labels_.push_back({std::move(start), root, {}, length_, length_});
    if (length_ <= 55. && probe(0, Seconds{43200}) && !request_.environment.useCurrent &&
        !request_.environment.useWaves && request_.vessel.profiles.size() == 1 &&
        request_.vessel.profiles.front().rows.size() &&
        std::ranges::all_of(request_.vessel.profiles.front().rows, [&](const auto& row) {
          return std::ranges::all_of(row.points, [&](const auto& point) {
            return std::abs(point.boatSpeedKnots - route_.legs.front().speedThroughWaterKnots) < 1e-5;
          });
        }))
      return finish(wr::RoutingStatus::Complete, "Validated constant-speed passage");

    if (length_ < 300.) {
      guide_.emplace(request_, land_ && land_->supportsLandRejectionGuidance() ? land_ : nullptr,
                     true, true, true);
      if (guide_->available())
        diagnostics_.stageStopReasons.emplace_back("Backward water distances informed coastal layers");
    }
    if (land_ && land_->supportsLandRejectionGuidance() && length_ > 105.) {
      if (shore(request_.start, 12.)) departure_.emplace(request_, *land_);
      if (shore(request_.destination, 18.)) arrival_.emplace(request_, *land_, .8);
      if (length_ < 650. &&
          land_->segmentForbidden(request_.start, request_.destination,
                                  request_.constraints.landSafetyMarginNm))
        connected_.emplace(request_, *land_);
    }
    tryVisibilityRoute();
    tryTwoLegs();
    const bool ocean = length_ > 450.;
    const auto nominal = std::clamp(request_.options.timeStep, Seconds{120},
                                   ocean ? Seconds{43200} : Seconds{21600});
    if (length_ >= 100.) {
      double reference = 0.;
      for (const auto& profile : request_.vessel.profiles)
        for (const auto& row : profile.rows)
          for (const auto& point : row.points)
            reference = std::max(reference, point.boatSpeedKnots);
      forecast_.emplace(request_, environment_, performance_, std::clamp(reference * .65, 3., 15.));
      if (forecast_->available())
        diagnostics_.stageStopReasons.emplace_back("Backward forecast costs informed open-water layers");
    }
    const auto quantum = ocean ? Seconds{900} : std::min(Seconds{480}, nominal);
    const auto open = ocean ? std::max(Seconds{10800}, nominal)
        : std::clamp(nominal, Seconds{1800}, Seconds{7200});
    const auto coast = ocean ? Seconds{3600} :
        length_ < 10. ? quantum : std::clamp(nominal, Seconds{900}, Seconds{1800});
    const bool fineTiming = length_ <= 70. && route_.legs.empty() &&
        (!land_ || !land_->supportsLandRejectionGuidance() ||
         !land_->segmentForbidden(request_.start, request_.destination, request_.constraints.landSafetyMarginNm));
    if (fineTiming)
      sweep({quantum, std::min(Seconds{1800}, nominal), open, 22, 15, .35, 7, true, true}, 4);
    else
      sweep({quantum, coast, open, ocean ? 9u : 10u, ocean ? 25u : 15u, .35, 7}, 4);
    if (!stopped() && route_.legs.empty() && ocean)
      sweep({quantum, Seconds{3600}, open, 20, 25, .4, 10, true}, 4);
    if (!stopped() && route_.legs.empty() && !ocean)
      sweep({std::max(Seconds{120}, quantum / 2), std::max(Seconds{300}, coast / 2),
             std::max(Seconds{600}, open / 2), 22, 10, .2, 10, true}, 4);
    if (ocean && !stopped() && !route_.legs.empty()) {
      sweep({quantum, Seconds{3600}, open, 26, 25, .4, 30, true}, 4);
      if (!stopped() && open >= Seconds{14400})
        sweep({quantum, Seconds{3600}, open / 2, 20, 20, .9, 9, true}, 4);
    }
    if (!allowanceExhausted() && route_.legs.empty() && length_ >= 100. &&
        (rejectedApproaches_ || rejectedReplays_)) {
      diagnostics_.stageStopReasons.emplace_back(
          "Wayfinder retrying rejected arrivals with a different time step and more varied approaches");
      // A short passage can lose its best crossing of a wind shift if every
      // restart uses smaller offshore steps. Keep at least hourly open-water
      // moves there and give more space to alternative approach bearings.
      const auto recoveryOpen = ocean ? std::max(Seconds{900}, open / 2)
                                      : std::max(Seconds{3600}, open);
      sweep({std::max(Seconds{120}, quantum / 2), std::max(Seconds{300}, coast / 2),
             recoveryOpen, ocean ? 22u : 36u,
             ocean ? 20u : 10u, ocean ? .25 : 0., 12, true, false, true}, 4);
    }
    retryWithoutForecastRanking(
        {quantum, coast, open, ocean ? 9u : 10u, ocean ? 25u : 15u, 0., 7, true});
    if (!ordinaryWorkSpent())
      recoverAroundLand({quantum, coast, open, ocean ? 9u : 10u,
                         ocean ? 25u : 15u, 0., 7, true});
    recoverThroughChannel({quantum, coast, open, ocean ? 12u : 16u, 15u, 0., 7});
    if (allowClimatologyRetry_ && route_.legs.empty() && stagnantClimatologySweeps_ >= 2 && ocean &&
        detourRanking_ && connected_ && connected_->available() &&
        request_.options.adaptiveTimeStep && open > Seconds{10800} &&
        !request_.cancellation.cancelled() && !ordinaryWorkSpent() &&
        diagnostics_.generatedStates < request_.limits.maximumGeneratedStates &&
        diagnostics_.validationSamples < request_.limits.maximumValidationSamples &&
        (!retryAllowed_ || (*retryAllowed_)())) {
      // A coarser offshore sweep can miss the branch that reaches a coastal
      // approach at a usable time. Change the time layers once, after the
      // normal attempts have failed, using the existing shoreline guide.
      const auto previousStalls = stagnantClimatologySweeps_;
      stagnantClimatologySweeps_ = 0;
      const auto used = diagnostics_.generatedStates;
      const auto available = request_.limits.maximumGeneratedStates - channelReserve_ - used;
      retryCeiling_ = used + std::min(available, 2 * used);
      visibility_ = connected_->route();
      diagnostics_.stageStopReasons.emplace_back(
          "Wayfinder retried a stalled climatology passage with finer offshore time layers");
      sweep({quantum, coast, Seconds{10800}, 9, 25, 0., 7, true, false, true, true}, 4);
      retryCeiling_ = 0;
      if (route_.legs.empty()) stagnantClimatologySweeps_ = previousStalls;
    }
    if (!route_.legs.empty()) return finish(wr::RoutingStatus::Complete, "Validated");
    if (request_.cancellation.cancelled())
      return finish(wr::RoutingStatus::Cancelled, "Time-layer search cancelled");
    if (stagnantClimatologySweeps_ >= 2)
      return finish(wr::RoutingStatus::SearchIncomplete,
                    "Wayfinder stopped after two stalled climatology searches");
    if (rejectedReplays_ || rejectedApproaches_) {
      std::string reason = firstReplayRejection_.empty()
          ? "Wayfinder rejected candidate arrivals for loops or repeated backtracking"
          : firstReplayRejection_;
      if (stopped()) reason += ". Time-layer allowance exhausted";
      return finish(stopped() ? wr::RoutingStatus::ResourceLimitReached
                              : wr::RoutingStatus::ValidationFailure,
                    std::move(reason));
    }
    if (stopped()) return finish(wr::RoutingStatus::ResourceLimitReached, "Time-layer allowance exhausted");
    return finish(dataFailure_, "Time layers ended without a validated arrival");
  }
};
}  // namespace

Result route(const wr::RoutingRequest& request, const wr::RoutingEnvironment& environment) {
  return route(request, environment, nullptr);
}

Result route(const wr::RoutingRequest& request, const wr::RoutingEnvironment& environment,
             const wr::LandAndBoundaryProvider* shorelineHints) {
  return route(request, environment, shorelineHints, true);
}

Result route(const wr::RoutingRequest& request, const wr::RoutingEnvironment& environment,
             const wr::LandAndBoundaryProvider* shorelineHints, bool allowClimatologyRetry) {
  return Search(request, environment, shorelineHints, nullptr, nullptr, allowClimatologyRetry).run();
}

Result routeWithChannelRecovery(const wr::RoutingRequest& request,
    const wr::RoutingEnvironment& environment, const wr::LandAndBoundaryProvider* shoreline,
    const std::function<bool(wr::GeoPoint)>& strictCourse,
    const std::function<bool()>* retryAllowed) {
  return Search(request, environment, shoreline, &strictCourse, retryAllowed).run();
}
}  // namespace wayfinder
