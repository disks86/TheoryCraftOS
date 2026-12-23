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

// DPP (clock, CNVC format, scaler ratios, initial phases, taps, coefficient RAM and its bank switch, line buffer configuration and
// memory power: DisplayCore.md 11.1, 11.3, 12.4) and the generated scaler coefficient tables (Tables section 2) against register models.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDpp.hpp"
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
using M = AmdDisplayScalerMode;

constexpr uint32_t kOne = kAmdScalerOne;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  AmdDisplayRegisterMap map;
  AmdDisplayDpp dpp;
  explicit Rig(AmdDisplayIdentity id)
      : map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), dpp(map, time, id.version) {}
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

int32_t s1_12(uint16_t v) { return (v & 0x2000) ? int32_t(v) - 0x4000 : int32_t(v); }

void test_tables() {
  uint32_t counts[9] = {};
  for (const AmdDisplayScalerTable& t : kAmdDisplayScalerTables) {
    CHECK(t.phases == 16 || t.phases == 64);
    CHECK(t.coefficients.size() == uint64_t(t.phases / 2 + 1) * t.taps);
    if (t.phases == 64) ++counts[t.taps];
    // Every phase of a filter sums to about 1.0 (0x1000) in S1.12.
    for (uint32_t row = 0; row <= t.phases / 2u; ++row) {
      int32_t sum = 0;
      for (uint32_t tap = 0; tap < t.taps; ++tap) sum += s1_12(t.coefficients[row * t.taps + tap]);
      CHECK(sum >= 0x1000 - 16 && sum <= 0x1000 + 16);
    }
    for (const uint16_t v : t.coefficients) CHECK(v < 0x4000 && (v & 3) == 0);
  }
  CHECK(counts[2] == 1 && counts[3] == 4 && counts[4] == 4 && counts[5] == 4 && counts[8] == 4);
  // The 2-tap tables are linear: phase 0 is (1, 0), the middle phase (0.5, 0.5).
  const AmdDisplayScalerTable* two = amd_display_scaler_table(2, 3 * kOne);
  CHECK(two != nullptr && two->any_ratio && two->coefficients[0] == 0x1000 && two->coefficients[1] == 0);
  CHECK(two->coefficients[32 * 2] == 0x0800 && two->coefficients[32 * 2 + 1] == 0x0800);
}

void test_selection() {
  uint32_t r = 0;
  CHECK(amd_display_scale_ratio(1920, 1280, &r) && r == kOne * 3 / 2);
  CHECK(amd_display_scale_ratio(1280, 1920, &r) && r == (uint64_t(1280) << 19) / 1920);
  CHECK(!amd_display_scale_ratio(1920, 0, &r) && !amd_display_scale_ratio(0, 10, &r));
  CHECK(!amd_display_scale_ratio(800, 100, &r) && amd_display_scale_ratio(799, 100, &r));
  CHECK(amd_display_ratio_class(kOne - 1) == AmdScalerRatioClass::Upscale);
  CHECK(amd_display_ratio_class(kOne) == AmdScalerRatioClass::R116);
  CHECK(amd_display_ratio_class(kOne * 4 / 3) == AmdScalerRatioClass::R116);          // just below 4/3 after truncation
  CHECK(amd_display_ratio_class(kOne * 4 / 3 + 1) == AmdScalerRatioClass::R149);
  CHECK(amd_display_ratio_class(kOne * 5 / 3 + 1) == AmdScalerRatioClass::R183);
  CHECK(amd_display_ratio_class(4 * kOne) == AmdScalerRatioClass::R183);
  const AmdDisplayScalerTable* t = amd_display_scaler_table(4, kOne / 2);
  CHECK(t != nullptr && t->taps == 4 && t->phases == 64 && t->ratio_class == uint8_t(AmdScalerRatioClass::Upscale));
  t = amd_display_scaler_table(6, kOne * 3 / 2);
  CHECK(t != nullptr && t->taps == 6 && t->ratio_class == uint8_t(AmdScalerRatioClass::R149));
  CHECK(amd_display_scaler_table(9, kOne) == nullptr && amd_display_scaler_table(1, kOne) == nullptr);
  // init = (ratio + taps + 1) / 2.
  AmdDisplayScalerInit init = amd_display_scaler_init(kOne, 4);
  CHECK(init.integer == 3 && init.frac == 0);
  init = amd_display_scaler_init(kOne * 3 / 2, 4);
  CHECK(init.integer == 3 && init.frac == ((kOne / 4) << 5));
  init = amd_display_scaler_init(kOne, 4, kOne / 2);
  CHECK(init.integer == 3 && init.frac == ((kOne / 2) << 5));
}

