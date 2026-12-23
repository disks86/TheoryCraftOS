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

// Surfaces, binding tables, samplers and the depth buffer of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md 11.12 to 11.14):
// RENDER_SURFACE_STATE for textures, render targets, cube maps, the null and buffer surfaces, format capabilities per generation, the
// image view of a mip level with its intra-tile offset (and the 965's refusal), binding tables, SAMPLER_STATE with every rule of 11.13,
// the border colour in each representation, 3DSTATE_DEPTH_BUFFER and the null depth buffer, and every refusal. Expected dwords are
// worked out by hand from the companion's field tables.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4SurfaceState.hpp"

using namespace hardware::intel_gen4;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Out {
  uint32_t d[12];
  uint32_t n;
  explicit Out(uint32_t dwords) : n(dwords) {
    for (uint32_t& x : d) x = 0xDEADBEEF;
  }
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(d, n); }
};

RenderSurfaceDesc texture_2d() {
  RenderSurfaceDesc d;
  d.format = format::kR8g8b8a8Unorm;
  d.width = 256;
  d.height = 128;
  d.levels = 9;
  d.base_level = 1;
  d.pitch = 1024;
  d.tiling = Tiling::X;
  d.address = 0x100000;
  return d;
}

void test_surface_state() {
  {
    Out o(surface_state_dwords(GenIndex::G4x));
    CHECK(o.n == 6);
    CHECK(build_surface_state(GenIndex::G4x, texture_2d(), o.view()) == MemStatus::Ok);
    CHECK(o.d[0] == 0x231C0000u && o.d[1] == 0x100000u && o.d[2] == 0x3F83FE0u && o.d[3] == 0x1FFAu && o.d[4] == 0x10000000u && o.d[5] == 0);
    Out g(surface_state_dwords(GenIndex::Gen4));
    CHECK(g.n == 5 && build_surface_state(GenIndex::Gen4, texture_2d(), g.view()) == MemStatus::Ok && g.d[3] == 0x1FFAu);
  }
  {
    RenderSurfaceDesc rt;
    rt.role = SurfaceRole::RenderTarget;
    rt.format = format::kB8g8r8a8Unorm;
    rt.width = 64;
    rt.height = 64;
    rt.level = 2;
    rt.pitch = 512;
    rt.tiling = Tiling::Y;
    rt.address = 0x200000;
    rt.blend = true;
    rt.write_disables = kWriteDisableAlpha;
    rt.x_offset = 8;
    rt.y_offset = 4;
    Out o(surface_state_dwords(GenIndex::Ironlake));
    CHECK(build_surface_state(GenIndex::Ironlake, rt, o.view()) == MemStatus::Ok);
    CHECK(o.d[0] == 0x23022000u && o.d[2] == ((2u << 2) | (63u << 6) | (63u << 19)) && o.d[3] == (3u | (511u << 3)));
    CHECK(o.d[4] == 0 && o.d[5] == 0x04200000u);
    Out g(surface_state_dwords(GenIndex::Gen4));
    CHECK(build_surface_state(GenIndex::Gen4, rt, g.view()) == MemStatus::Unsupported && g.d[0] == 0xDEADBEEF);   // no offsets on the 965
    rt.x_offset = 6;
    CHECK(build_surface_state(GenIndex::Ironlake, rt, o.view()) == MemStatus::BadArgument);
    rt.x_offset = 0;
    rt.y_offset = 0;
    rt.depth = 4;
    rt.first_layer = 2;
    rt.layer_count = 2;
    CHECK(build_surface_state(GenIndex::Ironlake, rt, o.view()) == MemStatus::Ok && o.d[4] == ((2u << 17) | (1u << 8)) && (o.d[3] >> 21) == 3);
    rt.layer_count = 3;   // beyond the layers
    CHECK(build_surface_state(GenIndex::Ironlake, rt, o.view()) == MemStatus::BadArgument);
  }
  {
    // A cube map: all six faces, depth = layers / 6 - 1.
    RenderSurfaceDesc c = texture_2d();
    c.type = SurfaceType::Cube;
    c.width = c.height = 64;
    c.depth = 12;
    c.levels = 1;
    c.base_level = 0;
    Out o(surface_state_dwords(GenIndex::Ironlake));
    CHECK(build_surface_state(GenIndex::Ironlake, c, o.view()) == MemStatus::Ok);
    CHECK((o.d[0] >> 29) == 3 && (o.d[0] & 0x3Fu) == 0x3Fu && (o.d[3] >> 21) == 1);
    c.depth = 8;
    CHECK(build_surface_state(GenIndex::Ironlake, c, o.view()) == MemStatus::BadArgument);
  }
  // Format capabilities per generation and use.
  Out o(surface_state_dwords(GenIndex::G4x));
  RenderSurfaceDesc x = texture_2d();
  x.format = 0x003;   // R32G32B32A32_UNORM cannot be sampled
  CHECK(build_surface_state(GenIndex::G4x, x, o.view()) == MemStatus::Unsupported);
  x.format = 0x1FF;
  CHECK(build_surface_state(GenIndex::G4x, x, o.view()) == MemStatus::Unsupported);
  x = texture_2d();
  x.role = SurfaceRole::RenderTarget;
  x.format = format::kR32g32b32Float;   // not a render target
  CHECK(build_surface_state(GenIndex::Ironlake, x, o.view()) == MemStatus::Unsupported);
  x.format = 0x080;   // R16G16B16A16_UNORM blends from G4X on
  x.blend = true;
  Out g(surface_state_dwords(GenIndex::Gen4));
  CHECK(build_surface_state(GenIndex::Gen4, x, g.view()) == MemStatus::Unsupported);
  CHECK(build_surface_state(GenIndex::G4x, x, o.view()) == MemStatus::Ok);
  x = texture_2d();
  x.blend = true;   // blending is a render-target property
  CHECK(build_surface_state(GenIndex::G4x, x, o.view()) == MemStatus::BadArgument);
  x = texture_2d();
  x.address = 0x100040;   // tiled surfaces start on a page
  CHECK(build_surface_state(GenIndex::G4x, x, o.view()) == MemStatus::BadArgument);
  x.tiling = Tiling::Linear;
  CHECK(build_surface_state(GenIndex::G4x, x, o.view()) == MemStatus::Ok && o.d[1] == 0x100040u && (o.d[3] & 3u) == 0);
  x = texture_2d();
  x.width = 8193;
  CHECK(build_surface_state(GenIndex::G4x, x, o.view()) == MemStatus::BadArgument);
  x = texture_2d();
  x.type = SurfaceType::Type1D;
  CHECK(build_surface_state(GenIndex::G4x, x, o.view()) == MemStatus::BadArgument);
  x.height = 1;
  CHECK(build_surface_state(GenIndex::G4x, x, o.view()) == MemStatus::Ok && (o.d[0] >> 29) == 0);
  x = texture_2d();
  x.base_level = 9;
  CHECK(build_surface_state(GenIndex::G4x, x, o.view()) == MemStatus::BadArgument);
  x = texture_2d();
  x.type = SurfaceType::Buffer;
  CHECK(build_surface_state(GenIndex::G4x, x, o.view()) == MemStatus::BadArgument);
  Out wrong(5);
  CHECK(build_surface_state(GenIndex::G4x, texture_2d(), wrong.view()) == MemStatus::BadArgument);
}

