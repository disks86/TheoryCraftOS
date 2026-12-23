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

// OPP (DPG patterns and blanking, FMT depth/encoding/clamp/expansion, DisplayCore.md 5.2, 11.5, 12.5) and MPC (blend tree insert and
// remove read back from the hardware, blend settings, background, idle wait, output depth, rate control: 7.3 step 7, 12.3, 16)
// against register models.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayMpc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOpp.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using Mode = AmdDisplayDpgMode;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }
AmdDisplayIdentity navi10() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Nv), 1, 0x731F); }

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  AmdDisplayRegisterMap map;
  AmdDisplayOpp opp;
  AmdDisplayMpc mpc;
  explicit Rig(AmdDisplayIdentity id)
      : map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), opp(map, time, id.version), mpc(map, time, id.version) {}
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint64_t at(Fd f, uint32_t instance = 0) const { return at(kAmdDisplayFieldRegister[uint32_t(f)], instance); }
  uint32_t mask(Fd f) const { return map.field(f).mask(); }
  uint32_t place(Fd f, uint32_t v) const { return map.field(f).place(v); }
  uint32_t get(Fd f, uint32_t instance = 0) const { return map.field(f).take(uint32_t(mmio.peek(at(f, instance)))); }
  void set(Fd f, uint32_t v, uint32_t instance = 0) { mmio.poke_bits(at(f, instance), place(f, v), mask(f)); }
};

void test_dpg_values() {
  AmdDisplayDpgValues v{};
  CHECK(amd_display_dpg_values(Mode::ColourSquaresRgb, 8, false, &v) == S::Ok && v.vres == 6 && v.hres == 6 && v.bit_depth == 1);
  CHECK(amd_display_dpg_values(Mode::VerticalBars, 10, true, &v) == S::Ok && v.dynamic_range == 1 && v.bit_depth == 2);
  CHECK(v.colour1[0] == 0xFFC0 && v.colour0[0] == 0 && v.vres == 0 && v.hres == 0);
  CHECK(amd_display_dpg_values(Mode::SingleRamp, 6, false, &v) == S::Ok && v.inc0 == 10 && v.vres == 6 && v.hres == 6 && v.ramp0_offset == 0);
  CHECK(amd_display_dpg_values(Mode::DualRamp, 8, false, &v) == S::Ok && v.inc0 == 8 && v.vres == 6 && v.hres == 8);
  CHECK(amd_display_dpg_values(Mode::SingleRamp, 10, false, &v) == S::Ok && v.inc0 == 6 && v.ramp0_offset == (384u << 6) && v.inc1 == 8);
  CHECK(v.vres == 5 && v.hres == 8);
  CHECK(amd_display_dpg_values(Mode::SingleRamp, 12, false, &v) == S::Ok && v.inc0 == 4 && v.ramp0_offset == (1920u << 4) && v.inc1 == 8);
  CHECK(amd_display_dpg_values(Mode::SingleRamp, 7, false, &v) == S::BadArgument);
  CHECK(amd_display_dpg_values(Mode(9), 8, false, &v) == S::BadArgument);
  const AmdDisplayDpgValues solid = amd_display_dpg_solid(0x1F4, 0x40, 0x1F4);
  CHECK(solid.mode == 4 && solid.colour0[0] == (0x1F4 << 6) && solid.colour1[1] == (0x40 << 6) && solid.colour0[2] == solid.colour1[2]);
  uint16_t r = 9, g = 9, b = 9;
  amd_display_black(AmdDisplayBlackSpace::RgbFull, &r, &g, &b);
  CHECK(r == 0 && g == 0 && b == 0);
  amd_display_black(AmdDisplayBlackSpace::RgbLimited, &r, &g, &b);
  CHECK(r == 0x40 && g == 0x40 && b == 0x40);
  amd_display_black(AmdDisplayBlackSpace::YCbCr, &r, &g, &b);
  CHECK(r == 0x1F4 && g == 0x40 && b == 0x1F4);
}

