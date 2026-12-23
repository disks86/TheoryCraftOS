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

// Power management of R300-R500 chips (AMD/R300/AmdR300Power) against register models: docs/Hardware/AMD/R300.PowerAgp.md sections 1
// to 6 (callbacks per chip, the dynamic-mode state choice, display request gating, both misc steps, PCIE lanes, dynamic clock gating of
// every legacy family, the AtomBIOS commands) with the expected values worked out by hand from the companion.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdR300Atom.hpp"
#include "FakeAmdR300Chip.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Power.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
using amd_radeon::AtomCall;
using amd_radeon::DynpmAction;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdR300Chip make(uint16_t id, bool pcie) {
  BusFacts bus;
  bus.pcie_capability = pcie;
  bus.agp_capability = !pcie;
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, bus, &chip)) CHECK(false);
  return chip;
}

FakeMc fake_mc(const AmdR300Chip& chip) {
  switch (chip.mc_space()) {
    case McSpace::R420: return FakeMc::R420;
    case McSpace::Rv515: return FakeMc::Rv515;
    case McSpace::Rs600: return FakeMc::Rs600;
    case McSpace::Rs400: return FakeMc::Rs400;
    case McSpace::Rs690: return FakeMc::Rs690;
    case McSpace::Mmio: return FakeMc::None;
  }
  return FakeMc::None;
}

struct Rig {
  Rig(uint16_t id, bool pcie = true)
      : chip(make(id, pcie)), model("mmio", 0x10000), spaces(model, fake_mc(chip), chip.pcie_index_mask()), access(model, chip, time) {
    model.poke(0x00E0, 1u << 16);
    model.poke(0x0E40, 64);
  }
  std::vector<FakeAmdR300Spaces::Write> pll_writes_to(uint32_t reg) const {
    std::vector<FakeAmdR300Spaces::Write> out;
    for (const auto& w : spaces.pll_writes()) if (w.reg == reg) out.push_back(w);
    return out;
  }
  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
};

void test_callbacks() {
  {
    PmCallbacks c = pm_callbacks(make(0x4E44, false), false);   // R300 AGP
    CHECK(c.misc == PmMiscForm::Legacy && c.clocks == PmClockPath::Legacy && !c.memory_clock_settable && !c.pcie_lanes);
    CHECK(c.clock_gating == ClockGatingPath::Legacy);
  }
  {
    PmCallbacks c = pm_callbacks(make(0x3E50, true), false);    // RV380 PCIE: lane callback
    CHECK(c.pcie_lanes && c.clock_gating == ClockGatingPath::Legacy);
  }
  {
    PmCallbacks with = pm_callbacks(make(0x5548, true), true);  // R423
    PmCallbacks without = pm_callbacks(make(0x5548, true), false);
    CHECK(with.clocks == PmClockPath::Atom && with.memory_clock_settable && with.pcie_lanes);
    CHECK(without.clocks == PmClockPath::Legacy && !without.memory_clock_settable);
    CHECK(with.clock_gating == ClockGatingPath::Atom && without.clock_gating == ClockGatingPath::Atom);   // even without a BIOS image
  }
  {
    PmCallbacks c = pm_callbacks(make(0x5954, true), false);    // RS480: IGP, no lanes
    CHECK(c.misc == PmMiscForm::Legacy && !c.pcie_lanes && c.clock_gating == ClockGatingPath::Legacy);
  }
  {
    PmCallbacks c = pm_callbacks(make(0x793F, true), true);     // RS600: no clock gating at all
    CHECK(c.misc == PmMiscForm::Avivo && c.clocks == PmClockPath::Atom && c.clock_gating == ClockGatingPath::None && !c.pcie_lanes);
    CHECK(pm_callbacks(make(0x791E, true), true).clock_gating == ClockGatingPath::Atom);   // RS690
  }
  {
    PmCallbacks c = pm_callbacks(make(0x7140, true), true);     // RV515
    CHECK(c.misc == PmMiscForm::Avivo && c.pcie_lanes && c.clock_gating == ClockGatingPath::Atom);
  }
  CHECK(!pm_dynclks_requested(-1) && !pm_dynclks_requested(0) && pm_dynclks_requested(1) && pm_dynclks_requested(2));
}

