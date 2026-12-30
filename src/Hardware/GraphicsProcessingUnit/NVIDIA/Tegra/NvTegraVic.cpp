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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVic.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVicTables.hpp"

namespace hardware::nv_tegra {

namespace {

namespace PF = vic5_enum::PIXELFORMAT;   // (one enumeration for every version: 2.3)

struct FormatInfo {
  uint16_t code;
  uint8_t bytes;
  bool rgb;
};
constexpr FormatInfo kFormats[kVicFormatCount] = {
    {PF::kT_A8, 1, false},       {PF::kT_L8, 1, false},       {PF::kT_R8, 1, false},       {PF::kT_A8B8G8R8, 4, true},
    {PF::kT_A8R8G8B8, 4, true},  {PF::kT_B8G8R8A8, 4, true},  {PF::kT_R8G8B8A8, 4, true},  {PF::kT_X8B8G8R8, 4, true},
    {PF::kT_X8R8G8B8, 4, true},  {PF::kT_B8G8R8X8, 4, true},  {PF::kT_R8G8B8X8, 4, true},
};
static_assert(PF::kT_L8 == 1 && PF::kT_R8 == 4 && PF::kT_A8R8G8B8 == 32 && PF::kT_R8G8B8A8 == 34, "the values of 2.3");

constexpr uint32_t kCacheWidth64Bx4 = 2;   // valid for pitch and block linear alike (2.3)
constexpr uint32_t kUnusedChroma = 16383;  // the chroma sizes of a single-plane surface (2.3)
constexpr uint32_t kSourceFraction = 16;   // source rectangles are 16.16 fixed point, inclusive
constexpr uint32_t kSoftClampHigh = 1023;
constexpr uint32_t kGobRows = 8;

uint64_t round_up(uint64_t value, uint64_t step) { return (value + step - 1) / step * step; }

// A field of a structure placed `base` bytes into the configuration.
constexpr NvTegraVideoField at(const NvTegraVideoField& field, uint32_t base) {
  return NvTegraVideoField{field.offset + base, field.bytes, field.shift, field.width};
}

// The largest value a field holds (its bit width, or its bytes).
constexpr uint32_t field_max(const NvTegraVideoField& field) {
  const uint32_t bits = field.width != 0 ? field.width : field.bytes * 8;
  return bits >= 32 ? ~0u : (1u << bits) - 1;
}

// A 0.16 colour component at the width of `field` (truncated, as the 8- and 10-bit fields of the programs take 255 and 1023 for 1.0).
constexpr uint32_t component(uint16_t value, const NvTegraVideoField& field) {
  const uint32_t bits = field.width != 0 ? field.width : field.bytes * 8;
  return bits >= 16 ? value : static_cast<uint32_t>(value) >> (16 - bits);
}

struct Writer {
  ByteView s;
  bool ok = true;
  void put(const NvTegraVideoField& field, uint32_t base, uint32_t value) { ok &= video_put(s, at(field, base), value); }
};

uint32_t right(const NvTegraVicRect& r) { return r.x + r.width - 1; }
uint32_t bottom(const NvTegraVicRect& r) { return r.y + r.height - 1; }
uint32_t kind(const NvTegraVicImage& image) { return image.layout == NvTegraVicLayout::BlockLinear ? 1u : 0u; }

bool inside(const NvTegraVicRect& r, const NvTegraVicImage& image) {
  if (r.width == 0 || r.height == 0) [[unlikely]] return false;
  return r.x < image.width && r.width <= image.width - r.x && r.y < image.height && r.height <= image.height - r.y;
}

bool image_ok(const NvTegraVicImage& image) {
  if (image.buffer.get() == nullptr || static_cast<uint32_t>(image.format) >= kVicFormatCount) [[unlikely]] return false;
  const Optional<NvTegraVicShape> shape = vic_shape(image.format, image.layout, image.block_height_log2, image.width, image.height);
  if (!shape) [[unlikely]] return false;
  // A shape may be wider than the one vic_shape() gives (a caller's own pitch), never narrower, and must fit the 14-bit stride field.
  if (image.shape.stride < shape->stride || image.shape.stride > kVicMaxSize || image.shape.rows < shape->rows) [[unlikely]] return false;
  if (image.shape.pitch != image.shape.stride * vic_format_bytes(image.format) || image.shape.pitch % kVicStrideAlignment != 0) [[unlikely]] return false;
  if (image.shape.bytes < uint64_t{image.shape.pitch} * image.shape.rows || image.buffer->size() < image.shape.bytes) [[unlikely]] return false;
  return true;
}

// --- VIC 4.0, 4.1 and 4.2 share their field names; their widths differ (alpha: 10 bits on 4.0, 8 from 4.1 on).
struct Vic4Map {
  uint32_t output_config, output_surface, slots, slot_stride, slot_surface;
  NvTegraVideoField background_a, background_r, background_g, background_b, flip_x, flip_y, target_l, target_r, target_t, target_b;
  NvTegraVideoField out_format, out_kind, out_block, out_w, out_h, out_luma_w, out_luma_h, out_chroma_w, out_chroma_h;
  NvTegraVideoField enable, current_field, planar_alpha, constant_alpha, soft_clamp_high, src_l, src_r, src_t, src_b, dst_l, dst_r, dst_t, dst_b;
  NvTegraVideoField s_format, s_kind, s_block, s_cache, s_w, s_h, s_luma_w, s_luma_h, s_chroma_w, s_chroma_h;
};
#define NV_TEGRA_VIC4_MAP(L)                                                                                                                      \
  Vic4Map {                                                                                                                                       \
    L::ConfigStruct::outputConfig.offset, L::ConfigStruct::outputSurfaceConfig.offset, L::ConfigStruct::slotStruct.offset,                       \
        L::ConfigStruct::slotStructStride, L::SlotStruct::slotSurfaceConfig.offset, L::OutputConfig::BackgroundAlpha, L::OutputConfig::BackgroundR, \
        L::OutputConfig::BackgroundG, L::OutputConfig::BackgroundB, L::OutputConfig::OutputFlipX, L::OutputConfig::OutputFlipY,                  \
        L::OutputConfig::TargetRectLeft, L::OutputConfig::TargetRectRight, L::OutputConfig::TargetRectTop, L::OutputConfig::TargetRectBottom,    \
        L::OutputSurfaceConfig::OutPixelFormat, L::OutputSurfaceConfig::OutBlkKind, L::OutputSurfaceConfig::OutBlkHeight,                        \
        L::OutputSurfaceConfig::OutSurfaceWidth, L::OutputSurfaceConfig::OutSurfaceHeight, L::OutputSurfaceConfig::OutLumaWidth,                 \
        L::OutputSurfaceConfig::OutLumaHeight, L::OutputSurfaceConfig::OutChromaWidth, L::OutputSurfaceConfig::OutChromaHeight,                  \
        L::SlotConfig::SlotEnable, L::SlotConfig::CurrentFieldEnable, L::SlotConfig::PlanarAlpha, L::SlotConfig::ConstantAlpha,                  \
        L::SlotConfig::SoftClampHigh, L::SlotConfig::SourceRectLeft, L::SlotConfig::SourceRectRight, L::SlotConfig::SourceRectTop,               \
        L::SlotConfig::SourceRectBottom, L::SlotConfig::DestRectLeft, L::SlotConfig::DestRectRight, L::SlotConfig::DestRectTop,                  \
        L::SlotConfig::DestRectBottom, L::SlotSurfaceConfig::SlotPixelFormat, L::SlotSurfaceConfig::SlotBlkKind,                                 \
        L::SlotSurfaceConfig::SlotBlkHeight, L::SlotSurfaceConfig::SlotCacheWidth, L::SlotSurfaceConfig::SlotSurfaceWidth,                       \
        L::SlotSurfaceConfig::SlotSurfaceHeight, L::SlotSurfaceConfig::SlotLumaWidth, L::SlotSurfaceConfig::SlotLumaHeight,                      \
        L::SlotSurfaceConfig::SlotChromaWidth, L::SlotSurfaceConfig::SlotChromaHeight                                                             \
  }
constexpr Vic4Map kVic40 = NV_TEGRA_VIC4_MAP(vic40_layout);
constexpr Vic4Map kVic41 = NV_TEGRA_VIC4_MAP(vic41_layout);
constexpr Vic4Map kVic42 = NV_TEGRA_VIC4_MAP(vic42_layout);
#undef NV_TEGRA_VIC4_MAP

// The source rectangle in 16.16 fixed point, inclusive (2.3).
void put_source(Writer& w, const NvTegraVicRect& r, const NvTegraVideoField& l, const NvTegraVideoField& rr, const NvTegraVideoField& t,
                const NvTegraVideoField& b, uint32_t base) {
  w.put(l, base, r.x << kSourceFraction);
  w.put(rr, base, right(r) << kSourceFraction);
  w.put(t, base, r.y << kSourceFraction);
  w.put(b, base, bottom(r) << kSourceFraction);
}

bool build_vic4(const Vic4Map& m, const NvTegraVicJob& job, ByteView s) {
  Writer w{s};
  const NvTegraVicImage& out = *job.output;
  w.put(m.background_a, m.output_config, component(job.background[0], m.background_a));
  w.put(m.background_r, m.output_config, component(job.background[1], m.background_r));
  w.put(m.background_g, m.output_config, component(job.background[2], m.background_g));
  w.put(m.background_b, m.output_config, component(job.background[3], m.background_b));
  w.put(m.flip_x, m.output_config, job.flip_x ? 1u : 0u);
  w.put(m.flip_y, m.output_config, job.flip_y ? 1u : 0u);
  w.put(m.target_l, m.output_config, job.target.x);
  w.put(m.target_r, m.output_config, right(job.target));
  w.put(m.target_t, m.output_config, job.target.y);
  w.put(m.target_b, m.output_config, bottom(job.target));
  w.put(m.out_format, m.output_surface, vic_format_code(out.format));
  w.put(m.out_kind, m.output_surface, kind(out));
  w.put(m.out_block, m.output_surface, out.block_height_log2);
  w.put(m.out_w, m.output_surface, out.width - 1);
  w.put(m.out_h, m.output_surface, out.height - 1);
  w.put(m.out_luma_w, m.output_surface, out.shape.stride - 1);
  w.put(m.out_luma_h, m.output_surface, out.height - 1);
  w.put(m.out_chroma_w, m.output_surface, kUnusedChroma);
  w.put(m.out_chroma_h, m.output_surface, kUnusedChroma);
  uint32_t slot = 0;
  for (const NvTegraVicLayer& layer : job.layers) {
    const uint32_t base = m.slots + slot * m.slot_stride, surface = base + m.slot_surface;
    const NvTegraVicImage& in = *layer.image;
    w.put(m.enable, base, 1);
    w.put(m.current_field, base, 1);
    w.put(m.planar_alpha, base, field_max(m.planar_alpha));   // opaque: 1023 on 4.0, 255 from 4.1 on
    w.put(m.constant_alpha, base, 1);
    w.put(m.soft_clamp_high, base, kSoftClampHigh);
    put_source(w, layer.source, m.src_l, m.src_r, m.src_t, m.src_b, base);
    w.put(m.dst_l, base, layer.dest.x);
    w.put(m.dst_r, base, right(layer.dest));
    w.put(m.dst_t, base, layer.dest.y);
    w.put(m.dst_b, base, bottom(layer.dest));
    w.put(m.s_format, surface, vic_format_code(in.format));
    w.put(m.s_kind, surface, kind(in));
    w.put(m.s_block, surface, in.block_height_log2);
    w.put(m.s_cache, surface, kCacheWidth64Bx4);
    w.put(m.s_w, surface, in.width - 1);
    w.put(m.s_h, surface, in.height - 1);
    w.put(m.s_luma_w, surface, in.shape.stride - 1);
    w.put(m.s_luma_h, surface, in.height - 1);
    w.put(m.s_chroma_w, surface, kUnusedChroma);
    w.put(m.s_chroma_h, surface, kUnusedChroma);
    ++slot;
  }
  return w.ok;
}

// VIC 3.0: the output in Blending0Struct (with the flips), the target in SurfaceList0Struct and FetchControl0Struct, slot 0 in surface 0 of the
// surface list with its colour conversion set to pass the colour through (the identity matrix 1023 on the diagonal, the clamp 0-1023) and its
// blending to draw it opaque (status file: the VIC 3.0 values the document does not give).
bool build_vic30(const NvTegraVicJob& job, ByteView s) {
  namespace L = vic30_layout;
  namespace C = L::ConfigStruct;
  namespace B = L::Blending0Struct;
  namespace E = vic5_enum;
  Writer w{s};
  const NvTegraVicImage& out = *job.output;
  const uint32_t list = C::surfaceList0Struct.offset, blend = C::blending0Struct.offset, fetch = C::fetchControl0Struct.offset;
  w.put(L::SurfaceList0Struct::TargetRectLeft, list, job.target.x);
  w.put(L::SurfaceList0Struct::TargetRectRight, list, right(job.target));
  w.put(L::SurfaceList0Struct::TargetRectTop, list, job.target.y);
  w.put(L::SurfaceList0Struct::TargetRectBottom, list, bottom(job.target));
  w.put(B::PixelFormat, blend, vic_format_code(out.format));
  w.put(B::BackgroundAlpha, blend, component(job.background[0], B::BackgroundAlpha));
  w.put(B::BackgroundR, blend, component(job.background[1], B::BackgroundR));
  w.put(B::BackgroundG, blend, component(job.background[2], B::BackgroundG));
  w.put(B::BackgroundB, blend, component(job.background[3], B::BackgroundB));
  w.put(B::LumaWidth, blend, out.shape.stride - 1);
  w.put(B::LumaHeight, blend, out.height - 1);
  w.put(B::ChromaWidth, blend, kUnusedChroma);
  w.put(B::ChromaHeight, blend, kUnusedChroma);
  w.put(B::TargetRectLeft, blend, job.target.x);
  w.put(B::TargetRectRight, blend, right(job.target));
  w.put(B::TargetRectTop, blend, job.target.y);
  w.put(B::TargetRectBottom, blend, bottom(job.target));
  w.put(B::SurfaceWidth, blend, out.width - 1);
  w.put(B::SurfaceHeight, blend, out.height - 1);
  w.put(B::BlkKind, blend, kind(out));
  w.put(B::BlkHeight, blend, out.block_height_log2);
  w.put(B::OutputFlipX, blend, job.flip_x ? 1u : 0u);
  w.put(B::OutputFlipY, blend, job.flip_y ? 1u : 0u);
  w.put(L::FetchControl0Struct::TargetRectLeft, fetch, job.target.x);
  w.put(L::FetchControl0Struct::TargetRectRight, fetch, right(job.target));
  w.put(L::FetchControl0Struct::TargetRectTop, fetch, job.target.y);
  w.put(L::FetchControl0Struct::TargetRectBottom, fetch, bottom(job.target));
  if (job.layers.size() == 0) return w.ok;
  w.put(L::FetchControl0Struct::Enable0, fetch, 1);      // (2.3: the VIC 3.0 tests)
  w.put(L::FetchControl0Struct::Iir0, fetch, 0x300);
  const NvTegraVicLayer& layer = job.layers[0];
  const NvTegraVicImage& in = *layer.image;
  namespace S = L::SurfaceListSurfaceStruct;
  const uint32_t surface = C::surfaceListSurfaceStruct.offset;
  w.put(L::SurfaceCache0Struct::PixelFormat0, C::surfaceCache0Struct.offset, vic_format_code(in.format));
  w.put(S::Enable, surface, 1);
  w.put(S::FrameFormat, surface, vic5_enum::DXVAHD_FRAME_FORMAT::kDXVAHD_FRAME_FORMAT_PROGRESSIVE);
  w.put(S::PixelFormat, surface, vic_format_code(in.format));
  w.put(S::SurfaceWidth, surface, in.width - 1);
  w.put(S::SurfaceHeight, surface, in.height - 1);
  w.put(S::LumaWidth, surface, in.shape.stride - 1);
  w.put(S::LumaHeight, surface, in.height - 1);
  w.put(S::ChromaWidth, surface, kUnusedChroma);
  w.put(S::ChromaHeight, surface, kUnusedChroma);
  w.put(S::CacheWidth, surface, kCacheWidth64Bx4);
  w.put(S::BlkKind, surface, kind(in));
  w.put(S::BlkHeight, surface, in.block_height_log2);
  w.put(S::DestRectLeft, surface, layer.dest.x);
  w.put(S::DestRectRight, surface, right(layer.dest));
  w.put(S::DestRectTop, surface, layer.dest.y);
  w.put(S::DestRectBottom, surface, bottom(layer.dest));
  put_source(w, layer.source, S::SourceRectLeft, S::SourceRectRight, S::SourceRectTop, S::SourceRectBottom, surface);
  const uint32_t luma_alpha = C::colorConversionLumaAlphaStruct.offset, matrix = C::colorConversionMatrixStruct.offset,
                 clamp = C::colorConversionClampStruct.offset, surface_blend = C::blendingSurfaceStruct.offset;
  w.put(L::ColorConversionLumaAlphaStruct::PlanarAlpha, luma_alpha, field_max(L::ColorConversionLumaAlphaStruct::PlanarAlpha));
  w.put(L::ColorConversionMatrixStruct::c00, matrix, 1023);
  w.put(L::ColorConversionMatrixStruct::c11, matrix, 1023);
  w.put(L::ColorConversionMatrixStruct::c22, matrix, 1023);
  w.put(L::ColorConversionClampStruct::low, clamp, 0);
  w.put(L::ColorConversionClampStruct::high, clamp, 1023);
  namespace BS = L::BlendingSurfaceStruct;
  w.put(BS::AlphaK1, surface_blend, field_max(BS::AlphaK1));
  w.put(BS::SrcFactCMatchSelect, surface_blend, E::BLEND_SRCFACTC::kBLEND_SRCFACTC_K1);
  w.put(BS::SrcFactAMatchSelect, surface_blend, E::BLEND_SRCFACTA::kBLEND_SRCFACTA_K1);
  w.put(BS::DstFactCMatchSelect, surface_blend, E::BLEND_DSTFACTC::kBLEND_DSTFACTC_NEG_K1_TIMES_SRC);
  w.put(BS::DstFactAMatchSelect, surface_blend, E::BLEND_DSTFACTA::kBLEND_DSTFACTA_NEG_K1_TIMES_SRC);
  return w.ok;
}

// VIC 5.x: only OutConfig, as uapi-test's clear (2.3), with the flips and the block kind of the output.
bool build_vic5(const NvTegraVicJob& job, ByteView s) {
  namespace O = vic5_layout::OutConfig;
  const uint32_t base = vic5_layout::CompositorConfigStruct::outConfig.offset;
  Writer w{s};
  const NvTegraVicImage& out = *job.output;
  w.put(O::OutGInputU16, base, 1);
  w.put(O::OutFlipX, base, job.flip_x ? 1u : 0u);
  w.put(O::OutFlipY, base, job.flip_y ? 1u : 0u);
  w.put(O::OutPixelFormat, base, vic_format_code(out.format));
  w.put(O::OutBlkKind, base, kind(out));
  w.put(O::OutBlkHeight, base, out.block_height_log2);
  w.put(O::TargetRectLeft, base, job.target.x);
  w.put(O::TargetRectRight, base, right(job.target));
  w.put(O::TargetRectTop, base, job.target.y);
  w.put(O::TargetRectBottom, base, bottom(job.target));
  w.put(O::OutImgWidth, base, out.width - 1);
  w.put(O::OutImgHeight, base, out.height - 1);
  w.put(O::OutLumaSfcWPad, base, out.shape.stride - 1);
  w.put(O::OutLumaSfcHPad, base, out.height - 1);
  w.put(O::OutChromaSfcWPad, base, kUnusedChroma);
  w.put(O::OutChromaSfcHPad, base, kUnusedChroma);
  w.put(O::BackgroundA, base, job.background[0]);
  w.put(O::BackgroundR, base, job.background[1]);
  w.put(O::BackgroundG, base, job.background[2]);
  w.put(O::BackgroundB, base, job.background[3]);
  return w.ok;
}

}  // namespace

Optional<NvTegraVicVersion> vic_version(NvTegraSoc soc) {
  switch (soc) {
    case NvTegraSoc::Tegra124:
    case NvTegraSoc::Tegra132: return NvTegraVicVersion::Vic30;
    case NvTegraSoc::Tegra210: return NvTegraVicVersion::Vic40;
    case NvTegraSoc::Tegra186: return NvTegraVicVersion::Vic41;
    case NvTegraSoc::Tegra194:
    case NvTegraSoc::Tegra234: return NvTegraVicVersion::Vic42;
    case NvTegraSoc::Tegra264: return NvTegraVicVersion::Vic5;
    default: return {};
  }
}

const char* vic_version_name(NvTegraVicVersion version) {
  constexpr const char* kNames[] = {"3.0", "4.0", "4.1", "4.2", "5.x"};
  const uint32_t i = static_cast<uint32_t>(version);
  return i < 5 ? kNames[i] : "?";
}

uint32_t vic_config_bytes(NvTegraVicVersion version) {
  switch (version) {
    case NvTegraVicVersion::Vic30: return vic30_layout::ConfigStruct::kSize;
    case NvTegraVicVersion::Vic40: return vic40_layout::ConfigStruct::kSize;
    case NvTegraVicVersion::Vic41: return vic41_layout::ConfigStruct::kSize;
    case NvTegraVicVersion::Vic42: return vic42_layout::ConfigStruct::kSize;
    case NvTegraVicVersion::Vic5: return vic5_layout::CompositorConfigStruct::kSize;
  }
  return 0;
}

uint32_t vic_max_layers(NvTegraVicVersion version) {
  switch (version) {
    case NvTegraVicVersion::Vic30:
    case NvTegraVicVersion::Vic40: return 1;
    case NvTegraVicVersion::Vic41:
    case NvTegraVicVersion::Vic42: return 8;
    case NvTegraVicVersion::Vic5: return 0;
  }
  return 0;
}

uint32_t vic_format_code(NvTegraVicFormat format) {
  const uint32_t i = static_cast<uint32_t>(format);
  return i < kVicFormatCount ? kFormats[i].code : 0;
}
uint32_t vic_format_bytes(NvTegraVicFormat format) {
  const uint32_t i = static_cast<uint32_t>(format);
  return i < kVicFormatCount ? kFormats[i].bytes : 0;
}
bool vic_format_rgb(NvTegraVicFormat format) {
  const uint32_t i = static_cast<uint32_t>(format);
  return i < kVicFormatCount && kFormats[i].rgb;
}

Optional<NvTegraVicShape> vic_shape(NvTegraVicFormat format, NvTegraVicLayout layout, uint32_t block_height_log2, uint32_t width, uint32_t height) {
  const uint32_t bytes = vic_format_bytes(format);
  if (bytes == 0 || width == 0 || height == 0 || width > kVicMaxSize || height > kVicMaxSize) [[unlikely]] return {};
  if (block_height_log2 > kVicMaxBlockHeightLog2 || (layout == NvTegraVicLayout::Pitch && block_height_log2 != 0)) [[unlikely]] return {};
  NvTegraVicShape s;
  s.stride = static_cast<uint32_t>(round_up(width, kVicStrideAlignment));   // (a multiple of 256 pixels: also of the 64-byte GOB width)
  s.pitch = s.stride * bytes;
  s.rows = layout == NvTegraVicLayout::BlockLinear ? static_cast<uint32_t>(round_up(height, kGobRows << block_height_log2)) : height;
  s.bytes = uint64_t{s.pitch} * s.rows;
  return s;
}

const char* vic_check_name(NvTegraVicCheck check) {
  switch (check) {
    case NvTegraVicCheck::Ok: return "ok";
    case NvTegraVicCheck::NoOutput: return "no output";
    case NvTegraVicCheck::BadImage: return "image description";
    case NvTegraVicCheck::BadTarget: return "target rectangle";
    case NvTegraVicCheck::TooManyLayers: return "too many layers";
    case NvTegraVicCheck::BadLayer: return "layer image";
    case NvTegraVicCheck::BadRect: return "layer rectangle";
    case NvTegraVicCheck::FormatMix: return "layer format";
    case NvTegraVicCheck::LayersUnsupported: return "layers on VIC 5.x";
  }
  return "?";
}

NvTegraVicCheck vic_check(NvTegraVicVersion version, const NvTegraVicJob& job) {
  if (job.output == nullptr) [[unlikely]] return NvTegraVicCheck::NoOutput;
  const NvTegraVicImage& out = *job.output;
  if (!image_ok(out)) [[unlikely]] return NvTegraVicCheck::BadImage;
  if (!inside(job.target, out)) [[unlikely]] return NvTegraVicCheck::BadTarget;
  if (version == NvTegraVicVersion::Vic5 && job.layers.size() != 0) [[unlikely]] return NvTegraVicCheck::LayersUnsupported;
  if (job.layers.size() > vic_max_layers(version)) [[unlikely]] return NvTegraVicCheck::TooManyLayers;
  for (const NvTegraVicLayer& layer : job.layers) {
    if (layer.image == nullptr || !image_ok(*layer.image)) [[unlikely]] return NvTegraVicCheck::BadLayer;
    if (!inside(layer.source, *layer.image) || !inside(layer.dest, out)) [[unlikely]] return NvTegraVicCheck::BadRect;
    // RGB on RGB (the engine converts between the orders); an 8-bit format only onto itself.
    const bool rgb = vic_format_rgb(layer.image->format);
    const bool drawable = rgb ? vic_format_rgb(out.format) : layer.image->format == out.format;
    if (!drawable) [[unlikely]] return NvTegraVicCheck::FormatMix;
  }
  return NvTegraVicCheck::Ok;
}

bool vic_build_config(NvTegraVicVersion version, const NvTegraVicJob& job, ByteView out) {
  const uint32_t size = vic_config_bytes(version);
  if (size == 0 || out.size() < size || vic_check(version, job) != NvTegraVicCheck::Ok) [[unlikely]] return false;
  const ByteView s = out.first(size);
  s.fill(0);
  switch (version) {
    case NvTegraVicVersion::Vic30: return build_vic30(job, s);
    case NvTegraVicVersion::Vic40: return build_vic4(kVic40, job, s);
    case NvTegraVicVersion::Vic41: return build_vic4(kVic41, job, s);
    case NvTegraVicVersion::Vic42: return build_vic4(kVic42, job, s);
    case NvTegraVicVersion::Vic5: return build_vic5(job, s);
  }
  return false;
}

uint32_t vic_methods(NvTegraVicVersion version, uint64_t config, uint64_t output, ArrayView<const uint64_t> inputs, ArrayView<NvTegraNvdecMethod> out) {
  namespace M = vic_method;
  const Optional<uint32_t> config_address = nvdec_address(config), output_address = nvdec_address(output);
  if (!config_address || !output_address) [[unlikely]] return 0;
  if (inputs.size() > vic_max_layers(version) || out.size() < 4 + inputs.size()) [[unlikely]] return 0;
  const bool v30 = version == NvTegraVicVersion::Vic30, v5 = version == NvTegraVicVersion::Vic5;
  uint32_t n = 0;
  // 2.3 steps 1-3 and 6: the application, the control parameters (the structure's size in 16-byte units, 0 on 5.x), the structure, the output.
  out[n++] = NvTegraNvdecMethod{M::kSetApplicationId, v5 ? 0u : 1u};
  out[n++] = NvTegraNvdecMethod{v30 ? M::kVic30ControlParams : M::kVic4ControlParams, v5 ? 0u : (vic_config_bytes(version) / 16) << 16};
  out[n++] = NvTegraNvdecMethod{v30 ? M::kVic30ConfigStruct : M::kVic4ConfigStruct, *config_address};
  out[n++] = NvTegraNvdecMethod{v30 ? M::kVic30OutputLuma : M::kVic4OutputLuma, *output_address};
  // Step 7: surface 0 (the picture) of each slot; single-plane formats have no chroma planes to name.
  uint32_t slot = 0;
  for (const uint64_t input : inputs) {
    const Optional<uint32_t> a = nvdec_address(input);
    if (!a) [[unlikely]] return 0;
    const bool v4x = version == NvTegraVicVersion::Vic41 || version == NvTegraVicVersion::Vic42;
    out[n++] = NvTegraNvdecMethod{v4x ? M::vic41_surface(slot, 0, 0) : M::kSlot0Luma, *a};
    ++slot;
  }
  return n;
}

// --- the engine

bool NvTegraVic::start(const NvTegraNvdecLink::Config& config) {
  shutdown();
  if (config.host1x == nullptr || config.allocator == nullptr || config.host1x->soc() == nullptr || config.client.host1x_class != host1x_class::kVic ||
      (config.client.shared_domain && config.shared == nullptr)) [[unlikely]] {
    return false;
  }
  const Optional<NvTegraVicVersion> version = vic_version(config.host1x->soc()->soc);
  if (!version) [[unlikely]] return false;
  NvTegraNvdecLink::Config c = config;
  c.setup_bytes = vic_config_bytes(*version);
  c.status_method = *version == NvTegraVicVersion::Vic5 ? vic5_method::kSetStatusOffset : 0;   // (4.x has no status structure)
  link_ = SharedPointer<NvTegraNvdecLink>::make(*config.allocator, c);
  if (!link_) [[unlikely]] return false;
  version_ = *version;
  return true;
}

void NvTegraVic::shutdown() {
  if (link_) link_->shut_down();
  link_ = SharedPointer<NvTegraNvdecLink>();
}

// --- a session

namespace {

NvTegraVicSession::Error from_session(NvTegraNvdecSession::Error e) {
  using S = NvTegraNvdecSession::Error;
  using V = NvTegraVicSession::Error;
  switch (e) {
    case S::None: return V::None;
    case S::Closed: return V::Closed;
    case S::TooMany: return V::TooMany;
    case S::Power: return V::Power;
    case S::NoChannel: return V::NoChannel;
    case S::NoSyncpoint: return V::NoSyncpoint;
    case S::OutOfMemory: return V::OutOfMemory;
    case S::BadAddress: return V::BadAddress;
    case S::Submit: return V::Submit;
    case S::Timeout: return V::Timeout;
  }
  return V::Submit;
}

}  // namespace

const char* vic_session_error_name(NvTegraVicSession::Error error) {
  using E = NvTegraVicSession::Error;
  switch (error) {
    case E::None: return "none";
    case E::Closed: return "closed";
    case E::Invalid: return "invalid job";
    case E::Unsupported: return "unsupported";
    case E::TooMany: return "too many sessions";
    case E::Power: return "engine power";
    case E::NoChannel: return "no channel";
    case E::NoSyncpoint: return "no syncpoint";
    case E::OutOfMemory: return "out of memory";
    case E::BadAddress: return "buffer address";
    case E::Submit: return "submit";
    case E::Timeout: return "timeout";
    case E::Engine: return "engine error";
  }
  return "?";
}

NvTegraVicSession::Error NvTegraVicSession::open() { return from_session(session_.open()); }

UniquePointer<NvTegraVicImage> NvTegraVicSession::create_image(NvTegraVicFormat format, NvTegraVicLayout layout, uint32_t block_height_log2,
                                                               uint32_t width, uint32_t height) {
  UniquePointer<NvTegraVicImage> image;
  const Optional<NvTegraVicShape> shape = vic_shape(format, layout, block_height_log2, width, height);
  if (!shape) [[unlikely]] return image;
  UniquePointer<NvTegraBuffer> buffer;
  {
    NvTegraNvdecSession::Use use(session_);
    if (!use.ok()) [[unlikely]] return image;
    buffer = session_.allocate(shape->bytes);
  }
  if (!buffer) [[unlikely]] return image;
  allocators::IAllocator* allocator = session_.link_allocator();
  if (allocator == nullptr) [[unlikely]] return image;
  image = UniquePointer<NvTegraVicImage>::make(*allocator);
  if (!image) [[unlikely]] return image;
  image->format = format;
  image->layout = layout;
  image->block_height_log2 = block_height_log2;
  image->width = width;
  image->height = height;
  image->shape = *shape;
  image->buffer = util::move(buffer);
  return image;
}

NvTegraVicSession::Error NvTegraVicSession::compose(const NvTegraVicJob& job) {
  engine_error_ = 0;
  check_ = vic_check(version_, job);
  if (check_ == NvTegraVicCheck::LayersUnsupported || check_ == NvTegraVicCheck::FormatMix) [[unlikely]] return Error::Unsupported;
  if (check_ != NvTegraVicCheck::Ok) [[unlikely]] return Error::Invalid;
  NvTegraNvdecSession::Use use(session_);
  if (!use.ok()) [[unlikely]] return Error::Closed;
  if (!vic_build_config(version_, job, session_.picture_setup())) [[unlikely]] return Error::Invalid;
  const NvTegraBuffer* setup = session_.setup_buffer();
  uint64_t inputs[8] = {};
  NvTegraBuffer* buffers[9] = {};
  uint32_t count = 0;
  buffers[count++] = job.output->buffer.get();
  for (const NvTegraVicLayer& layer : job.layers) {
    inputs[count - 1] = session_.address(*layer.image->buffer);
    buffers[count++] = layer.image->buffer.get();
  }
  NvTegraNvdecMethod methods[kVicMaxMethods];
  const uint32_t n = vic_methods(version_, session_.address(*setup), session_.address(*job.output->buffer), ArrayView<const uint64_t>(inputs, count - 1),
                                 ArrayView<NvTegraNvdecMethod>(methods, kVicMaxMethods));
  if (n == 0) [[unlikely]] return Error::BadAddress;
  NvTegraNvdecStatus ignored;
  const Error e = from_session(session_.run(ArrayView<const NvTegraNvdecMethod>(methods, n), ArrayView<NvTegraBuffer* const>(buffers, count), &ignored));
  if (e != Error::None) [[unlikely]] return e;
  if (version_ == NvTegraVicVersion::Vic5) {
    const NvTegraBuffer* status = session_.status_buffer();
    const Optional<uint32_t> error = status != nullptr ? video_get(status->view(), vic5_layout::vic_status_s::error_status) : Optional<uint32_t>();
    if (!error) [[unlikely]] return Error::OutOfMemory;
    engine_error_ = *error;
    if (*error != 0) [[unlikely]] return Error::Engine;
  }
  return Error::None;
}

}  // namespace hardware::nv_tegra
