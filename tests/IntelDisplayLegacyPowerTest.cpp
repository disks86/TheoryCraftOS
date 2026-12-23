/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Display power wells (DisplayLegacy.md sections 7.7 and 15.1) against register and Punit models: the Haswell/Broadwell power well 2
// request/state handshake with its other requesters and the BIOS takeover, the Valleyview Punit wells and display well initialisation,
// the DPIO common lane, the Cherryview pipe well, PHY common lanes and the DISPLAY_PHY_CONTROL copy; timeouts, sideband failures and
// the refusals when a PLL still runs.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using intel_display_legacy_test::Rig;
using intel_display_legacy_test::display_writes;
using intel_display_legacy_test::same_writes;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

class Hooks final : public IDisplayPowerHooks {
 public:
  std::vector<int> calls;   // 1 well 2 on, 2 well 2 disabling, 3 display on, 4 display disabling
  void power_well_2_enabled() override { calls.push_back(1); }
  void power_well_2_disabling() override { calls.push_back(2); }
  void display_well_enabled() override { calls.push_back(3); }
  void display_well_disabling() override { calls.push_back(4); }
};

// HSW_PWR_WELL_CTL2: the state bit follows the OR of every requester (CTL1 to CTL4), unless frozen.
static void model_hsw_well(Rig& rig, const bool* frozen) {
  auto update = [&rig, frozen](uint64_t) {
    if (*frozen) return;
    const uint64_t any = (rig.mmio.peek(0x45400) | rig.mmio.peek(0x45404) | rig.mmio.peek(0x45408) | rig.mmio.peek(0x4540C)) & (1u << 31);
    const uint64_t ctl2 = rig.mmio.peek(0x45404);
    rig.mmio.poke(0x45404, any ? (ctl2 | (1u << 30)) : (ctl2 & ~uint64_t{1u << 30}));
  };
  for (uint64_t r : {0x45400, 0x45404, 0x45408, 0x4540C}) rig.mmio.define(r).on_write(update);
}

static void test_hsw() {
  {
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    bool frozen = false;
    model_hsw_well(rig, &frozen);
    Hooks hooks;
    CHECK(!hsw_power_well_enabled(rig.io));
    CHECK(hsw_power_well_enable(rig.io, &hooks) == DisplayStatus::Ok);
    CHECK(hsw_power_well_enabled(rig.io) && hooks.calls == std::vector<int>{1});
    CHECK(same_writes(display_writes(rig.mmio), {{0x45404, 0x80000000}, {0x41000, 0x80000000}}));
    // Another requester (the KVMR register) keeps it on.
    rig.mmio.poke(0x45408, 0x80000000);
    bool still_on = false;
    CHECK(hsw_power_well_disable(rig.io, &hooks, &still_on) == DisplayStatus::Ok && still_on);
    CHECK(hooks.calls == (std::vector<int>{1, 2}) && hsw_power_well_enabled(rig.io));
    rig.mmio.poke(0x45408, 0);
    CHECK(hsw_power_well_disable(rig.io, nullptr, &still_on) == DisplayStatus::Ok && !still_on);
    CHECK(rig.mmio.peek(0x45404) == 0);
  }
  {  // The state never comes: the request is withdrawn, no hook, no VGA write.
    Rig rig(Platform::Broadwell, Pch::LynxPointLp, true, true);
    bool frozen = true;
    model_hsw_well(rig, &frozen);
    Hooks hooks;
    const uint64_t start = rig.time.now_us();
    CHECK(hsw_power_well_enable(rig.io, &hooks) == DisplayStatus::Timeout);
    CHECK(rig.time.now_us() - start >= 1000 && rig.mmio.peek(0x45404) == 0 && hooks.calls.empty());
    CHECK(rig.mmio.writes_to(0x41000).empty());
    rig.mmio.poke(0x45404, 0xC0000000);
    CHECK(hsw_power_well_disable(rig.io, &hooks) == DisplayStatus::Timeout);   // state stuck on
  }
  {  // Takeover of the BIOS request.
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    bool frozen = false;
    model_hsw_well(rig, &frozen);
    rig.mmio.poke(0x45400, 0x80000000);
    rig.mmio.poke(0x45404, 0x40000000);
    Hooks hooks;
    CHECK(hsw_power_well_takeover(rig.io, &hooks) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x45400) == 0 && rig.mmio.peek(0x45404) == 0xC0000000 && hooks.calls == std::vector<int>{1});
    rig.mmio.clear_log();
    CHECK(hsw_power_well_takeover(rig.io, &hooks) == DisplayStatus::Ok && display_writes(rig.mmio).empty());   // nothing to take over
  }
  {
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    CHECK(hsw_power_well_enable(rig.io, nullptr) == DisplayStatus::WrongPlatform);
    CHECK(hsw_power_well_disable(rig.io, nullptr) == DisplayStatus::WrongPlatform);
    CHECK(hsw_power_well_takeover(rig.io, nullptr) == DisplayStatus::WrongPlatform && display_writes(rig.mmio).empty());
  }
}

