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

// The DSC encoder (DisplayCore.md 12.6, Dcn60.md 13) on a register model: every validation rule, the derived values (slice size, the
// BITS_PER_PIXEL encoding of native 4:2:x, ICH reset, alternate ICH, the format flags), each PPS register's fields as written (the
// thresholds shifted by 6, negative BPG offsets as 6-bit two's complement), the input interface, clock and forward, the disable order
// with its double-buffer wait and timeout, refusals that leave the hardware untouched, and the DCN 6.0 differences.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDsc.hpp"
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
using V = AmdDisplayVersion;
using F = AmdDscPixelFormat;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }

struct Rig {
  RegisterModel mmio{"display", 0x1000000};
  FakeDriverTime time;
  AmdDisplayRegisterMap map;
  AmdDisplayDsc dsc;
  explicit Rig(AmdDisplayIdentity id) : map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), dsc(map, time, id.version) {}
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint32_t get(Fd f, uint32_t instance = 0) const {
    return map.field(f).take(uint32_t(mmio.peek(at(kAmdDisplayFieldRegister[uint32_t(f)], instance))));
  }
};

AmdDscStream uhd() {
  AmdDscStream s;
  s.width = 3840;
  s.height = 2160;
  s.slices_h = 2;
  s.slices_v = 8;
  s.version_minor = 2;
  s.line_buffer_depth = 13;
  s.bits_per_component = 10;
  s.bits_per_pixel_x16 = 12 * 16;
  return s;
}

AmdDscRateControl sample_rc() {
  AmdDscRateControl rc;
  rc.initial_dec_delay = 0x2A3;
  rc.initial_scale_value = 11;
  rc.scale_increment_interval = 0x1234;
  rc.scale_decrement_interval = 0x7;
  rc.first_line_bpg_offset = 12;
  rc.second_line_bpg_offset = 0;
  rc.nfl_bpg_offset = 0x0123;
  rc.slice_bpg_offset = 0x0456;
  rc.final_offset = 0x10F0;
  rc.chunk_size = 1440;
  for (uint32_t i = 0; i < 14; ++i) rc.buf_thresh[i] = uint16_t((i + 1) * 0x380 & ~0x3F);
  for (uint32_t i = 0; i < 15; ++i) rc.ranges[i] = {uint8_t(i), uint8_t(i + 4), int8_t(2 - int(i))};
  return rc;
}

