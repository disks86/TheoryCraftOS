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

// DCN 1.0 and 2.x colour management (DisplayCore.md 11.2): the signed custom float, the base-and-delta curve form, the DGAM, RGAM, DCN 2
// blend gamma and MPCC output gamma RAM loads against register models of DCN 1.0, 2.0 and 2.1 (bank choice, write select, every bank
// register at the companions' dword offsets, the data order, memory power and its timeout, refusals that write nothing), the built-in
// curves, the DCN 1.0 bias and scale, and the DCN 1.0 matrices (input CSC with COMA, output CSC with COMB and modes 4/5).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayColor.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayLegacyColor.hpp"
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
using B = AmdDisplayLegacyPwlBlock;

constexpr uint64_t kOne = kAmdColorOne;
constexpr uint64_t kSeg2 = 0x34C0;   // SEG2 base of DCN 1.0 to 3.1.x (DisplayCore.Registers* header)

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  AmdDisplayRegisterMap map;
  AmdDisplayLegacyColor legacy;
  AmdDisplayColor color;
  explicit Rig(AmdDisplayIdentity id)
      : map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), legacy(map, time), color(map, time, id.version, true) {}
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint64_t at(Fd f, uint32_t instance = 0) const { return at(kAmdDisplayFieldRegister[uint32_t(f)], instance); }
  bool has(Fd f) const { return uint32_t(f) < kAmdDisplayFieldCount && map.has_field(f); }
  uint32_t place(Fd f, uint32_t v) const { return map.field(f).place(v); }
  uint32_t take(Fd f, uint64_t raw) const { return map.field(f).take(uint32_t(raw)); }
  uint32_t get(Fd f, uint32_t instance = 0) const { return take(f, mmio.peek(at(f, instance))); }
  void set(Fd f, uint32_t v, uint32_t instance = 0) { mmio.poke_bits(at(f, instance), place(f, v), map.field(f).mask()); }
  uint64_t laid(R anchor, uint32_t instance, uint32_t dwords) const { return mmio.peek(at(anchor, instance) + dwords * 4ull); }
};

uint64_t byte(uint64_t dword) { return (kSeg2 + dword) * 4; }

AmdDisplayLegacyPwlProgram build(T transfer, D direction, L layout, AmdDisplayPwlEndSlope slope = AmdDisplayPwlEndSlope::Zero) {
  AmdDisplayColorCurve curve;
  AmdDisplayLegacyPwlProgram program;
  const bool ok = amd_display_curve_predefined(transfer, direction, layout, &curve) == S::Ok &&
                  amd_display_build_legacy_pwl(curve, slope, &program) == S::Ok;
  CHECK(ok);
  return program;
}

// --------------------------------------------------------------------------------------------------------------- the curve form

void test_signed_float() {
  uint32_t v = 0;
  CHECK(amd_display_custom_float_signed(int64_t(kOne), 6, 12, &v) && v == (31u << 12));
  CHECK(amd_display_custom_float_signed(-int64_t(kOne), 6, 12, &v) && v == ((1u << 18) | (31u << 12)));
  CHECK(amd_display_custom_float_signed(-int64_t(kOne + kOne / 2), 6, 12, &v) && v == ((1u << 18) | (31u << 12) | 0x800));
  CHECK(amd_display_custom_float_signed(0, 6, 12, &v) && v == 0);
  // A negative value below the smallest normal is a plain zero, without the sign.
  CHECK(amd_display_custom_float_signed(-int64_t(kOne >> 31), 6, 12, &v) && v == 0);
  CHECK(!amd_display_custom_float_signed(-(int64_t(kOne) << 9), 4, 12, &v));   // 2^9 needs a biased exponent of 16 with 4 bits
  CHECK(kAmdLegacyPwlPointBits == 19);
}

