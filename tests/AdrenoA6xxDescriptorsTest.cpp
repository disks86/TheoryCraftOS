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

// Adreno A6xx descriptors (AdrenoA6xxDescriptors; docs/Hardware/Qualcomm/AdrenoA6xx.md 11.11 and the field tables of
// AdrenoA6xx.CpAndDescriptors.md). Every expected dword below was assembled by hand from the field positions of the document: textures of
// tiled, linear-fallback, UBWC (layers), cube, 3D (MIN_LAYERSZ) and mutable surfaces, planar YUV, texel buffers with misaligned and
// non-power-of-two elements and both range emulations, samplers with negative LOD bias, and UBOs; then every refusal, with the output left
// as it was.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxUbwc.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const tables::DeviceProperties& props(uint16_t revn) { return *user_device(revn, 0)->properties; }

SurfaceLayout lay(uint16_t revn, ApiFormat format, uint32_t w, uint32_t h, uint32_t levels, bool tiled, bool ubwc = false, uint32_t layers = 1,
                  uint32_t depth = 1) {
  LayoutRequest r;
  r.format = format;
  r.width = w;
  r.height = h;
  r.levels = levels;
  r.tiled = tiled;
  r.ubwc = ubwc;
  r.layers = layers;
  r.depth = depth;
  r.is_3d = depth > 1;
  SurfaceLayout l;
  if (layout_surface(layout_device(props(revn), kUbwc40), r, &l) != LayoutError::None) printf("  layout refused\n");
  return l;
}

struct Out {
  uint32_t dw[16];
  Out() { for (uint32_t& d : dw) d = 0xdeadbeef; }
  ArrayView<uint32_t> view(uint32_t n = 16) { return ArrayView<uint32_t>(dw, n); }
  bool untouched() const {
    for (const uint32_t d : dw) if (d != 0xdeadbeef) return false;
    return true;
  }
  bool zero_from(uint32_t first, uint32_t n = 16) const {
    for (uint32_t i = first; i < n; ++i) if (dw[i] != 0) return false;
    return true;
  }
};

constexpr uint32_t kSwizIdentity = (1u << 7) | (2u << 10) | (3u << 13);

void test_tiled_texture() {
  const tables::DeviceProperties& a630 = props(630);
  const SurfaceLayout l = lay(630, ApiFormat::R8G8B8A8_UNORM, 256, 256, 9, true);
  TextureView v;
  v.layout = &l;
  v.iova = 0x100000000ull;
  v.level_count = 9;
  Out o;
  CHECK(texture_descriptor(a630, v, o.view()) == DescriptorError::None);
  // TILE_MODE 3, swizzle XYZW, MIPLVLS 8, FMT 0x30, SWAP WZYX (tiled).
  CHECK(o.dw[0] == (3u | kSwizIdentity | (8u << 16) | (0x30u << 22)));
  CHECK(o.dw[1] == (256u | (256u << 15)));
  CHECK(o.dw[2] == (2u | (1024u << 7) | (1u << 29)));   // PITCHALIGN 2, PITCH 1024, TYPE 2D
  CHECK(o.dw[3] == 89);                                 // 364544 >> 12
  CHECK(o.dw[4] == 0 && o.dw[5] == (1u | (1u << 17)) && o.zero_from(6));
  // The 8-wide linear-fallback level 5 as the base: linear tile mode, its pitch and offset (356352).
  v.base_level = 5;
  v.level_count = 4;
  v.min_lod_clamp = 0x600;   // 6.0, stored relative to level 5: 1.0
  Out b;
  CHECK(texture_descriptor(a630, v, b.view()) == DescriptorError::None);
  CHECK(b.dw[0] == (kSwizIdentity | (3u << 16) | (0x30u << 22)));
  CHECK(b.dw[1] == (8u | (8u << 15)) && b.dw[2] == (2u | (256u << 7) | (1u << 29)) && b.dw[4] == 0x57000 && b.dw[6] == 0x100);
  v.min_lod_clamp = 0x100;   // below the base level: 0
  CHECK(texture_descriptor(a630, v, b.view()) == DescriptorError::None && b.dw[6] == 0);
  // A view format of the same size (R32_UINT on RGBA8) and an sRGB view.
  v.base_level = 0;
  v.level_count = 1;
  v.format = ApiFormat::R32_UINT;
  CHECK(texture_descriptor(a630, v, b.view()) == DescriptorError::None && ((b.dw[0] >> 22) & 0xff) == 0x4b);
  v.format = ApiFormat::R8G8B8A8_SRGB;
  CHECK(texture_descriptor(a630, v, b.view()) == DescriptorError::None && (b.dw[0] & (1u << 2)) && ((b.dw[0] >> 22) & 0xff) == 0x30);
  // Swizzle and MSAA sample count.
  v.format = ApiFormat::R8G8B8A8_UNORM;
  v.swizzle[0] = kSwizZ, v.swizzle[1] = kSwizY, v.swizzle[2] = kSwizX, v.swizzle[3] = kSwizOne;
  CHECK(texture_descriptor(a630, v, b.view()) == DescriptorError::None && ((b.dw[0] >> 4) & 0xfff) == (2u | (1u << 3) | (0u << 6) | (5u << 9)));
  LayoutRequest r;
  r.format = ApiFormat::R8G8B8A8_UNORM;
  r.width = r.height = 64;
  r.samples = 4;
  r.tiled = true;
  SurfaceLayout ms;
  CHECK(layout_surface(layout_device(a630, kUbwc30), r, &ms) == LayoutError::None);
  TextureView mv;
  mv.layout = &ms;
  CHECK(texture_descriptor(a630, mv, b.view()) == DescriptorError::None && ((b.dw[0] >> 20) & 3) == 2);
}

