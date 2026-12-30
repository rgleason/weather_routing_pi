// SPDX-License-Identifier: GPL-3.0-or-later
#include <gtest/gtest.h>
#include <wx/fileconf.h>
#include <wx/sstream.h>
#include "ProfessionalQuickPolicy.h"
#include "BundledDataUpgradePolicy.h"
#include "RoutingEngineSettingsPersistence.h"
#include "RoutingDefaults.h"
#include "ShorelineSettings.h"

namespace wr = weather_routing;
TEST(RoutingEngineSettings, ProfessionalQuickAdmissionKeepsMemoryReserve) {
  const auto spacious = wr::SelectProfessionalQuickAdmission(256, 50000, 64);
  EXPECT_EQ(spacious.effectiveMiB, 1024U);
  EXPECT_EQ(spacious.requiredBeforeMiB, 6144U);
  const auto constrained = wr::SelectProfessionalQuickAdmission(256, 4096, 64);
  EXPECT_EQ(constrained.effectiveMiB, 512U);
  EXPECT_LE(constrained.requiredBeforeMiB, constrained.availableMiB);
  EXPECT_EQ(wr::SelectProfessionalQuickAdmission(256, 2200, 64).effectiveMiB,
            0U);
  EXPECT_EQ(wr::SelectProfessionalQuickAdmission(256, 0, 64).effectiveMiB,
            256U);
  EXPECT_EQ(wr::SelectProfessionalQuickAdmission(256, 4096, 32).effectiveMiB,
            192U);
}
TEST(RoutingEngineSettings, ProfessionalUsesItsIndependentQuickBlock) {
  wr::RoutingEngineSettings settings;
  settings.quick.memoryBudgetMiB = 128;
  settings.original.memoryBudgetMiB = 512;
  settings.engine = wr::RoutingEngine::Main;
  EXPECT_EQ(settings.FastSettings().memoryBudgetMiB, 512);
  settings.FastSettings().memoryBudgetMiB = 768;
  EXPECT_EQ(settings.original.memoryBudgetMiB, 768);
  EXPECT_EQ(settings.quick.memoryBudgetMiB, 128);
}
TEST(RoutingEngineSettings, ExperimentalProfessionalIdMigratesToMain) {
  wr::RoutingEngineSettings settings;
  settings.SetEngineId("professional2");
  EXPECT_EQ(settings.engine, wr::RoutingEngine::Main);
  EXPECT_EQ(settings.EngineId(), "main");
}
TEST(RoutingEngineSettings, AdvancedTitlesKeepStableSavedIds) {
  wr::RoutingEngineSettings settings;
  const char* titles[] = {"Auto", "All (slow)", "Combination", "Wayfinder", "Quick", "Quick2",
      "Corridor", "Meridian", "Atlas", "Standard", "Alternative", "Professional",
      "Quick2_old", "Professional_old", "Atlas_old"};
  const char* ids[] = {"auto", "all", "combination", "wayfinder", "original", "quick2",
      "corridor", "meridian", "atlas", "quick", "alternative", "main",
      "quick2_old", "professional_old", "atlas_old"};
  for (int i = 0; i < std::ssize(ids); ++i) {
    settings.SetEngineId(ids[i]);
    EXPECT_EQ(wr::EngineFromSelection(i), settings.engine);
    EXPECT_EQ(wr::EngineSelection(settings.engine), i);
    EXPECT_STREQ(wr::EngineTitle(settings.engine), titles[i]);
    EXPECT_EQ(settings.EngineId(), ids[i]);
  }
  EXPECT_EQ(wr::EngineBit(wr::RoutingEngine::Combination), 1U << 10);
  EXPECT_EQ(wr::EngineFromSelection(-1), wr::RoutingEngine::Unsupported);
  EXPECT_EQ(wr::EngineFromSelection(std::size(ids)), wr::RoutingEngine::Unsupported);
  settings.SetEngineId("quick_old");
  EXPECT_EQ(settings.EngineId(), "quick_old");
  EXPECT_EQ(wr::EngineFamily(settings.engine), wr::RoutingEngine::Original);
  EXPECT_EQ(wr::EngineSelection(settings.engine), -1);
  settings.SetEngineId("alternative");
  EXPECT_EQ(settings.engine, wr::RoutingEngine::Alternative);
}
TEST(RoutingEngineSettings, PromotedEnginesRetainTheirIdsAndLegacyChoicesRoundTrip) {
  using Engine = wr::RoutingEngine;
  struct Case {
    Engine current, old;
    const char* id;
    const char* experimentalId;
    const char* oldId;
    const char* oldTitle;
    unsigned bit;
  };
  const Case cases[] = {
      {Engine::Main, Engine::ProfessionalOld, "main", "vprofessional",
       "professional_old", "Professional_old", 16},
      {Engine::Quick2, Engine::Quick2Old, "quick2", "vquick2",
       "quick2_old", "Quick2_old", 2},
      {Engine::Atlas, Engine::AtlasOld, "atlas", "vatlas",
       "atlas_old", "Atlas_old", 32},
  };
  for (const auto& c : cases) {
    SCOPED_TRACE(c.id);
    wr::RoutingEngineSettings settings;
    for (const auto* id : {c.id, c.experimentalId}) {
      settings.SetEngineId(id);
      EXPECT_EQ(settings.engine, c.current);
      EXPECT_EQ(settings.EngineId(), c.id);
      EXPECT_TRUE(wr::HasCoastalRecovery(settings.engine));
      EXPECT_EQ(wr::EngineBit(settings.engine), c.bit);
    }
    settings.SetEngineId(c.oldId);
    EXPECT_EQ(settings.engine, c.old);
    EXPECT_EQ(wr::EngineFamily(settings.engine), c.current);
    EXPECT_EQ(wr::EngineBit(settings.engine), 0U);
    EXPECT_FALSE(wr::HasCoastalRecovery(settings.engine));
    EXPECT_STREQ(wr::EngineTitle(settings.engine), c.oldTitle);
    TiXmlElement xml("Configuration");
    wr::WriteRoutingEngineSettings(settings, xml);
    EXPECT_EQ(wr::ReadRoutingEngineSettings(xml), settings);
    wxStringInputStream input("");
    wxFileConfig profile(input);
    wr::WriteRoutingEngineSettings(settings, profile);
    EXPECT_EQ(wr::ReadRoutingEngineSettings(profile), settings);
  }
}
TEST(RoutingEngineSettings, SavedEngineBitsAppendWayfinder) {
  wr::RoutingEngineSettings settings;
  settings.SetEngineId("meridian");
  EXPECT_EQ(settings.engine, wr::RoutingEngine::Meridian);
  EXPECT_EQ(settings.EngineId(), "meridian");
  EXPECT_EQ(wr::EngineBit(settings.engine), 64U);
  EXPECT_EQ(settings.autoEngines & 64U, 0U);
  EXPECT_EQ(settings.allEngines & 64U, 0U);
  settings.autoEngines |= 64U;
  settings.allEngines = 64U;
  EXPECT_EQ(wr::kSequenceEngines.size(), 10U);
  settings.SetEngineId("corridor");
  EXPECT_EQ(settings.engine, wr::RoutingEngine::Corridor);
  EXPECT_EQ(settings.EngineId(), "corridor");
  EXPECT_EQ(wr::EngineBit(settings.engine), 128U);
  settings.allEngines |= 128U;
  settings.SetEngineId("wayfinder");
  EXPECT_EQ(wr::EngineBit(settings.engine), 512U);
  settings.autoEngines |= 512U;
  settings.allEngines |= 512U;
  const auto saved = settings;
  TiXmlElement xml("Configuration");
  wr::WriteRoutingEngineSettings(settings, xml);
  EXPECT_EQ(wr::ReadRoutingEngineSettings(xml), saved);
}
TEST(RoutingEngineSettings, RetiredCowboyRoutesAndProfilesMigrate) {
  TiXmlElement xml("Configuration");
  xml.SetAttribute("RoutingEngine", "cowboy");
  xml.SetAttribute("AutoEngineMask", 768); // Wayfinder and the retired bit
  xml.SetAttribute("AllEngineMask", 256);
  const auto settings = wr::ReadRoutingEngineSettings(xml);
  EXPECT_EQ(settings.EngineId(), "auto");
  EXPECT_EQ(settings.autoEngines, 512U);
  EXPECT_EQ(settings.allEngines, wr::kFirstInstallEnginesMask);
  wr::WriteRoutingEngineSettings(settings, xml);
  EXPECT_STREQ(xml.Attribute("RoutingEngine"), "auto");
  EXPECT_STREQ(xml.Attribute("AutoEngineMask"), "512");

  wxStringInputStream empty("");
  wxFileConfig profile(empty);
  profile.Write("RoutingEngine", wxString("all"));
  profile.Write("AutoEngineMask", 0L);
  profile.Write("AllEngineMask", 1023L); // All ten engines in 1.50.9
  const auto defaults = wr::ReadRoutingEngineSettings(profile);
  EXPECT_EQ(defaults.EngineId(), "all");
  EXPECT_EQ(defaults.autoEngines, 0U);
  EXPECT_EQ(defaults.allEngines, 767U);
}
TEST(RoutingEngineSettings, PreviewModeMigratesOnlyTheAutoSelection) {
  const auto combination = wr::EngineBit(wr::RoutingEngine::Combination);
  const auto corridor = wr::EngineBit(wr::RoutingEngine::Corridor);
  const auto standard = wr::EngineBit(wr::RoutingEngine::Quick);
  TiXmlElement xml("Configuration");
  xml.SetAttribute("RoutingEngine", "auto-combination");
  xml.SetAttribute("AutoEngineMask", corridor);
  xml.SetAttribute("AllEngineMask", standard);
  const auto settings = wr::ReadRoutingEngineSettings(xml);
  EXPECT_EQ(settings.EngineId(), "auto");
  EXPECT_EQ(settings.SelectedEngines(), corridor | combination);
  EXPECT_EQ(settings.allEngines, standard);
  EXPECT_EQ(settings.PreparedEngines(), combination | wr::kCombinationEngines);
  wr::WriteRoutingEngineSettings(settings, xml);
  EXPECT_STREQ(xml.Attribute("RoutingEngine"), "auto");
  EXPECT_EQ(wr::ReadRoutingEngineSettings(xml), settings);

  wxStringInputStream input("");
  wxFileConfig profile(input);
  profile.Write("RoutingEngine", wxString("auto-combination"));
  profile.Write("AutoEngineMask", static_cast<long>(corridor));
  profile.Write("AllEngineMask", static_cast<long>(standard));
  const auto preferred = wr::ReadRoutingEngineSettings(profile);
  EXPECT_EQ(preferred.EngineId(), "auto");
  EXPECT_EQ(preferred.autoEngines, corridor | combination);
  EXPECT_EQ(preferred.allEngines, standard);
}

