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

// Colour management (DisplayCore.md 11.2, Sequences 4, Dcn60.md 10.3 and 11): the PWL layouts, the custom float and U0.14 forms, the
// generated transfer curves, curves from caller LUTs, and the RAM curve, shaper, 3D LUT (host and fast load), matrix, memory power, RMCM
// and MCM location programming against register models of DCN 3.0, 3.2, 4.0.1 and 6.0.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayColor.hpp"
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
using L = AmdDisplayPwlLayout;
using T = AmdDisplayTransfer;
using D = AmdDisplayCurveDirection;

constexpr uint64_t kOne = kAmdColorOne;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  AmdDisplayRegisterMap map;
  AmdDisplayColor color;
  explicit Rig(AmdDisplayIdentity id, bool low_power = true)
      : map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), color(map, time, id.version, low_power) {
    if (id.version == AmdDisplayVersion::Dcn60) map.set_segment(3, 0x9000);
  }
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint64_t at(Fd f, uint32_t instance = 0) const { return at(kAmdDisplayFieldRegister[uint32_t(f)], instance); }
  bool has(Fd f) const { return uint32_t(f) < kAmdDisplayFieldCount && map.has_field(f); }
  uint32_t mask(Fd f) const { return map.field(f).mask(); }
  uint32_t place(Fd f, uint32_t v) const { return map.field(f).place(v); }
  uint32_t take(Fd f, uint64_t raw) const { return map.field(f).take(uint32_t(raw)); }
  uint32_t get(Fd f, uint32_t instance = 0) const { return take(f, mmio.peek(at(f, instance))); }
  void set(Fd f, uint32_t v, uint32_t instance = 0) { mmio.poke_bits(at(f, instance), place(f, v), mask(f)); }
  uint64_t laid(R anchor, uint32_t instance, uint32_t dwords) const { return mmio.peek(at(anchor, instance) + dwords * 4ull); }
  size_t writes(R reg, uint32_t instance = 0) const { return mmio.writes_to(at(reg, instance)).size(); }
};

bool near(uint64_t a, uint64_t b, uint64_t tolerance) { return (a > b ? a - b : b - a) <= tolerance; }

// ------------------------------------------------------------------------------------------------------------------- curves

void test_custom_float() {
  uint32_t v = 0;
  CHECK(amd_display_custom_float(kOne, 0, 6, 12, &v) && v == (31u << 12));
  CHECK(amd_display_custom_float(kOne / 2, 0, 6, 12, &v) && v == (30u << 12));
  CHECK(amd_display_custom_float(kOne + kOne / 2, 0, 6, 12, &v) && v == ((31u << 12) | 0x800));
  CHECK(amd_display_custom_float(kOne + kOne / 2, 0, 6, 10, &v) && v == ((31u << 10) | 0x200));
  CHECK(amd_display_custom_float(0, 0, 6, 12, &v) && v == 0);
  CHECK(amd_display_custom_float(kOne, -25, 6, 12, &v) && v == (6u << 12));
  // Too small for the exponent: zero. 2^-31 is the first value below the smallest normal (biased exponent 0).
  CHECK(amd_display_custom_float(kOne >> 31, 0, 6, 12, &v) && v == 0);
  CHECK(amd_display_custom_float(kOne >> 30, 0, 6, 12, &v) && v == (1u << 12));
  // Too large: 2^33 has biased exponent 64.
  CHECK(!amd_display_custom_float(kOne, 33, 6, 12, &v));
  CHECK(amd_display_custom_float(kOne, 32, 6, 12, &v) && v == (63u << 12));
  // Truncated mantissa: 1 + 2^-13 has no bit within 12 mantissa bits.
  CHECK(amd_display_custom_float(kOne + (kOne >> 13), 0, 6, 12, &v) && v == (31u << 12));
  CHECK(!amd_display_custom_float(kOne, 0, 0, 12, &v) && !amd_display_custom_float(kOne, 0, 6, 24, &v));

  CHECK(amd_display_u0_14(0) == 0 && amd_display_u0_14(kOne / 2) == 0x2000 && amd_display_u0_14(kOne) == 0x3FFF);
  CHECK(amd_display_u0_14(kOne * 7) == 0x3FFF && amd_display_u0_14(kOne >> 14) == 1 && amd_display_u0_14(kOne >> 15) == 1);
  CHECK(amd_display_u0_14(kOne >> 16) == 0);
}

void test_layouts() {
  uint64_t x = 0;
  CHECK(amd_display_pwl_x(L::Output32x8, 0, &x) && x == kOne >> 25);
  CHECK(amd_display_pwl_x(L::Output32x8, 8, &x) && x == kOne >> 24);
  CHECK(amd_display_pwl_x(L::Output32x8, 1, &x) && x == (kOne >> 25) + (kOne >> 28));
  CHECK(amd_display_pwl_x(L::Output32x8, 256, &x) && x == kOne * 128);
  CHECK(!amd_display_pwl_x(L::Output32x8, 257, &x));
  CHECK(amd_display_pwl_x(L::Standard12x16, 192, &x) && x == kOne);
  CHECK(amd_display_pwl_x(L::Standard12x16, 193, &x) && x == kOne + kOne / 2);
  CHECK(amd_display_pwl_x(L::Standard12x16, 194, &x) && x == 2 * kOne);
  CHECK(amd_display_pwl_x(L::Degamma9, 0, &x) && x == kOne >> 9);
  CHECK(amd_display_pwl_x(L::Degamma9, 1, &x) && x == kOne >> 8);
  CHECK(amd_display_pwl_x(L::Degamma9, 3, &x) && x == (kOne >> 7) + (kOne >> 8));
  CHECK(amd_display_pwl_x(L::Degamma9, 128, &x) && x == kOne / 2);
  CHECK(amd_display_pwl_x(L::Degamma9, 256, &x) && x == kOne);
  CHECK(!amd_display_pwl_x(L::Count, 0, &x));
  // Points strictly increase, and the region sizes add up.
  for (uint32_t l = 0; l < uint32_t(L::Count); ++l) {
    const AmdDisplayPwlLayoutInfo& info = kAmdDisplayPwlLayouts[l];
    uint32_t total = 0;
    for (uint32_t r = 0; r < info.regions; ++r) total += 1u << info.log2_points[r];
    CHECK(total == info.points);
    uint64_t last = 0;
    for (uint32_t i = 0; i <= info.points; ++i) {
      CHECK(amd_display_pwl_x(L(l), i, &x) && x > last);
      last = x;
    }
  }
  CHECK(amd_display_layout_for(T::Srgb, D::ToLinear) == L::Degamma9 && amd_display_layout_for(T::Pq, D::FromLinear) == L::Output32x8);
  CHECK(amd_display_layout_for(T::Srgb, D::FromLinear) == L::Standard12x16);
}

