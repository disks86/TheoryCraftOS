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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmScratch.hpp"

namespace hardware::mali_valhall_jm::state {

namespace {

using formats::PixelFormat;
template <uint32_t Bytes>
using Scratch = detail::Scratch<Bytes>;

constexpr uint64_t kPlaneAlign = 32;
constexpr uint64_t kSurfaceAlign = 64;   // 9.6: image offsets aligned to 64 bytes
constexpr uint32_t kFamilyCount = 24;
constexpr uint32_t kNoClump = 0xFF;

// Compressed Format enum value (the format's family) -> Clump Format. ASTC (20..23) has its own plane type and no clump.
constexpr uint8_t kFamilyClump[kFamilyCount] = {
    kNoClump,                                  // 0
    desc::ClumpFormat::kEtc2Rgb8,              // 1 ETC2_RGB8
    desc::ClumpFormat::kEtc2R11Unorm,          // 2
    desc::ClumpFormat::kEtc2Rgba8,             // 3
    desc::ClumpFormat::kEtc2Rg11Unorm,         // 4
    kNoClump, kNoClump,                        // 5, 6
    desc::ClumpFormat::kBc1Unorm,              // 7
    desc::ClumpFormat::kBc2Unorm,              // 8
    desc::ClumpFormat::kBc3Unorm,              // 9
    desc::ClumpFormat::kBc4Unorm,              // 10
    desc::ClumpFormat::kBc4Snorm,              // 11
    desc::ClumpFormat::kBc5Unorm,              // 12
    desc::ClumpFormat::kBc5Snorm,              // 13
    desc::ClumpFormat::kBc6hUf16,              // 14
    desc::ClumpFormat::kBc6hSf16,              // 15
    desc::ClumpFormat::kBc7Unorm,              // 16
    desc::ClumpFormat::kEtc2R11Snorm,          // 17
    desc::ClumpFormat::kEtc2Rg11Snorm,         // 18
    desc::ClumpFormat::kEtc2Rgb8a1,            // 19
    kNoClump, kNoClump, kNoClump, kNoClump,    // 20..23 ASTC
};
// The ASTC families: 20 3D LDR, 21 3D HDR, 22 2D LDR, 23 2D HDR.
constexpr uint32_t kAstc3dLdr = 20, kAstc3dHdr = 21, kAstc2dHdr = 23;

constexpr bool is_astc_family(uint32_t family) { return family >= kAstc3dLdr && family <= kAstc2dHdr; }
constexpr bool is_astc_3d(uint32_t family) { return family == kAstc3dLdr || family == kAstc3dHdr; }
constexpr bool is_astc_hdr(uint32_t family) { return family == kAstc3dHdr || family == kAstc2dHdr; }

// RAW clump by bytes per pixel (index = bytes, 0..16).
constexpr uint8_t kRawClump[17] = {
    kNoClump, desc::ClumpFormat::kRaw8, desc::ClumpFormat::kRaw16, desc::ClumpFormat::kRaw24, desc::ClumpFormat::kRaw32, kNoClump,
    desc::ClumpFormat::kRaw48, kNoClump, desc::ClumpFormat::kRaw64, kNoClump, kNoClump, kNoClump, desc::ClumpFormat::kRaw96, kNoClump, kNoClump,
    kNoClump, desc::ClumpFormat::kRaw128,
};

struct YuvEntry {
  PixelFormat format;
  uint8_t planes;
  uint8_t clump;
  bool packed10;   // 10-bit packed samples: rows need no alignment (9.6)
};
constexpr YuvEntry kYuv[] = {
    {PixelFormat::kR8G8_R8B8_UNORM, 1, desc::ClumpFormat::kY8Uv8422, false},
    {PixelFormat::kG8R8_B8R8_UNORM, 1, desc::ClumpFormat::kY8Uv8422, false},
    {PixelFormat::kR8B8_R8G8_UNORM, 1, desc::ClumpFormat::kY8Uv8422, false},
    {PixelFormat::kB8R8_G8R8_UNORM, 1, desc::ClumpFormat::kY8Uv8422, false},
    {PixelFormat::kG8B8_G8R8_UNORM, 1, desc::ClumpFormat::kY8Uv8422, false},
    {PixelFormat::kB8G8_R8G8_UNORM, 1, desc::ClumpFormat::kY8Uv8422, false},
    {PixelFormat::kR8_G8B8_420_UNORM, 2, desc::ClumpFormat::kY8Uv8420, false},
    {PixelFormat::kR8_B8G8_420_UNORM, 2, desc::ClumpFormat::kY8Uv8420, false},
    {PixelFormat::kG8_B8R8_420_UNORM, 2, desc::ClumpFormat::kY8Uv8420, false},
    {PixelFormat::kR8_G8_B8_420_UNORM, 3, desc::ClumpFormat::kY8Uv8420, false},
    {PixelFormat::kR8_B8_G8_420_UNORM, 3, desc::ClumpFormat::kY8Uv8420, false},
    {PixelFormat::kG8_B8_R8_420_UNORM, 3, desc::ClumpFormat::kY8Uv8420, false},
    {PixelFormat::kR8_G8B8_422_UNORM, 2, desc::ClumpFormat::kY8Uv8422, false},
    {PixelFormat::kR8_B8G8_422_UNORM, 2, desc::ClumpFormat::kY8Uv8422, false},
    {PixelFormat::kY8_U8V8_422_UNORM, 2, desc::ClumpFormat::kY8Uv8422, false},
    {PixelFormat::kY8_U8_V8_422_UNORM, 3, desc::ClumpFormat::kY8Uv8422, false},
    {PixelFormat::kR10_G10B10_420_UNORM, 2, desc::ClumpFormat::kY10Uv10420, true},
    {PixelFormat::kR10_G10B10_422_UNORM, 2, desc::ClumpFormat::kY10Uv10422, true},
    {PixelFormat::kX6G10_X6B10X6R10_420_UNORM, 2, desc::ClumpFormat::kYuv42010x6, false},
    {PixelFormat::kX6R10X6G10_X6R10X6B10_422_UNORM, 1, desc::ClumpFormat::kY10Uv10422, false},
};
const YuvEntry* yuv_entry(PixelFormat format) {
  for (const YuvEntry& entry : kYuv) {
    if (entry.format == format) return &entry;
  }
  return nullptr;
}

// The Texture Dimension enum value.
constexpr uint32_t dimension_value(TextureDimension dimension) {
  return dimension == TextureDimension::D1   ? desc::TextureDimension::kN1d
         : dimension == TextureDimension::D2 ? desc::TextureDimension::kN2d
         : dimension == TextureDimension::D3 ? desc::TextureDimension::kN3d
                                             : desc::TextureDimension::kCube;
}

// ASTC block dimensions to the ASTC 2D / 3D Dimension enums.
Optional<uint32_t> astc_2d_dimension(uint32_t texels) {
  switch (texels) {
    case 4: return uint32_t{0};
    case 5: return uint32_t{1};
    case 6: return uint32_t{2};
    case 8: return uint32_t{4};
    case 10: return uint32_t{6};
    case 12: return uint32_t{7};
    default: return {};
  }
}
Optional<uint32_t> astc_3d_dimension(uint32_t texels) {
  switch (texels) {
    case 3: return uint32_t{3};
    case 4: return uint32_t{0};
    case 5: return uint32_t{1};
    case 6: return uint32_t{2};
    default: return {};
  }
}

constexpr uint32_t clump_ordering(layout::Modifier modifier) {
  return modifier == layout::Modifier::Linear ? desc::ClumpOrdering::kLinear : desc::ClumpOrdering::kTiledUInterleaved;
}

constexpr uint32_t minify(uint32_t extent, uint32_t level) {
  const uint32_t value = level >= 32 ? 0 : extent >> level;
  return value ? value : 1;
}

constexpr uint32_t saturate_ulod(uint32_t lod) { return lod > kMaxUlod ? kMaxUlod : lod; }
constexpr uint32_t saturate_slod(int32_t lod) {
  const int32_t clamped = lod < kMinSlod ? kMinSlod : lod > kMaxSlod ? kMaxSlod : lod;
  return static_cast<uint32_t>(clamped) & 0xFFFFu;
}

// One generic plane (also the luma plane of a YUV texture).
bool put_generic(ByteView out, uint32_t ordering, uint32_t clump, uint64_t size, uint64_t pointer, uint64_t row_stride, uint64_t slice_stride) {
  Scratch<kPlaneBytes> s;
  bool ok = s.put(desc::GenericPlane::kType, desc::DescriptorType::kPlane);
  ok &= s.put(desc::GenericPlane::kPlaneType, desc::PlaneType::kGeneric);
  ok &= s.put(desc::GenericPlane::kClumpOrdering, ordering);
  ok &= s.put(desc::GenericPlane::kClumpFormat, clump);
  ok &= s.put(desc::GenericPlane::kSize, size);
  ok &= s.put(desc::GenericPlane::kPointer, pointer);
  ok &= s.put(desc::GenericPlane::kRowStride, row_stride);
  ok &= s.put(desc::GenericPlane::kSliceStride, slice_stride);
  return ok && s.commit(out);
}

}  // namespace

Optional<uint32_t> clump_format(PixelFormat format) {
  switch (format) {   // the special values of 11.11 (stencil-only and luminance/alpha)
    case PixelFormat::kX32_S8X24_UINT: return uint32_t{desc::ClumpFormat::kX32s8x24};
    case PixelFormat::kX24S8_UINT: return uint32_t{desc::ClumpFormat::kX24s8};
    case PixelFormat::kS8_UINT: return uint32_t{desc::ClumpFormat::kS8};
    case PixelFormat::kL8A8_UNORM: return uint32_t{desc::ClumpFormat::kL8a8};
    case PixelFormat::kA8_UNORM: return uint32_t{desc::ClumpFormat::kA8};
    default: break;
  }
  const formats::FormatInfo& info = formats::info(format);
  if (info.kind == formats::Kind::Compressed) {
    const uint32_t clump = info.family < kFamilyCount ? kFamilyClump[info.family] : kNoClump;
    if (clump == kNoClump) return {};
    return clump;
  }
  if (info.kind == formats::Kind::Yuv) {
    const YuvEntry* entry = yuv_entry(format);
    if (!entry) return {};   // the two packed formats: AFBC only
    return uint32_t{entry->clump};
  }
  if (info.kind != formats::Kind::Plain || info.block_bytes == 0 || info.block_bytes > 16) return {};
  const uint32_t clump = kRawClump[info.block_bytes];
  if (clump == kNoClump) return {};
  return clump;
}

uint32_t yuv_plane_count(PixelFormat format) {
  const YuvEntry* entry = yuv_entry(format);
  return entry ? entry->planes : 0;
}

Optional<uint32_t> component_swizzle(const uint8_t (&channels)[4]) {
  uint32_t word = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    if (channels[i] > desc::Channel::kN1) [[unlikely]] return {};
    word |= uint32_t{channels[i]} << (3 * i);
  }
  return word;
}