void test_build() {
  // Linear on the degamma layout: base = x, delta = the step to the next point.
  AmdDisplayColorCurve linear;
  CHECK(amd_display_curve_predefined(T::Linear, D::ToLinear, L::Degamma9, &linear) == S::Ok);
  AmdDisplayLegacyPwlProgram p;
  CHECK(amd_display_build_legacy_pwl(linear, AmdDisplayPwlEndSlope::Zero, &p) == S::Ok);
  CHECK(p.points == 256 && p.regions == 9 && p.layout == L::Degamma9);
  uint32_t v = 0;
  CHECK(amd_display_custom_float(kOne >> 9, 0, 6, 12, &v) && p.base[0][0] == v && p.delta[0][0] == v);   // 2^-9, then 2^-8 - 2^-9
  CHECK(amd_display_custom_float(kOne >> 8, 0, 6, 12, &v) && p.base[2][1] == v);
  // The last delta reaches the end value (1.0 at x = 1.0): the last point is 1 - 2^-8, its delta 2^-8.
  CHECK(amd_display_custom_float(kOne >> 8, 0, 6, 12, &v) && p.delta[1][255] == v);
  CHECK(p.end_base[0] == (31u << 10) && p.end_slope[0] == 0 && p.end_x[0] == (31u << 10));   // end y 1.0 and x 2^0 in 6+10 bits
  CHECK(p.start_x[0] == ((31u - 9u) << 12) && p.start_slope[0] == (31u << 12));                 // x0 = 2^-9, y0 / x0 = 1
  CHECK(p.region_offset[1] == 1 && p.region_segments[1] == 0 && p.region_offset[8] == 128 && p.region_segments[8] == 7);
  CHECK(p.region_offset[9] == 0 && p.region_segments[9] == 0);
  // A falling curve has negative deltas, with the sign bit.
  AmdDisplayColorCurve falling = linear;
  for (uint32_t i = 0; i <= 256; ++i) falling.y[0][i] = kOne - linear.y[0][i] / 2;
  CHECK(amd_display_build_legacy_pwl(falling, AmdDisplayPwlEndSlope::Zero, &p) == S::Ok);
  CHECK((p.delta[0][10] & (1u << 18)) != 0 && (p.base[0][10] & (1u << 18)) == 0 && (p.delta[1][10] & (1u << 18)) == 0);
  // PQ end slope on the wide layout; a curve whose point count does not match its layout is refused.
  const AmdDisplayLegacyPwlProgram pq = build(T::Pq, D::FromLinear, L::Output32x8, AmdDisplayPwlEndSlope::Pq);
  CHECK(pq.points == 256 && pq.regions == 32);
  AmdDisplayColorCurve bad = linear;
  bad.points = 100;
  CHECK(amd_display_build_legacy_pwl(bad, AmdDisplayPwlEndSlope::Zero, &p) == S::BadArgument);
  bad.points = 256;
  bad.layout = L::Count;
  CHECK(amd_display_build_legacy_pwl(bad, AmdDisplayPwlEndSlope::Zero, &p) == S::BadArgument);
}

// --------------------------------------------------------------------------------------------------------------- DCN 1.0

