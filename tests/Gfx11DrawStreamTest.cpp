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

// The graphics 11 draw layer (AmdGfx11Draw.hpp) on its own: which requests Gfx11DrawLayout takes and where it puts their pieces, the words of
// the descriptor table (vertex buffers, textures, samplers as the GFX11 SQ_*_RSRC / SQ_IMG_SAMP layouts have them), and the register stream
// (parsed back packet by packet: every register the draw depends on, the draw at the end, the largest request within kMaxStreamDwords, and a
// stream that does not fit refused without writing past the view).
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Draw.hpp"

using namespace hardware;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t f32(float v) { return __builtin_bit_cast(uint32_t, v); }

struct Fixture {
  std::vector<uint32_t> vs = {0xBFB00000u}, ps = {0xBFB00000u};   // (s_endpgm: the layer does not look into the code)
  std::vector<float> constants = std::vector<float>(8, 0.5f);
  std::vector<uint8_t> vertices;
  std::vector<uint32_t> targets[kGfx11MaxTargets];
  std::vector<uint32_t> texels;
  Gfx11DrawRequest r;

  explicit Fixture(uint32_t width = 100, uint32_t height = 50) {
    r.vertex_code = ArrayView<const uint32_t>(vs.data(), vs.size());
    r.pixel_code = ArrayView<const uint32_t>(ps.data(), ps.size());
    r.vertex_info.fragment = false;
    r.vertex_info.vgprs = 40;
    r.vertex_info.attributes_used = 0b11;   // inputs 0 and 1
    r.vertex_info.param_exports = 2;
    r.pixel_info.fragment = true;
    r.pixel_info.vgprs = 20;
    r.pixel_info.ps_inputs = 2;
    r.pixel_info.color_outputs = 1;
    r.pixel_info.ps_input_enable = 2;
    r.ps_param[0] = 1;
    r.ps_param[1] = 0;
    r.constants = ArrayView<const float>(constants.data(), constants.size());
    vertices.assign(6 * 32, 0);
    r.vertices = ConstByteView(vertices.data(), vertices.size());
    r.vertex_stride = 32;
    r.vertex_count = 6;
    r.width = width;
    r.height = height;
    for (auto& t : targets) t.assign(uint64_t{width} * height, 0xFF000000u);
    r.targets[0] = ArrayView<uint32_t>(targets[0].data(), targets[0].size());
    r.viewport_width = static_cast<float>(width);
    r.viewport_height = static_cast<float>(height);
    r.scissor_width = width;
    r.scissor_height = height;
  }
  void add_texture(uint32_t slot, uint32_t w, uint32_t h) {
    texels.assign(uint64_t{w} * h, 0xFF336699u);
    r.pixel_info.samplers_used |= 1u << slot;
    r.textures[slot].pixels = ArrayView<const uint32_t>(texels.data(), texels.size());
    r.textures[slot].width = w;
    r.textures[slot].height = h;
  }
};

// The stream's register writes by byte address (the last value of each), and the packets that are not register writes.
struct Parsed {
  std::map<uint32_t, uint32_t> regs;
  std::vector<std::vector<uint32_t>> others;   // (opcode, body...)
  bool ok = true;
};

Parsed parse(const uint32_t* words, uint32_t count) {
  Parsed p;
  for (uint32_t i = 0; i < count;) {
    const uint32_t header = words[i];
    if (header >> 30 != 3) { p.ok = false; break; }
    const uint32_t op = header >> 8 & 0xFF, body = (header >> 16 & 0x3FFF) + 1;
    if (i + 1 + body > count) { p.ok = false; break; }
    const uint32_t* b = words + i + 1;
    uint32_t base = 0;
    if (op == 0x69) base = 0x28000;
    else if (op == 0x76) base = 0xB000;
    else if (op == 0x79) base = 0x30000;
    if (base) {
      for (uint32_t k = 1; k < body; ++k) p.regs[base + (b[0] + k - 1) * 4] = b[k];
    } else {
      std::vector<uint32_t> packet = {op};
      packet.insert(packet.end(), b, b + body);
      p.others.push_back(packet);
    }
    i += 1 + body;
  }
  return p;
}