TEST(RoutingEngineSettings, FirstInstallAutoButUpgradePreservesEveryExistingSelection) {
  wr::RoutingEngineSettings fresh;
  wr::ApplyFirstUseEngineDefaults(fresh, false);
  EXPECT_EQ(fresh.engine, wr::RoutingEngine::Auto);
  EXPECT_EQ(fresh.autoEngines, wr::kFirstInstallEnginesMask);
  EXPECT_EQ(fresh.allEngines, wr::kFirstInstallEnginesMask);
  for (const char* id : {"original", "quick", "main", "auto", "all", "unknown"}) {
    TiXmlElement xml("Configuration");
    xml.SetAttribute("RoutingEngine", id);
    auto saved = wr::ReadRoutingEngineSettings(xml);
    const auto before = saved;
    wr::ApplyFirstUseEngineDefaults(saved, true);
    EXPECT_EQ(saved, before);
  }
  TiXmlElement legacy("Configuration");
  auto existing = wr::ReadRoutingEngineSettings(legacy);
  wr::ApplyFirstUseEngineDefaults(existing, true);
  EXPECT_EQ(existing.engine, wr::RoutingEngine::Main);

  fresh.autoEngines &= ~wr::EngineBit(wr::RoutingEngine::Atlas);
  fresh.allEngines &= ~wr::EngineBit(wr::RoutingEngine::Meridian);
  TiXmlElement xml("Configuration");
  wr::WriteRoutingEngineSettings(fresh, xml);
  auto reloaded = wr::ReadRoutingEngineSettings(xml);
  wr::ApplyFirstUseEngineDefaults(reloaded, true);
  EXPECT_EQ(reloaded, fresh);
}