void test_dgam_dcn10() {
  Rig rig(ip(1, 0, 0));
  CHECK(rig.legacy.supported(B::Dgam) && rig.legacy.supported(B::Rgam) && !rig.legacy.supported(B::Blndgam) && !rig.legacy.supported(B::Ogam));
  // The companion's places: CM1_CM_DGAM_RAMA_START_CNTL_B at 0x0CC5 + 0x11B.
  CHECK(rig.at(R::DgamStartCntl, 1) == byte(0x0CC5 + 0x11B) && rig.at(R::DgamLutData, 1) == byte(0x0CC3 + 0x11B));
  const AmdDisplayLegacyPwlProgram p = build(T::Srgb, D::ToLinear, L::Degamma9);
  rig.set(Fd::IgamLutRwControl_CmIgamLutHostEn, 1, 1);
  rig.set(Fd::CmControl_CmBypassEn, 1, 1);
  rig.set(Fd::IgamLutRwControl_CmIgamDgamConfigStatus, 9, 1);   // RAM A in use
  rig.mmio.clear_log();
  CHECK(rig.legacy.program(B::Dgam, 1, p) == S::Ok);
  CHECK(rig.get(Fd::DgamControl_CmDgamLutMode, 1) == 4);   // RAM B
  CHECK(rig.get(Fd::DgamLutWriteEnMask_CmDgamLutWriteSel, 1) == 1 && rig.get(Fd::DgamLutWriteEnMask_CmDgamLutWriteEnMask, 1) == 7);
  CHECK(rig.get(Fd::IgamLutRwControl_CmIgamLutHostEn, 1) == 0 && rig.get(Fd::CmControl_CmBypassEn, 1) == 0);
  CHECK(rig.get(Fd::DgamLutIndex_CmDgamLutIndex, 1) == 0);
  // Bank B: CM_DGAM_RAMB_START_CNTL_B/G/R at 0x0CD9..0x0CDB, SLOPE at 0x0CDC.., END_CNTL1/2_R at 0x0CE3/0x0CE4, REGION_0_1 at 0x0CE5.
  const uint64_t inst = 0x11B;
  CHECK(rig.mmio.peek(byte(0x0CDB + inst)) == p.start_x[0]);   // red
  CHECK(rig.mmio.peek(byte(0x0CD9 + inst)) == p.start_x[2]);   // blue
  CHECK(rig.mmio.peek(byte(0x0CDE + inst)) == p.start_slope[0]);
  CHECK(rig.mmio.peek(byte(0x0CE3 + inst)) == p.end_x[0]);
  CHECK(rig.mmio.peek(byte(0x0CE4 + inst)) == (p.end_slope[0] | (p.end_base[0] << 16)));
  CHECK(rig.mmio.peek(byte(0x0CE5 + inst)) == (uint64_t(p.region_offset[0]) | (uint64_t(p.region_segments[0]) << 12) |
                                               (uint64_t(p.region_offset[1]) << 16) | (uint64_t(p.region_segments[1]) << 28)));
  // REGION_14_15 at 0x0CEC is the last pair: 0, since the degamma layout has 9 regions; bank A untouched.
  CHECK(rig.mmio.writes_to(byte(0x0CEC + inst)).size() == 1 && rig.mmio.peek(byte(0x0CEC + inst)) == 0);
  CHECK(rig.mmio.writes_to(byte(0x0CC5 + inst)).empty() && rig.mmio.writes_to(byte(0x0CD1 + inst)).empty());
  // The points: red, green, blue base, then their deltas.
  const std::vector<uint64_t> data = rig.mmio.writes_to(rig.at(R::DgamLutData, 1));
  CHECK(data.size() == 6u * 256u);
  if (data.size() == 6u * 256u) {
    CHECK(data[0] == p.base[0][0] && data[1] == p.base[1][0] && data[2] == p.base[2][0] && data[3] == p.delta[0][0] &&
          data[5] == p.delta[2][0] && data[6 * 200 + 4] == p.delta[1][200]);
  }
  // The index is reset before the data, the bank registers before the mode switch.
  CHECK(rig.mmio.wrote_in_order({{rig.at(R::DgamLutIndex, 1), 0}, {byte(0x0CE5 + inst), rig.mmio.peek(byte(0x0CE5 + inst))},
                                 {rig.at(R::DgamLutData, 1), p.base[0][0]}, {rig.at(R::DgamControl, 1), 4}}));

  // RAM B in use: A next; neither: B.
  rig.set(Fd::IgamLutRwControl_CmIgamDgamConfigStatus, 10, 1);
  CHECK(rig.legacy.program(B::Dgam, 1, p) == S::Ok && rig.get(Fd::DgamControl_CmDgamLutMode, 1) == 3);
  CHECK(rig.mmio.peek(byte(0x0CC7 + inst)) == p.start_x[0]);
  rig.set(Fd::IgamLutRwControl_CmIgamDgamConfigStatus, 0, 1);
  uint32_t bank = 9;
  CHECK(rig.legacy.load(B::Dgam, 1, p, &bank) == S::Ok && bank == 1);
  bool ram = true;
  CHECK(rig.legacy.bank_in_use(B::Dgam, 1, &ram, &bank) == S::Ok && !ram);

  // Built-in curves.
  CHECK(rig.legacy.set_builtin(B::Dgam, 0, AmdDisplayBuiltinCurve::Srgb) == S::Ok && rig.get(Fd::DgamControl_CmDgamLutMode, 0) == 1);
  CHECK(rig.legacy.set_builtin(B::Dgam, 0, AmdDisplayBuiltinCurve::Xvycc) == S::Ok && rig.get(Fd::DgamControl_CmDgamLutMode, 0) == 2);
  CHECK(rig.legacy.set_builtin(B::Dgam, 0, AmdDisplayBuiltinCurve::Bypass) == S::Ok && rig.get(Fd::DgamControl_CmDgamLutMode, 0) == 0);
  CHECK(rig.legacy.set_builtin(B::Dgam, 0, AmdDisplayBuiltinCurve(3)) == S::BadArgument);
  CHECK(rig.legacy.set_builtin(B::Dgam, 7, AmdDisplayBuiltinCurve::Srgb) == S::MissingRegister);

  // Refusals that write nothing: 32 regions do not fit the 16 of DGAM; too few points; a value wider than its field; a bad instance.
  const AmdDisplayLegacyPwlProgram wide = build(T::Pq, D::FromLinear, L::Output32x8);
  rig.mmio.clear_log();
  CHECK(rig.legacy.load(B::Dgam, 0, wide, &bank) == S::BadArgument);
  AmdDisplayLegacyPwlProgram broken = p;
  broken.points = 1;
  CHECK(rig.legacy.load(B::Dgam, 0, broken, &bank) == S::BadArgument);
  broken = p;
  broken.delta[1][17] = 1u << 19;
  CHECK(rig.legacy.load(B::Dgam, 0, broken, &bank) == S::BadArgument);
  broken = p;
  broken.end_base[2] = 1u << 16;
  CHECK(rig.legacy.load(B::Dgam, 0, broken, &bank) == S::BadArgument);
  broken = p;
  broken.region_offset[20] = 4;
  CHECK(rig.legacy.load(B::Dgam, 0, broken, &bank) == S::BadArgument);
  CHECK(rig.legacy.load(B::Dgam, 4, p, &bank) == S::MissingRegister);
  CHECK(rig.legacy.load(B::Count, 0, p, &bank) == S::BadArgument && rig.legacy.select(B::Dgam, 0, 2) == S::BadArgument);
  CHECK(rig.mmio.write_count() == 0);

  // The shared memory does not power up: Timeout before any LUT write.
  rig.set(Fd::CmMemPwrStatus_SharedMemPwrState, 1, 2);
  rig.set(Fd::CmMemPwrCtrl_SharedMemPwrForce, 3, 2);
  rig.mmio.clear_log();
  CHECK(rig.legacy.load(B::Dgam, 2, p, &bank) == S::Timeout);
  CHECK(rig.get(Fd::CmMemPwrCtrl_SharedMemPwrForce, 2) == 0 && rig.mmio.writes_to(rig.at(R::DgamLutData, 2)).empty());
}