void test_layout() {
  Fixture f;
  Gfx11DrawLayout l;
  CHECK(l.compute(f.r));
  CHECK(l.target_pitch == 128);                              // 100 pixels to 64-pixel units
  CHECK(l.vertex_code % 256 == 0 && l.pixel_code % 256 == 0 && l.constants % 256 == 0 && l.table % 256 == 0 && l.vertices % 256 == 0);
  CHECK(l.targets[0] % 256 == 0 && l.targets[0] >= l.vertices + 6 * 32);
  CHECK(l.attr_ring % 0x10000 == 0 && l.attr_ring >= l.targets[0] + 128u * 50 * 4);
  CHECK(l.bytes == l.attr_ring + Gfx11DrawLayout::kAttrRingPerSe * Gfx11DrawLayout::kShaderEngines);
  // pieces do not overlap
  CHECK(l.pixel_code >= l.vertex_code + 4 && l.constants >= l.pixel_code + 4 && l.table >= l.constants + 32 && l.fence >= l.table + rdna3::abi::kTableBytes);

  // Refused: each thing the layer cannot draw.
  struct Bad {
    const char* what;
    void (*spoil)(Fixture&);
  };
  const Bad bad[] = {
      {"no vertex code", [](Fixture& x) { x.r.vertex_code = ArrayView<const uint32_t>(); }},
      {"a pixel shader as the vertex shader", [](Fixture& x) { x.r.vertex_info.fragment = true; }},
      {"zero width", [](Fixture& x) { x.r.width = 0; }},
      {"too tall", [](Fixture& x) { x.r.height = 16385; }},
      {"no targets", [](Fixture& x) { x.r.target_count = 0; }},
      {"more targets than colours", [](Fixture& x) { x.r.target_count = 2; x.r.targets[1] = x.r.targets[0]; }},
      {"nine targets", [](Fixture& x) { x.r.target_count = 9; }},
      {"not triangles", [](Fixture& x) { x.r.vertex_count = 5; }},
      {"no vertices", [](Fixture& x) { x.r.vertex_count = 0; }},
      {"a stride not of whole inputs", [](Fixture& x) { x.r.vertex_stride = 24; }},
      {"an input past the record", [](Fixture& x) { x.r.vertex_info.attributes_used = 0b100; }},
      {"vertices past the data", [](Fixture& x) { x.r.vertex_count = 9; }},
      {"a parameter the vertex shader does not write", [](Fixture& x) { x.r.ps_param[1] = 2; }},
      {"an empty scissor", [](Fixture& x) { x.r.scissor_width = 0; }},
      {"a scissor past the target", [](Fixture& x) { x.r.scissor_x = 50; x.r.scissor_width = 51; }},
      {"a scissor below the target", [](Fixture& x) { x.r.scissor_y = 51; x.r.scissor_height = 1; }},
      {"a target view too small", [](Fixture& x) { x.r.targets[0] = x.r.targets[0].first(100); }},
      {"a texture with no pixels", [](Fixture& x) { x.r.pixel_info.samplers_used = 1; }},
      {"a texture smaller than it says", [](Fixture& x) { x.add_texture(0, 4, 4); x.r.textures[0].height = 5; }},
      {"too many parameters", [](Fixture& x) { x.r.vertex_info.param_exports = 33; }},
  };
  for (const Bad& b : bad) {
    Fixture g;
    b.spoil(g);
    Gfx11DrawLayout m;
    if (m.compute(g.r)) printf("FAILED: the layout took a request with %s\n", b.what), ++g_failed;
  }
  // a texture: its own pitch, after the targets
  Fixture t;
  t.add_texture(3, 65, 7);
  CHECK(l.compute(t.r));
  CHECK(l.texture_pitch[3] == 128 && l.textures[3] % 256 == 0 && l.textures[3] >= l.targets[0] + 128u * 50 * 4);
  CHECK(l.attr_ring >= l.textures[3] + 128u * 7 * 4);
}