TEST(RoutingEngineSettings, BundledFirstInstallExamplesUseRoutingDefaults) {
  TiXmlDocument document(WEATHER_ROUTING_SOURCE_DIR "/data/WeatherRoutingConfiguration.xml");
  ASSERT_TRUE(document.LoadFile());
  auto* root = document.RootElement();
  ASSERT_NE(root, nullptr);
  int configurations = 0;
  for (auto* element = root->FirstChildElement("Configuration"); element;
       element = element->NextSiblingElement("Configuration")) {
    const auto settings = wr::ReadRoutingEngineSettings(*element);
    EXPECT_EQ(settings.engine, wr::RoutingEngine::Auto);
    EXPECT_EQ(settings.autoEngines, wr::kFirstInstallEnginesMask);
    EXPECT_EQ(settings.allEngines, wr::kFirstInstallEnginesMask);
    int maxDivertedCourse = 0;
    EXPECT_EQ(element->QueryIntAttribute("MaxDivertedCourse", &maxDivertedCourse),
              TIXML_SUCCESS);
    EXPECT_EQ(maxDivertedCourse, wr::kDefaultMaxDivertedCourse);
    ++configurations;
  }
  EXPECT_GT(configurations, 0);
}
TEST(RoutingEngineSettings, AllThreeBlocksSurviveSwitchSaveReinstallAndIndependentReset) {
  wr::RoutingEngineSettings settings;
  settings.quick = {512, 240, 15, 90, {"custom", 0}};
  settings.original = {128, 120, 12.5, 100, {"custom", 0}};
  settings.mainPreset = {"custom", 7};
  settings.originalShorelineResolution = 4;
  // Persistence stores the effective value supported by this process. The
  // Windows catalogue target is 32-bit and deliberately caps this at 192 MiB.
  const int originalCacheMiB =
      wr::NormalizeGribTimelineCacheMiB(1024, true);
  settings.originalGribTimelineCacheMiB = originalCacheMiB;
  for (int i = 0; i < 8; ++i) {
    settings.engine = wr::EngineFromSelection(i);
    TiXmlElement xml("Configuration");
    wr::WriteRoutingEngineSettings(settings, xml);
    EXPECT_EQ(wr::ReadRoutingEngineSettings(xml), settings);
    wxStringInputStream empty("");
    wxFileConfig profile(empty);
    wr::WriteRoutingEngineSettings(settings, profile);
    wxStringOutputStream output;
    ASSERT_TRUE(profile.Save(output));
    wxStringInputStream restoredInput(output.GetString());
    wxFileConfig restored(restoredInput);
    EXPECT_EQ(wr::ReadRoutingEngineSettings(restored), settings);
  }
  const auto before = settings;
  settings.ResetOriginalToBalanced();
  EXPECT_EQ(settings.quick, before.quick);
  EXPECT_EQ(settings.mainPreset, before.mainPreset);
  EXPECT_EQ(settings.original.memoryBudgetMiB, 128);
  EXPECT_EQ(settings.originalShorelineResolution, 4);
  EXPECT_EQ(settings.originalGribTimelineCacheMiB, originalCacheMiB);
  EXPECT_EQ(settings.original.offshoreStepMinutes, 180);
}
namespace {
// Search actions accept the same fields as RouteMapConfiguration without
// coupling persistence tests to the OpenCPN host and routing worker lifecycle.
struct Configuration {
  static constexpr int kDefaultPassageDurationDays = 30;
  wr::RoutingEngineSettings EngineSettings;
  int ShorelineResolution{3};
  int QuickShorelineResolution{0};
  int ChartShorelineResolution{0};
  int EffectiveShorelineResolution() const { return ShorelineResolution; }
  bool DetectLand{true};
  double DeltaTime{10800}, ByDegrees{10}, MaxSearchAngle{95};
  int RoutingEffortPercent{200};
  bool UseReverseReachabilityRecovery{true};
  double MinimumDepthMeters{12}, SafetyMarginLand{2}, UpwindEfficiency{0.83};
  bool UseMotor{true}, AllowDataDeficient{false};
  int MaxDivertedCourse{75}, PassageDurationDays{42};
  bool ExploreComfortAlternatives{true}, OptimizeTacking{true};
  bool AutomaticAdaptiveSettings{false}, LimitPassageDuration{true};
  bool AllowSpatialWindFallback{true};
  bool IsQuick() const { return EngineSettings.engine == wr::RoutingEngine::Quick; }
};
}

TEST(RoutingDefaults, BasicRestoresSearchEntryPointsOnly) {
  Configuration c;
  c.EngineSettings.SetEngineId("all");
  c.EngineSettings.autoEngines = 4;
  c.EngineSettings.allEngines = 0;
  const auto before = c;
  EXPECT_TRUE(wr::RestoreRoutingDefaults(c, wr::RoutingDefaultsScope::Basic));
  EXPECT_EQ(c.EngineSettings.engine, wr::RoutingEngine::Auto);
  EXPECT_EQ(c.MaxDivertedCourse, wr::kDefaultMaxDivertedCourse);
  EXPECT_FALSE(c.ExploreComfortAlternatives);
  EXPECT_FALSE(c.OptimizeTacking);
  EXPECT_EQ(c.EngineSettings.autoEngines, before.EngineSettings.autoEngines);
  EXPECT_EQ(c.EngineSettings.allEngines, before.EngineSettings.allEngines);
  EXPECT_EQ(c.DeltaTime, before.DeltaTime);
  EXPECT_EQ(c.LimitPassageDuration, before.LimitPassageDuration);
  EXPECT_TRUE(c.AllowSpatialWindFallback);
  EXPECT_EQ(c.SafetyMarginLand, before.SafetyMarginLand);
  EXPECT_FALSE(wr::RestoreRoutingDefaults(c, wr::RoutingDefaultsScope::Basic));
}

TEST(RoutingDefaults, AdvancedUsesFreshEngineSettingsAndKeepsLimitsOutsideScope) {
  Configuration c;
  c.EngineSettings.SetEngineId("all");
  c.EngineSettings.autoEngines = 0;
  c.EngineSettings.allEngines = 2;
  c.EngineSettings.quick.memoryBudgetMiB = 768;
  c.EngineSettings.original.memoryBudgetMiB = 512;
  c.EngineSettings.originalGribTimelineCacheMiB = 2000;
  c.EngineSettings.quick.offshoreStepMinutes = 240;
  EXPECT_TRUE(wr::RestoreRoutingDefaults(c, wr::RoutingDefaultsScope::Advanced));
  EXPECT_EQ(c.EngineSettings.engine, wr::RoutingEngine::All);
  EXPECT_EQ(c.EngineSettings.autoEngines, wr::kFirstInstallEnginesMask);
  EXPECT_EQ(c.EngineSettings.allEngines, wr::kFirstInstallEnginesMask);
  EXPECT_EQ(c.EngineSettings.mainPreset.id, "balanced");
  EXPECT_EQ(c.EngineSettings.quick.offshoreStepMinutes, 180);
  EXPECT_EQ(c.EngineSettings.quick.memoryBudgetMiB, 768);
  EXPECT_EQ(c.EngineSettings.original.memoryBudgetMiB, 512);
  EXPECT_EQ(c.EngineSettings.originalGribTimelineCacheMiB, 2000);
  EXPECT_TRUE(c.AutomaticAdaptiveSettings);
  EXPECT_EQ(c.DeltaTime, 3600);
  EXPECT_EQ(c.ByDegrees, wr::kDefaultHeadingStepDegrees);
  EXPECT_EQ(c.MaxSearchAngle, 120);
  EXPECT_EQ(c.RoutingEffortPercent, 100);
  EXPECT_FALSE(c.UseReverseReachabilityRecovery);
  EXPECT_FALSE(c.LimitPassageDuration);
  EXPECT_FALSE(c.AllowSpatialWindFallback);
  EXPECT_EQ(c.PassageDurationDays, 30);
  EXPECT_EQ(c.MaxDivertedCourse, 75);
  EXPECT_TRUE(c.ExploreComfortAlternatives);
  EXPECT_TRUE(c.OptimizeTacking);
  EXPECT_TRUE(c.UseMotor);
  EXPECT_TRUE(c.DetectLand);
  EXPECT_EQ(c.MinimumDepthMeters, 12.0);
  EXPECT_EQ(c.SafetyMarginLand, 2.0);
  EXPECT_EQ(c.UpwindEfficiency, 0.83);
  EXPECT_FALSE(wr::RestoreRoutingDefaults(c, wr::RoutingDefaultsScope::Advanced));
}

