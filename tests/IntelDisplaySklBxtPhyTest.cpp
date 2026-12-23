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

// The Broxton / Gemini Lake DPIO PHYs (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.6.2) against a register model written from
// the document: the power-on bits per platform, PHY_POWER_GOOD following the power-on bit, GRC_DONE on the RCOMP source, the init
// order with the temporary source bring-up, the verify-and-skip rule, every timeout, the lane latency optimisation and lane status.
#include <stdint.h>
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBxtPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint32_t kPwron = 0x138090;
constexpr uint32_t kPhyBase[3] = {0x6C000, 0x162000, 0x163000};
constexpr uint32_t kFamily[3] = {0x64C90, 0x64C80, 0x64CA0};
constexpr uint32_t kPowerGood = 1u << 16, kReserved = 1u << 7, kResetDis = 1u << 31, kGrcDone = 1u << 22;
constexpr uint32_t kDw28Bits = 1u << 23 | 1u << 22 | 3u;

DisplayInfo info_for(uint16_t id, uint8_t version) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, 0, Stepping{}, &info);
  CHECK(ok);
  return info;
}
DisplayInfo broxton() { return info_for(0x5A84, 9); }
DisplayInfo gemini_lake() { return info_for(0x3184, 10); }

// The PHYs: PHY_POWER_GOOD follows the power-on bit of each PHY (unless `dead_phy` names one that never powers up), GRC_DONE is set
// on every PHY (unless `no_grc`), the GRC code of every PHY is `grc`.
struct Model {
  RegisterModel r{"bxt", 0x200000};
  FakeDriverTime time;
  const uint32_t* bits;
  int dead_phy = -1;
  Model(bool glk, uint8_t grc, bool no_grc = false) {
    static constexpr uint32_t kBxtBits[3] = {1u << 0, 1u << 1, 0}, kGlkBits[3] = {1u << 0, 1u << 3, 1u << 1};
    bits = glk ? kGlkBits : kBxtBits;
    r.define(kPwron).on_write([this](uint64_t v) {
      for (int phy = 0; phy < 3; ++phy) {
        if (bits[phy] == 0) continue;
        const bool good = (v & bits[phy]) != 0 && phy != dead_phy;
        r.poke_bits(kPhyBase[phy], good ? kPowerGood : 0u, good ? 0u : kPowerGood);
      }
    });
    for (int phy = 0; phy < 3; ++phy) {
      r.poke(kPhyBase[phy] + 0x18C, no_grc ? 0u : kGrcDone);
      r.poke(kPhyBase[phy] + 0x198, uint32_t{grc} << 24);
    }
  }
  // A PHY brought up by firmware with exactly what init programs.
  void preset_enabled(uint8_t phy, uint8_t grc_copy, bool dual) {
    r.poke_bits(kPwron, bits[phy]);
    r.poke_bits(kPhyBase[phy], kPowerGood);
    r.poke_bits(kFamily[phy], kResetDis);
    r.poke_bits(kPhyBase[phy] + 0x70, kDw28Bits);
    if (dual) r.poke_bits(kPhyBase[phy] + 0x358, 1u << 28);
    r.poke_bits(kPhyBase[phy] + 0x198, uint32_t{grc_copy} << 16 | uint32_t{grc_copy} << 8 | grc_copy);
    r.poke_bits(kPhyBase[phy] + 0x1A0, 1u << 15 | 1u << 1);
  }
};