Optional<uint32_t> texture_plane_bytes(const TextureView& view) {
  const uint32_t per_surface = yuv_plane_count(view.format) >= 2 ? 2 : 1;
  const uint64_t planes = uint64_t{view.layer_count} * view.level_count * per_surface;
  if (planes == 0 || planes * kPlaneBytes > 0xFFFFFFFFull) [[unlikely]] return {};
  return static_cast<uint32_t>(planes * kPlaneBytes);
}

namespace {

// The checks every texture shares; the format's entry when they pass.
StateError check_view(const TextureView& view, const uint32_t (&texture_features)[4]) {
  const formats::FormatInfo& info = formats::info(view.format);
  const uint8_t binding = view.storage ? formats::kStorage : formats::kTexture;
  if (view.format == PixelFormat::kNONE || info.kind == formats::Kind::RenderOnly || !formats::supported(view.format, binding, texture_features))
      [[unlikely]] {
    return StateError::BadArguments;
  }
  if (view.width == 0 || view.height == 0 || view.depth == 0 || view.width > kMaxTextureExtent || view.height > kMaxTextureExtent ||
      view.depth > kMaxTextureExtent) [[unlikely]] {
    return StateError::BadArguments;
  }
  if (view.level_count == 0 || view.layer_count == 0 || view.image_levels == 0 || view.image_layers == 0 ||
      view.image_levels > kMaxTextureLevels || view.first_level >= view.image_levels || view.level_count > view.image_levels - view.first_level ||
      view.first_layer >= view.image_layers || view.layer_count > view.image_layers - view.first_layer) [[unlikely]] {
    return StateError::BadArguments;
  }
  if (view.samples == 0 || view.samples > 16 || !detail::is_power_of_two(view.samples)) [[unlikely]] return StateError::BadArguments;
  if (view.storage && view.level_count != 1) [[unlikely]] return StateError::BadArguments;
  // Dimension rules.
  switch (view.dimension) {
    case TextureDimension::D1:
      if (view.height != 1 || view.depth != 1 || view.samples != 1) [[unlikely]] return StateError::BadArguments;
      break;
    case TextureDimension::D2:
      if (view.depth != 1) [[unlikely]] return StateError::BadArguments;
      break;
    case TextureDimension::D3:
      if (view.image_layers != 1 || view.samples != 1) [[unlikely]] return StateError::BadArguments;
      break;
    case TextureDimension::Cube:
      if (view.depth != 1 || view.samples != 1 || view.width != view.height || view.layer_count % 6 != 0) [[unlikely]] {
        return StateError::BadArguments;
      }
      break;
  }
  if (info.kind == formats::Kind::Compressed && is_astc_3d(info.family) && view.dimension != TextureDimension::D3) [[unlikely]] {
    return StateError::BadArguments;
  }
  if (view.cr_siting != 0xFF && (info.kind != formats::Kind::Yuv || view.cr_siting > 7)) [[unlikely]] return StateError::BadArguments;
  if (view.modifier == layout::Modifier::Afbc &&
      (view.samples != 1 || info.kind != formats::Kind::Plain || !afbc_compression_mode_of(view.format))) [[unlikely]] {
    return StateError::Unsupported;
  }
  return StateError::None;
}

// The planes of a YUV view: one surface, one level (video frames).
StateError write_yuv_planes(ByteView planes, const TextureView& view, const YuvEntry& entry, uint32_t* count) {
  if (view.level_count != 1 || view.layer_count != 1 || view.samples != 1 || view.dimension != TextureDimension::D2) [[unlikely]] {
    return StateError::BadArguments;
  }
  if (view.modifier == layout::Modifier::Afbc) [[unlikely]] return StateError::Unsupported;
  const uint64_t stride_align = entry.packed10 ? 1 : 16;
  for (uint32_t i = 0; i < entry.planes; ++i) {
    const YuvPlane& plane = view.yuv[i];
    if (plane.base == 0 || plane.size == 0 || plane.row_stride == 0 || plane.size > 0xFFFFFFFFull || plane.row_stride > 0xFFFFFFFFull) [[unlikely]] {
      return StateError::BadArguments;
    }
    if ((plane.row_stride & (stride_align - 1)) != 0 || (plane.base & (stride_align - 1)) != 0) [[unlikely]] return StateError::Misaligned;
  }
  const uint32_t ordering = clump_ordering(view.modifier);
  uint8_t scratch[2 * kPlaneBytes] = {};
  ByteView all(scratch, sizeof(scratch));
  if (!put_generic(all.first(kPlaneBytes), ordering, entry.clump, view.yuv[0].size, view.yuv[0].base, view.yuv[0].row_stride, 0)) [[unlikely]] {
    return StateError::BadArguments;
  }
  uint32_t written = 1;
  if (entry.planes == 2) {
    if (!put_generic(all.subview(kPlaneBytes, kPlaneBytes), ordering, entry.clump, view.yuv[1].size, view.yuv[1].base, view.yuv[1].row_stride, 0))
        [[unlikely]] {
      return StateError::BadArguments;
    }
    written = 2;
  } else if (entry.planes == 3) {
    // The two chroma planes share one descriptor: same size and row stride (Mesa asserts it).
    if (view.yuv[1].size != view.yuv[2].size || view.yuv[1].row_stride != view.yuv[2].row_stride) [[unlikely]] return StateError::BadArguments;
    Scratch<kPlaneBytes> s;
    bool ok = s.put(desc::Chroma2pPlane::kType, desc::DescriptorType::kPlane);
    ok &= s.put(desc::Chroma2pPlane::kPlaneType, desc::PlaneType::kChroma2p);
    ok &= s.put(desc::Chroma2pPlane::kClumpOrdering, ordering);
    ok &= s.put(desc::Chroma2pPlane::kClumpFormat, entry.clump);
    ok &= s.put(desc::Chroma2pPlane::kSize, view.yuv[1].size);
    ok &= s.put(desc::Chroma2pPlane::kPointer, view.yuv[1].base);
    ok &= s.put(desc::Chroma2pPlane::kRowStride, view.yuv[1].row_stride);
    ok &= s.put(desc::Chroma2pPlane::kSecondaryPointer, view.yuv[2].base);
    if (!ok || !s.commit(all.subview(kPlaneBytes, kPlaneBytes))) [[unlikely]] return StateError::BadArguments;
    written = 2;
  }
  if (planes.size() < uint64_t{written} * kPlaneBytes) [[unlikely]] return StateError::NoSpace;
  if (!planes.first(uint64_t{written} * kPlaneBytes).copy_from(ConstByteView(scratch, uint64_t{written} * kPlaneBytes))) [[unlikely]] {
    return StateError::NoSpace;
  }
  *count = written;
  return StateError::None;
}

// One plane of a non-YUV image: generic, ASTC or AFBC by the format and the modifier.
StateError write_image_plane(ByteView out, const TextureView& view, const formats::FormatInfo& info, const layout::LevelLayout& level,
                             uint64_t address) {
  const uint32_t ordering = clump_ordering(view.modifier);
  // A 2D slice stride is only read for multisampled images; 3D walks its depth slices with it.
  const uint64_t slice_stride = (view.dimension == TextureDimension::D3 || view.samples > 1) ? level.surface_stride : 0;
  if (level.size > 0xFFFFFFFFull || level.row_stride > 0xFFFFFFFFull || slice_stride > 0xFFFFFFFFull) [[unlikely]] return StateError::Overflow;
  if (view.modifier == layout::Modifier::Afbc) {
    const Optional<uint32_t> mode = afbc_compression_mode_of(view.format);
    if (!mode) [[unlikely]] return StateError::Unsupported;
    Scratch<kPlaneBytes> s;
    bool ok = s.put(desc::AfbcPlane::kType, desc::DescriptorType::kPlane);
    ok &= s.put(desc::AfbcPlane::kPlaneType, desc::PlaneType::kAfbc);
    ok &= s.put(desc::AfbcPlane::kSuperblockSize, view.afbc.superblock);
    ok &= s.put(desc::AfbcPlane::kYtr, view.afbc_yuv_transform ? 1 : 0);
    ok &= s.put(desc::AfbcPlane::kSplitBlock, view.afbc_split_block ? 1 : 0);
    ok &= s.put(desc::AfbcPlane::kTiledHeader, view.afbc.tiled_headers ? 1 : 0);
    ok &= s.put(desc::AfbcPlane::kPrefetch, 1);
    ok &= s.put(desc::AfbcPlane::kCompressionMode, *mode);
    ok &= s.put(desc::AfbcPlane::kSize, level.size);
    ok &= s.put(desc::AfbcPlane::kPointer, address);
    ok &= s.put(desc::AfbcPlane::kHeaderRowStride, level.row_stride);
    ok &= s.put(desc::AfbcPlane::kHeaderSliceSize, level.afbc_header_bytes);
    ok &= s.put(desc::AfbcPlane::kHeaderSliceStride, view.dimension == TextureDimension::D3 ? level.surface_stride : 0);
    if (!ok) [[unlikely]] return StateError::Overflow;
    return s.commit(out) ? StateError::None : StateError::NoSpace;
  }
  if (info.kind == formats::Kind::Compressed && is_astc_family(info.family)) {
    const bool three_d = is_astc_3d(info.family);
    Scratch<kPlaneBytes> s;
    bool ok = s.put(desc::Astc2dPlane::kType, desc::DescriptorType::kPlane);
    ok &= s.put(desc::Astc2dPlane::kPlaneType, three_d ? desc::PlaneType::kAstc3d : desc::PlaneType::kAstc2d);
    ok &= s.put(desc::Astc2dPlane::kClumpOrdering, ordering);
    ok &= s.put(desc::Astc2dPlane::kDecodeHdr, is_astc_hdr(info.family) ? 1 : 0);
    // sRGB decodes to RGBA8 (narrow); every other ASTC format to RGBA16F (wide): the interchange formats of the Formats companion.
    ok &= s.put(desc::Astc2dPlane::kDecodeWide, info.srgb ? 0 : 1);
    if (three_d) {
      const Optional<uint32_t> w = astc_3d_dimension(info.block_width), h = astc_3d_dimension(info.block_height),
                               d = astc_3d_dimension(info.block_depth);
      if (!w || !h || !d) [[unlikely]] return StateError::BadArguments;
      ok &= s.put(desc::Astc3dPlane::kBlockWidth, *w);
      ok &= s.put(desc::Astc3dPlane::kBlockHeight, *h);
      ok &= s.put(desc::Astc3dPlane::kBlockDepth, *d);
    } else {
      const Optional<uint32_t> w = astc_2d_dimension(info.block_width), h = astc_2d_dimension(info.block_height);
      if (!w || !h) [[unlikely]] return StateError::BadArguments;
      ok &= s.put(desc::Astc2dPlane::kBlockWidth, *w);
      ok &= s.put(desc::Astc2dPlane::kBlockHeight, *h);
    }
    ok &= s.put(desc::Astc2dPlane::kSize, level.size);
    ok &= s.put(desc::Astc2dPlane::kPointer, address);
    ok &= s.put(desc::Astc2dPlane::kRowStride, level.row_stride);
    ok &= s.put(desc::Astc2dPlane::kSliceStride, slice_stride);
    if (!ok) [[unlikely]] return StateError::Overflow;
    return s.commit(out) ? StateError::None : StateError::NoSpace;
  }
  const Optional<uint32_t> clump = clump_format(view.format);
  if (!clump) [[unlikely]] return StateError::BadArguments;
  return put_generic(out, ordering, *clump, level.size, address, level.row_stride, slice_stride) ? StateError::None : StateError::Overflow;
}

}  // namespace

