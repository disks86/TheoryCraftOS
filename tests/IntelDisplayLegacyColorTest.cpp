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

// Colour management (DisplayLegacy.md section 5.6) against a register model: the palette formats (8-bit, value and slope, 10.6 with
// PIPEGCMAX, the two precision palettes and split mode), the gamma mode bits, the pipe CSC coefficient and offset encodings with the
// document's own examples, the Ironlake fixed post-offsets, the Cherryview CGM, the Valleyview WGC, the Cherryview sprite CSC and the
// sprite colour controls.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyColor.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using intel_display_legacy_test::display_writes;
using intel_display_legacy_test::Rig;
using intel_display_legacy_test::same_writes;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

static std::vector<Rgb16> ramp(uint32_t points, uint32_t step) {
  std::vector<Rgb16> table(points);
  for (uint32_t i = 0; i < points; ++i) {
    const uint32_t v = i * step > 0xFFFF ? 0xFFFF : i * step;
    table[i] = {static_cast<uint16_t>(v), static_cast<uint16_t>(v), static_cast<uint16_t>(v)};
  }
  return table;
}

static ArrayView<const Rgb16> view(const std::vector<Rgb16>& v) { return ArrayView<const Rgb16>(v.data(), v.size()); }

static void test_encodings() {
  CHECK(palette8_word({0xFF00, 0x8000, 0x0100}) == 0xFF8001);
  CHECK(precision10_word({0xFFFF, 0x8000, 0x0040}) == ((0x3FFu << 20) | (0x200u << 10) | 1u));
  // Value and slope: slope 16 halves once (exponent 2, mantissa 8); the hardware rebuilds a + 8 << 1.
  CHECK(value_slope_bytes(0x100, 0x110) == 0xA100 && value_slope_decode(0xA100) == 0x110);
  CHECK(value_slope_bytes(0x3FF, 0x3FF) == 0xC3FF && value_slope_decode(0xC3FF) == 0x3FF);
  CHECK(value_slope_bytes(0x10, 0x200) == 0x3C10 && value_slope_decode(0x3C10) == 0x88);   // slope clamped to 0x7F
  CHECK(value_slope_bytes(0x20, 0x10) == 0xC020);                                          // a falling segment: slope 0
  CHECK(value_slope_decode(value_slope_bytes(0x123, 0x128)) == 0x128);
  for (uint16_t a = 0; a < 0x3FF; a += 7) {   // the rebuilt point never passes the wanted one and is within the precision kept
    for (uint16_t d = 0; d < 0x90 && a + d <= 0x3FF; d += 3) {
      const uint16_t got = value_slope_decode(value_slope_bytes(a, static_cast<uint16_t>(a + d)));
      const uint16_t want = static_cast<uint16_t>(a + (d > 0x7F ? 0x7F : d));
      CHECK(got <= want && want - got < 8);
    }
  }
  // CSC coefficients (section 5.6): 1.0 = 0x7800; (235 - 16) << 4 = 0xDB0 for 219/256; the BT.709 0x1E08; clamps.
  CHECK(encode_csc_coefficient(kFixedOne) == 0x7800 && encode_csc_coefficient(-kFixedOne) == 0xF800);
  CHECK(encode_csc_coefficient(219 * kFixedOne / 256) == 0x0DB0);
  CHECK(encode_csc_coefficient(0x7040) == 0x1E08);
  CHECK(encode_csc_coefficient(0) == 0x3000);
  CHECK(encode_csc_coefficient(6554) == 0x3CD0);                                // 0.1: code 3
  CHECK(encode_csc_coefficient(255590) == 0x6F98);                              // 3.9: code 6
  CHECK(encode_csc_coefficient(5 * kFixedOne) == 0x6FF8 && encode_csc_coefficient(-5 * kFixedOne) == 0xEFF8);
  CHECK(decode_csc_coefficient(0x7800) == kFixedOne && decode_csc_coefficient(0x0DB0) == 56064 && decode_csc_coefficient(0xF800) == -kFixedOne);
  for (int32_t v = -4 * kFixedOne + 1; v < 4 * kFixedOne; v += 977) {   // round trip within the precision of the code's range
    const int32_t back = decode_csc_coefficient(encode_csc_coefficient(v));
    const int64_t error = static_cast<int64_t>(back) - v;
    const uint32_t a = v < 0 ? static_cast<uint32_t>(-v) : static_cast<uint32_t>(v);
    const int64_t step = a < kFixedOne / 8 ? 16 : (a < kFixedOne / 4 ? 32 : (a < kFixedOne / 2 ? 64 : (a < kFixedOne ? 128 : (a < 2 * kFixedOne ? 256 : 512))));
    CHECK(error <= step && error >= -step);
  }
  // Offsets: 13-bit two's complement with 12 fraction bits.
  CHECK(encode_csc_offset(kFixedOne / 2) == 0x800 && encode_csc_offset(-kFixedOne / 2) == 0x1800);
  CHECK(encode_csc_offset(kFixedOne / 16) == 0x100 && encode_csc_offset(-kFixedOne / 16) == 0x1F00);
  CHECK(encode_csc_offset(kFixedOne) == 0xFFF && encode_csc_offset(-2 * kFixedOne) == 0x1000);
  // CGM s4.12 and WGC s2.10.
  CHECK(encode_cgm_coefficient(kFixedOne) == 0x1000 && encode_cgm_coefficient(-kFixedOne / 2) == 0xF800);
  CHECK(encode_cgm_coefficient(8 * kFixedOne) == 0x7FFF && encode_cgm_coefficient(-9 * kFixedOne) == 0x8000);
  CHECK(encode_wgc_coefficient(kFixedOne) == 0x400 && encode_wgc_coefficient(-kFixedOne / 4) == 0xF00);
  CHECK(encode_wgc_coefficient(2 * kFixedOne) == 0x7FF && encode_wgc_coefficient(-2 * kFixedOne) == 0x800);
  const SpriteColorControl limited = sprite_color_control(true);
  CHECK(limited.clrc0 == 0x012C00ED && limited.clrc1 == 0x92);
  const SpriteColorControl full = sprite_color_control(false);
  CHECK(full.clrc0 == 0x01000000 && full.clrc1 == 0x80);
}