void test_null_and_buffer() {
  Out o(surface_state_dwords(GenIndex::G4x));
  CHECK(build_null_surface(GenIndex::G4x, 800, 600, 1, o.view()) == MemStatus::Ok);
  CHECK(o.d[0] == 0xE35C0000u && o.d[1] == 0 && o.d[2] == 0x12B8C7C0u && o.d[3] == 2u && o.d[4] == 0 && o.d[5] == 0);
  CHECK(build_null_surface(GenIndex::G4x, 0, 600, 1, o.view()) == MemStatus::BadArgument);

  CHECK(build_buffer_surface(GenIndex::G4x, format::kR32g32b32a32Float, 0x200000, 1000, 16, o.view()) == MemStatus::Ok);
  CHECK(o.d[0] == 0x80000000u && o.d[1] == 0x200000u && o.d[2] == 0x3819C0u && o.d[3] == 0x78u);
  CHECK(build_buffer_surface(GenIndex::G4x, format::kR32Float, 0x10000000, kMaxBufferElements, 4, o.view()) == MemStatus::Ok);
  CHECK(o.d[2] == ((0x7Fu << 6) | (0x1FFFu << 19)) && (o.d[3] >> 21) == 0x7Fu && ((o.d[3] >> 3) & 0x1FFFFu) == 3u);
  CHECK(build_buffer_surface(GenIndex::G4x, format::kR32Float, 0, kMaxBufferElements + 1, 4, o.view()) == MemStatus::BadArgument);
  CHECK(build_buffer_surface(GenIndex::G4x, format::kR32Float, 0, 0, 4, o.view()) == MemStatus::BadArgument);
  CHECK(build_buffer_surface(GenIndex::G4x, format::kR32Float, 0xFFFFF000u, 0x1000, 4, o.view()) == MemStatus::BadArgument);
  CHECK(build_buffer_surface(GenIndex::G4x, format::kR32Float, 0, 16, 4096, o.view()) == MemStatus::BadArgument);
  CHECK(build_buffer_surface(GenIndex::G4x, 0x003, 0, 16, 16, o.view()) == MemStatus::Unsupported);
}