void test_swap_and_mutable() {
  const tables::DeviceProperties& a630 = props(630);
  const SurfaceLayout linear = lay(630, ApiFormat::B8G8R8A8_UNORM, 64, 64, 1, false);
  const SurfaceLayout tiled = lay(630, ApiFormat::B8G8R8A8_UNORM, 64, 64, 1, true);
  TextureView v;
  v.format = ApiFormat::B8G8R8A8_UNORM;
  Out o;
  v.layout = &linear;
  CHECK(texture_descriptor(a630, v, o.view()) == DescriptorError::None && (o.dw[0] >> 30) == 1 && !(o.dw[1] >> 31));
  v.layout = &tiled;
  CHECK(texture_descriptor(a630, v, o.view()) == DescriptorError::None && (o.dw[0] >> 30) == 0 && !(o.dw[1] >> 31));
  v.mutable_format = true;
  CHECK(texture_descriptor(a630, v, o.view()) == DescriptorError::None && (o.dw[0] >> 30) == 1 && (o.dw[1] >> 31) == 1);
  v.layout = &linear;   // MUTABLEEN only on TILE6_3 levels
  CHECK(texture_descriptor(a630, v, o.view()) == DescriptorError::None && !(o.dw[1] >> 31));
}

void test_ubwc_texture() {
  const tables::DeviceProperties& a650 = props(650);
  // 64 x 64, 2 levels: metadata 8192 (4096 per level) before the pixels; FLAG_BUFFER pitch 64 bytes, 4 x 16 compression blocks.
  const SurfaceLayout l = lay(650, ApiFormat::R8G8B8A8_UNORM, 64, 64, 2, true, true);
  TextureView v;
  v.layout = &l;
  v.iova = 0x200000000ull;
  v.level_count = 2;
  Out o;
  CHECK(texture_descriptor(a650, v, o.view()) == DescriptorError::None);
  CHECK(o.dw[0] == (3u | kSwizIdentity | (1u << 16) | (0x30u << 22)) && o.dw[1] == (64u | (64u << 15)));
  CHECK(o.dw[2] == (2u | (256u << 7) | (1u << 29)));
  CHECK(o.dw[3] == (6u | (1u << 27) | (1u << 28)));           // ARRAY_PITCH 24576 >> 12, TILE_ALL, FLAG
  CHECK(o.dw[4] == 0x2000 && o.dw[5] == (2u | (1u << 17)));   // pixels at 8192
  CHECK(o.dw[7] == 0 && o.dw[8] == 2);                        // metadata at the start
  CHECK(o.dw[9] == 128);                                      // 8192 >> 6
  CHECK(o.dw[10] == (1u | (2u << 8) | (4u << 12)));           // 64 >> 6; ceil(log2(4)) = 2; ceil(log2(16)) = 4
  CHECK(o.zero_from(11));
  // Level 1 as the base: its metadata at 4096, its pixels at 8192 + 16384.
  v.base_level = 1;
  v.level_count = 1;
  CHECK(texture_descriptor(a650, v, o.view()) == DescriptorError::None && o.dw[7] == 0x1000 && o.dw[4] == 0x6000);
  CHECK(o.dw[10] == (1u | (1u << 8) | (3u << 12)));           // 32 x 32: 2 x 8 blocks
  // Layers: 2 layers of one level: metadata 4096 per layer, pixels 16384 per layer after 8192 of metadata.
  const SurfaceLayout two = lay(650, ApiFormat::R8G8B8A8_UNORM, 64, 64, 1, true, true, 2);
  TextureView t;
  t.layout = &two;
  t.iova = 0x200000000ull;
  t.base_layer = 1;
  CHECK(texture_descriptor(a650, t, o.view()) == DescriptorError::None && o.dw[4] == 24576 && o.dw[7] == 4096 && o.dw[9] == 64);
  CHECK((o.dw[5] >> 17) == 1);
  // GEN4 fallback level of a UBWC image: no FLAG, no metadata.
  const tables::DeviceProperties& a660 = props(660);
  const SurfaceLayout g4 = lay(660, ApiFormat::R8G8B8A8_UNORM, 64, 64, 4, true, true);
  TextureView f;
  f.layout = &g4;
  f.base_level = 3;
  CHECK(texture_descriptor(a660, f, o.view()) == DescriptorError::None && !(o.dw[3] & (1u << 28)) && !(o.dw[3] & (1u << 27)));
  CHECK(o.dw[7] == 0 && o.dw[9] == 0 && o.dw[10] == 0 && (o.dw[0] & 3) == 0);
}

