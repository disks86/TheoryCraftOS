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

// Host test of the fragment shader payload (docs/Hardware/Intel/ExecutionUnitIsa.md 11.12.5, 11.12.6, 11.12.9; checklist item H2):
//   - layouts written out by hand for SIMD8, SIMD16 and SIMD32 of Gen7, Gen9, Gen12 with several polygons and Xe2, every refusal;
//   - setup data locations of both eras, the subspan register fields per generation;
//   - the pixel position code encoded, decoded and evaluated (region and vector immediate) against the 11.12.5 formula, the
//     interpolation code (PLN, MAD pairs) and flat inputs encoded per generation;
//   - the generated IZ table against rows written out by hand, the index bits, and the Gen4/Gen5 layouts with statistics and line
//     antialiasing.
#include <initializer_list>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFragmentPayload.hpp"

using namespace hardware::intel_eu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr PayloadBlock B(uint16_t first, uint16_t count) { return PayloadBlock{first, count}; }
constexpr uint8_t bit(Barycentric b) { return static_cast<uint8_t>(1u << static_cast<uint8_t>(b)); }
constexpr uint32_t kPP = static_cast<uint32_t>(Barycentric::PerspectivePixel), kLC = static_cast<uint32_t>(Barycentric::LinearCentroid);

FragmentPayloadRequest common(uint8_t simd) {
  FragmentPayloadRequest r;
  r.simd = simd;
  r.barycentric_modes = bit(Barycentric::PerspectivePixel) | bit(Barycentric::LinearCentroid);
  r.source_depth = true;
  r.sample_positions = true;
  r.input_coverage = true;
  r.constant_registers = 2;
  r.inputs = 3;
  return r;
}