void test_image_view() {
  SurfaceDesc desc;
  desc.width = desc.height = 64;
  desc.levels = 7;
  desc.bytes_per_block = 4;
  SurfaceLayout layout;
  CHECK(layout_surface(Group::G45, desc, &layout) == MemStatus::Ok);
  uint32_t pitch = 0;
  uint64_t bytes = 0;
  CHECK(surface_size(layout, Tiling::X, &pitch, &bytes) == MemStatus::Ok && pitch == 512);
  ImageView v;
  // Level 1 at (0, 64): the start of tile row 8, no offset.
  CHECK(image_view(GenIndex::G4x, layout, Tiling::X, pitch, 0x100000, 1, 0, 64, 64, &v) == MemStatus::Ok);
  CHECK(v.address == 0x108000u && v.x_offset == 0 && v.y_offset == 0 && v.width == 32 && v.height == 32);
  // Level 2 at (32, 64): the same tile, 32 texels in.
  CHECK(image_view(GenIndex::G4x, layout, Tiling::X, pitch, 0x100000, 2, 0, 64, 64, &v) == MemStatus::Ok);
  CHECK(v.address == 0x108000u && v.x_offset == 32 && v.y_offset == 0 && v.width == 16);
  // Level 6 at (32, 94): tile row 11, six rows in.
  CHECK(image_view(GenIndex::Ironlake, layout, Tiling::X, pitch, 0x100000, 6, 0, 64, 64, &v) == MemStatus::Ok);
  CHECK(v.address == 0x10B000u && v.x_offset == 32 && v.y_offset == 6 && v.width == 1 && v.height == 1);
  // The 965 cannot express an offset: the caller renders through a temporary.
  CHECK(image_view(GenIndex::Gen4, layout, Tiling::X, pitch, 0x100000, 2, 0, 64, 64, &v) == MemStatus::Unsupported);
  CHECK(image_view(GenIndex::Gen4, layout, Tiling::X, pitch, 0x100000, 1, 0, 64, 64, &v) == MemStatus::Ok);
  // Linear: the whole offset in the address.
  CHECK(surface_size(layout, Tiling::Linear, &pitch, &bytes) == MemStatus::Ok && pitch == 256);
  CHECK(image_view(GenIndex::Gen4, layout, Tiling::Linear, pitch, 0x100000, 2, 0, 64, 64, &v) == MemStatus::Ok);
  CHECK(v.address == 0x100000u + 64u * 256u + 32u * 4u && v.x_offset == 0 && v.y_offset == 0);
  // Y tiles: 32 texels x 32 rows; level 2 starts on a tile boundary.
  CHECK(surface_size(layout, Tiling::Y, &pitch, &bytes) == MemStatus::Ok && pitch == 256);
  CHECK(image_view(GenIndex::Gen4, layout, Tiling::Y, pitch, 0x100000, 2, 0, 64, 64, &v) == MemStatus::Ok);
  CHECK(v.address == 0x100000u + (2u * 2u + 1u) * 4096u && v.x_offset == 0 && v.y_offset == 0);
  CHECK(image_view(GenIndex::G4x, layout, Tiling::X, 512, 0x100800, 1, 0, 64, 64, &v) == MemStatus::BadArgument);   // base not a page
  CHECK(image_view(GenIndex::G4x, layout, Tiling::X, 512, 0x100000, 7, 0, 64, 64, &v) == MemStatus::BadArgument);
}