static void test_gmch_palettes() {
  {  // i915GM 10-bit value and slope; the palette needs pipe A's PLL running.
    Rig rig(Platform::I915GM, Pch::None, true);
    const std::vector<Rgb16> table = ramp(129, 512);
    CHECK(load_gamma(rig.io, 0, GammaMode::Legacy10, view(table)) == DisplayStatus::WrongState && display_writes(rig.mmio).empty());
    rig.mmio.poke(0x6014, 0x80000000);
    CHECK(load_gamma(rig.io, 0, GammaMode::Legacy10, view(table)) == DisplayStatus::Ok);
    // Segment 0: a 0, b 8: slope 8 at exponent 3. Segment 127: a 0x3F8, b 0x3FF: slope 7.
    CHECK(rig.mmio.peek(0xA000) == 0 && rig.mmio.peek(0xA004) == 0xE0E0E0);
    CHECK(rig.mmio.peek(0xA3F8) == 0xF8F8F8 && rig.mmio.peek(0xA3FC) == 0xDFDFDF);
    CHECK(display_writes(rig.mmio).size() == 256 && rig.mmio.writes_to(0x70010).empty());
    CHECK(set_gamma_mode(rig.io, 0, GammaMode::Legacy10) == DisplayStatus::Ok && rig.mmio.peek(0x70008) == 0x01000000);
    CHECK(set_gamma_mode(rig.io, 0, GammaMode::Legacy8) == DisplayStatus::Ok && rig.mmio.peek(0x70008) == 0);
    CHECK(load_gamma(rig.io, 0, GammaMode::Legacy10, view(table).first(128)) == DisplayStatus::InvalidArgument);
    CHECK(load_gamma(rig.io, 0, GammaMode::Precision10, view(ramp(1024, 64))) == DisplayStatus::InvalidArgument);
  }
  {  // G45 10.6: the 16-bit value in two bytes; the 129th point in PIPEGCMAX.
    Rig rig(Platform::G45);
    rig.mmio.poke(0x6018, 0x80000000);
    const std::vector<Rgb16> table = ramp(129, 512);
    CHECK(load_gamma(rig.io, 1, GammaMode::Legacy10, view(table)) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0xA808) == 0 && rig.mmio.peek(0xA80C) == 0x020202);
    CHECK(rig.mmio.peek(0xABF8) == 0x000000 && rig.mmio.peek(0xABFC) == 0xFEFEFE);
    const auto all = display_writes(rig.mmio);
    CHECK(same_writes({all.end() - 3, all.end()}, {{0x71010, 0xFFFF}, {0x71014, 0xFFFF}, {0x71018, 0xFFFF}}));
  }
  {  // 8-bit: Valleyview palette in the display block; DSI pipes skip the DPLL check; Cherryview pipe C at 0xC000.
    Rig rig(Platform::Valleyview);
    const std::vector<Rgb16> table = ramp(256, 257);
    CHECK(load_gamma(rig.io, 0, GammaMode::Legacy8, view(table), true) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x18A004) == 0x010101 && rig.mmio.peek(0x18A3FC) == 0xFFFFFF);
    Rig chv(Platform::Cherryview);
    chv.mmio.poke(0x186030, 0x80000000);
    CHECK(load_gamma(chv.io, 2, GammaMode::Legacy8, view(table)) == DisplayStatus::Ok && chv.mmio.peek(0x18C3FC) == 0xFFFFFF);
    CHECK(load_gamma(chv.io, 3, GammaMode::Legacy8, view(table), true) == DisplayStatus::InvalidArgument);
    Rig g33(Platform::G33);
    CHECK(load_gamma(g33.io, 0, GammaMode::Legacy10, view(ramp(129, 512)), true) == DisplayStatus::InvalidArgument);
    CHECK(set_gamma_mode(g33.io, 0, GammaMode::Legacy10) == DisplayStatus::InvalidArgument);
  }
}