void test_layouts() {
  // Gen9 SIMD16.
  const FragmentPayload a = fragment_payload(Generation::Gen9, common(16)).value();
  CHECK(a.header == B(0, 1) && a.subspans[0] == B(1, 1) && !a.subspans[1].present());
  CHECK(a.barycentric[kPP][0] == B(2, 4) && a.barycentric[kLC][0] == B(6, 4) && a.source_depth[0] == B(10, 2) &&
        a.sample_positions[0] == B(12, 1) && a.input_coverage[0] == B(13, 2) && a.constants == B(15, 2) && a.setup == B(17, 6) && a.total == 23);
  CHECK(!a.source_w[0].present() && !a.barycentric[0][1].present());
  // Gen9 SIMD32: both subspan registers first, then each half.
  const FragmentPayload b = fragment_payload(Generation::Gen9, common(32)).value();
  CHECK(b.subspans[0] == B(1, 1) && b.subspans[1] == B(2, 1));
  CHECK(b.barycentric[kPP][0] == B(3, 4) && b.barycentric[kLC][0] == B(7, 4) && b.source_depth[0] == B(11, 2) &&
        b.sample_positions[0] == B(13, 1) && b.input_coverage[0] == B(14, 2));
  CHECK(b.barycentric[kPP][1] == B(16, 4) && b.barycentric[kLC][1] == B(20, 4) && b.source_depth[1] == B(24, 2) &&
        b.sample_positions[1] == B(26, 1) && b.input_coverage[1] == B(27, 2) && b.constants == B(29, 2) && b.setup == B(31, 6) && b.total == 37);
  // SIMD8: one register per 8 channels, two per barycentric mode. Gen7 has the same order (positions before coverage).
  for (Generation g : {Generation::Gen7, Generation::Gen9}) {
    const FragmentPayload c = fragment_payload(g, common(8)).value();
    CHECK(c.barycentric[kPP][0] == B(2, 2) && c.barycentric[kLC][0] == B(4, 2) && c.source_depth[0] == B(6, 1) &&
          c.sample_positions[0] == B(7, 1) && c.input_coverage[0] == B(8, 1) && c.constants == B(9, 2) && c.setup == B(11, 6) && c.total == 17);
  }
  // Gen12 with two polygons: the per-polygon blocks after the halves, then the sample offsets.
  FragmentPayloadRequest m;
  m.barycentric_modes = bit(Barycentric::PerspectivePixel);
  m.depth_w_coefficients = m.perspective_planes = m.linear_planes = m.sample_offsets = true;
  m.polygons = 2;
  const FragmentPayload d = fragment_payload(Generation::Gen12, m).value();
  CHECK(d.barycentric[kPP][0] == B(2, 4) && d.depth_w_coefficients == B(6, 2) && d.perspective_planes == B(8, 2) && d.linear_planes == B(10, 2) &&
        d.sample_offsets == B(12, 1) && d.total == 13);
  // Xe2 SIMD32: 64-byte registers, the subspan data in each group's header register, positions and offsets once in the first group,
  // the depth/W coefficients sharing the perspective planes' block per polygon, setup data five components per register per polygon.
  FragmentPayloadRequest x;
  x.simd = 32;
  x.barycentric_modes = bit(Barycentric::PerspectivePixel);
  x.source_depth = x.source_w = x.input_coverage = x.sample_positions = x.sample_offsets = true;
  x.depth_w_coefficients = x.perspective_planes = x.linear_planes = true;
  x.polygons = 2;
  x.inputs = 3;
  x.constant_registers = 1;
  const FragmentPayload e = fragment_payload(Generation::Xe2, x).value();
  CHECK(e.header == B(0, 1) && e.subspans[0] == B(0, 1) && e.subspans[1] == B(1, 1));
  CHECK(e.barycentric[kPP][0] == B(2, 2) && e.source_depth[0] == B(4, 1) && e.source_w[0] == B(5, 1) && e.input_coverage[0] == B(6, 1) &&
        e.sample_positions[0] == B(7, 1) && e.sample_offsets == B(8, 1));
  CHECK(e.barycentric[kPP][1] == B(9, 2) && e.source_depth[1] == B(11, 1) && e.source_w[1] == B(12, 1) && e.input_coverage[1] == B(13, 1) &&
        !e.sample_positions[1].present());
  CHECK(e.depth_w_coefficients == B(14, 2) && e.perspective_planes == B(14, 2) && e.linear_planes == B(16, 2) && e.constants == B(18, 1) &&
        e.setup == B(19, 6) && e.total == 25);
  // Setup locations.
  const Optional<SetupLocation> s1 = fragment_setup_location(Generation::Xe2, x, e, 1, 2, 0);   // k = 6
  CHECK(s1.has_value() && s1.value() == SetupLocation{21, 12});
  CHECK(fragment_setup_location(Generation::Xe2, x, e, 1, 2, 1).value() == SetupLocation{22, 12});
  CHECK(fragment_setup_location(Generation::Xe2, x, e, 2, 3, 1).value() == SetupLocation{24, 12});   // k = 11
  CHECK(fragment_setup_location(Generation::Xe2, x, e, 0, 0, 0).value() == SetupLocation{19, 0});
  CHECK(!fragment_setup_location(Generation::Xe2, x, e, 3, 0, 0).has_value());
  CHECK(!fragment_setup_location(Generation::Xe2, x, e, 0, 4, 0).has_value());
  CHECK(!fragment_setup_location(Generation::Xe2, x, e, 0, 0, 2).has_value());
  const FragmentPayloadRequest ra = common(16);
  CHECK(fragment_setup_location(Generation::Gen9, ra, a, 2, 3, 0).value() == SetupLocation{22, 16});
  CHECK(fragment_setup_location(Generation::Gen9, ra, a, 0, 0, 0).value() == SetupLocation{17, 0});
  CHECK(fragment_setup_location(Generation::Gen9, ra, a, 1, 0, 0).value() == SetupLocation{19, 0});

  // Refusals.
  FragmentPayloadRequest r = common(16);
  CHECK(!fragment_payload(Generation::Gen6, r).has_value());   // input coverage from Gen7
  r.input_coverage = false;
  CHECK(fragment_payload(Generation::Gen6, r).has_value());
  CHECK(!fragment_payload(Generation::Gen5, r).has_value());
  r.sample_offsets = true;
  CHECK(!fragment_payload(Generation::Gen8, r).has_value() && fragment_payload(Generation::Gen9, r).has_value());
  r.sample_offsets = false;
  r.linear_planes = true;
  CHECK(!fragment_payload(Generation::Gen8, r).has_value());
  r.linear_planes = false;
  r.polygons = 2;
  r.inputs = 0;
  CHECK(!fragment_payload(Generation::Gen11, r).has_value() && fragment_payload(Generation::Gen12_5, r).has_value());
  r.inputs = 1;
  CHECK(!fragment_payload(Generation::Gen12, r).has_value() && fragment_payload(Generation::Xe2, r).has_value());
  r.polygons = 0;
  CHECK(!fragment_payload(Generation::Gen9, r).has_value());
  r.polygons = 9;
  CHECK(!fragment_payload(Generation::Xe2, r).has_value());
  r.polygons = 1;
  r.simd = 8;
  CHECK(!fragment_payload(Generation::Xe2, r).has_value() && fragment_payload(Generation::Gen12_5, r).has_value());
  r.simd = 24;
  CHECK(!fragment_payload(Generation::Gen9, r).has_value());
  r.simd = 16;
  r.barycentric_modes = 0x40;
  CHECK(!fragment_payload(Generation::Gen9, r).has_value());
  r.barycentric_modes = 0x3F;
  r.constant_registers = 120;
  CHECK(!fragment_payload(Generation::Gen9, r).has_value());   // past the thread's registers
}

