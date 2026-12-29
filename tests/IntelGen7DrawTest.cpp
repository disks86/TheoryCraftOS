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

// The draw-time rules of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11 in IntelGen7Draw, with the field positions written
// from the Commands companion's tables (not from the generated header): primitive restart per generation, the inclusive vertex-buffer
// end and Ivy Bridge's two bytes, the vertex fix-ups of Ivy Bridge and Bay Trail, the GS reorder bit, the sampler rules and border
// colour layouts, texture swizzle, the PS side-effect bits, stream output (offsets, the interleaved SO_DECL_LIST), indirect draws with
// draw-count predication run on a small MI_PREDICATE model, and the end of a batch; every emitter all-or-nothing at every room size.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Draw.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}
const uint16_t kChips[] = {0x0162, 0x0f31, 0x0416};   // Ivy Bridge GT2, Bay Trail, Haswell GT2

struct Out {
  std::vector<uint32_t> space;
  IntelMemCommandWriter w;
  explicit Out(size_t n = 256) : space(n, 0xdeadbeefu), w(ArrayView<uint32_t>(space.data(), space.size())) {}
  uint32_t operator[](size_t i) const { return space[i]; }
};

uint32_t bits(uint32_t v, uint32_t hi, uint32_t lo) { return (v >> lo) & ((hi - lo == 31) ? 0xffffffffu : ((1u << (hi - lo + 1)) - 1)); }

void test_index_buffer() {
  for (uint16_t d : kChips) {
    const Gen7Variant v = variant(d);
    IndexBuffer ib;
    ib.address = 0x10000;
    ib.bytes = 600;
    ib.format = IndexFormat::Word;
    ib.mocs = 3;
    bool sw = true;
    // Restart with the all-ones index.
    Out o;
    PrimitiveRestart r{true, 0xffff};
    CHECK(emit_index_buffer(o.w, v, ib, r, &sw) == MemStatus::Ok && !sw);
    CHECK(bits(o[0], 31, 16) == 0x780a && bits(o[0], 7, 0) == 1 && bits(o[0], 9, 8) == 1 && bits(o[0], 15, 12) == 3);
    CHECK(o[1] == 0x10000 && o[2] == 0x10000 + 600 - 1);   // inclusive end
    if (v.hsw()) {
      CHECK(bits(o[0], 10, 10) == 0);   // Haswell has no cut bit here
      CHECK(o.w.count() == 5 && o[3] == (0x780c0000u | 0u | (1u << 8)) && o[4] == 0xffff);
    } else {
      CHECK(bits(o[0], 10, 10) == 1 && o.w.count() == 3);
    }
    // Another cut index: Haswell does it, Ivy Bridge / Bay Trail need software.
    Out o2;
    r.cut_index = 7;
    CHECK(emit_index_buffer(o2.w, v, ib, r, &sw) == MemStatus::Ok);
    CHECK(sw == !v.hsw());
    if (v.hsw()) CHECK(o2[4] == 7 && bits(o2[3], 8, 8) == 1);
    else CHECK(bits(o2[0], 10, 10) == 0);
    // No restart.
    Out o3;
    CHECK(emit_index_buffer(o3.w, v, ib, PrimitiveRestart{}, &sw) == MemStatus::Ok && !sw);
    if (v.hsw()) CHECK(bits(o3[3], 8, 8) == 0);
    else CHECK(bits(o3[0], 10, 10) == 0);
    // Byte and dword formats' all-ones.
    ib.format = IndexFormat::Byte;
    Out o4;
    CHECK(emit_index_buffer(o4.w, v, ib, PrimitiveRestart{true, 0xff}, &sw) == MemStatus::Ok && !sw);
    ib.format = IndexFormat::Dword;
    Out o5;
    CHECK(emit_index_buffer(o5.w, v, ib, PrimitiveRestart{true, 0xffffffffu}, &sw) == MemStatus::Ok && !sw && bits(o5[0], 9, 8) == 2);
    // Refusals.
    IndexBuffer bad = ib;
    bad.address = 0x10002;   // dword indices need dword alignment
    CHECK(emit_index_buffer(o5.w, v, bad, PrimitiveRestart{}, &sw) == MemStatus::BadArgument);
    bad = ib;
    bad.bytes = 6;
    CHECK(emit_index_buffer(o5.w, v, bad, PrimitiveRestart{}, &sw) == MemStatus::BadArgument);
    bad.bytes = 0;
    CHECK(emit_index_buffer(o5.w, v, bad, PrimitiveRestart{}, &sw) == MemStatus::BadArgument);
    bad = ib;
    bad.address = 0xfffffffcu;
    bad.bytes = 8;
    CHECK(emit_index_buffer(o5.w, v, bad, PrimitiveRestart{}, &sw) == MemStatus::BadArgument);
    bad = ib;
    bad.mocs = 16;
    CHECK(emit_index_buffer(o5.w, v, bad, PrimitiveRestart{}, &sw) == MemStatus::BadArgument);
    // All or nothing.
    for (size_t room = 0; room < (v.hsw() ? 5u : 3u); ++room) {
      Out s(room);
      CHECK(emit_index_buffer(s.w, v, ib, PrimitiveRestart{true, 7}, &sw) == MemStatus::NoSpace && s.w.count() == 0 && !sw);
    }
  }
  CHECK(all_ones_index(IndexFormat::Byte) == 0xff && all_ones_index(IndexFormat::Word) == 0xffff && index_bytes(IndexFormat::Dword) == 4);
}

