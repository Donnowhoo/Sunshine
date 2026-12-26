/**
 * @file tests/unit/test_display_pair.cpp
 * @brief Verify registration and hotplug decisions with no desktop or input devices.
 */

// test includes
#include "../tests_common.h"

// local includes
#include "src/display_pair_policy.h"

using namespace display_pair;

TEST(DisplayPair, OnlyVerifiedSingleNamedDuplicationSkipsTemporaryDevice) {
  for (unsigned mask = 0; mask < 16; ++mask) {
    EXPECT_EQ(reuse_target(mask & 1, mask & 2, mask & 4, mask & 8), mask == 15);
  }
}

TEST(DisplayPair, PresetWaitEndsBeforeConfirmationOrOnStaleCapture) {
  for (int clear_at : {0, 1, 310, 742, 850, 15000}) {
    int clock = 0;
    const bool ok = settle_preset([]() {
      return true;
    },
                                  [&]() {
                                    return clock < clear_at;
                                  },
                                  [&]() {
                                    return clock;
                                  },
                                  [&](int delay) {
                                    clock += delay;
                                  });
    EXPECT_EQ(ok, clear_at <= 850);
    EXPECT_TRUE(clock <= 850);
    EXPECT_TRUE(clock <= clear_at + 19);
    EXPECT_TRUE(clear_at || !clock);
  }
  int clock = 0;
  EXPECT_FALSE(settle_preset([&]() {
    return clock < 40;
  },
                             []() {
                               return true;
                             },
                             [&]() {
                               return clock;
                             },
                             [&](int delay) {
                               clock += delay;
                             }));
  EXPECT_EQ(clock, 40);
}

TEST(DisplayPair, ReopensOneVerifiedOutputAndSkipsOrdinaryEnumeration) {
  int scans = 0;
  int opens = 0;
  auto verify = [&]() {
    ++scans;
    return true;
  };
  auto open = [&]() {
    ++opens;
    return true;
  };
  const auto steady = []() {
    return true;
  };
  for (int i = -1; i <= 2; ++i) {
    EXPECT_FALSE(reopen_capture(i, 1, steady, verify, open));
    EXPECT_FALSE(reopen_capture(i, 3, steady, verify, open));
    EXPECT_EQ(reopen_capture(i, 2, steady, verify, open), i == 0 || i == 1);
  }
  EXPECT_EQ(scans, 4);
  EXPECT_EQ(opens, 2);
}

TEST(DisplayPair, FallsBackIfSwitchArrivesDuringValidationOrReopen) {
  for (int change = 0; change < 4; ++change) {
    int polls = 0;
    int opens = 0;
    auto same = [&]() {
      return polls++ != change;
    };
    auto verify = []() {
      return true;
    };
    auto open = [&]() {
      ++opens;
      return true;
    };
    EXPECT_FALSE(reopen_capture(0, 2, same, verify, open));
    EXPECT_EQ(opens, change >= 2 ? 1 : 0);
  }
}

TEST(DisplayPair, FailedOrUnverifiedPresetReopenUsesFullProbe) {
  int calls = 0;
  const auto yes = []() {
    return true;
  };
  auto fail = [&]() {
    ++calls;
    return false;
  };
  EXPECT_FALSE(reopen_capture(1, 2, yes, fail, fail));
  EXPECT_EQ(calls, 1);
  EXPECT_FALSE(reopen_capture(1, 2, yes, yes, fail));
  EXPECT_EQ(calls, 2);
  int checks = 0;
  auto changed = [&]() {
    return ++checks == 1;
  };
  EXPECT_FALSE(reopen_capture(1, 2, yes, changed, yes));
  EXPECT_EQ(checks, 2);
}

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

TEST(DisplayPair, BrightControlBusyDefersAutomaticReattachButNotCommands) {
  recovery_t guard;
  EXPECT_TRUE(guard.wait_ms(1000, true, false, true, true) > 0);
  EXPECT_TRUE(guard.wait_ms(1440, true, false, true, true) > 0);
  EXPECT_EQ(guard.wait_ms(1760, true, true, true, true), 0u);
  EXPECT_EQ(guard.wait_ms(2120, false, false, true, true), 0u);
}

