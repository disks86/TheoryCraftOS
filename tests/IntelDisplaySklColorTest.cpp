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

// Colour management (document 12.13): the coefficient and offset encodings against the document's worked values, the LUT entry
// formats, the mode choice of 12.13.4 for each version, and every register writer against a register model (addresses per pipe and
// plane, index auto increment and reset, extended maxima, the split and multi-segment layouts, the 3D LUT busy rule, refusals).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklColor.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;
using C = IntelDisplaySklColor;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint64_t kOne = 1ull << 32, kNeg = 1ull << 63;

DisplayInfo info_of(Platform platform, uint8_t version) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.pipe_mask = 0xF;
  return info;
}

void test_encoding() {
  using namespace color;
  CHECK(csc_coefficient(kOne) == 0x7800);
  CHECK(csc_coefficient(kOne | kNeg) == 0xF800);
  CHECK(csc_coefficient(0) == 0 && csc_coefficient(kNeg) == 0);
  CHECK(csc_coefficient(kOne / 2) == 0x0800);                       // 0.5: exponent 0
  CHECK(csc_coefficient(kOne / 10) == 0x3CD0);                      // 0.1: exponent 3
  CHECK(csc_coefficient(kOne * 39 / 10) == 0x6F98);                 // 3.9: exponent 6
  CHECK(csc_coefficient(kOne * 5) == 0x6FF8);                       // saturates
  CHECK(csc_coefficient(kOne * 3 / 2) == 0x7C00);                   // 1.5: exponent 7
  CHECK(csc_coefficient(kOne / 5) == 0x2CD0 && csc_coefficient(kOne * 3 / 10) == 0x1998);
  CHECK(csc_coefficient_scaled(kOne, 219, 255) == 0x0DC0);
  CHECK(csc_coefficient_scaled(kOne | kNeg, 219, 255) == 0x8DC0);
  CHECK(csc_coefficient_scaled(~0ull >> 1, 2, 1) == 0x6FF8);        // no overflow in the product
  // Offsets: 13-bit two's complement in 1/4096.
  CHECK(csc_offset(256) == 0x100 && csc_offset(2048) == 0x800 && csc_offset(-2048) == 0x1800 && csc_offset(-256) == 0x1F00);
  CHECK(csc_offset(-5000) == 0x1000 && csc_offset(5000) == 0xFFF && csc_offset(0) == 0);
  // LUT entries.
  CHECK(extract(0x8000, 10) == 0x200 && extract(0xFFFF, 10) == 0x3FF && extract(0xFFFF, 8) == 0xFF && extract(0x0080, 8) == 1);
  CHECK(lut_10bit(LutEntry{0xFFFF, 0x8000, 0}) == ((0x3FFu << 20) | (0x200u << 10)));
  CHECK(lut_8bit(LutEntry{0xFF00, 0x1200, 0x0100}) == 0xFF1201);
  const LutEntry e{0xFFFF, 0x1234, 0x0041};
  CHECK(lut_12p4_low(e) == ((0x3Fu << 24) | (0x34u << 14) | (0x01u << 4)));
  CHECK(lut_12p4_high(e) == ((0x3FFu << 20) | (0x48u << 10) | 0x1u));
  CHECK(limited(0) == 0x1000 && limited(0xFFFF) == 0xEB00);
  // Resampling keeps the ends.
  LutEntry in[3] = {{0, 0, 0}, {1, 1, 1}, {9, 9, 9}};
  LutEntry out[5];
  CHECK(resample(ArrayView<const LutEntry>(in, 3), ArrayView<LutEntry>(out, 5)));
  CHECK(out[0].red == 0 && out[2].red == 1 && out[4].red == 9);
  CHECK(!resample(ArrayView<const LutEntry>(), ArrayView<LutEntry>(out, 5)));
  // A user CTM: the identity matches the constant; limited scales by 219/255 with the limited post-offsets.
  const uint64_t identity[9] = {kOne, 0, 0, 0, kOne, 0, 0, 0, kOne};
  const CscMatrix m = csc::from_ctm(identity, false);
  bool same = true;
  for (uint32_t i = 0; i < 9; ++i) same &= m.coeff[i] == csc::kIdentity.coeff[i];
  CHECK(same && m.post[0] == 0);
  const CscMatrix l = csc::from_ctm(identity, true);
  CHECK(l.coeff[0] == 0x0DC0 && l.coeff[1] == 0 && l.coeff[8] == 0x0DC0 && l.post[0] == 0x100 && l.post[2] == 0x100);
}

