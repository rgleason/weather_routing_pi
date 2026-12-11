// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <string_view>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <array>
#include "GribTimelineCachePolicy.h"
#include "RoutingQualityPolicy.h"

namespace weather_routing {
constexpr int kBalancedSearchPresetRevision = 2;
constexpr double kDefaultFromDegree = 40.0;
constexpr double kDefaultToDegree = 160.0;
constexpr double kDefaultHeadingStepDegrees = 10.0;
constexpr int kDefaultQuickShorelineResolution = 2;
constexpr int kDefaultMaxDivertedCourse = 120;

// Serialized IDs remain stable: historical "quick" is Standard, while
// "main" selects the current Professional implementation.
enum class RoutingEngine { Main, Quick, Unsupported, Original, Auto, All, Quick2, Alternative, Atlas, Meridian, Corridor, ProfessionalOld, Quick2Old, AtlasOld, Wayfinder, QuickOld, Combination };

inline constexpr std::array kSequenceEngines{
    RoutingEngine::Original, RoutingEngine::Quick2, RoutingEngine::Quick,
    RoutingEngine::Alternative, RoutingEngine::Main, RoutingEngine::Atlas,
    RoutingEngine::Meridian, RoutingEngine::Corridor, RoutingEngine::Wayfinder,
    RoutingEngine::Combination};
// Execution/display order is independent of the historical saved bit positions.
inline constexpr std::array kRoutingEngineOrder{
    RoutingEngine::Combination, RoutingEngine::Wayfinder, RoutingEngine::Original, RoutingEngine::Quick2,
    RoutingEngine::Corridor, RoutingEngine::Meridian, RoutingEngine::Atlas,
    RoutingEngine::Quick, RoutingEngine::Alternative, RoutingEngine::Main};
inline constexpr std::array kEngineChoices{
    RoutingEngine::Auto, RoutingEngine::All,
    RoutingEngine::Combination, RoutingEngine::Wayfinder, RoutingEngine::Original, RoutingEngine::Quick2,
    RoutingEngine::Corridor, RoutingEngine::Meridian, RoutingEngine::Atlas,
    RoutingEngine::Quick, RoutingEngine::Alternative, RoutingEngine::Main,
    RoutingEngine::Quick2Old,
    RoutingEngine::ProfessionalOld, RoutingEngine::AtlasOld};
// Saved membership bits are append-only. Keep the historical fallback masks
// for older profiles and routes whose engine membership was never serialized.
inline constexpr unsigned kAllEnginesMask = 31;
inline constexpr unsigned kAutoEnginesMask = 23;
inline constexpr unsigned kRetiredCowboyEngineBit = 1U << 8;
inline constexpr unsigned EngineBit(RoutingEngine engine) {
  unsigned bit = 1;
  for (auto selectable : kSequenceEngines) {
    // Wayfinder and later engines keep their saved positions past Cowboy.
    if (bit == kRetiredCowboyEngineBit) bit <<= 1;
    if (selectable == engine) return bit;
    bit <<= 1;
  }
  return 0;
}
inline constexpr unsigned kSelectableEnginesMask = [] {
  unsigned mask = 0;
  for (auto engine : kSequenceEngines) mask |= EngineBit(engine);
  return mask;
}();
inline constexpr unsigned kFirstInstallEnginesMask = kSelectableEnginesMask;
inline constexpr unsigned kCombinationEngines =
    EngineBit(RoutingEngine::Original) | EngineBit(RoutingEngine::Quick2) |
    EngineBit(RoutingEngine::Quick) | EngineBit(RoutingEngine::Corridor) |
    EngineBit(RoutingEngine::Wayfinder);

inline constexpr unsigned MigrateRetiredEngineMask(unsigned mask) {
  // An old Cowboy-only selection still needs a usable set. An explicitly
  // empty selection remains empty.
  if (mask == kRetiredCowboyEngineBit) return kFirstInstallEnginesMask;
  return mask & ~kRetiredCowboyEngineBit;
}

inline int EngineSelection(RoutingEngine engine) {
  const auto found = std::find(kEngineChoices.begin(), kEngineChoices.end(), engine);
  return found == kEngineChoices.end() ? -1 : static_cast<int>(found - kEngineChoices.begin());
}
inline RoutingEngine EngineFromSelection(int selection) {
  return selection >= 0 && static_cast<unsigned>(selection) < kEngineChoices.size()
      ? kEngineChoices[selection] : RoutingEngine::Unsupported;
}
inline bool IsCombinedEngine(RoutingEngine engine) {
  return engine == RoutingEngine::Auto || engine == RoutingEngine::All ||
         engine == RoutingEngine::Combination;
}
// Saved IDs and Auto/All masks continue to name the current engines.
// The old engines are available as standalone comparison choices.
inline RoutingEngine EngineFamily(RoutingEngine engine) {
  switch (engine) {
    case RoutingEngine::QuickOld: return RoutingEngine::Original;
    case RoutingEngine::ProfessionalOld: return RoutingEngine::Main;
    case RoutingEngine::Quick2Old: return RoutingEngine::Quick2;
    case RoutingEngine::AtlasOld: return RoutingEngine::Atlas;
    default: return engine;
  }
}
inline bool HasCoastalRecovery(RoutingEngine engine) {
  return engine == RoutingEngine::Main || engine == RoutingEngine::Quick2 ||
         engine == RoutingEngine::Atlas;
}
inline const char* EngineTitle(RoutingEngine engine) {
  switch (engine) {
    case RoutingEngine::Original: return "Quick";
    case RoutingEngine::Quick: return "Standard";
    case RoutingEngine::Main: return "Professional";
    case RoutingEngine::Quick2: return "Quick2";
    case RoutingEngine::Alternative: return "Alternative";
    case RoutingEngine::Atlas: return "Atlas";
    case RoutingEngine::Meridian: return "Meridian";
    case RoutingEngine::Corridor: return "Corridor";
    case RoutingEngine::Wayfinder: return "Wayfinder";
    case RoutingEngine::Combination: return "Combination";
    case RoutingEngine::QuickOld: return "Quick_old";
    case RoutingEngine::ProfessionalOld: return "Professional_old";
    case RoutingEngine::Quick2Old: return "Quick2_old";
    case RoutingEngine::AtlasOld: return "Atlas_old";
    case RoutingEngine::Auto: return "Auto";
    case RoutingEngine::All: return "All (slow)";
    default: return "Unsupported";
  }
}

struct SearchPreset {
  std::string id{"custom"};
  int revision{0};
  bool operator==(const SearchPreset&) const = default;
};

struct QuickSearchSettings {
  int memoryBudgetMiB{256};
  int offshoreStepMinutes{180};
  double headingStepDegrees{kDefaultHeadingStepDegrees};
  int maximumSearchAngle{120};
  SearchPreset preset{"balanced", kBalancedSearchPresetRevision};
  bool operator==(const QuickSearchSettings&) const = default;
};

// Quick (the hardened contour engine) uses the route's visible nominal
// timestep, then reduces it near its endpoints. The saved Original offshore
// value remains for Professional's separate contour incumbent; visible Quick
// ignores it. Standard retains its own policy. Do not apply Professional's
// 15-minute quality floor here.
inline std::int64_t QuickTimeStepSeconds(double configuredSeconds) {
  return std::max<std::int64_t>(60, std::llround(configuredSeconds));
}

// Main's numerical values retain their original RouteMapConfiguration fields
// and serialization keys. Quick owns a separate block; switching selects only
// the algorithm and never copies or resets numerical values.
struct RoutingEngineSettings {
  RoutingEngine engine{RoutingEngine::Main};
  std::string unsupportedId;
  SearchPreset mainPreset;
  QuickSearchSettings quick;
  QuickSearchSettings original;
  int originalShorelineResolution{kDefaultQuickShorelineResolution};
  int originalGribTimelineCacheMiB{kQuickGribTimelineCacheDefaultMiB};
  // Membership is independent of each engine's settings and resource limits.
  // Explicit empty selections remain empty and are rejected before routing.
  unsigned autoEngines{kAutoEnginesMask};
  unsigned allEngines{kAllEnginesMask};
  unsigned SelectedEngines() const {
    if (engine == RoutingEngine::Combination)
      return kCombinationEngines;
    return MigrateRetiredEngineMask(engine == RoutingEngine::Auto ? autoEngines : allEngines);
  }
  bool UsesCombination() const {
    return engine == RoutingEngine::Combination ||
        ((engine == RoutingEngine::Auto || engine == RoutingEngine::All) &&
         (SelectedEngines() & EngineBit(RoutingEngine::Combination)));
  }
  unsigned PreparedEngines() const {
    return SelectedEngines() | (UsesCombination() ? kCombinationEngines : 0U);
  }