void test_cube_and_3d() {
  const tables::DeviceProperties& a630 = props(630);
  const SurfaceLayout cube = lay(630, ApiFormat::R8G8B8A8_UNORM, 64, 64, 1, true, false, 12);
  TextureView v;
  v.layout = &cube;
  v.type = TextureType::Cube;
  v.layer_count = 12;
  Out o;
  CHECK(texture_descriptor(a630, v, o.view()) == DescriptorError::None && (o.dw[5] >> 17) == 2 && (o.dw[2] >> 29) == 2);
  v.layer_count = 5;
  CHECK(texture_descriptor(a630, v, o.view()) == DescriptorError::BadView);
  v.type = TextureType::Tex2D;
  v.layer_count = 5;
  CHECK(texture_descriptor(a630, v, o.view()) == DescriptorError::None && (o.dw[5] >> 17) == 5);
  v.type = TextureType::Tex3D;   // a 2D surface
  CHECK(texture_descriptor(a630, v, o.view()) == DescriptorError::BadView);
  // 3D 64 x 64 x 8, 7 levels: ARRAY_PITCH 16384 >> 12, MIN_LAYERSZ 8192 >> 12 = 2, DEPTH 8, TYPE 3D.
  const SurfaceLayout vol = lay(630, ApiFormat::R8G8B8A8_UNORM, 64, 64, 7, true, false, 1, 8);
  TextureView t;
  t.layout = &vol;
  t.type = TextureType::Tex3D;
  t.level_count = 7;
  CHECK(texture_descriptor(a630, t, o.view()) == DescriptorError::None);
  CHECK(o.dw[3] == (4u | (2u << 23)) && (o.dw[5] >> 17) == 8 && (o.dw[2] >> 29) == 3);
  t.base_level = 1;
  t.level_count = 1;
  CHECK(texture_descriptor(a630, t, o.view()) == DescriptorError::None && o.dw[3] == (2u | (2u << 23)) && (o.dw[5] >> 17) == 4);
  // 4096 x 16 x 16: level 1's aligned height does not fit the quartered size, so the size stops at 16 rows x 8192 = 128 KiB, beyond the 4-bit
  // MIN_LAYERSZ: a view of several levels is refused, a one-level view is written with the field masked.
  const SurfaceLayout wide = lay(630, ApiFormat::R8G8B8A8_UNORM, 4096, 16, 2, true, false, 1, 16);
  CHECK(wide.min_layer_size == 131072);
  TextureView w;
  w.layout = &wide;
  w.type = TextureType::Tex3D;
  w.level_count = 2;
  CHECK(texture_descriptor(a630, w, o.view()) == DescriptorError::TooLarge);
  w.level_count = 1;
  CHECK(texture_descriptor(a630, w, o.view()) == DescriptorError::None && ((o.dw[3] >> 23) & 0xf) == 0);
}

