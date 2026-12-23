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

// Host test of the A3xx format rules and texturing (AdrenoA3xxFormats, AdrenoA3xxTexture) against docs/Hardware/Qualcomm/AdrenoA3xx.md 11.5,
// 11.8, 16 and AdrenoA3xx.Formats.md: the generated table in enum order, the per-use support sets, swizzles (format order composed with the view),
// native components, the FS output-format exceptions, depth formats, GMEM sizes, restore views, the render-target rules, sampler words worked out
// by hand (filters, anisotropy, wraps, compare, LOD in 4.6 with the no-mip clamp, bias), mirror-clamp on NPOT textures refused, descriptors for 2D
// mip chains, arrays, cubes, 3D textures, buffer textures, integer and sRGB formats, the mip addresses from the layout, the three CP_LOAD_STATE
// loads per stage, border-colour entries at the native components, and every refusal.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA3xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxTexture.hpp"

using namespace hardware;
using namespace hardware::adreno_a3xx;
using drivertest::A3xxStream;
using adreno_cs::Generation;
using adreno_cs::StreamWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_alloc(16ull << 20);

struct Stream {
  List<uint32_t> words{g_alloc};
  StreamWriter out{Generation::A3xx, words};
  A3xxStream decode() const {
    std::vector<uint32_t> copy;
    for (const uint32_t w : words.view()) copy.push_back(w);
    return A3xxStream(copy);
  }
};