void test_tables() {
  const DisplayInfo bxt = broxton(), glk = gemini_lake();
  RegisterModel r("x", 0x200000);
  FakeDriverTime time;
  IntelDisplaySklBxtPhy b(r, time, bxt), g(r, time, glk);
  CHECK(b.phy_count() == 2 && g.phy_count() == 3);
  CHECK(b.dual_channel(0) && !b.dual_channel(1) && !g.dual_channel(0));
  CHECK(b.rcomp_source(0) == 1 && b.rcomp_source(1) == IntelDisplaySklBxtPhy::kNoPhy && b.rcomp_source(2) == IntelDisplaySklBxtPhy::kNoPhy);
  CHECK(g.rcomp_source(0) == 1 && g.rcomp_source(1) == IntelDisplaySklBxtPhy::kNoPhy && g.rcomp_source(2) == 1);
  CHECK(b.power_on_bit(0) == 1 && b.power_on_bit(1) == 2 && b.power_on_bit(2) == 0);
  CHECK(g.power_on_bit(0) == 1 && g.power_on_bit(1) == 8 && g.power_on_bit(2) == 2);
  // Well instances count ports: A -> PHY1, BC/B -> PHY0, C -> PHY2 (Gemini Lake only).
  CHECK(b.phy_of_well(0) == 1 && b.phy_of_well(1) == 0 && b.phy_of_well(2) == IntelDisplaySklBxtPhy::kNoPhy);
  CHECK(g.phy_of_well(0) == 1 && g.phy_of_well(1) == 0 && g.phy_of_well(2) == 2);
  CHECK(IntelDisplaySklBxtPhy::lane_optim_mask(1) == 0 && IntelDisplaySklBxtPhy::lane_optim_mask(2) == 0x5);
  CHECK(IntelDisplaySklBxtPhy::lane_optim_mask(4) == 0xD && IntelDisplaySklBxtPhy::lane_optim_mask(9) == 0);
  // The generated register helpers agree with the bases used here.
  for (uint32_t phy = 0; phy < 3; ++phy) {
    CHECK(phy::BxtPortCl1cmDw0(phy) == kPhyBase[phy]);
    CHECK(reg::BxtPhyCtlFamily(phy) == kFamily[phy]);
  }
  // Not a Broxton-class part: no PHYs at all.
  IntelDisplaySklBxtPhy skl(r, time, info_for(0x1916, 9));
  CHECK(skl.phy_count() == 0);
  CHECK(skl.init(0) == BxtPhyStatus::NoSuchPhy);
  CHECK(skl.power_well(0, true) == BxtPhyStatus::NoSuchPhy);
  CHECK(!skl.well_enabled(0));
  uint8_t mask = 0;
  CHECK(skl.lane_optim(kPortA, &mask) == BxtPhyStatus::NoSuchPhy);
  CHECK(r.write_count() == 0);
}

// Broxton PHY0 (dual channel) with its RCOMP source PHY1 off: PHY1 comes up for the copy and goes down again after.
void test_broxton_init_with_source_off() {
  Model m(false, 0x5A);
  IntelDisplaySklBxtPhy phy(m.r, m.time, broxton());
  CHECK(phy.init(0) == BxtPhyStatus::Ok);
  CHECK(phy.is_enabled(0));
  CHECK(!phy.is_enabled(1));
  CHECK((m.r.peek(kPwron) & 3u) == 1u);
  CHECK(phy.grc_code() == 0x5A);
  CHECK((m.r.peek(kPhyBase[0] + 0x198) & 0xFFFFFFu) == 0x5A5A5Au);
  CHECK((m.r.peek(kPhyBase[0] + 0x1A0) & (1u << 15 | 1u << 1)) == (1u << 15 | 1u << 1));
  CHECK((m.r.peek(kPhyBase[0] + 0x24) & 0xFF00u) == 0xE400u);
  CHECK((m.r.peek(kPhyBase[0] + 0x28) & 0xFF00u) == 0xE400u);
  CHECK((m.r.peek(kPhyBase[0] + 0x70) & kDw28Bits) == kDw28Bits);
  CHECK((m.r.peek(kPhyBase[0] + 0x358) & (1u << 28)) != 0);
  // PHY1 was powered and released before PHY0 was powered; then PHY1 was taken down after PHY0's reset release.
  const auto pw = m.r.writes_to(kPwron);
  CHECK(pw.size() == 3);
  CHECK(pw.size() == 3 && pw[0] == 2u && pw[1] == 3u && pw[2] == 1u);
  CHECK(m.r.wrote_in_order({{kFamily[1], kResetDis}, {kPhyBase[0] + 0x1A0, 1u << 15 | 1u << 1}, {kFamily[0], kResetDis}, {kFamily[1], 0}}));
  CHECK(m.time.total_delay_us() < IntelDisplaySklBxtPhy::kGlkResetDelayUs);   // no Gemini Lake reset delay
  CHECK(phy.verify(0));
}