  QuickSearchSettings& FastSettings() {
    const auto family = EngineFamily(engine);
    return family == RoutingEngine::Original || family == RoutingEngine::Main
        ? original : quick;
  }
  const QuickSearchSettings& FastSettings() const {
    const auto family = EngineFamily(engine);
    return family == RoutingEngine::Original || family == RoutingEngine::Main
        ? original : quick;
  }

  std::string EngineId() const {
    switch (engine) {
      case RoutingEngine::Main: return "main";
      case RoutingEngine::Quick: return "quick";
      case RoutingEngine::Original: return "original";
      case RoutingEngine::Auto: return "auto";
      case RoutingEngine::All: return "all";
      case RoutingEngine::Quick2: return "quick2";
      case RoutingEngine::Alternative: return "alternative";
      case RoutingEngine::Atlas: return "atlas";
      case RoutingEngine::Meridian: return "meridian";
      case RoutingEngine::Corridor: return "corridor";
      case RoutingEngine::Wayfinder: return "wayfinder";
      case RoutingEngine::Combination: return "combination";
      case RoutingEngine::QuickOld: return "quick_old";
      case RoutingEngine::ProfessionalOld: return "professional_old";
      case RoutingEngine::Quick2Old: return "quick2_old";
      case RoutingEngine::AtlasOld: return "atlas_old";
      default: return unsupportedId;
    }
  }
  void SetEngineId(std::string_view id) {
    unsupportedId.clear();
    if (id == "main" || id == "professional2" || id == "vprofessional") engine = RoutingEngine::Main;
    else if (id == "quick") engine = RoutingEngine::Quick;
    else if (id == "original") engine = RoutingEngine::Original;
    else if (id == "auto" || id == "cowboy") engine = RoutingEngine::Auto;
    else if (id == "all") engine = RoutingEngine::All;
    else if (id == "quick2" || id == "vquick2") engine = RoutingEngine::Quick2;
    else if (id == "alternative") engine = RoutingEngine::Alternative;
    else if (id == "atlas" || id == "vatlas") engine = RoutingEngine::Atlas;
    else if (id == "meridian") engine = RoutingEngine::Meridian;
    else if (id == "corridor") engine = RoutingEngine::Corridor;
    else if (id == "wayfinder") engine = RoutingEngine::Wayfinder;
    else if (id == "combination") engine = RoutingEngine::Combination;
    else if (id == "auto-combination") {
      engine = RoutingEngine::Auto;
      autoEngines |= EngineBit(RoutingEngine::Combination);
    }
    else if (id == "quick_old") engine = RoutingEngine::QuickOld;
    else if (id == "professional_old") engine = RoutingEngine::ProfessionalOld;
    else if (id == "quick2_old") engine = RoutingEngine::Quick2Old;
    else if (id == "atlas_old") engine = RoutingEngine::AtlasOld;
    else {
      engine = RoutingEngine::Unsupported;
      unsupportedId = id;
    }
  }
  void ResetQuickToBalanced() {
    const int budget = quick.memoryBudgetMiB;
    quick = QuickSearchSettings{};
    quick.memoryBudgetMiB = budget;
  }
  void ResetOriginalToBalanced() {
    const int budget = original.memoryBudgetMiB;
    original = QuickSearchSettings{};
    original.memoryBudgetMiB = budget;
  }
  bool operator==(const RoutingEngineSettings&) const = default;
};

// Only an absent last-used profile receives the new first-install choice.
// Legacy XML and existing profiles without a selector remain Professional.
inline void ApplyFirstUseEngineDefaults(RoutingEngineSettings& settings,
                                        bool hasSavedDefaults) {
  if (hasSavedDefaults) return;
  settings.engine = RoutingEngine::Auto;
  settings.autoEngines = kFirstInstallEnginesMask;
  settings.allEngines = kFirstInstallEnginesMask;
  settings.mainPreset = {"balanced", kBalancedSearchPresetRevision};
}

struct RoutingSearchSnapshot {
  bool valid{false};
  std::string engine;
  SearchPreset preset;
  double timeStepSeconds{0};
  double headingStepDegrees{0};
  int memoryBudgetMiB{0};
  int maximumSearchAngle{0};
  int effortPercent{0};
  int shorelineResolution{4};
  bool detectLand{false};
  std::string selectedEngine;
  double configuredTimeStepSeconds{0};
  bool timeStepManaged{false};
  std::string portfolioEngine;