TEST(RoutingDefaults, RememberedDefaultsAreAllowlistedIndependentlyOfTheSelectedRoute) {
  const wxString path = "/PlugIns/WeatherRouting/LastUsedConfiguration";
  wxStringInputStream input("[PlugIns/WeatherRouting/LastUsedConfiguration]\n"
      "Boat=MyBoat.xml\nUseGrib=0\nSafetyMarginLand=3.5\nRoutingEngine=main\n"
      "AutoEngineMask=4\nAllEngineMask=0\nQuickMemoryBudgetMiB=1024\n");
  wxFileConfig preferences(input);
  Configuration c;
  const auto scope = wr::RoutingDefaultsScope::Both;
  ASSERT_TRUE(wr::RestoreRoutingDefaults(c, scope));
  wr::SaveRoutingDefaultsForNewRoutes(preferences, scope, c);
  preferences.SetPath(path);
  EXPECT_EQ(preferences.Read("Boat", ""), "MyBoat.xml");
  EXPECT_FALSE(preferences.ReadBool("UseGrib", true));
  EXPECT_DOUBLE_EQ(preferences.ReadDouble("SafetyMarginLand", 0), 3.5);
  EXPECT_EQ(preferences.ReadLong("QuickMemoryBudgetMiB", 0), 1024);
  EXPECT_EQ(wr::ReadRoutingEngineSettings(preferences).engine, wr::RoutingEngine::Auto);
  EXPECT_EQ(wr::ReadRoutingEngineSettings(preferences).allEngines, wr::kFirstInstallEnginesMask);
  EXPECT_EQ(preferences.ReadLong("MaxDivertedCourse", 0), 120);
  EXPECT_EQ(preferences.ReadLong("DeltaTime", 0), 3600);
  EXPECT_TRUE(preferences.ReadBool("/PlugIns/WeatherRouting/AdaptiveSettingsPreference/Enabled", false));
}

TEST(RoutingDefaults, RememberingOnlyBasicKeepsFreshEngineMembership) {
  wxStringInputStream input(wxEmptyString);
  wxFileConfig preferences(input);
  Configuration c;
  const auto scope = wr::RoutingDefaultsScope::Basic;
  ASSERT_TRUE(wr::RestoreRoutingDefaults(c, scope));
  wr::SaveRoutingDefaultsForNewRoutes(preferences, scope, c);
  preferences.SetPath("/PlugIns/WeatherRouting/LastUsedConfiguration");
  const auto engine = wr::ReadRoutingEngineSettings(preferences);
  EXPECT_EQ(engine.engine, wr::RoutingEngine::Auto);
  EXPECT_EQ(engine.autoEngines, wr::kFirstInstallEnginesMask);
  EXPECT_EQ(engine.allEngines, wr::kFirstInstallEnginesMask);
  EXPECT_FALSE(preferences.HasEntry("DeltaTime"));
  EXPECT_FALSE(preferences.HasEntry("/PlugIns/WeatherRouting/AdaptiveSettingsPreference/Enabled"));
}

TEST(RoutingEngineSettings, LegacyXmlSelectsMainWithoutResettingSavedValues) {
  TiXmlDocument document;
  document.Parse(R"(<Configuration dt="10800" ByDegrees="10" RoutingEffortPercent="200" MinimumDepthMeters="12" SafetyMarginLand="2" />)");
  auto& xml = *document.RootElement();
  auto settings = wr::ReadRoutingEngineSettings(xml);
  EXPECT_EQ(settings.engine, wr::RoutingEngine::Main);
  EXPECT_EQ(settings.mainPreset.id, "custom");
  wr::WriteRoutingEngineSettings(settings, xml);
  EXPECT_STREQ(xml.Attribute("dt"), "10800");
  EXPECT_STREQ(xml.Attribute("ByDegrees"), "10");
  EXPECT_STREQ(xml.Attribute("RoutingEffortPercent"), "200");
  EXPECT_STREQ(xml.Attribute("MinimumDepthMeters"), "12");
  EXPECT_STREQ(xml.Attribute("SafetyMarginLand"), "2");
}

TEST(RoutingEngineSettings, PrototypeQuickMigratesAndExplicitEngineTakesPrecedence) {
  TiXmlElement xml("Configuration");
  xml.SetAttribute("QuickRoute", 1);
  xml.SetAttribute("QuickMemoryBudgetMiB", 512);
  auto settings = wr::ReadRoutingEngineSettings(xml);
  EXPECT_EQ(settings.engine, wr::RoutingEngine::Quick);
  EXPECT_EQ(settings.quick.memoryBudgetMiB, 512);
  xml.SetAttribute("RoutingEngine", "main");
  EXPECT_EQ(wr::ReadRoutingEngineSettings(xml).engine, wr::RoutingEngine::Main);
}

TEST(RoutingEngineSettings, UnknownEngineIsPreservedForExplicitRejection) {
  TiXmlElement xml("Configuration");
  xml.SetAttribute("RoutingEngine", "future-engine");
  auto settings = wr::ReadRoutingEngineSettings(xml);
  EXPECT_EQ(settings.engine, wr::RoutingEngine::Unsupported);
  wr::WriteRoutingEngineSettings(settings, xml);
  EXPECT_STREQ(xml.Attribute("RoutingEngine"), "future-engine");
}

TEST(RoutingEngineSettings, XmlRoundTripPreservesBothEnginesAndPresetRevisions) {
  wr::RoutingEngineSettings settings;
  settings.engine = wr::RoutingEngine::Quick;
  settings.mainPreset = {"balanced", 7};
  settings.quick = {768, 240, 12.5, 85, {"balanced", 19}};
  TiXmlElement xml("Configuration");
  wr::WriteRoutingEngineSettings(settings, xml);
  // Metadata does not replace resolved settings with current factory values.
  EXPECT_EQ(wr::ReadRoutingEngineSettings(xml), settings);
}

TEST(RoutingEngineSettings, LastUsedDefaultsRoundTripAndReinstallKeepConfiguration) {
  wxStringInputStream input("[PlugIns/WeatherRouting/LastUsedConfiguration]\nDeltaTime=21600\nByDegrees=20\nQuickRoute=1\nQuickMemoryBudgetMiB=1024\n");
  wxFileConfig config(input);
  config.SetPath("/PlugIns/WeatherRouting/LastUsedConfiguration");
  auto settings = wr::ReadRoutingEngineSettings(config);
  EXPECT_EQ(settings.engine, wr::RoutingEngine::Quick);
  EXPECT_EQ(settings.quick.memoryBudgetMiB, 1024);
  wr::WriteRoutingEngineSettings(settings, config);
  wxStringOutputStream saved;
  ASSERT_TRUE(config.Save(saved));
  wxStringInputStream restoredInput(saved.GetString());
  wxFileConfig restored(restoredInput);
  restored.SetPath("/PlugIns/WeatherRouting/LastUsedConfiguration");
  EXPECT_EQ(wr::ReadRoutingEngineSettings(restored), settings);
  EXPECT_EQ(restored.ReadLong("DeltaTime", 0), 21600);
  EXPECT_EQ(restored.ReadLong("ByDegrees", 0), 20);
}

TEST(RoutingEngineSettings, SwitchingEnginesDoesNotChangeEitherSearchConfiguration) {
  Configuration c;
  c.EngineSettings.quick = {1024, 240, 15, 85, {"custom", 0}};
  const auto before = c;
  c.EngineSettings.SetEngineId("quick");
  c.EngineSettings.SetEngineId("main");
  EXPECT_EQ(c.EngineSettings, before.EngineSettings);
  EXPECT_EQ(c.DeltaTime, before.DeltaTime);
  EXPECT_EQ(c.ByDegrees, before.ByDegrees);
  EXPECT_EQ(c.RoutingEffortPercent, before.RoutingEffortPercent);
}