void test_line_buffer() {
  AmdDisplayLineBuffer lb;
  uint32_t config = 9;
  // 1920 at 30 bpp: 267 words a line; config 1 has 3 partitions, config 2 has 4 -> 4 taps fit in config 2.
  lb.viewport_width = 1920;
  lb.destination_width = 3840;
  lb.v_taps = 4;
  CHECK(amd_display_lb_memory_config(AmdDisplayVersion::Dcn20, lb, &config) == S::Ok && config == 2);
  // 1280: 178 words, config 1 has 4.
  lb.viewport_width = 1280;
  CHECK(amd_display_lb_memory_config(AmdDisplayVersion::Dcn20, lb, &config) == S::Ok && config == 1);
  // Downscaling by 3: 4 taps need 5 partitions.
  lb.v_ratio = 3 * kOne;
  CHECK(amd_display_lb_memory_config(AmdDisplayVersion::Dcn20, lb, &config) == S::Ok && config == 2);
  lb.v_ratio = kOne;
  // 3840 wide does not fit 1 or 2; config 3 only for 4:2:0.
  lb.viewport_width = 3840;
  CHECK(amd_display_lb_memory_config(AmdDisplayVersion::Dcn10, lb, &config) == S::Ok && config == 0);
  lb.yuv420 = true;
  lb.v_taps_c = 2;
  CHECK(amd_display_lb_memory_config(AmdDisplayVersion::Dcn30, lb, &config) == S::Ok && config == 3);
  // Alpha limits luma: 1920 alpha = 320 words, config 2 has 4 alpha partitions; 8 bpc luma 214 words -> 5, limited to 4.
  lb = AmdDisplayLineBuffer{};
  lb.viewport_width = lb.destination_width = 1920;
  lb.lb_bpc = 8;
  lb.v_taps = 5;
  CHECK(amd_display_lb_memory_config(AmdDisplayVersion::Dcn20, lb, &config) == S::Ok && config == 2);
  lb.alpha = true;
  CHECK(amd_display_lb_memory_config(AmdDisplayVersion::Dcn20, lb, &config) == S::Ok && config == 0);
  // Zero width counts as 1; bad depths and taps; later versions are not given.
  lb = AmdDisplayLineBuffer{};
  CHECK(amd_display_lb_memory_config(AmdDisplayVersion::Dcn20, lb, &config) == S::Ok && config == 1);
  lb.lb_bpc = 7;
  CHECK(amd_display_lb_memory_config(AmdDisplayVersion::Dcn20, lb, &config) == S::BadArgument);
  lb.lb_bpc = 10;
  lb.v_taps = 9;
  CHECK(amd_display_lb_memory_config(AmdDisplayVersion::Dcn20, lb, &config) == S::BadArgument);
  lb.v_taps = 4;
  CHECK(amd_display_lb_memory_config(AmdDisplayVersion::Dcn31, lb, &config) == S::NotSupported);
  CHECK(amd_display_lb_memory_config(AmdDisplayVersion::Dce110, lb, &config) == S::NotSupported);
}

AmdDisplayScaler rgb_scaler() {
  AmdDisplayScaler s;
  s.mode = M::Rgb;
  s.h = {kOne * 3 / 2, 4, 0};
  s.v = {kOne * 3 / 2, 4, 0};
  s.recout = {10, 20, 1280, 720};
  s.mpc_width = 1280;
  s.mpc_height = 720;
  s.lb_memory_config = 1;
  return s;
}

