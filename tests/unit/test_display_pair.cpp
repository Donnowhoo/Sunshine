/**
 * @file tests/unit/test_display_pair.cpp
 * @brief Verify registration and hotplug decisions with no desktop or input devices.
 */

// test includes
#include "../tests_common.h"

// local includes
#include "src/display_pair_policy.h"

using namespace display_pair;

TEST(DisplayPair, OnlySwitchCompletePairs) {
  policy_t p;
  EXPECT_EQ(p.select(2, 2, false), choice_e::physical);
  EXPECT_EQ(p.select(1, 2, false), choice_e::hold);
  EXPECT_EQ(p.select(0, 1, false), choice_e::hold);
  EXPECT_EQ(p.select(0, 2, false), choice_e::dummy);
  EXPECT_EQ(p.select(1, 2, false), choice_e::dummy);
  EXPECT_EQ(p.select(2, 2, false), choice_e::physical);
}

TEST(DisplayPair, PowerOffCanKeepBothConnectorsPresent) {
  policy_t p;
  p.power(false);
  EXPECT_EQ(p.select(2, 2, true), choice_e::hold);
  EXPECT_EQ(p.select(2, 1, false), choice_e::hold);
  for (int i = 0; i < 100; ++i) {
    EXPECT_EQ(p.select(2, 2, false), choice_e::dummy);
  }
  p.power(true);
  EXPECT_EQ(p.select(1, 2, false), choice_e::dummy);
  EXPECT_EQ(p.select(2, 2, false), choice_e::physical);
}

TEST(DisplayPair, RedockingAfterAnExplicitOffRestoresTheRealPair) {
  policy_t p;
  p.power(false);
  EXPECT_EQ(p.select(0, 2, false), choice_e::dummy);
  EXPECT_EQ(p.select(2, 2, false), choice_e::physical);
}

TEST(DisplayPair, ManualDetachAndWakeAreNotConfusedWithEnumeration) {
  policy_t p;
  EXPECT_EQ(p.select(2, 2, false, choice_e::physical), choice_e::physical);
  EXPECT_EQ(p.select(2, 2, false, choice_e::dummy), choice_e::dummy);
  EXPECT_EQ(p.select(2, 2, false, choice_e::dummy), choice_e::dummy);
  p.power(true);
  EXPECT_EQ(p.select(2, 2, false, choice_e::dummy), choice_e::physical);
}

TEST(DisplayPair, NewDevicesAndPartialPairsNeverTriggerRemoval) {
  policy_t p;
  for (unsigned physical = 0; physical < 3; ++physical) {
    for (unsigned dummy = 0; dummy < 3; ++dummy) {
      EXPECT_EQ(p.select(physical, dummy, true), choice_e::hold);
    }
  }
  EXPECT_EQ(p.select(1, 1, false), choice_e::hold);
}

#ifdef _WIN32
  // local includes
  #include "src/platform/windows/display_pair_ccd.h"

namespace {
  /// @brief Build two independent source routes for each simulated display.
  output_t fake_output(unsigned id, bool active) {
    output_t o {};
    o.id[0] = static_cast<wchar_t>(L'A' + id);
    o.name = L"Same model";
    for (unsigned source = 0; source < 2; ++source) {
      DISPLAYCONFIG_PATH_INFO r {};
      r.sourceInfo.id = source;
      r.targetInfo.id = id;
      r.targetInfo.targetAvailable = TRUE;
      r.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
      r.sourceInfo.modeInfoIdx = source;
      r.targetInfo.modeInfoIdx = 2 + source;
      r.flags = active && source == id % 2 ? DISPLAYCONFIG_PATH_ACTIVE : 0;
      o.routes.push_back(r);
    }
    return o;
  }

  /// @brief Build an inventory with real outputs A and B and standby outputs C and D.
  inventory_t simulated(bool standby, bool all) {
    inventory_t m {};
    m.raw.modes.resize(4);
    for (unsigned i = 0; i < 4; ++i) {
      bool active = (i >= 2) == standby;
      if (!active && !all) {
        continue;
      }
      auto o = fake_output(i, active);
      if (active) {
        m.raw.paths.push_back(*o.active());
        auto &s = m.raw.modes[i % 2];
        s.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
        s.id = i % 2;
        s.sourceMode.width = 2560;
        s.sourceMode.height = 1440;
        s.sourceMode.position.x = 2560 * (i % 2);
        auto &t = m.raw.modes[2 + i % 2];
        t.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
        t.id = i;
      }
      m.outputs.push_back(o);
    }
    return m;
  }

  /// @brief Fake display backend with race injection and write counters.
  struct fake_desktop_t {
    bool standby {};  ///< Which pair is active.
    bool unplug {};  ///< Remove one target during validation.
    bool deny {};  ///< Refuse every proposed layout.
    bool wrong {};  ///< Simulate an incomplete new topology.
    int writes {};  ///< Apply attempts including rollback.
    bool headless {};  ///< Physical outputs vanished before Windows activated the dongles.