void test_curves() {
  uint32_t seen = 0;
  for (const AmdDisplayCurveTable& t : kAmdDisplayCurveTables) {
    const AmdDisplayPwlLayoutInfo& info = kAmdDisplayPwlLayouts[uint32_t(t.layout)];
    CHECK(t.values.size() == uint64_t(info.points) + 1);
    CHECK(t.layout == amd_display_layout_for(t.transfer, t.direction));
    for (uint32_t i = 1; i < t.values.size(); ++i) CHECK(t.values[i] >= t.values[i - 1]);
    seen |= 1u << (uint32_t(t.transfer) * 2 + uint32_t(t.direction));
    AmdDisplayColorCurve curve;
    CHECK(amd_display_curve_predefined(t.transfer, t.direction, t.layout, &curve) == S::Ok);
    CHECK(curve.points == info.points && curve.y[1][info.points] == t.values[info.points]);
    // At x = 1.0: the to-linear curves give 1.0 (PQ 125.0: 10000 cd/m2), the from-linear ones 1.0 (PQ: 80 cd/m2 is about 0.4).
    uint32_t one = 0;
    for (; one <= info.points; ++one) {
      uint64_t x = 0;
      CHECK(amd_display_pwl_x(t.layout, one, &x));
      if (x == kOne) break;
    }
    CHECK(one <= info.points);
    if (one > info.points) continue;
    const uint64_t y = t.values[one];
    if (t.transfer == T::Pq) {
      CHECK(t.direction == D::ToLinear ? near(y, 125 * kOne, kOne / 100) : (y > kOne / 3 && y < kOne / 2));
    } else if (t.transfer == T::Hlg && t.direction == D::ToLinear) {
      CHECK(y > kOne / 2);
    } else {
      CHECK(near(y, kOne, kOne / 1000));
    }
  }
  // Every transfer except linear in both directions.
  CHECK(seen == 0x3FFCu);
  // sRGB to linear near 0.5 is about 0.214.
  AmdDisplayColorCurve srgb;
  CHECK(amd_display_curve_predefined(T::Srgb, D::ToLinear, L::Degamma9, &srgb) == S::Ok);
  CHECK(near(srgb.y[0][128], kOne * 214 / 1000, kOne / 500));
  CHECK(amd_display_curve_predefined(T::Srgb, D::ToLinear, L::Output32x8, &srgb) == S::NotSupported);
  CHECK(amd_display_curve_predefined(T::Linear, D::FromLinear, L::Standard12x16, &srgb) == S::Ok && srgb.y[2][192] == kOne);
  CHECK(amd_display_curve_predefined(T::Count, D::ToLinear, L::Degamma9, &srgb) == S::BadArgument);
  CHECK(amd_display_curve_predefined(T::Srgb, D::ToLinear, L::Count, &srgb) == S::BadArgument);
}

void test_from_lut() {
  const uint16_t ramp[] = {0, 0xFFFF};
  AmdDisplayColorCurve c;
  CHECK(amd_display_curve_from_lut(L::Standard12x16, ArrayView<const uint16_t>(ramp), ArrayView<const uint16_t>(ramp),
                                   ArrayView<const uint16_t>(ramp), &c) == S::Ok);
  CHECK(c.points == 194 && c.y[0][192] == kOne && c.y[1][193] == kOne && c.y[2][194] == kOne);
  CHECK(near(c.y[0][176], kOne / 2, 2) && near(c.y[0][0], kOne >> 12, 2));
  // Per-channel values and interpolation between samples.
  const uint16_t red[] = {0, 0x8000, 0xFFFF};
  const uint16_t green[] = {0xFFFF, 0x8000, 0};
  const uint16_t blue[] = {0x1000, 0x1000, 0x1000};
  CHECK(amd_display_curve_from_lut(L::Standard12x16, ArrayView<const uint16_t>(red), ArrayView<const uint16_t>(green),
                                   ArrayView<const uint16_t>(blue), &c) == S::Ok);
  // x = 0.25 (point 160) lies halfway between samples 0 and 1.
  CHECK(near(c.y[0][160], kOne * 0x4000 / 0xFFFF, 4) && near(c.y[1][160], kOne * 0xBFFF / 0xFFFF, kOne / 0xFFFF + 4));
  CHECK(c.y[2][160] == kOne * 0x1000 / 0xFFFF && c.y[1][194] == 0);
  // Bad sample counts.
  const uint16_t one_sample[] = {0};
  CHECK(amd_display_curve_from_lut(L::Standard12x16, ArrayView<const uint16_t>(one_sample), ArrayView<const uint16_t>(one_sample),
                                   ArrayView<const uint16_t>(one_sample), &c) == S::BadArgument);
  CHECK(amd_display_curve_from_lut(L::Standard12x16, ArrayView<const uint16_t>(ramp), ArrayView<const uint16_t>(red),
                                   ArrayView<const uint16_t>(ramp), &c) == S::BadArgument);
  std::vector<uint16_t> big(4097, 0);
  CHECK(amd_display_curve_from_lut(L::Standard12x16, ArrayView<const uint16_t>(big.data(), big.size()),
                                   ArrayView<const uint16_t>(big.data(), big.size()), ArrayView<const uint16_t>(big.data(), big.size()),
                                   &c) == S::BadArgument);
  CHECK(amd_display_curve_from_lut(L::Count, ArrayView<const uint16_t>(ramp), ArrayView<const uint16_t>(ramp),
                                   ArrayView<const uint16_t>(ramp), &c) == S::BadArgument);
}