void test_scaler() {
  Rig rig(ip(2, 0, 0));
  const AmdDisplayScaler s = rgb_scaler();
  CHECK(rig.dpp.set_scaler(1, s) == S::Ok);
  CHECK(rig.get(Fd::SclMode_DsclMode, 1) == 1);
  CHECK(rig.get(Fd::SclHorzFilterScaleRatio_SclHScaleRatio, 1) == (kOne * 3 / 2) << 5);
  CHECK(rig.get(Fd::SclVertFilterInit_SclVInitInt, 1) == 3 && rig.get(Fd::SclVertFilterInit_SclVInitFrac, 1) == (kOne / 4) << 5);
  CHECK(rig.get(Fd::SclTapControl_SclHNumTaps, 1) == 3 && rig.get(Fd::SclTapControl_SclVNumTapsC, 1) == 0);
  // Coefficients: luma H then luma V (no chroma for RGB), 33 phases x 2 pairs each.
  const std::vector<uint64_t> selects = rig.mmio.writes_to(rig.at(R::SclCoefRamTapSelect, 1));
  CHECK(selects.size() == 2);
  CHECK(selects.size() == 2 && rig.map.field(Fd::SclCoefRamTapSelect_SclCoefRamFilterType).take(uint32_t(selects[0])) == 1);
  CHECK(selects.size() == 2 && rig.map.field(Fd::SclCoefRamTapSelect_SclCoefRamFilterType).take(uint32_t(selects[1])) == 0);
  const std::vector<uint64_t> data = rig.mmio.writes_to(rig.at(R::SclCoefRamTapData, 1));
  CHECK(data.size() == 2 * 33 * 2);
  const AmdDisplayScalerTable* table = amd_display_scaler_table(4, kOne * 3 / 2);
  if (data.size() == 132 && table != nullptr) {
    // Phase 1, pair 1 of the H table: taps 2 and 3 with both enables.
    const uint64_t word = data[1 * 2 + 1];
    CHECK((word & 0x3FFF) == table->coefficients[4 + 2] && (word >> 16 & 0x3FFF) == table->coefficients[4 + 3]);
    CHECK((word >> 15 & 1) == 1 && (word >> 31 & 1) == 1);
  }
  // The freshly loaded bank is selected: CURRENT was 0.
  CHECK(rig.get(Fd::SclMode_SclCoefRamSelect, 1) == 1 && rig.get(Fd::SclMode_SclChromaCoefMode, 1) == 0);
  CHECK(rig.get(Fd::LbMemoryCtrl_MemoryConfig, 1) == 1 && rig.get(Fd::LbMemoryCtrl_LbMaxPartitions, 1) == 63);
  CHECK(!rig.map.has_field(Fd::LbDataFormat_PixelDepth) && rig.get(Fd::LbDataFormat_InterleaveEn, 1) == 0);
  CHECK(rig.get(Fd::RecoutStart_RecoutStartY, 1) == 20 && rig.get(Fd::RecoutSize_RecoutWidth, 1) == 1280);
  CHECK(rig.get(Fd::MpcSize_MpcHeight, 1) == 720);

  // Again with CURRENT = 1: the other bank.
  rig.set(Fd::SclMode_SclCoefRamSelectCurrent, 1, 1);
  CHECK(rig.dpp.set_scaler(1, s) == S::Ok && rig.get(Fd::SclMode_SclCoefRamSelect, 1) == 0);
  // No reload: no coefficient writes.
  rig.mmio.clear_log();
  AmdDisplayScaler same = s;
  same.load_coefficients = false;
  CHECK(rig.dpp.set_scaler(1, same) == S::Ok && rig.mmio.writes_to(rig.at(R::SclCoefRamTapData, 1)).empty());

  // 2-tap hard-coded horizontal: only the vertical table is loaded.
  rig.mmio.clear_log();
  AmdDisplayScaler hard = s;
  hard.h.taps = 2;
  hard.h_2tap_hardcode = true;
  CHECK(rig.dpp.set_scaler(1, hard) == S::Ok);
  CHECK(rig.mmio.writes_to(rig.at(R::SclCoefRamTapSelect, 1)).size() == 1);
  CHECK(rig.get(Fd::Dscl2TapControl_SclH2tapHardcodeCoefEn, 1) == 1 && rig.get(Fd::Dscl2TapControl_SclV2tapHardcodeCoefEn, 1) == 0);

  // 4:2:0: chroma loaded too (types 3 and 2), CHROMA_COEF_MODE = 1; an odd tap count writes a zero odd tap.
  rig.mmio.clear_log();
  AmdDisplayScaler video = s;
  video.mode = M::YCbCr420;
  video.h_c = {kOne * 3 / 4, 3, 0};
  video.v_c = {kOne * 3 / 4, 3, 0};
  CHECK(rig.dpp.set_scaler(1, video) == S::Ok);
  const std::vector<uint64_t> vs = rig.mmio.writes_to(rig.at(R::SclCoefRamTapSelect, 1));
  CHECK(vs.size() == 4);
  CHECK(vs.size() == 4 && rig.map.field(Fd::SclCoefRamTapSelect_SclCoefRamFilterType).take(uint32_t(vs[2])) == 3);
  CHECK(rig.get(Fd::SclMode_SclChromaCoefMode, 1) == 1);
  const std::vector<uint64_t> vd = rig.mmio.writes_to(rig.at(R::SclCoefRamTapData, 1));
  CHECK(vd.size() == 132 + 2 * 33 * 2);
  if (vd.size() == 264) CHECK((vd.back() >> 16 & 0x3FFF) == 0 && (vd.back() >> 31) == 1);

  // Interlaced: the bottom field starts at init + ratio.
  AmdDisplayScaler il = s;
  il.interlaced = true;
  CHECK(rig.dpp.set_scaler(1, il) == S::Ok);
  const AmdDisplayScalerInit bot = amd_display_scaler_init(kOne * 3 / 2, 4, kOne * 3 / 2);
  CHECK(rig.get(Fd::SclVertFilterInitBot_SclVInitIntBot, 1) == bot.integer && rig.get(Fd::SclVertFilterInitBot_SclVInitFracBot, 1) == bot.frac);

  // Bypass: mode only, no ratios.
  rig.mmio.clear_log();
  AmdDisplayScaler by;
  by.recout = {0, 0, 1920, 1080};
  CHECK(rig.dpp.set_scaler(0, by) == S::Ok && rig.get(Fd::SclMode_DsclMode, 0) == 0);
  CHECK(rig.mmio.writes_to(rig.at(R::SclHorzFilterScaleRatio, 0)).empty());

  // Failures, before any write.
  rig.mmio.clear_log();
  AmdDisplayScaler bad = s;
  bad.h.taps = 9;
  CHECK(rig.dpp.set_scaler(1, bad) == S::BadArgument);
  bad = s;
  bad.v_2tap_hardcode = true;
  CHECK(rig.dpp.set_scaler(1, bad) == S::BadArgument);
  bad = s;
  bad.lb_bpc = 9;
  CHECK(rig.dpp.set_scaler(1, bad) == S::BadArgument);
  bad = s;
  bad.mode = M(7);
  CHECK(rig.dpp.set_scaler(1, bad) == S::BadArgument);
  CHECK(rig.mmio.writes().empty());
  // A ratio beyond the field (DCN 2.0's 26-bit H ratio holds less than 4): BadArgument.
  bad = s;
  bad.h.ratio = 5 * kOne;
  CHECK(rig.dpp.set_scaler(1, bad) == S::BadArgument);
  CHECK(rig.dpp.set_scaler(9, s) == S::MissingRegister);
  // Memory power never reaching on: Timeout after 1 us x 5.
  rig.set(Fd::DsclMemPwrStatus_LutMemPwrState, 1, 1);
  const uint64_t before = rig.time.total_delay_us();
  CHECK(rig.dpp.set_scaler(1, s) == S::Timeout);
  CHECK(rig.time.total_delay_us() - before >= 5 && rig.time.total_delay_us() - before <= 6);
  CHECK(rig.dpp.power_memories(1, false) == S::Ok && rig.get(Fd::DsclMemPwrCtrl_LutMemPwrForce, 1) == 3);
}