static void test_pch_palettes() {
  {  // Sandy Bridge precision palette: PREC_PALETTE(B, i) at 0x4C000; TRANSCONF gamma field 1.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    const std::vector<Rgb16> table = ramp(1024, 64);
    CHECK(load_gamma(rig.io, 1, GammaMode::Precision10, view(table)) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x4C004) == ((1u << 20) | (1u << 10) | 1u) && rig.mmio.peek(0x4CFFC) == 0x3FFFFFFF);
    CHECK(set_gamma_mode(rig.io, 1, GammaMode::Precision10) == DisplayStatus::Ok && rig.mmio.peek(0x71008) == 0x01000000);
    CHECK(load_gamma(rig.io, 1, GammaMode::Split, view(table)) == DisplayStatus::InvalidArgument);
    CHECK(load_gamma(rig.io, 0, GammaMode::Legacy8, view(ramp(256, 257))) == DisplayStatus::Ok && rig.mmio.peek(0x4A3FC) == 0xFFFFFF);
  }
  {  // Ivy Bridge: the index with auto increment (and split mode), then 1024 data words; TRANSCONF gamma field 3 for split.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    const std::vector<Rgb16> table = ramp(1024, 64);
    CHECK(load_gamma(rig.io, 1, GammaMode::Split, view(table)) == DisplayStatus::Ok);
    CHECK(rig.mmio.writes_to(0x4AC00).size() == 1 && rig.mmio.writes_to(0x4AC00)[0] == 0x80008000);
    const std::vector<uint64_t> data = rig.mmio.writes_to(0x4AC04);
    CHECK(data.size() == 1024 && data[1] == ((1u << 20) | (1u << 10) | 1u) && data[1023] == 0x3FFFFFFF);
    CHECK(set_gamma_mode(rig.io, 1, GammaMode::Split) == DisplayStatus::Ok && rig.mmio.peek(0x71008) == 0x03000000);
    CHECK(load_gamma(rig.io, 2, GammaMode::Precision10, view(table)) == DisplayStatus::Ok && rig.mmio.writes_to(0x4B400)[0] == 0x8000);
  }
  {  // Haswell: GAMMA_MODE; Legacy8 in LGC_PALETTE(C).
    Rig rig(Platform::Haswell, Pch::LynxPointH);
    CHECK(set_gamma_mode(rig.io, 1, GammaMode::Precision10) == DisplayStatus::Ok && rig.mmio.peek(0x4AC80) == 1);
    CHECK(set_gamma_mode(rig.io, 2, GammaMode::Split) == DisplayStatus::Ok && rig.mmio.peek(0x4B480) == 3);
    CHECK(rig.mmio.writes_to(0x72008).empty());
    CHECK(load_gamma(rig.io, 2, GammaMode::Legacy8, view(ramp(256, 257))) == DisplayStatus::Ok && rig.mmio.peek(0x4B3FC) == 0xFFFFFF);
    CHECK(set_gamma_mode(rig.io, 2, GammaMode::Legacy10) == DisplayStatus::InvalidArgument);
  }
}