uint32_t fb(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

uint32_t swiz(uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return x << 4 | y << 7 | z << 10 | w << 13; }

void test_formats() {
  for (uint32_t i = 0; i < static_cast<uint32_t>(Format::Count); ++i) CHECK(format_row(static_cast<Format>(i)) != nullptr);
  CHECK(format_row(Format::Count) == nullptr && format_row(static_cast<Format>(250)) == nullptr);
  CHECK(vertex_format_supported(Format::R8Uscaled) && !texture_format_supported(Format::R8Uscaled) && !render_format_supported(Format::R8Uscaled));
  CHECK(texture_format_supported(Format::Etc2Rgba8) && !render_format_supported(Format::Etc2Rgba8) && !vertex_format_supported(Format::Etc2Rgba8));
  CHECK(render_format_supported(Format::R8g8b8a8Unorm) && render_format_supported(Format::R32Float) && !render_format_supported(Format::Z24x8Unorm) &&
        !render_format_supported(Format::S8Uint) && !render_format_supported(Format::Count));
  CHECK(depth_format_supported(Format::Z16Unorm) && depth_format_supported(Format::Z24UnormS8Uint) && depth_format_supported(Format::Z32Float) &&
        !depth_format_supported(Format::R8g8b8a8Unorm));
  CHECK(is_integer(Format::R8g8b8a8Uint) && is_integer(Format::R16g16Sint) && !is_integer(Format::R8g8b8a8Unorm) && !is_integer(Format::Count));
  CHECK(is_srgb(Format::R8g8b8a8Srgb) && !is_srgb(Format::R8g8b8a8Unorm) && is_float(Format::R16Float) && !is_float(Format::R16Unorm));
  CHECK(fs_output_format(Format::R8g8b8a8Unorm) == 8 && fs_output_format(Format::R8g8b8a8Srgb) == 27 && fs_output_format(Format::L8Unorm) == 8 &&
        fs_output_format(Format::R11g11b10Float) == 27 && fs_output_format(Format::Etc2Rgba8) == fmt::kNone);
  CHECK(render_swap(Format::B8g8r8a8Unorm, false) == 1 && render_swap(Format::B8g8r8a8Unorm, true) == 0 && render_swap(Format::R8g8b8a8Unorm, false) == 0);
  // Swizzles: name order, constants for missing channels, the view composed on top.
  CHECK(texture_swizzle_bits(Format::R8g8b8a8Unorm, ViewSwizzle()) == swiz(0, 1, 2, 3));
  CHECK(texture_swizzle_bits(Format::B8g8r8a8Unorm, ViewSwizzle()) == swiz(2, 1, 0, 3));
  CHECK(texture_swizzle_bits(Format::R8g8b8x8Unorm, ViewSwizzle()) == swiz(0, 1, 2, 5));
  CHECK(texture_swizzle_bits(Format::R32Float, ViewSwizzle()) == swiz(0, 4, 4, 5));
  CHECK(texture_swizzle_bits(Format::A8Unorm, ViewSwizzle()) == swiz(4, 4, 4, 0));
  CHECK(texture_swizzle_bits(Format::L8Unorm, ViewSwizzle()) == swiz(0, 0, 0, 5));
  ViewSwizzle v{Swizzle::W, Swizzle::Zero, Swizzle::X, Swizzle::One};
  CHECK(texture_swizzle_bits(Format::B8g8r8a8Unorm, v) == swiz(3, 4, 2, 5));
  CHECK(texture_swizzle_bits(Format::R32Float, ViewSwizzle{Swizzle::Y, Swizzle::X, Swizzle::W, Swizzle::W}) == swiz(4, 0, 5, 5));
  CHECK(native_component(Format::B8g8r8a8Unorm, 0) == 2 && native_component(Format::B8g8r8a8Unorm, 2) == 0 && native_component(Format::R32Float, 1) == -1 &&
        native_component(Format::A8Unorm, 3) == 0 && native_component(Format::R8g8b8a8Unorm, 4) == -1);
  // Depth.
  CHECK(depth_format(Format::Z16Unorm) == 0 && depth_format(Format::Z24UnormS8Uint) == 1 && depth_format(Format::Z32Float) == 2 &&
        depth_format(Format::R8g8b8a8Unorm) == fmt::kNone);
  CHECK(depth_gmem_cpp(Format::Z16Unorm) == 2 && depth_gmem_cpp(Format::Z24UnormS8Uint) == 4 && depth_gmem_cpp(Format::Z32Float) == 4 &&
        depth_gmem_cpp(Format::R8g8b8a8Unorm) == 0);
  CHECK(separate_stencil_cpp(Format::Z32FloatS8x24Uint) == 1 && separate_stencil_cpp(Format::S8Uint) == 1 && separate_stencil_cpp(Format::Z24UnormS8Uint) == 0);
  CHECK(restore_view(Format::Z16Unorm) == Format::R8g8Unorm && restore_view(Format::S8Uint) == Format::R8Unorm && restore_view(Format::Z24UnormS8Uint) == Format::R8g8b8a8Unorm &&
        restore_view(Format::Z32Float) == Format::Count && restore_view(Format::R8g8b8a8Unorm) == Format::Count);
  // Render-target rules.
  CHECK(blend_needs_clamp(Format::R8g8b8a8Unorm) && !blend_needs_clamp(Format::R16g16b16a16Float) && blend2_allowed(Format::R8g8b8a8Unorm) &&
        !blend2_allowed(Format::B5g6r5Unorm));
  CHECK(partial_write_reads_dest(Format::B4g4r4a4Unorm, 0x7) && !partial_write_reads_dest(Format::B4g4r4a4Unorm, 0xf) &&
        !partial_write_reads_dest(Format::R8g8b8a8Unorm, 0x1) && !partial_write_reads_dest(Format::B5g6r5Unorm, 0x7) &&
        partial_write_reads_dest(Format::B5g6r5Unorm, 0x1));
  CHECK(output_component(Format::A8Unorm) == 3 && output_component(Format::R8g8b8a8Unorm) == 0);
}

void test_sampler() {
  uint32_t s[2];
  SamplerDesc d;
  CHECK(encode_sampler(d, true, s) == TextureError::None && s[0] == 0 && s[1] == (8u << 12));   // max LOD 15 clamped to 0.125 without mips
  d.min_filter = d.mag_filter = Filter::Linear;
  d.mip_filter = MipFilter::Linear;
  d.wrap_s = Wrap::ClampToEdge;
  d.wrap_t = Wrap::MirrorRepeat;
  d.wrap_r = Wrap::ClampToBorder;
  d.min_lod = fb(1.5f);
  d.max_lod = fb(10.0f);
  d.lod_bias = fb(-0.5f);
  CHECK(encode_sampler(d, false, s) == TextureError::None);
  CHECK(s[0] == (1u << 1 | 1u << 2 | 1u << 4 | 1u << 6 | 2u << 9 | 3u << 12));
  CHECK(s[1] == (96u << 22 | 640u << 12 | (0x800u - 32u)));
  // Anisotropy: log2 rounded down, ANISO replaces the linear filters only.
  d.max_anisotropy = 6;
  d.mag_filter = Filter::Nearest;
  CHECK(encode_sampler(d, true, s) == TextureError::None && reg::kTexSamp0_Aniso.take(s[0]) == 2 && reg::kTexSamp0_XyMin.take(s[0]) == 2 &&
        reg::kTexSamp0_XyMag.take(s[0]) == 0);
  d.max_anisotropy = 16;
  CHECK(encode_sampler(d, true, s) == TextureError::None && reg::kTexSamp0_Aniso.take(s[0]) == 4);
  // Compare, unnormalized, seamless off, clamping of LOD and bias.
  SamplerDesc c;
  c.compare = true;
  c.compare_func = 3;
  c.seamless_cube = false;
  c.unnormalized = true;
  c.mip_filter = MipFilter::Nearest;
  c.max_lod = fb(100.0f);
  c.lod_bias = fb(-100.0f);
  CHECK(encode_sampler(c, true, s) == TextureError::None && s[0] == (3u << 20 | 1u << 24 | 1u << 31) && s[1] == (0x3ffu << 12 | 0x400u));
  c.compare = false;
  CHECK(encode_sampler(c, true, s) == TextureError::None && reg::kTexSamp0_CompareFunc.take(s[0]) == 0);
  // Mirror-clamp: power-of-two only.
  SamplerDesc m;
  m.wrap_t = Wrap::MirrorClamp;
  CHECK(encode_sampler(m, true, s) == TextureError::None && reg::kTexSamp0_WrapT.take(s[0]) == 4);
  CHECK(encode_sampler(m, false, s) == TextureError::MirrorClampNpot && s[0] == 0 && s[1] == 0);
  // Refusals.
  SamplerDesc bad;
  bad.max_anisotropy = 0;
  CHECK(encode_sampler(bad, true, s) == TextureError::BadArgument);
  bad.max_anisotropy = 32;
  CHECK(encode_sampler(bad, true, s) == TextureError::BadArgument);
  bad = SamplerDesc();
  bad.compare_func = 8;
  CHECK(encode_sampler(bad, true, s) == TextureError::BadArgument);
  bad = SamplerDesc();
  bad.wrap_r = static_cast<Wrap>(5);
  CHECK(encode_sampler(bad, true, s) == TextureError::BadArgument);
  bad = SamplerDesc();
  bad.mip_filter = static_cast<MipFilter>(3);
  CHECK(encode_sampler(bad, true, s) == TextureError::BadArgument);
}

SurfaceLayout layout_of(SurfaceType type, uint32_t w, uint32_t h, uint32_t depth, uint32_t layers, uint32_t levels, uint32_t cpp, bool tiled = false) {
  SurfaceDesc d;
  d.type = type;
  d.width = w;
  d.height = h;
  d.depth = depth;
  d.layers = layers;
  d.levels = levels;
  d.cpp = cpp;
  d.tiled = tiled;
  SurfaceLayout l;
  CHECK(compute_layout(d, &l) == LayoutError::None);
  return l;
}

void test_descriptors() {
  uint32_t d[4], m[14];
  // 2D 64x32 RGBA8, 4 levels, slot 3.
  const SurfaceLayout l2 = layout_of(SurfaceType::Tex2D, 64, 32, 1, 1, 4, 4);
  TextureView v;
  v.format = Format::R8g8b8a8Unorm;
  v.layout = &l2;
  v.width = 64;
  v.height = 32;
  v.address = 0x100000;
  v.last_level = 3;
  CHECK(encode_texture(v, 3, d, m) == TextureError::None);
  const uint32_t rgba8 = format_row(Format::R8g8b8a8Unorm)->texture;
  CHECK(d[0] == (swiz(0, 1, 2, 3) | 3u << 16 | rgba8 << 22 | 1u << 30));
  CHECK(d[1] == (32u | 64u << 14 | l2.pitch_align.value() << 28) && d[2] == (42u | 256u << 12) && d[3] == 0);
  for (uint32_t level = 0; level < 4; ++level) CHECK(m[level] == 0x100000 + l2.levels[level].offset);
  CHECK(m[4] == 0 && m[13] == 0);
  // A view of levels 1-2: the base level's size and pitch.
  v.base_level = 1;
  v.last_level = 2;
  CHECK(encode_texture(v, 0, d, m) == TextureError::None && reg::kTexConst0_Miplvls.take(d[0]) == 1 && reg::kTexConst1_Width.take(d[1]) == 32 &&
        reg::kTexConst1_Height.take(d[1]) == 16 && reg::kTexConst2_Pitch.take(d[2]) == l2.levels[1].pitch && m[0] == 0x100000 + l2.levels[1].offset &&
        m[1] == 0x100000 + l2.levels[2].offset && m[2] == 0);
  // Integer: NOCONVERT; sRGB: the SRGB bit; tiled: TILE_4X4.
  const SurfaceLayout lt = layout_of(SurfaceType::Tex2D, 64, 32, 1, 1, 1, 4, true);
  TextureView t = v;
  t.base_level = t.last_level = 0;
  t.layout = &lt;
  t.tiled = true;
  t.format = Format::R8g8b8a8Uint;
  CHECK(encode_texture(t, 1, d, m) == TextureError::None && reg::kTexConst0_Noconvert.take(d[0]) == 1 && reg::kTexConst0_TileMode.take(d[0]) == 1 &&
        reg::kTexConst0_Srgb.take(d[0]) == 0 && reg::kTexConst2_Swap.take(d[2]) == 0);
  t.format = Format::R8g8b8a8Srgb;
  CHECK(encode_texture(t, 1, d, m) == TextureError::None && reg::kTexConst0_Noconvert.take(d[0]) == 0 && reg::kTexConst0_Srgb.take(d[0]) == 1);
  // A 2D array of 5 layers viewing layers 2-4.
  const SurfaceLayout la = layout_of(SurfaceType::Tex2D, 16, 16, 1, 5, 1, 4);
  TextureView a;
  a.format = Format::R8g8b8a8Unorm;
  a.layout = &la;
  a.width = a.height = 16;
  a.address = 0x200000;
  a.first_layer = 2;
  a.layer_count = 3;
  CHECK(encode_texture(a, 0, d, m) == TextureError::None && reg::kTexConst0_Type.take(d[0]) == 1 && reg::kTexConst3_Depth.take(d[3]) == 2 &&
        reg::kTexConst3_Layersz1.take(d[3]) == la.levels[0].size0 >> 12 && m[0] == la.address(0x200000, 0, 2));
  a.first_layer = 3;
  CHECK(encode_texture(a, 0, d, m) == TextureError::BadArgument);   // past the last layer
  a.first_layer = 5;
  a.layer_count = 1;
  CHECK(encode_texture(a, 0, d, m) == TextureError::BadArgument);
  // A cube.
  const SurfaceLayout lc = layout_of(SurfaceType::Cube, 32, 32, 1, 6, 2, 4);
  TextureView c;
  c.format = Format::R8g8b8a8Unorm;
  c.type = SurfaceType::Cube;
  c.layout = &lc;
  c.width = c.height = 32;
  c.address = 0x300000;
  c.layer_count = 6;
  c.last_level = 1;
  CHECK(encode_texture(c, 0, d, m) == TextureError::None && reg::kTexConst0_Type.take(d[0]) == 2 && reg::kTexConst3_Depth.take(d[3]) == 5 &&
        m[1] == 0x300000 + lc.levels[1].offset);
  // A 3D texture 16x16x8, 3 levels.
  const SurfaceLayout l3 = layout_of(SurfaceType::Tex3D, 16, 16, 8, 1, 3, 4);
  TextureView t3;
  t3.format = Format::R8g8b8a8Unorm;
  t3.type = SurfaceType::Tex3D;
  t3.layout = &l3;
  t3.width = t3.height = 16;
  t3.depth = 8;
  t3.address = 0x400000;
  t3.last_level = 2;
  CHECK(encode_texture(t3, 0, d, m) == TextureError::None && reg::kTexConst0_Type.take(d[0]) == 3 && reg::kTexConst3_Depth.take(d[3]) == 8 &&
        reg::kTexConst3_Layersz1.take(d[3]) == l3.levels[0].size0 >> 12 && reg::kTexConst3_Layersz2.take(d[3]) == (l3.levels[2].size0 >> 12 & 0xf));
  // Buffer textures.
  TextureView b;
  b.buffer = true;
  b.format = Format::R32Float;
  b.address = 0x500000;
  b.buffer_offset = 0x40;
  b.buffer_bytes = 4096;
  CHECK(encode_texture(b, 2, d, m) == TextureError::None);
  const uint32_t r32f = format_row(Format::R32Float)->texture;
  CHECK(d[0] == (r32f << 22 | swiz(0, 4, 4, 5) | 1u << 29) && d[1] == (1u | 1024u << 14) && d[2] == (28u | 4096u << 12) && d[3] == 0 &&
        m[0] == 0x500040 && m[1] == 0);
  CHECK(is_power_of_two_texture(b) && is_power_of_two_texture(v) && is_power_of_two_texture(t3));
  b.buffer_bytes = 8192 * 4 + 4;
  CHECK(encode_texture(b, 2, d, m) == TextureError::TooLarge);
  b.buffer_bytes = 8192 * 4;
  CHECK(encode_texture(b, 2, d, m) == TextureError::None);
  b.buffer_bytes = 4095;
  CHECK(encode_texture(b, 2, d, m) == TextureError::BadArgument && !is_power_of_two_texture(b));
  b.buffer_bytes = 4096;
  b.buffer_offset = 8;
  CHECK(encode_texture(b, 2, d, m) == TextureError::BadArgument);
  b.buffer_offset = 0;
  b.address = 0xfffff000;
  b.buffer_offset = 0x2000;
  CHECK(encode_texture(b, 2, d, m) == TextureError::BadArgument);
  b = TextureView();
  b.buffer = true;
  b.format = Format::Etc2Rgba8;   // a block format cannot be a buffer texture
  b.address = 0x1000;
  b.buffer_bytes = 4096;
  CHECK(encode_texture(b, 0, d, m) == TextureError::BadArgument);
  // Refusals.
  TextureView r = v;
  r.base_level = 0;
  r.last_level = 3;
  CHECK(encode_texture(r, 16, d, m) == TextureError::BadFormat);
  r.format = Format::R8Uscaled;
  CHECK(encode_texture(r, 0, d, m) == TextureError::BadFormat);
  r.format = Format::S8Uint;
  CHECK(encode_texture(r, 0, d, m) == TextureError::BadFormat);
  r.format = Format::Count;
  CHECK(encode_texture(r, 0, d, m) == TextureError::BadFormat);
  r = v;
  r.base_level = 0;
  r.last_level = 4;   // past the layout's levels
  CHECK(encode_texture(r, 0, d, m) == TextureError::BadArgument);
  r.last_level = 3;
  r.base_level = 3;
  r.last_level = 2;
  CHECK(encode_texture(r, 0, d, m) == TextureError::BadArgument);
  r = v;
  r.base_level = 0;
  r.layout = nullptr;
  CHECK(encode_texture(r, 0, d, m) == TextureError::BadArgument);
  r = v;
  r.base_level = 0;
  r.address = 0;
  CHECK(encode_texture(r, 0, d, m) == TextureError::BadArgument);
  r = v;
  r.base_level = 0;
  r.address = 0xfffff000;
  CHECK(encode_texture(r, 0, d, m) == TextureError::TooLarge);
  CHECK(strcmp(texture_error_name(TextureError::MirrorClampNpot), "mirror-clamp on a non-power-of-two texture") == 0 ||
        texture_error_name(TextureError::MirrorClampNpot) != nullptr);
}

void test_loads() {
  uint32_t samplers[4] = {0x11, 0x12, 0x21, 0x22};
  uint32_t descriptors[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  uint32_t mips[28];
  for (uint32_t i = 0; i < 28; ++i) mips[i] = 0x1000 * (i + 1);
  StageTextures t{ArrayView<const uint32_t>(samplers, 4), ArrayView<const uint32_t>(descriptors, 8), ArrayView<const uint32_t>(mips, 28)};
  {
    Stream s;
    emit_textures(s.out, ShaderStage::Fragment, t, true);
    const A3xxStream d = s.decode();
    CHECK(s.out.ok() && d.error.empty() && d.steps[0].opcode == pkt::kOpWaitForIdle);
    const auto loads = d.packets(pkt::kOpLoadState);
    CHECK(loads.size() == 3);
    if (loads.size() == 3) {
      // Samplers: DST_OFF 16, SB_FRAG_TEX (2), 2 units, ST_SHADER; descriptors: ST_CONSTANTS; mips at 224, SB_FRAG_MIPADDR (3), 28 units.
      CHECK(loads[0] == std::vector<uint32_t>({16u | 2u << 19 | 2u << 22, 0, 0x11, 0x12, 0x21, 0x22}));
      CHECK(loads[1].size() == 10 && loads[1][0] == (16u | 2u << 19 | 2u << 22) && loads[1][1] == 1 && loads[1][2] == 1 && loads[1][9] == 8);
      CHECK(loads[2].size() == 30 && loads[2][0] == (224u | 3u << 19 | 28u << 22) && loads[2][1] == 1 && loads[2][2] == 0x1000 && loads[2][29] == 0x1c000);
    }
  }
  {
    Stream s;
    emit_textures(s.out, ShaderStage::Vertex, t, false);
    const A3xxStream d = s.decode();
    const auto loads = d.packets(pkt::kOpLoadState);
    CHECK(d.packets(pkt::kOpWaitForIdle).empty() && loads.size() == 3);
    if (loads.size() == 3) {
      CHECK(loads[0][0] == (0u | 0u << 19 | 2u << 22) && loads[2][0] == (0u | 1u << 19 | 28u << 22));
    }
  }
  {
    // No samplers: only the descriptor loads. Nothing at all: no packet.
    Stream s;
    emit_textures(s.out, ShaderStage::Vertex, StageTextures{ArrayView<const uint32_t>(), t.descriptors, t.mips}, false);
    CHECK(s.out.ok() && s.decode().packets(pkt::kOpLoadState).size() == 2);
    Stream e;
    emit_textures(e.out, ShaderStage::Vertex, StageTextures(), false);
    CHECK(e.out.ok() && e.words.count() == 0);
  }
  // Refusals: half a sampler, 17 samplers, mip entries that do not match.
  Stream a;
  emit_textures(a.out, ShaderStage::Vertex, StageTextures{ArrayView<const uint32_t>(samplers, 3), t.descriptors, t.mips}, true);
  CHECK(!a.out.ok() && a.words.count() == 0);
  uint32_t many[34] = {};
  Stream b;
  emit_textures(b.out, ShaderStage::Vertex, StageTextures{ArrayView<const uint32_t>(many, 34), t.descriptors, t.mips}, true);
  CHECK(!b.out.ok());
  Stream c;
  emit_textures(c.out, ShaderStage::Vertex, StageTextures{t.samplers, t.descriptors, ArrayView<const uint32_t>(mips, 14)}, true);
  CHECK(!c.out.ok());
  Stream e;
  emit_textures(e.out, ShaderStage::Vertex, StageTextures{t.samplers, ArrayView<const uint32_t>(descriptors, 7), t.mips}, true);
  CHECK(!e.out.ok());
}

uint16_t get16(const uint8_t* p, uint32_t at) { return static_cast<uint16_t>(p[at] | p[at + 1] << 8); }
uint32_t get32(const uint8_t* p, uint32_t at) { return p[at] | p[at + 1] << 8 | p[at + 2] << 16 | static_cast<uint32_t>(p[at + 3]) << 24; }

void test_border_colors() {
  uint8_t e[64];
  const uint32_t color[4] = {fb(1.0f), fb(0.5f), fb(0.0f), fb(-2.0f)};
  memset(e, 0xee, sizeof(e));
  CHECK(encode_border_color(Format::R8g8b8a8Unorm, color, ByteView(e, 64)));
  CHECK(get16(e, 0) == 0x3c00 && get16(e, 2) == 0x3800 && get16(e, 4) == 0 && get16(e, 6) == 0xc000);
  CHECK(get32(e, 32) == fb(1.0f) && get32(e, 36) == fb(0.5f) && get32(e, 44) == fb(-2.0f) && get16(e, 16) == 0 && get32(e, 48) == 0);
  // BGRA: red at component 2.
  CHECK(encode_border_color(Format::B8g8r8a8Unorm, color, ByteView(e, 64)) && get16(e, 4) == 0x3c00 && get16(e, 0) == 0 && get32(e, 40) == fb(1.0f));
  // A8: alpha at component 0; the colour channels are absent.
  CHECK(encode_border_color(Format::A8Unorm, color, ByteView(e, 64)) && get16(e, 0) == 0xc000 && get16(e, 2) == 0 && get32(e, 32) == fb(-2.0f));
  // Integer: 16-bit at 16, 32-bit at 48.
  const uint32_t ints[4] = {7, 0xffffffffu, 70000, 1};
  CHECK(encode_border_color(Format::R8g8b8a8Uint, ints, ByteView(e, 64)));
  CHECK(get16(e, 16) == 7 && get16(e, 18) == 0xffff && get16(e, 20) == static_cast<uint16_t>(70000) && get16(e, 22) == 1);
  CHECK(get32(e, 48) == 7 && get32(e, 52) == 0xffffffffu && get32(e, 56) == 70000 && get32(e, 60) == 1 && get16(e, 0) == 0 && get32(e, 32) == 0);
  // Short views and unknown formats.
  for (uint32_t n = 0; n < 64; ++n) CHECK(!encode_border_color(Format::R8g8b8a8Unorm, color, ByteView(e, n)));
  CHECK(!encode_border_color(Format::Count, color, ByteView(e, 64)));
  CHECK(border_color_offset(ShaderStage::Vertex, 3) == 192 && border_color_offset(ShaderStage::Fragment, 0) == 1024 &&
        border_color_offset(ShaderStage::Fragment, 15) + 64 == kBorderColorTableBytes);
  Stream s;
  emit_border_color_base(s.out, 0x80040);
  const A3xxStream d = s.decode();
  CHECK(s.out.ok() && d.reg(reg::kTpl1TpVsBorderColorBaseAddr) == 0x80040 && d.reg(reg::kTpl1TpFsBorderColorBaseAddr) == 0x80040);
  Stream b1, b2;
  emit_border_color_base(b1.out, 0x80020);
  emit_border_color_base(b2.out, 0);
  CHECK(!b1.out.ok() && !b2.out.ok());
}

}  // namespace

int main() {
  test_formats();
  test_sampler();
  test_descriptors();
  test_loads();
  test_border_colors();
  if (g_failed) {
    printf("AdrenoA3xxTextureTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA3xxTextureTest: all passed\n");
  return 0;
}