void test_rgam_dcn10() {
  Rig rig(ip(1, 0, 0));
  CHECK(rig.at(R::RgamStartCntl, 0) == byte(0x0CF1));
  const AmdDisplayLegacyPwlProgram p = build(T::Srgb, D::FromLinear, L::Standard12x16);
  CHECK(p.regions == 13);
  rig.set(Fd::RgamControl_CmRgamLutMode, 3, 0);   // RAM A programmed: B next
  rig.set(Fd::CmMemPwrCtrl_RgamMemPwrForce, 1, 0);
  CHECK(rig.legacy.program(B::Rgam, 0, p) == S::Ok);
  CHECK(rig.get(Fd::RgamControl_CmRgamLutMode, 0) == 4 && rig.get(Fd::RgamLutWriteEnMask_CmRgamLutWriteSel, 0) == 1);
  CHECK(rig.get(Fd::CmMemPwrCtrl_RgamMemPwrForce, 0) == 0);
  // Bank B: RAMB_START_CNTL_R at 0x0D10, END_CNTL2_G at 0x0D17, REGION_12_13 at 0x0D1A + 6, REGION_32_33 at 0x0D2A (written 0).
  CHECK(rig.mmio.peek(byte(0x0D10)) == p.start_x[0] && rig.mmio.peek(byte(0x0D17)) == (p.end_slope[1] | (p.end_base[1] << 16)));
  CHECK(rig.mmio.peek(byte(0x0D1A + 6)) == (uint64_t(p.region_offset[12]) | (uint64_t(p.region_segments[12]) << 12)));
  CHECK(rig.mmio.writes_to(byte(0x0D2A)).size() == 1 && rig.mmio.peek(byte(0x0D2A)) == 0);
  CHECK(rig.mmio.writes_to(rig.at(R::RgamLutData, 0)).size() == 6u * p.points);
  // From RAM B or a built-in curve: A.
  CHECK(rig.legacy.program(B::Rgam, 0, p) == S::Ok && rig.get(Fd::RgamControl_CmRgamLutMode, 0) == 3);
  CHECK(rig.mmio.peek(byte(0x0CF3)) == p.start_x[0]);
  CHECK(rig.legacy.set_builtin(B::Rgam, 0, AmdDisplayBuiltinCurve::Srgb) == S::Ok && rig.get(Fd::RgamControl_CmRgamLutMode, 0) == 1);
  uint32_t bank = 0;
  CHECK(rig.legacy.load(B::Rgam, 0, p, &bank) == S::Ok && bank == 0);
  // The 32-region PQ curve fits the 34 regions of the regamma.
  const AmdDisplayLegacyPwlProgram pq = build(T::Pq, D::FromLinear, L::Output32x8, AmdDisplayPwlEndSlope::Pq);
  CHECK(rig.legacy.program(B::Rgam, 3, pq) == S::Ok && rig.get(Fd::RgamControl_CmRgamLutMode, 3) == 3);
  CHECK(rig.mmio.peek(rig.at(R::RgamStartCntl, 3) + (12 + 15) * 4) ==
        (uint64_t(pq.region_offset[30]) | (uint64_t(pq.region_segments[30]) << 12) | (uint64_t(pq.region_offset[31]) << 16) |
         (uint64_t(pq.region_segments[31]) << 28)));
}