StateError write_texture(ByteView texture_out, ByteView planes_out, uint64_t planes_address, const TextureView& view,
                         const uint32_t (&texture_features)[4], TextureResult* result) {
  if (texture_out.size() < kTextureBytes) [[unlikely]] return StateError::NoSpace;
  if (planes_address == 0 || (planes_address & (kPlaneAlign - 1)) != 0) [[unlikely]] return StateError::Misaligned;
  const StateError checked = check_view(view, texture_features);
  if (checked != StateError::None) [[unlikely]] return checked;
  const formats::FormatInfo& info = formats::info(view.format);
  const YuvEntry* yuv = info.kind == formats::Kind::Yuv ? yuv_entry(view.format) : nullptr;
  if (info.kind == formats::Kind::Yuv && !yuv) [[unlikely]] return StateError::Unsupported;   // the packed AFBC-only formats
  const Optional<uint32_t> plane_bytes = texture_plane_bytes(view);
  if (!plane_bytes) [[unlikely]] return StateError::Overflow;
  if (planes_out.size() < *plane_bytes) [[unlikely]] return StateError::NoSpace;
  if (planes_address > ~uint64_t{0} - *plane_bytes) [[unlikely]] return StateError::Overflow;

  // The format word (a YUV view may override the Cr siting).
  Optional<uint32_t> word = view.cr_siting != 0xFF ? formats::yuv_word_with_siting(view.format, view.cr_siting) : formats::pixel_format_word(view.format);
  if (!word) [[unlikely]] return StateError::BadArguments;
  static constexpr uint8_t kIdentity[4] = {desc::Channel::kR, desc::Channel::kG, desc::Channel::kB, desc::Channel::kA};
  const Optional<uint32_t> swizzle = component_swizzle(view.storage ? kIdentity : view.swizzle);
  if (!swizzle) [[unlikely]] return StateError::BadArguments;

  uint32_t planes_written = 0;
  if (yuv) {
    if (view.image_levels != 1 || view.image_layers != 1 || view.first_level != 0 || view.first_layer != 0) [[unlikely]] {
      return StateError::BadArguments;
    }
    const StateError error = write_yuv_planes(planes_out, view, *yuv, &planes_written);
    if (error != StateError::None) [[unlikely]] return error;
  } else {
    if (view.base == 0 || (view.base & (kSurfaceAlign - 1)) != 0) [[unlikely]] return StateError::Misaligned;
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
    layout::ImageLayout laid_out;
    const layout::LayoutError error = layout::compute(image, laid_out);
    if (error == layout::LayoutError::Overflow) [[unlikely]] return StateError::Overflow;
    if (error == layout::LayoutError::Unsupported) [[unlikely]] return StateError::Unsupported;
    if (error != layout::LayoutError::None) [[unlikely]] return StateError::BadArguments;
    if (view.base > ~uint64_t{0} - laid_out.size) [[unlikely]] return StateError::Overflow;
    // Two passes: the first builds every plane aside and stops at the first refusal, the second writes them, so a refused view leaves the plane
    // memory as it was.
    for (uint32_t pass = 0; pass < 2; ++pass) {
      uint64_t offset = 0;
      for (uint32_t layer = view.first_layer; layer < view.first_layer + view.layer_count; ++layer) {
        for (uint32_t level = view.first_level; level < view.first_level + view.level_count; ++level) {
          const layout::LevelLayout& lv = laid_out.levels[level];
          const uint64_t address = view.base + uint64_t{layer} * laid_out.array_stride + lv.offset;
          Scratch<kPlaneBytes> record;
          const StateError plane_error = write_image_plane(record.view(), view, info, lv, address);
          if (plane_error != StateError::None) [[unlikely]] return plane_error;   // only in pass 0: pass 1 repeats accepted records
          if (pass == 1 && !record.commit(planes_out.subview(offset, kPlaneBytes))) [[unlikely]] return StateError::NoSpace;
          offset += kPlaneBytes;
        }
      }
      planes_written = static_cast<uint32_t>(offset / kPlaneBytes);
    }
  }

  // The descriptor's extent is the first viewed level's.
  const uint32_t levels = view.level_count;
  uint32_t array_size = view.dimension == TextureDimension::Cube ? view.layer_count / 6 : view.layer_count;
  if (yuv && yuv->planes >= 2) array_size *= 2;   // a multi-plane surface takes two plane entries
  const uint32_t min_lod = view.min_lod > view.first_level * kLodOne ? view.min_lod - view.first_level * kLodOne : 0;
  Scratch<kTextureBytes> s;
  bool ok = s.put(desc::Texture::kType, desc::DescriptorType::kTexture);
  ok &= s.put(desc::Texture::kDimension, dimension_value(view.dimension));
  ok &= s.put(desc::Texture::kFormat, *word);
  ok &= s.put(desc::Texture::kWidth, minify(view.width, view.first_level));
  ok &= s.put(desc::Texture::kHeight, minify(view.height, view.first_level));
  ok &= s.put(desc::Texture::kSwizzle, *swizzle);
  ok &= s.put(desc::Texture::kTexelInterleave, (view.modifier != layout::Modifier::Linear || info.kind == formats::Kind::Compressed) ? 1 : 0);
  ok &= s.put(desc::Texture::kLevels, levels);
  ok &= s.put(desc::Texture::kMinimumLevel, 0);
  ok &= s.put(desc::Texture::kMinimumLod, saturate_ulod(min_lod));
  ok &= s.put(desc::Texture::kMaximumLod, (levels - 1) * kLodOne);
  if (view.dimension == TextureDimension::D3) {
    ok &= s.put(desc::Texture::kDepth, minify(view.depth, view.first_level));
  } else {
    ok &= s.put(desc::Texture::kSampleCount, view.samples);
  }
  ok &= s.put(desc::Texture::kSurfaces, planes_address);
  ok &= s.put(desc::Texture::kArraySize, array_size);
  if (!ok) [[unlikely]] return StateError::BadArguments;
  if (!s.commit(texture_out)) [[unlikely]] return StateError::NoSpace;
  if (result) {
    result->planes = planes_written;
    result->plane_bytes = planes_written * kPlaneBytes;
  }
  return StateError::None;
}