void test_vertex_buffers() {
  CHECK(vertex_buffer_allocation(variant(0x0162), 100) == 102);
  CHECK(vertex_buffer_allocation(variant(0x0f31), 100) == 100 && vertex_buffer_allocation(variant(0x0416), 100) == 100);
  CHECK(vertex_buffer_allocation(variant(0x0162), 0xffffffffu) == 0xffffffffu);
  VertexBuffer b[3];
  b[0] = {0, 0x1000, 96, 12, false, 0, false, 2};
  b[1] = {5, 0x2000, 64, 16, true, 3, false, 0};
  b[2] = {32, 0, 0, 0, false, 0, true, 0};
  Out o;
  CHECK(emit_vertex_buffers(o.w, ArrayView<const VertexBuffer>(b, 3)) == MemStatus::Ok && o.w.count() == 13);
  CHECK(bits(o[0], 31, 16) == 0x7808 && bits(o[0], 7, 0) == 11);
  CHECK(bits(o[1], 31, 26) == 0 && bits(o[1], 11, 0) == 12 && bits(o[1], 14, 14) == 1 && bits(o[1], 19, 16) == 2 && bits(o[1], 20, 20) == 0);
  CHECK(o[2] == 0x1000 && o[3] == 0x1000 + 95 && o[4] == 0);
  CHECK(bits(o[5], 31, 26) == 5 && bits(o[5], 20, 20) == 1 && o[7] == 0x2000 + 63 && o[8] == 3);
  CHECK(bits(o[9], 31, 26) == 32 && bits(o[9], 13, 13) == 1 && o[10] == 0 && o[11] == 0);
  // Refusals: duplicate index, index 33, pitch 2049, empty, wrap, none, 34 buffers.
  VertexBuffer dup[2] = {b[0], b[0]};
  CHECK(emit_vertex_buffers(o.w, ArrayView<const VertexBuffer>(dup, 2)) == MemStatus::BadArgument);
  VertexBuffer one = b[0];
  one.index = 33;
  CHECK(emit_vertex_buffers(o.w, ArrayView<const VertexBuffer>(&one, 1)) == MemStatus::BadArgument);
  one = b[0];
  one.pitch = 2049;
  CHECK(emit_vertex_buffers(o.w, ArrayView<const VertexBuffer>(&one, 1)) == MemStatus::BadArgument);
  one = b[0];
  one.bytes = 0;
  CHECK(emit_vertex_buffers(o.w, ArrayView<const VertexBuffer>(&one, 1)) == MemStatus::BadArgument);
  one = b[0];
  one.address = 0xffffff00u;
  one.bytes = 0x200;
  CHECK(emit_vertex_buffers(o.w, ArrayView<const VertexBuffer>(&one, 1)) == MemStatus::BadArgument);
  CHECK(emit_vertex_buffers(o.w, ArrayView<const VertexBuffer>()) == MemStatus::BadArgument);
  for (size_t room = 0; room < 13; ++room) {
    Out s(room);
    CHECK(emit_vertex_buffers(s.w, ArrayView<const VertexBuffer>(b, 3)) == MemStatus::NoSpace && s.w.count() == 0);
  }
}