TEST(RoutingEngineSettings, ResetMainChangesOnlyItsSearchTuning) {
  Configuration c;
  c.EngineSettings.quick = {1024, 240, 15, 85, {"custom", 0}};
  const auto before = c;
  wr::ResetMainToBalanced(c);
  EXPECT_EQ(c.DeltaTime, 3600);
  EXPECT_EQ(c.ByDegrees, 10);
  EXPECT_EQ(c.RoutingEffortPercent, 100);
  EXPECT_EQ(c.MaxSearchAngle, 120);
  EXPECT_FALSE(c.UseReverseReachabilityRecovery);
  EXPECT_EQ(c.EngineSettings.mainPreset, (wr::SearchPreset{"balanced", 2}));
  EXPECT_EQ(c.EngineSettings.quick, before.EngineSettings.quick);
  EXPECT_EQ(c.EngineSettings.engine, before.EngineSettings.engine);
  EXPECT_EQ(c.MinimumDepthMeters, before.MinimumDepthMeters);
  EXPECT_EQ(c.SafetyMarginLand, before.SafetyMarginLand);
  EXPECT_EQ(c.UpwindEfficiency, before.UpwindEfficiency);
  EXPECT_EQ(c.UseMotor, before.UseMotor);
  EXPECT_EQ(c.AllowDataDeficient, before.AllowDataDeficient);
}

TEST(RoutingEngineSettings, ResetQuickPreservesItsMemoryBudgetAndEveryMainValue) {
  Configuration c;
  c.EngineSettings.quick = {96, 240, 15, 85, {"custom", 0}};
  const auto before = c;
  c.EngineSettings.ResetQuickToBalanced();
  EXPECT_EQ(c.EngineSettings.quick, (wr::QuickSearchSettings{96, 180, 10, 120, {"balanced", 2}}));
  EXPECT_EQ(c.EngineSettings.mainPreset, before.EngineSettings.mainPreset);
  EXPECT_EQ(c.DeltaTime, before.DeltaTime);
  EXPECT_EQ(c.ByDegrees, before.ByDegrees);
  EXPECT_EQ(c.MaxSearchAngle, before.MaxSearchAngle);
  EXPECT_EQ(c.RoutingEffortPercent, before.RoutingEffortPercent);
  EXPECT_EQ(c.MinimumDepthMeters, before.MinimumDepthMeters);
}

TEST(RoutingEngineSettings, ResultProvenanceSurvivesEngineSwitchAndPresetReset) {
  Configuration c;
  const auto main = wr::RoutingSearchSnapshot::Capture(c, true);
  c.EngineSettings.SetEngineId("quick");
  c.EngineSettings.quick.memoryBudgetMiB = 512;
  auto quick = wr::RoutingSearchSnapshot::Capture(c, true);
  quick.engine = "auto";
  quick.selectedEngine = "quick";
  EXPECT_EQ(quick.DisplayEngine(), "quick");
  quick.portfolioEngine = "combination";
  wr::ResetMainToBalanced(c);
  c.EngineSettings.ResetQuickToBalanced();
  c.EngineSettings.SetEngineId("main");
  EXPECT_EQ(main.engine, "main");
  EXPECT_EQ(main.timeStepSeconds, 10800);
  EXPECT_EQ(main.headingStepDegrees, 10);
  EXPECT_EQ(main.effortPercent, 200);
  EXPECT_EQ(quick.engine, "auto");
  EXPECT_EQ(quick.DisplayEngine(), "combination");
  EXPECT_EQ(quick.selectedEngine, "quick");
  EXPECT_EQ(quick.memoryBudgetMiB, 512);
  EXPECT_EQ(quick.timeStepSeconds, 10800);
}

TEST(RoutingEngineSettings, QuickUsesConfiguredNominalStepDespiteSavedOffshoreValue) {
  TiXmlElement xml("Configuration");
  xml.SetAttribute("RoutingEngine", "original");
  xml.SetAttribute("OriginalOffshoreStepMinutes", 180);
  xml.SetAttribute("QuickOffshoreStepMinutes", 240);
  Configuration c;
  c.EngineSettings = wr::ReadRoutingEngineSettings(xml);
  for (const int step : {600, 3600, 7200}) {
    c.DeltaTime = step;
    const auto snapshot = wr::RoutingSearchSnapshot::Capture(c, true);
    EXPECT_EQ(snapshot.timeStepSeconds, step);
    EXPECT_EQ(wr::QuickTimeStepSeconds(c.DeltaTime), step);
  }
  c.EngineSettings.SetEngineId("quick");
  EXPECT_EQ(wr::RoutingSearchSnapshot::Capture(c, true).timeStepSeconds, 14400);
}
TEST(RoutingEngineSettings, EffectiveStepExposesQualityFloorWithoutChangingSavedValues) {
  Configuration c;
  c.EngineSettings.SetEngineId("quick2");
  c.DeltaTime = 300;
  const auto snapshot = wr::RoutingSearchSnapshot::Capture(c, true);
  EXPECT_EQ(snapshot.configuredTimeStepSeconds, 300);
  EXPECT_EQ(snapshot.timeStepSeconds, 900);
  EXPECT_EQ(c.DeltaTime, 300);
  EXPECT_FALSE(snapshot.timeStepManaged);
  c.DeltaTime = 43200;
  EXPECT_EQ(wr::RoutingSearchSnapshot::Capture(c, true).timeStepSeconds, 21600);
  c.EngineSettings.SetEngineId("meridian");
  EXPECT_TRUE(wr::RoutingSearchSnapshot::Capture(c, true).timeStepManaged);
}

TEST(RoutingEngineSettings, QuickPresetResetsNominalStepAndPreservesStandardAndSafety) {
  Configuration c;
  c.EngineSettings.original.memoryBudgetMiB = 128;
  c.EngineSettings.quick = {512, 240, 15, 90, {"custom", 0}};
  const auto before = c;
  wr::ResetOriginalToBalanced(c);
  EXPECT_EQ(c.DeltaTime, 3600);
  EXPECT_EQ(c.EngineSettings.original.memoryBudgetMiB, 128);
  EXPECT_EQ(c.EngineSettings.quick, before.EngineSettings.quick);
  EXPECT_EQ(c.RoutingEffortPercent, before.RoutingEffortPercent);
  EXPECT_EQ(c.MinimumDepthMeters, before.MinimumDepthMeters);
  EXPECT_EQ(c.SafetyMarginLand, before.SafetyMarginLand);
  EXPECT_EQ(c.UseMotor, before.UseMotor);
}

TEST(RoutingEngineSettings, MissingQuickFieldsInitializeOnlyNewSettings) {
  TiXmlElement xml("Configuration");
  xml.SetAttribute("MainSearchPreset", "custom");
  xml.SetAttribute("QuickMemoryBudgetMiB", 96);
  auto settings = wr::ReadRoutingEngineSettings(xml);
  EXPECT_EQ(settings.quick.memoryBudgetMiB, 96);
  EXPECT_EQ(settings.quick.offshoreStepMinutes, 180);
  EXPECT_EQ(settings.quick.headingStepDegrees, 10);
  EXPECT_EQ(settings.mainPreset.id, "custom");
}