void test_dynpm() {
  PmState s[4];
  s[0].single_display_only = true;
  s[1].no_display = true;
  s[2].single_display_only = true;
  // Minimum, default, none.
  CHECK(pm_dynpm_state(ArrayView<const PmState>(s, 4), 2, 3, DynpmAction::Minimum, 1) == 0);
  CHECK(pm_dynpm_state(ArrayView<const PmState>(s, 4), 2, 3, DynpmAction::Default, 1) == 3);
  CHECK(pm_dynpm_state(ArrayView<const PmState>(s, 4), 2, 3, DynpmAction::None, 1) == 2);
  // Downclock with one CRTC: current - 1, then the NO_DISPLAY state is skipped upward.
  CHECK(pm_dynpm_state(ArrayView<const PmState>(s, 4), 3, 3, DynpmAction::Downclock, 1) == 2);
  CHECK(pm_dynpm_state(ArrayView<const PmState>(s, 4), 2, 3, DynpmAction::Downclock, 1) == 2);   // 1 is NO_DISPLAY: back to 2
  CHECK(pm_dynpm_state(ArrayView<const PmState>(s, 4), 2, 3, DynpmAction::Downclock, 0) == 1);   // no CRTC: NO_DISPLAY is fine
  CHECK(pm_dynpm_state(ArrayView<const PmState>(s, 4), 0, 3, DynpmAction::Downclock, 0) == 0);
  // Downclock with two CRTCs: the lowest state that is not single-display-only (1), then NO_DISPLAY moves it to 2.
  CHECK(pm_dynpm_state(ArrayView<const PmState>(s, 4), 3, 3, DynpmAction::Downclock, 2) == 2);
  CHECK(pm_dynpm_state(ArrayView<const PmState>(s, 4), 1, 3, DynpmAction::Downclock, 2) == 1);   // first such state not below: stay
  // Upclock.
  CHECK(pm_dynpm_state(ArrayView<const PmState>(s, 4), 3, 3, DynpmAction::Upclock, 1) == 3);
  CHECK(pm_dynpm_state(ArrayView<const PmState>(s, 4), 1, 3, DynpmAction::Upclock, 1) == 2);
  CHECK(pm_dynpm_state(ArrayView<const PmState>(s, 4), 0, 3, DynpmAction::Upclock, 2) == 3);     // highest multi-display state
  s[3].single_display_only = true;
  CHECK(pm_dynpm_state(ArrayView<const PmState>(s, 4), 1, 3, DynpmAction::Upclock, 2) == 1);     // the top one is at the current
  CHECK(pm_dynpm_state(ArrayView<const PmState>(s, 4), 0, 3, DynpmAction::Upclock, 2) == 1);
  CHECK(pm_dynpm_state(ArrayView<const PmState>(), 0, 0, DynpmAction::Upclock, 2) == 0);
}

void test_gating() {
  {
    Rig rig(0x4E44, false);
    rig.model.poke(0x0050, 0x02000000);
    rig.model.poke(0x03F8, 0x02000000);
    pm_prepare(rig.access, 0x2);
    CHECK(rig.model.peek(0x0050) == 0x02000000 && rig.model.peek(0x03F8) == 0x06000000);
    pm_prepare(rig.access, 0x3);
    CHECK(rig.model.peek(0x0050) == 0x06000000);
    pm_finish(rig.access, 0x3);
    CHECK(rig.model.peek(0x0050) == 0x02000000 && rig.model.peek(0x03F8) == 0x02000000);
    CHECK(rig.model.writes_to(0x6080).empty());
  }
  {
    Rig rig(0x7140);
    rig.model.poke(0x6080, 1);
    rig.model.poke(0x6880, 1);
    pm_prepare(rig.access, 0x1);
    CHECK(rig.model.peek(0x6080) == 0x01000001 && rig.model.peek(0x6880) == 1);
    pm_prepare(rig.access, 0x2);
    CHECK(rig.model.peek(0x6880) == 0x01000001);
    pm_finish(rig.access, 0x3);
    CHECK(rig.model.peek(0x6080) == 1 && rig.model.peek(0x6880) == 1);
    CHECK(rig.model.writes_to(0x0050).empty());
  }
}