void test_plans() {
  const DisplayInfo skl = info_of(Platform::Skylake, 9), glk = info_of(Platform::GeminiLake, 10), icl = info_of(Platform::IceLake, 11);
  const DisplayInfo adl = info_of(Platform::AlderLakeP, 13), mtl = info_of(Platform::MeteorLake, 14);
  ColorRequest q;
  q.gamma_size = 1024;
  ColorPlan p = plan_color(skl, q);
  CHECK(p.valid && p.gamma == GammaLoad::Bit10 && p.gamma_mode == C::kGammaMode10 && p.csc_mode == C::kCscBeforeGamma);
  CHECK(p.bottom_bits == C::kBottomGammaEnable && p.plane_gamma && !p.plane_csc && p.pipe_csc == CscLoad::None);
  q.degamma_size = 1024;
  p = plan_color(skl, q);
  CHECK(p.valid && p.gamma == GammaLoad::Split && p.gamma_mode == C::kGammaModeSplitOrMultiSegment && p.csc_mode == 0);
  q.ycbcr_output = true;
  CHECK(!plan_color(skl, q).valid);   // YCbCr with degamma and gamma
  q = ColorRequest{};
  q.ycbcr_output = true;
  q.ctm = true;
  CHECK(!plan_color(skl, q).valid && !plan_color(glk, q).valid);
  q = ColorRequest{};
  q.limited_range = true;
  p = plan_color(skl, q);
  CHECK(p.valid && p.pipe_csc == CscLoad::FullToLimited && p.bottom_bits == C::kBottomCscEnable && p.csc_mode == 0 && p.gamma == GammaLoad::None);
  q.gamma_size = 256;
  q.ctm = true;
  p = plan_color(skl, q);
  CHECK(p.valid && p.compress_gamma && p.pipe_csc == CscLoad::Ctm && p.csc_mode == C::kCscBeforeGamma && p.gamma == GammaLoad::Legacy8);
  q.ctm = false;
  p = plan_color(skl, q);
  CHECK(p.valid && !p.compress_gamma && p.pipe_csc == CscLoad::FullToLimited);   // gamma alone on 9: the CSC does the range
  q.gamma_size = 300;
  CHECK(!plan_color(skl, q).valid);
  // Version 10.
  q = ColorRequest{};
  q.ycbcr_output = true;
  q.gamma_size = 1024;
  p = plan_color(glk, q);
  CHECK(p.valid && p.gamma_as_degamma && p.degamma && p.gamma == GammaLoad::None && p.pipe_csc == CscLoad::Bt709 && !p.linear_degamma);
  q = ColorRequest{};
  q.ctm = true;
  p = plan_color(glk, q);
  CHECK(p.valid && p.linear_degamma && p.pipe_csc == CscLoad::Ctm && p.csc_mode == 0);
  q = ColorRequest{};
  q.limited_range = true;
  q.gamma_size = 256;
  p = plan_color(glk, q);
  CHECK(p.valid && p.compress_gamma && p.gamma == GammaLoad::Legacy8 && p.pipe_csc == CscLoad::None && !p.linear_degamma);
  q.c8_plane = true;
  p = plan_color(glk, q);
  CHECK(p.valid && !(p.bottom_bits & C::kBottomGammaEnable) && !p.plane_gamma);
  q = ColorRequest{};
  q.degamma_size = 33;
  p = plan_color(glk, q);
  CHECK(p.valid && p.degamma && p.pipe_csc == CscLoad::Identity && (p.bottom_bits & C::kBottomCscEnable));
  // Version 11+.
  q = ColorRequest{};
  q.degamma_size = 33;
  q.gamma_size = kMultiSegmentPoints;
  q.ctm = true;
  q.limited_range = true;
  p = plan_color(icl, q);
  CHECK(p.valid && p.gamma_mode == (C::kGammaPreCscEnable | C::kGammaPostCscEnable | C::kGammaModeSplitOrMultiSegment));
  CHECK(p.gamma == GammaLoad::MultiSegment && p.csc_mode == (C::kCscEnable | C::kOutputCscEnable) && p.pipe_csc == CscLoad::Ctm);
  CHECK(p.output_csc == CscLoad::FullToLimited && p.bottom_bits == 0 && !p.compress_gamma);
  q.gamma_size = 1024;
  CHECK(!plan_color(icl, q).valid);
  p = plan_color(adl, q);
  CHECK(p.valid && p.gamma == GammaLoad::Bit10 && (p.gamma_mode & 3) == C::kGammaMode10);
  q = ColorRequest{};
  q.gamma_size = 256;
  q.c8_plane = true;
  p = plan_color(adl, q);
  CHECK(p.valid && p.gamma_mode == 0 && p.gamma == GammaLoad::Legacy8);
  q = ColorRequest{};
  q.ycbcr_output = true;
  p = plan_color(mtl, q);
  CHECK(p.valid && p.output_csc == CscLoad::Bt709 && p.csc_mode == C::kOutputCscEnable && p.gamma_mode == 0);
  q.degamma_size = 1;
  CHECK(!plan_color(mtl, q).valid);
  CHECK(degamma_entries(skl) == 0 && degamma_entries(icl) == 33 && degamma_entries(adl) == 129 && degamma_hw_entries(mtl) == 131);
}