void test_build() {
  AmdDisplayColorCurve linear;
  CHECK(amd_display_curve_predefined(T::Linear, D::FromLinear, L::Output32x8, &linear) == S::Ok);
  AmdDisplayPwlProgram p;
  CHECK(amd_display_build_pwl(linear, AmdDisplayPwlEndSlope::Zero, &p) == S::Ok);
  CHECK(p.entries == 257 && p.channels_equal);
  CHECK(p.start_x[0] == (6u << 12) && p.end_x[2] == (38u << 10) && p.start_slope[1] == (31u << 12) && p.end_slope[0] == 0);
  CHECK(p.end_base[0] == (38u << 12) && p.data[0][256] == (38u << 12) && p.data[0][0] == (6u << 12));
  CHECK(p.region_offset[1] == 8 && p.region_segments[1] == 3 && p.region_offset[31] == 248 && p.region_segments[32] == 0 &&
        p.region_offset[33] == 0);
  // The PQ end slope: (1 - y) / (125 - x) at x = 2.0.
  AmdDisplayColorCurve s;
  CHECK(amd_display_curve_predefined(T::Linear, D::FromLinear, L::Standard12x16, &s) == S::Ok);
  s.y[0][194] = s.y[1][194] = s.y[2][194] = kOne / 2;
  CHECK(amd_display_build_pwl(s, AmdDisplayPwlEndSlope::Pq, &p) == S::Ok);
  uint32_t expected = 0;
  CHECK(amd_display_custom_float(kOne / 246, 0, 6, 10, &expected) && near(p.end_slope[0], expected, 1));
  CHECK(p.region_offset[12] == 192 && p.region_segments[12] == 1 && p.region_segments[13] == 0 && p.entries == 195);
  // Channels differ: not equal.
  s.y[1][5] = 0;
  CHECK(amd_display_build_pwl(s, AmdDisplayPwlEndSlope::Zero, &p) == S::Ok && !p.channels_equal);
  // A curve that does not match its layout, and one too large for the format.
  s.points = 10;
  CHECK(amd_display_build_pwl(s, AmdDisplayPwlEndSlope::Zero, &p) == S::BadArgument);
  s.points = 194;
  // y0 / x0 = 2^24 / 2^-12: beyond the 6-bit exponent.
  s.y[0][0] = ~uint64_t{0};
  CHECK(amd_display_build_pwl(s, AmdDisplayPwlEndSlope::Zero, &p) == S::BadArgument);

  // Shaper: (delta << 14) | base in U0.14.
  AmdDisplayShaperProgram sh;
  CHECK(amd_display_curve_predefined(T::Linear, D::FromLinear, L::Standard12x16, &s) == S::Ok);
  CHECK(amd_display_build_shaper(s, &sh) == S::Ok && sh.entries == 194);
  CHECK(sh.data[0][176] == ((0x200u << 14) | 0x2000) && sh.data[0][192] == 0x3FFF && sh.data[1][0] == 4);
  CHECK(sh.end_base[0] == 0x3FFF && sh.start_x[0] == (19u << 12) && sh.end_x[0] == (32u << 10));
  // A falling curve has delta 0; a step above 0x3FF clamps.
  s.y[0][10] = kOne;
  CHECK(amd_display_build_shaper(s, &sh) == S::Ok && (sh.data[0][10] >> 14) == 0 && (sh.data[0][9] >> 14) == 0x3FF);
  s.layout = L::Count;
  CHECK(amd_display_build_shaper(s, &sh) == S::BadArgument);
}

// ------------------------------------------------------------------------------------------------------------------- registers

AmdDisplayPwlProgram ramp_program(L layout) {
  AmdDisplayColorCurve c;
  (void)amd_display_curve_predefined(T::Linear, D::FromLinear, layout, &c);
  AmdDisplayPwlProgram p;
  (void)amd_display_build_pwl(c, AmdDisplayPwlEndSlope::Zero, &p);
  return p;
}