void test_texture_refusals() {
  const tables::DeviceProperties& a630 = props(630);
  const SurfaceLayout l = lay(630, ApiFormat::R8G8B8A8_UNORM, 64, 64, 2, true);
  TextureView v;
  v.layout = &l;
  Out o;
  CHECK(texture_descriptor(a630, v, o.view(15)) == DescriptorError::ShortBuffer && o.untouched());
  TextureView bad = v;
  bad.layout = nullptr;
  CHECK(texture_descriptor(a630, bad, o.view()) == DescriptorError::BadView);
  bad = v;
  bad.base_level = 2;
  CHECK(texture_descriptor(a630, bad, o.view()) == DescriptorError::BadView);
  bad = v;
  bad.level_count = 3;
  CHECK(texture_descriptor(a630, bad, o.view()) == DescriptorError::BadView);
  bad = v;
  bad.level_count = 0;
  CHECK(texture_descriptor(a630, bad, o.view()) == DescriptorError::BadView);
  bad = v;
  bad.layer_count = 2;
  CHECK(texture_descriptor(a630, bad, o.view()) == DescriptorError::BadView);
  bad = v;
  bad.format = ApiFormat::R16_UNORM;   // another block size
  CHECK(texture_descriptor(a630, bad, o.view()) == DescriptorError::BadView);
  bad = v;
  bad.swizzle[2] = 6;
  CHECK(texture_descriptor(a630, bad, o.view()) == DescriptorError::BadView);
  bad = v;
  bad.type = TextureType::Buffer;
  CHECK(texture_descriptor(a630, bad, o.view()) == DescriptorError::BadView);
  bad = v;
  bad.iova = 0x20;
  CHECK(texture_descriptor(a630, bad, o.view()) == DescriptorError::Misaligned);
  bad.iova = uint64_t{1} << 49;
  CHECK(texture_descriptor(a630, bad, o.view()) == DescriptorError::Misaligned);
  CHECK(o.untouched());
  // BPTC on A702.
  const SurfaceLayout bc = lay(702, ApiFormat::BPTC_RGBA_UNORM, 64, 64, 1, true);
  TextureView b;
  b.layout = &bc;
  b.format = ApiFormat::BPTC_RGBA_UNORM;
  CHECK(texture_descriptor(props(702), b, o.view()) == DescriptorError::Unsupported && o.untouched());
  CHECK(texture_descriptor(a630, b, o.view()) == DescriptorError::None && ((o.dw[0] >> 22) & 0xff) == 0xc0);
}