TEST(DisplayPair, BusyCannotStrandAHeadlessDesktopOrBlockRecoveryForever) {
  recovery_t guard;
  EXPECT_TRUE(guard.wait_ms(1800, true, false, true, true) > 0);
  EXPECT_EQ(guard.wait_ms(2000, true, false, false, true), 0u);
  EXPECT_EQ(guard.wait_ms(8500, true, false, true, true), 0u);
  EXPECT_EQ(guard.wait_ms(9500, true, false, true, true), 0u);
  EXPECT_EQ(guard.wait_ms(9700, false, false, true, true), 0u);
  EXPECT_TRUE(guard.wait_ms(9800, true, false, true, true) > 0);
}

TEST(DisplayPair, CoalescesWakeHotplugAndCancelsRepairWhenPanelsReturn) {
  recovery_t guard;
  guard.wake(1000);
  EXPECT_TRUE(guard.wait_ms(3100, false, false, true, true) > 0);
  EXPECT_TRUE(guard.wait_ms(3650, false, false, true, true) > 0);
  EXPECT_EQ(guard.wait_ms(3990, false, false, true, false), 0u);
  EXPECT_TRUE(guard.wait_ms(4300, false, false, true, true) > 0);
  EXPECT_EQ(guard.wait_ms(4301, false, true, true, true), 0u);
}

TEST(DisplayPair, SustainedDriftGetsOneBoundedRepairWindow) {
  recovery_t guard;
  guard.wake(0);
  EXPECT_TRUE(guard.wait_ms(2010, false, false, true, true) > 0);
  EXPECT_EQ(guard.wait_ms(3600, false, false, true, true), 0u);
  EXPECT_EQ(guard.wait_ms(3601, false, false, true, false), 0u);
  EXPECT_FALSE(guard.waking(9000));
  EXPECT_EQ(guard.wait_ms(9050, false, false, true, true), 0u);
}

TEST(DisplayPair, MissingPanelsDuringWakeDoNotEagerlyActivateStandby) {
  recovery_t guard;
  guard.wake(1000);
  EXPECT_EQ(guard.wait_ms(2600, false, false, true, true, true), 5400u);
  EXPECT_EQ(guard.wait_ms(5000, false, false, true, true, true), 3000u);
  EXPECT_EQ(guard.wait_ms(5100, false, false, true, false), 0u);
  EXPECT_EQ(guard.wait_ms(6000, false, false, true, true, true), 2000u);
  EXPECT_EQ(guard.wait_ms(8000, false, false, true, true, true), 0u);
}

TEST(DisplayPair, WakeGuardNeverBlocksHeadlessRecoveryOrAnExplicitCommand) {
  recovery_t guard;
  guard.wake(1000);
  EXPECT_EQ(guard.wait_ms(2100, false, false, false, true, true), 0u);
  EXPECT_EQ(guard.wait_ms(2200, true, true, true, true, true), 0u);
  EXPECT_TRUE(guard.wait_ms(2300, false, false, true, true) > 0);
  EXPECT_EQ(guard.wait_ms(3700, false, false, true, true), 0u);
}

TEST(DisplayPair, DirectPowerRequiresVerifiedEnrollmentAndPreservesTheWakePath) {
  EXPECT_FALSE(direct_power(false, 2, 2, choice_e::physical));
  EXPECT_FALSE(direct_power(true, 2, 1, choice_e::physical));
  EXPECT_FALSE(direct_power(true, 1, 2, choice_e::physical));
  EXPECT_FALSE(direct_power(true, 2, 2, choice_e::hold));
  EXPECT_TRUE(direct_power(true, 2, 2, choice_e::physical));
  EXPECT_TRUE(direct_power(true, 2, 2, choice_e::dummy));
  EXPECT_FALSE(direct_power(true, 1, 2, choice_e::dummy));
  EXPECT_FALSE(direct_power(true, 0, 2, choice_e::dummy));
}