void test_subspan_fields() {
  CHECK(subspan_field(Generation::Gen9, SubspanField::SampleIds, 1).value() == PayloadField{1, 0, 0, 16});
  CHECK(subspan_field(Generation::Xe2, SubspanField::SampleIds, 0).value() == PayloadField{0, 8, 0, 16});
  CHECK(subspan_field(Generation::Gen11, SubspanField::CoarsePixelSizeY, 2).value() == PayloadField{2, 0, 8, 8});
  CHECK(!subspan_field(Generation::Gen9, SubspanField::CoarsePixelSizeX, 1).has_value());
  CHECK(!subspan_field(Generation::Xe2, SubspanField::CoarsePixelSizeX, 0).has_value());
  CHECK(subspan_field(Generation::Gen9, SubspanField::BackFacing, 1).value() == PayloadField{0, 0, 15, 1});   // r0 DW0 bit 15
  CHECK(subspan_field(Generation::Gen12, SubspanField::BackFacing, 1).value() == PayloadField{1, 1, 15, 1});
  CHECK(subspan_field(Generation::Xe3, SubspanField::BackFacing, 1).value() == PayloadField{1, 9, 11, 1});
  CHECK(!subspan_field(Generation::Gen5, SubspanField::BackFacing, 1).has_value());
  CHECK(subspan_field(Generation::Gen12_5, SubspanField::RenderTargetArrayIndex, 1).value().mask() == 0x07FF0000u);
  CHECK(subspan_field(Generation::Xe2, SubspanField::RenderTargetArrayIndex, 0).value() == PayloadField{0, 9, 0, 11});
  CHECK(!subspan_field(Generation::Gen11, SubspanField::RenderTargetArrayIndex, 1).has_value());
  CHECK(subspan_field(Generation::Gen4, SubspanField::PixelMask, 1).value() == PayloadField{1, 7, 0, 16});
  CHECK(subspan_field(Generation::Xe2, SubspanField::PixelMask, 1).value() == PayloadField{1, 15, 0, 16});
  CHECK(subspan_x_word(Generation::Gen9, 0).value() == 4 && subspan_x_word(Generation::Gen9, 3).value() == 10);
  CHECK(subspan_x_word(Generation::Xe2, 0).value() == 20 && !subspan_x_word(Generation::Gen9, 4).has_value());
}