void test_csc_registers() {
  RegisterModel r("color", 0x200000);
  C tgl(r, info_of(Platform::TigerLake, 12));
  CHECK(tgl.write_pipe_csc(1, csc::kBt709ToLimitedYcbcr) == ColorStatus::Ok);
  CHECK(r.peek(0x49110) == ((0x1E08u << 16) | 0x9CC0u) && r.peek(0x49114) == (0xB528u << 16));
  CHECK(r.peek(0x49118) == ((0x2BA8u << 16) | 0x09D8u) && r.peek(0x4911C) == (0x37E8u << 16));
  CHECK(r.peek(0x49120) == ((0xBCE8u << 16) | 0x9AD8u) && r.peek(0x49124) == (0x1E08u << 16));
  CHECK(r.peek(0x49140) == 0x800 && r.peek(0x49144) == 0x100 && r.peek(0x49148) == 0x800 && r.peek(0x49130) == 0);
  CHECK(tgl.write_output_csc(0, csc::kFullToLimited) == ColorStatus::Ok);
  CHECK(r.peek(0x49050) == (0xDB0u << 16) && r.peek(0x4905C) == 0 && r.peek(0x49064) == (0xDB0u << 16) && r.peek(0x49074) == 0x100);
  C skl(r, info_of(Platform::Skylake, 9));
  CHECK(skl.write_output_csc(0, csc::kIdentity) == ColorStatus::NoSuchUnit);
  DisplayInfo two = info_of(Platform::Skylake, 9);
  two.pipe_mask = 0x3;
  C small(r, two);
  CHECK(small.write_pipe_csc(2, csc::kIdentity) == ColorStatus::NoSuchUnit);
  // Arming: GAMMA_MODE, CSC_MODE, the bottom colour (with the plan's bits before 11).
  ColorRequest q;
  q.gamma_size = 1024;
  q.limited_range = true;
  const ColorPlan p9 = plan_color(info_of(Platform::Skylake, 9), q);
  r.clear_log();
  CHECK(skl.write_arming(1, p9, 0x12345678) == ColorStatus::Ok);
  CHECK(r.wrote_exactly({{0x4AC80, C::kGammaMode10}, {0x49128, 0}, {0x71034, C::kBottomGammaEnable | C::kBottomCscEnable | 0x12345678u}}));
  const ColorPlan p12 = plan_color(info_of(Platform::TigerLake, 12), ColorRequest{});
  CHECK(tgl.write_arming(0, p12, 0x7FFFFFFF) == ColorStatus::Ok && r.peek(0x70034) == 0x3FFFFFFFu);
  CHECK(tgl.write_arming(0, ColorPlan{}) == ColorStatus::NoSuchUnit);
  // The version 11 disarm read; nothing on 12; version 9 with PSR writes the CSC when arming.
  C icl(r, info_of(Platform::IceLake, 11));
  r.clear_log();
  icl.disarm_csc(2);
  tgl.disarm_csc(2);
  CHECK(r.read_count(0x49230) == 1 && r.write_count() == 0);
  CHECK(skl.csc_written_when_arming(true) && !skl.csc_written_when_arming(false) && !tgl.csc_written_when_arming(true));
  // Plane input CSC (11+, planes 1-3) and the plane colour pipeline CSC (12+).
  CHECK(icl.write_plane_input_csc(1, 2, csc::kPlaneBt709) == ColorStatus::Ok);
  CHECK(r.peek(0x712E0) == ((0x7C98u << 16) | 0x7800u) && r.peek(0x712F8) == 0x1800 && r.peek(0x712FC) == 0 && r.peek(0x71300) == 0x1800);
  CHECK(icl.write_plane_input_csc(0, 4, csc::kPlaneBt709) == ColorStatus::NoSuchUnit);
  CHECK(skl.write_plane_input_csc(0, 1, csc::kPlaneBt601) == ColorStatus::NoSuchUnit);
  CHECK(icl.write_plane_csc(0, 1, csc::kIdentity) == ColorStatus::NoSuchUnit);
  CHECK(tgl.write_plane_csc(0, 3, csc::kIdentity) == ColorStatus::Ok && r.peek(0x70410) == (0x7800u << 16) && r.peek(0x70418) == 0x7800u && r.peek(0x70424) == (0x7800u << 16));
}