StateError write_buffer_texture(ByteView texture_out, ByteView plane_out, uint64_t plane_address, const BufferTextureView& view) {
  if (texture_out.size() < kTextureBytes || plane_out.size() < desc::Buffer::kBytes) [[unlikely]] return StateError::NoSpace;
  if (plane_address == 0 || (plane_address & (kPlaneAlign - 1)) != 0) [[unlikely]] return StateError::Misaligned;
  const formats::FormatInfo& info = formats::info(view.format);
  const uint8_t binding = view.storage ? formats::kStorage : formats::kTexelBuffer;
  if (info.kind != formats::Kind::Plain || view.format == PixelFormat::kNONE || (info.bindings & binding) == 0 || info.block_bytes == 0)
      [[unlikely]] {
    return StateError::BadArguments;
  }
  if (view.elements == 0 || view.elements > kMaxTextureExtent || view.address == 0) [[unlikely]] return StateError::BadArguments;
  const uint64_t bytes = uint64_t{view.elements} * info.block_bytes;
  if (bytes > view.size || view.size > 0xFFFFFFFFull) [[unlikely]] return StateError::Overflow;
  static constexpr uint8_t kIdentity[4] = {desc::Channel::kR, desc::Channel::kG, desc::Channel::kB, desc::Channel::kA};
  const Optional<uint32_t> swizzle = component_swizzle(view.storage ? kIdentity : view.swizzle);
  if (!swizzle) [[unlikely]] return StateError::BadArguments;
  Scratch<desc::Buffer::kBytes> plane;
  bool ok = plane.put(desc::Buffer::kType, desc::DescriptorType::kBuffer);
  ok &= plane.put(desc::Buffer::kBufferType, desc::BufferType::kStructure);
  ok &= plane.put(desc::Buffer::kSize, bytes);
  ok &= plane.put(desc::Buffer::kAddress, view.address);
  ok &= plane.put(desc::Buffer::kStride, info.block_bytes);
  ok &= plane.put(desc::Buffer::kConversion, info.word);
  Scratch<kTextureBytes> s;
  ok &= s.put(desc::Texture::kType, desc::DescriptorType::kTexture);
  ok &= s.put(desc::Texture::kDimension, desc::TextureDimension::kN1d);
  ok &= s.put(desc::Texture::kFormat, info.word);
  ok &= s.put(desc::Texture::kWidth, view.elements);
  ok &= s.put(desc::Texture::kHeight, 1);
  ok &= s.put(desc::Texture::kSwizzle, *swizzle);
  ok &= s.put(desc::Texture::kLevels, 1);
  ok &= s.put(desc::Texture::kSampleCount, 1);
  ok &= s.put(desc::Texture::kSurfaces, plane_address);
  ok &= s.put(desc::Texture::kArraySize, 1);
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return (plane.commit(plane_out) && s.commit(texture_out)) ? StateError::None : StateError::NoSpace;
}