void test_vertex_fetch() {
  const Gen7Variant ivb = variant(0x0162), byt = variant(0x0f31), hsw = variant(0x0416);
  VertexFetch f;
  // R10G10B10A2_SNORM (435): fetched as R10G10B10A2_UINT (196) with an SNORM conversion on Ivy Bridge and Bay Trail, native on Haswell.
  CHECK(vertex_fetch(ivb, 435, &f) == MemStatus::Ok && f.format == 196 && f.fixup == VertexFixup::Snorm && !f.swap_red_blue);
  CHECK(vertex_fetch(byt, 435, &f) == MemStatus::Ok && f.format == 196 && f.fixup == VertexFixup::Snorm);
  CHECK(vertex_fetch(hsw, 435, &f) == MemStatus::Ok && f.format == 435 && f.fixup == VertexFixup::None);
  // B10G10R10A2_UNORM (209) and _SINT (443): with the swap.
  CHECK(vertex_fetch(ivb, 209, &f) == MemStatus::Ok && f.format == 196 && f.fixup == VertexFixup::Unorm && f.swap_red_blue);
  CHECK(vertex_fetch(ivb, 443, &f) == MemStatus::Ok && f.fixup == VertexFixup::Sint && f.swap_red_blue);
  CHECK(vertex_fetch(ivb, 436, &f) == MemStatus::Ok && f.fixup == VertexFixup::Uscaled);
  CHECK(vertex_fetch(ivb, 437, &f) == MemStatus::Ok && f.fixup == VertexFixup::Sscaled);
  CHECK(vertex_fetch(ivb, 442, &f) == MemStatus::Ok && f.fixup == VertexFixup::Uint && f.swap_red_blue);
  // Three-component integers as four components with alpha 1.
  CHECK(vertex_fetch(ivb, 456, &f) == MemStatus::Ok && f.format == 203 && f.alpha_one);   // R8G8B8_UINT -> R8G8B8A8_UINT
  CHECK(vertex_fetch(byt, 457, &f) == MemStatus::Ok && f.format == 202 && f.alpha_one);
  CHECK(vertex_fetch(ivb, 432, &f) == MemStatus::Ok && f.format == 131 && f.alpha_one);   // R16G16B16_UINT -> R16G16B16A16_UINT
  CHECK(vertex_fetch(ivb, 433, &f) == MemStatus::Ok && f.format == 130 && f.alpha_one);
  CHECK(vertex_fetch(hsw, 456, &f) == MemStatus::Ok && f.format == 456 && !f.alpha_one);
  // Native formats and refusals.
  CHECK(vertex_fetch(ivb, 64, &f) == MemStatus::Ok && f.format == 64 && f.fixup == VertexFixup::None);   // R32G32B32_FLOAT
  CHECK(vertex_fetch(ivb, 6, &f) == MemStatus::BadArgument);    // R32G32B32X32_FLOAT is not a vertex format
  CHECK(vertex_fetch(ivb, 999, &f) == MemStatus::BadArgument);
  // Elements: components past the format STORE_0, alpha STORE_1_FP or STORE_1_INT.
  uint32_t e[2];
  CHECK(encode_vertex_element(ivb, VertexElement{3, 12, 64, false}, e, &f) == MemStatus::Ok);
  CHECK(bits(e[0], 31, 26) == 3 && bits(e[0], 25, 25) == 1 && bits(e[0], 24, 16) == 64 && bits(e[0], 11, 0) == 12);
  CHECK(bits(e[1], 30, 28) == 1 && bits(e[1], 26, 24) == 1 && bits(e[1], 22, 20) == 1 && bits(e[1], 18, 16) == 3);
  CHECK(encode_vertex_element(ivb, VertexElement{0, 0, 456, true}, e, &f) == MemStatus::Ok);
  CHECK(bits(e[0], 24, 16) == 203 && bits(e[0], 15, 15) == 1 && bits(e[1], 22, 20) == 1 && bits(e[1], 18, 16) == 4);
  CHECK(encode_vertex_element(ivb, VertexElement{0, 0, 435, false}, e, &f) == MemStatus::Ok && bits(e[0], 24, 16) == 196 && bits(e[1], 18, 16) == 1);
  CHECK(encode_vertex_element(ivb, VertexElement{33, 0, 64, false}, e, &f) == MemStatus::BadArgument);
  CHECK(encode_vertex_element(ivb, VertexElement{0, 2048, 64, false}, e, &f) == MemStatus::BadArgument);
  // GS reorder: DW5 bit 2 on both.
  CHECK(gs_reorder_bit(ivb) == (1u << 2) && gs_reorder_bit(hsw) == (1u << 2));
}