void test_descriptors() {
  Fixture f;
  f.add_texture(2, 300, 200);
  f.r.textures[2].wrap_u = 1;
  f.r.textures[2].wrap_v = 6;
  f.r.textures[2].linear = true;
  f.r.textures[2].border = 2;
  Gfx11DrawLayout l;
  CHECK(l.compute(f.r));
  const uint64_t base = 0x0000123456780000ull;
  uint32_t table[rdna3::abi::kTableBytes / 4];
  gfx11::build_descriptor_table(f.r, l, base, ArrayView<uint32_t>(table, rdna3::abi::kTableBytes / 4));
  // input 1: 16 bytes into each 32-byte record
  const uint64_t v1 = base + l.vertices + 16;
  CHECK(table[4] == static_cast<uint32_t>(v1));
  CHECK((table[5] & 0xFFFF) == (v1 >> 32 & 0xFFFF) && (table[5] >> 16 & 0x3FFF) == 32 && (table[5] >> 30) == 0);
  CHECK(table[6] == 6);
  CHECK((table[7] & 0xFFF) == (4u | 5u << 3 | 6u << 6 | 7u << 9) && (table[7] >> 12 & 63) == 63 && (table[7] >> 30) == 0);
  CHECK(table[8] == 0 && table[9] == 0 && table[10] == 0 && table[11] == 0);   // (input 2 is not read)
  // texture 2: 300 x 200, pitch 320
  const uint32_t* t = table + (rdna3::abi::kImageOffset + 2 * rdna3::abi::kImageBytes) / 4;
  const uint64_t ta = base + l.textures[2];
  CHECK(t[0] == static_cast<uint32_t>(ta >> 8) && (t[1] & 0xFF) == (ta >> 40 & 0xFF));
  CHECK((t[1] >> 20 & 0xFF) == 42);                                           // 8_8_8_8_UNORM
  const uint32_t width = ((t[1] >> 30) | (t[2] & 0xFFF) << 2) + 1, height = (t[2] >> 14 & 0x3FFF) + 1;
  CHECK(width == 300 && height == 200);
  CHECK((t[3] >> 28) == 9 && (t[3] >> 20 & 31) == 0);                         // 2D, linear
  CHECK(((t[4] & 0x1FFF) | (t[4] >> 13 & 1) << 13) + 1 == 320);                // the pitch
  const uint32_t* s = table + (rdna3::abi::kSamplerOffset + 2 * rdna3::abi::kSamplerBytes) / 4;
  CHECK((s[0] & 7) == 1 && (s[0] >> 3 & 7) == 6 && (s[0] >> 6 & 7) == 2);
  CHECK((s[2] >> 20 & 3) == 1 && (s[2] >> 22 & 3) == 1 && (s[2] >> 26 & 3) == 0);
  CHECK(s[3] >> 30 == 2);
  // a wide texture: the pitch's high bit in PITCH_MSB
  Fixture w;
  w.add_texture(0, 9000, 1);
  CHECK(l.compute(w.r));
  gfx11::build_descriptor_table(w.r, l, base, ArrayView<uint32_t>(table, rdna3::abi::kTableBytes / 4));
  const uint32_t* t0 = table + rdna3::abi::kImageOffset / 4;
  CHECK(l.texture_pitch[0] == 9024 && ((t0[4] & 0x1FFF) | (t0[4] >> 13 & 1) << 13) + 1 == 9024);
}