void test_pwl_dcn30() {
  Rig rig(ip(3, 0, 0));
  const AmdDisplayPwlBlockRegs& g = kAmdDisplayPwlBlocks[uint32_t(AmdDisplayPwlBlock::Gamcor)];
  AmdDisplayColorCurve curve;
  CHECK(amd_display_curve_predefined(T::Srgb, D::ToLinear, L::Degamma9, &curve) == S::Ok);
  AmdDisplayPwlProgram p;
  CHECK(amd_display_build_pwl(curve, AmdDisplayPwlEndSlope::Zero, &p) == S::Ok);
  rig.set(Fd::CmControl_CmBypass, 1, 1);
  rig.set(Fd::CmMemPwrCtrl_GamcorMemPwrForce, 1, 1);
  CHECK(rig.color.program_pwl(AmdDisplayPwlBlock::Gamcor, 1, p) == S::Ok);
  // From bypass GAMCOR takes RAM B (Dcn60.md 10.3), then the mode is RAM.
  CHECK(rig.get(g.mode, 1) == 2 && rig.get(g.select, 1) == 1 && rig.get(g.host_sel, 1) == 1 && rig.get(g.color_mask, 1) == 7);
  CHECK(rig.get(Fd::CmControl_CmBypass, 1) == 0 && rig.get(Fd::CmMemPwrCtrl_GamcorMemPwrForce, 1) == 0);
  CHECK(rig.writes(g.lut_data, 1) == 257);
  const std::vector<uint64_t> data = rig.mmio.writes_to(rig.at(g.lut_data, 1));
  CHECK(data.size() == 257 && rig.take(g.data, data[128]) == p.data[0][128] && rig.take(g.data, data[256]) == p.data[0][256]);
  // Bank B registers: start, slope, end, regions, at the layout distances; the registers run B, G, R (program red, green, blue).
  CHECK(rig.take(g.start_x, rig.laid(g.start, 1, kAmdPwlBank + 2)) == p.start_x[0]);
  CHECK(rig.take(g.slope, rig.laid(g.start, 1, kAmdPwlBank + kAmdPwlStartSlope)) == p.start_slope[2]);
  const uint64_t end1 = rig.laid(g.start, 1, kAmdPwlBank + kAmdPwlEnd1 + kAmdPwlEndStride);
  const uint64_t end2 = rig.laid(g.start, 1, kAmdPwlBank + kAmdPwlEnd2 + kAmdPwlEndStride);
  if (rig.has(g.end1_x)) CHECK(rig.take(g.end1_x, end1) == p.end_x[1]);
  if (rig.has(g.end2_x)) CHECK(rig.take(g.end2_x, end2) == p.end_x[1]);
  if (rig.has(g.end2_base)) CHECK(rig.take(g.end2_base, end2) == p.end_base[1]);
  if (rig.has(g.end1_base)) CHECK(rig.take(g.end1_base, end1) == p.end_base[1]);
  const uint64_t pair1 = rig.laid(g.start, 1, kAmdPwlBank + kAmdPwlRegion + 1);
  CHECK(rig.take(g.region0_offset, pair1) == 2 && rig.take(g.region0_segments, pair1) == 1 && rig.take(g.region1_offset, pair1) == 4 &&
        rig.take(g.region1_segments, pair1) == 2);
  CHECK(rig.laid(g.start, 1, kAmdPwlBank + kAmdPwlRegion + 16) == 0 && rig.laid(g.start, 1, kAmdPwlRegion + 1) == 0);   // bank A untouched

  // In use: RAM B. The next load takes RAM A.
  rig.set(g.mode_current, 2, 1);
  rig.set(g.select_current, 1, 1);
  uint32_t bank = 9;
  CHECK(rig.color.load_pwl(AmdDisplayPwlBlock::Gamcor, 1, p, &bank) == S::Ok && bank == 0);
  CHECK(rig.take(g.region0_offset, rig.laid(g.start, 1, kAmdPwlRegion + 1)) == 2);
  CHECK(rig.color.bypass_pwl(AmdDisplayPwlBlock::Gamcor, 1) == S::Ok && rig.get(g.mode, 1) == 0);

  // The blend gamma takes RAM A from bypass; different channels go one at a time with masks 4, 2, 1.
  const AmdDisplayPwlBlockRegs& b = kAmdDisplayPwlBlocks[uint32_t(AmdDisplayPwlBlock::Blndgam)];
  p.channels_equal = false;
  rig.mmio.clear_log();
  CHECK(rig.color.program_pwl(AmdDisplayPwlBlock::Blndgam, 0, p) == S::Ok);
  CHECK(rig.get(b.select, 0) == 0 && rig.get(b.mode, 0) == 2 && rig.writes(b.lut_data) == 3 * 257);
  std::vector<uint32_t> masks;
  for (const uint64_t w : rig.mmio.writes_to(rig.at(b.lut_control))) masks.push_back(rig.take(b.color_mask, w));
  CHECK(masks.size() >= 4 && masks[masks.size() - 3] == 4 && masks[masks.size() - 2] == 2 && masks.back() == 1);
  // Per-channel registers run B, G, R: red (program channel 0) lands in the _R register, blue in _B.
  AmdDisplayPwlProgram rgb = p;
  rgb.start_x[0] = 0x100; rgb.start_x[1] = 0x200; rgb.start_x[2] = 0x300;
  rgb.end_base[0] = 0x111; rgb.end_base[2] = 0x333;
  CHECK(rig.color.program_pwl(AmdDisplayPwlBlock::Blndgam, 0, rgb) == S::Ok);
  const uint32_t rgb_bank = rig.get(b.select, 0) * kAmdPwlBank;
  CHECK(rig.take(b.start_x, rig.laid(b.start, 0, rgb_bank)) == 0x300 && rig.take(b.start_x, rig.laid(b.start, 0, rgb_bank + 1)) == 0x200 &&
        rig.take(b.start_x, rig.laid(b.start, 0, rgb_bank + 2)) == 0x100);
  if (rig.has(b.end1_base)) {
    CHECK(rig.take(b.end1_base, rig.laid(b.start, 0, rgb_bank + kAmdPwlEnd1)) == 0x333);
    CHECK(rig.take(b.end1_base, rig.laid(b.start, 0, rgb_bank + kAmdPwlEnd1 + 2 * kAmdPwlEndStride)) == 0x111);
  }
  if (rig.has(b.end2_base)) CHECK(rig.take(b.end2_base, rig.laid(b.start, 0, rgb_bank + kAmdPwlEnd2)) == 0x333);

  // The MPCC output gamma has the same shape.
  const AmdDisplayPwlBlockRegs& o = kAmdDisplayPwlBlocks[uint32_t(AmdDisplayPwlBlock::Ogam)];
  const AmdDisplayPwlProgram out = ramp_program(L::Output32x8);
  CHECK(rig.color.program_pwl(AmdDisplayPwlBlock::Ogam, 3, out) == S::Ok && rig.get(o.mode, 3) == 2 && rig.writes(o.lut_data, 3) == 257);
  CHECK(rig.take(o.region1_offset, rig.laid(o.start, 3, kAmdPwlRegion + 15)) == 248);

  // Failures: a bad instance, a bad block, a bad program, a memory that does not power up.
  CHECK(rig.color.program_pwl(AmdDisplayPwlBlock::Gamcor, 9, p) == S::MissingRegister);
  CHECK(rig.color.program_pwl(AmdDisplayPwlBlock(7), 0, p) == S::BadArgument);
  CHECK(rig.color.select_pwl(AmdDisplayPwlBlock::Gamcor, 0, 2) == S::BadArgument);
  AmdDisplayPwlProgram bad = p;
  bad.entries = 1;
  CHECK(rig.color.program_pwl(AmdDisplayPwlBlock::Gamcor, 0, bad) == S::BadArgument);
  bad = p;
  bad.region_segments[0] = 0xFF;
  CHECK(rig.color.program_pwl(AmdDisplayPwlBlock::Gamcor, 0, bad) == S::BadArgument);
  rig.set(Fd::CmMemPwrStatus_GamcorMemPwrState, 1, 2);
  CHECK(rig.color.program_pwl(AmdDisplayPwlBlock::Gamcor, 2, p) == S::Timeout);
  // Without CM low power the memory is left alone.
  Rig on(ip(3, 0, 0), false);
  on.set(Fd::CmMemPwrStatus_GamcorMemPwrState, 1, 2);
  on.set(Fd::CmMemPwrCtrl_GamcorMemPwrForce, 1, 2);
  CHECK(on.color.program_pwl(AmdDisplayPwlBlock::Gamcor, 2, p) == S::Ok && on.get(Fd::CmMemPwrCtrl_GamcorMemPwrForce, 2) == 1);
  CHECK(rig.color.power_down(AmdDisplayLutMemory::Gamcor, 1) == S::Ok && rig.get(Fd::CmMemPwrCtrl_GamcorMemPwrForce, 1) == 1);
  CHECK(rig.color.power_up(AmdDisplayLutMemory(40), 1) == S::BadArgument);
}

AmdDisplayShaperProgram ramp_shaper(L layout) {
  AmdDisplayColorCurve c;
  (void)amd_display_curve_predefined(T::Linear, D::FromLinear, layout, &c);
  AmdDisplayShaperProgram p;
  (void)amd_display_build_shaper(c, &p);
  return p;
}

