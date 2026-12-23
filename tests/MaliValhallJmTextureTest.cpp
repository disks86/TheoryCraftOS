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

// Textures and samplers (MaliValhallJm.md 11.11, 9.6): the Texture descriptor field by field against the Descriptors companion, the plane order
// (layer, then level) and each plane type (generic, ASTC 2D/3D, AFBC, chroma 2-plane) with the addresses the image layout gives, the clump
// formats, cubes, 3D and multisampled images, YUV views, buffer textures, the null descriptor, the sampler rules (mirrored compare, round to
// nearest even, anisotropy, saturated LODs), and every refusal leaving memory as it was.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmTexture.hpp"

using namespace hardware::mali_valhall_jm;
using formats::PixelFormat;
using state::StateError;
using state::TextureDimension;

namespace {

int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

uint64_t get(const uint8_t* record, const desc::DescriptorField& field) { return *pack::get_raw(ConstByteView(record, 32), field); }

const uint32_t kAllFeatures[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
const uint32_t kNoFeatures[4] = {0, 0, 0, 0};
constexpr uint64_t kBase = 0x10'0000'0000ull, kPlanes = 0x20'0000'1000ull;

struct Out {
  uint8_t texture[32];
  uint8_t planes[64 * 32];
  Out() { reset(); }
  void reset() {
    memset(texture, 0xEE, sizeof(texture));
    memset(planes, 0xEE, sizeof(planes));
  }
  bool untouched() const {
    for (uint8_t b : texture) if (b != 0xEE) return false;
    for (uint8_t b : planes) if (b != 0xEE) return false;
    return true;
  }
  const uint8_t* plane(uint32_t i) const { return planes + 32 * i; }
};

StateError write(Out& out, const state::TextureView& view, const uint32_t (&features)[4] = kAllFeatures, state::TextureResult* result = nullptr) {
  return state::write_texture(ByteView(out.texture, 32), ByteView(out.planes, sizeof(out.planes)), kPlanes, view, features, result);
}

layout::ImageLayout lay_out(const state::TextureView& view) {
  layout::ImageDesc image;
  image.format = view.format;
  image.modifier = view.modifier;
  image.width = view.width;
  image.height = view.height;
  image.depth = view.depth;
  image.layers = view.image_layers;
  image.levels = view.image_levels;
  image.samples = view.samples;
  image.afbc = view.afbc;
  layout::ImageLayout out;
  if (layout::compute(image, out) != layout::LayoutError::None) abort();
  return out;
}

void test_clump_formats() {
  CHECK(*state::clump_format(PixelFormat::kS8_UINT) == desc::ClumpFormat::kS8);
  CHECK(*state::clump_format(PixelFormat::kX24S8_UINT) == desc::ClumpFormat::kX24s8);
  CHECK(*state::clump_format(PixelFormat::kX32_S8X24_UINT) == desc::ClumpFormat::kX32s8x24);
  CHECK(*state::clump_format(PixelFormat::kL8A8_UNORM) == desc::ClumpFormat::kL8a8);
  CHECK(*state::clump_format(PixelFormat::kA8_UNORM) == desc::ClumpFormat::kA8);
  CHECK(*state::clump_format(PixelFormat::kETC1_RGB8) == desc::ClumpFormat::kEtc2Rgb8);
  CHECK(*state::clump_format(PixelFormat::kETC2_SRGB8A1) == desc::ClumpFormat::kEtc2Rgb8a1);
  CHECK(*state::clump_format(PixelFormat::kETC2_RG11_SNORM) == desc::ClumpFormat::kEtc2Rg11Snorm);
  CHECK(*state::clump_format(PixelFormat::kDXT1_SRGBA) == desc::ClumpFormat::kBc1Unorm);
  CHECK(*state::clump_format(PixelFormat::kDXT5_RGBA) == desc::ClumpFormat::kBc3Unorm);
  CHECK(*state::clump_format(PixelFormat::kRGTC2_SNORM) == desc::ClumpFormat::kBc5Snorm);
  CHECK(*state::clump_format(PixelFormat::kBPTC_RGB_FLOAT) == desc::ClumpFormat::kBc6hSf16);
  CHECK(*state::clump_format(PixelFormat::kBPTC_SRGBA) == desc::ClumpFormat::kBc7Unorm);
  // Raw by bytes per pixel.
  CHECK(*state::clump_format(PixelFormat::kR8_UNORM) == desc::ClumpFormat::kRaw8);
  CHECK(*state::clump_format(PixelFormat::kR16_UNORM) == desc::ClumpFormat::kRaw16);
  CHECK(*state::clump_format(PixelFormat::kR8G8B8_UNORM) == desc::ClumpFormat::kRaw24);
  CHECK(*state::clump_format(PixelFormat::kZ24_UNORM_S8_UINT) == desc::ClumpFormat::kRaw32);
  CHECK(*state::clump_format(PixelFormat::kR16G16B16_UNORM) == desc::ClumpFormat::kRaw48);
  CHECK(*state::clump_format(PixelFormat::kR32G32_FLOAT) == desc::ClumpFormat::kRaw64);
  CHECK(*state::clump_format(PixelFormat::kR32G32B32_FLOAT) == desc::ClumpFormat::kRaw96);
  CHECK(*state::clump_format(PixelFormat::kR32G32B32A32_UINT) == desc::ClumpFormat::kRaw128);
  // YUV subsamplings; ASTC and the AFBC-only packed formats have none.
  CHECK(*state::clump_format(PixelFormat::kR8_G8B8_420_UNORM) == desc::ClumpFormat::kY8Uv8420);
  CHECK(*state::clump_format(PixelFormat::kY8_U8_V8_422_UNORM) == desc::ClumpFormat::kY8Uv8422);
  CHECK(*state::clump_format(PixelFormat::kG8R8_B8R8_UNORM) == desc::ClumpFormat::kY8Uv8422);
  CHECK(*state::clump_format(PixelFormat::kX6G10_X6B10X6R10_420_UNORM) == desc::ClumpFormat::kYuv42010x6);
  CHECK(*state::clump_format(PixelFormat::kR10_G10B10_422_UNORM) == desc::ClumpFormat::kY10Uv10422);
  CHECK(!state::clump_format(PixelFormat::kASTC_4x4) && !state::clump_format(PixelFormat::kR8G8B8_420_UNORM_PACKED));
  CHECK(state::yuv_plane_count(PixelFormat::kR8G8_R8B8_UNORM) == 1 && state::yuv_plane_count(PixelFormat::kR8_B8G8_420_UNORM) == 2);
  CHECK(state::yuv_plane_count(PixelFormat::kG8_B8_R8_420_UNORM) == 3 && state::yuv_plane_count(PixelFormat::kR8G8B8A8_UNORM) == 0);
  // Swizzles: R in bits 2:0 ... A in 11:9.
  const uint8_t identity[4] = {0, 1, 2, 3}, bgr1[4] = {2, 1, 0, 5}, bad[4] = {0, 1, 2, 6};
  CHECK(*state::component_swizzle(identity) == 0x688);
  CHECK(*state::component_swizzle(bgr1) == (2u | (1u << 3) | (0u << 6) | (5u << 9)));
  CHECK(!state::component_swizzle(bad));
}

void test_linear_mipmapped_array() {
  // RGBA8 40x24, 3 levels, 3 layers, linear; the view takes levels 1..2 of layers 1..2.
  state::TextureView view;
  view.format = PixelFormat::kR8G8B8A8_UNORM;
  view.width = 40;
  view.height = 24;
  view.image_levels = 3;
  view.image_layers = 3;
  view.first_level = 1;
  view.level_count = 2;
  view.first_layer = 1;
  view.layer_count = 2;
  view.base = kBase;
  view.min_lod = 384;   // 1.5: 0.5 after the first level
  Out out;
  state::TextureResult result;
  CHECK(write(out, view, kAllFeatures, &result) == StateError::None);
  CHECK(result.planes == 4 && result.plane_bytes == 128 && *state::texture_plane_bytes(view) == 128);
  const uint8_t* t = out.texture;
  CHECK(get(t, desc::Texture::kType) == desc::DescriptorType::kTexture && get(t, desc::Texture::kDimension) == desc::TextureDimension::kN2d);
  CHECK(get(t, desc::Texture::kFormat) == *formats::pixel_format_word(view.format));
  CHECK(get(t, desc::Texture::kWidth) == 19 && get(t, desc::Texture::kHeight) == 11);   // level 1: 20 x 12, stored minus one
  CHECK(get(t, desc::Texture::kSwizzle) == 0x688 && get(t, desc::Texture::kTexelInterleave) == 0);
  CHECK(get(t, desc::Texture::kLevels) == 1 && get(t, desc::Texture::kMinimumLevel) == 0);
  CHECK(get(t, desc::Texture::kMinimumLod) == 128 && get(t, desc::Texture::kMaximumLod) == 256);
  CHECK(get(t, desc::Texture::kSampleCount) == 0 && get(t, desc::Texture::kSurfaces) == kPlanes);
  CHECK(get(t, desc::Texture::kArraySize) == 1 && get(t, desc::Texture::kDepth) == 0);
  // Planes: layer 1 level 1, layer 1 level 2, layer 2 level 1, layer 2 level 2.
  const layout::ImageLayout image = lay_out(view);
  CHECK(image.levels[0].row_stride == 192);   // 160 bytes aligned to 64
  const uint32_t layers[4] = {1, 1, 2, 2}, levels[4] = {1, 2, 1, 2};
  for (uint32_t i = 0; i < 4; ++i) {
    const uint8_t* p = out.plane(i);
    const layout::LevelLayout& lv = image.levels[levels[i]];
    CHECK(get(p, desc::GenericPlane::kType) == desc::DescriptorType::kPlane && get(p, desc::GenericPlane::kPlaneType) == desc::PlaneType::kGeneric);
    CHECK(get(p, desc::GenericPlane::kClumpOrdering) == desc::ClumpOrdering::kLinear);
    CHECK(get(p, desc::GenericPlane::kClumpFormat) == desc::ClumpFormat::kRaw32);
    CHECK(get(p, desc::GenericPlane::kPointer) == kBase + layers[i] * image.array_stride + lv.offset);
    CHECK(get(p, desc::GenericPlane::kSize) == lv.size && get(p, desc::GenericPlane::kRowStride) == lv.row_stride);
    CHECK(get(p, desc::GenericPlane::kSliceStride) == 0);   // single-sampled 2D
  }
  CHECK(out.planes[4 * 32] == 0xEE);   // nothing after the planes
  // A minimum LOD below the first level clamps to 0.
  view.min_lod = 100;
  CHECK(write(out, view) == StateError::None && get(out.texture, desc::Texture::kMinimumLod) == 0);
}

void test_tiled_compressed_and_astc() {
  state::TextureView view;
  view.format = PixelFormat::kDXT1_RGBA;
  view.modifier = layout::Modifier::UInterleaved;
  view.width = 64;
  view.height = 64;
  view.base = kBase;
  Out out;
  CHECK(write(out, view) == StateError::None);
  CHECK(get(out.texture, desc::Texture::kTexelInterleave) == 1);
  CHECK(get(out.plane(0), desc::GenericPlane::kClumpOrdering) == desc::ClumpOrdering::kTiledUInterleaved);
  CHECK(get(out.plane(0), desc::GenericPlane::kClumpFormat) == desc::ClumpFormat::kBc1Unorm);
  // Without its TEXTURE_FEATURES bit (BC1 is bit 7) the format is refused.
  out.reset();
  CHECK(write(out, view, kNoFeatures) == StateError::BadArguments && out.untouched());
  uint32_t bc_only[4] = {1u << 7, 0, 0, 0};
  CHECK(write(out, view, bc_only) == StateError::None);
  // Compressed and linear: still interleaved texels.
  view.modifier = layout::Modifier::Linear;
  CHECK(write(out, view) == StateError::None && get(out.texture, desc::Texture::kTexelInterleave) == 1);
  // ASTC 2D 8x5 LDR: wide decode; sRGB narrow; the FLOAT (HDR) family decodes HDR.
  view.format = PixelFormat::kASTC_8x5;
  CHECK(write(out, view) == StateError::None);
  const uint8_t* p = out.plane(0);
  CHECK(get(p, desc::Astc2dPlane::kPlaneType) == desc::PlaneType::kAstc2d && get(p, desc::Astc2dPlane::kBlockWidth) == 4);
  CHECK(get(p, desc::Astc2dPlane::kBlockHeight) == 1 && get(p, desc::Astc2dPlane::kDecodeWide) == 1 && get(p, desc::Astc2dPlane::kDecodeHdr) == 0);
  CHECK(get(p, desc::Astc2dPlane::kClumpOrdering) == desc::ClumpOrdering::kLinear && get(p, desc::Astc2dPlane::kPointer) == kBase);
  view.format = PixelFormat::kASTC_12x12_SRGB;
  CHECK(write(out, view) == StateError::None);
  CHECK(get(out.plane(0), desc::Astc2dPlane::kBlockWidth) == 7 && get(out.plane(0), desc::Astc2dPlane::kDecodeWide) == 0);
  view.format = PixelFormat::kASTC_4x4_FLOAT;
  CHECK(write(out, view) == StateError::None && get(out.plane(0), desc::Astc2dPlane::kDecodeHdr) == 1);
  // ASTC 3D needs a 3D texture.
  view.format = PixelFormat::kASTC_4x4x3;
  out.reset();
  CHECK(write(out, view) == StateError::BadArguments && out.untouched());
  view.dimension = TextureDimension::D3;
  view.depth = 6;
  CHECK(write(out, view) == StateError::None);
  p = out.plane(0);
  CHECK(get(p, desc::Astc3dPlane::kPlaneType) == desc::PlaneType::kAstc3d && get(p, desc::Astc3dPlane::kBlockWidth) == 0);
  CHECK(get(p, desc::Astc3dPlane::kBlockHeight) == 0 && get(p, desc::Astc3dPlane::kBlockDepth) == 3);
  CHECK(get(out.texture, desc::Texture::kDepth) == 5);
  const layout::ImageLayout image = lay_out(view);
  CHECK(get(p, desc::Astc3dPlane::kSliceStride) == image.levels[0].surface_stride && image.levels[0].surface_stride != 0);
}

void test_afbc() {
  state::TextureView view;
  view.format = PixelFormat::kR8G8B8A8_UNORM;
  view.modifier = layout::Modifier::Afbc;
  view.width = 64;
  view.height = 32;
  view.image_levels = 2;
  view.level_count = 2;
  view.base = kBase;
  view.afbc_split_block = true;
  Out out;
  CHECK(write(out, view) == StateError::None);
  const layout::ImageLayout image = lay_out(view);
  for (uint32_t level = 0; level < 2; ++level) {
    const uint8_t* p = out.plane(level);
    const layout::LevelLayout& lv = image.levels[level];
    CHECK(get(p, desc::AfbcPlane::kPlaneType) == desc::PlaneType::kAfbc && get(p, desc::AfbcPlane::kSuperblockSize) == 0);
    CHECK(get(p, desc::AfbcPlane::kSplitBlock) == 1 && get(p, desc::AfbcPlane::kYtr) == 0 && get(p, desc::AfbcPlane::kTiledHeader) == 0);
    CHECK(get(p, desc::AfbcPlane::kPrefetch) == 1 && get(p, desc::AfbcPlane::kCompressionMode) == desc::AfbcCompressionMode::kR8g8b8a8);
    CHECK(get(p, desc::AfbcPlane::kPointer) == kBase + lv.offset && get(p, desc::AfbcPlane::kSize) == lv.size);
    CHECK(get(p, desc::AfbcPlane::kHeaderRowStride) == lv.row_stride && get(p, desc::AfbcPlane::kHeaderSliceSize) == lv.afbc_header_bytes);
    CHECK(get(p, desc::AfbcPlane::kHeaderSliceStride) == 0 && lv.afbc_header_bytes != 0);
  }
  CHECK(get(out.texture, desc::Texture::kTexelInterleave) == 1);
  // Wide superblocks, tiled headers, the YUV transform.
  view.afbc.superblock = desc::AfbcSuperblockSize::kN32x8;
  view.afbc.tiled_headers = true;
  view.afbc_yuv_transform = true;
  view.base = 0x10'0000'0000ull;
  CHECK(write(out, view) == StateError::None);
  CHECK(get(out.plane(0), desc::AfbcPlane::kSuperblockSize) == 1 && get(out.plane(0), desc::AfbcPlane::kTiledHeader) == 1);
  CHECK(get(out.plane(0), desc::AfbcPlane::kYtr) == 1);
  // RGB565 compresses as R5G6B5.
  view.format = PixelFormat::kR5G6B5_UNORM;
  CHECK(write(out, view) == StateError::None && get(out.plane(0), desc::AfbcPlane::kCompressionMode) == desc::AfbcCompressionMode::kR5g6b5);
  // Refused: multisampled AFBC, a compressed or RAW format, a superblock value the enum has not.
  out.reset();
  view.format = PixelFormat::kR8G8B8A8_UNORM;
  view.samples = 4;
  CHECK(write(out, view) == StateError::Unsupported && out.untouched());
  view.samples = 1;
  view.format = PixelFormat::kDXT1_RGBA;
  CHECK(write(out, view) == StateError::Unsupported && out.untouched());
  view.format = PixelFormat::kR32_UINT;
  CHECK(write(out, view) == StateError::Unsupported && out.untouched());
  view.format = PixelFormat::kR8G8B8A8_UNORM;
  view.afbc.superblock = 5;
  CHECK(write(out, view) == StateError::Unsupported && out.untouched());
}

void test_cube_3d_msaa() {
  state::TextureView view;
  view.format = PixelFormat::kR8G8B8A8_UNORM;
  view.dimension = TextureDimension::Cube;
  view.width = 32;
  view.height = 32;
  view.image_layers = 12;
  view.layer_count = 12;
  view.base = kBase;
  Out out;
  state::TextureResult result;
  CHECK(write(out, view, kAllFeatures, &result) == StateError::None && result.planes == 12);
  CHECK(get(out.texture, desc::Texture::kDimension) == desc::TextureDimension::kCube && get(out.texture, desc::Texture::kArraySize) == 1);
  const layout::ImageLayout cube = lay_out(view);
  CHECK(get(out.plane(7), desc::GenericPlane::kPointer) == kBase + 7 * cube.array_stride);
  out.reset();
  view.layer_count = 5;
  CHECK(write(out, view) == StateError::BadArguments && out.untouched());
  view.layer_count = 6;
  view.height = 16;
  CHECK(write(out, view) == StateError::BadArguments && out.untouched());
  // 3D: depth field, slice stride, no sample count; a 3D image has one layer.
  view = state::TextureView{};
  view.format = PixelFormat::kR16G16_FLOAT;
  view.dimension = TextureDimension::D3;
  view.width = 16;
  view.height = 8;
  view.depth = 10;
  view.image_levels = 2;
  view.first_level = 1;
  view.base = kBase;
  CHECK(write(out, view) == StateError::None);
  CHECK(get(out.texture, desc::Texture::kDepth) == 4 && get(out.texture, desc::Texture::kWidth) == 7);   // level 1: 8 x 4 x 5
  const layout::ImageLayout volume = lay_out(view);
  CHECK(get(out.plane(0), desc::GenericPlane::kSliceStride) == volume.levels[1].surface_stride);
  CHECK(get(out.plane(0), desc::GenericPlane::kSize) == volume.levels[1].size);
  view.image_layers = 2;
  out.reset();
  CHECK(write(out, view) == StateError::BadArguments && out.untouched());
  // 4x MSAA: one plane per layer, all samples through the slice stride.
  view = state::TextureView{};
  view.format = PixelFormat::kB8G8R8A8_UNORM;
  view.modifier = layout::Modifier::UInterleaved;
  view.width = 20;
  view.height = 20;
  view.samples = 4;
  view.base = kBase;
  CHECK(write(out, view, kAllFeatures, &result) == StateError::None && result.planes == 1);
  const layout::ImageLayout msaa = lay_out(view);
  CHECK(get(out.texture, desc::Texture::kSampleCount) == 2 && get(out.plane(0), desc::GenericPlane::kSliceStride) == msaa.levels[0].surface_stride);
  view.samples = 3;
  CHECK(write(out, view) == StateError::BadArguments);
  // 1D: height and depth 1.
  view = state::TextureView{};
  view.dimension = TextureDimension::D1;
  view.width = 300;
  view.base = kBase;
  CHECK(write(out, view) == StateError::None && get(out.texture, desc::Texture::kDimension) == desc::TextureDimension::kN1d);
  view.height = 2;
  CHECK(write(out, view) == StateError::BadArguments);
}

void test_yuv() {
  // NV12 (two planes): a generic luma and a generic interleaved-chroma plane, array size doubled.
  state::TextureView view;
  view.format = PixelFormat::kR8_G8B8_420_UNORM;
  view.width = 64;
  view.height = 32;
  view.yuv[0] = {0x8000'0000ull, 64, 64 * 32};
  view.yuv[1] = {0x8000'1000ull, 64, 64 * 16};
  Out out;
  state::TextureResult result;
  CHECK(write(out, view, kAllFeatures, &result) == StateError::None && result.planes == 2);
  CHECK(get(out.texture, desc::Texture::kFormat) == *formats::pixel_format_word(view.format) && get(out.texture, desc::Texture::kArraySize) == 1);
  for (uint32_t i = 0; i < 2; ++i) {
    CHECK(get(out.plane(i), desc::GenericPlane::kPlaneType) == desc::PlaneType::kGeneric);
    CHECK(get(out.plane(i), desc::GenericPlane::kClumpFormat) == desc::ClumpFormat::kY8Uv8420);
    CHECK(get(out.plane(i), desc::GenericPlane::kPointer) == view.yuv[i].base && get(out.plane(i), desc::GenericPlane::kRowStride) == 64);
    CHECK(get(out.plane(i), desc::GenericPlane::kSize) == view.yuv[i].size);
  }
  // A Cr siting override changes bits 11:9 of the word.
  view.cr_siting = 5;
  CHECK(write(out, view) == StateError::None && get(out.texture, desc::Texture::kFormat) == *formats::yuv_word_with_siting(view.format, 5));
  view.cr_siting = 8;
  CHECK(write(out, view) == StateError::BadArguments);
  view.cr_siting = 0xFF;
  // I420 (three planes): luma, then one chroma 2-plane descriptor with both chroma pointers.
  view.format = PixelFormat::kR8_G8_B8_420_UNORM;
  view.yuv[1] = {0x8000'1000ull, 32, 32 * 16};
  view.yuv[2] = {0x8000'2000ull, 32, 32 * 16};
  CHECK(write(out, view, kAllFeatures, &result) == StateError::None && result.planes == 2);
  const uint8_t* chroma = out.plane(1);
  CHECK(get(chroma, desc::Chroma2pPlane::kPlaneType) == desc::PlaneType::kChroma2p && get(chroma, desc::Chroma2pPlane::kPointer) == 0x8000'1000ull);
  CHECK(get(chroma, desc::Chroma2pPlane::kSecondaryPointer) == 0x8000'2000ull && get(chroma, desc::Chroma2pPlane::kRowStride) == 32);
  CHECK(get(chroma, desc::Chroma2pPlane::kClumpFormat) == desc::ClumpFormat::kY8Uv8420 && get(chroma, desc::Chroma2pPlane::kSize) == 512);
  // The two chroma planes must agree; rows 16-byte aligned except for the 10-bit packed formats.
  out.reset();
  view.yuv[2].row_stride = 48;
  CHECK(write(out, view) == StateError::BadArguments && out.untouched());
  view.yuv[2].row_stride = 32;
  view.yuv[0].row_stride = 72;
  CHECK(write(out, view) == StateError::Misaligned && out.untouched());
  view.format = PixelFormat::kR10_G10B10_420_UNORM;
  view.yuv[0] = {0x8000'0000ull, 80, 80 * 32};
  view.yuv[1] = {0x8000'1000ull, 80, 80 * 16};
  CHECK(write(out, view) == StateError::None && get(out.plane(0), desc::GenericPlane::kClumpFormat) == desc::ClumpFormat::kY10Uv10420);
  // One packed 4:2:2 plane.
  view.format = PixelFormat::kR8G8_R8B8_UNORM;
  view.yuv[0] = {0x8000'0000ull, 128, 128 * 32};
  CHECK(write(out, view, kAllFeatures, &result) == StateError::None && result.planes == 1 && get(out.texture, desc::Texture::kArraySize) == 0);
  // Refused: the AFBC-only packed formats, more than one level, AFBC, a missing plane.
  out.reset();
  view.format = PixelFormat::kR8G8B8_420_UNORM_PACKED;
  CHECK(write(out, view) == StateError::Unsupported && out.untouched());
  view.format = PixelFormat::kR8_G8B8_420_UNORM;
  view.yuv[1] = {0x8000'1000ull, 64, 64 * 16};
  view.image_levels = 2;
  view.level_count = 2;
  CHECK(write(out, view) == StateError::BadArguments && out.untouched());
  view.image_levels = 1;
  view.level_count = 1;
  view.modifier = layout::Modifier::Afbc;
  CHECK(write(out, view) == StateError::Unsupported && out.untouched());
  view.modifier = layout::Modifier::Linear;
  view.yuv[1].base = 0;
  CHECK(write(out, view) == StateError::BadArguments && out.untouched());
}

void test_view_refusals() {
  state::TextureView view;
  view.format = PixelFormat::kR8G8B8A8_UNORM;
  view.width = 16;
  view.height = 16;
  view.base = kBase;
  Out out;
  // A custom swizzle; a storage image forces identity and one level.
  view.swizzle[0] = desc::Channel::kB;
  view.swizzle[2] = desc::Channel::kR;
  view.swizzle[3] = desc::Channel::kN1;
  CHECK(write(out, view) == StateError::None && get(out.texture, desc::Texture::kSwizzle) == (2u | (1u << 3) | (0u << 6) | (5u << 9)));
  view.storage = true;
  CHECK(write(out, view) == StateError::None && get(out.texture, desc::Texture::kSwizzle) == 0x688);
  view.image_levels = 2;
  view.level_count = 2;
  out.reset();
  CHECK(write(out, view) == StateError::BadArguments && out.untouched());
  view.storage = false;
  view.swizzle[3] = 6;
  CHECK(write(out, view) == StateError::BadArguments && out.untouched());
  view.swizzle[3] = desc::Channel::kA;
  // Views outside the image.
  view.first_level = 2;
  CHECK(write(out, view) == StateError::BadArguments);
  view.first_level = 1;
  view.level_count = 2;
  CHECK(write(out, view) == StateError::BadArguments);
  view.first_level = 0;
  view.layer_count = 2;
  CHECK(write(out, view) == StateError::BadArguments);
  view.layer_count = 1;
  view.level_count = 0;
  CHECK(write(out, view) == StateError::BadArguments);
  view.level_count = 1;
  view.width = 65537;
  CHECK(write(out, view) == StateError::BadArguments);
  view.width = 16;
  // A format without the texture binding, NONE, a render-only format.
  view.format = PixelFormat::kR10G10B10A2_SNORM;
  CHECK(write(out, view) == StateError::BadArguments);
  view.format = PixelFormat::kNONE;
  CHECK(write(out, view) == StateError::BadArguments);
  view.format = PixelFormat::kL8A8_SRGB;
  CHECK(write(out, view) == StateError::BadArguments);
  view.format = PixelFormat::kR8G8B8A8_UNORM;
  // Addresses and output space.
  view.base = kBase + 32;
  CHECK(write(out, view) == StateError::Misaligned && out.untouched());
  view.base = 0;
  CHECK(write(out, view) == StateError::Misaligned);
  view.base = kBase;
  CHECK(state::write_texture(ByteView(out.texture, 32), ByteView(out.planes, 32), kPlanes + 16, view, kAllFeatures) == StateError::Misaligned);
  CHECK(state::write_texture(ByteView(out.texture, 31), ByteView(out.planes, 32), kPlanes, view, kAllFeatures) == StateError::NoSpace);
  view.image_layers = 2;
  view.layer_count = 2;
  CHECK(state::write_texture(ByteView(out.texture, 32), ByteView(out.planes, 63), kPlanes, view, kAllFeatures) == StateError::NoSpace);
  CHECK(out.untouched());
  view.base = 0xFFFF'FFFF'FFFF'F000ull;
  CHECK(write(out, view) == StateError::Overflow && out.untouched());
  CHECK(state::write_texture(ByteView(out.texture, 32), ByteView(out.planes, 64), 0xFFFF'FFFF'FFFF'FFE0ull, view, kAllFeatures) == StateError::Overflow);
}

void test_buffer_texture_and_null() {
  uint8_t texture[32], plane[32];
  memset(texture, 0xEE, 32);
  memset(plane, 0xEE, 32);
  state::BufferTextureView view;
  view.format = PixelFormat::kR32_UINT;
  view.address = 0x4000'0000ull;
  view.size = 1000;
  view.elements = 100;
  CHECK(state::write_buffer_texture(ByteView(texture, 32), ByteView(plane, 32), kPlanes, view) == StateError::None);
  CHECK(get(texture, desc::Texture::kDimension) == desc::TextureDimension::kN1d && get(texture, desc::Texture::kWidth) == 99);
  CHECK(get(texture, desc::Texture::kSurfaces) == kPlanes && get(texture, desc::Texture::kFormat) == *formats::pixel_format_word(view.format));
  CHECK(get(plane, desc::Buffer::kType) == desc::DescriptorType::kBuffer && get(plane, desc::Buffer::kBufferType) == desc::BufferType::kStructure);
  CHECK(get(plane, desc::Buffer::kSize) == 400 && get(plane, desc::Buffer::kAddress) == 0x4000'0000ull && get(plane, desc::Buffer::kStride) == 4);
  CHECK(get(plane, desc::Buffer::kConversion) == *formats::pixel_format_word(view.format));
  memset(texture, 0xEE, 32);
  view.elements = 251;   // 1004 bytes: beyond the buffer
  CHECK(state::write_buffer_texture(ByteView(texture, 32), ByteView(plane, 32), kPlanes, view) == StateError::Overflow && texture[0] == 0xEE);
  view.elements = 0;
  CHECK(state::write_buffer_texture(ByteView(texture, 32), ByteView(plane, 32), kPlanes, view) == StateError::BadArguments);
  view.elements = 65537;
  view.size = 1u << 20;
  CHECK(state::write_buffer_texture(ByteView(texture, 32), ByteView(plane, 32), kPlanes, view) == StateError::BadArguments);
  view.elements = 10;
  view.format = PixelFormat::kDXT1_RGBA;
  CHECK(state::write_buffer_texture(ByteView(texture, 32), ByteView(plane, 32), kPlanes, view) == StateError::BadArguments);
  view.format = PixelFormat::kR32_UINT;
  CHECK(state::write_buffer_texture(ByteView(texture, 32), ByteView(plane, 32), kPlanes + 8, view) == StateError::Misaligned);
  CHECK(state::write_buffer_texture(ByteView(texture, 32), ByteView(plane, 31), kPlanes, view) == StateError::NoSpace);
  uint8_t null[32];
  memset(null, 0xEE, 32);
  CHECK(state::write_null_descriptor(ByteView(null, 32)) == StateError::None);
  bool zero = true;
  for (uint8_t b : null) zero &= b == 0;
  CHECK(zero);
  CHECK(state::write_null_descriptor(ByteView(null, 31)) == StateError::NoSpace);
}

void test_samplers() {
  uint8_t out[32];
  state::SamplerState sampler;
  memset(out, 0xEE, 32);
  CHECK(state::write_sampler(ByteView(out, 32), sampler) == StateError::None);
  CHECK(get(out, desc::Sampler::kType) == desc::DescriptorType::kSampler && get(out, desc::Sampler::kWrapModeS) == desc::WrapMode::kClampToEdge);
  CHECK(get(out, desc::Sampler::kRoundToNearestEven) == 0);   // both filters nearest
  CHECK(get(out, desc::Sampler::kMinifyNearest) == 1 && get(out, desc::Sampler::kMagnifyNearest) == 1);
  CHECK(get(out, desc::Sampler::kMipmapMode) == desc::MipmapMode::kNone && get(out, desc::Sampler::kCompareFunction) == desc::Func::kNever);
  CHECK(get(out, desc::Sampler::kSeamlessCubeMap) == 1 && get(out, desc::Sampler::kNormalizedCoordinates) == 1);
  CHECK(get(out, desc::Sampler::kClampIntegerArrayIndices) == 1 && get(out, desc::Sampler::kMaximumAnisotropy) == 0);
  CHECK(get(out, desc::Sampler::kLodAlgorithm) == desc::LodAlgorithm::kIsotropic && get(out, desc::Sampler::kMaximumLod) == state::kMaxUlod);
  // Linear filtering with linear mips: trilinear, round to nearest even.
  sampler.min_filter = state::Filter::Linear;
  sampler.mip_filter = state::MipFilter::Linear;
  sampler.wrap_s = desc::WrapMode::kRepeat;
  sampler.wrap_t = desc::WrapMode::kMirroredRepeat;
  sampler.wrap_r = desc::WrapMode::kClampToBorder;
  sampler.min_lod = 256;
  sampler.max_lod = 1000 * 256;   // saturated
  sampler.lod_bias = -384;
  sampler.border[0] = 0x3F800000u;
  sampler.border[3] = 7;
  CHECK(state::write_sampler(ByteView(out, 32), sampler) == StateError::None);
  CHECK(get(out, desc::Sampler::kRoundToNearestEven) == 1 && get(out, desc::Sampler::kMipmapMode) == desc::MipmapMode::kTrilinear);
  CHECK(get(out, desc::Sampler::kMinifyNearest) == 0 && get(out, desc::Sampler::kMagnifyNearest) == 1);
  CHECK(get(out, desc::Sampler::kWrapModeS) == 8 && get(out, desc::Sampler::kWrapModeT) == 12 && get(out, desc::Sampler::kWrapModeR) == 11);
  CHECK(get(out, desc::Sampler::kMinimumLod) == 256 && get(out, desc::Sampler::kMaximumLod) == 8191);
  CHECK(get(out, desc::Sampler::kLodBias) == 0xFE80);   // -1.5 in 8.8 two's complement
  CHECK(get(out, desc::Sampler::kBorderColorR) == 0x3F800000u && get(out, desc::Sampler::kBorderColorA) == 7);
  sampler.lod_bias = -200 * 256;
  CHECK(state::write_sampler(ByteView(out, 32), sampler) == StateError::None && get(out, desc::Sampler::kLodBias) == 0x8000);
  sampler.lod_bias = 200 * 256;
  CHECK(state::write_sampler(ByteView(out, 32), sampler) == StateError::None && get(out, desc::Sampler::kLodBias) == 0x7FFF);
  sampler.mip_filter = state::MipFilter::Nearest;
  CHECK(state::write_sampler(ByteView(out, 32), sampler) == StateError::None && get(out, desc::Sampler::kMipmapMode) == desc::MipmapMode::kNearest);
  // Anisotropy: the anisotropic LOD algorithm and performance trilinear.
  sampler.mip_filter = state::MipFilter::Linear;
  sampler.max_anisotropy = 16;
  CHECK(state::write_sampler(ByteView(out, 32), sampler) == StateError::None);
  CHECK(get(out, desc::Sampler::kMaximumAnisotropy) == 15 && get(out, desc::Sampler::kLodAlgorithm) == desc::LodAlgorithm::kAnisotropic);
  CHECK(get(out, desc::Sampler::kMipmapMode) == desc::MipmapMode::kPerformanceTrilinear);
  // Shadow compare: mirrored.
  sampler.compare = true;
  const uint32_t api[8] = {desc::Func::kNever, desc::Func::kLess, desc::Func::kEqual, desc::Func::kLequal,
                           desc::Func::kGreater, desc::Func::kNotEqual, desc::Func::kGequal, desc::Func::kAlways};
  const uint32_t hw[8] = {desc::Func::kNever, desc::Func::kGreater, desc::Func::kEqual, desc::Func::kGequal,
                          desc::Func::kLess, desc::Func::kNotEqual, desc::Func::kLequal, desc::Func::kAlways};
  for (uint32_t i = 0; i < 8; ++i) {
    sampler.compare_function = api[i];
    CHECK(state::write_sampler(ByteView(out, 32), sampler) == StateError::None && get(out, desc::Sampler::kCompareFunction) == hw[i]);
    CHECK(*state::mirror_compare_function(api[i]) == hw[i]);
  }
  CHECK(!state::mirror_compare_function(8));
  sampler.compare = false;
  sampler.compare_function = desc::Func::kLess;
  CHECK(state::write_sampler(ByteView(out, 32), sampler) == StateError::None && get(out, desc::Sampler::kCompareFunction) == desc::Func::kNever);
  sampler.srgb_override = true;
  sampler.seamless_cube_map = false;
  sampler.normalized_coordinates = false;
  CHECK(state::write_sampler(ByteView(out, 32), sampler) == StateError::None);
  CHECK(get(out, desc::Sampler::kSRGBOverride) == 1 && get(out, desc::Sampler::kSeamlessCubeMap) == 0 && get(out, desc::Sampler::kNormalizedCoordinates) == 0);
  // Refusals leave the record.
  uint8_t keep[32];
  memcpy(keep, out, 32);
  state::SamplerState bad = sampler;
  bad.max_anisotropy = 0;
  CHECK(state::write_sampler(ByteView(out, 32), bad) == StateError::BadArguments);
  bad.max_anisotropy = 17;
  CHECK(state::write_sampler(ByteView(out, 32), bad) == StateError::BadArguments);
  bad = sampler;
  bad.min_lod = 512;
  bad.max_lod = 256;
  CHECK(state::write_sampler(ByteView(out, 32), bad) == StateError::BadArguments);
  bad = sampler;
  bad.wrap_t = 10;
  CHECK(state::write_sampler(ByteView(out, 32), bad) == StateError::BadArguments);
  bad = sampler;
  bad.compare = true;
  bad.compare_function = 9;
  CHECK(state::write_sampler(ByteView(out, 32), bad) == StateError::BadArguments);
  CHECK(state::write_sampler(ByteView(out, 31), sampler) == StateError::NoSpace);
  CHECK(memcmp(keep, out, 32) == 0);
}

}  // namespace

int main() {
  test_clump_formats();
  test_linear_mipmapped_array();
  test_tiled_compressed_and_astc();
  test_afbc();
  test_cube_3d_msaa();
  test_yuv();
  test_view_refusals();
  test_buffer_texture_and_null();
  test_samplers();
  if (g_failed) {
    printf("MaliValhallJmTextureTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("MaliValhallJmTextureTest: all passed\n");
  return 0;
}