void test_bias_and_matrices_dcn10() {
  Rig rig(ip(1, 0, 0));
  const uint16_t bias[3] = {0x0100, 0x0200, 0x0300};
  const uint16_t scale[3] = {0x2000, 0x2001, 0x2002};
  CHECK(rig.legacy.set_bias_and_scale(2, bias, scale) == S::Ok);
  CHECK(rig.mmio.peek(byte(0x0CBE + 2 * 0x11B)) == 0x20000100u && rig.mmio.peek(byte(0x0CC0 + 2 * 0x11B)) == 0x20020300u);
  CHECK(rig.legacy.set_bias_and_scale(4, bias, scale) == S::MissingRegister);

  // Input CSC: set A CM_ICSC (0x0CAA), set B CM_COMA (0x0C93), modes 1 and 2.
  AmdDisplayColorMatrix m = kAmdDisplayIdentityMatrix;
  m.c[3] = -16;
  CHECK(rig.color.program_matrix(AmdDisplayMatrixBlock::DppIcsc, 0, m) == S::Ok && rig.get(Fd::DppIcscMode_CmIcscMode, 0) == 1);
  CHECK(rig.mmio.peek(byte(0x0CAA)) == 0x2000u && rig.mmio.peek(byte(0x0CAB)) == 0xFFF00000u);
  CHECK(rig.color.program_matrix(AmdDisplayMatrixBlock::DppIcsc, 0, m) == S::Ok && rig.get(Fd::DppIcscMode_CmIcscMode, 0) == 2);
  CHECK(rig.mmio.peek(byte(0x0C93)) == 0x2000u && rig.mmio.peek(byte(0x0C98)) == 0x2000u);
  // Output CSC: set A CM_OCSC (0x0CB8, mode 4), set B CM_COMB (0x0C99, mode 5), back to A after B.
  rig.set(Fd::CmControl_CmBypassEn, 1, 1);
  CHECK(rig.color.program_matrix(AmdDisplayMatrixBlock::DppOcsc, 1, m) == S::Ok && rig.get(Fd::DppOcscMode_CmOcscMode, 1) == 4);
  CHECK(rig.mmio.peek(byte(0x0CB8 + 0x11B)) == 0x2000u && rig.get(Fd::CmControl_CmBypassEn, 1) == 0);
  CHECK(rig.color.program_matrix(AmdDisplayMatrixBlock::DppOcsc, 1, kAmdDisplayIdentityMatrix) == S::Ok &&
        rig.get(Fd::DppOcscMode_CmOcscMode, 1) == 5);
  CHECK(rig.mmio.peek(byte(0x0C99 + 0x11B)) == 0x2000u && rig.mmio.peek(byte(0x0C9E + 0x11B)) == 0x2000u);
  CHECK(rig.color.program_matrix(AmdDisplayMatrixBlock::DppOcsc, 1, m) == S::Ok && rig.get(Fd::DppOcscMode_CmOcscMode, 1) == 4);
  CHECK(rig.color.bypass_matrix(AmdDisplayMatrixBlock::DppOcsc, 1) == S::Ok && rig.get(Fd::DppOcscMode_CmOcscMode, 1) == 0);
  // DCN 1.0's gamut remap has one set.
  CHECK(rig.color.program_matrix(AmdDisplayMatrixBlock::DppGamutRemap, 0, m) == S::Ok);
  CHECK(rig.color.program_matrix(AmdDisplayMatrixBlock::DppGamutRemap, 0, m) == S::Ok && rig.mmio.peek(byte(0x0CB1)) == 0x2000u);
  // DCN 2.0 has no CM_OCSC and no bias and scale registers.
  Rig r2(ip(2, 0, 0));
  CHECK(r2.color.program_matrix(AmdDisplayMatrixBlock::DppOcsc, 0, m) == S::NotSupported);
  CHECK(r2.legacy.set_bias_and_scale(0, bias, scale) == S::NotSupported);
}