void test_dpg_registers() {
  Rig rig(navi10());
  const AmdDisplayDpgSlice slice{1920, 2160, 1920};
  CHECK(rig.opp.blank_with_black(1, slice, AmdDisplayBlackSpace::YCbCr) == S::Ok);
  CHECK(rig.get(Fd::DpgDimensions_DpgActiveWidth, 1) == 1920 && rig.get(Fd::DpgDimensions_DpgActiveHeight, 1) == 2160);
  CHECK(rig.get(Fd::DpgOffsetSegment_DpgXOffset, 1) == 1920);
  CHECK(rig.get(Fd::DpgColourRCr_DpgColour0RCr, 1) == (0x1F4 << 6) && rig.get(Fd::DpgColourGY_DpgColour1GY, 1) == (0x40 << 6));
  CHECK(rig.get(Fd::DpgControl_DpgEn, 1) == 1 && rig.get(Fd::DpgControl_DpgMode, 1) == 4);
  // The control register is written last.
  CHECK(rig.mmio.writes().back().offset == rig.at(R::DpgControl, 1));
  bool blanked = false;
  CHECK(rig.opp.blanked(1, &blanked) == S::Ok && blanked);
  rig.set(Fd::DpgStatus_DpgDoubleBufferPending, 1, 1);
  CHECK(rig.opp.blanked(1, &blanked) == S::Ok && !blanked);
  CHECK(rig.opp.wait_pattern_update(1) == S::Timeout);
  CHECK(rig.time.total_delay_us() >= 100'000 && rig.time.total_delay_us() <= 100'100);
  rig.time.at(250, [&] { rig.set(Fd::DpgStatus_DpgDoubleBufferPending, 0, 1); });
  CHECK(rig.opp.wait_pattern_update(1) == S::Ok);
  // Video: every DPG register 0, control first.
  rig.mmio.clear_log();
  CHECK(rig.opp.set_video(1) == S::Ok);
  CHECK(rig.mmio.writes().size() == 7 && rig.mmio.writes().front().offset == rig.at(R::DpgControl, 1));
  CHECK(rig.mmio.peek(rig.at(R::DpgColourRCr, 1)) == 0 && rig.get(Fd::DpgControl_DpgEn, 1) == 0);
  const uint64_t before = rig.time.total_delay_us();
  CHECK(rig.opp.wait_pattern_update(1) == S::Ok && rig.time.total_delay_us() == before);   // DPG off: no wait
  // Test pattern at 12 bpc with the dynamic expansion turned off.
  rig.set(Fd::FmtDynamicExpCntl_FmtDynamicExpEn, 1, 0);
  CHECK(rig.opp.set_pattern(0, {3840, 2160, 0}, Mode::DualRamp, 12, false, true) == S::Ok);
  CHECK(rig.get(Fd::FmtDynamicExpCntl_FmtDynamicExpEn) == 0 && rig.get(Fd::DpgControl_DpgMode) == 6 && rig.get(Fd::DpgRampControl_DpgInc1) == 8);
  // Bad input writes nothing.
  rig.mmio.clear_log();
  CHECK(rig.opp.set_solid(0, slice, 0x400, 0, 0) == S::BadArgument);
  CHECK(rig.opp.set_solid(0, {0, 2160, 0}, 0, 0, 0) == S::BadArgument);
  CHECK(rig.opp.set_solid(0, {0x10000, 2160, 0}, 0, 0, 0) == S::BadArgument);
  CHECK(rig.opp.set_solid(7, slice, 0, 0, 0) == S::MissingRegister);
  CHECK(rig.mmio.write_count() == 0);
  // DCN 1 has no DPG.
  Rig r1(ip(1, 0, 0));
  CHECK(r1.opp.set_solid(0, slice, 0, 0, 0) == S::NotSupported && r1.opp.set_video(0) == S::NotSupported);
}