void test_lanes() {
  {
    Rig rig(0x3E50);
    rig.spaces.set_pcie(0xA2, 0x0000060u);   // x16 now (code 6 in bits 6:4)
    Wait wait = Wait::Timeout;
    CHECK(pm_set_pcie_lanes(rig.access, 16, &wait) && wait == Wait::Ok);
    CHECK(rig.spaces.pcie_writes_to(0xA2).empty());                 // already that width: nothing written
    CHECK(pm_set_pcie_lanes(rig.access, 4, &wait) && wait == Wait::Ok);
    std::vector<uint32_t> w = rig.spaces.pcie_writes_to(0xA2);
    CHECK(w.size() == 2 && w[0] == 0x63 && w[1] == 0x163);
    rig.spaces.clear_logs();
    rig.spaces.set_pcie(0xA2, 0x0000737u | (7u << 8));
    CHECK(pm_set_pcie_lanes(rig.access, 5, &wait));                  // not a width: x16
    w = rig.spaces.pcie_writes_to(0xA2);
    CHECK(w.size() == 2 && w[0] == 0x0036 && w[1] == 0x0136);       // bits 2:0 and 8-10 cleared, code 6
    // Widths read back.
    for (uint32_t code = 0; code < 8; ++code) {
      static constexpr uint32_t kExpect[8] = {0, 1, 2, 4, 8, 16, 16, 16};
      rig.spaces.set_pcie(0xA2, code << 4);
      CHECK(pm_get_pcie_lanes(rig.access) == kExpect[code]);
    }
    // A link that never comes back.
    rig.spaces.set_pcie(0xA2, 0);
    rig.spaces.on_pcie_read([](uint32_t reg, uint32_t value) { return reg == 0xA2 && (value & 0x100) ? 0xFFFFFFFFu : value; });
    CHECK(!pm_set_pcie_lanes(rig.access, 8, &wait) && wait == Wait::Timeout);
    CHECK(rig.time.total_delay_us() >= AmdR300Access::kStandardPolls);
  }
  {
    Rig rig(0x5954);   // RS480: IGP
    Wait wait = Wait::Ok;
    CHECK(!pm_set_pcie_lanes(rig.access, 4, &wait) && rig.spaces.pcie_writes().empty());
    CHECK(pm_get_pcie_lanes(rig.access) == 0);
  }
  {
    Rig rig(0x4E44, false);   // AGP
    Wait wait = Wait::Ok;
    CHECK(!pm_set_pcie_lanes(rig.access, 4, &wait) && pm_get_pcie_lanes(rig.access) == 0);
  }
}