void test_samplers() {
  const Gen7Variant ivb = variant(0x0162), hsw = variant(0x0416);
  uint32_t s[4];
  SamplerDesc d;
  d.target = TextureTarget::Tex1D;
  d.s = Wrap::Clamp;
  d.t = Wrap::Mirror;
  d.r = Wrap::ClampBorder;
  d.min = Filter::Linear;
  d.mag = Filter::Nearest;
  d.mip = MipFilter::Linear;
  d.lod_bias_256ths = -256;
  d.min_lod_256ths = 128;
  d.max_lod_256ths = 0xfff;
  d.base_level = 3;
  d.border_color = 0x40;
  d.max_anisotropy = 16;
  CHECK(encode_sampler(ivb, d, s) == MemStatus::Ok);
  CHECK(bits(s[3], 8, 6) == 2 && bits(s[3], 5, 3) == 0 && bits(s[3], 2, 0) == 4);   // 1D: T wraps
  CHECK(bits(s[0], 16, 14) == 1 && bits(s[0], 19, 17) == 0 && bits(s[0], 21, 20) == 3 && bits(s[0], 26, 22) == 6);
  CHECK(bits(s[0], 13, 1) == (0x2000u - 256));   // s4.8 -1.0
  CHECK(bits(s[1], 31, 20) == 128 && bits(s[1], 19, 8) == 0xfff && bits(s[2], 31, 5) == 2 && bits(s[3], 21, 19) == 7);
  CHECK(bits(s[3], 17, 17) == 1 && bits(s[3], 18, 18) == 0);   // rounding with linear min, nearest mag
  // Cube maps before Haswell: one mode, CUBE (or CLAMP when not seamless or for an integer format).
  d = SamplerDesc{};
  d.target = TextureTarget::Cube;
  d.s = Wrap::Wrap;
  d.t = Wrap::Mirror;
  d.r = Wrap::Clamp;
  CHECK(encode_sampler(ivb, d, s) == MemStatus::Ok && bits(s[3], 8, 0) == (3u << 6 | 3u << 3 | 3u));
  d.integer_format = true;
  CHECK(encode_sampler(ivb, d, s) == MemStatus::Ok && bits(s[3], 8, 0) == (2u << 6 | 2u << 3 | 2u));
  d.integer_format = false;
  d.cube_seamless = false;
  CHECK(encode_sampler(variant(0x0f31), d, s) == MemStatus::Ok && bits(s[3], 8, 0) == (2u << 6 | 2u << 3 | 2u));
  CHECK(encode_sampler(hsw, d, s) == MemStatus::Ok && bits(s[3], 8, 0) == (0u << 6 | 1u << 3 | 2u));   // Haswell: as asked
  // Border colour alignment: 32, Haswell integer 512.
  d = SamplerDesc{};
  d.border_color = 0x20;
  CHECK(encode_sampler(hsw, d, s) == MemStatus::Ok);
  d.integer_format = true;
  CHECK(encode_sampler(hsw, d, s) == MemStatus::BadArgument && encode_sampler(ivb, d, s) == MemStatus::Ok);
  d.border_color = 0x200;
  CHECK(encode_sampler(hsw, d, s) == MemStatus::Ok);
  d.border_color = 0x10;
  CHECK(encode_sampler(ivb, d, s) == MemStatus::BadArgument);
  // Field ranges.
  d = SamplerDesc{};
  d.lod_bias_256ths = 16 * 256;
  CHECK(encode_sampler(ivb, d, s) == MemStatus::BadArgument);
  d.lod_bias_256ths = -16 * 256;
  CHECK(encode_sampler(ivb, d, s) == MemStatus::Ok && bits(s[0], 13, 1) == 0x1000);
  d = SamplerDesc{};
  d.max_lod_256ths = 0x1000;
  CHECK(encode_sampler(ivb, d, s) == MemStatus::BadArgument);
  d = SamplerDesc{};
  d.base_level = 16;
  CHECK(encode_sampler(ivb, d, s) == MemStatus::BadArgument);
  d = SamplerDesc{};
  d.max_anisotropy = 3;
  CHECK(encode_sampler(ivb, d, s) == MemStatus::BadArgument);
  d = SamplerDesc{};
  d.shadow = true;
  d.shadow_function = 8;
  CHECK(encode_sampler(ivb, d, s) == MemStatus::BadArgument);
  d.shadow_function = 4;
  CHECK(encode_sampler(ivb, d, s) == MemStatus::Ok && bits(s[1], 3, 1) == 4);
  d = SamplerDesc{};
  d.s = static_cast<Wrap>(6);
  CHECK(encode_sampler(ivb, d, s) == MemStatus::BadArgument);

  uint32_t bc[kBorderColorMaxDwords];
  uint32_t n = 0;
  BorderColor f{{0x3f800000u, 0, 0x3f000000u, 0x3f800000u}, false, 32, 4};
  CHECK(encode_border_color(ivb, f, bc, &n) == MemStatus::Ok && n == 4 && bc[0] == 0x3f800000u && bc[2] == 0x3f000000u);
  CHECK(encode_border_color(hsw, f, bc, &n) == MemStatus::Ok && n == 20 && bc[3] == 0x3f800000u && bc[16] == 0 && bc[19] == 0);
  // Haswell integer layouts: missing channels 0, missing alpha 1.
  BorderColor i8{{0x1ff, 0x22, 0x33, 0x44}, true, 8, 2};
  CHECK(encode_border_color(hsw, i8, bc, &n) == MemStatus::Ok && bc[16] == (0xffu | 0x22u << 8 | 0u << 16 | 1u << 24));
  CHECK(bc[0] == 0x1ff && bc[1] == 0x22 && bc[2] == 0 && bc[3] == 1);
  BorderColor i16{{0x1234, 0x5678, 0x9abc, 0xdef0}, true, 16, 4};
  CHECK(encode_border_color(hsw, i16, bc, &n) == MemStatus::Ok && bc[16] == (0x1234u | 0x5678u << 16) && bc[18] == (0x9abcu | 0xdef0u << 16));
  BorderColor i32{{1, 2, 3, 4}, true, 32, 3};
  CHECK(encode_border_color(hsw, i32, bc, &n) == MemStatus::Ok && bc[16] == 1 && bc[17] == 2 && bc[18] == 3 && bc[19] == 1);
  BorderColor badc{{}, true, 12, 4};
  CHECK(encode_border_color(hsw, badc, bc, &n) == MemStatus::BadArgument);
  badc = BorderColor{{}, true, 8, 0};
  CHECK(encode_border_color(hsw, badc, bc, &n) == MemStatus::BadArgument);
  CHECK(border_color_alignment(hsw, true) == 512 && border_color_alignment(hsw, false) == 32 && border_color_alignment(ivb, true) == 32);
}