void test_fmt() {
  Rig rig(navi10());
  AmdDisplayFmtFormat f;
  f.bpc = 6;
  CHECK(rig.opp.set_format(0, f) == S::Ok);
  CHECK(rig.get(Fd::FmtBitDepthControl_FmtTruncateEn) == 1 && rig.get(Fd::FmtBitDepthControl_FmtTruncateDepth) == 2);
  CHECK(rig.get(Fd::FmtBitDepthControl_FmtTruncateMode) == 1 && rig.get(Fd::FmtBitDepthControl_FmtSpatialDitherEn) == 1);
  CHECK(rig.get(Fd::FmtBitDepthControl_FmtSpatialDitherDepth) == 0 && rig.get(Fd::FmtBitDepthControl_FmtRgbRandomEnable) == 1);
  CHECK(rig.get(Fd::FmtBitDepthControl_FmtHighpassRandomEnable) == 1);
  CHECK(rig.get(Fd::FmtControl_FmtSpatialDitherFrameCounterMax) == 15 && rig.get(Fd::FmtControl_FmtSpatialDitherFrameCounterBitSwap) == 2);
  f.bpc = 10;
  CHECK(rig.opp.set_format(0, f) == S::Ok);
  CHECK(rig.get(Fd::FmtBitDepthControl_FmtTruncateEn) == 0 && rig.get(Fd::FmtBitDepthControl_FmtSpatialDitherDepth) == 2);
  CHECK(rig.get(Fd::FmtControl_FmtSpatialDitherFrameCounterMax) == 3 && rig.get(Fd::FmtControl_FmtSpatialDitherFrameCounterBitSwap) == 1);
  f.dce6 = true;   // DCE 6 does not dither at 10 bpc
  CHECK(rig.opp.set_format(0, f) == S::Ok && rig.get(Fd::FmtBitDepthControl_FmtSpatialDitherEn) == 0);
  f = AmdDisplayFmtFormat{};
  f.bpc = 8; f.dither = false; f.encoding = AmdDisplayPixelEncoding::YCbCr420; f.clamp = 1; f.dynamic_expansion = 2;
  CHECK(rig.opp.set_format(0, f) == S::Ok);
  CHECK(rig.get(Fd::FmtBitDepthControl_FmtTruncateEn) == 1 && rig.get(Fd::FmtBitDepthControl_FmtTruncateDepth) == 1);
  CHECK(rig.get(Fd::FmtBitDepthControl_FmtSpatialDitherEn) == 0 && rig.get(Fd::FmtBitDepthControl_FmtRgbRandomEnable) == 0);
  CHECK(rig.get(Fd::FmtControl_FmtPixelEncoding) == 2 && rig.get(Fd::FmtControl_FmtSubsamplingMode) == 2);
  CHECK(rig.get(Fd::FmtControl_FmtCbcrBitReductionBypass) == 1);
  CHECK(rig.get(Fd::FmtClampCntl_FmtClampDataEn) == 1 && rig.get(Fd::FmtClampCntl_FmtClampColorFormat) == 1);
  CHECK(rig.get(Fd::FmtDynamicExpCntl_FmtDynamicExpEn) == 1 && rig.get(Fd::FmtDynamicExpCntl_FmtDynamicExpMode) == 1);
  f.clamp = 7;
  f.clamp_lower[0] = 64; f.clamp_upper[0] = 940; f.clamp_lower[1] = 64; f.clamp_upper[1] = 960; f.clamp_lower[2] = 64; f.clamp_upper[2] = 960;
  CHECK(rig.opp.set_format(0, f) == S::Ok);
  CHECK(rig.get(Fd::FmtClampComponentR_FmtClampLowerR) == 64 && rig.get(Fd::FmtClampComponentR_FmtClampUpperR) == 940);
  CHECK(rig.get(Fd::FmtClampCntl_FmtClampColorFormat) == 7);
  f.clamp_lower[2] = 1000;
  CHECK(rig.opp.set_format(0, f) == S::BadArgument);
  f = AmdDisplayFmtFormat{};
  f.bpc = 7;
  CHECK(rig.opp.set_format(0, f) == S::BadArgument);
  f.bpc = 8; f.clamp = 5;
  CHECK(rig.opp.set_format(0, f) == S::BadArgument);
  CHECK(rig.opp.set_pipe_clock(2, true) == S::Ok && rig.get(Fd::OppPipeControl_OppPipeClockEn, 2) == 1);
  CHECK(rig.opp.set_left_edge_extra_pixel(2, true) == S::Ok && rig.get(Fd::Fmt422Control_FmtLeftEdgeExtraPixelCount, 2) == 1);
}

std::vector<uint8_t> tree_of(Rig& rig, uint32_t opp) {
  uint8_t out[16] = {};
  uint32_t count = 0;
  if (rig.mpc.tree(opp, ArrayView<uint8_t>(out, 16), &count) != S::Ok) return {0xEE};
  return std::vector<uint8_t>(out, out + count);
}