static void test_punit() {
  {
    Rig rig(Platform::Valleyview);
    rig.model_punit();
    rig.boxes.set_iosf(0x04, 0x60, 0xFFFFFFFF);
    rig.boxes.set_iosf(0x04, 0x61, 0xFFFFFFFF);
    CHECK(punit_set_well(rig.io, PunitWell::Display, WellState::On) == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(0x04, 0x60) == 0xFFFFFF3F && rig.boxes.iosf(0x04, 0x61) == 0xFFFFFF3F);   // index 3: bits 7:6
    WellState state = WellState::PowerGated;
    CHECK(punit_well_state(rig.io, PunitWell::Display, &state) == DisplayStatus::Ok && state == WellState::On);
    CHECK(punit_set_well(rig.io, PunitWell::DpioTxBLanes23, WellState::ClockGated) == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(0x04, 0x60) == ((0xFFFFFF3Fu & ~(3u << 14)) | 1u << 14));
    const size_t count = rig.boxes.iosf_requests().size();
    CHECK(punit_set_well(rig.io, PunitWell::DpioTxBLanes23, WellState::ClockGated) == DisplayStatus::Ok);   // already: two reads
    CHECK(rig.boxes.iosf_requests().size() == count + 2);
    CHECK(punit_set_well(rig.io, PunitWell::DpioCommonD, WellState::On) == DisplayStatus::InvalidArgument);   // Cherryview only
  }
  {  // The status never follows: Timeout after 100 ms of 500 us polls.
    Rig rig(Platform::Valleyview);
    rig.model_punit();
    rig.stuck_wells = 1u << 5;
    rig.boxes.set_iosf(0x04, 0x61, 3u << 10);
    const uint64_t start = rig.time.now_us();
    CHECK(punit_set_well(rig.io, PunitWell::DpioCommonBc, WellState::On) == DisplayStatus::Timeout);
    CHECK(rig.time.now_us() - start >= 100000 && rig.time.now_us() - start < 102000);
  }
  {  // Sideband failures, no sideband, wrong platform.
    Rig rig(Platform::Valleyview);
    rig.boxes.iosf_never_completes(true);
    CHECK(punit_set_well(rig.io, PunitWell::Display, WellState::On) == DisplayStatus::SidebandFailed);
    Rig none(Platform::Valleyview, Pch::None, false, false, false);
    WellState state;
    CHECK(punit_well_state(none.io, PunitWell::Display, &state) == DisplayStatus::NoSideband);
    Rig hsw(Platform::Haswell, Pch::LynxPointH);
    CHECK(punit_set_well(hsw.io, PunitWell::Display, WellState::On) == DisplayStatus::WrongPlatform);
    CHECK(chv_set_pipe_well(rig.io, 0, WellState::On) == DisplayStatus::WrongPlatform);
  }
  {  // Cherryview pipe wells in DSPSSPM.
    Rig rig(Platform::Cherryview);
    rig.model_punit();
    rig.boxes.set_iosf(0x04, 0x36, 0x003F003F);
    CHECK(chv_set_pipe_well(rig.io, 0, WellState::On) == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(0x04, 0x36) == 0x003C003C);
    CHECK(chv_set_pipe_well(rig.io, 2, WellState::Reset) == DisplayStatus::Ok && rig.boxes.iosf(0x04, 0x36) == 0x002C002C);
    CHECK(chv_set_pipe_well(rig.io, 3, WellState::On) == DisplayStatus::InvalidArgument);
    rig.stuck_wells = 1u << 17;
    CHECK(chv_set_pipe_well(rig.io, 1, WellState::On) == DisplayStatus::Timeout);
  }
}