void test_stream() {
  Fixture f;
  f.r.target_count = 2;
  f.r.pixel_info.color_outputs = 2;
  f.r.targets[1] = ArrayView<uint32_t>(f.targets[1].data(), f.targets[1].size());
  f.r.blend.enable = true;
  f.r.blend.color_src = 4;
  f.r.blend.color_dst = 5;
  f.r.blend.alpha_src = 1;
  f.r.blend.alpha_dst = 5;
  f.r.blend.write_mask = 0x7;
  f.r.cull = 2;
  f.r.front_clockwise = true;
  f.r.viewport_x = 10;
  f.r.viewport_y = 5;
  f.r.viewport_width = 80;
  f.r.viewport_height = 40;
  f.r.min_depth = 0.25f;
  f.r.max_depth = 0.75f;
  f.r.scissor_x = 3;
  f.r.scissor_y = 4;
  f.r.scissor_width = 20;
  f.r.scissor_height = 10;
  Gfx11DrawLayout l;
  CHECK(l.compute(f.r));
  const uint64_t base = 0x0000008000000000ull;
  uint32_t words[gfx11::kMaxStreamDwords];
  const uint32_t n = gfx11::build_draw_stream(f.r, l, base, ArrayView<uint32_t>(words, gfx11::kMaxStreamDwords));
  CHECK(n > 0);
  const Parsed p = parse(words, n);
  CHECK(p.ok);
  auto reg = [&](uint32_t a) { auto it = p.regs.find(a); return it == p.regs.end() ? 0xDEADDEADu : it->second; };
  // the shaders and their user SGPRs
  CHECK(reg(0xB320) == static_cast<uint32_t>((base + l.vertex_code) >> 8) && reg(0xB324) == static_cast<uint32_t>((base + l.vertex_code) >> 40));
  CHECK(reg(0xB020) == static_cast<uint32_t>((base + l.pixel_code) >> 8));
  CHECK((reg(0xB228) & 63) == 4 && (reg(0xB028) & 63) == 2);                 // 40 VGPRs: 5 granules; 20: 3
  CHECK((reg(0xB22C) >> 1 & 31) == rdna3::abi::kVsUserSgprs && (reg(0xB02C) >> 1 & 31) == rdna3::abi::kPsUserSgprs);
  CHECK(reg(0xB230) == static_cast<uint32_t>(base + l.constants) && reg(0xB238) == static_cast<uint32_t>(base + l.table));
  CHECK(reg(0xB240) == static_cast<uint32_t>(base + l.attr_ring) && reg(0xB244) == static_cast<uint32_t>((base + l.attr_ring) >> 32));
  CHECK(reg(0xB030) == static_cast<uint32_t>(base + l.constants) && reg(0xB038) == static_cast<uint32_t>(base + l.table));
  CHECK(reg(0x31118) == static_cast<uint32_t>((base + l.attr_ring) >> 16));
  // the parameters: two exported, the pixel shader's slots reading 1 then 0
  CHECK((reg(0x286C4) >> 1 & 31) == 1 && !(reg(0x286C4) >> 7 & 1));
  CHECK((reg(0x286D8) & 63) == 2 && (reg(0x286D8) >> 15 & 1));
  CHECK(reg(0x28644) == 1 && reg(0x28648) == 0);
  CHECK(reg(0x286CC) == 2 && reg(0x286D0) == 2);
  // two targets: formats, masks, bases, pitch, blend
  CHECK(reg(0x28714) == 0x44 && reg(0x2823C) == 0xFF && reg(0x28238) == 0x77);
  CHECK(reg(0x28754) == 0x55 && reg(0x28758) == 0x66);                         // SX: 8_8_8_8 from FP16, epsilon half an 8-bit step
  CHECK(reg(0x28C60) == static_cast<uint32_t>((base + l.targets[0]) >> 8) && reg(0x28C9C) == static_cast<uint32_t>((base + l.targets[1]) >> 8));
  CHECK((reg(0x28EC0) >> 14 & 0x3FFF) == 127 && (reg(0x28EC0) & 0x3FFF) == 49 && (reg(0x28EC4) >> 14 & 0x3FFF) == 127);   // MIP0_WIDTH the pitch, MIP0_HEIGHT
  CHECK((reg(0x28C70) & 31) == 10 && (reg(0x28CAC) & 31) == 10 && reg(0x28CE8) == 0);   // target 2 off
  const uint32_t blend = 4u | 5u << 8 | 1u << 16 | 5u << 24 | 1u << 29 | 1u << 30;
  CHECK(reg(0x28780) == blend && reg(0x28784) == blend);
  // the SX: no blend bypass for the two targets (only the alpha they do not write is left out of the checks), blending not optimised
  CHECK(reg(0x2875C) == 0x33333322u);
  // source over destination (src alpha, 1 - src alpha; alpha one, 1 - src alpha): radeonsi's SX_MRT0_BLEND_OPT for it
  CHECK(reg(0x28760) == (4u | 5u << 4 | 1u << 8 | 1u << 16 | 5u << 20 | 1u << 24) && reg(0x28764) == reg(0x28760) && reg(0x28768) == (6u | 6u << 24));
  // the rasteriser
  CHECK(reg(0x28814) == (2u | 4u));
  CHECK(reg(0x28204) == (0x80000000u | 3u | 4u << 16) && reg(0x28208) == (23u | 14u << 16));
  CHECK(reg(0x2843C) == f32(40) && reg(0x28440) == f32(50) && reg(0x28444) == f32(20) && reg(0x28448) == f32(25));
  CHECK(reg(0x2844C) == f32(0.5f) && reg(0x28450) == f32(0.25f) && reg(0x282D0) == f32(0.25f) && reg(0x282D4) == f32(0.75f));
  // the guard band: as far as 16383 pixels either way of the hardware's origin reach in viewport units (viewport 80 x 40 at 10, 5: half 40 and
  // 20, centred at 50 and 25), discarding at the viewport's edges
  CHECK((reg(0x28810) >> 19 & 1) && reg(0x28BE8) == f32((16383.0f - 25.0f) / 20.0f) && reg(0x28BF0) == f32((16383.0f - 50.0f) / 40.0f));
  CHECK(reg(0x28BEC) == f32(1.0f) && reg(0x28BF4) == f32(1.0f));
  CHECK(reg(0x28040) == 0 && reg(0x28044) == 0);                              // no depth
  // NGG passthrough, wave32
  CHECK(reg(0x28B54) == (2u << 3 | 1u << 13 | 2u << 15 | 1u << 22 | 1u << 25 | 1u << 26));
  // the draw, last
  CHECK(p.others.size() == 2 && p.others[0][0] == 0x2F && p.others[0][1] == 1);
  CHECK(p.others[1][0] == 0x2D && p.others[1][1] == 6 && p.others[1][2] == 2);

  // A request with every slot in use fits kMaxStreamDwords.
  Fixture big;
  big.r.target_count = 8;
  big.r.pixel_info.color_outputs = 8;
  for (uint32_t t = 0; t < 8; ++t) big.r.targets[t] = ArrayView<uint32_t>(big.targets[t].data(), big.targets[t].size());
  big.r.vertex_info.param_exports = 32;
  big.r.pixel_info.ps_inputs = 32;
  CHECK(l.compute(big.r));
  const uint32_t m = gfx11::build_draw_stream(big.r, l, base, ArrayView<uint32_t>(words, gfx11::kMaxStreamDwords));
  CHECK(m > 0 && m < gfx11::kMaxStreamDwords);
  CHECK(parse(words, m).ok && parse(words, m).regs.count(0x286C0) == 1);   // SPI_PS_INPUT_CNTL_31
  // Too small a view: refused, and nothing written past it.
  std::vector<uint32_t> small(m - 1 + 8, 0xA5A5A5A5u);
  CHECK(gfx11::build_draw_stream(big.r, l, base, ArrayView<uint32_t>(small.data(), m - 1)) == 0);
  for (uint32_t i = m - 1; i < small.size(); ++i) CHECK(small[i] == 0xA5A5A5A5u);
}

