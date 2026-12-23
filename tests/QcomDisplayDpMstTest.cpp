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

// DisplayPort MST on the source side (DisplayMdpDpu.md 12.7.6 steps 1 to 4) against plain register models: the rate governor at values
// whose fixed-point arithmetic is exact (fraction, integer target and the document's 256 * lanes rule, the DSC and FEC factors), its
// rejected inputs, the slot words at the 32/33 split and both ends, the allocation of four streams (overlap, range, a missing stream
// region, nothing written on failure), MST enable/disable in MAINLINK_CTRL, the RG registers per stream, ACT with its frame wait and a
// sink that never answers, and stream removal.
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpMst.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace r = dp_reg::dp_controller;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static void test_rate_governor() {
  DpRateGovernorInput in;
  // min = 67500 * 24 * 64 / (270000 * 4 * 8) = 12, max = 250 * 54000 / (270000 * 4) = 12.5, target 12.25:
  // ts_frac = 0.25 * 1024 = 256, strm_sym = (12 + 256 / 1024) * 4 = 49.
  in.pixel_khz = 67'500, in.bpp = 24, in.link_rate_khz = 270'000, in.lanes = 4, in.pbn = 250;
  DpRateGovernor rg;
  CHECK(compute_dp_rate_governor(in, &rg) && rg.x_int == 49 && rg.y_frac_enum == 0 && rg.value() == 49u << 16);
  // An integer target (max = 12): ts_frac is 256 * lanes, so strm_sym = (12 + 1) * 4.
  in.pbn = 240;
  CHECK(compute_dp_rate_governor(in, &rg) && rg.x_int == 52 && rg.y_frac_enum == 0);
  // One lane: min = 18750 * 18 * 64 / (270000 * 8) = 10, max = 53 * 54000 / 270000 = 10.6, target 10.3: ts_frac = floor(0.3 * 256) =
  // 76, strm_sym = 10 + 76 / 256 = 10.296875, y = 0.296875 * 256 = 76.
  in = DpRateGovernorInput{};
  in.pixel_khz = 18'750, in.bpp = 18, in.link_rate_khz = 270'000, in.lanes = 1, in.pbn = 53;
  CHECK(compute_dp_rate_governor(in, &rg) && rg.x_int == 10 && rg.y_frac_enum == 76);
  // Factors: DSC 2.0 doubles the target (20.6: frac 0.6 * 256 = 153.6 -> 153, 153 / 256 = 0.59765625 -> y 153).
  in.dsc_overhead = fixed::fp(2);
  CHECK(compute_dp_rate_governor(in, &rg) && rg.x_int == 20 && rg.y_frac_enum == 153);
  in.dsc_overhead = 0, in.fec_overhead = fixed::fp(2);
  CHECK(compute_dp_rate_governor(in, &rg) && rg.x_int == 20 && rg.y_frac_enum == 153);
  DpRateGovernorInput bad = in;
  bad.lanes = 3; CHECK(!compute_dp_rate_governor(bad, &rg));
  bad = in; bad.pbn = 0; CHECK(!compute_dp_rate_governor(bad, &rg));
  bad = in; bad.pixel_khz = 0; CHECK(!compute_dp_rate_governor(bad, &rg));
  bad = in; bad.link_rate_khz = 0; CHECK(!compute_dp_rate_governor(bad, &rg));
  CHECK(!compute_dp_rate_governor(in, nullptr));
}

static void test_slot_words() {
  uint32_t lo = 0, hi = 0;
  CHECK(dp_mst_slot_words(DpMstSlots{1, 1}, &lo, &hi) && lo == 1 && hi == 0);
  CHECK(dp_mst_slot_words(DpMstSlots{31, 4}, &lo, &hi) && lo == 0xc0000000u && hi == 0x3);   // 31, 32 | 33, 34
  CHECK(dp_mst_slot_words(DpMstSlots{1, 63}, &lo, &hi) && lo == 0xffffffffu && hi == 0x7fffffffu);
  CHECK(dp_mst_slot_words(DpMstSlots{63, 1}, &lo, &hi) && lo == 0 && hi == 1u << 30);
  CHECK(dp_mst_slot_words(DpMstSlots{5, 0}, &lo, &hi) && lo == 0 && hi == 0);
  CHECK(!dp_mst_slot_words(DpMstSlots{0, 1}, &lo, &hi) && !dp_mst_slot_words(DpMstSlots{63, 2}, &lo, &hi) && !dp_mst_slot_words(DpMstSlots{1, 64}, &lo, &hi));
}