void test_derive() {
  AmdDscDerived d;
  AmdDscStream s = uhd();
  CHECK(amd_display_dsc_derive(V::Dcn20, s, &d) == S::Ok);
  CHECK(d.slice_width == 1920 && d.slice_height == 270 && d.bits_per_pixel_field == 192 && d.ich_reset_at_end_of_line == 0xF);
  CHECK(d.alternate_ich && d.convert_rgb && !d.native_420);
  s.slices_h = 1;
  s.width = 2560;
  CHECK(amd_display_dsc_derive(V::Dcn20, s, &d) == S::Ok && d.ich_reset_at_end_of_line == 0 && d.slice_width == 2560);
  s.odm = true;
  CHECK(amd_display_dsc_derive(V::Dcn20, s, &d) == S::Ok && d.ich_reset_at_end_of_line == 0xF);
  // Slice width rounds up, with padding.
  s = uhd();
  s.slices_h = 3;
  s.width = 1000;
  s.padding = 2;
  CHECK(amd_display_dsc_derive(V::Dcn30, s, &d) == S::Ok && d.slice_width == 334);
  // Native 4:2:x: bpp x 32.
  s = uhd();
  s.format = F::Native420;
  CHECK(amd_display_dsc_derive(V::Dcn32, s, &d) == S::Ok && d.bits_per_pixel_field == 384 && d.native_420 && !d.convert_rgb);
  s.format = F::Simple422;
  CHECK(amd_display_dsc_derive(V::Dcn32, s, &d) == S::Ok && d.bits_per_pixel_field == 192 && d.simple_422);
  // DSC 1.1: no alternate ICH, line buffer 8..13.
  s = uhd();
  s.version_minor = 1;
  CHECK(amd_display_dsc_derive(V::Dcn21, s, &d) == S::Ok && !d.alternate_ich);
  s.line_buffer_depth = 14;
  CHECK(amd_display_dsc_derive(V::Dcn21, s, &d) == S::BadArgument);
  s.line_buffer_depth = 0;
  CHECK(amd_display_dsc_derive(V::Dcn21, s, &d) == S::BadArgument);
  s.version_minor = 2;
  CHECK(amd_display_dsc_derive(V::Dcn21, s, &d) == S::Ok);   // 0 is allowed with 1.2
  s.line_buffer_depth = 15;
  CHECK(amd_display_dsc_derive(V::Dcn21, s, &d) == S::Ok);
  s.line_buffer_depth = 7;
  CHECK(amd_display_dsc_derive(V::Dcn21, s, &d) == S::BadArgument);
  // The other refusals.
  const struct {
    void (*edit)(AmdDscStream&);
  } bad[] = {
      {[](AmdDscStream& x) { x.slices_h = 0; }},          {[](AmdDscStream& x) { x.slices_v = 0; }},
      {[](AmdDscStream& x) { x.width = 0; }},             {[](AmdDscStream& x) { x.height = 0; }},
      {[](AmdDscStream& x) { x.version_minor = 3; }},     {[](AmdDscStream& x) { x.version_minor = 0; }},
      {[](AmdDscStream& x) { x.bits_per_pixel_x16 = 95; }}, {[](AmdDscStream& x) { x.bits_per_pixel_x16 = 0x400; }},
      {[](AmdDscStream& x) { x.bits_per_component = 9; }}, {[](AmdDscStream& x) { x.slices_v = 7; }},   // 2160 / 7 not whole
      {[](AmdDscStream& x) { x.format = AmdDscPixelFormat(5); }}, {[](AmdDscStream& x) { x.width = 0x10000; }},
  };
  for (const auto& b : bad) {
    AmdDscStream x = uhd();
    b.edit(x);
    CHECK(amd_display_dsc_derive(V::Dcn20, x, &d) == S::BadArgument);
  }
  s = uhd();
  s.bits_per_pixel_x16 = 96;
  CHECK(amd_display_dsc_derive(V::Dcn20, s, &d) == S::Ok);
  s.bits_per_pixel_x16 = 0x3FF;
  CHECK(amd_display_dsc_derive(V::Dcn20, s, &d) == S::Ok);
  // Slice width limits: 5184, DCN 6.0 5760.
  s = uhd();
  s.slices_h = 1;
  s.width = 5184;
  CHECK(amd_display_dsc_derive(V::Dcn401, s, &d) == S::Ok);
  s.width = 5185;
  CHECK(amd_display_dsc_derive(V::Dcn401, s, &d) == S::BadArgument);
  CHECK(amd_display_dsc_derive(V::Dcn60, s, &d) == S::Ok);
  s.width = 5761;
  CHECK(amd_display_dsc_derive(V::Dcn60, s, &d) == S::BadArgument);
  // No DSC before DCN 2.0.
  CHECK(amd_display_dsc_derive(V::Dcn10, uhd(), &d) == S::NotSupported);
  CHECK(amd_display_dsc_derive(V::Dce112, uhd(), &d) == S::NotSupported);
}