TEST(RoutingEngineSettings, OldBalancedPresetKeepsItsResolvedSampling) {
  TiXmlDocument document;
  document.Parse(R"(<Configuration RoutingEngine="quick" QuickSearchPreset="balanced" QuickSearchPresetRevision="1" QuickOffshoreStepMinutes="180" QuickHeadingStepDegrees="20" QuickMaximumSearchAngle="120" QuickShorelineResolution="0" QuickGribTimelineCacheMiB="64" />)");
  auto& xml = *document.RootElement();
  const auto settings = wr::ReadRoutingEngineSettings(xml);
  EXPECT_EQ(settings.quick.headingStepDegrees, 20);
  EXPECT_EQ(settings.quick.preset, (wr::SearchPreset{"balanced", 1}));
  EXPECT_EQ(wr::ReadShorelineResolution(xml, wr::kDefaultQuickShorelineResolution, "QuickShorelineResolution"), 0);
  wr::WriteRoutingEngineSettings(settings, xml);
  EXPECT_EQ(wr::ReadRoutingEngineSettings(xml), settings);
  EXPECT_STREQ(xml.Attribute("QuickGribTimelineCacheMiB"), "64");
}

TEST(ShorelineSettings, MigrationAndIndependentEngineRoundTrips) {
  TiXmlElement xml("Configuration");
  EXPECT_EQ(wr::ReadShorelineResolution(xml, 3), 3);
  EXPECT_EQ(wr::ReadShorelineResolution(xml, 4), 4);
  EXPECT_EQ(wr::ReadShorelineResolution(xml, 0, "QuickShorelineResolution"), 0);
  for (int main = 0; main < 5; ++main) for (int quick = 0; quick < 5; ++quick) {
    xml.SetAttribute("ShorelineResolution", main);
    xml.SetAttribute("QuickShorelineResolution", quick);
    EXPECT_EQ(wr::ReadShorelineResolution(xml, 4), main);
    EXPECT_EQ(wr::ReadShorelineResolution(xml, 0, "QuickShorelineResolution"), quick);
  }
}
TEST(ShorelineSettings, InvalidSavedValuesNeverSilentlyReduceDetail) {
  for (const char* value : {"-1", "5", "9999999999999999999999999", "bad", "1.5"}) {
    TiXmlElement xml("Configuration");
    xml.SetAttribute("ShorelineResolution", value);
    EXPECT_EQ(wr::ReadShorelineResolution(xml, 0), 4);
  }
}
TEST(ShorelineSettings, LastUsedDefaultsPreserveZeroAndIndependentQuickChoice) {
  wxStringInputStream input("ShorelineResolution=0\nQuickShorelineResolution=3\n");
  wxFileConfig c(input);
  EXPECT_EQ(wr::ReadShorelineResolution(c, 4), 0);
  EXPECT_EQ(wr::ReadShorelineResolution(c, 0, "QuickShorelineResolution"), 3);
}
TEST(ShorelineSettings, EngineSwitchingPresetsAndResultSnapshotPreservePassageChoice) {
  Configuration c;
  EXPECT_EQ(c.EffectiveShorelineResolution(), 3);
  c.EngineSettings.engine = wr::RoutingEngine::Quick;
  EXPECT_EQ(c.EffectiveShorelineResolution(), 3);
  c.QuickShorelineResolution = 2;
  auto result = wr::RoutingSearchSnapshot::Capture(c, true);
  c.EngineSettings.ResetQuickToBalanced();
  wr::ResetMainToBalanced(c);
  EXPECT_EQ(c.QuickShorelineResolution, 2);
  EXPECT_EQ(c.ShorelineResolution, 3);
  c.QuickShorelineResolution = 4;
  EXPECT_EQ(result.shorelineResolution, 3);
  EXPECT_TRUE(result.detectLand);
  c.EngineSettings.engine = wr::RoutingEngine::Main;
  EXPECT_EQ(c.EffectiveShorelineResolution(), 3);
}

TEST(ShorelineSettings, ChartChoiceMigratesSeparatelyAndSurvivesPresets) {
  TiXmlElement xml("Configuration");
  xml.SetAttribute("ShorelineResolution", 4);
  xml.SetAttribute("QuickShorelineResolution", 2);
  EXPECT_EQ(wr::ReadShorelineResolution(xml, 0, "ChartShorelineResolution"), 0);
  xml.SetAttribute("ChartShorelineResolution", 3);
  EXPECT_EQ(wr::ReadShorelineResolution(xml, 0, "ChartShorelineResolution"), 3);
  Configuration c; c.ChartShorelineResolution = 3;
  wr::ResetMainToBalanced(c); c.EngineSettings.ResetQuickToBalanced();
  EXPECT_EQ(c.ChartShorelineResolution, 3);
}

TEST(RoutingEngineSettings, IndependentMembershipDefaultsAndPersistence) {
  wr::RoutingEngineSettings settings;
  EXPECT_EQ(settings.autoEngines, 23U);
  EXPECT_EQ(settings.allEngines, 31U);
  EXPECT_FALSE(settings.autoEngines & wr::EngineBit(wr::RoutingEngine::Alternative));
  settings.autoEngines = wr::EngineBit(wr::RoutingEngine::Quick2) | wr::EngineBit(wr::RoutingEngine::Quick);
  settings.allEngines = wr::EngineBit(wr::RoutingEngine::Alternative);
  TiXmlElement xml("Configuration");
  wr::WriteRoutingEngineSettings(settings, xml);
  EXPECT_EQ(wr::ReadRoutingEngineSettings(xml), settings);
  wxStringInputStream empty("");
  wxFileConfig profile(empty);
  wr::WriteRoutingEngineSettings(settings, profile);
  EXPECT_EQ(wr::ReadRoutingEngineSettings(profile), settings);
  xml.SetAttribute("AutoEngineMask", "0");
  EXPECT_EQ(wr::ReadRoutingEngineSettings(xml).autoEngines, 0U);
  xml.SetAttribute("AllEngineMask", "2048");
  EXPECT_EQ(wr::ReadRoutingEngineSettings(xml).allEngines, 0U);
}
TEST(RoutingEngineSettings, ExperimentalAtlasMembershipRoundTripsWithoutChangingDefaults) {
  wr::RoutingEngineSettings settings;
  settings.autoEngines |= wr::EngineBit(wr::RoutingEngine::Atlas);
  settings.allEngines |= wr::EngineBit(wr::RoutingEngine::Atlas);
  TiXmlElement xml("Configuration");
  wr::WriteRoutingEngineSettings(settings, xml);
  EXPECT_EQ(wr::ReadRoutingEngineSettings(xml), settings);
  wxStringInputStream empty("");
  wxFileConfig profile(empty);
  wr::WriteRoutingEngineSettings(settings, profile);
  EXPECT_EQ(wr::ReadRoutingEngineSettings(profile), settings);
  EXPECT_EQ(wr::RoutingEngineSettings{}.autoEngines, 23U);
  EXPECT_EQ(wr::RoutingEngineSettings{}.allEngines, 31U);
}

TEST(RoutingEngineSettings, FeatureUpgradeDoesNotOfferToOverwritePersonalBoatsOrRoutes) {
  for (int version=124; version<=131; ++version)
    EXPECT_TRUE(wr::CanSkipBundledDataUpdate(version, 1, 32));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(0, 1, 32));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(123, 1, 32));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(133, 1, 32));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(131, 2, 0));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(132, 1, 34));
  for (int version = 124; version <= 132; ++version)
    EXPECT_TRUE(wr::CanSkipBundledDataUpdate(version, 1, 33));
}