static void test_registers() {
  FakeDriverTime time;
  RegisterModel link("link", 0x1000), mst2("mst2", 0x200);
  link.poke(r::kRegDpMainlinkCtrl, 0x02000001);
  link.define(DpMst::kMstAct).on_read([](uint64_t) -> uint64_t { return 0; });
  DpMst mst(link, &mst2, nullptr, time);
  mst.enable();
  CHECK(link.peek(r::kRegDpMainlinkCtrl) == (0x02000001u | 0x04000100u) && mst.enabled());
  DpMstSlots a[4] = {{1, 10}, {11, 30}, {41, 5}, {}};
  CHECK(mst.set_allocation(a) == DpMstError::None);
  CHECK(link.peek(r::kRegDpDp0Timeslot132) == 0x3ff && link.peek(r::kRegDpDp0Timeslot3363) == 0);
  CHECK(link.peek(r::kRegDpDp1Timeslot132) == 0xfffffc00u && link.peek(r::kRegDpDp1Timeslot3363) == 0xff);
  CHECK(mst2.peek(r::kRegDpMstlinkTimeslot132) == 0 && mst2.peek(r::kRegDpMstlinkTimeslot3363) == (0x1fu << 8));
  // Overlap, range and a stream without its region: nothing written.
  link.clear_log();
  mst2.clear_log();
  DpMstSlots overlap[4] = {{1, 10}, {10, 2}, {}, {}};
  CHECK(mst.set_allocation(overlap) == DpMstError::BadArgument);
  DpMstSlots range[4] = {{60, 5}, {}, {}, {}};
  CHECK(mst.set_allocation(range) == DpMstError::BadArgument);
  DpMstSlots three[4] = {{1, 1}, {}, {}, {2, 2}};
  CHECK(mst.set_allocation(three) == DpMstError::NoStream);
  CHECK(link.writes().empty() && mst2.writes().empty());
  // Rate governor registers.
  CHECK(mst.set_rate_governor(0, DpRateGovernor{49, 3}) == DpMstError::None && link.peek(r::kRegDpDp0Rg) == (49u << 16 | 3));
  CHECK(mst.set_rate_governor(1, DpRateGovernor{52, 0}) == DpMstError::None && link.peek(r::kRegDpDp1Rg) == 52u << 16);
  CHECK(mst.set_rate_governor(2, DpRateGovernor{7, 1}) == DpMstError::None && mst2.peek(r::kRegDpMstlinkDpRg) == (7u << 16 | 1));
  CHECK(mst.set_rate_governor(3, DpRateGovernor{7, 1}) == DpMstError::NoStream && mst.set_rate_governor(4, DpRateGovernor{}) == DpMstError::NoStream);
  CHECK(mst.set_rate_governor(0, DpRateGovernor{0x10000, 0}) == DpMstError::BadArgument);
  // ACT and removal: the slots rewritten without the stream, then ACT.
  const uint64_t before = time.now_us();
  CHECK(mst.trigger_act() == DpMstError::None && time.now_us() - before == DpMst::kActWaitUs && link.writes_to(DpMst::kMstAct) == (std::vector<uint64_t>{1}));
  CHECK(mst.remove_stream(1) == DpMstError::None && link.peek(r::kRegDpDp1Timeslot132) == 0 && link.peek(r::kRegDpDp1Timeslot3363) == 0);
  CHECK(link.peek(r::kRegDpDp0Timeslot132) == 0x3ff && mst.slots(1).count == 0 && mst.slots(2).start == 41);
  CHECK(mst.remove_stream(4) == DpMstError::BadArgument);
  // A sink that never completes the ACT.
  RegisterModel stuck("stuck", 0x1000);
  stuck.define(DpMst::kMstAct).on_read([](uint64_t) -> uint64_t { return 1; });
  DpMst s(stuck, nullptr, nullptr, time);
  CHECK(s.trigger_act() == DpMstError::Timeout);
  mst.disable();
  CHECK(link.peek(r::kRegDpMainlinkCtrl) == 0x02000001u && !mst.enabled() && mst.slots(0).count == 0);
}

int main() {
  test_rate_governor();
  test_slot_words();
  test_registers();
  if (g_failed) { printf("QcomDisplayDpMstTest: %d failed\n", g_failed); return 1; }
  printf("QcomDisplayDpMstTest: all passed\n");
  return 0;
}