void test_enable_dcn20() {
  Rig rig(ip(2, 0, 0));
  const AmdDscStream s = uhd();
  const AmdDscRateControl rc = sample_rc();
  CHECK(rig.dsc.enable(1, 3, s, rc) == S::Ok);
  CHECK(rig.get(Fd::DsccConfig0_IchResetAtEndOfLine, 1) == 0xF && rig.get(Fd::DsccConfig0_NumberOfSlicesPerLine, 1) == 1);
  CHECK(rig.get(Fd::DsccConfig0_AlternateIchEncodingEn, 1) == 1 && rig.get(Fd::DsccConfig0_NumberOfSlicesInVerticalDirection, 1) == 7);
  CHECK(rig.get(Fd::DsccConfig1_DsccRateControlBufferModelSize, 1) == 8192);
  CHECK(rig.get(Fd::DsccPpsConfig0_DscVersionMajor, 1) == 1 && rig.get(Fd::DsccPpsConfig0_DscVersionMinor, 1) == 2);
  CHECK(rig.get(Fd::DsccPpsConfig0_LinebufDepth, 1) == 13 && rig.get(Fd::DsccPpsConfig0_BitsPerComponent, 1) == 10);
  CHECK(rig.get(Fd::DsccPpsConfig1_BitsPerPixel, 1) == 192 && rig.get(Fd::DsccPpsConfig1_ConvertRgb, 1) == 1);
  CHECK(rig.get(Fd::DsccPpsConfig1_BlockPredEnable, 1) == 1 && rig.get(Fd::DsccPpsConfig1_ChunkSize, 1) == 1440);
  CHECK(rig.get(Fd::DsccPpsConfig1_Native420, 1) == 0 && rig.get(Fd::DsccPpsConfig1_VbrEnable, 1) == 0);
  CHECK(rig.get(Fd::DsccPpsConfig2_PicWidth, 1) == 3840 && rig.get(Fd::DsccPpsConfig2_PicHeight, 1) == 2160);
  CHECK(rig.get(Fd::DsccPpsConfig3_SliceWidth, 1) == 1920 && rig.get(Fd::DsccPpsConfig3_SliceHeight, 1) == 270);
  CHECK(rig.get(Fd::DsccPpsConfig4_InitialXmitDelay, 1) == 170 && rig.get(Fd::DsccPpsConfig4_InitialDecDelay, 1) == 0x2A3);
  CHECK(rig.get(Fd::DsccPpsConfig5_InitialScaleValue, 1) == 11 && rig.get(Fd::DsccPpsConfig5_ScaleIncrementInterval, 1) == 0x1234);
  CHECK(rig.get(Fd::DsccPpsConfig6_ScaleDecrementInterval, 1) == 7 && rig.get(Fd::DsccPpsConfig6_FirstLineBpgOffset, 1) == 12);
  CHECK(rig.get(Fd::DsccPpsConfig7_NflBpgOffset, 1) == 0x123 && rig.get(Fd::DsccPpsConfig7_SliceBpgOffset, 1) == 0x456);
  CHECK(rig.get(Fd::DsccPpsConfig9_InitialOffset, 1) == 6144 && rig.get(Fd::DsccPpsConfig9_FinalOffset, 1) == 0x10F0);
  CHECK(rig.get(Fd::DsccPpsConfig10_FlatnessMinQp, 1) == 3 && rig.get(Fd::DsccPpsConfig10_FlatnessMaxQp, 1) == 12);
  CHECK(rig.get(Fd::DsccPpsConfig10_RcModelSize, 1) == 8192 && rig.get(Fd::DsccPpsConfig11_RcEdgeFactor, 1) == 6);
  CHECK(rig.get(Fd::DsccPpsConfig11_RcQuantIncrLimit0, 1) == 11 && rig.get(Fd::DsccPpsConfig11_RcQuantIncrLimit1, 1) == 11);
  CHECK(rig.get(Fd::DsccPpsConfig11_RcTgtOffsetHi, 1) == 3 && rig.get(Fd::DsccPpsConfig11_RcTgtOffsetLo, 1) == 3);
  // Thresholds >> 6; ranges with negative offsets as 6-bit two's complement.
  CHECK(rig.get(Fd::DsccPpsConfig12_RcBufThresh0, 1) == (0x380u >> 6) && rig.get(Fd::DsccPpsConfig15_RcBufThresh13, 1) == ((14u * 0x380 & ~0x3Fu) >> 6));
  CHECK(rig.get(Fd::DsccPpsConfig15_RangeMinQp0, 1) == 0 && rig.get(Fd::DsccPpsConfig15_RangeMaxQp0, 1) == 4);
  CHECK(rig.get(Fd::DsccPpsConfig15_RangeBpgOffset0, 1) == 2);
  CHECK(rig.get(Fd::DsccPpsConfig16_RangeBpgOffset2, 1) == 0);
  CHECK(rig.get(Fd::DsccPpsConfig17_RangeBpgOffset3, 1) == 0x3F);   // -1
  CHECK(rig.get(Fd::DsccPpsConfig22_RangeMinQp14, 1) == 14 && rig.get(Fd::DsccPpsConfig22_RangeMaxQp14, 1) == 18);
  CHECK(rig.get(Fd::DsccPpsConfig22_RangeBpgOffset14, 1) == (uint32_t(uint8_t(int8_t(-12))) & 0x3F));
  // Input interface, clock and forward.
  CHECK(rig.get(Fd::DsccifConfig0_InputPixelFormat, 1) == 0 && rig.get(Fd::DsccifConfig0_BitsPerComponent, 1) == 10);
  CHECK(rig.get(Fd::DsccifConfig1_PicWidth, 1) == 3840 && rig.get(Fd::DsccifConfig1_PicHeight, 1) == 2160);
  CHECK(rig.get(Fd::DscTopControl_DscClockEn, 1) == 1);
  CHECK(rig.get(Fd::DscrmDscForwardConfig_DscrmDscForwardEn, 1) == 1 && rig.get(Fd::DscrmDscForwardConfig_DscrmDscOppPipeSource, 1) == 3);
  CHECK(rig.get(Fd::DscrmDscForwardConfig_DscrmDscForwardEn, 3) == 0);   // the DSC's own DSCRM, not the OPP's
  // The clock comes after the configuration, the forward last.
  const uint64_t pps22 = rig.at(R::DsccPpsConfig22, 1), top = rig.at(R::DscTopControl, 1), dscrm = rig.at(R::DscrmDscForwardConfig, 1);
  const std::vector<RegisterModel::Write> writes = rig.mmio.writes();
  int64_t at_pps = -1, at_top = -1, at_dscrm = -1;
  for (size_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset == pps22) at_pps = int64_t(i);
    if (writes[i].offset == top) at_top = int64_t(i);
    if (writes[i].offset == dscrm) at_dscrm = int64_t(i);
  }
  CHECK(at_pps >= 0 && at_pps < at_top && at_top < at_dscrm);
  bool forwarding = false;
  CHECK(rig.dsc.forwarding(1, &forwarding) == S::Ok && !forwarding);   // the status bit follows on hardware, not in the model
  rig.mmio.poke_bits(dscrm, rig.map.field(Fd::DscrmDscForwardConfig_DscrmDscForwardEnStatus).mask());
  CHECK(rig.dsc.forwarding(1, &forwarding) == S::Ok && forwarding);

  // Disable: forward off, wait the double buffer, clock off.
  CHECK(rig.dsc.disable(1) == S::Ok);
  CHECK(rig.get(Fd::DscrmDscForwardConfig_DscrmDscForwardEn, 1) == 0 && rig.get(Fd::DscTopControl_DscClockEn, 1) == 0);
  rig.mmio.poke_bits(dscrm, rig.map.field(Fd::DscrmDscForwardConfig_DscrmDscDoubleBufferRegUpdatePending).mask());
  rig.mmio.poke_bits(top, rig.map.field(Fd::DscTopControl_DscClockEn).mask());
  const uint64_t before = rig.time.total_delay_us();
  CHECK(rig.dsc.disable(1) == S::Timeout);
  CHECK(rig.time.total_delay_us() - before >= 100'000);
  CHECK(rig.get(Fd::DscTopControl_DscClockEn, 1) == 1);   // the clock stays on while the forward has not latched
}