static void test_pipe_csc() {
  {  // Ivy Bridge pipe B: identity, limited-range post-offsets 16/256, before gamma.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    PipeCsc csc;
    for (int32_t& o : csc.post_offsets) o = kFixedOne / 16;
    csc.before_gamma = true;
    CHECK(program_pipe_csc(rig.io, 1, csc) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x49110, 0x78003000}, {0x49114, 0x30000000}, {0x49118, 0x30007800}, {0x4911C, 0x30000000},
                                                 {0x49120, 0x30003000}, {0x49124, 0x78000000}, {0x49130, 0}, {0x49134, 0}, {0x49138, 0},
                                                 {0x49140, 0x100}, {0x49144, 0x100}, {0x49148, 0x100}, {0x49128, 2}}));
  }
  {  // Ironlake: no post-offset registers, the fixed sets through the mode bits.
    Rig rig(Platform::Ironlake, Pch::IbexPeak);
    PipeCsc csc;
    csc.post_offsets[0] = csc.post_offsets[2] = kFixedOne / 2;
    CHECK(program_pipe_csc(rig.io, 0, csc) == DisplayStatus::Ok && rig.mmio.peek(0x49028) == 0);
    csc.post_offsets[1] = kFixedOne / 16;
    CHECK(program_pipe_csc(rig.io, 0, csc) == DisplayStatus::Ok && rig.mmio.peek(0x49028) == 4);
    for (int32_t& o : csc.post_offsets) o = kFixedOne / 16;
    CHECK(program_pipe_csc(rig.io, 0, csc) == DisplayStatus::Ok && rig.mmio.peek(0x49028) == 5);
    for (int32_t& o : csc.post_offsets) o = 0;
    CHECK(program_pipe_csc(rig.io, 0, csc) == DisplayStatus::Ok && rig.mmio.peek(0x49028) == 1);
    CHECK(rig.mmio.writes_to(0x49040).empty());
    rig.mmio.clear_log();
    csc.post_offsets[0] = kFixedOne / 4;
    CHECK(program_pipe_csc(rig.io, 0, csc) == DisplayStatus::InvalidArgument && display_writes(rig.mmio).empty());
    Rig g45(Platform::G45);
    CHECK(program_pipe_csc(g45.io, 0, PipeCsc{}) == DisplayStatus::WrongPlatform);
    CHECK(program_pipe_csc(rig.io, 2, PipeCsc{}) == DisplayStatus::InvalidArgument);
  }
}