TEST(RoutingEngineSettings, ToolkitUpgradeRetains134DataWithoutSkippingOlderDataUpdates) {
  EXPECT_TRUE(wr::CanSkipBundledDataUpdate(138, 1, 39));
  EXPECT_TRUE(wr::CanSkipBundledDataUpdate(142, 1, 43));
  EXPECT_TRUE(wr::CanSkipBundledDataUpdate(138, 1, 43));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(137, 1, 43));
  EXPECT_TRUE(wr::CanSkipBundledDataUpdate(209, 2, 10));
  EXPECT_TRUE(wr::CanSkipBundledDataUpdate(205, 2, 10));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(204, 2, 10));
  EXPECT_TRUE(wr::CanSkipBundledDataUpdate(205, 2, 6));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(0, 1, 39));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(0, 2, 6));
  EXPECT_TRUE(wr::CanSkipBundledDataUpdate(134, 1, 35));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(0, 1, 35));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(133, 1, 35));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(134, 1, 34));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(134, 1, 36));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(134, 2, 0));
  EXPECT_TRUE(wr::CanSkipBundledDataUpdate(150, 1, 52));
  EXPECT_TRUE(wr::CanSkipBundledDataUpdate(151, 1, 52));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(0, 1, 52));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(149, 1, 52));
  for (int previous : {150, 151, 152})
    EXPECT_TRUE(wr::CanSkipBundledDataUpdate(previous, 1, 53));
  for (int previous : {0, 149, 153})
    EXPECT_FALSE(wr::CanSkipBundledDataUpdate(previous, 1, 53));
}

TEST(PassageShorelineSettings, LegacyMigrationRetainsFinestExplicitChoice) {
  for (int main=0; main<5; ++main) for (int standard=0; standard<5; ++standard)
    for (int quick=0; quick<5; ++quick) {
      TiXmlElement xml("Configuration");
      xml.SetAttribute("ShorelineResolution",main);
      xml.SetAttribute("QuickShorelineResolution",standard);
      xml.SetAttribute("OriginalShorelineResolution",quick);
      xml.SetAttribute("ChartShorelineResolution",4);
      EXPECT_EQ(wr::ReadPassageShorelineResolution(xml,2), std::max({main,standard,quick}));
    }
  TiXmlElement old("Configuration");
  EXPECT_EQ(wr::ReadPassageShorelineResolution(old,3),3);
  old.SetAttribute("ShorelineResolution",0);
  EXPECT_EQ(wr::ReadPassageShorelineResolution(old,2),0);
  old.SetAttribute("QuickShorelineResolution","bad");
  EXPECT_EQ(wr::ReadPassageShorelineResolution(old,2),4);
}
TEST(PassageShorelineSettings, ExplicitChoiceWinsAndMirrorsOlderFormats) {
  for (int chosen=0; chosen<5; ++chosen) {
    TiXmlElement xml("Configuration");
    xml.SetAttribute("OriginalShorelineResolution",4);
    xml.SetAttribute("QuickShorelineResolution",4);
    xml.SetAttribute("ShorelineResolution",4);
    xml.SetAttribute("PassageShorelineResolution",chosen);
    EXPECT_EQ(wr::ReadPassageShorelineResolution(xml,2),chosen);
    wr::WritePassageShorelineResolution(xml,chosen);
    EXPECT_EQ(wr::ReadShorelineResolution(xml,2),chosen);
    EXPECT_EQ(wr::ReadShorelineResolution(xml,2,"QuickShorelineResolution"),chosen);
    EXPECT_EQ(wr::ReadShorelineResolution(xml,2,"OriginalShorelineResolution"),chosen);
  }
}
TEST(PassageShorelineSettings, LastUsedDefaultsMigrateAndRememberExplicitLowerChoice) {
  wxStringInputStream input("ShorelineResolution=2\nOriginalShorelineResolution=4\nQuickShorelineResolution=0\nChartShorelineResolution=0\n");
  wxFileConfig config(input);
  EXPECT_EQ(wr::ReadPassageShorelineResolution(config,2),4);
  wr::WritePassageShorelineResolution(config,1);
  EXPECT_EQ(wr::ReadPassageShorelineResolution(config,2),1);
  EXPECT_EQ(wr::ReadShorelineResolution(config,2,"OriginalShorelineResolution"),1);
  EXPECT_EQ(wr::ReadShorelineResolution(config,2,"QuickShorelineResolution"),1);
  EXPECT_EQ(wr::ReadShorelineResolution(config,4,"ChartShorelineResolution"),0);
}

TEST(RoutingEngineSettings, CompletionUpgradeRetains136DataAndManualPreferences) {
  EXPECT_TRUE(weather_routing::CanSkipBundledDataUpdate(136,1,37));
  for (int previous : {0,135,137})
    EXPECT_FALSE(weather_routing::CanSkipBundledDataUpdate(previous,1,37));
  EXPECT_FALSE(weather_routing::CanSkipBundledDataUpdate(136,2,4));
}

TEST(BundledDataUpgradePolicy, PerformanceReleaseKeepsExistingBundledData) {
  using weather_routing::CanSkipBundledDataUpdate;
  EXPECT_TRUE(CanSkipBundledDataUpdate(136, 1, 38));
  EXPECT_TRUE(CanSkipBundledDataUpdate(137, 1, 38));
  EXPECT_TRUE(CanSkipBundledDataUpdate(203, 2, 5));
  EXPECT_TRUE(CanSkipBundledDataUpdate(204, 2, 5));
  EXPECT_FALSE(CanSkipBundledDataUpdate(0, 1, 38));
  EXPECT_FALSE(CanSkipBundledDataUpdate(135, 1, 38));
  EXPECT_FALSE(CanSkipBundledDataUpdate(137, 2, 5));
}

TEST(BundledDataUpgradePolicy, CombinationUpgradePreservesExistingPersonalData) {
  EXPECT_TRUE(weather_routing::CanSkipBundledDataUpdate(150, 1, 51));
  EXPECT_FALSE(weather_routing::CanSkipBundledDataUpdate(0, 1, 51));
}

TEST(BundledDataUpgradePolicy, ConcurrentRoutingReleasePreservesPersonalData) {
  for (int installed : {138,139,140})
    EXPECT_TRUE(weather_routing::CanSkipBundledDataUpdate(installed,1,41));
  for (int installed : {205,206,207})
    EXPECT_TRUE(weather_routing::CanSkipBundledDataUpdate(installed,2,8));
  EXPECT_FALSE(weather_routing::CanSkipBundledDataUpdate(0,1,41));
  EXPECT_FALSE(weather_routing::CanSkipBundledDataUpdate(0,2,8));
  EXPECT_FALSE(weather_routing::CanSkipBundledDataUpdate(207,1,41));
}

TEST(BundledDataUpgradePolicy, QueryAndEndpointReleasePreservesPersonalData) {
  for (int installed : {138, 139, 140, 141})
    EXPECT_TRUE(weather_routing::CanSkipBundledDataUpdate(installed, 1, 42));
  for (int installed : {205, 206, 207, 208})
    EXPECT_TRUE(weather_routing::CanSkipBundledDataUpdate(installed, 2, 9));
  EXPECT_FALSE(weather_routing::CanSkipBundledDataUpdate(0, 1, 42));
  EXPECT_FALSE(weather_routing::CanSkipBundledDataUpdate(0, 2, 9));
  EXPECT_FALSE(weather_routing::CanSkipBundledDataUpdate(137, 1, 42));
  EXPECT_FALSE(weather_routing::CanSkipBundledDataUpdate(204, 2, 9));
  EXPECT_FALSE(weather_routing::CanSkipBundledDataUpdate(208, 1, 42));
  EXPECT_FALSE(weather_routing::CanSkipBundledDataUpdate(141, 2, 9));
}