void test_refusals() {
  Rig rig(ip(3, 0, 0));
  AmdDscRateControl rc = sample_rc();
  rc.buf_thresh[3] = 0x381;   // low bits would be lost
  CHECK(rig.dsc.enable(0, 0, uhd(), rc) == S::BadArgument);
  rc = sample_rc();
  rc.ranges[5].bpg_offset = 32;
  CHECK(rig.dsc.enable(0, 0, uhd(), rc) == S::BadArgument);
  rc = sample_rc();
  rc.ranges[5].max_qp = 32;   // 5-bit field
  CHECK(rig.dsc.enable(0, 0, uhd(), rc) == S::BadArgument);
  rc = sample_rc();
  rc.initial_scale_value = 64;
  CHECK(rig.dsc.enable(0, 0, uhd(), rc) == S::BadArgument);
  rc = sample_rc();
  rc.initial_xmit_delay = 1024;   // 10-bit field
  CHECK(rig.dsc.enable(0, 0, uhd(), rc) == S::BadArgument);
  CHECK(rig.dsc.enable(0, 8, uhd(), sample_rc()) == S::BadArgument);   // OPP_PIPE_SOURCE is 3 bits
  AmdDscStream wide = uhd();
  wide.slices_h = 8;   // NUMBER_OF_SLICES_PER_LINE is 2 bits before DCN 6.0
  CHECK(rig.dsc.enable(0, 0, wide, sample_rc()) == S::BadArgument);
  CHECK(rig.dsc.enable(9, 0, uhd(), sample_rc()) == S::MissingRegister);
  CHECK(rig.mmio.writes().empty());   // nothing written by any refusal
  Rig raven(ip(1, 0, 0));
  CHECK(raven.dsc.enable(0, 0, uhd(), sample_rc()) == S::NotSupported);
  CHECK(raven.dsc.disable(0) == S::NotSupported);
}

void test_dcn60() {
  Rig rig(ip(6, 0, 0));
  AmdDscStream s = uhd();
  s.slices_h = 8;
  s.format = F::Native422;
  CHECK(rig.dsc.enable(2, 1, s, sample_rc()) == S::Ok);
  CHECK(rig.get(Fd::DsccConfig0_NumberOfSlicesPerLine, 2) == 7);
  CHECK(rig.get(Fd::DsccConfig0_IchResetAtEndOfLine, 2) == 1);   // the field is one bit here: all ones
  CHECK(rig.get(Fd::DsccPpsConfig1_BitsPerPixel, 2) == 384 && rig.get(Fd::DsccPpsConfig1_Native422, 2) == 1);
  CHECK(rig.at(R::DsccifConfig0, 2) == ~uint64_t{0});   // no input-interface block in the companion: not written
  CHECK(rig.get(Fd::DscTopControl_DscClockEn, 2) == 1 && rig.get(Fd::DscrmDscForwardConfig_DscrmDscOppPipeSource, 2) == 1);
}

}  // namespace

int main() {
  test_derive();
  test_enable_dcn20();
  test_refusals();
  test_dcn60();
  if (g_failed == 0) printf("AmdDisplayDscTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