// Evaluates one channel of ADD dst:UW, src0<v;w,h>:UW, imm:V on a register of words.
uint32_t eval(const Instruction& inst, const uint16_t* words, uint32_t channel) {
  const Operand& s = inst.src[0];
  const uint32_t row = channel / s.region.width, col = channel % s.region.width;
  const uint32_t index = s.subnr / 2u + row * s.region.vstride + col * s.region.hstride;
  int32_t v = static_cast<int32_t>((inst.src[1].imm >> (4 * channel)) & 0xFu);
  if (v >= 8) v -= 16;
  return static_cast<uint32_t>(words[index] + v) & 0xFFFFu;
}

void test_pixel_positions() {
  uint16_t words[16] = {};
  const uint16_t xs[4] = {100, 102, 200, 202}, ys[4] = {50, 50, 60, 62};
  for (uint32_t s = 0; s < 4; ++s) {
    words[4 + 2 * s] = xs[s];
    words[5 + 2 * s] = ys[s];
  }
  for (Generation g : {Generation::Gen4, Generation::G45, Generation::Gen5, Generation::Gen6, Generation::Gen7, Generation::Gen8,
                       Generation::Gen9, Generation::Gen11, Generation::Gen12}) {
    const DeviceTraits d = default_device_traits(g);
    for (uint32_t pair = 0; pair < 2; ++pair) {
      const Optional<InstructionSequence> s = pixel_position_code(d, 1, pair, grf_dst(20, 0, Type::UW), grf_dst(21, 0, Type::UW));
      CHECK(s.has_value() && s.value().count == 2);
      if (!s.has_value()) continue;
      for (uint32_t axis = 0; axis < 2; ++axis) {
        const Instruction& inst = s.value().items[axis];
        Word128 word;
        CHECK(encode(d, inst, word) == EncodeStatus::Ok);
        Instruction back;
        CHECK(decode(d, word, back) == DecodeStatus::Ok && back == inst);
        CHECK(inst.src[0].nr == 1 && inst.src[0].subnr == 2u * (4 + 4 * pair + axis));
        for (uint32_t ch = 0; ch < 8; ++ch) {
          const uint32_t sub = 2 * pair + ch / 4, q = ch % 4;   // subspan and its pixel: (X, Y), (X+1, Y), (X, Y+1), (X+1, Y+1)
          const uint32_t want = axis == 0 ? xs[sub] + (q & 1u) : ys[sub] + (q >> 1);
          CHECK(eval(inst, words, ch) == want);
        }
      }
    }
    CHECK(!pixel_position_code(d, 1, 2, grf_dst(20, 0, Type::UW), grf_dst(21, 0, Type::UW)).has_value());
    CHECK(!pixel_position_code(d, 1, 0, grf_dst(20, 0, Type::F), grf_dst(21, 0, Type::UW)).has_value());
  }
  CHECK(!pixel_position_code(default_device_traits(Generation::Gen12_5), 1, 0, grf_dst(20, 0, Type::UW), grf_dst(21, 0, Type::UW)).has_value());
}