void test_shaper() {
  Rig rig(ip(3, 0, 0));
  const AmdDisplayShaperBlockRegs& d = kAmdDisplayShaperBlocks[uint32_t(AmdDisplayShaperBlock::Dpp)];
  const AmdDisplayShaperProgram p = ramp_shaper(L::Standard12x16);
  CHECK(rig.color.program_shaper(AmdDisplayShaperBlock::Dpp, 0, p) == S::Ok);
  // From bypass RAM B: LUT mode 2.
  CHECK(rig.get(d.mode) == 2 && rig.get(d.write_sel) == 1 && rig.get(d.mask) == 7 && rig.writes(d.lut_data) == 3 * 194);
  const std::vector<uint64_t> data = rig.mmio.writes_to(rig.at(d.lut_data));
  CHECK(rig.take(d.data, data[3 * 176]) == p.data[0][176] && rig.take(d.data, data[3 * 176 + 2]) == p.data[2][176]);
  CHECK(rig.take(d.start_x, rig.laid(d.start, 0, kAmdShaperBank)) == p.start_x[2]);   // _B first
  CHECK(rig.take(d.end_base, rig.laid(d.start, 0, kAmdShaperBank + kAmdShaperEnd + 1)) == 0x3FFF);
  const uint64_t pair6 = rig.laid(d.start, 0, kAmdShaperBank + kAmdShaperRegion + 6);
  CHECK(rig.take(d.region0_offset, pair6) == 192 && rig.take(d.region0_segments, pair6) == 1 && rig.take(d.region1_segments, pair6) == 0);
  // RAM B in use: RAM A next.
  if (rig.has(d.mode_current)) rig.set(d.mode_current, 2);
  else rig.set(d.mode, 2);
  uint32_t bank = 9;
  CHECK(rig.color.load_shaper(AmdDisplayShaperBlock::Dpp, 0, p, &bank) == S::Ok && bank == 0);
  CHECK(rig.color.select_shaper(AmdDisplayShaperBlock::Dpp, 0, bank) == S::Ok && rig.get(d.mode) == 1);
  CHECK(rig.color.bypass_shaper(AmdDisplayShaperBlock::Dpp, 0) == S::Ok && rig.get(d.mode) == 0);
  AmdDisplayShaperProgram bad = p;
  bad.entries = 0;
  CHECK(rig.color.program_shaper(AmdDisplayShaperBlock::Dpp, 0, bad) == S::BadArgument);
  bad = p;
  bad.data[1][4] = 1u << 30;
  CHECK(rig.color.program_shaper(AmdDisplayShaperBlock::Dpp, 0, bad) == S::BadArgument);
  CHECK(rig.color.program_shaper(AmdDisplayShaperBlock(3), 0, p) == S::BadArgument);
  CHECK(rig.color.program_shaper(AmdDisplayShaperBlock::Dpp, 9, p) == S::MissingRegister);
  // DCN 3.0 has no RMCM.
  CHECK(rig.color.program_shaper(AmdDisplayShaperBlock::Rmcm, 0, p) == S::NotSupported);
}

std::vector<AmdDisplayLutColor> cube(uint32_t n, uint32_t limit) {
  std::vector<AmdDisplayLutColor> v;
  for (uint32_t b = 0; b < n; ++b)
    for (uint32_t g = 0; g < n; ++g)
      for (uint32_t r = 0; r < n; ++r) v.push_back({uint16_t(r * (limit - 1) / (n - 1)), uint16_t(g * (limit - 1) / (n - 1)), uint16_t(b * (limit - 1) / (n - 1))});
  return v;
}

void test_3dlut_dcn30() {
  Rig rig(ip(3, 0, 0));
  const AmdDisplay3dLutBlockRegs& d = kAmdDisplay3dLutBlocks[uint32_t(AmdDisplay3dLutBlock::Dpp)];
  const std::vector<AmdDisplayLutColor> entries = cube(17, 4096);
  AmdDisplay3dLut lut;
  lut.entries = ArrayView<const AmdDisplayLutColor>(entries.data(), entries.size());
  CHECK(rig.color.program_3dlut(AmdDisplay3dLutBlock::Dpp, 2, lut) == S::Ok);
  // From bypass RAM A: mode 1, size 0 (17^3).
  CHECK(rig.get(d.mode, 2) == 1 && rig.get(d.size, 2) == 0 && rig.get(d.ram_sel, 2) == 0 && rig.get(d.bit30_en, 2) == 0);
  // Four RAMs (entry i in RAM i mod 4), two entries per three writes: 615 + 3 x 614 pairs.
  const std::vector<uint64_t> data = rig.mmio.writes_to(rig.at(d.data_reg, 2));
  CHECK(data.size() == 3u * (615 + 3 * 614));
  CHECK(rig.take(d.data0, data[0]) == uint32_t(entries[0].red) << 4 && rig.take(d.data1, data[0]) == uint32_t(entries[4].red) << 4);
  CHECK(rig.take(d.data0, data[1]) == uint32_t(entries[0].green) << 4 && rig.take(d.data1, data[2]) == uint32_t(entries[4].blue) << 4);
  CHECK(rig.take(d.data0, data[3]) == uint32_t(entries[8].red) << 4);
  // The last pair of RAM 0 holds entry 4912 alone.
  CHECK(rig.take(d.data0, data[3 * 614]) == uint32_t(entries[4912].red) << 4 && rig.take(d.data1, data[3 * 614]) == 0);
  // RAM 1 starts after RAM 0.
  CHECK(rig.take(d.data0, data[3 * 615]) == uint32_t(entries[1].red) << 4);
  std::vector<uint32_t> masks;
  for (const uint64_t w : rig.mmio.writes_to(rig.at(d.rw_control, 2))) masks.push_back(rig.take(d.write_mask, w));
  CHECK(masks.size() == 5 && masks[1] == 1 && masks[2] == 2 && masks[3] == 4 && masks[4] == 8);
  CHECK(rig.mmio.writes_to(rig.at(d.index_reg, 2)).size() == 4);

  // RAM A in use: RAM B next; 10-bit through DATA_30BIT; 9^3.
  rig.set(d.mode_current, 1, 2);
  const std::vector<AmdDisplayLutColor> small = cube(9, 1024);
  lut.size = 9;
  lut.ten_bit = true;
  lut.entries = ArrayView<const AmdDisplayLutColor>(small.data(), small.size());
  rig.mmio.clear_log();
  CHECK(rig.color.program_3dlut(AmdDisplay3dLutBlock::Dpp, 2, lut) == S::Ok);
  CHECK(rig.get(d.mode, 2) == 2 && rig.get(d.size, 2) == 1 && rig.get(d.ram_sel, 2) == 1 && rig.get(d.bit30_en, 2) == 1);
  const std::vector<uint64_t> words = rig.mmio.writes_to(rig.at(d.data30_reg, 2));
  CHECK(words.size() == 729);
  const AmdDisplayLutColor& e = small[4];
  CHECK(rig.take(d.data30, words[1]) == ((uint32_t(e.red) << 20) | (uint32_t(e.green) << 10) | e.blue));
  CHECK(rig.mmio.writes_to(rig.at(d.data_reg, 2)).empty());

  // Failures.
  lut.size = 5;
  CHECK(rig.color.program_3dlut(AmdDisplay3dLutBlock::Dpp, 2, lut) == S::BadArgument);
  lut.size = 17;
  CHECK(rig.color.program_3dlut(AmdDisplay3dLutBlock::Dpp, 2, lut) == S::BadArgument);   // 729 entries for 17^3
  lut.size = 9;
  std::vector<AmdDisplayLutColor> over = small;
  over[100].green = 1024;
  lut.entries = ArrayView<const AmdDisplayLutColor>(over.data(), over.size());
  CHECK(rig.color.program_3dlut(AmdDisplay3dLutBlock::Dpp, 2, lut) == S::BadArgument);
  CHECK(rig.color.program_3dlut(AmdDisplay3dLutBlock::Rmcm, 0, lut) == S::NotSupported);
  CHECK(rig.color.select_3dlut(AmdDisplay3dLutBlock::Dpp, 2, 0, 33) == S::BadArgument);
  CHECK(rig.color.bypass_3dlut(AmdDisplay3dLutBlock::Dpp, 2) == S::Ok && rig.get(d.mode, 2) == 0);
  CHECK(rig.color.fast_load_3dlut(AmdDisplay3dLutBlock::Mcm, 0, AmdDisplay3dLutFastLoad{}) == S::NotSupported);
  CHECK(rig.color.attach_rmcm(0, 1) == S::NotSupported && rig.color.set_mcm_location(0, true) == S::NotSupported);
}