  const std::string& DisplayEngine() const {
    if (!portfolioEngine.empty()) return portfolioEngine;
    return selectedEngine.empty() ? engine : selectedEngine;
  }

  template <typename Configuration>
  static RoutingSearchSnapshot Capture(const Configuration& c, bool native) {
    const auto engine = EngineFamily(c.EngineSettings.engine);
    const bool quick = engine == RoutingEngine::Quick || engine == RoutingEngine::Original;
    const auto& fast = c.EngineSettings.FastSettings();
    auto snapshot = RoutingSearchSnapshot{true, native ? c.EngineSettings.EngineId() : "legacy",
            quick ? fast.preset : c.EngineSettings.mainPreset,
            engine == RoutingEngine::Original
                ? static_cast<double>(QuickTimeStepSeconds(c.DeltaTime))
                : quick ? fast.offshoreStepMinutes * 60.0 : c.DeltaTime,
            quick ? fast.headingStepDegrees : c.ByDegrees,
            quick ? fast.memoryBudgetMiB : 0,
            static_cast<int>(quick ? fast.maximumSearchAngle : c.MaxSearchAngle),
            quick ? 100 : c.RoutingEffortPercent, c.EffectiveShorelineResolution(), c.DetectLand};
    snapshot.configuredTimeStepSeconds = snapshot.timeStepSeconds;
    bool adaptive = false;
    if constexpr (requires { c.AutomaticAdaptiveSettings; })
      adaptive = c.AutomaticAdaptiveSettings;
    snapshot.timeStepManaged = native && (engine == RoutingEngine::Meridian ||
        engine == RoutingEngine::Atlas || engine == RoutingEngine::Corridor ||
        engine == RoutingEngine::Wayfinder || (adaptive &&
        (engine == RoutingEngine::Original || engine == RoutingEngine::Quick2 ||
         engine == RoutingEngine::Quick || IsCombinedEngine(engine))));
    if (native && !quick && !snapshot.timeStepManaged)
      snapshot.timeStepSeconds = SelectRoutingQualityPolicy(false, c.ByDegrees,
          static_cast<std::int64_t>(std::llround(c.DeltaTime))).time_step_seconds;
    if (native && engine == RoutingEngine::Quick2 && !snapshot.timeStepManaged)
      snapshot.timeStepSeconds = std::min(snapshot.timeStepSeconds, 21600.0);
    return snapshot;
  }
};

template <typename Configuration>
void ResetOriginalToBalanced(Configuration& configuration) {
  configuration.DeltaTime = 3600;
  configuration.EngineSettings.ResetOriginalToBalanced();
}

// This explicit action must never be called while loading/migrating settings.
// Shared safety, vessel, weather and resource preferences are outside its scope.
template <typename Configuration>
void ResetMainToBalanced(Configuration& configuration) {
  configuration.DeltaTime = 3600;
  configuration.ByDegrees = kDefaultHeadingStepDegrees;
  configuration.RoutingEffortPercent = 100;
  configuration.MaxSearchAngle = 120;
  configuration.UseReverseReachabilityRecovery = false;
  configuration.EngineSettings.mainPreset = {"balanced", kBalancedSearchPresetRevision};
}
}  // namespace weather_routing
