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

// Host test of the renderer's internal passes (docs/Hardware/Qualcomm/AdrenoA2xx.md 11 "Helper buffer", "Shaders and program state", "Clears"): the
// integer float helpers against the host FPU, the helper buffer, the four internal programs (decoded back, built with memory failing at every
// allocation), the program state packets, the A22x and A20x clears register by register in order, the A20x fast clear's passes for every buffer
// combination and its packets, and every refusal.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxClear.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;
using adreno_cs::Generation;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

uint32_t bits_of(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

// One decoded PM4 item: a register write (type 0, or CP_SET_CONSTANT type 4, one item per register) or another type-3 packet.
struct Item {
  bool is_reg = false;
  uint32_t reg = 0, value = 0;           // register writes
  uint32_t opcode = 0;                   // packets
  std::vector<uint32_t> payload;
};
std::vector<Item> parse(const List<uint32_t>& list) {
  std::vector<Item> items;
  const ArrayView<const uint32_t> w = list.view();
  for (uint64_t i = 0; i < w.size();) {
    const uint32_t h = w[i];
    const uint32_t count = (h >> 16 & 0x3FFF) + 1;
    if ((h >> 30) == 0) {
      for (uint32_t k = 0; k < count; ++k) items.push_back({true, (h & 0x7FFF) + k, w[i + 1 + k], 0, {}});
    } else {
      const uint32_t opcode = h >> 8 & 0xFF;
      std::vector<uint32_t> payload(w.data() + i + 1, w.data() + i + 1 + count);
      if (opcode == 0x2d && (payload[0] >> 16) == 4) {
        for (uint32_t k = 1; k < count; ++k) items.push_back({true, 0x2000 + (payload[0] & 0x7FF) + k - 1, payload[k], 0, {}});
      } else {
        items.push_back({false, 0, 0, opcode, payload});
      }
    }
    i += 1 + count;
  }
  return items;
}
struct Want {
  uint32_t reg_or_opcode;
  uint32_t value;
  bool is_reg;
};
Want R(uint32_t reg, uint32_t value) { return {reg, value, true}; }
Want P(uint32_t opcode) { return {opcode, 0, false}; }
// The items from `from` match `want` in order.
bool matches(const std::vector<Item>& items, size_t from, const std::vector<Want>& want) {
  if (from + want.size() > items.size()) return false;
  for (size_t i = 0; i < want.size(); ++i) {
    const Item& it = items[from + i];
    const Want& w = want[i];
    if (it.is_reg != w.is_reg) {
      printf("  item %zu: kind differs\n", from + i);
      return false;
    }
    if (w.is_reg && (it.reg != w.reg_or_opcode || it.value != w.value)) {
      printf("  item %zu: reg 0x%x = 0x%x, expected 0x%x = 0x%x\n", from + i, it.reg, it.value, w.reg_or_opcode, w.value);
      return false;
    }
    if (!w.is_reg && it.opcode != w.reg_or_opcode) {
      printf("  item %zu: opcode 0x%x, expected 0x%x\n", from + i, it.opcode, w.reg_or_opcode);
      return false;
    }
  }
  return true;
}

void test_float_helpers() {
  // Against the FPU: both operands below 2^24 are exact floats, and IEEE division rounds correctly.
  uint32_t seed = 12345;
  for (uint32_t i = 0; i < 20000; ++i) {
    seed = seed * 1103515245u + 12345u;
    const uint32_t num = (seed >> 8) & 0xFFFFFF;
    seed = seed * 1103515245u + 12345u;
    const uint32_t den = ((seed >> 8) & 0xFFFFFF) | 1u;
    if (num == 0) continue;
    const uint32_t want = bits_of(static_cast<float>(num) / static_cast<float>(den));
    if (float_bits_of_ratio(num, den) != want) {
      printf("ratio %u / %u: 0x%x, expected 0x%x\n", num, den, float_bits_of_ratio(num, den), want);
      ++g_failed;
      break;
    }
  }
  CHECK_EQ(float_bits_of_ratio(255, 255), kFloatOne);
  CHECK_EQ(float_bits_of_ratio(1, 2), 0x3F000000u);
  CHECK_EQ(float_bits_of_ratio(8191, 2), bits_of(4095.5f));
  CHECK_EQ(float_bits_of_ratio(0, 7), 0);
  CHECK_EQ(float_bits_of_uint(4096), kFloat4096);
  CHECK_EQ(float_bits_of_uint(0xFFFFFFFFu), bits_of(4294967296.0f));      // rounds up to 2^32
  CHECK_EQ(float_bits_of_uint(16777217u), bits_of(16777216.0f));          // a tie: to even
  CHECK_EQ(float_bits_of_uint(16777219u), bits_of(16777220.0f));          // a tie: to even (up)
  CHECK_EQ(float_bits_of_ratio(1, 0xFFFFFFFFu), bits_of(static_cast<float>(1.0 / 4294967295.0)));
  CHECK_EQ(float_bits_of_ratio(0xFFFFFF, 0xFFFFFF), kFloatOne);

  // floor(f x scale): exact, as the double product.
  for (uint32_t i = 0; i < 20000; ++i) {
    seed = seed * 1103515245u + 12345u;
    const float f = static_cast<float>(seed >> 8) / 16777216.0f;
    const uint32_t want = static_cast<uint32_t>(static_cast<double>(f) * 16777215.0);
    const Optional<uint32_t> got = unit_float_times(bits_of(f), 0xFFFFFF);
    if (!got || got.value() != want) {
      printf("unit_float_times(%a): wrong\n", static_cast<double>(f));
      ++g_failed;
      break;
    }
  }
  CHECK_EQ(unit_float_times(kFloatOne, 0xFFFFFF).value(), 0xFFFFFF);
  CHECK_EQ(unit_float_times(kFloatOne, 0xFFFFFFFFu).value(), 0xFFFFFFFFu);
  CHECK_EQ(unit_float_times(0x3F000000u, 0xFFFF).value(), 0x7FFF);
  CHECK_EQ(unit_float_times(0x80000000u, 0xFFFF).value(), 0);   // -0
  CHECK_EQ(unit_float_times(1, 0xFFFFFFFFu).value(), 0);         // the smallest denormal
  CHECK(!unit_float_times(bits_of(-0.5f), 0xFFFF));
  CHECK(!unit_float_times(kFloatOne + 1, 0xFFFF));
  CHECK(!unit_float_times(0x7F800000u, 0xFFFF));
  CHECK(!unit_float_times(0x7FC00000u, 0xFFFF));
}

void test_helper_buffer() {
  uint32_t b[18] = {};
  CHECK(helper_buffer_contents(ArrayView<uint32_t>(b, 18), 0x00200100u));
  const float want[15] = {-1, 1, 1, 1, 1, 1, -1, -1, 1, 0, 0, 1, 0, 0, 1};
  for (uint32_t i = 0; i < 15; ++i) CHECK_EQ(b[i], bits_of(want[i]));
  CHECK_EQ(b[15], 0x00200100u);
  CHECK(b[16] == 0 && b[17] == 0);
  CHECK(!helper_buffer_contents(ArrayView<uint32_t>(b, 17), 0));
}

void test_programs(DmaArena& arena) {
  InternalPrograms programs(arena);
  CHECK(!programs.built());
  CHECK(programs.build() == isa::ProgramError::None);
  CHECK(programs.built());
  namespace sf = reg::e::a2xx_sq_surfaceformat;
  isa::Program p(arena);
  // Solid VS: fetch R1 from 26.0 (32_32_32_FLOAT, stride 12, XYZ1), export position and parameter 0.
  CHECK(isa::decode_program(programs.solid_vs.words.view(), p) == isa::ProgramError::None);
  CHECK_EQ(p.slots.count(), 3);
  CHECK(p.slots[0].kind == isa::SlotKind::VertexFetch && p.slots[0].vertex.const_index == 26 && p.slots[0].vertex.const_index_sel == 0);
  CHECK(p.slots[0].vertex.format == sf::kFmt32_32_32Float && p.slots[0].vertex.stride == 12 && p.slots[0].vertex.dst_swizzle == 0xA88);
  CHECK(p.slots[1].alu.export_data && p.slots[1].alu.vector_dest == isa::kExportVsPosition && p.slots[1].alu.src[0].index == 1);
  CHECK(p.slots[2].alu.export_data && p.slots[2].alu.vector_dest == 0);
  CHECK(p.cf[1].opcode == isa::kCfAlloc && p.cf[1].buffer_select == isa::kBufferSqPosition);
  CHECK(p.cf[3].opcode == isa::kCfAlloc && p.cf[3].buffer_select == isa::kBufferSqParameterPixel);
  CHECK_EQ(programs.solid_vs.info.highest_register, 1);
  // Blit VS: also R2 from 26.1 (32_32_FLOAT, stride 8, XY01) as parameter 0.
  CHECK(isa::decode_program(programs.blit_vs.words.view(), p) == isa::ProgramError::None);
  CHECK_EQ(p.slots.count(), 4);
  CHECK(p.slots[1].vertex.const_index_sel == 1 && p.slots[1].vertex.format == sf::kFmt32_32Float && p.slots[1].vertex.dst_swizzle == 0xB08);
  CHECK(p.slots[1].vertex.mini_fetch && p.slots[1].vertex.prefetch_count == 2);
  CHECK(p.slots[3].alu.src[0].index == 2 && p.slots[3].alu.vector_dest == 0);
  // Solid PS: colour 0 = C0, no registers.
  CHECK(isa::decode_program(programs.solid_ps.words.view(), p) == isa::ProgramError::None);
  CHECK_EQ(p.slots.count(), 1);
  CHECK(!p.slots[0].alu.src[0].is_register && p.slots[0].alu.src[0].index == 0 && p.slots[0].alu.export_data);
  CHECK_EQ(programs.solid_ps.info.highest_register, -1);
  CHECK_EQ(program_regs_field(programs.solid_ps.info.highest_register), 0x80);
  // Blit PS: R0 = texture 0 at R0, point, BASEMAP, 2D; export R0.
  CHECK(isa::decode_program(programs.blit_ps.words.view(), p) == isa::ProgramError::None);
  CHECK(p.slots[0].kind == isa::SlotKind::TextureFetch && p.slots[0].texture.const_index == 0 && p.slots[0].texture.mip_filter == isa::kTexFilterBasemap);
  CHECK(p.slots[1].alu.src[0].is_register && p.slots[1].alu.src[0].index == 0);
  CHECK(p.cf[1].opcode == isa::kCfAlloc && p.cf[2].opcode == isa::kCfExecEnd && p.cf[2].serialize == 2);

  // Program state.
  List<uint32_t> out(arena);
  {
    StreamWriter w(Generation::A2xx, out);
    emit_program(w, programs.solid_vs, programs.solid_ps);
    CHECK(w.ok());
  }
  const std::vector<Item> items = parse(out);
  CHECK(items.size() == 5);
  CHECK(items[0].opcode == 0x2b && items[0].payload[0] == 0 && items[0].payload[1] == programs.solid_vs.words.count());
  CHECK(items[1].opcode == 0x2b && items[1].payload[0] == 1 && items[1].payload[1] == programs.solid_ps.words.count());
  CHECK(matches(items, 2, {R(reg::kSqProgramCntl, 0x10030000u | 1u | 0x80u << 8), R(reg::kSqContextMisc, 1u << 2), R(reg::kSqInterpolatorCntl, 0xFFFFFFFFu)}));
  {
    List<uint32_t> o(arena);
    StreamWriter w(Generation::A2xx, o);
    emit_program(w, programs.solid_vs, programs.solid_ps, ProgramState{0, 0});
    CHECK(!w.ok() && o.count() == 0);
    StreamWriter w2(Generation::A2xx, o);
    emit_program(w2, programs.solid_vs, programs.solid_ps, ProgramState{1, 16});
    CHECK(!w2.ok() && o.count() == 0);
  }

  // Memory failure at every allocation of build(): an error, and nothing left behind once the programs go.
  const uint64_t heap = arena.live_heap_allocations();
  bool built = false;
  for (uint32_t n = 0; n < 128 && !built; ++n) {
    InternalPrograms q(arena);
    arena.fail_after(n);
    const isa::ProgramError error = q.build();
    arena.clear_failures();
    built = error == isa::ProgramError::None;
    CHECK(built == q.built());
    CHECK(built || error == isa::ProgramError::OutOfMemory);
  }
  CHECK(built);
  CHECK_EQ(arena.live_heap_allocations(), heap);
}

constexpr uint32_t kHelper = 0x01002000u;

std::vector<Want> common_state(bool color, bool depth, bool stencil, bool msaa, uint32_t sw, uint32_t sh, uint32_t vx, uint32_t vy) {
  uint32_t dc = 0;
  if (depth) dc |= 7u << 4 | 1u << 1 | 1u << 2 | 1u << 3;
  if (stencil) dc |= 7u << 8 | 1u << 0 | 2u << 14;
  return {
      R(reg::kVgtIndxOffset, 0), R(reg::kTcCntlStatus, 1), R(reg::kRbDepthcontrol, dc), R(reg::kRbColorcontrol, 7u | 1u << 5 | 12u << 8),
      R(reg::kPaClClipCntl, 0), R(reg::kPaSuScModeCntl, 1u << 19 | 2u << 5 | 2u << 8 | (msaa ? 1u << 15 : 0u)), R(reg::kPaScAaMask, 0xFFFF),
      R(reg::kRbColorMask, color ? 0xFu : 0u), R(reg::kRbBlendControl, 0), R(reg::kPaScWindowScissorTl, 0), R(reg::kPaScWindowScissorBr, sw | sh << 16),
      R(reg::kPaClVportXscale, vx), R(reg::kPaClVportXoffset, vx), R(reg::kPaClVportYscale, vy), R(reg::kPaClVportYoffset, vy),
  };
}
// The program and the helper-vertex packets come first: 2 IM_LOADs, 3 program registers, 1 fetch-constant SET_CONSTANT.
constexpr size_t kPreamble = 6;

void test_clears(DmaArena& arena) {
  InternalPrograms programs(arena);
  CHECK(programs.build() == isa::ProgramError::None);
  ClearRequest r;
  r.color = r.depth = r.stencil = true;
  r.color_rgba8 = 0x80FF4000u;
  r.color_floats[0] = bits_of(0.25f);
  r.color_floats[1] = bits_of(0.5f);
  r.color_floats[2] = bits_of(0.75f);
  r.color_floats[3] = kFloatOne;
  r.depth_bits = 0x3F000000u;   // 0.5
  r.stencil_value = 0x5A;
  r.width = 801;
  r.height = 480;
  const uint32_t vx = bits_of(400.5f), vy = bits_of(240.0f);

  // A22x.
  List<uint32_t> out(arena);
  {
    StreamWriter w(Generation::A2xx, out);
    emit_clear(w, chip_info(Model::A220), r, programs, kHelper);
    CHECK(w.ok());
  }
  std::vector<Item> items = parse(out);
  CHECK(items[5].opcode == 0x2d && items[5].payload[0] == (0x00010000u | 6 * 26) && items[5].payload[1] == (kHelper | 3) && items[5].payload[2] == 36);
  CHECK(matches(items, kPreamble, common_state(true, true, true, false, 801, 480, vx, vy)));
  std::vector<Want> tail = {
      R(reg::kClearColor, 0x80FF4000u), R(reg::kRbCopyControl, 1u << 3 | 0xFu << 4), R(reg::kRbDepthClear, 0x7FFFFFu << 8 | 0x5A),
      R(reg::kVgtMaxVtxIndx, 3), R(reg::kVgtMinVtxIndx, 0), R(reg::kRbStencilrefmaskBf, 0xFFFF0000u), R(reg::kRbStencilrefmask, 0xFFFF0000u),
      R(reg::kA220RbLrzVscControl, 0x84), R(reg::kVgtVertexReuseBlockCntl, 0x28F), P(0x22), R(reg::kRbCopyControl, 0),
      R(reg::kA220RbLrzVscControl, 0), R(reg::kVgtVertexReuseBlockCntl, 0x3B)};
  CHECK(matches(items, kPreamble + 15, tail));
  CHECK_EQ(items.size(), kPreamble + 15 + tail.size());
  const Item& draw = items[kPreamble + 15 + 9];
  CHECK(draw.payload.size() == 3 && draw.payload[0] == 0 && draw.payload[1] == (8u | 2u << 6 | 1u << 14) && draw.payload[2] == 3);

  // A22x masks and values: 16-bit depth, stencil only, colour only.
  CHECK_EQ(a22x_clear_mask(DepthFormat::D16, true, false), 0xF);
  CHECK_EQ(a22x_clear_mask(DepthFormat::D24S8, true, false), 0xE);
  CHECK_EQ(a22x_clear_mask(DepthFormat::D24S8, false, true), 0x1);
  CHECK_EQ(a22x_depth_clear_value(DepthFormat::D16, kFloatOne, 0).value(), 0xFFFFFFFFu);
  CHECK_EQ(a22x_depth_clear_value(DepthFormat::D24S8, kFloatOne, 0xFF).value(), 0xFFFFFFFFu);
  CHECK(!a22x_depth_clear_value(DepthFormat::D24S8, bits_of(1.5f), 0));
  {
    ClearRequest c = r;
    c.depth = c.stencil = false;
    List<uint32_t> o(arena);
    StreamWriter w(Generation::A2xx, o);
    emit_clear(w, chip_info(Model::A225), c, programs, kHelper);
    CHECK(w.ok());
    const std::vector<Item> it = parse(o);
    CHECK(matches(it, kPreamble, common_state(true, false, false, false, 801, 480, vx, vy)));
    CHECK(matches(it, kPreamble + 15, {R(reg::kClearColor, 0x80FF4000u), R(reg::kVgtMaxVtxIndx, 3)}));   // no RB_COPY_CONTROL / RB_DEPTH_CLEAR
  }
  {
    ClearRequest c = r;
    c.color = c.depth = false;
    List<uint32_t> o(arena);
    StreamWriter w(Generation::A2xx, o);
    emit_clear(w, chip_info(Model::A220), c, programs, kHelper);
    CHECK(w.ok());
    const std::vector<Item> it = parse(o);
    CHECK(matches(it, kPreamble + 15, {R(reg::kClearColor, 0x80FF4000u), R(reg::kRbCopyControl, 1u << 3 | 1u << 4), R(reg::kRbDepthClear, 0x5A)}));
  }

  // A20x: colour in PS C0, depth in the viewport Z offset, stencil in the reference, a wait after the draw.
  out.clear();
  {
    StreamWriter w(Generation::A2xx, out);
    emit_clear(w, chip_info(Model::A200), r, programs, kHelper);
    CHECK(w.ok());
  }
  items = parse(out);
  CHECK(matches(items, kPreamble, common_state(true, true, true, false, 801, 480, vx, vy)));
  const Item& c0 = items[kPreamble + 15];
  CHECK(c0.opcode == 0x2d && c0.payload.size() == 5 && c0.payload[0] == 0x480 && c0.payload[1] == bits_of(0.25f) && c0.payload[4] == kFloatOne);
  CHECK(matches(items, kPreamble + 16,
                {R(reg::kPaClVportZscale, 0), R(reg::kPaClVportZoffset, 0x3F000000u), R(reg::kRbStencilrefmaskBf, 0xFFFF005Au),
                 R(reg::kRbStencilrefmask, 0xFFFF005Au), P(0x22), P(0x26)}));
  CHECK_EQ(items.size(), kPreamble + 22);
  CHECK(items[kPreamble + 20].payload.size() == 2 && items[kPreamble + 20].payload[1] == (8u | 2u << 6 | 3u << 16));

  // Refusals: nothing appended.
  const auto refused = [&](const ClearRequest& bad, Model model, uint32_t helper = kHelper, const InternalPrograms* p = nullptr) {
    List<uint32_t> o(arena);
    StreamWriter w(Generation::A2xx, o);
    emit_clear(w, chip_info(model), bad, p ? *p : programs, helper);
    return !w.ok() && o.count() == 0;
  };
  ClearRequest bad = r;
  bad.color = bad.depth = bad.stencil = false;
  CHECK(refused(bad, Model::A220));
  bad = r;
  bad.width = 0;
  CHECK(refused(bad, Model::A220));
  bad = r;
  bad.height = 0x8000;
  CHECK(refused(bad, Model::A200));
  bad = r;
  bad.depth_bits = bits_of(-0.25f);
  CHECK(refused(bad, Model::A220));
  bad = r;
  bad.depth_format = DepthFormat::D16;   // stencil without a stencil buffer
  CHECK(refused(bad, Model::A220));
  CHECK(refused(r, Model::A220, kHelper + 2));
  InternalPrograms unbuilt(arena);
  CHECK(refused(r, Model::A220, kHelper, &unbuilt));
}

void test_fast_clear(DmaArena& arena) {
  InternalPrograms programs(arena);
  CHECK(programs.build() == isa::ProgramError::None);
  const ChipInfo& a200 = chip_info(Model::A200);
  ClearRequest r;
  r.color = r.depth = r.stencil = true;
  r.depth_bits = kFloatOne;
  r.stencil_value = 0x12;
  r.width = 256;
  r.height = 256;
  FastClearTile tile;
  tile.bin_w = 256;
  tile.bin_h = 96;
  tile.color_cpp = 4;
  tile.depth_cpp = 4;
  tile.gmem = gmem_tile_layout(4, 4, 256, 96, true);
  CHECK_EQ(tile.gmem.depth_base, 96 * 1024);   // 256 x 96 x 4 = 96 KiB, aligned to 32 KiB
  tile.surface_info = 256;
  tile.color_info = 5;
  tile.depth_info = (96u * 1024 >> 12) << 12 | 1;

  CHECK(fast_clear_usable(a200, r, tile));
  CHECK(!fast_clear_usable(chip_info(Model::A220), r, tile));
  FastClearPass passes[2];
  // Same size, both cleared: one pass of align(256 x 96 x 4 x 2, 32 KiB) / 1024 = 192 lines.
  CHECK_EQ(fast_clear_passes(r, tile, 0x11223344u, passes), 1);
  CHECK(passes[0].lines == 192 && passes[0].color_base == 0 && passes[0].depth_base == 96 * 1024);
  CHECK(passes[0].color_value == 0x11223344u && passes[0].depth_value == (0xFFFFFFu << 8 | 0x12));
  // Colour only: a pass of its own, both halves the colour.
  ClearRequest c = r;
  c.depth = c.stencil = false;
  CHECK_EQ(fast_clear_passes(c, tile, 0x11223344u, passes), 1);
  CHECK(passes[0].lines == 96 && passes[0].color_base == 0 && passes[0].depth_base == 48 * 1024 && passes[0].depth_value == 0x11223344u);
  // Depth and stencil only.
  c = r;
  c.color = false;
  CHECK_EQ(fast_clear_passes(c, tile, 0, passes), 1);
  CHECK(passes[0].lines == 96 && passes[0].color_base == 96 * 1024 && passes[0].depth_base == 144 * 1024 && passes[0].color_value == passes[0].depth_value);
  // Only depth or only stencil of a 24/8 buffer: no fast clear.
  c.stencil = false;
  CHECK(!fast_clear_usable(a200, c, tile));
  // Different sizes: 16-bit colour (duplicated) and 24/8 depth, two passes.
  FastClearTile t16 = tile;
  t16.color_cpp = 2;
  t16.gmem = gmem_tile_layout(2, 4, 256, 96, true);
  CHECK_EQ(fast_clear_passes(r, t16, 0xF800u, passes), 2);
  CHECK(passes[0].lines == 64 && passes[0].color_base == 0 && passes[0].depth_base == 32 * 1024 && passes[0].color_value == 0xF800F800u);
  CHECK(passes[1].lines == 96 && passes[1].color_base == t16.gmem.depth_base && passes[1].depth_base == t16.gmem.depth_base + 48 * 1024);
  // 16-bit depth: (depth x 0xffff) duplicated.
  CHECK_EQ(fast_clear_depth_value(DepthFormat::D16, 0x3F000000u, 0).value(), 0x7FFF7FFFu);
  CHECK_EQ(fast_clear_depth_value(DepthFormat::D24S8, 0x3F000000u, 3).value(), 0x7FFFFF03u);
  CHECK(!fast_clear_depth_value(DepthFormat::D16, bits_of(2.0f), 0));
  CHECK_EQ(fast_clear_color_value(0x12345678u, 4), 0x12345678u);

  // The packets: common state with MSAA, the AA config, the pass, then the reload of the tile state.
  List<uint32_t> out(arena);
  {
    StreamWriter w(Generation::A2xx, out);
    emit_fast_clear_a20x(w, a200, r, tile, 0xFF8040FFu, programs, kHelper);
    CHECK(w.ok());
  }
  const std::vector<Item> items = parse(out);
  CHECK(matches(items, kPreamble, common_state(true, true, true, true, 0x7FFF, 0x7FFF, kFloat4096, kFloat4096)));
  size_t at = kPreamble + 15;
  CHECK(matches(items, at, {R(reg::kPaScAaConfig, 3), R(reg::kPaScScreenScissorBr, 32u | 192u << 16), R(reg::kRbSurfaceInfo, 0x8020),
                            R(reg::kRbColorInfo, 5), R(reg::kRbDepthInfo, 24u << 12 | 1)}));
  at += 5;
  const Item& color = items[at];
  CHECK(color.opcode == 0x2d && color.payload[0] == 0x480);
  CHECK(color.payload[1] == kFloatOne && color.payload[2] == bits_of(64.0f / 255.0f) && color.payload[3] == bits_of(128.0f / 255.0f) &&
        color.payload[4] == kFloatOne);
  CHECK(matches(items, at + 1,
                {R(reg::kPaClVportZscale, 0), R(reg::kPaClVportZoffset, kFloatOne), R(reg::kRbStencilrefmaskBf, 0xFFFF0012u),
                 R(reg::kRbStencilrefmask, 0xFFFF0012u), P(0x22), P(0x26), R(reg::kPaScAaConfig, 0), P(0x2e), R(reg::kRbSurfaceInfo, 256),
                 R(reg::kRbColorInfo, 5), R(reg::kRbDepthInfo, tile.depth_info)}));
  const Item& load = items[at + 8];
  CHECK(load.payload.size() == 3 && load.payload[0] == kHelper && load.payload[1] == (0x00040000u | 0x0F) && load.payload[2] == 1);
  CHECK_EQ(items.size(), at + 12);

  // Two passes for the 16-bit colour tile.
  out.clear();
  {
    StreamWriter w(Generation::A2xx, out);
    emit_fast_clear_a20x(w, a200, r, t16, 0xF800u, programs, kHelper);
    CHECK(w.ok());
  }
  uint32_t draws = 0;
  for (const Item& it : parse(out)) draws += !it.is_reg && it.opcode == 0x22;
  CHECK_EQ(draws, 2);

  // Refusals.
  const auto refused = [&](const ChipInfo& chip, const ClearRequest& req, const FastClearTile& t) {
    List<uint32_t> o(arena);
    StreamWriter w(Generation::A2xx, o);
    emit_fast_clear_a20x(w, chip, req, t, 0, programs, kHelper);
    return !w.ok() && o.count() == 0;
  };
  CHECK(refused(chip_info(Model::A225), r, tile));
  c = r;
  c.stencil = false;
  CHECK(refused(a200, c, tile));
  FastClearTile bad = tile;
  bad.color_cpp = 8;
  CHECK(refused(a200, r, bad));
  bad = tile;
  bad.depth_cpp = 2;   // the request says 24/8
  CHECK(refused(a200, r, bad));
  bad = tile;
  bad.bin_w = 0;
  CHECK(refused(a200, r, bad));
  bad = tile;
  bad.gmem.depth_base = 0x1800;
  CHECK(refused(a200, r, bad));
  bad = tile;
  bad.bin_h = 0x7FFF;   // 512 x 32767 x 8 bytes of lines: more than the scissor holds
  bad.bin_w = 512;
  CHECK(refused(a200, r, bad));
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  test_float_helpers();
  test_helper_buffer();
  test_programs(arena);
  test_clears(arena);
  test_fast_clear(arena);
  CHECK_EQ(arena.live_heap_allocations(), heap);
  if (g_failed) {
    printf("AdrenoA2xxClearTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxClearTest: all passed\n");
  return 0;
}