std::vector<LutEntry> ramp(uint32_t n) {
  std::vector<LutEntry> v(n);
  for (uint32_t i = 0; i < n; ++i) {
    const uint16_t x = uint16_t(uint64_t(i) * 0xFFFF / (n - 1));
    v[i] = LutEntry{x, uint16_t(0xFFFF - x), uint16_t(x / 2)};
  }
  return v;
}

void test_pipe_luts() {
  {
    RegisterModel r("lut", 0x200000);
    C skl(r, info_of(Platform::Skylake, 9));
    const auto l256 = ramp(256), l1024 = ramp(1024);
    CHECK(skl.load_legacy(1, ArrayView<const LutEntry>(l256.data(), 256), false) == ColorStatus::Ok);
    CHECK(r.write_count() == 256 && r.peek(0x4A800) == color::lut_8bit(l256[0]) && r.peek(0x4A800 + 4 * 255) == color::lut_8bit(l256[255]));
    r.clear_log();
    CHECK(skl.load_legacy(0, ArrayView<const LutEntry>(l256.data(), 256), true, true) == ColorStatus::Ok);
    CHECK(r.write_count() == 512 && r.peek(0x4A000) == color::lut_8bit(LutEntry{0x1000, 0xEB00, 0x1000}));
    CHECK(skl.load_legacy(0, ArrayView<const LutEntry>(l256.data(), 255), false) == ColorStatus::BadSize);
    // 10-bit: index with auto increment, 1024 entries, index 0, the extended maximum (no second one on 9).
    r.clear_log();
    CHECK(skl.load_10bit(0, ArrayView<const LutEntry>(l1024.data(), 1024), false) == ColorStatus::Ok);
    CHECK(r.writes_to(C::kPrecPalIndex) == std::vector<uint64_t>({C::kPalAutoIncrement, 0}));
    const auto data = r.writes_to(C::kPrecPalData);
    CHECK(data.size() == 1024 && data[0] == color::lut_10bit(l1024[0]) && data[1023] == color::lut_10bit(l1024[1023]));
    CHECK(r.peek(0x4A420) == C::kOne16 && r.peek(0x4A428) == C::kOne16 && r.writes_to(0x4A430).empty());
    // Split: the degamma half at 0 with the split bit, the maximum, the gamma half at 512, index 0.
    r.clear_log();
    const auto deg = ramp(33);
    CHECK(skl.load_split(0, ArrayView<const LutEntry>(deg.data(), 33), ArrayView<const LutEntry>(l1024.data(), 1024), false) == ColorStatus::Ok);
    CHECK(r.writes_to(C::kPrecPalIndex) == std::vector<uint64_t>({C::kPalSplit | C::kPalAutoIncrement, C::kPalSplit | C::kPalAutoIncrement | 512, 0}));
    const auto split = r.writes_to(C::kPrecPalData);
    CHECK(split.size() == 1024 && split[0] == color::lut_10bit(deg[0]) && split[511] == color::lut_10bit(deg[32]));
    CHECK(split[512] == color::lut_10bit(l1024[0]) && split[1023] == color::lut_10bit(l1024[1023]));
    const auto all = r.writes();
    size_t ext_at = 0, second_index_at = 0;
    for (size_t i = 0; i < all.size(); ++i) {
      if (all[i].offset == 0x4A420 && !ext_at) ext_at = i;
      if (all[i].offset == C::kPrecPalIndex && all[i].value == (C::kPalSplit | C::kPalAutoIncrement | 512)) second_index_at = i;
    }
    CHECK(ext_at > 0 && ext_at < second_index_at);
    CHECK(skl.load_degamma(0, ArrayView<const LutEntry>(deg.data(), 33)) == ColorStatus::NoSuchUnit);
    C tgl(r, info_of(Platform::TigerLake, 12));
    CHECK(tgl.load_split(0, ArrayView<const LutEntry>(deg.data(), 33), ArrayView<const LutEntry>(l1024.data(), 1024), false) == ColorStatus::NoSuchUnit);
    CHECK(tgl.load_10bit(0, ArrayView<const LutEntry>(l1024.data(), 1024), false) == ColorStatus::BadSize);
  }
  {
    // Degamma: 33 green values (u0.16) and two 1.0 pads on 10-12; 129 values (u0.24) and two pads on 14+.
    RegisterModel r("lut", 0x200000);
    C glk(r, info_of(Platform::GeminiLake, 10));
    const auto deg = ramp(33);
    CHECK(glk.load_degamma(0, ArrayView<const LutEntry>(deg.data(), 33)) == ColorStatus::Ok);
    auto d = r.writes_to(C::kPreCscGamcData);
    CHECK(d.size() == 35 && d[0] == 0xFFFF && d[32] == 0 && d[33] == C::kOne16 && d[34] == C::kOne16);
    CHECK(r.writes_to(C::kPreCscGamcIndex) == std::vector<uint64_t>({C::kGamcAutoIncrement, 0}));
    r.clear_log();
    CHECK(glk.load_linear_degamma(0) == ColorStatus::Ok);
    d = r.writes_to(C::kPreCscGamcData);
    CHECK(d.size() == 35 && d[0] == 0 && d[16] == 0x8000 && d[32] == C::kOne16);
    RegisterModel r2("lut", 0x200000);
    C mtl(r2, info_of(Platform::MeteorLake, 14));
    const auto big = ramp(129);
    CHECK(mtl.load_degamma(3, ArrayView<const LutEntry>(big.data(), 129)) == ColorStatus::Ok);
    d = r2.writes_to(0x4A488 + 0x800 * 3);
    CHECK(d.size() == 131 && d[0] == (0xFFFFu << 8) && d[128] == 0 && d[129] == C::kOne24 && d[130] == C::kOne24);
    // A degamma of another size is resampled.
    r2.clear_log();
    CHECK(mtl.load_degamma(0, ArrayView<const LutEntry>(deg.data(), 33)) == ColorStatus::Ok && r2.writes_to(C::kPreCscGamcData).size() == 131);
    CHECK(mtl.load_degamma(0, ArrayView<const LutEntry>(deg.data(), 1)) == ColorStatus::BadSize);
  }
  {
    // Multi-segment (11-12): super-fine 9 entries, fine 256 (points 8..2048), coarse 256 (points 0..255 x 1024), GC_MAX, extended maxima.
    RegisterModel r("lut", 0x200000);
    C icl(r, info_of(Platform::IceLake, 11));
    std::vector<LutEntry> curve(kMultiSegmentPoints);
    for (uint32_t i = 0; i < kMultiSegmentPoints; ++i) curve[i] = LutEntry{uint16_t(i >> 2), uint16_t(i & 0xFFFF), uint16_t(i % 777)};
    CHECK(icl.load_multi_segment(0, ArrayView<const LutEntry>(curve.data(), curve.size()), false) == ColorStatus::Ok);
    const auto fine = r.writes_to(C::kMultiSegData);
    CHECK(fine.size() == 18 && fine[16] == color::lut_12p4_low(curve[8]) && fine[17] == color::lut_12p4_high(curve[8]));
    const auto pal = r.writes_to(C::kPrecPalData);
    CHECK(pal.size() == 1024 && pal[0] == color::lut_12p4_low(curve[8]) && pal[511] == color::lut_12p4_high(curve[2048]));
    CHECK(pal[512] == color::lut_12p4_low(curve[0]) && pal[1023] == color::lut_12p4_high(curve[255 * 1024]));
    CHECK(r.peek(C::kGcMax) == curve[262144].red && r.peek(C::kGcMax + 4) == curve[262144].green && r.peek(C::kGcMax + 8) == curve[262144].blue);
    CHECK(r.peek(0x4A430) == C::kOne16 && r.peek(C::kPrecPalIndex) == 0 && r.peek(C::kMultiSegIndex) == 0);
    CHECK(r.writes_to(C::kMultiSegIndex).front() == C::kPalAutoIncrement);
    CHECK(icl.load_multi_segment(0, ArrayView<const LutEntry>(curve.data(), 1024), false) == ColorStatus::BadSize);
    C adl(r, info_of(Platform::AlderLakeP, 13));
    CHECK(adl.load_multi_segment(0, ArrayView<const LutEntry>(curve.data(), curve.size()), false) == ColorStatus::NoSuchUnit);
  }
}