// --------------------------------------------------------------------------------------------------------------- DCN 2.x

void test_dcn20() {
  Rig rig(ip(2, 0, 0));
  CHECK(rig.legacy.supported(B::Dgam) && !rig.legacy.supported(B::Rgam) && rig.legacy.supported(B::Blndgam) && rig.legacy.supported(B::Ogam));
  const AmdDisplayLegacyPwlProgram de = build(T::Srgb, D::ToLinear, L::Degamma9);
  const AmdDisplayLegacyPwlProgram out = build(T::Srgb, D::FromLinear, L::Standard12x16);
  // DGAM: CM_DGAM_CONFIG_STATUS 3 = A in use, so B; the base-only mode is cleared.
  rig.set(Fd::DgamLutWriteEnMask_CmDgamConfigStatus, 3, 4);
  rig.set(Fd::DgamLutWriteEnMask_CmDgamWriteLutBaseOnly, 1, 4);
  rig.set(Fd::CmControl_CmBypass, 1, 4);
  CHECK(rig.legacy.program(B::Dgam, 4, de) == S::Ok && rig.get(Fd::DgamControl_CmDgamLutMode, 4) == 4);
  CHECK(rig.get(Fd::DgamLutWriteEnMask_CmDgamWriteLutBaseOnly, 4) == 0 && rig.get(Fd::CmControl_CmBypass, 4) == 0);
  // CM4 is at 0x3625 (CM_CONTROL); its DGAM RAMB START_CNTL_B at 0x3646 + 20.
  CHECK(rig.at(R::DgamStartCntl, 4) == byte(0x3646) && rig.mmio.peek(byte(0x3646 + 20 + 2)) == de.start_x[0]);
  rig.set(Fd::DgamLutWriteEnMask_CmDgamConfigStatus, 4, 4);
  CHECK(rig.legacy.program(B::Dgam, 4, de) == S::Ok && rig.get(Fd::DgamControl_CmDgamLutMode, 4) == 3);

  // Blend gamma: CONFIG_STATUS 1 = A in use, so B (mode 2); 2: A (mode 1); bypass: B.
  rig.set(Fd::BlndgamLutWriteEnMask_CmBlndgamConfigStatus, 1, 0);
  rig.set(Fd::CmMemPwrCtrl_BlndgamMemPwrForce, 2, 0);
  CHECK(rig.legacy.program(B::Blndgam, 0, out) == S::Ok && rig.get(Fd::BlndgamControl_CmBlndgamLutMode, 0) == 2);
  CHECK(rig.get(Fd::BlndgamLutWriteEnMask_CmBlndgamLutWriteSel, 0) == 1 && rig.get(Fd::CmMemPwrCtrl_BlndgamMemPwrForce, 0) == 0);
  // CM_BLNDGAM_RAMB_START_CNTL_B is bank A + 29 (0x0D67 + 29); its SLOPE_CNTL_R at + 3 + 2.
  CHECK(rig.mmio.peek(byte(0x0D67 + 29)) == out.start_x[2] && rig.mmio.peek(byte(0x0D67 + 29 + 5)) == out.start_slope[0]);
  rig.set(Fd::BlndgamLutWriteEnMask_CmBlndgamConfigStatus, 2, 0);
  CHECK(rig.legacy.program(B::Blndgam, 0, out) == S::Ok && rig.get(Fd::BlndgamControl_CmBlndgamLutMode, 0) == 1);
  CHECK(rig.legacy.set_builtin(B::Blndgam, 0, AmdDisplayBuiltinCurve::Srgb) == S::NotSupported);
  CHECK(rig.legacy.set_builtin(B::Blndgam, 0, AmdDisplayBuiltinCurve::Bypass) == S::Ok && rig.get(Fd::BlndgamControl_CmBlndgamLutMode, 0) == 0);

  // MPCC output gamma of MPCC 6: MPCC_OGAM6 at 0x13AE + 6 x 0x41, memory power in MPCC_MEM_PWR_CTRL.
  rig.set(Fd::OgamLutRamControl_MpccOgamConfigStatus, 0, 6);
  rig.set(Fd::MpccMemPwrCtrl_MpccOgamMemPwrForce, 1, 6);
  CHECK(rig.legacy.program(B::Ogam, 6, out) == S::Ok && rig.get(Fd::OgamMode_MpccOgamMode, 6) == 2);
  CHECK(rig.get(Fd::OgamLutRamControl_MpccOgamLutRamSel, 6) == 1 && rig.get(Fd::OgamLutRamControl_MpccOgamLutWriteEnMask, 6) == 7);
  CHECK(rig.get(Fd::MpccMemPwrCtrl_MpccOgamMemPwrForce, 6) == 0);
  const uint64_t ogam6 = 0x13AE + 6 * 0x41;
  CHECK(rig.at(R::OgamMode, 6) == byte(ogam6) && rig.mmio.peek(byte(0x13CF + 6 * 0x41)) == out.start_x[2]);   // RAMB_START_CNTL_B
  CHECK(rig.mmio.peek(byte(0x13D6 + 6 * 0x41)) == (out.end_slope[2] | (out.end_base[2] << 16)));             // RAMB_END_CNTL2_B
  CHECK(rig.mmio.writes_to(rig.at(R::OgamLutData, 6)).size() == 6u * out.points);
  // The output gamma's memory never powers up: Timeout.
  rig.set(Fd::MpccMemPwrCtrl_MpccOgamMemPwrState, 2, 7);
  uint32_t bank = 0;
  CHECK(rig.legacy.load(B::Ogam, 7, out, &bank) == S::Timeout);
  CHECK(rig.legacy.set_builtin(B::Ogam, 6, AmdDisplayBuiltinCurve::Bypass) == S::Ok && rig.get(Fd::OgamMode_MpccOgamMode, 6) == 0);
  // The regamma is DCN 1.0 only; DCN 2.0 has no DCN 3 blend gamma.
  CHECK(rig.legacy.program(B::Rgam, 0, out) == S::NotSupported);
  AmdDisplayPwlProgram dcn3;
  CHECK(rig.color.program_pwl(AmdDisplayPwlBlock::Blndgam, 0, dcn3) == S::NotSupported);
}