void test_binding_tables() {
  StateBases bases{0, 0x30000, 0};
  const uint32_t states[3] = {0x30020, 0x30040, 0x30100};
  uint32_t table[3] = {};
  CHECK(build_binding_table(bases, ArrayView<const uint32_t>(states), ArrayView<uint32_t>(table)) == MemStatus::Ok);
  CHECK(table[0] == 0x20 && table[1] == 0x40 && table[2] == 0x100);
  const uint32_t bad[1] = {0x30030};
  uint32_t one[1] = {};
  CHECK(build_binding_table(bases, ArrayView<const uint32_t>(bad), ArrayView<uint32_t>(one)) == MemStatus::BadArgument);
  CHECK(build_binding_table(bases, ArrayView<const uint32_t>(states), ArrayView<uint32_t>(one)) == MemStatus::BadArgument);
  CHECK(build_binding_table(bases, ArrayView<const uint32_t>(), ArrayView<uint32_t>()) == MemStatus::BadArgument);
  PixelBindingLayout l;
  CHECK(pixel_binding_layout(0, 3, 1, &l) == MemStatus::Ok && l.render_targets == 1 && l.first_texture == 1 && l.first_buffer == 4 &&
        l.entries == 5);
  CHECK(pixel_binding_layout(8, 0, 0, &l) == MemStatus::Ok && l.entries == 8);
  CHECK(pixel_binding_layout(9, 0, 0, &l) == MemStatus::BadArgument);
  CHECK(pixel_binding_layout(8, 247, 1, &l) == MemStatus::BadArgument);
}