void test_3d_and_plane_luts() {
  RegisterModel r("lut", 0x200000);
  C tgl(r, info_of(Platform::TigerLake, 12));
  std::vector<LutEntry> cube(kLut3dEntries, LutEntry{0x8000, 0x4000, 0xFFFF});
  r.poke(0x491A4, C::kLut3dReady);   // pipe B still loading
  CHECK(tgl.load_3d(1, ArrayView<const LutEntry>(cube.data(), cube.size()), 1) == ColorStatus::Busy);
  CHECK(r.write_count() == 0);
  r.poke(0x491A4, 0);
  CHECK(tgl.load_3d(1, ArrayView<const LutEntry>(cube.data(), cube.size()), 1) == ColorStatus::Ok);
  CHECK(r.writes_to(0x491A8) == std::vector<uint64_t>({C::kLut3dAutoIncrement, 0}));
  CHECK(r.writes_to(0x491AC).size() == kLut3dEntries && r.writes_to(0x491AC)[0] == color::lut_10bit(cube[0]));
  CHECK(r.peek(0x491A4) == (C::kLut3dEnable | C::kLut3dReady | (1u << 22)));
  CHECK(tgl.load_3d(2, ArrayView<const LutEntry>(cube.data(), cube.size()), 0) == ColorStatus::NoSuchUnit);
  CHECK(tgl.load_3d(0, ArrayView<const LutEntry>(cube.data(), 10), 0) == ColorStatus::BadSize);
  CHECK(tgl.load_3d(0, ArrayView<const LutEntry>(cube.data(), cube.size()), 4) == ColorStatus::NoSuchUnit);
  C icl(r, info_of(Platform::IceLake, 11));
  CHECK(icl.load_3d(0, ArrayView<const LutEntry>(cube.data(), cube.size()), 0) == ColorStatus::NoSuchUnit);
  // Plane pre-CSC LUT: 128 + 3 entries through the index with auto increment, index reset.
  std::vector<uint32_t> pre(131);
  for (uint32_t i = 0; i < 131; ++i) pre[i] = i < 128 ? i << 17 : C::kOne24;
  r.clear_log();
  CHECK(tgl.load_plane_pre_csc(1, 2, ArrayView<const uint32_t>(pre.data(), pre.size())) == ColorStatus::Ok);
  CHECK(r.writes_to(0x712D0) == std::vector<uint64_t>({C::kGamcAutoIncrement, 0}) && r.writes_to(0x712D4).size() == 131);
  CHECK(tgl.load_plane_pre_csc(1, 2, ArrayView<const uint32_t>(pre.data(), 128)) == ColorStatus::BadSize);
  // Post-CSC LUT: HDR plane 1 through the ENH registers, SDR plane 5 through 0x704D8 indexed by plane - 3.
  std::vector<uint32_t> post(35, C::kOne16);
  r.clear_log();
  CHECK(tgl.load_plane_post_csc(0, 1, ArrayView<const uint32_t>(post.data(), post.size())) == ColorStatus::Ok);
  CHECK(r.writes_to(0x701DC).size() == 35 && r.writes_to(0x701D8).back() == 0);
  CHECK(tgl.load_plane_post_csc(0, 5, ArrayView<const uint32_t>(post.data(), post.size())) == ColorStatus::Ok);
  CHECK(r.writes_to(0x705DC).size() == 35 && r.writes_to(0x705D8).front() == C::kGamcAutoIncrement);
  CHECK(icl.load_plane_post_csc(0, 1, ArrayView<const uint32_t>(post.data(), post.size())) == ColorStatus::NoSuchUnit);
  CHECK(tgl.load_plane_post_csc(0, 1, ArrayView<const uint32_t>(post.data(), 34)) == ColorStatus::BadSize);
}

}  // namespace

int main() {
  test_encoding();
  test_plans();
  test_csc_registers();
  test_pipe_luts();
  test_3d_and_plane_luts();
  if (g_failed) {
    printf("IntelDisplaySklColorTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklColorTest: all passed\n");
  return 0;
}