void test_matrices() {
  int32_t values[12] = {65536, 0, 0, 0, 0, 65536, 0, 0, 0, 0, 65536, 0};
  AmdDisplayColorMatrix m;
  CHECK(amd_display_matrix_from_s15_16(values, &m) == S::Ok && m.c[0] == 8192 && m.c[5] == 8192 && m.c[1] == 0);
  values[1] = -65536;
  values[3] = 4;   // 4/65536 rounds to 0.5/8192: 1 in 2.13
  CHECK(amd_display_matrix_from_s15_16(values, &m) == S::Ok && m.c[1] == -8192 && m.c[3] == 1);
  values[2] = 4 << 16;
  CHECK(amd_display_matrix_from_s15_16(values, &m) == S::BadArgument);
  values[2] = -(4 << 16);
  CHECK(amd_display_matrix_from_s15_16(values, &m) == S::Ok && m.c[2] == -32768);

  Rig rig(ip(3, 0, 0));
  const AmdDisplayMatrixBlockRegs& g = kAmdDisplayMatrixBlocks[uint32_t(AmdDisplayMatrixBlock::DppGamutRemap)];
  AmdDisplayColorMatrix custom = kAmdDisplayIdentityMatrix;
  custom.c[1] = -1;
  custom.c[11] = 0x123;
  CHECK(rig.color.program_matrix(AmdDisplayMatrixBlock::DppGamutRemap, 1, custom) == S::Ok);
  CHECK(rig.get(g.mode, 1) == 1);
  CHECK(rig.mmio.peek(rig.at(g.coef_a, 1)) == 0xFFFF2000u && rig.mmio.peek(rig.at(g.coef_a, 1) + 20) == 0x01232000u);
  CHECK(rig.map.has(g.coef_b, 1));
  {
    rig.set(rig.has(g.mode_current) ? g.mode_current : g.mode, 1, 1);
    CHECK(rig.color.program_matrix(AmdDisplayMatrixBlock::DppGamutRemap, 1, kAmdDisplayIdentityMatrix) == S::Ok);
    CHECK(rig.get(g.mode, 1) == 2 && rig.mmio.peek(rig.at(g.coef_b, 1)) == 0x2000u && rig.mmio.peek(rig.at(g.coef_b, 1) + 8) == 0x20000000u);
  }
  CHECK(rig.color.bypass_matrix(AmdDisplayMatrixBlock::DppGamutRemap, 1) == S::Ok && rig.get(g.mode, 1) == 0);
  // The MPC output CSC: coefficient format S2.13 for that OPP.
  const AmdDisplayMatrixBlockRegs& o = kAmdDisplayMatrixBlocks[uint32_t(AmdDisplayMatrixBlock::MpcOcsc)];
  CHECK(rig.has(Fd::MpcOutCscCoefFormat_MpcOcsc2CoefFormat));
  rig.set(Fd::MpcOutCscCoefFormat_MpcOcsc2CoefFormat, 1);
  CHECK(rig.color.program_matrix(AmdDisplayMatrixBlock::MpcOcsc, 2, custom) == S::Ok && rig.get(o.mode, 2) == 1);
  if (rig.has(Fd::MpcOutCscCoefFormat_MpcOcsc2CoefFormat)) CHECK(rig.get(Fd::MpcOutCscCoefFormat_MpcOcsc2CoefFormat) == 0);
  CHECK(rig.color.program_matrix(AmdDisplayMatrixBlock(20), 0, custom) == S::BadArgument);
  CHECK(rig.color.program_matrix(AmdDisplayMatrixBlock::DppGamutRemap, 9, custom) == S::MissingRegister);
  CHECK(rig.color.program_matrix(AmdDisplayMatrixBlock::RmcmGamutRemap, 0, custom) == S::NotSupported);
}

void test_dcn32() {
  Rig rig(ip(3, 2, 0));
  const AmdDisplay3dLutBlockRegs& d = kAmdDisplay3dLutBlocks[uint32_t(AmdDisplay3dLutBlock::Mcm)];
  const std::vector<AmdDisplayLutColor> entries = cube(17, 4096);
  AmdDisplay3dLut lut;
  lut.entries = ArrayView<const AmdDisplayLutColor>(entries.data(), entries.size());
  rig.set(Fd::MpccMovableCmLocationControl_MpccMovableCmLocationCntl, 1, 1);
  rig.set(Fd::MpccMcmMemPwrCtrl_MpccMcm3dlutMemPwrForce, 1, 1);
  CHECK(rig.color.program_3dlut(AmdDisplay3dLutBlock::Mcm, 1, lut) == S::Ok);
  CHECK(rig.get(d.mode, 1) == 1 && rig.get(Fd::MpccMovableCmLocationControl_MpccMovableCmLocationCntl, 1) == 0);
  CHECK(rig.get(Fd::MpccMcmMemPwrCtrl_MpccMcm3dlutMemPwrForce, 1) == 0);
  CHECK(rig.mmio.writes_to(rig.at(d.data_reg, 1)).size() == 3u * (615 + 3 * 614));
  // DCN 3.2 has no fast load: the first READ_WRITE_CONTROL write leaves the mask alone.
  CHECK(rig.take(d.write_mask, rig.mmio.writes_to(rig.at(d.rw_control, 1))[0]) == 0);
  CHECK(rig.color.set_mcm_location(1, true) == S::Ok && rig.get(Fd::MpccMovableCmLocationControl_MpccMovableCmLocationCntl, 1) == 1);

  const AmdDisplayPwlBlockRegs& m = kAmdDisplayPwlBlocks[uint32_t(AmdDisplayPwlBlock::Mcm1dlut)];
  CHECK(rig.color.program_pwl(AmdDisplayPwlBlock::Mcm1dlut, 1, ramp_program(L::Output32x8)) == S::Ok);
  CHECK(rig.get(m.mode, 1) == 2 && rig.get(m.select, 1) == 0 && rig.writes(m.lut_data, 1) == 257);
  CHECK(rig.color.program_shaper(AmdDisplayShaperBlock::Mcm, 1, ramp_shaper(L::Standard12x16)) == S::Ok);
  CHECK(rig.get(kAmdDisplayShaperBlocks[uint32_t(AmdDisplayShaperBlock::Mcm)].mode, 1) == 2);
  CHECK(rig.color.init_mpc_memory_low_power(2) == S::Ok);
  CHECK(rig.get(Fd::MpccMcmMemPwrCtrl_MpccMcmShaperMemLowPwrMode, 2) == 3 && rig.get(Fd::MpccMcmMemPwrCtrl_MpccMcm3dlutMemLowPwrMode, 2) == 3 &&
        rig.get(Fd::MpccMcmMemPwrCtrl_MpccMcm1dlutMemLowPwrMode, 2) == 3);
  CHECK(rig.color.power_down(AmdDisplayLutMemory::McmShaper, 1) == S::Ok && rig.get(Fd::MpccMcmMemPwrCtrl_MpccMcmShaperMemPwrForce, 1) == 1);
  CHECK(rig.color.fast_load_3dlut(AmdDisplay3dLutBlock::Mcm, 1, AmdDisplay3dLutFastLoad{}) == S::NotSupported);
}