static void test_cgm_wgc_sprites() {
  {  // Cherryview pipe B CGM: degamma (14 bits), gamma (10 bits), identity CSC, mode last.
    Rig rig(Platform::Cherryview);
    const std::vector<Rgb16> degamma = ramp(65, 1024);
    const std::vector<Rgb16> gamma = ramp(257, 256);
    CgmTables t;
    t.degamma = view(degamma);
    t.gamma = view(gamma);
    CHECK(program_cgm(rig.io, 1, t) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0x1E8008) == 0x01000100 && rig.mmio.peek(0x1E800C) == 0x100);
    CHECK(rig.mmio.peek(0x1E8200) == 0x3FFF3FFF && rig.mmio.peek(0x1E8204) == 0x3FFF);
    CHECK(rig.mmio.peek(0x1E9008) == 0x00040004 && rig.mmio.peek(0x1E900C) == 4);
    CHECK(rig.mmio.peek(0x1E9800) == 0x03FF03FF);
    const auto all = display_writes(rig.mmio);
    CHECK(same_writes({all.end() - 6, all.end()}, {{0x1E9900, 0x1000}, {0x1E9904, 0}, {0x1E9908, 0x1000}, {0x1E990C, 0}, {0x1E9910, 0x1000}, {0x1E9A00, 7}}));
    // CSC only (the identity is loaded and the CSC kept on); a matrix with -0.5 in c1.
    rig.mmio.clear_log();
    const int32_t m[9] = {kFixedOne, -kFixedOne / 2, 0, 0, kFixedOne, 0, 0, 0, kFixedOne};
    CgmTables csc_only;
    csc_only.matrix = ArrayView<const int32_t>(m);
    CHECK(program_cgm(rig.io, 0, csc_only) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x1E7900, 0xF8001000}, {0x1E7904, 0}, {0x1E7908, 0x1000}, {0x1E790C, 0}, {0x1E7910, 0x1000}, {0x1E7A00, 2}}));
    // A decreasing table, a wrong size, a short matrix, another platform.
    rig.mmio.clear_log();
    std::vector<Rgb16> bad = gamma;
    bad[100].g = 0;
    CgmTables b;
    b.gamma = view(bad);
    CHECK(program_cgm(rig.io, 0, b) == DisplayStatus::InvalidArgument && display_writes(rig.mmio).empty());
    b.gamma = view(gamma).first(256);
    CHECK(program_cgm(rig.io, 0, b) == DisplayStatus::InvalidArgument);
    CgmTables shortm;
    shortm.matrix = ArrayView<const int32_t>(m).first(8);
    CHECK(program_cgm(rig.io, 0, shortm) == DisplayStatus::InvalidArgument && display_writes(rig.mmio).empty());
    Rig vlv(Platform::Valleyview);
    CHECK(program_cgm(vlv.io, 0, t) == DisplayStatus::WrongPlatform);
  }
  {  // Valleyview WGC pipe B: coefficients at 0x1E10B0.., then TRANSCONF_WGC_ENABLE; an empty matrix turns it off.
    Rig rig(Platform::Valleyview);
    const int32_t m[9] = {kFixedOne, -kFixedOne / 4, 0, 0, kFixedOne, 0, 0, 0, kFixedOne};
    CHECK(program_wgc(rig.io, 1, ArrayView<const int32_t>(m)) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x1E10B0, 0x0F000400}, {0x1E10B4, 0}, {0x1E10B8, 0x04000000}, {0x1E10BC, 0}, {0x1E10C0, 0}, {0x1E10C4, 0x400}, {0x1F1008, 0x8000}}));
    CHECK(program_wgc(rig.io, 1, {}) == DisplayStatus::Ok && rig.mmio.peek(0x1F1008) == 0);
    CHECK(program_wgc(rig.io, 1, ArrayView<const int32_t>(m).first(3)) == DisplayStatus::InvalidArgument);
    Rig chv(Platform::Cherryview);
    CHECK(program_wgc(chv.io, 0, ArrayView<const int32_t>(m)) == DisplayStatus::WrongPlatform);
  }
  {  // Cherryview pipe B sprite 1 CSC, BT.709.
    Rig rig(Platform::Cherryview);
    CHECK(program_chv_sprite_csc(rig.io, 1, YuvMatrix::Bt709) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x1EE900, 0}, {0x1EE904, 0}, {0x1EE908, 0}, {0x1EE90C, 0x10001932}, {0x1EE910, 0x78830000},
                                                 {0x1EE914, 0x7D011000}, {0x1EE918, 0x10000000}, {0x1EE91C, 0x1DB1}, {0x1EE920, 0x03FF0000},
                                                 {0x1EE924, 0x02000600}, {0x1EE928, 0x02000600}, {0x1EE92C, 0x03FF0000}, {0x1EE930, 0x03FF0000},
                                                 {0x1EE934, 0x03FF0000}}));
    CHECK(program_chv_sprite_csc(rig.io, 0, YuvMatrix::Bt601) == DisplayStatus::Ok && rig.mmio.peek(0x1ED90C) == 0x1000166F);
    CHECK(program_chv_sprite_csc(rig.io, 2, YuvMatrix::Bt601) == DisplayStatus::InvalidArgument);
    Rig vlv(Platform::Valleyview);
    CHECK(program_chv_sprite_csc(vlv.io, 0, YuvMatrix::Bt601) == DisplayStatus::WrongPlatform);
  }
  {  // Sprite colour controls: Valleyview pipe B sprite 1 (index 3).
    Rig rig(Platform::Valleyview);
    CHECK(program_sprite_color(rig.io, 1, 1, true) == DisplayStatus::Ok);
    CHECK(same_writes(display_writes(rig.mmio), {{0x1F24D0, 0x012C00ED}, {0x1F24D4, 0x92}}));
    CHECK(program_sprite_color(rig.io, 2, 0, true) == DisplayStatus::InvalidArgument);
    Rig chv(Platform::Cherryview);
    CHECK(program_sprite_color(chv.io, 2, 1, false) == DisplayStatus::Ok && chv.mmio.peek(0x1F26D0) == 0x01000000);
    Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
    CHECK(program_sprite_color(ivb.io, 0, 0, true) == DisplayStatus::WrongPlatform);
  }
}

int main() {
  test_encodings();
  test_gmch_palettes();
  test_pch_palettes();
  test_pipe_csc();
  test_cgm_wgc_sprites();
  if (g_failed) {
    printf("IntelDisplayLegacyColorTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyColorTest: all passed\n");
  return 0;
}