void test_planar() {
  const tables::DeviceProperties& a630 = props(630);
  LayoutRequest r;
  r.format = ApiFormat::NV12;
  r.width = 64;
  r.height = 32;
  PlanarLayout p;
  CHECK(layout_planar(layout_device(a630, kUbwc30), r, &p) == LayoutError::None);
  CHECK(p.plane[0].pitch0 == 64 && p.plane[1].pitch0 == 128 && p.plane_offset[1] == 4096);
  PlanarTextureView v;
  v.layout = &p;
  v.iova = 0x300000000ull;
  v.chroma_midpoint_x = true;
  Out o;
  CHECK(planar_texture_descriptor(a630, v, o.view()) == DescriptorError::None);
  CHECK(o.dw[0] == (kSwizIdentity | (1u << 16) | (0x97u << 22)));
  CHECK(o.dw[1] == (64u | (32u << 15)) && o.dw[2] == ((64u << 7) | (1u << 29)) && o.dw[3] == 0);
  CHECK(o.dw[4] == 0 && o.dw[5] == (3u | (1u << 17)) && o.dw[6] == (128u << 8) && o.dw[7] == 0x1000 && o.dw[8] == 3);
  CHECK(o.dw[9] == 0 && o.dw[10] == 0 && o.zero_from(11));
  // Three planes: BASE_V.
  r.format = ApiFormat::G8_B8_R8_420_UNORM;
  PlanarLayout p3;
  CHECK(layout_planar(layout_device(a630, kUbwc30), r, &p3) == LayoutError::None);
  PlanarTextureView v3;
  v3.layout = &p3;
  v3.format = ApiFormat::G8_B8_R8_420_UNORM;
  v3.iova = 0x300000000ull;
  CHECK(planar_texture_descriptor(a630, v3, o.view()) == DescriptorError::None && ((o.dw[0] >> 22) & 0xff) == 0x90);
  CHECK(o.dw[9] == static_cast<uint32_t>(p3.plane_offset[2]) && o.dw[10] == 3 && o.dw[7] == static_cast<uint32_t>(p3.plane_offset[1]));
  // Refusals: several levels, a UBWC planar layout, a format of another plane count.
  Out n;
  PlanarTextureView bad = v;
  bad.level_count = 2;
  CHECK(planar_texture_descriptor(a630, bad, n.view()) == DescriptorError::BadView);
  bad = v;
  bad.format = ApiFormat::G8_B8_R8_420_UNORM;
  CHECK(planar_texture_descriptor(a630, bad, n.view()) == DescriptorError::BadView);
  r.format = ApiFormat::NV12;
  r.tiled = r.ubwc = true;
  PlanarLayout pu;
  CHECK(layout_planar(layout_device(props(660), kUbwc40), r, &pu) == LayoutError::None && pu.plane[0].ubwc);
  bad = v;
  bad.layout = &pu;
  CHECK(planar_texture_descriptor(props(660), bad, n.view()) == DescriptorError::Unsupported);
  bad = v;
  bad.iova = 0x10;
  CHECK(planar_texture_descriptor(a630, bad, n.view()) == DescriptorError::Misaligned && n.untouched());
}