void test_misc_legacy() {
  Rig rig(0x3E50);
  rig.spaces.set_pll(0x0D, 0x00020000);    // FORCE_HDP set
  rig.spaces.set_pll(0x1E, 0x00060000);    // REDUCED_SPEED_SCLK_SEL = 3
  rig.spaces.set_pll(0x35, 0x00300000);    // VOLTAGE_DELAY_SEL = 3
  rig.model.poke(0x0060, 0x0000000F);
  rig.spaces.set_pcie(0xA2, 0x60);
  PmState current;
  PmState next;
  next.misc = pm_misc_bits::kVoltageDropSupport | pm_misc_bits::kReducedSpeedSclkEn | pm_misc_bits::kDynClk3dIdle | pm_misc_bits::kDividerBy4 |
              pm_misc_bits::kDynamicVoltageEn | pm_misc_bits::kDynamicHdpBlockEn;
  next.voltage.kind = PmVoltageKind::Gpio;
  next.voltage.gpio_valid = true;
  next.voltage.gpio_reg = 0x0060;
  next.voltage.gpio_mask = 0x100;
  next.voltage.active_high = true;
  next.voltage.delay_us = 66;
  next.pcie_lanes = 8;
  PmMiscResult result;
  CHECK(pm_misc(rig.access, next, current, nullptr, &result));
  CHECK(result.voltage_written && result.lanes_changed && result.lanes_wait == Wait::Ok);
  CHECK(rig.model.peek(0x0060) == 0x10F);                            // drop + active high: bit set
  CHECK(rig.time.total_delay_us() >= 66);
  CHECK(rig.spaces.pll(0x0D) == 0);                                   // FORCE_HDP cleared: HDP may gate
  CHECK(rig.spaces.pll(0x1E) == (0x10000u | (2u << 17)));             // mode for 3D idle, divide by 4
  CHECK(rig.spaces.pll(0x35) == (0x10000u | 0x20000u | 0x80000u | (1u << 20)));   // 66 us is select 1
  std::vector<FakeAmdR300Spaces::Write> w = rig.spaces.pll_writes();
  CHECK(w.size() == 3 && w[0].reg == 0x0D && w[1].reg == 0x1E && w[2].reg == 0x35);   // the order of step 6
  CHECK(rig.spaces.pcie_writes_to(0xA2).size() == 2);

  // The opposite: no flags, active-low GPIO with drop not supported (set), no lane change.
  rig.spaces.clear_logs();
  PmState plain;
  plain.voltage = next.voltage;
  plain.voltage.active_high = false;
  plain.voltage.delay_us = 0;
  plain.pcie_lanes = 8;
  rig.model.poke(0x0060, 0);
  CHECK(pm_misc(rig.access, plain, next, nullptr, &result));
  CHECK(!result.lanes_changed && rig.spaces.pcie_writes().empty());
  CHECK(rig.model.peek(0x0060) == 0x100);                            // no drop + active low: set
  CHECK(rig.spaces.pll(0x0D) == 0x00020000);
  CHECK(rig.spaces.pll(0x1E) == 0x10000u);                            // select cleared, mode left
  CHECK(rig.spaces.pll(0x35) == 0x80000u);                            // EN and IO_CG cleared, SYNC left as it was
  // Delays other than 33/66/99/132 us leave the select 0; drop with active-low clears the bit.
  for (uint32_t delay : {33u, 99u, 132u, 50u, 165u}) {
    PmState d = next;
    d.voltage.active_high = false;
    d.voltage.delay_us = delay;
    d.pcie_lanes = 8;
    rig.model.poke(0x0060, 0x1FF);
    CHECK(pm_misc(rig.access, d, plain, nullptr, &result));
    const uint32_t sel = (rig.spaces.pll(0x35) >> 20) & 3u;
    CHECK(sel == (delay == 33 ? 0u : delay == 99 ? 2u : delay == 132 ? 3u : 0u));
    CHECK(rig.model.peek(0x0060) == 0xFF);
  }
  // Divide by 2 selects 0.
  PmState half = next;
  half.misc = pm_misc_bits::kReducedSpeedSclkEn | pm_misc_bits::kDividerBy2;
  half.pcie_lanes = 8;
  CHECK(pm_misc(rig.access, half, plain, nullptr, &result));
  CHECK(((rig.spaces.pll(0x1E) >> 17) & 3u) == 0 && (rig.spaces.pll(0x1E) & 0x10000u) == 0);
  // A GPIO that is not valid is not touched.
  PmState invalid = plain;
  invalid.voltage.gpio_valid = false;
  rig.model.poke(0x0060, 0x5);
  CHECK(pm_misc(rig.access, invalid, plain, nullptr, &result) && !result.voltage_written && rig.model.peek(0x0060) == 0x5);
}