void test_broxton_source_on_and_skip() {
  Model m(false, 0x33);
  IntelDisplaySklBxtPhy phy(m.r, m.time, broxton());
  CHECK(phy.power_well(0, true) == BxtPhyStatus::Ok);   // well A = PHY1, no RCOMP source
  CHECK(phy.well_enabled(0) && !phy.well_enabled(1));
  CHECK(m.r.peek(kPhyBase[1] + 0x1A0) == 0);            // no GRC override on the source itself
  CHECK(phy.power_well(1, true) == BxtPhyStatus::Ok);   // well BC = PHY0, its source already on
  CHECK(phy.well_enabled(1) && phy.well_enabled(0));
  CHECK(m.r.writes_to(kPwron).size() == 2);             // PHY1 stayed on
  // Enabled and correct: a second init writes nothing.
  m.r.clear_log();
  CHECK(phy.init(0) == BxtPhyStatus::Ok);
  CHECK(m.r.write_count() == 0);
  CHECK(phy.reprogrammed() == 0);
  // Enabled with a wrong GRC copy: re-run.
  m.r.poke(kPhyBase[0] + 0x198, (0x33u << 24) | 0x111111u);
  CHECK(!phy.verify(0));
  CHECK(phy.init(0) == BxtPhyStatus::Ok);
  CHECK(phy.reprogrammed() == 1);
  CHECK(phy.verify(0));
  // Enabled without the dual-channel power-down: re-run too.
  m.r.poke_bits(kPhyBase[0] + 0x358, 0, 1u << 28);
  CHECK(!phy.verify(0));
  CHECK(phy.init(0) == BxtPhyStatus::Ok && phy.reprogrammed() == 2);
  // Down: reset first, then power.
  m.r.clear_log();
  CHECK(phy.power_well(1, false) == BxtPhyStatus::Ok);
  CHECK(m.r.wrote_in_order({{kFamily[0], 0}, {kPwron, 2}}));
  CHECK(!phy.well_enabled(1) && phy.well_enabled(0));
}

void test_enabled_states() {
  Model m(false, 0x10);
  IntelDisplaySklBxtPhy phy(m.r, m.time, broxton());
  m.preset_enabled(1, 0, false);
  CHECK(phy.is_enabled(1));
  m.r.poke_bits(kPhyBase[1], kReserved);   // PHY_RESERVED set: not enabled
  CHECK(!phy.is_enabled(1));
  m.r.poke_bits(kPhyBase[1], 0, kReserved);
  m.r.poke_bits(kFamily[1], 0, kResetDis);  // reset not released
  CHECK(!phy.is_enabled(1));
  // Firmware left PHY0 enabled with the source's current code: verified from the source's REF_DW6 without a copy made here.
  Model f(false, 0x42);
  IntelDisplaySklBxtPhy fp(f.r, f.time, broxton());
  f.preset_enabled(1, 0, false);
  f.preset_enabled(0, 0x42, true);
  CHECK(fp.verify(0));
  f.r.clear_log();
  CHECK(fp.init(0) == BxtPhyStatus::Ok);
  CHECK(f.r.write_count() == 0);
}

void test_gemini_lake() {
  Model m(true, 0x77);
  IntelDisplaySklBxtPhy phy(m.r, m.time, gemini_lake());
  CHECK(phy.power_well(2, true) == BxtPhyStatus::Ok);   // port C = PHY2, RCOMP from PHY1 (off)
  CHECK(phy.is_enabled(2) && !phy.is_enabled(1) && !phy.is_enabled(0));
  CHECK((m.r.peek(kPwron) & 0xBu) == 2u);
  CHECK((m.r.peek(kPhyBase[2] + 0x198) & 0xFFFFFFu) == 0x777777u);
  CHECK(m.r.peek(kPhyBase[2] + 0x358) == 0);            // single channel
  CHECK(m.time.total_delay_us() >= 2 * IntelDisplaySklBxtPhy::kGlkResetDelayUs);   // PHY1 and PHY2 each waited 20 us
  CHECK(phy.power_well(0, true) == BxtPhyStatus::Ok);   // port A = PHY1
  CHECK(phy.power_well(1, true) == BxtPhyStatus::Ok);   // port B = PHY0
  CHECK((m.r.peek(kPwron) & 0xBu) == 0xBu);
  CHECK(phy.verify(0) && phy.verify(1) && phy.verify(2));
}