// sx_blend_opt against the values radeonsi computes for the same states (si_create_blend_state, the RB+ branch)
void test_sx_blend_opt() {
  Gfx11Blend b;
  b.enable = true;
  CHECK(gfx11::sx_blend_opt(b) == (1u | 0u << 4 | 1u << 8 | 1u << 16 | 0u << 20 | 1u << 24));   // one, zero, add
  b.color_src = 8, b.color_dst = 0, b.color_op = 4;                                                // dst colour, zero, dst - src
  CHECK(gfx11::sx_blend_opt(b) == (7u | 7u << 4 | 5u << 8 | 1u << 16 | 0u << 20 | 1u << 24));
  b.color_src = 10, b.color_dst = 4, b.color_op = 3, b.alpha_src = 10, b.alpha_dst = 2, b.alpha_op = 2;   // saturate, src alpha, max; alpha: saturate, src colour, min
  CHECK(gfx11::sx_blend_opt(b) == (6u | 6u << 4 | 4u << 8 | 1u << 16 | 7u << 20 | 3u << 24));
  b.color_src = 2, b.color_dst = 3, b.color_op = 1, b.alpha_src = 6, b.alpha_dst = 5, b.alpha_op = 0;     // src colour, 1 - src colour, src - dst; alpha: dst alpha (reads the destination), 1 - src alpha
  CHECK(gfx11::sx_blend_opt(b) == (2u | 3u << 4 | 2u << 8 | 7u << 16 | 7u << 20 | 1u << 24));
}