void test_misc_avivo() {
  Rig rig(0x7140);
  FakeAmdR300Atom atom;
  atom.add_table(amd_radeon::atom::cmd::kSetVoltage, 1, 1);
  rig.spaces.set_pll(0x0C, 0xFFFFFFFF);
  rig.spaces.set_pll(0x0E, 0x00000004);
  rig.spaces.set_pll(0x10, 0x00000000);
  rig.spaces.set_pll(0x29, 0x00000001);
  rig.spaces.set_pll(0x1E, 0x12345678);
  rig.spaces.set_pcie(0xA2, 0x60);
  PmState current;
  PmState next;
  next.voltage.kind = PmVoltageKind::Vddc;
  next.voltage.vddc_id = 3;
  next.voltage.delay_us = 20;
  next.misc = pm_misc_bits::kReducedSpeedSclkEn | pm_misc_bits::kDividerBy2 | pm_misc_bits::kDynamicVoltageEn;
  PmMiscResult result;
  CHECK(pm_misc(rig.access, next, current, &atom, &result));
  CHECK(result.voltage_call == AtomCall::Ok && result.voltage_written);
  std::vector<FakeAmdR300Atom::Call> calls = atom.calls();
  CHECK(calls.size() == 1 && calls[0].index == 67 && calls[0].args.size() == 12);
  CHECK(calls[0].args[0] == 1 && calls[0].args[1] == 1 && calls[0].args[2] == 3);   // VDDC, all sources, index 3
  CHECK(rig.spaces.pll(0x0C) == 0xFFFF22FFu);                          // reduced-power high/low = 2
  CHECK(rig.spaces.pll(0x0E) == (0x4u | 0x1u | (20u << 3)));           // drop, sync, raw delay
  CHECK(rig.spaces.pll(0x10) == 1);                                     // HDP forced on
  CHECK(rig.spaces.pll(0x29) == 0);                                     // back bias follows misc bit 0x4: off
  CHECK(rig.pll_writes_to(0x1E).empty());                               // MC_HOST_DYN_CNTL left alone
  CHECK(!result.lanes_changed);                                         // 16 to 16

  // crev 2: a 16-bit level; divide by 4; no delay; HDP block; back bias; lane change to x1.
  atom.add_table(amd_radeon::atom::cmd::kSetVoltage, 1, 2);
  atom.clear();
  rig.spaces.clear_logs();
  PmState other;
  other.voltage.kind = PmVoltageKind::Vddc;
  other.voltage.vddc_id = 0x1234;
  other.misc = pm_misc_bits::kReducedSpeedSclkEn | pm_misc_bits::kDividerBy4 | pm_misc_bits::kDynamicVoltageEn | pm_misc_bits::kDynamicHdpBlockEn |
               pm_misc_bits::kVoltageDropSupport;
  other.pcie_lanes = 1;
  CHECK(pm_misc(rig.access, other, next, &atom, &result));
  calls = atom.calls();
  CHECK(calls.size() == 1 && calls[0].args[1] == 0 && calls[0].args[2] == 0x34 && calls[0].args[3] == 0x12);
  CHECK(rig.spaces.pll(0x0C) == 0xFFFF44FFu);
  CHECK((rig.spaces.pll(0x0E) & 0x5u) == 0x1u);                        // drop on, sync cleared
  CHECK(rig.spaces.pll(0x10) == 0 && rig.spaces.pll(0x29) == 1);
  CHECK(result.lanes_changed && rig.spaces.pcie_writes_to(0xA2).size() == 2);
  // No reduced speed: both lengths 1. No dynamic voltage: bit 0 cleared.
  PmState slow;
  slow.pcie_lanes = 1;
  CHECK(pm_misc(rig.access, slow, other, &atom, &result));
  CHECK(rig.spaces.pll(0x0C) == 0xFFFF11FFu && (rig.spaces.pll(0x0E) & 1u) == 0);
  // VDDC without a runner, with an unknown revision, and with a failing table: the rest is still done, the call reports false.
  CHECK(!pm_misc(rig.access, other, slow, nullptr, &result) && result.voltage_call == AtomCall::NoTable && !result.voltage_written);
  atom.add_table(amd_radeon::atom::cmd::kSetVoltage, 2, 1);
  CHECK(!pm_misc(rig.access, other, slow, &atom, &result) && result.voltage_call == AtomCall::UnknownRevision);
  atom.add_table(amd_radeon::atom::cmd::kSetVoltage, 1, 1);
  atom.clear();
  CHECK(!pm_misc(rig.access, other, slow, &atom, &result) && result.voltage_call == AtomCall::BadArgument);   // id above a byte
  CHECK(atom.calls().empty());
  atom.add_table(amd_radeon::atom::cmd::kSetVoltage, 1, 1, AtomCall::Failed);
  rig.spaces.set_pll(0x0C, 0);
  PmState small = other;
  small.voltage.vddc_id = 3;
  CHECK(!pm_misc(rig.access, small, slow, &atom, &result) && result.voltage_call == AtomCall::Failed);
  CHECK(rig.spaces.pll(0x0C) == 0x4400u);
}