TEST(DisplayPair, WakeDoesNotInterpretTransientDummyAsNewOffRequest) {
  policy_t policy;
  policy.power(true);
  EXPECT_EQ(policy.select(2, 2, false, choice_e::physical), choice_e::physical);
  EXPECT_EQ(policy.select(2, 2, false, choice_e::dummy, false), choice_e::physical);
  EXPECT_FALSE(policy.off);
  policy.power(false);
  EXPECT_EQ(policy.select(2, 2, false, choice_e::physical, false), choice_e::dummy);
}

TEST(DisplayPair, ShellMustSurviveLogonAndReplacementBeforeAutomaticSwitch) {
  desktop_guard_t g;
  EXPECT_EQ(g.wait_ms(0, 0, true, false, true, true, false), 4000u);
  EXPECT_EQ(g.wait_ms(3000, 1, true, false, true, false, false), 2500u);
  EXPECT_EQ(g.wait_ms(5499, 1, true, false, true, false, false), 1u);
  EXPECT_EQ(g.wait_ms(5500, 1, true, false, true, false, false), 0u);
  EXPECT_EQ(g.wait_ms(6000, 2, true, false, true, true, false), 2500u);
  EXPECT_EQ(g.wait_ms(8500, 2, true, false, true, true, false), 2000u);
  EXPECT_EQ(g.wait_ms(9500, 2, true, false, true, true, false), 1000u);
  EXPECT_EQ(g.wait_ms(10500, 2, true, false, true, true, false), 0u);
}