void test_dcn21_and_later() {
  Rig rig(ip(2, 1, 0));
  CHECK(rig.legacy.supported(B::Dgam) && rig.legacy.supported(B::Blndgam) && rig.legacy.supported(B::Ogam));
  const AmdDisplayLegacyPwlProgram out = build(T::Gamma22, D::FromLinear, L::Output32x8);
  CHECK(rig.legacy.program(B::Ogam, 3, out) == S::Ok && rig.get(Fd::OgamMode_MpccOgamMode, 3) == 2);
  // DCN 3.0 and later have the DCN 3 register shape: nothing here.
  for (const auto& v : {ip(3, 0, 0), ip(3, 2, 0), ip(4, 0, 1)}) {
    Rig later(v);
    uint32_t bank = 0;
    for (uint32_t b = 0; b < uint32_t(B::Count); ++b) {
      CHECK(!later.legacy.supported(B(b)));
      CHECK(later.legacy.load(B(b), 0, out, &bank) == S::NotSupported);
      CHECK(later.legacy.set_builtin(B(b), 0, AmdDisplayBuiltinCurve::Bypass) == S::NotSupported);
    }
    CHECK(later.mmio.write_count() == 0);
  }
}

}  // namespace

int main() {
  test_signed_float();
  test_build();
  test_dgam_dcn10();
  test_rgam_dcn10();
  test_bias_and_matrices_dcn10();
  test_dcn20();
  test_dcn21_and_later();
  if (g_failed != 0) {
    printf("AmdDisplayLegacyColorTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdDisplayLegacyColorTest: all passed\n");
  return 0;
}