static void test_vlv_display_well() {
  {
    Rig rig(Platform::Valleyview);
    rig.model_punit();
    rig.boxes.set_iosf(0x04, 0x61, 3u << 6);
    rig.mmio.poke(0x186200, 0x00000800 | 0x00000004);   // DPOUNIT gate left on by the firmware, another bit too
    const uint64_t pp0 = rig.io.address(reg::kPpControl, 0), pp1 = rig.io.address(reg::kPpControl, 1);
    rig.mmio.poke(pp1, 0x00000008);
    Hooks hooks;
    CHECK(vlv_display_well_enable(rig.io, &hooks, nullptr, 200) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x186014) == 0x30000000 && rig.mmio.peek(0x186018) == 0x30004000);
    CHECK(rig.mmio.peek(0x186200) == 0x10000800);
    CHECK(rig.mmio.peek(0x186504) == 0x4 && rig.mmio.peek(0x186024) == 200 && rig.mmio.writes_to(0x1F0400).size() == 1);
    CHECK(rig.mmio.peek(0x1F1400) == 0x80000000);
    CHECK(rig.mmio.peek(pp0) == 0xABCD0000 && rig.mmio.peek(pp1) == 0xABCD0008);
    CHECK(hooks.calls == std::vector<int>{3});
    CHECK(vlv_display_well_disable(rig.io, &hooks) == DisplayStatus::Ok);
    CHECK(hooks.calls == (std::vector<int>{3, 4}) && (rig.boxes.iosf(0x04, 0x61) & (3u << 6)) == 3u << 6);
  }
  {  // The well does not come on: gated again, no initialisation.
    Rig rig(Platform::Valleyview);
    rig.model_punit();
    rig.stuck_wells = 1u << 3;
    rig.boxes.set_iosf(0x04, 0x61, 3u << 6);
    Hooks hooks;
    CHECK(vlv_display_well_enable(rig.io, &hooks, nullptr, 200) == DisplayStatus::Timeout);
    CHECK(hooks.calls.empty() && display_writes(rig.mmio).empty() && (rig.boxes.iosf(0x04, 0x60) & (3u << 6)) == 3u << 6);
  }
  {  // Cherryview: the pipe A well; three PLLs get their reference.
    Rig rig(Platform::Cherryview);
    rig.model_punit();
    rig.boxes.set_iosf(0x04, 0x36, 0x00030003);
    CHECK(vlv_display_well_enable(rig.io, nullptr, nullptr, 200) == DisplayStatus::Ok);
    CHECK((rig.boxes.iosf(0x04, 0x36) & 0x00030003) == 0 && rig.mmio.peek(0x186030) == 0x30004000);
  }
  {
    Rig rig(Platform::Broadwell, Pch::LynxPointH);
    CHECK(vlv_display_well_enable(rig.io, nullptr, nullptr, 200) == DisplayStatus::WrongPlatform);
    CHECK(vlv_display_well_disable(rig.io, nullptr) == DisplayStatus::WrongPlatform);
  }
}

static void test_vlv_dpio() {
  Rig rig(Platform::Valleyview);
  rig.model_punit();
  rig.boxes.set_iosf(0x04, 0x61, 3u << 10);
  CHECK(vlv_dpio_common_enable(rig.io) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0x182110) == 1 && (rig.boxes.iosf(0x04, 0x61) & (3u << 10)) == 0);
  rig.mmio.poke(0x186018, 0x80000000);   // pipe B PLL still running
  CHECK(vlv_dpio_common_disable(rig.io) == DisplayStatus::WrongState && rig.mmio.peek(0x182110) == 1);
  rig.mmio.poke(0x186018, 0);
  CHECK(vlv_dpio_common_disable(rig.io) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0x182110) == 0 && (rig.boxes.iosf(0x04, 0x61) & (3u << 10)) == 3u << 10);
  rig.stuck_wells = 1u << 5;
  CHECK(vlv_dpio_common_enable(rig.io) == DisplayStatus::Timeout && rig.mmio.peek(0x182110) == 0);
  Rig chv(Platform::Cherryview);
  CHECK(vlv_dpio_common_enable(chv.io) == DisplayStatus::WrongPlatform);
}