StateError write_null_descriptor(ByteView out) {
  if (out.size() < desc::NullDescriptor::kBytes) [[unlikely]] return StateError::NoSpace;
  out.first(desc::NullDescriptor::kBytes).fill(0);   // Type Null is 0; every other bit is zero
  return StateError::None;
}

// --- Samplers

Optional<uint32_t> mirror_compare_function(uint32_t api_function) {
  switch (api_function) {
    case desc::Func::kLess: return uint32_t{desc::Func::kGreater};
    case desc::Func::kGreater: return uint32_t{desc::Func::kLess};
    case desc::Func::kLequal: return uint32_t{desc::Func::kGequal};
    case desc::Func::kGequal: return uint32_t{desc::Func::kLequal};
    case desc::Func::kNever: case desc::Func::kEqual: case desc::Func::kNotEqual: case desc::Func::kAlways: return api_function;
    default: return {};
  }
}

namespace {
constexpr bool valid_wrap(uint32_t mode) {
  return mode == desc::WrapMode::kRepeat || mode == desc::WrapMode::kClampToEdge || mode == desc::WrapMode::kClampToBorder ||
         mode == desc::WrapMode::kMirroredRepeat || mode == desc::WrapMode::kMirroredClampToEdge || mode == desc::WrapMode::kMirroredClampToBorder;
}
}  // namespace