void test_clock_gating_rs480() {
  Rig rig(0x5954);
  rig.spaces.set_pll(0x0D, 0xFFFFFFFF);
  rig.spaces.set_pll(0x35, 0x00000700);
  rig.spaces.set_pll(0x08, 0x00800000);
  rig.spaces.set_pll(0x2D, 0x00800000);
  CHECK(pm_legacy_clock_gating(rig.access, true, 128));
  CHECK(rig.spaces.pll(0x0D) == ((0xFFFFFFFFu & ~0xFEFF8000u) | 0x7FF8u | (1u << 19) | (1u << 23)));
  CHECK(rig.spaces.pll(0x35) == 0x7);
  CHECK(rig.spaces.pll(0x08) == 0x008000C0u);
  CHECK(rig.spaces.pll(0x2D) == (0x00800000u | 0xC0u | 0xFFE00u));
  std::vector<FakeAmdR300Spaces::Write> w = rig.spaces.pll_writes();
  CHECK(w.size() == 4 && w[0].reg == 0x0D && w[1].reg == 0x35 && w[2].reg == 0x08 && w[3].reg == 0x2D);
  rig.spaces.clear_logs();
  CHECK(pm_legacy_clock_gating(rig.access, false, 128));
  CHECK((rig.spaces.pll(0x0D) & 0xFEFF8000u) == 0xFEFF8000u && (rig.spaces.pll(0x35) & 0x700u) == 0x700u);
  CHECK(rig.spaces.pll(0x08) == 0 && rig.spaces.pll(0x2D) == 0);       // gate bits and DAC blank-off bits cleared
  CHECK(rig.spaces.pll_writes().size() == 4);
}

void test_clock_gating_rv350() {
  Rig rig(0x3E50);   // RV380
  rig.spaces.set_pll(0x1E, 0x0000E000);
  rig.spaces.set_pll(0x0D, 0x00010000);
  rig.spaces.set_pll(0x12, 0x001C0000);
  rig.spaces.set_pll(0x1F, 0);
  CHECK(pm_legacy_clock_gating(rig.access, true, 128));
  CHECK(rig.spaces.pll(0x1E) == 0x1C00u);
  CHECK(rig.spaces.pll(0x0D) == 0x7FF8u);                               // no TOP/VIP re-set on these chips
  CHECK(rig.spaces.pll(0x1F) == 0xC000u);
  CHECK(rig.spaces.pll(0x12) == 0x00030000u);
  std::vector<FakeAmdR300Spaces::Write> w = rig.spaces.pll_writes();
  CHECK(w.size() == 7 && w[0].reg == 0x1E && w[1].reg == 0x0D && w[2].reg == 0x35 && w[3].reg == 0x08 && w[4].reg == 0x2D &&
        w[5].reg == 0x1F && w[6].reg == 0x12);
  // Both "disable MC MCLK" bits (bit 21) set: the step's changes are dropped, only bit 21 is cleared.
  for (uint32_t width : {64u, 128u}) {
    rig.spaces.set_pll(0x12, 0x002C0000);
    rig.model.poke(0x0140, 0x4);
    const size_t reads_before = rig.model.read_count(0x0140);
    CHECK(pm_legacy_clock_gating(rig.access, true, width));
    CHECK(rig.spaces.pll(0x12) == 0x000C0000u);
    CHECK((rig.model.read_count(0x0140) > reads_before) == (width == 64));
  }
  rig.spaces.clear_logs();
  rig.spaces.set_pll(0x12, 0);
  CHECK(pm_legacy_clock_gating(rig.access, false, 128));
  CHECK((rig.spaces.pll(0x1E) & 0xE000u) == 0xE000u && rig.spaces.pll(0x12) == 0x001F0000u);
  w = rig.spaces.pll_writes();
  CHECK(w.size() == 6 && w[0].reg == 0x1E && w[1].reg == 0x0D && w[2].reg == 0x35 && w[3].reg == 0x12 && w[4].reg == 0x08 &&
        w[5].reg == 0x2D);
}

void test_clock_gating_r300() {
  Rig rig(0x4E44, false);
  rig.spaces.set_pll(0x0D, 0x00200000);
  rig.spaces.set_pll(0x1E, 0x0000E000);
  CHECK(pm_legacy_clock_gating(rig.access, true, 128));
  CHECK(rig.spaces.pll(0x0D) == 0x00010000u && rig.spaces.pll(0x1E) == 0);
  CHECK(rig.time.total_delay_us() == 15000);
  CHECK(rig.spaces.pll_writes().size() == 2);
  rig.spaces.clear_logs();
  rig.spaces.set_pll(0x2D, 0xFFFFFFFF);
  rig.spaces.set_pll(0x08, 0xFFFFFFFF);
  CHECK(pm_legacy_clock_gating(rig.access, false, 128));
  CHECK(rig.spaces.pll(0x0D) == 0x00FF8000u);   // CP, E2, VAP, HDP, DISP1, DISP2, TOP, IDCT, VIP: bits 15-23
  CHECK(rig.spaces.pll(0x1E) == 0xE000u);
  CHECK(rig.spaces.pll(0x2D) == ~0x0000F8C0u && rig.spaces.pll(0x08) == ~0xC0u);
  CHECK(rig.time.total_delay_us() == 15000 + 48000);
  // Families without the legacy routine.
  Rig r420(0x5548);
  CHECK(!pm_legacy_clock_gating(r420.access, true, 128) && r420.spaces.pll_writes().empty());
}