void test_dcn401() {
  Rig rig(ip(4, 1, 0));
  const AmdDisplay3dLutBlockRegs& d = kAmdDisplay3dLutBlocks[uint32_t(AmdDisplay3dLutBlock::Mcm)];
  // A host load first enables all four RAMs.
  const std::vector<AmdDisplayLutColor> entries = cube(9, 4096);
  AmdDisplay3dLut lut;
  lut.size = 9;
  lut.entries = ArrayView<const AmdDisplayLutColor>(entries.data(), entries.size());
  CHECK(rig.color.program_3dlut(AmdDisplay3dLutBlock::Mcm, 0, lut) == S::Ok);
  const std::vector<uint64_t> rw = rig.mmio.writes_to(rig.at(d.rw_control));
  CHECK(rw.size() == 5 && rig.take(d.write_mask, rw[0]) == 0xF && rig.take(d.write_mask, rw[4]) == 8);
  CHECK(rig.get(d.size) == 1 && rig.get(d.mode) == 1);

  AmdDisplay3dLutFastLoad fl;
  fl.hubp = 2;
  fl.address = 0x0000123456789A00ull;
  fl.refcyc_per_group = 77;
  fl.mode = AmdDisplay3dLutFlMode::Transform;
  fl.format = AmdDisplay3dLutFlFormat::Fp1510;
  fl.bias = 0x10;
  fl.scale = 0x3C00;
  fl.width = 4916;
  fl.simple_linear = true;
  CHECK(rig.color.fast_load_3dlut(AmdDisplay3dLutBlock::Mcm, 3, fl) == S::Ok);
  CHECK(rig.get(d.fl_select, 3) == 2 && rig.get(d.mode, 3) == 1 && rig.get(d.size, 3) == 0 && rig.get(d.write_mask, 3) == 0xF);
  CHECK(rig.get(Fd::Hubp3dlutAddressHigh_Hubp3dlutAddressHigh, 2) == 0x1234 && rig.get(Fd::Hubp3dlutAddressLow_Hubp3dlutAddressLow, 2) == 0x56789A00u);
  CHECK(rig.get(Fd::Hubp3dlutDlgParam_RefcycPer3dlutGroup, 2) == 77 && rig.get(Fd::Hubp3dlutFlConfig_HubpN3dlutFlMode, 2) == 3 &&
        rig.get(Fd::Hubp3dlutFlConfig_HubpN3dlutFlFormat, 2) == 2);
  CHECK(rig.get(Fd::Hubp3dlutFlBiasScale_HubpN3dlutFlBias, 2) == 0x10 && rig.get(Fd::Hubp3dlutFlBiasScale_HubpN3dlutFlScale, 2) == 0x3C00);
  CHECK(rig.get(Fd::Hubp3dlutControl_Hubp3dlutWidth, 2) == 4916 && rig.get(Fd::Hubp3dlutControl_Hubp3dlutAddressingMode, 2) == 1 &&
        rig.get(Fd::Hubp3dlutControl_Hubp3dlutEnable, 2) == 1);
  // The enable comes last.
  const std::vector<uint64_t> control = rig.mmio.writes_to(rig.at(R::Hubp3dlutControl, 2));
  CHECK(control.size() == 2 && rig.take(Fd::Hubp3dlutControl_Hubp3dlutEnable, control[0]) == 0);
  AmdDisplay3dLutFastLoadStatus st{};
  CHECK(rig.color.fast_load_status(AmdDisplay3dLutBlock::Mcm, 3, 2, &st) == S::Ok && !st.done && !st.hubp_done);
  rig.set(Fd::Hubp3dlutControl_Hubp3dlutDone, 1, 2);
  rig.set(d.fl_done, 1, 3);
  rig.set(d.fl_hard_underflow, 1, 3);
  CHECK(rig.color.fast_load_status(AmdDisplay3dLutBlock::Mcm, 3, 2, &st) == S::Ok && st.done && st.hubp_done && st.hard_underflow &&
        !st.soft_underflow);
  CHECK(rig.color.disable_fast_load(AmdDisplay3dLutBlock::Mcm, 3, 2) == S::Ok);
  CHECK(rig.get(d.fl_select, 3) == 0xF && rig.get(Fd::Hubp3dlutControl_Hubp3dlutEnable, 2) == 0 &&
        rig.get(Fd::Hubp3dlutFlConfig_HubpN3dlutFlMode, 2) == 0);
  // Failures.
  AmdDisplay3dLutFastLoad bad = fl;
  bad.width = 20;
  CHECK(rig.color.fast_load_3dlut(AmdDisplay3dLutBlock::Mcm, 3, bad) == S::BadArgument);
  bad = fl;
  bad.address = 1ull << 50;
  CHECK(rig.color.fast_load_3dlut(AmdDisplay3dLutBlock::Mcm, 3, bad) == S::BadArgument);
  bad = fl;
  bad.size = 33;   // the MCM has no 33^3
  CHECK(rig.color.fast_load_3dlut(AmdDisplay3dLutBlock::Mcm, 3, bad) == S::BadArgument);
  bad = fl;
  bad.mode = AmdDisplay3dLutFlMode::Disable;
  CHECK(rig.color.fast_load_3dlut(AmdDisplay3dLutBlock::Mcm, 3, bad) == S::BadArgument);
  CHECK(rig.color.fast_load_3dlut(AmdDisplay3dLutBlock::Dpp, 3, fl) == S::NotSupported);
  bad = fl;
  bad.hubp = 7;
  CHECK(rig.color.fast_load_3dlut(AmdDisplay3dLutBlock::Mcm, 3, bad) == S::MissingRegister);
}