    /// @brief Return simulated CCD state.
    inventory_t read(bool all) const {
      if (headless && !writes) {
        inventory_t pending;
        if (all) {
          pending.outputs = {fake_output(2, false), fake_output(3, false)};
        }
        return pending;
      }
      auto map = simulated(standby, all);
      if ((all && unplug) || (!all && wrong && writes == 1)) {
        map.outputs.pop_back();
      }
      return map;
    }

    /// @brief Accept independent sources and record applied pairs.
    bool submit(layout_t &layout, bool validation) {
      if (deny || layout.paths.size() != 2 || layout.paths[0].sourceInfo.id == layout.paths[1].sourceInfo.id) {
        return false;
      }
      if (!validation) {
        standby = layout.paths[0].targetInfo.id >= 2;
        ++writes;
      }
      return true;
    }
  };
}  // namespace

TEST(DisplayPair, RegisterOnlyTwoAdditionalTargets) {
  auto p = simulated(false, false).snapshot();
  auto map = simulated(false, true);
  ASSERT_TRUE(map.enroll(p));
  EXPECT_TRUE(p.valid());
  EXPECT_EQ(p.dongles[0][0], L'C');
  EXPECT_EQ(p.dongles[1][0], L'D');
  EXPECT_EQ(map.current(p), choice_e::physical);
  map.outputs.push_back(fake_output(4, false));
  EXPECT_FALSE(map.enroll(p));
  EXPECT_FALSE(map.known(p));
  p.dongles[1] = p.panels[0].id;
  EXPECT_FALSE(p.valid());
}

TEST(DisplayPair, FallbackResolutionAndExactPhysicalTiming) {
  auto p = simulated(false, false).snapshot();
  auto map = simulated(false, true);
  ASSERT_TRUE(map.enroll(p));
  const auto fhd = plan(map, p, choice_e::dummy, [](auto &candidate) {
    return candidate.modes[0].sourceMode.width == 1920;
  });
  ASSERT_TRUE(fhd.has_value());
  EXPECT_EQ(fhd->modes[1].sourceMode.position.x, 1920);
  EXPECT_EQ(fhd->modes[1].sourceMode.height, 1080u);
  const auto physical = plan(map, p, choice_e::physical, [](auto &) {
    return true;
  });
  ASSERT_TRUE(physical.has_value());
  EXPECT_EQ(physical->modes.size(), 4u);
  EXPECT_EQ(physical->paths[1].targetInfo.modeInfoIdx, 3u);
  map.outputs[2].routes.resize(1);
  map.outputs[3].routes.resize(1);
  EXPECT_FALSE(plan(map, p, choice_e::dummy, [](auto &) {
                 return true;
               }).has_value());
}

TEST(DisplayPair, RecoverFromNoActiveOutputsOnlyWithVerifiedDongles) {
  auto p = simulated(false, false).snapshot();
  ASSERT_TRUE(simulated(false, true).enroll(p));
  fake_desktop_t api {};
  api.headless = true;
  const auto disconnected = api.read(true);
  auto incomplete = disconnected;
  incomplete.outputs.pop_back();
  EXPECT_FALSE(transition(api, incomplete, p, choice_e::dummy, false));
  EXPECT_FALSE(transition(api, simulated(false, true), p, choice_e::dummy, false));
  EXPECT_EQ(api.writes, 0);
  EXPECT_TRUE(transition(api, disconnected, p, choice_e::dummy, false));
  EXPECT_EQ(api.writes, 1);
  EXPECT_TRUE(api.standby);
}

TEST(DisplayPair, TransactionsAreIdempotentAndRollbackPartialActivation) {
  auto p = simulated(false, false).snapshot();
  auto map = simulated(false, true);
  ASSERT_TRUE(map.enroll(p));
  fake_desktop_t api {};
  EXPECT_TRUE(transition(api, map, p, choice_e::physical, false));
  EXPECT_EQ(api.writes, 0);
  api.unplug = true;
  EXPECT_FALSE(transition(api, map, p, choice_e::dummy, false));
  api.unplug = false;
  api.deny = true;
  EXPECT_FALSE(transition(api, map, p, choice_e::dummy, false));
  EXPECT_EQ(api.writes, 0);
  api.deny = false;
  api.wrong = true;
  EXPECT_FALSE(transition(api, map, p, choice_e::dummy, false));
  EXPECT_EQ(api.writes, 2);
  EXPECT_FALSE(api.standby);
  api.wrong = false;
  EXPECT_TRUE(transition(api, map, p, choice_e::dummy, false));
  EXPECT_TRUE(transition(api, api.read(true), p, choice_e::dummy, false));
  EXPECT_EQ(api.writes, 3);
  EXPECT_TRUE(transition(api, api.read(true), p, choice_e::physical, true));
  EXPECT_EQ(api.writes, 4);
}
#endif