void test_buffers() {
  const tables::DeviceProperties& a630 = props(630);
  BufferView b;
  b.format = ApiFormat::R32_UINT;
  b.iova = 0x10000010;
  b.size_bytes = 400;
  Out o;
  CHECK(buffer_descriptor(a630, b, o.view()) == DescriptorError::None);
  CHECK(o.dw[0] == (kSwizIdentity | (0x4bu << 22)) && o.dw[1] == 100 && o.dw[2] == ((4u << 16) | (4u << 29)));
  CHECK(o.dw[3] == 0 && o.dw[4] == 0x10000000 && o.dw[5] == 0 && o.zero_from(6));
  // 12-byte elements: 16 is not a multiple of 12, nor 80; 144 is: base 0x10000010 - 16 - 128, 12 texels.
  b.format = ApiFormat::R32G32B32_FLOAT;
  b.size_bytes = 1200;
  CHECK(buffer_descriptor(a630, b, o.view()) == DescriptorError::None && o.dw[4] == 0x0fffff80 && ((o.dw[2] >> 16) & 0x3f) == 12);
  CHECK(((o.dw[0] >> 22) & 0xff) == format_row(ApiFormat::R32G32B32_FLOAT).texture && o.dw[1] == 100);
  b.iova = 0x10;   // the base would go below 0
  CHECK(buffer_descriptor(a630, b, o.view()) == DescriptorError::Misaligned);
  // Element counts above 2^15 spread over WIDTH and HEIGHT; struct size.
  b.format = ApiFormat::R8_UINT;
  b.iova = 0x40000;
  b.size_bytes = 40000;
  b.struct_size_texels = 3;
  CHECK(buffer_descriptor(a630, b, o.view()) == DescriptorError::None && (o.dw[1] & 0x7fff) == (40000 & 0x7fff) && (o.dw[1] >> 15) == 1);
  CHECK(((o.dw[2] >> 4) & 0xfff) == 3 && o.dw[4] == 0x40000);
  b.size_bytes = (uint64_t{1} << 27) + 1;   // beyond max_texel_buffer_range_elements
  CHECK(buffer_descriptor(a630, b, o.view()) == DescriptorError::TooLarge);
  b.struct_size_texels = 0x1000;            // 12-bit field
  b.size_bytes = 16;
  CHECK(buffer_descriptor(a630, b, o.view()) == DescriptorError::TooLarge);
  // Size emulation: E = 0x123456 << 6.
  BufferView e;
  e.format = ApiFormat::R32_UINT;
  e.iova = 0x10000004;
  e.size_bytes = 0x123456;
  e.range = BufferRange::SizeEmulation;
  CHECK(buffer_descriptor(a630, e, o.view()) == DescriptorError::None);
  CHECK(o.dw[7] == ((0x123456u << 6) & 0x07ffffe0u) && o.dw[8] == 1 && o.dw[11] == 0x10000004 && o.dw[12] == 0 && o.dw[4] == 0x10000000);
  CHECK(((o.dw[2] >> 16) & 0x3f) == 1 && o.dw[1] == 0x123456 / 4);
  e.size_bytes = 0;   // an empty buffer still answers RESBASE: WIDTH 1
  CHECK(buffer_descriptor(a630, e, o.view()) == DescriptorError::None && o.dw[1] == 1 && o.dw[7] == 0 && o.dw[8] == 0);
  // Texel emulation: E = (100 | 4 << 30) << 6.
  BufferView t;
  t.format = ApiFormat::R32_UINT;
  t.iova = 0x10000010;
  t.size_bytes = 400;
  t.range = BufferRange::TexelEmulation;
  CHECK(buffer_descriptor(a630, t, o.view()) == DescriptorError::None && o.dw[7] == 0x1900 && o.dw[8] == 0x1000 && o.dw[11] == 0);
  // Refusals.
  Out n;
  BufferView bad = b;
  bad.format = ApiFormat::DXT1_RGB;
  CHECK(buffer_descriptor(a630, bad, n.view()) == DescriptorError::BadView);
  bad = b;
  bad.format = ApiFormat::R32_UNORM;   // vertex-only
  CHECK(buffer_descriptor(a630, bad, n.view()) == DescriptorError::Unsupported);
  bad = e;
  bad.iova = (uint64_t{1} << 49) - 4;
  bad.size_bytes = 16;
  CHECK(buffer_descriptor(a630, bad, n.view()) == DescriptorError::Misaligned);
  CHECK(buffer_descriptor(a630, e, n.view(12)) == DescriptorError::ShortBuffer && n.untouched());
}