void test_failures() {
  {  // PHY0 never reports power good: timeout, and it is not left powered.
    Model m(false, 1);
    m.dead_phy = 0;
    IntelDisplaySklBxtPhy phy(m.r, m.time, broxton());
    CHECK(phy.init(0) == BxtPhyStatus::PowerGoodTimeout);
    CHECK((m.r.peek(kPwron) & 3u) == 0);
    CHECK((m.r.peek(kFamily[0]) & kResetDis) == 0);
  }
  {  // The source never powers up.
    Model m(false, 1);
    m.dead_phy = 1;
    IntelDisplaySklBxtPhy phy(m.r, m.time, broxton());
    CHECK(phy.init(0) == BxtPhyStatus::SourceFailed);
    CHECK((m.r.peek(kPwron) & 3u) == 0);
    CHECK(m.r.writes_to(kPhyBase[0] + 0x24).empty());   // PHY0 untouched
  }
  {  // GRC never completes on the source.
    Model m(false, 1, true);
    IntelDisplaySklBxtPhy phy(m.r, m.time, broxton());
    CHECK(phy.init(0) == BxtPhyStatus::GrcTimeout);
    CHECK((m.r.peek(kPwron) & 3u) == 0);
    CHECK(m.time.now_us() >= IntelDisplaySklBxtPhy::kGrcTimeoutUs);
    CHECK(phy.grc_code() == 0);
    // The source alone needs no GRC.
    CHECK(phy.init(1) == BxtPhyStatus::Ok);
  }
  {
    Model m(false, 1);
    IntelDisplaySklBxtPhy phy(m.r, m.time, broxton());
    CHECK(phy.init(2) == BxtPhyStatus::NoSuchPhy);
    CHECK(phy.uninit(5) == BxtPhyStatus::NoSuchPhy);
    CHECK(phy.power_well(2, true) == BxtPhyStatus::NoSuchPhy);
    CHECK(m.r.write_count() == 0);
  }
}

void test_lanes() {
  Model m(false, 1);
  IntelDisplaySklBxtPhy phy(m.r, m.time, broxton());
  // Port B = PHY0 channel 0: the companion's TX_DW14_LN lane list for PHY0.
  constexpr uint32_t kLanesB[4] = {0x6C538, 0x6C5B8, 0x6C738, 0x6C7B8};
  for (uint32_t lane = 0; lane < 4; ++lane) m.r.poke(kLanesB[lane], 0x5u | (lane == 1 ? 1u << 30 : 0u));
  CHECK(phy.set_lane_optim(kPortB, IntelDisplaySklBxtPhy::lane_optim_mask(4)) == BxtPhyStatus::Ok);
  CHECK(m.r.peek(kLanesB[0]) == (0x5u | 1u << 30));
  CHECK(m.r.peek(kLanesB[1]) == 0x5u);                  // cleared, other bits kept
  CHECK(m.r.peek(kLanesB[2]) == (0x5u | 1u << 30));
  CHECK(m.r.peek(kLanesB[3]) == (0x5u | 1u << 30));
  uint8_t mask = 0;
  CHECK(phy.lane_optim(kPortB, &mask) == BxtPhyStatus::Ok && mask == 0xD);
  // Port C = PHY0 channel 1 (+0x400); port A = PHY1 channel 0.
  CHECK(phy.set_lane_optim(kPortC, 0x5) == BxtPhyStatus::Ok);
  CHECK(m.r.peek(0x6C938) == 1u << 30 && m.r.peek(0x6CB38) == 1u << 30 && m.r.peek(0x6C9B8) == 0);
  CHECK(phy.set_lane_optim(kPortA, 0x1) == BxtPhyStatus::Ok);
  CHECK(m.r.peek(0x162538) == 1u << 30);
  CHECK(phy.lane_optim(kPortA, &mask) == BxtPhyStatus::Ok && mask == 0x1);
  // Gemini Lake port C is PHY2 channel 0.
  Model g(true, 1);
  IntelDisplaySklBxtPhy gp(g.r, g.time, gemini_lake());
  CHECK(gp.set_lane_optim(kPortC, 0x1) == BxtPhyStatus::Ok);
  CHECK(g.r.peek(0x163538) == 1u << 30);
  // Lane status of BXT_PHY_CTL(port).
  m.r.poke(0x64C10, 1u << 8 | 1u << 10);
  BxtLaneStatus st;
  CHECK(phy.lane_status(kPortB, &st) == BxtPhyStatus::Ok);
  CHECK(st.lane_enabled && !st.lane_powerdown_ack && st.common_lane_powerdown_ack);
  CHECK(phy.lane_status(kPortD, &st) == BxtPhyStatus::NoSuchPhy);
  CHECK(phy.set_lane_optim(kPortD, 1) == BxtPhyStatus::NoSuchPhy);
}

}  // namespace

int main() {
  test_tables();
  test_broxton_init_with_source_off();
  test_broxton_source_on_and_skip();
  test_enabled_states();
  test_gemini_lake();
  test_failures();
  test_lanes();
  if (g_failed) {
    printf("IntelDisplaySklBxtPhyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklBxtPhyTest: all passed\n");
  return 0;
}