void test_samplers() {
  uint32_t s[4] = {};
  SamplerDesc d;
  CHECK(build_sampler_state(GenIndex::G4x, d, ArrayView<uint32_t>(s)) == MemStatus::Ok);
  CHECK(s[0] == 0x10024000u && s[1] == 0x340000u && s[2] == 0 && s[3] == 0x7E000u);
  // Legacy clamp: border while filtering, edge with a nearest filter.
  d.wrap_s = TexWrap::LegacyClamp;
  CHECK(build_sampler_state(GenIndex::G4x, d, ArrayView<uint32_t>(s)) == MemStatus::Ok && ((s[1] >> 6) & 7u) == 4u);
  d.mag = TexFilter::Nearest;
  CHECK(build_sampler_state(GenIndex::G4x, d, ArrayView<uint32_t>(s)) == MemStatus::Ok && ((s[1] >> 6) & 7u) == 2u);
  CHECK((s[3] & 0x7E000u) == ((1u << 13) | (1u << 15) | (1u << 17)));   // only the min rounding enables
  // Cube maps: seamless cube modes, or clamp.
  d = SamplerDesc{};
  d.target = SurfaceType::Cube;
  CHECK(build_sampler_state(GenIndex::Ironlake, d, ArrayView<uint32_t>(s)) == MemStatus::Ok && (s[1] & 0x1FFu) == 0xDBu);
  d.seamless_cube = false;
  CHECK(build_sampler_state(GenIndex::Ironlake, d, ArrayView<uint32_t>(s)) == MemStatus::Ok && (s[1] & 0x1FFu) == 0x92u);
  // 1D textures: T wraps whatever the API says.
  d = SamplerDesc{};
  d.target = SurfaceType::Type1D;
  d.wrap_t = TexWrap::ClampToEdge;
  d.wrap_s = TexWrap::MirroredRepeat;
  CHECK(build_sampler_state(GenIndex::Gen4, d, ArrayView<uint32_t>(s)) == MemStatus::Ok && ((s[1] >> 3) & 7u) == 0 && ((s[1] >> 6) & 7u) == 1);
  // No mip filter and a minimum LOD above 0: LOD 0 and the mag filter for minification.
  d = SamplerDesc{};
  d.min_lod = 2;
  d.min = TexFilter::Linear;
  d.mag = TexFilter::Nearest;
  CHECK(build_sampler_state(GenIndex::Gen4, d, ArrayView<uint32_t>(s)) == MemStatus::Ok && ((s[0] >> 14) & 7u) == 0 && (s[1] >> 22) == 0);
  d.mip = MipFilter::Linear;   // with mipmapping the minimum LOD stays (u4.6, clamped to 13)
  d.min_lod = 20;
  CHECK(build_sampler_state(GenIndex::Gen4, d, ArrayView<uint32_t>(s)) == MemStatus::Ok && (s[1] >> 22) == 832u && ((s[0] >> 20) & 3u) == 3u);
  // LOD bias: s4.6 clamped to -16..15.
  d = SamplerDesc{};
  d.lod_bias = -20;
  CHECK(build_sampler_state(GenIndex::Gen4, d, ArrayView<uint32_t>(s)) == MemStatus::Ok && ((s[0] >> 3) & 0x7FFu) == 0x400u);
  d.lod_bias = 1.5f;
  CHECK(build_sampler_state(GenIndex::Gen4, d, ArrayView<uint32_t>(s)) == MemStatus::Ok && ((s[0] >> 3) & 0x7FFu) == 96u);
  d.lod_bias = 40;
  CHECK(build_sampler_state(GenIndex::Gen4, d, ArrayView<uint32_t>(s)) == MemStatus::Ok && ((s[0] >> 3) & 0x7FFu) == 960u);
  // Shadow comparison in the sampler's inverted sense; anisotropy; border colour pointer.
  d = SamplerDesc{};
  d.shadow = true;
  d.shadow_function = enums::CompareFunction3d::kLess;
  d.min = d.mag = TexFilter::Anisotropic;
  d.max_anisotropy = 16;
  d.border_color = 0x9000;
  CHECK(build_sampler_state(GenIndex::G4x, d, ArrayView<uint32_t>(s)) == MemStatus::Ok);
  CHECK((s[0] & 7u) == enums::CompareFunction3d::kLequal && ((s[3] >> 19) & 7u) == 7u && s[2] == 0x9000u);
  CHECK(((s[0] >> 14) & 7u) == 2u && ((s[0] >> 17) & 7u) == 2u);
  d.border_color = 0x9010;
  CHECK(build_sampler_state(GenIndex::G4x, d, ArrayView<uint32_t>(s)) == MemStatus::BadArgument);
  d.border_color = 0;
  d.shadow_function = 8;
  CHECK(build_sampler_state(GenIndex::G4x, d, ArrayView<uint32_t>(s)) == MemStatus::BadArgument);
  uint32_t three[3] = {};
  CHECK(build_sampler_state(GenIndex::G4x, SamplerDesc{}, ArrayView<uint32_t>(three)) == MemStatus::BadArgument);
  namespace cf = enums::CompareFunction3d;
  CHECK(prefilter_operation(cf::kNever) == cf::kAlways && prefilter_operation(cf::kAlways) == cf::kNever);
  CHECK(prefilter_operation(cf::kLequal) == cf::kLess && prefilter_operation(cf::kGreater) == cf::kGequal);
  CHECK(prefilter_operation(cf::kGequal) == cf::kGreater && prefilter_operation(cf::kEqual) == cf::kNotequal);
  CHECK(prefilter_operation(cf::kNotequal) == cf::kEqual);
  CHECK(anisotropy_code(1) == 0 && anisotropy_code(2) == 0 && anisotropy_code(4) == 1 && anisotropy_code(6.5f) == 2 && anisotropy_code(64) == 7);
}