// Targets and textures in the video memory: drawn and sampled at their own addresses (no room in the block), only with the engine's pitch and
// alignment; the byte order picks the colour unit's swap and the texture's swizzle.
void test_in_place() {
  const uint64_t base = 0x0000008000000000ull, own = 0x0000008123450000ull, tex = 0x0000008234560000ull;
  Fixture f(128, 64);
  f.add_texture(1, 64, 32);
  f.r.target_address[0] = own;
  f.r.textures[1].address = tex;
  Gfx11DrawLayout l;
  CHECK(l.compute(f.r));
  CHECK(l.target_in_place[0] && l.texture_in_place[1]);
  Gfx11DrawLayout copied;
  Fixture g(128, 64);
  g.add_texture(1, 64, 32);
  CHECK(copied.compute(g.r) && !copied.target_in_place[0] && !copied.texture_in_place[1]);
  CHECK(l.bytes <= copied.bytes && l.targets[0] == 0 && l.textures[1] == 0 && copied.targets[0] != 0);   // (neither takes room in the block)
  CHECK(gfx11::target_address(f.r, l, base, 0) == own && gfx11::texture_address(f.r, l, base, 1) == tex);
  CHECK(gfx11::target_address(g.r, copied, base, 0) == base + copied.targets[0]);
  uint32_t words[gfx11::kMaxStreamDwords];
  const uint32_t n = gfx11::build_draw_stream(f.r, l, base, ArrayView<uint32_t>(words, gfx11::kMaxStreamDwords));
  const Parsed p = parse(words, n);
  CHECK(n > 0 && p.ok);
  auto reg = [&](uint32_t a) { auto it = p.regs.find(a); return it == p.regs.end() ? 0xDEADDEADu : it->second; };
  CHECK(reg(0x28C60) == static_cast<uint32_t>(own >> 8) && reg(0x28E40) == static_cast<uint32_t>(own >> 40));
  CHECK((reg(0x28C70) >> 11 & 3) == 1);                     // B, G, R, A bytes: SWAP_ALT
  CHECK((reg(0x28EC0) >> 14 & 0x3FFF) == 127 && (reg(0x28EC0) & 0x3FFF) == 63);   // the pitch is the width
  uint32_t table[rdna3::abi::kTableBytes / 4];
  gfx11::build_descriptor_table(f.r, l, base, ArrayView<uint32_t>(table, rdna3::abi::kTableBytes / 4));
  const uint32_t* t = table + (rdna3::abi::kImageOffset + rdna3::abi::kImageBytes) / 4;
  CHECK(t[0] == static_cast<uint32_t>(tex >> 8) && (t[1] & 0xFF) == (tex >> 40 & 0xFF));
  CHECK((t[3] & 0xFFF) == (6u | 5u << 3 | 4u << 6 | 7u << 9));   // B, G, R, A bytes: red and blue swapped
  // R, G, B, A bytes: SWAP_STD and the swizzle as it is
  f.r.target_rgba[0] = true;
  f.r.textures[1].rgba = true;
  const uint32_t m = gfx11::build_draw_stream(f.r, l, base, ArrayView<uint32_t>(words, gfx11::kMaxStreamDwords));
  const Parsed q = parse(words, m);
  CHECK(q.ok && (q.regs.at(0x28C70) >> 11 & 3) == 0);
  gfx11::build_descriptor_table(f.r, l, base, ArrayView<uint32_t>(table, rdna3::abi::kTableBytes / 4));
  CHECK((t[3] & 0xFFF) == (4u | 5u << 3 | 6u << 6 | 7u << 9));
  // refused: a target whose rows are not the engine's pitch, an address off 256 bytes, a texture of 100 texels a row
  Fixture odd(100, 50);
  odd.r.target_address[0] = own;
  CHECK(!l.compute(odd.r));
  Fixture off(128, 64);
  off.r.target_address[0] = own + 64;
  CHECK(!l.compute(off.r));
  Fixture wide(128, 64);
  wide.add_texture(0, 100, 8);
  wide.r.textures[0].address = tex;
  CHECK(!l.compute(wide.r));
}

void test_colours() {
  CHECK(gfx11::argb_to_rgba(0x80112233u) == 0x80332211u);
  CHECK(gfx11::rgba_to_argb(gfx11::argb_to_rgba(0x12345678u)) == 0x12345678u);
}

}  // namespace

int main() {
  test_layout();
  test_descriptors();
  test_stream();
  test_colours();
  test_sx_blend_opt();
  test_in_place();
  if (g_failed) {
    printf("Gfx11DrawStreamTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Gfx11DrawStreamTest passed\n");
  return 0;
}