void test_scaler_dcn32() {
  Rig rig(ip(3, 2, 0));
  AmdDisplayScaler s = rgb_scaler();
  s.alpha = true;
  CHECK(rig.dpp.set_scaler(0, s) == S::Ok);
  CHECK(rig.get(Fd::LbMemoryCtrl_LbMaxPartitions) == 31 && rig.get(Fd::LbDataFormat_AlphaEn) == 1);
  CHECK(rig.get(Fd::LbDataFormat_InterleaveEn) == 0);
}

void test_format_and_clock() {
  Rig rig(ip(2, 0, 0));
  CHECK(rig.dpp.set_format(2, AmdDisplaySurfaceFormat::P010, false, false) == S::Ok);
  CHECK(rig.get(Fd::CnvcSurfacePixelFormat_CnvcSurfacePixelFormat, 2) == 67 && rig.get(Fd::CnvcFormatControl_CnvcBypass, 2) == 0);
  CHECK(rig.dpp.set_format(2, AmdDisplaySurfaceFormat::Abgr16161616Float, true, true) == S::Ok);
  CHECK(rig.get(Fd::CnvcSurfacePixelFormat_CnvcSurfacePixelFormat, 2) == 24);
  CHECK(rig.get(Fd::CnvcFormatControl_FormatExpansionMode, 2) == 1 && rig.get(Fd::CnvcFormatControl_AlphaEn, 2) == 1);
  CHECK(rig.dpp.set_format(2, AmdDisplaySurfaceFormat::Count, false, false) == S::BadArgument);
  CHECK(rig.dpp.set_clock(2, true) == S::Ok && rig.get(Fd::DppControl_DppClockEnable, 2) == 1);
  CHECK(rig.dpp.set_clock(2, true, true) == S::NotSupported);
  Rig r1(ip(1, 0, 0));
  CHECK(r1.dpp.set_clock(0, true, true) == S::Ok && r1.get(Fd::DppControl_DppclkRateControl) == 1 && r1.get(Fd::DppControl_DppClockEnable) == 1);
  CHECK(r1.dpp.set_format(0, AmdDisplaySurfaceFormat::Abgr16161616Float, false, false) == S::Ok && r1.get(Fd::CnvcFormatControl_OutputFp) == 1);
  CHECK(r1.dpp.set_format(0, AmdDisplaySurfaceFormat::RgbeAlpha, false, false) == S::NotSupported);
  Rig r3(ip(3, 0, 0));
  CHECK(r3.dpp.set_format(0, AmdDisplaySurfaceFormat::RgbeAlpha, false, false) == S::Ok && r3.get(Fd::CnvcSurfacePixelFormat_CnvcAlphaPlaneEnable) == 1);
  // DCN 1.x fixed-point line buffer: 30 bpp, rounding, no dither.
  CHECK(r1.dpp.set_scaler(0, rgb_scaler()) == S::Ok);
  CHECK(r1.get(Fd::LbDataFormat_PixelDepth) == 0 && r1.get(Fd::LbDataFormat_PixelReduceMode) == 1 && r1.get(Fd::LbDataFormat_DitherEn) == 0);
  AmdDisplayScaler s8 = rgb_scaler();
  s8.lb_bpc = 6;
  CHECK(r1.dpp.set_scaler(0, s8) == S::Ok && r1.get(Fd::LbDataFormat_PixelDepth) == 2);
  Rig dce(amd_display_identify_by_family(uint16_t(AmdGpuFamily::Vi), 0, 0x67DF));
  CHECK(dce.dpp.set_clock(0, true) == S::NotSupported);
}

}  // namespace

int main() {
  test_tables();
  test_selection();
  test_line_buffer();
  test_scaler();
  test_scaler_dcn32();
  test_format_and_clock();
  if (g_failed != 0) {
    printf("AmdDisplayDppTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdDisplayDppTest: all passed\n");
  return 0;
}