void test_border_color() {
  uint32_t b[kBorderColorDwords];
  CHECK(build_border_color(GenIndex::G4x, 1.0f, 0.5f, 0.0f, -1.0f, BorderKind::Rgba, ArrayView<uint32_t>(b)) == MemStatus::Ok);
  CHECK(b[0] == 0x3F800000u && b[1] == 0x3F000000u && b[2] == 0 && b[3] == 0xBF800000u && b[4] == 0 && b[11] == 0);
  CHECK(build_border_color(GenIndex::Gen4, 0.2f, 0.4f, 0.6f, 0.8f, BorderKind::AlphaOnly, ArrayView<uint32_t>(b)) == MemStatus::Ok);
  CHECK(b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == float_bits(0.8f));
  CHECK(build_border_color(GenIndex::Gen4, 0.2f, 0.4f, 0.6f, 0.8f, BorderKind::LuminanceAlpha, ArrayView<uint32_t>(b)) == MemStatus::Ok);
  CHECK(b[0] == float_bits(0.2f) && b[1] == float_bits(0.2f) && b[2] == float_bits(0.2f));
  CHECK(build_border_color(GenIndex::Ironlake, 1.0f, 0.5f, 0.0f, -1.0f, BorderKind::Rgba, ArrayView<uint32_t>(b)) == MemStatus::Ok);
  CHECK(b[0] == 0x80FFu);
  CHECK(b[1] == 0x3F800000u && b[2] == 0x3F000000u && b[3] == 0 && b[4] == 0xBF800000u);
  CHECK(b[5] == 0x38003C00u && b[6] == 0xBC000000u);
  CHECK(b[7] == 0x8000FFFFu && b[8] == 0);
  CHECK(b[9] == 0x40007FFFu && b[10] == 0x80010000u);
  CHECK(b[11] == 0x8000407Fu);
  uint32_t short_b[4];
  CHECK(build_border_color(GenIndex::Ironlake, 0, 0, 0, 0, BorderKind::Rgba, ArrayView<uint32_t>(short_b)) == MemStatus::BadArgument);
}

void test_depth_buffer() {
  std::vector<uint32_t> space(64, 0xDEADBEEF);
  IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), space.size()));
  DepthBufferDesc d;
  d.pitch = 3200;
  d.address = 0x400000;
  d.width = 800;
  d.height = 600;
  CHECK(emit_depth_buffer(GenIndex::G4x, d, w) == MemStatus::Ok && w.count() == 6);
  CHECK(space[0] == 0x79050004u && space[1] == 0x2C080C7Fu && space[2] == 0x400000u && space[3] == 0x12B8C7C0u && space[4] == 0 &&
        space[5] == 0);
  CHECK(emit_depth_buffer(GenIndex::Gen4, d, w) == MemStatus::Ok && w.count() == 11 && space[6] == 0x79050003u);
  DepthBufferDesc none;
  none.present = false;
  CHECK(emit_depth_buffer(GenIndex::Ironlake, none, w) == MemStatus::Ok && w.count() == 17);
  CHECK(space[11] == 0x79050004u && space[12] == 0xE0040000u && space[13] == 0 && space[16] == 0);
  // A layered 2D array, level 1.
  DepthBufferDesc layered = d;
  layered.depth = 4;
  layered.first_layer = 1;
  layered.layer_count = 3;
  layered.level = 1;
  layered.format = DepthFormat::D16Unorm;
  CHECK(emit_depth_buffer(GenIndex::Ironlake, layered, w) == MemStatus::Ok);
  CHECK(((space[18] >> 18) & 7u) == 5u && ((space[20] >> 2) & 15u) == 1u && space[21] == ((2u << 1) | (1u << 10) | (3u << 21)));
  // Quirks 46 and 47 (section 16) do not arise: HiZ (dword 1 bit 22) and separate stencil (bit 21) stay off on Ironlake.
  CHECK((space[18] & ((1u << 22) | (1u << 21))) == 0 && (space[12] & ((1u << 22) | (1u << 21))) == 0);
  CHECK(depth_has_stencil(DepthFormat::D24UnormS8Uint) && !depth_has_stencil(DepthFormat::D16Unorm));
  const uint64_t before = w.count();
  DepthBufferDesc x = d;
  x.tiling = Tiling::X;
  CHECK(emit_depth_buffer(GenIndex::G4x, x, w) == MemStatus::BadArgument);
  x = d;
  x.pitch = 3000;
  CHECK(emit_depth_buffer(GenIndex::G4x, x, w) == MemStatus::BadArgument);
  x = d;
  x.format = static_cast<DepthFormat>(4);
  CHECK(emit_depth_buffer(GenIndex::G4x, x, w) == MemStatus::BadArgument);
  x = d;
  x.address = 0x400800;
  CHECK(emit_depth_buffer(GenIndex::G4x, x, w) == MemStatus::BadArgument);
  x = d;
  x.layer_count = 2;
  CHECK(emit_depth_buffer(GenIndex::G4x, x, w) == MemStatus::BadArgument);
  x = d;
  x.type = SurfaceType::Buffer;
  CHECK(emit_depth_buffer(GenIndex::G4x, x, w) == MemStatus::BadArgument);
  CHECK(w.count() == before);
}