void test_swizzle_and_wm() {
  const Gen7Variant ivb = variant(0x0162), hsw = variant(0x0416);
  const Swizzle bgra[4] = {Swizzle::Blue, Swizzle::Green, Swizzle::Red, Swizzle::One};
  const Swizzle identity[4] = {Swizzle::Red, Swizzle::Green, Swizzle::Blue, Swizzle::Alpha};
  uint32_t dw7 = 0x0000ffffu;
  bool shader = false;
  CHECK(apply_texture_swizzle(hsw, bgra, &dw7, &shader) == MemStatus::Ok && !shader);
  CHECK(bits(dw7, 27, 25) == 6 && bits(dw7, 24, 22) == 5 && bits(dw7, 21, 19) == 4 && bits(dw7, 18, 16) == 1 && bits(dw7, 15, 0) == 0xffff);
  dw7 = 0x12345678u;
  CHECK(apply_texture_swizzle(ivb, bgra, &dw7, &shader) == MemStatus::Ok && shader && dw7 == 0x12345678u);
  CHECK(apply_texture_swizzle(ivb, identity, &dw7, &shader) == MemStatus::Ok && !shader);
  const Swizzle bad[4] = {static_cast<Swizzle>(2), Swizzle::Green, Swizzle::Blue, Swizzle::Alpha};
  CHECK(apply_texture_swizzle(hsw, bad, &dw7, &shader) == MemStatus::BadArgument);

  uint32_t dw1 = 0xffffffffu, dw2 = 0;
  wm_side_effect_bits(hsw, PixelShaderEffects{true, false, false, false}, &dw1, &dw2);
  CHECK(bits(dw1, 22, 21) == 1 && bits(dw1, 20, 0) == 0x1fffff && bits(dw2, 30, 30) == 1);
  wm_side_effect_bits(hsw, PixelShaderEffects{true, true, false, false}, &dw1, &dw2);
  CHECK(bits(dw2, 30, 30) == 0);
  wm_side_effect_bits(hsw, PixelShaderEffects{true, false, true, false}, &dw1, &dw2);
  CHECK(bits(dw2, 30, 30) == 0);
  wm_side_effect_bits(hsw, PixelShaderEffects{true, false, false, true}, &dw1, &dw2);
  CHECK(bits(dw1, 22, 21) == 2 && bits(dw2, 30, 30) == 1);
  wm_side_effect_bits(hsw, PixelShaderEffects{}, &dw1, &dw2);
  CHECK(bits(dw1, 22, 21) == 0 && bits(dw2, 30, 30) == 0);
  dw2 = 0x5u;
  wm_side_effect_bits(ivb, PixelShaderEffects{true, false, false, false}, &dw1, &dw2);
  CHECK(bits(dw1, 22, 21) == 1 && dw2 == 0x5u);   // no PS UAV only before Haswell
}