void test_dcn60() {
  Rig rig(ip(6, 0, 0));
  // RMCM attach: release, then connect.
  CHECK(rig.color.attach_rmcm(1, 2) == S::Ok && rig.get(Fd::RmcmCntl_MpcRmcmCntl, 1) == 2);
  std::vector<uint32_t> cntl;
  for (const uint64_t w : rig.mmio.writes_to(rig.at(R::RmcmCntl, 1))) cntl.push_back(rig.take(Fd::RmcmCntl_MpcRmcmCntl, w));
  CHECK(cntl.size() == 2 && cntl[0] == 0xF && cntl[1] == 2);
  CHECK(rig.color.attach_rmcm(1, 0xF) == S::BadArgument);
  CHECK(rig.color.detach_rmcm(1) == S::Ok && rig.get(Fd::RmcmCntl_MpcRmcmCntl, 1) == 0xF);
  CHECK(rig.color.attach_rmcm(5, 0) == S::MissingRegister);

  // RMCM fast load of a 33^3 LUT.
  const AmdDisplay3dLutBlockRegs& d = kAmdDisplay3dLutBlocks[uint32_t(AmdDisplay3dLutBlock::Rmcm)];
  // The DCN 6.0 sources give the fast-load configuration of HUBP 0 only (status file gap): another HUBP has no register.
  AmdDisplay3dLutFastLoad fl;
  fl.hubp = 1;
  fl.address = 0x8000;
  rig.mmio.clear_log();
  CHECK(rig.color.fast_load_3dlut(AmdDisplay3dLutBlock::Rmcm, 0, fl) == S::MissingRegister);
  CHECK(rig.mmio.writes().empty());   // refused before the first write
  fl.hubp = 0;
  fl.size = 33;
  fl.width = 33;
  fl.red_in_low_slice = false;
  CHECK(rig.color.fast_load_3dlut(AmdDisplay3dLutBlock::Rmcm, 0, fl) == S::Ok);
  CHECK(rig.get(d.size) == 2 && rig.get(d.mode) == 1 && rig.get(d.fl_select) == 0);
  CHECK(rig.get(Fd::Hubp3dlutControl_Hubp3dlutCrossbarSelR, 0) == 2 && rig.get(Fd::Hubp3dlutControl_Hubp3dlutCrossbarSelB, 0) == 0 &&
        rig.get(Fd::Hubp3dlutControl_Hubp3dlutCrossbarSelG, 0) == 1);
  CHECK(rig.color.select_3dlut(AmdDisplay3dLutBlock::Rmcm, 0, 1, 33) == S::Ok && rig.get(d.mode) == 2 && rig.get(d.size) == 2);
  CHECK(rig.color.select_3dlut(AmdDisplay3dLutBlock::Mcm, 0, 0, 33) == S::BadArgument);
  // Host loads into the RMCM are refused.
  const std::vector<AmdDisplayLutColor> entries = cube(9, 4096);
  AmdDisplay3dLut lut;
  lut.size = 9;
  lut.entries = ArrayView<const AmdDisplayLutColor>(entries.data(), entries.size());
  CHECK(rig.color.load_3dlut(AmdDisplay3dLutBlock::Rmcm, 0, lut, nullptr) == S::NotSupported);

  // DCN 6.0 memory power: FORCE = 0 and DIS = 1, then STATE = 0 within 100 us.
  CHECK(rig.has(Fd::CmMemPwrCtrl_GamcorMemPwrForce) && rig.has(Fd::CmMemPwrCtrl_GamcorMemPwrDis));
  {
    rig.set(Fd::CmMemPwrCtrl_GamcorMemPwrForce, 1, 0);
    CHECK(rig.color.power_up(AmdDisplayLutMemory::Gamcor, 0) == S::Ok);
    CHECK(rig.get(Fd::CmMemPwrCtrl_GamcorMemPwrForce) == 0);
    if (rig.has(Fd::CmMemPwrCtrl_GamcorMemPwrDis)) CHECK(rig.get(Fd::CmMemPwrCtrl_GamcorMemPwrDis) == 1);
    rig.set(Fd::CmMemPwrStatus_GamcorMemPwrState, 2, 0);
    const uint64_t before = rig.time.now_us();
    CHECK(rig.color.power_up(AmdDisplayLutMemory::Gamcor, 0) == S::Timeout);
    CHECK(rig.time.now_us() - before >= 100);
  }
  // GAMCOR from bypass: RAM B.
  AmdDisplayColorCurve c;
  CHECK(amd_display_curve_predefined(T::Pq, D::ToLinear, L::Degamma9, &c) == S::Ok);
  AmdDisplayPwlProgram p;
  CHECK(amd_display_build_pwl(c, AmdDisplayPwlEndSlope::Zero, &p) == S::Ok);
  const AmdDisplayPwlBlockRegs& g = kAmdDisplayPwlBlocks[uint32_t(AmdDisplayPwlBlock::Gamcor)];
  CHECK(rig.color.program_pwl(AmdDisplayPwlBlock::Gamcor, 1, p) == S::Ok && rig.get(g.select, 1) == 1);
  // RMCM gamut remap and shaper.
  CHECK(rig.color.program_matrix(AmdDisplayMatrixBlock::RmcmGamutRemap, 1, kAmdDisplayIdentityMatrix) == S::Ok);
  CHECK(rig.get(kAmdDisplayMatrixBlocks[uint32_t(AmdDisplayMatrixBlock::RmcmGamutRemap)].mode, 1) == 1);
  CHECK(rig.color.program_shaper(AmdDisplayShaperBlock::Rmcm, 1, ramp_shaper(L::Output32x8)) == S::Ok);
  CHECK(rig.get(kAmdDisplayShaperBlocks[uint32_t(AmdDisplayShaperBlock::Rmcm)].mode, 1) == 2);
}

void test_older() {
  // DCN 1.0 and 2.0 have neither the DCN 3 GAMCOR nor fast load.
  Rig r1(ip(1, 0, 0));
  const AmdDisplayPwlProgram p = ramp_program(L::Degamma9);
  CHECK(r1.color.program_pwl(AmdDisplayPwlBlock::Gamcor, 0, p) == S::NotSupported);
  CHECK(r1.color.program_pwl(AmdDisplayPwlBlock::Mcm1dlut, 0, p) == S::NotSupported);
  Rig r2(ip(2, 0, 0));
  CHECK(r2.color.program_pwl(AmdDisplayPwlBlock::Gamcor, 0, p) == S::NotSupported);
  CHECK(r2.color.attach_rmcm(0, 0) == S::NotSupported);
}

}  // namespace

int main() {
  test_custom_float();
  test_layouts();
  test_curves();
  test_from_lut();
  test_build();
  test_pwl_dcn30();
  test_shaper();
  test_3dlut_dcn30();
  test_matrices();
  test_dcn32();
  test_dcn401();
  test_dcn60();
  test_older();
  if (g_failed != 0) {
    printf("AmdDisplayColorTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdDisplayColorTest: all passed\n");
  return 0;
}