TEST(DisplayPair, PresetAndLiveStreamPostponeRepairButKeepRecoveryAvailable) {
  desktop_guard_t g;
  EXPECT_EQ(g.wait_ms(1, 0, false, false, false, true, true), 0u);
  EXPECT_EQ(g.wait_ms(50, 1, true, true, false, true, true), 0u);
  EXPECT_EQ(g.wait_ms(3000, 1, true, false, true, true, true), 500u);
  EXPECT_EQ(g.wait_ms(4000, 1, true, false, true, true, false), 2000u);
  for (unsigned i = 5000; i < 60000; i += 100) {
    EXPECT_EQ(g.wait_ms(i, 1, true, false, false, true, false), 4000u);
  }
  EXPECT_EQ(g.wait_ms(60100, 1, true, false, true, true, false), 2000u);
  EXPECT_EQ(g.wait_ms(60200, 1, true, false, true, false, false), 0u);
  EXPECT_EQ(g.wait_ms(64000, 1, true, false, true, true, false), 2000u);
  EXPECT_EQ(g.wait_ms(66000, 1, true, false, true, true, false), 0u);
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

TEST(DisplayPair, StandbyReopenRequiresBothCaptureNamesAndTargets) {
  auto p = simulated(false, false).snapshot();
  ASSERT_TRUE(simulated(false, true).enroll(p));
  auto map = simulated(true, false);
  auto lookup = [](const auto &s) {
    return s.id == 0 ? "DISPLAY1" : "DISPLAY2";
  };
  const std::vector<std::string> names {"DISPLAY1", "DISPLAY2"};
  EXPECT_TRUE(map.standby_capture(p, names, lookup));
  map.raw.modes[0].sourceMode.width = 2048;
  map.raw.modes[0].sourceMode.height = 1536;
  map.raw.modes[1].sourceMode.position.x = 2048;
  EXPECT_TRUE(map.standby_capture(p, {"DISPLAY2", "DISPLAY1"}, lookup));
  EXPECT_FALSE(map.standby_capture(p, {"DISPLAY1"}, lookup));
  EXPECT_FALSE(map.standby_capture(p, {"DISPLAY1", "DISPLAY1"}, lookup));
  EXPECT_FALSE(map.standby_capture(p, {"", "DISPLAY2"}, lookup));
  EXPECT_FALSE(map.standby_capture(p, {"DISPLAY1", "DISPLAY3"}, lookup));
  EXPECT_FALSE(map.standby_capture(p, names, [](const auto &) {
    return "DISPLAY1";
  }));
  EXPECT_FALSE(simulated(false, false).standby_capture(p, names, lookup));
  map.raw.paths.push_back(*fake_output(0, true).active());
  EXPECT_FALSE(map.standby_capture(p, names, lookup));
}

TEST(DisplayPair, StandbyReopenRejectsIncompleteOrChangedRoutes) {
  auto p = simulated(false, false).snapshot();
  ASSERT_TRUE(simulated(false, true).enroll(p));
  const auto valid = [&](auto map) {
    return map.standby_capture(p, {"A", "B"}, [](const auto &s) {
      return s.id ? "B" : "A";
    });
  };
  auto map = simulated(true, false);
  ASSERT_TRUE(valid(map));
  map.outputs[1].id[0] = L'X';
  EXPECT_FALSE(valid(map));
  map = simulated(true, false);
  map.outputs[1].routes[1].sourceInfo.id = 0;
  EXPECT_FALSE(valid(map));
  map = simulated(true, false);
  map.outputs[1].routes[1].targetInfo.targetAvailable = FALSE;
  EXPECT_FALSE(valid(map));
  map = simulated(true, false);
  map.outputs[1].routes[1].targetInfo.rotation = DISPLAYCONFIG_ROTATION_ROTATE90;
  EXPECT_FALSE(valid(map));
  map = simulated(true, false);
  map.raw.modes[1].sourceMode.width = 0;
  EXPECT_FALSE(valid(map));
  map = simulated(true, false);
  map.outputs[0].routes[0].targetInfo.adapterId.LowPart = 1;
  EXPECT_FALSE(valid(map));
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

TEST(DisplayPair, RequestsProgressive60ForBothStandbyOutputsBeforeAutomaticTiming) {
  auto p = simulated(false, false).snapshot();
  auto map = simulated(false, true);
  ASSERT_TRUE(map.enroll(p));
  const auto selected = plan(map, p, choice_e::dummy, [](auto &) {
    return true;
  });
  ASSERT_TRUE(selected.has_value());
  for (const auto &path : selected->paths) {
    EXPECT_EQ(path.targetInfo.refreshRate.Numerator, 60u);
    EXPECT_EQ(path.targetInfo.refreshRate.Denominator, 1u);
    EXPECT_EQ(path.targetInfo.scanLineOrdering, DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE);
    EXPECT_EQ(path.targetInfo.modeInfoIdx, DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
  }
}

TEST(DisplayPair, KeepsSavedGeometryIfBothSixtyHertzVariantsFail) {
  auto p = simulated(false, false).snapshot();
  auto map = simulated(false, true);
  ASSERT_TRUE(map.enroll(p));
  const auto selected = plan(map, p, choice_e::dummy, [](auto &layout) {
    return !layout.paths[0].targetInfo.refreshRate.Numerator;
  });
  ASSERT_TRUE(selected.has_value());
  EXPECT_EQ(selected->modes[1].sourceMode.width, 2560u);
  EXPECT_EQ(selected->paths[1].targetInfo.scanLineOrdering, DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED);
}

TEST(DisplayPair, SupportsFractionalSixtyWithoutReducingResolution) {
  auto p = simulated(false, false).snapshot();
  auto map = simulated(false, true);
  ASSERT_TRUE(map.enroll(p));
  const auto selected = plan(map, p, choice_e::dummy, [](auto &layout) {
    return layout.paths[1].targetInfo.refreshRate.Denominator == 1001;
  });
  ASSERT_TRUE(selected.has_value());
  EXPECT_EQ(selected->modes[0].sourceMode.height, 1440u);
  EXPECT_EQ(selected->paths[0].targetInfo.refreshRate.Numerator, 60000u);
}

TEST(DisplayPair, NoSecondWriteForAlreadyRestoredPhysicalLayout) {
  auto p = simulated(false, false).snapshot();
  auto map = simulated(false, true);
  ASSERT_TRUE(map.enroll(p));
  fake_desktop_t api {};
  EXPECT_TRUE(transition(api, map, p, choice_e::physical, true));
  EXPECT_EQ(api.writes, 0);
}

TEST(DisplayPair, RestoresChangedGeometryOrRefreshOnWake) {
  auto p = simulated(false, false).snapshot();
  auto map = simulated(false, true);
  ASSERT_TRUE(map.enroll(p));
  for (int problem = 0; problem < 3; ++problem) {
    auto changed = map;
    if (problem == 0) {
      changed.raw.modes[1].sourceMode.width = 1920;
    } else if (problem == 1) {
      changed.raw.modes[1].sourceMode.position.x = 1920;
    } else {
      p.panels[1].target.targetVideoSignalInfo.vSyncFreq = {165, 1};
      changed.raw.modes[3].targetMode.targetVideoSignalInfo.vSyncFreq = {60, 1};
    }
    fake_desktop_t api {};
    EXPECT_TRUE(transition(api, changed, p, choice_e::physical, true));
    EXPECT_EQ(api.writes, 1);
  }
}

TEST(DisplayPair, ANewShellOrPowerTransactionVetoesTheLastWrite) {
  auto p = simulated(false, false).snapshot();
  fake_desktop_t api {};
  auto map = api.read(true);
  ASSERT_TRUE(map.enroll(p));
  bool checked = false;
  EXPECT_FALSE(transition(api, map, p, choice_e::dummy, false, [&]() {
    checked = true;
    return false;
  }));
  EXPECT_TRUE(checked);
  EXPECT_EQ(api.writes, 0);
}

TEST(DisplayPair, CustomStandbySourceSizesAtSixtyArePreserved) {
  auto p = simulated(false, false).snapshot();
  auto map = simulated(true, true);
  ASSERT_TRUE(map.enroll(p));
  auto &left = map.outputs[2].routes[0];
  auto &right = map.outputs[3].routes[1];
  left.targetInfo.refreshRate = {60000, 1001};
  right.targetInfo.refreshRate = {60, 1};
  map.raw.modes[0].sourceMode.width = 2880;
  map.raw.modes[0].sourceMode.height = 1800;
  map.raw.modes[1].sourceMode.position.x = 2880;
  EXPECT_FALSE(map.standby_drift(p));
  right.targetInfo.refreshRate = {30, 1};
  EXPECT_TRUE(map.standby_drift(p));
  left.targetInfo.refreshRate = {144, 1};
  EXPECT_TRUE(map.standby_drift(p));
  auto invalid = map;
  invalid.outputs[2].routes[0].sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
  EXPECT_FALSE(invalid.standby_drift(p));
  invalid = map;
  invalid.raw.modes[0].id = 99;
  EXPECT_FALSE(invalid.standby_drift(p));
  invalid = map;
  invalid.outputs[3].routes[1].targetInfo.refreshRate = {0, 0};
  EXPECT_FALSE(invalid.standby_drift(p));
  invalid = map;
  invalid.outputs[0].routes[0].flags = DISPLAYCONFIG_PATH_ACTIVE;
  EXPECT_FALSE(invalid.standby_drift(p));
  EXPECT_FALSE(simulated(false, true).standby_drift(p));
}

TEST(DisplayPair, TimingRepairRequiresStableTargetsAndKeepsDesktopGeometry) {
  auto p = simulated(false, false).snapshot();
  auto map = simulated(true, true);
  ASSERT_TRUE(map.enroll(p));
  map.outputs[2].routes[0].targetInfo.refreshRate = {144, 1};
  map.outputs[3].routes[1].targetInfo.refreshRate = {30, 1};
  map.raw.modes[0].sourceMode.width = 2880;
  map.raw.modes[0].sourceMode.height = 1800;
  map.raw.modes[1].sourceMode.position.x = 2880;

  struct mock_t {
    inventory_t now;  ///< Change after validation to simulate a display race.
    bool deny {};  ///< Refuse both safe rates.
    unsigned writes {};  ///< Count actual submissions.
    layout_t last {};  ///< Last submitted layout.

    /// @brief Simulate a fresh inventory check.
    inventory_t read(bool) const {
      return now;
    }

    /// @brief Only the exact fractional refresh rate validates on this mock.
    bool submit(layout_t &candidate, bool validate) {
      if (validate) {
        return !deny && candidate.paths[0].targetInfo.refreshRate.Denominator == 1001;
      }
      ++writes;
      last = candidate;
      return true;
    }
  };

  mock_t api {map};
  const auto allow = []() {
    return true;
  };
  EXPECT_FALSE(repair_standby(api, simulated(false, true), p, allow));
  api.deny = true;
  EXPECT_FALSE(repair_standby(api, map, p, allow));
  api.deny = false;
  api.now.outputs.pop_back();
  EXPECT_FALSE(repair_standby(api, map, p, allow));
  api.now = map;
  ++api.now.raw.modes[1].sourceMode.position.x;
  EXPECT_FALSE(repair_standby(api, map, p, allow));
  api.now = map;
  api.now.outputs[2].routes[0].targetInfo.refreshRate = {60, 1};
  EXPECT_FALSE(repair_standby(api, map, p, allow));
  api.now = map;
  EXPECT_FALSE(repair_standby(api, map, p, []() {
    return false;
  }));
  EXPECT_EQ(api.writes, 0u);
  ASSERT_TRUE(repair_standby(api, map, p, allow));
  EXPECT_EQ(api.writes, 1u);
  ASSERT_EQ(api.last.paths.size(), 2u);
  ASSERT_EQ(api.last.modes.size(), 2u);
  EXPECT_EQ(api.last.modes[0].sourceMode.width, 2880u);
  EXPECT_EQ(api.last.modes[0].sourceMode.height, 1800u);
  EXPECT_EQ(api.last.modes[1].sourceMode.width, 2560u);
  EXPECT_EQ(api.last.modes[1].sourceMode.position.x, 2880);
  for (const auto &r : api.last.paths) {
    EXPECT_EQ(r.targetInfo.refreshRate.Numerator, 60000u);
    EXPECT_EQ(r.targetInfo.refreshRate.Denominator, 1001u);
    EXPECT_EQ(r.targetInfo.modeInfoIdx, DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
  }
}

TEST(DisplayPair, DoesNotReapplyTransientThirdOutputAfterWakeRace) {
  auto p = simulated(false, false).snapshot();
  auto map = simulated(false, true);
  ASSERT_TRUE(map.enroll(p));
  map.outputs[2].routes[0].flags = DISPLAYCONFIG_PATH_ACTIVE;
  map.outputs[2].routes[0].sourceInfo.id = 2;

  // A wake can briefly leave two real outputs plus one dongle.
  struct desktop_with_extra_t {
    inventory_t before;  ///< Three active outputs during a reconnect.
    unsigned writes {};  ///< Layout applications.

    /// @brief Simulate a transient target loss immediately after the first write.
    inventory_t read(bool all) const {
      if (writes) {
        auto next = simulated(false, all);
        if (all) {
          auto available = before.outputs[2].routes[0];
          available.flags = 0;
          next.outputs[2].routes.push_back(available);
        } else {
          next.outputs.pop_back();
        }
        return next;
      }
      if (all) {
        return before;
      }
      auto active = before;
      active.outputs.pop_back();
      active.raw.paths.push_back(*active.outputs.back().active());
      return active;
    }

    /// @brief Accept both a repair and a possible rollback.
    bool submit(layout_t &, bool validate) {
      if (!validate) {
        ++writes;
      }
      return true;
    }
  };

  desktop_with_extra_t api {map};
  EXPECT_FALSE(transition(api, map, p, choice_e::physical, true));
  EXPECT_EQ(api.writes, 1u);
}
#endif