void test_stream_output() {
  const uint32_t addr[4] = {0x1000, 0x1004, 0x1008, 0x100c};
  Out o;
  CHECK(emit_so_offsets_load(o.w, 0x5, addr, true) == MemStatus::Ok && o.w.count() == 6);
  CHECK(o[0] == (0x14800000u | 1u | 1u << 22) && o[1] == 0x5280 && o[2] == 0x1000 && o[4] == 0x5288 && o[5] == 0x1008);
  Out s;
  CHECK(emit_so_offsets_save(s.w, 0x8, addr, false) == MemStatus::Ok && s.w.count() == 3 && s[0] == (0x12000000u | 1u) && s[1] == 0x528c);
  Out z;
  const uint32_t zero[4] = {0, 0, 0, 0};
  CHECK(emit_so_offsets_set(z.w, 0xf, zero) == MemStatus::Ok && z.w.count() == 9 && z[0] == (0x11000000u | 7u) && z[7] == 0x528c);
  CHECK(emit_so_offsets_load(o.w, 0, addr, true) == MemStatus::BadArgument && emit_so_offsets_set(o.w, 0x10, zero) == MemStatus::BadArgument);
  const uint32_t odd[4] = {0x1001, 0, 0, 0};
  CHECK(emit_so_offsets_load(o.w, 1, odd, true) == MemStatus::BadArgument);
  for (size_t room = 0; room < 6; ++room) {
    Out t(room);
    CHECK(emit_so_offsets_load(t.w, 0x5, addr, true) == MemStatus::NoSpace && t.w.count() == 0);
  }

  // Stream 0 three entries into buffer 0, stream 1 one entry into buffer 2 (with a hole), streams 2 and 3 none.
  const SoDecl s0[3] = {{0, 1, 0xf, false}, {0, 2, 0x3, false}, {0, 0, 0x1, true}};
  const SoDecl s1[1] = {{2, 5, 0x7, false}};
  const ArrayView<const SoDecl> streams[4] = {ArrayView<const SoDecl>(s0, 3), ArrayView<const SoDecl>(s1, 1), {}, {}};
  const uint8_t selects[4] = {0x1, 0x4, 0, 0};
  Out d;
  CHECK(emit_so_decl_list(d.w, streams, selects) == MemStatus::Ok && d.w.count() == 9);
  CHECK(bits(d[0], 31, 16) == 0x7917 && bits(d[0], 8, 0) == 7);
  CHECK(d[1] == (0x1u | 0x4u << 4) && d[2] == (3u | 1u << 8));
  const uint32_t e00 = 0xfu | 1u << 4, e10 = 0x7u | 5u << 4 | 2u << 12, hole = 1u << 11;
  CHECK(d[3] == (e00 | e10 << 16) && d[4] == (hole | hole << 16));   // row 0: streams 0, 1, then 2, 3 padded
  CHECK(d[5] == ((0x3u | 2u << 4) | hole << 16) && d[6] == (hole | hole << 16));
  CHECK(d[7] == ((0x1u | 1u << 11) | hole << 16));
  // A declaration into a buffer the stream does not select; a register index past 63; too many entries.
  const uint8_t wrong[4] = {0x2, 0x4, 0, 0};
  CHECK(emit_so_decl_list(d.w, streams, wrong) == MemStatus::BadArgument);
  const SoDecl big[1] = {{0, 64, 1, false}};
  const ArrayView<const SoDecl> bigs[4] = {ArrayView<const SoDecl>(big, 1), {}, {}, {}};
  CHECK(emit_so_decl_list(d.w, bigs, selects) == MemStatus::BadArgument);
  std::vector<SoDecl> many(129, SoDecl{0, 1, 1, false});
  const ArrayView<const SoDecl> manys[4] = {ArrayView<const SoDecl>(many.data(), many.size()), {}, {}, {}};
  CHECK(emit_so_decl_list(d.w, manys, selects) == MemStatus::BadArgument);
  for (size_t room = 0; room < 9; ++room) {
    Out t(room);
    CHECK(emit_so_decl_list(t.w, streams, selects) == MemStatus::NoSpace && t.w.count() == 0);
  }
}