static void test_chv_phy() {
  {  // The DISPLAY_PHY_CONTROL copy.
    ChvPhyControl control;
    control.set_common_lane_reset_deasserted(1, true);
    control.override_lanes(0, 1, 0xA);
    control.set_ldo_delay(1, 2);
    control.set_power_mode(1, 0, 5);
    CHECK(control.value() == (2u | 0xAu << 15 | 1u << 28 | 2u << 25 | 5u << 8));
    control.release_lanes(0, 1);
    control.set_common_lane_reset_deasserted(1, false);
    CHECK(control.value() == (0xAu << 15 | 2u << 25 | 5u << 8));
  }
  {  // PHY0: well, power good, DW28 and DW6_CH1, then the reset deassert.
    Rig rig(Platform::Cherryview);
    rig.model_punit();
    rig.boxes.set_iosf(0x04, 0x61, 3u << 10);
    rig.mmio.poke(0x1E0104, 0x80000000);
    rig.boxes.set_iosf(0x12, 0x8170, 0x000000F0);
    ChvPhyControl control;
    control.set_value(0x00006000);
    CHECK(chv_phy_common_enable(rig.io, 0, control) == DisplayStatus::Ok);
    const uint32_t dw28 = rig.boxes.iosf(0x12, 0x8170);
    CHECK((dw28 & sb::kDpioDynpwrdownenCh0) && (dw28 & sb::kDpioCl1powerdownen) &&
          (dw28 & sb::kDpioSusClkConfigMask.mask()) == sb::kDpioSusClkConfigGateClkreq);
    CHECK(rig.boxes.iosf(0x12, 0x8098) == sb::kDpioDynpwrdownenCh1);
    CHECK(rig.boxes.iosf(0x1A, 0x8178) == 0);
    CHECK(same_writes(display_writes(rig.mmio), {{0x1E0100, 0x00006001}}) && control.value() == 0x00006001);
    CHECK(rig.time.total_delay_us() >= 1);
    CHECK(chv_phy_common_disable(rig.io, 0, control) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x1E0100) == 0x00006000 && (rig.boxes.iosf(0x04, 0x61) & (3u << 10)) == 3u << 10);
  }
  {  // PHY1 on the second DPIO port: DW30.
    Rig rig(Platform::Cherryview);
    rig.model_punit();
    rig.mmio.poke(0x1E0104, 0x40000000);
    ChvPhyControl control;
    CHECK(chv_phy_common_enable(rig.io, 1, control) == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(0x1A, 0x8178) == sb::kDpioCl2LdofusePwrenb && rig.boxes.iosf(0x1A, 0x8170) != 0);
    CHECK(rig.boxes.iosf(0x12, 0x8170) == 0 && control.value() == 2);
    rig.mmio.poke(0x186030, 0x80000000);   // pipe C PLL running
    CHECK(chv_phy_common_disable(rig.io, 1, control) == DisplayStatus::WrongState && control.value() == 2);
    CHECK(chv_phy_common_disable(rig.io, 0, control) == DisplayStatus::Ok);   // PHY0 holds pipes A and B only
  }
  {  // No power good: Timeout, the well gated again, the reset left asserted.
    Rig rig(Platform::Cherryview);
    rig.model_punit();
    rig.boxes.set_iosf(0x04, 0x61, 3u << 10);
    ChvPhyControl control;
    CHECK(chv_phy_common_enable(rig.io, 0, control) == DisplayStatus::Timeout);
    CHECK((rig.boxes.iosf(0x04, 0x60) & (3u << 10)) == 3u << 10 && rig.mmio.writes_to(0x1E0100).empty());
  }
  {
    Rig rig(Platform::Cherryview);
    ChvPhyControl control;
    CHECK(chv_phy_common_enable(rig.io, 2, control) == DisplayStatus::InvalidArgument);
    Rig vlv(Platform::Valleyview);
    CHECK(chv_phy_common_enable(vlv.io, 0, control) == DisplayStatus::WrongPlatform);
    Rig none(Platform::Cherryview, Pch::None, false, false, false);
    CHECK(chv_phy_common_enable(none.io, 0, control) == DisplayStatus::NoSideband);
  }
}

int main() {
  test_hsw();
  test_punit();
  test_vlv_display_well();
  test_vlv_dpio();
  test_chv_phy();
  if (g_failed) {
    printf("IntelDisplayLegacyPowerTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyPowerTest: all passed\n");
  return 0;
}