StateError write_sampler(ByteView out, const SamplerState& sampler) {
  if (out.size() < kSamplerBytes) [[unlikely]] return StateError::NoSpace;
  if (!valid_wrap(sampler.wrap_s) || !valid_wrap(sampler.wrap_t) || !valid_wrap(sampler.wrap_r)) [[unlikely]] return StateError::BadArguments;
  if (sampler.min_lod > sampler.max_lod || sampler.max_anisotropy == 0 || sampler.max_anisotropy > 16) [[unlikely]] {
    return StateError::BadArguments;
  }
  const Optional<uint32_t> compare = mirror_compare_function(sampler.compare ? sampler.compare_function : desc::Func::kNever);
  if (!compare) [[unlikely]] return StateError::BadArguments;
  const bool anisotropic = sampler.max_anisotropy > 1;
  const uint32_t mipmap = sampler.mip_filter == MipFilter::None      ? desc::MipmapMode::kNone
                          : sampler.mip_filter == MipFilter::Nearest ? desc::MipmapMode::kNearest
                          : anisotropic                              ? desc::MipmapMode::kPerformanceTrilinear
                                                                     : desc::MipmapMode::kTrilinear;
  const bool min_nearest = sampler.min_filter == Filter::Nearest, mag_nearest = sampler.mag_filter == Filter::Nearest;
  Scratch<kSamplerBytes> s;
  bool ok = s.put(desc::Sampler::kType, desc::DescriptorType::kSampler);
  ok &= s.put(desc::Sampler::kWrapModeS, sampler.wrap_s);
  ok &= s.put(desc::Sampler::kWrapModeT, sampler.wrap_t);
  ok &= s.put(desc::Sampler::kWrapModeR, sampler.wrap_r);
  // Both filters nearest: OpenCL floor semantics, so no round-to-nearest-even.
  ok &= s.put(desc::Sampler::kRoundToNearestEven, (min_nearest && mag_nearest) ? 0 : 1);
  ok &= s.put(desc::Sampler::kSRGBOverride, sampler.srgb_override ? 1 : 0);
  ok &= s.put(desc::Sampler::kSeamlessCubeMap, sampler.seamless_cube_map ? 1 : 0);
  ok &= s.put(desc::Sampler::kNormalizedCoordinates, sampler.normalized_coordinates ? 1 : 0);
  ok &= s.put(desc::Sampler::kClampIntegerArrayIndices, 1);
  ok &= s.put(desc::Sampler::kMinifyNearest, min_nearest ? 1 : 0);
  ok &= s.put(desc::Sampler::kMagnifyNearest, mag_nearest ? 1 : 0);
  ok &= s.put(desc::Sampler::kMipmapMode, mipmap);
  ok &= s.put(desc::Sampler::kMinimumLod, saturate_ulod(sampler.min_lod));
  ok &= s.put(desc::Sampler::kCompareFunction, *compare);
  ok &= s.put(desc::Sampler::kMaximumLod, saturate_ulod(sampler.max_lod));
  ok &= s.put(desc::Sampler::kLodBias, saturate_slod(sampler.lod_bias));
  ok &= s.put(desc::Sampler::kMaximumAnisotropy, sampler.max_anisotropy);
  ok &= s.put(desc::Sampler::kLodAlgorithm, anisotropic ? desc::LodAlgorithm::kAnisotropic : desc::LodAlgorithm::kIsotropic);
  ok &= s.put(desc::Sampler::kBorderColorR, sampler.border[0]);
  ok &= s.put(desc::Sampler::kBorderColorG, sampler.border[1]);
  ok &= s.put(desc::Sampler::kBorderColorB, sampler.border[2]);
  ok &= s.put(desc::Sampler::kBorderColorA, sampler.border[3]);
  if (!ok) [[unlikely]] return StateError::BadArguments;
  return s.commit(out) ? StateError::None : StateError::NoSpace;
}

}  // namespace hardware::mali_valhall_jm::state