// A command-streamer model of MI_LOAD_REGISTER_IMM / _MEM and MI_PREDICATE, for the draw-count predication.
struct Predicator {
  std::vector<uint32_t> memory = std::vector<uint32_t>(64, 0);
  uint64_t regs[0x10] = {};   // 0x2400 + 4i
  bool predicate = false;
  bool run(const uint32_t* c, size_t n) {
    for (size_t i = 0; i < n;) {
      const uint32_t op = c[i];
      if ((op & 0xff800000u) == 0x11000000u) {
        const uint32_t pairs = ((op & 0xff) + 1) / 2;
        for (uint32_t k = 0; k < pairs; ++k) set(c[i + 1 + 2 * k], c[i + 2 + 2 * k]);
        i += 1 + 2 * pairs;
      } else if ((op & 0xffbfffffu) == 0x14800001u) {
        set(c[i + 1], memory[c[i + 2] / 4]);
        i += 3;
      } else if ((op & 0xffffff00u) == 0x06000000u) {
        const uint32_t load = (op >> 6) & 3, combine = (op >> 3) & 3, compare = op & 3;
        bool result = compare == 0 ? true : compare == 1 ? false : (regs[0] == regs[1]);
        if (load == 3) result = !result;
        if (load >= 2) predicate = combine == 0 ? result : combine == 1 ? (predicate && result) : combine == 2 ? (predicate || result) : (predicate != result);
        i += 1;
      } else {
        return false;
      }
    }
    return true;
  }
  void set(uint32_t reg, uint32_t value) {
    const uint32_t slot = (reg - 0x2400) / 8, high = (reg - 0x2400) % 8 == 4;
    uint64_t& r = regs[slot];
    r = high ? (r & 0xffffffffu) | uint64_t{value} << 32 : (r & ~uint64_t{0xffffffffu}) | value;
  }
};

void test_indirect() {
  IndirectDraw d;
  d.address = 0x8000;
  d.topology = 4;   // TRILIST
  Out o;
  CHECK(emit_indirect_draw(o.w, d) == MemStatus::Ok && o.w.count() == 12 + 3 + 7);
  CHECK(o[0] == (0x14800000u | 1u) && o[1] == 0x2434 && o[2] == 0x8000);
  CHECK(o[4] == 0x2438 && o[5] == 0x8004 && o[7] == 0x2430 && o[8] == 0x8008 && o[10] == 0x243c && o[11] == 0x800c);
  CHECK(o[12] == (0x11000000u | 1u) && o[13] == 0x2440 && o[14] == 0);
  CHECK(o[15] == (0x7b000000u | 5u | 1u << 10) && bits(o[16], 5, 0) == 4 && bits(o[16], 8, 8) == 0);
  IndirectDraw x = indexed_indirect_defaults();
  x.address = 0x9000;
  x.ggtt = true;
  x.predicated = true;
  x.topology = 5;
  Out p;
  CHECK(emit_indirect_draw(p.w, x) == MemStatus::Ok && p.w.count() == 15 + 7);
  CHECK(p[0] == (0x14800000u | 1u | 1u << 22) && p[11] == 0x9010 && p[13] == 0x2440 && p[14] == 0x900c);
  CHECK(p[15] == (0x7b000000u | 5u | 1u << 10 | 1u << 8) && bits(p[16], 8, 8) == 1);
  d.address = 0x8002;
  CHECK(emit_indirect_draw(o.w, d) == MemStatus::BadArgument);
  d.address = 0x8000;
  d.start = 6;
  CHECK(emit_indirect_draw(o.w, d) == MemStatus::BadArgument);
  d.start = 8;
  d.topology = 64;
  CHECK(emit_indirect_draw(o.w, d) == MemStatus::BadArgument);
  d.topology = 4;
  for (size_t room = 0; room < 22; ++room) {
    Out t(room);
    CHECK(emit_indirect_draw(t.w, d) == MemStatus::NoSpace && t.w.count() == 0);
  }

  // Draw-count predication: draw i of 6 runs exactly when count > i, for every count 0..6 (and a huge one).
  for (uint32_t count : {0u, 1u, 2u, 3u, 5u, 6u, 0xffffffffu}) {
    Predicator m;
    m.memory[4] = count;   // the count at 0x10
    m.regs[0] = 0xdead00000000ull;   // stale high halves must be cleared
    for (uint32_t i = 0; i < 6; ++i) {
      Out c;
      CHECK(emit_draw_count_predicate(c.w, 0x10, false, i) == MemStatus::Ok && c.w.count() == 11);
      CHECK(m.run(c.space.data(), c.w.count()));
      CHECK(m.predicate == (count > i));
    }
  }
  CHECK(emit_draw_count_predicate(o.w, 0x11, false, 0) == MemStatus::BadArgument);
  for (size_t room = 0; room < 11; ++room) {
    Out t(room);
    CHECK(emit_draw_count_predicate(t.w, 0x10, true, 2) == MemStatus::NoSpace && t.w.count() == 0);
  }
  CHECK(has_mi_math(variant(0x0416)) && !has_mi_math(variant(0x0162)) && !has_mi_math(variant(0x0f31)));
}