void test_atom_gating_and_clocks() {
  {
    Rig rig(0x7140);
    FakeAmdR300Atom atom;
    CHECK(pm_clock_gating_startup(rig.access, &atom, true, -1, 128) == AtomCall::Ok && atom.calls().empty());
    CHECK(pm_clock_gating_startup(rig.access, &atom, true, 1, 128) == AtomCall::NoTable);
    atom.add_table(13, 1, 1);
    CHECK(pm_clock_gating_startup(rig.access, &atom, true, 1, 128) == AtomCall::Ok);
    CHECK(pm_atom_clock_gating(atom, false) == AtomCall::Ok);
    std::vector<FakeAmdR300Atom::Call> calls = atom.calls();
    CHECK(calls.size() == 2 && calls[0].index == 13 && calls[0].args.size() == 4 && calls[0].args[0] == 1 && calls[1].args[0] == 0);
    CHECK(pm_clock_gating_startup(rig.access, nullptr, true, 1, 128) == AtomCall::NoTable);
    CHECK(rig.spaces.pll_writes().empty());
  }
  {
    Rig rig(0x793F);   // RS600: neither path
    FakeAmdR300Atom atom;
    atom.add_table(13, 1, 1);
    CHECK(pm_clock_gating_startup(rig.access, &atom, true, 1, 128) == AtomCall::NotApplicable && atom.calls().empty());
  }
  {
    Rig rig(0x5954);   // RS480: the legacy routine
    CHECK(pm_clock_gating_startup(rig.access, nullptr, false, 1, 128) == AtomCall::Ok && rig.spaces.pll_writes().size() == 4);
  }
  {
    Rig rig(0x7140);
    FakeAmdR300Atom atom;
    atom.add_table(10, 1, 1);
    atom.add_table(11, 1, 1);
    AmdR300PmClocks clocks(rig.access, &atom, true, 2700);
    CHECK(clocks.set_engine_clock(50000) && clocks.set_memory_clock(40000));
    std::vector<FakeAmdR300Atom::Call> calls = atom.calls();
    CHECK(calls.size() == 2 && calls[0].index == 10 && calls[1].index == 11 && calls[0].args.size() == 12);
    CHECK(calls[0].args[0] == 0x50 && calls[0].args[1] == 0xC3 && calls[0].args[2] == 0);   // 50000 = 0xC350
    CHECK(calls[1].args[0] == 0x40 && calls[1].args[1] == 0x9C);
    atom.add_table(10, 1, 1, AtomCall::Failed);
    CHECK(!clocks.set_engine_clock(50000));
    AmdR300PmClocks none(rig.access, nullptr, true, 2700);
    CHECK(!none.set_engine_clock(50000) && !none.set_memory_clock(40000));
  }
  {
    Rig rig(0x4E44, false);   // legacy: memory clock fixed; engine through the SPLL
    FakeAmdR300Atom atom;
    AmdR300PmClocks clocks(rig.access, &atom, false, 2700);
    CHECK(!clocks.set_memory_clock(30000) && atom.calls().empty());
    rig.spaces.set_pll(0x0A, 0x0000000C);   // reference divider 12
    CHECK(clocks.set_engine_clock(32500));
    CHECK(!rig.spaces.pll_writes().empty() && atom.calls().empty());
    AmdR300PmClocks no_ref(rig.access, &atom, false, 0);
    CHECK(!no_ref.set_engine_clock(32500));
  }
}

}  // namespace

int main() {
  test_callbacks();
  test_dynpm();
  test_gating();
  test_lanes();
  test_misc_legacy();
  test_misc_avivo();
  test_clock_gating_rs480();
  test_clock_gating_rv350();
  test_clock_gating_r300();
  test_atom_gating_and_clocks();
  if (g_failed != 0) {
    printf("AmdR300PowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300PowerTest: all passed\n");
  return 0;
}