void test_mpc_tree() {
  Rig rig(navi10());
  CHECK(rig.mpc.init() == S::Ok);
  CHECK(rig.get(Fd::MpccTopSel_MpccTopSel, 3) == 0xF && rig.get(Fd::MpcOutMux_MpcOutMux, 1) == 0xF);
  CHECK(tree_of(rig, 0).empty());
  // Bottom plane: MPCC 0 (DPP 0) into OPP 0, OTG 0.
  CHECK(rig.mpc.insert(0, 0, 0, 0, kAmdMpcNone) == S::Ok);
  CHECK(rig.get(Fd::MpcOutMux_MpcOutMux) == 0 && rig.get(Fd::MpccControl_MpccMode, 0) == 1 && rig.get(Fd::MpccOppId_MpccOppId, 0) == 0);
  // Overlay above it: MPCC 1 (DPP 1) above MPCC 0 becomes the new top.
  CHECK(rig.mpc.insert(1, 1, 0, 0, 0) == S::Ok);
  CHECK(rig.get(Fd::MpcOutMux_MpcOutMux) == 1 && rig.get(Fd::MpccBotSel_MpccBotSel, 1) == 0 && rig.get(Fd::MpccControl_MpccMode, 1) == 3);
  CHECK(tree_of(rig, 0) == std::vector<uint8_t>({1, 0}));
  // Another at the bottom: under MPCC 0, which becomes a blend.
  CHECK(rig.mpc.insert(2, 2, 0, 0, kAmdMpcNone) == S::Ok);
  CHECK(tree_of(rig, 0) == std::vector<uint8_t>({1, 0, 2}));
  CHECK(rig.get(Fd::MpccControl_MpccMode, 0) == 3 && rig.get(Fd::MpccControl_MpccMode, 2) == 1);
  // Between 1 and 0.
  CHECK(rig.mpc.insert(3, 3, 0, 0, 0) == S::Ok);
  CHECK(tree_of(rig, 0) == std::vector<uint8_t>({1, 3, 0, 2}));
  // Errors: MPCC already used, `below` in another tree, MPCC out of range.
  rig.mmio.clear_log();
  CHECK(rig.mpc.insert(3, 3, 0, 0, kAmdMpcNone) == S::BadArgument);
  CHECK(rig.mpc.insert(4, 4, 1, 1, 0) == S::BadArgument);
  CHECK(rig.mpc.insert(9, 4, 0, 0, kAmdMpcNone) == S::BadArgument);
  CHECK(rig.mmio.write_count() == 0);
  // Remove the bottom: the one above becomes the bottom (mode 1).
  CHECK(rig.mpc.remove(2, 0) == S::Ok);
  CHECK(tree_of(rig, 0) == std::vector<uint8_t>({1, 3, 0}));
  CHECK(rig.get(Fd::MpccControl_MpccMode, 0) == 1 && rig.get(Fd::MpccOppId_MpccOppId, 2) == 0xF && rig.get(Fd::MpccTopSel_MpccTopSel, 2) == 0xF);
  // Remove the top: the mux follows.
  CHECK(rig.mpc.remove(1, 0) == S::Ok);
  CHECK(tree_of(rig, 0) == std::vector<uint8_t>({3, 0}) && rig.get(Fd::MpcOutMux_MpcOutMux) == 3);
  CHECK(rig.mpc.remove(1, 0) == S::BadArgument);
  // A looped chain (foreign or corrupt state) is refused, not walked forever.
  rig.set(Fd::MpccBotSel_MpccBotSel, 3, 0);
  CHECK(tree_of(rig, 0) == std::vector<uint8_t>({0xEE}));
  CHECK(rig.mpc.remove(2, 0) == S::Failed);
}