void test_sampler() {
  Sampler s;
  s.mag_filter = kFilterLinear;
  s.min_filter = kFilterLinear;
  s.mip_linear_far = true;
  s.wrap_s = kWrapClampToEdge;
  s.wrap_t = kWrapMirrorRepeat;
  s.wrap_r = kWrapClampToBorder;
  s.max_anisotropy = 16;
  s.lod_bias = -384;          // -1.5
  s.compare_func = 3;
  s.unnormalized = true;
  s.max_lod = 0x400;
  s.min_lod = 0x80;
  s.reduction = 2;
  s.fast_border_enable = true;
  s.fast_border = 3;
  s.chroma_linear = true;
  s.border_color = 5;
  Out o;
  CHECK(sampler_descriptor(s, o.view(4)) == DescriptorError::None);
  CHECK(o.dw[0] == 0xf4011a2au);   // XY_MAG 1, XY_MIN 1, WRAP 1/2/3, ANISO 4, LOD_BIAS 0x1e80
  CHECK(o.dw[1] == 0x08040066u);   // COMPARE_FUNC 3, UNNORM_COORDS, MIPFILTER_LINEAR_FAR, MAX_LOD 0x400, MIN_LOD 0x80
  CHECK(o.dw[2] == 0x2beu && o.dw[3] == 0);
  CHECK(o.dw[4] == 0xdeadbeef);    // four dwords only
  Sampler d;
  CHECK(sampler_descriptor(d, o.view(4)) == DescriptorError::None && o.dw[0] == 0 && o.dw[1] == (0xfffu << 8) && o.dw[2] == 0);
  d.lod_bias = 4095;
  CHECK(sampler_descriptor(d, o.view(4)) == DescriptorError::None && (o.dw[0] >> 19) == 4095);
  Out n;
  Sampler bad = s;
  bad.max_anisotropy = 3;
  CHECK(sampler_descriptor(bad, n.view(4)) == DescriptorError::BadView);
  bad = s;
  bad.max_anisotropy = 32;
  CHECK(sampler_descriptor(bad, n.view(4)) == DescriptorError::BadView);
  bad = s;
  bad.mag_filter = 4;
  CHECK(sampler_descriptor(bad, n.view(4)) == DescriptorError::BadView);
  bad = s;
  bad.wrap_r = 5;
  CHECK(sampler_descriptor(bad, n.view(4)) == DescriptorError::BadView);
  bad = s;
  bad.lod_bias = 4096;
  CHECK(sampler_descriptor(bad, n.view(4)) == DescriptorError::TooLarge);
  bad = s;
  bad.lod_bias = -4097;
  CHECK(sampler_descriptor(bad, n.view(4)) == DescriptorError::TooLarge);
  bad = s;
  bad.max_lod = 0x1000;
  CHECK(sampler_descriptor(bad, n.view(4)) == DescriptorError::TooLarge);
  bad = s;
  bad.compare_func = 8;
  CHECK(sampler_descriptor(bad, n.view(4)) == DescriptorError::TooLarge);
  bad = s;
  bad.border_color = 1u << 25;
  CHECK(sampler_descriptor(bad, n.view(4)) == DescriptorError::TooLarge);
  CHECK(sampler_descriptor(s, n.view(3)) == DescriptorError::ShortBuffer && n.untouched());
}

void test_ubo() {
  Out o;
  CHECK(ubo_descriptor(0x123456780ull, 100, o.view(2)) == DescriptorError::None && o.dw[0] == 0x23456780 && o.dw[1] == (1u | (7u << 17)));
  CHECK(ubo_descriptor(0, 32767 * 16, o.view(2)) == DescriptorError::None && (o.dw[1] >> 17) == 32767);
  Out n;
  CHECK(ubo_descriptor(0, 32768 * 16, n.view(2)) == DescriptorError::TooLarge);
  CHECK(ubo_descriptor(uint64_t{1} << 49, 16, n.view(2)) == DescriptorError::Misaligned);
  CHECK(ubo_descriptor(0, 16, n.view(1)) == DescriptorError::ShortBuffer && n.untouched());
}

}  // namespace

int main() {
  test_tiled_texture();
  test_swap_and_mutable();
  test_ubwc_texture();
  test_cube_and_3d();
  test_texture_refusals();
  test_planar();
  test_buffers();
  test_sampler();
  test_ubo();
  if (g_failed) {
    printf("AdrenoA6xxDescriptorsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxDescriptorsTest: all passed\n");
  return 0;
}