TEST(RoutingEngineSettings, AdditionalEngineReleasePreservesExistingBundledData) {
  for (int installed = 138; installed <= 143; ++installed)
    EXPECT_TRUE(wr::CanSkipBundledDataUpdate(installed, 1, 44));
  for (int installed = 205; installed <= 210; ++installed)
    EXPECT_TRUE(wr::CanSkipBundledDataUpdate(installed, 2, 11));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(0, 1, 44));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(137, 1, 44));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(204, 2, 11));
}

TEST(RoutingEngineSettings, ExistingMembershipIsPreservedWhenAddingWayfinder) {
  const auto bit=wr::EngineBit(wr::RoutingEngine::Meridian);
  ASSERT_EQ(bit,64U);
  for (unsigned mask : {0U,23U,31U,63U,64U,96U,127U,128U,255U,512U,767U}) {
    wr::RoutingEngineSettings selected;selected.engine=wr::RoutingEngine::Auto;
    selected.autoEngines=mask;selected.allEngines=mask;
    TiXmlElement xml("Configuration");wr::WriteRoutingEngineSettings(selected,xml);
    EXPECT_EQ(wr::ReadRoutingEngineSettings(xml),selected);
    wxStringInputStream input("");wxFileConfig profile(input);
    wr::WriteRoutingEngineSettings(selected,profile);
    EXPECT_EQ(wr::ReadRoutingEngineSettings(profile),selected);
    wr::ApplyFirstUseEngineDefaults(selected,true);
    EXPECT_EQ(selected.autoEngines,mask);EXPECT_EQ(selected.allEngines,mask);
  }
  wr::RoutingEngineSettings fresh;wr::ApplyFirstUseEngineDefaults(fresh,false);
  EXPECT_EQ(fresh.autoEngines, 1791U);
  EXPECT_EQ(fresh.allEngines, 1791U);
  EXPECT_NE(fresh.autoEngines & bit, 0U);
  EXPECT_NE(fresh.allEngines & bit, 0U);
  const wr::RoutingEngine oldBits[]={wr::RoutingEngine::Original,wr::RoutingEngine::Quick2,
      wr::RoutingEngine::Quick,wr::RoutingEngine::Alternative,wr::RoutingEngine::Main,wr::RoutingEngine::Atlas};
  for(unsigned i=0;i<6;++i)EXPECT_EQ(wr::EngineBit(oldBits[i]),1U<<i);
}

TEST(RoutingEngineSettings, CorridorUpgradeKeepsInstalledDataAndExamples) {
  EXPECT_TRUE(wr::CanSkipBundledDataUpdate(144, 1, 45));
  EXPECT_TRUE(wr::CanSkipBundledDataUpdate(211, 2, 12));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(0, 1, 45));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(0, 2, 12));
}

TEST(RoutingEngineSettings, CoastalEngineUpgradeKeepsInstalledDataAndExamples) {
  for (int installed = 138; installed <= 145; ++installed)
    EXPECT_TRUE(wr::CanSkipBundledDataUpdate(installed, 1, 46));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(137, 1, 46));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(0, 1, 46));
}

TEST(RoutingEngineSettings, TackingAndNewtonUpgradeKeepsInstalledData) {
  EXPECT_TRUE(wr::CanSkipBundledDataUpdate(147, 1, 48));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(0, 1, 48));
}

TEST(RoutingEngineSettings, WayfinderUpgradeKeepsInstalledData) {
  EXPECT_TRUE(wr::CanSkipBundledDataUpdate(148, 1, 49));
  EXPECT_TRUE(wr::CanSkipBundledDataUpdate(149, 1, 50));
  EXPECT_FALSE(wr::CanSkipBundledDataUpdate(0, 1, 49));
}

TEST(PassageShorelineSettings, RegionalAreaIsPinnedAndLegacyLowIsIndependent) {
  TiXmlElement legacy("Configuration"), passage("Configuration");
  legacy.SetAttribute("ShorelineResolution", 1);
  wxStringInputStream input("RegionalSource=osm\nShorelineResolution=1\n");
  wxFileConfig config(input);
  EXPECT_EQ(wr::ReadPassageSource(config).source, "gshhg");
  const wr::PassageShoreline area{"osm", std::string(64, 'a') + ":1" + std::string(647, '0')};
  wr::WritePassageSource(config, area);
  wr::WritePassageSource(passage, area);
  wr::WritePassageShorelineResolution(passage, 4);
  EXPECT_EQ(wr::ReadPassageSource(config), area);
  EXPECT_EQ(wr::ReadPassageSource(legacy).source, "gshhg");
  EXPECT_EQ(wr::ReadPassageShorelineResolution(legacy, 2), 1);
  auto replacement = area;
  replacement.generation[0] = 'b';
  wr::WritePassageSource(config, replacement);
  EXPECT_EQ(wr::ReadPassageSource(passage), area);
  EXPECT_EQ(wr::ReadPassageSource(config), replacement);
  EXPECT_EQ(wr::ReadPassageShorelineResolution(passage, 2), 4);
  wr::WritePassageSource(passage, {"charts", {}});
  EXPECT_FALSE(passage.Attribute("OsmGeneration202612"));
  EXPECT_EQ(wr::ReadPassageSource(passage).source, "charts");
}

TEST(PassageShorelineSettings, ChartsAlwaysUseAnIndependentScoutAndNeverDowngrade) {
  const wr::PassageShoreline area{"osm", std::string(64, 'a') + ":" + std::string(648, '1')};
  EXPECT_EQ(area.Dataset(true, false), area);
  EXPECT_EQ(area.Dataset(true, true).source, "gshhg");
  const wr::PassageShoreline charts{"charts", {}};
  EXPECT_THROW(charts.Dataset(true, false), std::runtime_error);
  EXPECT_THROW(charts.Dataset(false, true), std::runtime_error);
  EXPECT_THROW(charts.Dataset(false, false), std::runtime_error);
  EXPECT_EQ(charts.Dataset(true, true).source, "gshhg");
  EXPECT_TRUE(wr::PassageShorelineSummary(4, true, false, area).Contains("OpenStreetMap"));
  EXPECT_FALSE(wr::PassageShorelineSummary(1, true, true, area).Contains("OpenStreetMap"));
}

TEST(PassageShorelineSettings, ImportedInvalidChoicesCannotSilentlyUseLow) {
  const auto mask = std::string(648, '1');
  const auto hash = std::string(64, 'c');
  for (const auto& key : {std::string(), hash, hash + ":" + std::string(648, '0'),
                          "/" + hash.substr(1) + ":" + mask, hash + "-" + mask,
                          hash + ":" + mask.substr(1), hash + ":" + mask.substr(1) + "X"}) {
    const wr::PassageShoreline invalid{"osm", key};
    EXPECT_THROW(invalid.Dataset(true, false), std::runtime_error);
  }
  const wr::PassageShoreline unknown{"future", {}};
  EXPECT_THROW(unknown.Dataset(true, false), std::runtime_error);
}