void test_interpolation() {
  for (Generation g : {Generation::G45, Generation::Gen5, Generation::Gen6, Generation::Gen7, Generation::Gen8, Generation::Gen9}) {
    const DeviceTraits d = default_device_traits(g);
    const Optional<InstructionSequence> s = interpolate_code(d, grf_dst(30, 0, Type::F), SetupLocation{40, 16}, 4);
    CHECK(s.has_value() && s.value().count == 1);
    if (s.has_value()) {
      const Instruction& i = s.value().items[0];
      CHECK(i.op == Mnemonic::Pln && i.src[0].nr == 40 && i.src[0].subnr == 16 && i.src[1].nr == 4 && i.exec_size == 8);
    }
    const Optional<Instruction> f = flat_input_code(d, grf_dst(31, 0, Type::F), SetupLocation{40, 16});
    CHECK(f.has_value() && f.value().src[0].subnr == 28);   // the constant term, the fourth float
  }
  for (Generation g : {Generation::Gen11, Generation::Gen12, Generation::Gen12_5, Generation::Xe2, Generation::Xe3}) {
    const DeviceTraits d = default_device_traits(g);
    const bool xe2 = g >= Generation::Xe2;
    const Optional<InstructionSequence> s = interpolate_code(d, grf_dst(30, 0, Type::F), SetupLocation{40, static_cast<uint8_t>(xe2 ? 12 : 16)}, 4);
    CHECK(s.has_value() && s.value().count == 2);
    if (s.has_value()) {
      const Instruction& a = s.value().items[0];
      const Instruction& b = s.value().items[1];
      CHECK(a.op == Mnemonic::Mad && b.op == Mnemonic::Mad && a.exec_size == (xe2 ? 16 : 8));
      // Before Xe2: delta 1, delta 2, unused, constant; from Xe2: constant, delta 1, delta 2.
      CHECK(a.src[0].subnr == (xe2 ? 12 : 28) && a.src[1].nr == 4 && a.src[2].subnr == (xe2 ? 16 : 16));
      CHECK(b.src[0].nr == 30 && b.src[1].nr == 5 && b.src[2].subnr == (xe2 ? 20 : 20));
    }
    const Optional<Instruction> f = flat_input_code(d, grf_dst(31, 0, Type::F), SetupLocation{40, 12});
    CHECK(f.has_value() && f.value().src[0].subnr == (xe2 ? 12 : 24));
  }
  const DeviceTraits d4 = default_device_traits(Generation::Gen4);
  CHECK(!interpolate_code(d4, grf_dst(30, 0, Type::F), SetupLocation{40, 0}, 4).has_value());
  const DeviceTraits d9 = default_device_traits(Generation::Gen9);
  CHECK(!interpolate_code(d9, grf_dst(30, 0, Type::UD), SetupLocation{40, 0}, 4).has_value());
  CHECK(!interpolate_code(d9, grf_dst(30, 0, Type::F), SetupLocation{40, 2}, 4).has_value());
}