void test_mpc_settings() {
  Rig rig(navi10());
  AmdDisplayBlend blend;
  blend.alpha_mode = 2; blend.premultiplied = true; blend.global_alpha = 0x80;
  CHECK(rig.mpc.set_blend(1, blend) == S::Ok);
  CHECK(rig.get(Fd::MpccControl_MpccAlphaBlndMode, 1) == 2 && rig.get(Fd::MpccControl_MpccAlphaMultipliedMode, 1) == 1);
  CHECK(rig.get(Fd::MpccControl_MpccGlobalAlpha, 1) == 0x80 && rig.get(Fd::MpccControl_MpccGlobalGain, 1) == 0xFF);
  CHECK(rig.mmio.writes_to(rig.at(R::MpccTopGain, 1)).empty());   // gains only on request
  blend.program_gains = true; blend.top_gain = 0x1000; blend.bottom_gain_inside = 0x800; blend.bottom_gain_outside = 0x800;
  CHECK(rig.mpc.set_blend(1, blend) == S::Ok && rig.get(Fd::MpccTopGain_MpccTopGain, 1) == 0x1000);
  blend.alpha_mode = 3;
  CHECK(rig.mpc.set_blend(1, blend) == S::BadArgument);
  CHECK(rig.mpc.set_background(0, 0x3FF, 0x40, 0) == S::Ok);
  CHECK(rig.get(Fd::MpccBgRCr_MpccBgRCr) == 0xFFC && rig.get(Fd::MpccBgGY_MpccBgGY) == 0x100);
  CHECK(rig.mpc.set_background(0, 0x400, 0, 0) == S::BadArgument);
  // Idle wait: MPCC_IDLE then MPCC_DISABLED where present.
  rig.set(Fd::MpccStatus_MpccIdle, 1, 2);
  const bool has_disabled = rig.map.has_field(Fd::MpccStatus_MpccDisabled);
  CHECK(rig.mpc.wait_idle(2) == (has_disabled ? S::Timeout : S::Ok));
  if (has_disabled) {
    rig.set(Fd::MpccStatus_MpccDisabled, 1, 2);
    CHECK(rig.mpc.wait_idle(2) == S::Ok);
  }
  CHECK(rig.mpc.wait_idle(3) == S::Timeout);
  // Output depth.
  CHECK(rig.mpc.set_output_depth(0, 10) == S::Ok && rig.get(Fd::MpcOutDenormControl_MpcOutDenormMode) == 4);
  CHECK(rig.mpc.set_output_depth(0, 12) == S::Ok && rig.get(Fd::MpcOutDenormControl_MpcOutDenormMode) == 6);
  CHECK(rig.mpc.set_output_depth(0, 7) == S::BadArgument);
  // Rate control: Navi 10 (DCN 2.0) writes nothing.
  rig.mmio.clear_log();
  CHECK(rig.mpc.set_output_rate(0, true, 280, 2) == S::Ok && rig.mmio.write_count() == 0);
  // DCN 3.0+: always off.
  Rig r3(ip(3, 0, 0));
  r3.set(Fd::MpcOutMux_MpcOutRateControl, 1);
  CHECK(r3.mpc.set_output_rate(0, true, 280, 1) == S::Ok);
  CHECK(r3.get(Fd::MpcOutMux_MpcOutRateControlDisable) == 1 && r3.get(Fd::MpcOutMux_MpcOutRateControl) == 0);
  // DCN 2.0.1: count0 0x80, count1 the blank halved for ODM and again for 4:1.
  Rig r201(ip(2, 0, 3));
  if (r201.map.has_field(Fd::MpcOutMux_MpcOutFlowControlCount1)) {
    CHECK(r201.mpc.set_output_rate(1, false, 280, 1) == S::Ok);
    CHECK(r201.get(Fd::MpcOutMux_MpcOutRateControl, 1) == 0 && r201.get(Fd::MpcOutMux_MpcOutFlowControlCount0, 1) == 0x80);
    CHECK(r201.get(Fd::MpcOutMux_MpcOutFlowControlCount1, 1) == 280);
    CHECK(r201.mpc.set_output_rate(1, false, 280, 4) == S::Ok);
    CHECK(r201.get(Fd::MpcOutMux_MpcOutRateControl, 1) == 1 && r201.get(Fd::MpcOutMux_MpcOutFlowControlCount1, 1) == 70);
  } else {
    CHECK(r201.mpc.set_output_rate(1, false, 280, 1) == S::MissingRegister);
  }
  CHECK(r201.mpc.set_output_rate(1, false, 280, 0) == S::BadArgument);
  // DCE: no MPC.
  Rig dce(amd_display_identify_by_family(uint16_t(AmdGpuFamily::Vi), 0x50, 0x67DF));
  CHECK(dce.mpc.init() == S::NotSupported);
}

}  // namespace

int main() {
  test_dpg_values();
  test_dpg_registers();
  test_fmt();
  test_mpc_tree();
  test_mpc_settings();
  if (g_failed != 0) {
    printf("AmdDisplayOppMpcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayOppMpcTest: all passed\n");
  return 0;
}