std::vector<uint32_t> pipe_control_flags(const Out& o) {
  std::vector<uint32_t> flags;
  for (size_t i = 0; i < o.w.count();) {
    if (o[i] == 0x7a000002u) {
      flags.push_back(o[i + 1]);
      i += 4;
    } else {
      ++i;
    }
  }
  return flags;
}

void test_end_of_batch() {
  for (uint16_t dev : kChips) {
    const Gen7Variant v = variant(dev);
    IntelGen7PipeControl stream(v, 0x2080);
    Out o;
    CHECK(emit_end_of_batch(o.w, stream, v, 0x1c0) == MemStatus::Ok);
    CHECK(o.w.count() % 2 == 0);
    const std::vector<uint32_t> flags = pipe_control_flags(o);
    const uint32_t cs = 1u << 20;
    // The last two PIPE_CONTROLs, then MI_BATCH_BUFFER_END.
    CHECK(flags.size() >= 2);
    CHECK(flags[flags.size() - 2] == ((1u << 1) | cs) && flags.back() == ((1u << 9) | (1u << 1) | cs));   // (the rule function adds stall at scoreboard)
    size_t end = 0;
    for (size_t i = 0; i < o.w.count(); ++i) {
      if (o[i] == 0x05000000u) end = i;
    }
    CHECK(end + 1 >= o.w.count() - 1 && o[end - 4] == 0x7a000002u);
    if (v.hsw()) {
      // The flush, CC_STATE_POINTERS with the pointer and bit 0, a render-target flush with CS stall.
      CHECK(flags.size() == 4 && (flags[0] & (1u << 12)) && (flags[0] & 1u) && (flags[0] & cs) && flags[1] == ((1u << 12) | cs));
      bool cc = false;
      for (size_t i = 0; i + 1 < o.w.count(); ++i) cc |= o[i] == 0x780e0000u && o[i + 1] == (0x1c0u | 1u);
      CHECK(cc);
      Out z;
      IntelGen7PipeControl st2(v, 0x2080);
      CHECK(emit_end_of_batch(z.w, st2, v, 0) == MemStatus::BadArgument);
    } else {
      CHECK(flags.size() == 2);
    }
    CHECK(emit_end_of_batch(o.w, stream, v, 0x1c1) == MemStatus::BadArgument);
    // Started at an odd count: still an even total.
    Out odd;
    CHECK(odd.w.emit(0u));
    IntelGen7PipeControl st3(v, 0x2080);
    CHECK(emit_end_of_batch(odd.w, st3, v, 0x40) == MemStatus::Ok && odd.w.count() % 2 == 0);
    // All or nothing, and the PIPE_CONTROL counter unchanged on failure.
    for (size_t room = 0; room < o.w.count(); ++room) {
      Out t(room);
      IntelGen7PipeControl st(v, 0x2080);
      st.observe(0);
      CHECK(emit_end_of_batch(t.w, st, v, 0x40) == MemStatus::NoSpace && t.w.count() == 0 && st.since_cs_stall() == 1);
    }
  }
}

}  // namespace

int main() {
  test_index_buffer();
  test_vertex_buffers();
  test_vertex_fetch();
  test_samplers();
  test_swizzle_and_wm();
  test_stream_output();
  test_indirect();
  test_end_of_batch();
  if (g_failed) {
    printf("IntelGen7DrawTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelGen7DrawTest: passed\n");
  return 0;
}