void test_gen4() {
  Gen4DepthState s;
  CHECK(iz_index(s) == 0);
  s.kill_or_alpha_test = s.depth_test = true;
  CHECK(iz_index(s) == 0x09);
  s = Gen4DepthState{};
  s.stencil_test = s.stencil_write = s.depth_write = true;
  CHECK(iz_index(s) == 0x34);
  // Rows written out by hand.
  struct Row { uint8_t index; IzMode mode; bool sd, to_rt, dd, ds; };
  for (const Row& r : {Row{0x00, IzMode::Promoted, false, false, false, false}, Row{0x05, IzMode::NonPromoted, true, true, false, false},
                       Row{0x0a, IzMode::Computed, false, true, true, false}, Row{0x25, IzMode::NonPromoted, true, true, false, true},
                       Row{0x31, IzMode::Computed, false, false, false, true}, Row{0x33, IzMode::Computed, false, true, false, true},
                       Row{0x35, IzMode::Computed, true, true, false, true}, Row{0x39, IzMode::Computed, true, true, true, true},
                       Row{0x3c, IzMode::Promoted, false, false, false, false}, Row{0x3f, IzMode::Computed, false, true, true, true}}) {
    const IzEntry& e = iz_entry(r.index);
    CHECK(e.mode == r.mode && e.source_depth_in_payload == r.sd && e.source_depth_to_rt == r.to_rt && e.dest_depth_in_payload == r.dd &&
          e.dest_stencil_in_payload == r.ds);
  }
  CHECK(&iz_entry(0x45) == &iz_entry(0x05));
  // Consistency of the generated table: a destination depth only where depth is computed; promoted entries have nothing.
  for (uint32_t i = 0; i < 64; ++i) {
    const IzEntry& e = iz_entry(static_cast<uint8_t>(i));
    if (e.mode == IzMode::Promoted) CHECK(!e.source_depth_in_payload && !e.source_depth_to_rt && !e.dest_depth_in_payload && !e.dest_stencil_in_payload);
    if (e.dest_depth_in_payload) CHECK(e.mode == IzMode::Computed);
  }

  Gen4FragmentRequest r;
  r.depth.kill_or_alpha_test = r.depth.depth_test = true;   // 0x09: promoted
  r.constant_registers = 1;
  r.inputs = 2;
  for (Generation g : {Generation::Gen4, Generation::G45, Generation::Gen5}) {
    const Gen4FragmentPayload a = gen4_fragment_payload(g, r).value();
    CHECK(a.header == B(0, 1) && a.subspans == B(1, 1) && !a.source_depth.present() && !a.aa_dest_stencil.present() &&
          !a.dest_depth.present() && a.constants == B(2, 1) && a.setup == B(3, 4) && a.total == 7 && !a.source_depth_to_rt);
  }
  r.statistics = true;   // promoted with the kill bit and statistics: the source depth comes and goes to the render target
  const Gen4FragmentPayload b = gen4_fragment_payload(Generation::Gen5, r).value();
  CHECK(b.source_depth == B(2, 2) && b.constants == B(4, 1) && b.source_depth_to_rt);
  Gen4FragmentRequest c;
  c.depth.computed_depth = c.depth.depth_test = c.depth.stencil_test = true;   // 0x2a
  const Gen4FragmentPayload e = gen4_fragment_payload(Generation::Gen4, c).value();
  CHECK(!e.source_depth.present() && e.aa_dest_stencil == B(2, 1) && e.dest_depth == B(3, 2) && e.total == 5 && e.source_depth_to_rt);
  c.reads_source_depth = true;
  c.line_aa = LineAntialiasing::Sometimes;
  const Gen4FragmentPayload f = gen4_fragment_payload(Generation::Gen4, c).value();
  // The register holds the destination stencil (0x2a): it is always sent, no run-time choice.
  CHECK(f.source_depth == B(2, 2) && f.aa_dest_stencil == B(4, 1) && f.dest_depth == B(5, 2) && !f.runtime_aa_select);
  Gen4FragmentRequest so;
  so.line_aa = LineAntialiasing::Sometimes;   // 0x00: no stencil in the payload, so r1.6 bit 26 decides
  const Gen4FragmentPayload sa = gen4_fragment_payload(Generation::Gen5, so).value();
  CHECK(sa.aa_dest_stencil == B(2, 1) && sa.runtime_aa_select && sa.total == 3);
  Gen4FragmentRequest l;
  l.line_aa = LineAntialiasing::Always;
  const Gen4FragmentPayload h = gen4_fragment_payload(Generation::G45, l).value();
  CHECK(h.aa_dest_stencil == B(2, 1) && !h.runtime_aa_select && h.total == 3);
  CHECK(!gen4_fragment_payload(Generation::Gen6, l).has_value());
  l.line_aa = static_cast<LineAntialiasing>(3);
  CHECK(!gen4_fragment_payload(Generation::Gen5, l).has_value());
  CHECK(kGen4LineAaBit.mask() == 1u << 26 && kGen4LineAaBit.reg == 1 && kGen4LineAaBit.dword == 6);
  CHECK(kGen4BackFacingBit.mask() == 1u << 31 && kGen4BackFacingBit.reg == 1 && kGen4BackFacingBit.dword == 6);
}

}  // namespace

int main() {
  test_layouts();
  test_subspan_fields();
  test_pixel_positions();
  test_interpolation();
  test_gen4();
  if (g_failed) {
    printf("IntelEuFragmentPayloadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuFragmentPayloadTest: all passed\n");
  return 0;
}