// Section 16 quirk 34 (11.12): 32-bit float and depth formats are sampled with nearest filtering before Ironlake; integer formats never
// filter; formats that filter are left alone; formats the sampler cannot read are refused.
void test_sampler_format_fit() {
  for (uint16_t format : {format::kR32g32b32a32Float, format::kR24UnormX8Typeless, format::kR32FloatX8x24Typeless}) {
    for (GenIndex gen : {GenIndex::Gen4, GenIndex::G4x}) {
      SamplerDesc d;
      d.min = TexFilter::Anisotropic;
      d.mag = TexFilter::Linear;
      d.mip = MipFilter::Linear;
      bool down = false;
      CHECK(fit_sampler_to_format(gen, format, &d, &down) == MemStatus::Ok && down);
      CHECK(d.min == TexFilter::Nearest && d.mag == TexFilter::Nearest && d.mip == MipFilter::Nearest);
      // Already nearest (mip nearest or none): nothing to change.
      SamplerDesc n;
      n.min = n.mag = TexFilter::Nearest;
      n.mip = MipFilter::Nearest;
      CHECK(fit_sampler_to_format(gen, format, &n, &down) == MemStatus::Ok && !down && n.mip == MipFilter::Nearest);
    }
    SamplerDesc d;
    bool down = true;
    CHECK(fit_sampler_to_format(GenIndex::Ironlake, format, &d, &down) == MemStatus::Ok && !down && d.min == TexFilter::Linear);
  }
  // Integer: never filtered, on Ironlake too.
  SamplerDesc i;
  bool down = false;
  CHECK(fit_sampler_to_format(GenIndex::Ironlake, format::kR32Sint, &i, &down) == MemStatus::Ok && down && i.min == TexFilter::Nearest);
  // A filterable format keeps its filters.
  SamplerDesc u;
  u.mip = MipFilter::Linear;
  CHECK(fit_sampler_to_format(GenIndex::Gen4, format::kR8g8b8a8Unorm, &u, &down) == MemStatus::Ok && !down);
  CHECK(u.min == TexFilter::Linear && u.mip == MipFilter::Linear);
  // Not sampleable, and not a format at all.
  CHECK(fit_sampler_to_format(GenIndex::Ironlake, 0x003, &u, &down) == MemStatus::Unsupported);   // R32G32B32A32_UNORM
  CHECK(fit_sampler_to_format(GenIndex::Ironlake, 0x1FF, &u, &down) == MemStatus::Unsupported);
  CHECK(fit_sampler_to_format(GenIndex::Gen4, format::kR32g32b32a32Float, &u, nullptr) == MemStatus::Ok);
}

}  // namespace

int main() {
  test_surface_state();
  test_null_and_buffer();
  test_image_view();
  test_binding_tables();
  test_samplers();
  test_border_color();
  test_depth_buffer();
  test_sampler_format_fit();
  if (g_failed != 0) {
    printf("IntelGen4SurfaceStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4SurfaceStateTest: all passed\n");
  return 0;
}
