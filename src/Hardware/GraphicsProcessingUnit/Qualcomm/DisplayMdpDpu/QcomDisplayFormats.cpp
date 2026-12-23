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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayFormatsData.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_display {

static_assert(encode_fetch_config(13) == dpu_reg::sspp::kDpuFetchConfigResetValue);

namespace {

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }
constexpr uint64_t div_up(uint64_t value, uint64_t divisor) { return (value + divisor - 1) / divisor; }
constexpr uint64_t kPlaneAlignment = 4096;
constexpr uint64_t kAddressLimit = uint64_t{1} << 32;

constexpr uint32_t ubwc_version(uint32_t major, uint32_t minor) { return (major << 28) | (minor << 16); }

// One UBWC plane pair: the pixel plane and its metadata plane.
struct UbwcPlane {
  uint64_t pitch, rows, meta_pitch, meta_rows;
};
constexpr uint64_t plane_bytes(uint64_t pitch, uint64_t rows) { return align_up(pitch * rows, kPlaneAlignment); }

}  // namespace

const PixelFormat* find_format(FormatId id, bool ubwc) {
  const ArrayView<const PixelFormat> table = ubwc ? ArrayView<const PixelFormat>(format_data::kUbwcFormats)
                                                  : ArrayView<const PixelFormat>(format_data::kLinearFormats);
  for (const PixelFormat& format : table)
    if (format.id == id) return &format;
  return nullptr;
}

uint32_t encode_src_format(const PixelFormat& f, bool rotate90) {
  uint32_t chroma = static_cast<uint32_t>(f.chroma);
  if (rotate90 && (f.chroma == ChromaSampling::H2v1 || f.chroma == ChromaSampling::H1v2)) chroma ^= 3u;   // H2V1 (1) <-> H1V2 (2)
  uint32_t value = (f.bpc_g & 3u) | (f.bpc_b & 3u) << 2 | (f.bpc_r & 3u) << 4 | (f.bpc_a & 3u) << 6;
  if (f.alpha && f.fetch == FetchType::Interleaved) value |= src_format::kAlphaPresent;
  value |= field(uint32_t{f.bytes_per_pixel} - 1, 9, 2);
  if (rotate90) value |= src_format::kRot90;
  value |= field(uint32_t{f.unpack_count} - 1, 12, 2);
  if (f.flags & kFormatDx) value |= src_format::kDx;
  if (f.flags & kFormatYuv) value |= src_format::kYuv;
  if (f.flags & kFormatUnpackTight) value |= src_format::kUnpackTight;
  if (f.flags & kFormatUnpackAlignMsb) value |= src_format::kUnpackAlignMsb;
  value |= field(static_cast<uint32_t>(f.fetch), 19, 2);
  value |= field(chroma, 23, 3);
  value |= field(static_cast<uint32_t>(f.mode), 30, 2);
  return value;
}

BlockError encode_ubwc_static_ctrl(const PixelFormat& f, uint32_t version, uint32_t swizzle, uint32_t highest_bank_bit, uint32_t* out) {
  *out = 0;
  if (!f.ubwc()) [[unlikely]] return BlockError::BadArgument;
  if (highest_bank_bit < 13 || highest_bank_bit > 13 + 7) [[unlikely]] return BlockError::BadArgument;
  const uint32_t hbb = (highest_bank_bit - 13) << 4;
  const bool rgb = !f.yuv();
  if (version == ubwc_version(1, 0)) {
    *out = (f.alpha ? 1u << 31 : 0) | (swizzle & 1u) | (1u << 8) | hbb;
  } else if (version == ubwc_version(2, 0)) {
    *out = (f.alpha ? 1u << 31 : 0) | (swizzle & 7u) | hbb;
  } else if (version >= ubwc_version(3, 0) && version < ubwc_version(4, 0)) {
    *out = (1u << 30) | (swizzle & 7u) | hbb;
  } else if (version >= ubwc_version(4, 0) && version < ubwc_version(5, 0)) {
    *out = rgb ? 1u << 30 : 0;
  } else if (version >= ubwc_version(5, 0) && version <= ubwc_version(6, 0)) {
    *out = rgb ? (1u << 30) | (f.dx() ? 0 : 1u << 31) : 0;
  } else if (version > ubwc_version(6, 0)) {
    *out = rgb ? 1u << 30 : 0;   // the downstream rule for majors >= 5, lossless
  } else [[unlikely]] {
    return BlockError::BadArgument;   // no UBWC (version 0) or a version between the documented ones
  }
  return BlockError::None;
}

BlockError layout_surface(const PixelFormat& f, uint32_t width, uint32_t height, const SurfaceBuffer& buffer, SurfaceLayout* out) {
  *out = SurfaceLayout{};
  if (width == 0 || height == 0 || width > kMaxSurfaceDimension || height > kMaxSurfaceDimension) [[unlikely]] return BlockError::BadArgument;
  const uint32_t h_sub = chroma_h_sub(f.chroma), v_sub = chroma_v_sub(f.chroma);
  if (f.yuv() && (width % h_sub != 0 || height % v_sub != 0)) [[unlikely]] return BlockError::BadArgument;

  if (f.mode == FetchMode::Linear) {
    uint64_t minimum[kMaxPlanes] = {};
    if (f.fetch == FetchType::Interleaved) {
      minimum[0] = uint64_t{width} * f.bytes_per_pixel;
    } else {
      // 9.2: pitch0 >= width * b; pitch1 >= pitch0 / h_sub (doubled for the interleaved CbCr plane); planar pitch2 = pitch1.
      const uint64_t b = f.dx() ? 2 : 1;
      minimum[0] = uint64_t{width} * b;
      minimum[1] = uint64_t{buffer.pitch[0]} / h_sub * (f.fetch == FetchType::PseudoPlanar ? 2 : 1);
      if (f.fetch == FetchType::Planar && buffer.pitch[2] != buffer.pitch[1]) [[unlikely]] return BlockError::BadArgument;
      minimum[2] = minimum[1];
    }
    for (uint32_t plane = 0; plane < f.planes && plane < kMaxPlanes; ++plane) {
      const uint32_t pitch = buffer.pitch[plane];
      if (pitch < minimum[plane] || pitch > 0xffff) [[unlikely]] return BlockError::BadArgument;
      if (buffer.address[plane] >= kAddressLimit) [[unlikely]] return BlockError::BadArgument;
      out->pitch[plane] = pitch;
      out->plane_address[plane] = static_cast<uint32_t>(buffer.address[plane]);
    }
    return BlockError::None;
  }
  if (f.mode != FetchMode::Ubwc) [[unlikely]] return BlockError::BadArgument;   // the companion has no tiled-only format

  const uint64_t base = buffer.address[0];
  uint64_t size[kMaxPlanes] = {};
  uint64_t pitch[kMaxPlanes] = {};
  if (!f.yuv()) {
    pitch[0] = align_up(uint64_t{width} * f.bytes_per_pixel, 256);
    size[0] = plane_bytes(pitch[0], align_up(height, 16));
    pitch[2] = align_up(div_up(width, 16), 64);
    size[2] = plane_bytes(pitch[2], align_up(div_up(height, 4), 16));
  } else {
    const uint64_t uv_width = (uint64_t{width} + 1) / 2, uv_height = (uint64_t{height} + 1) / 2;
    UbwcPlane y, uv;
    if (f.dx()) {   // P010 (loose): tiles 32x4
      const uint64_t stride = align_up(uint64_t{width} * 2, 256);
      y = {stride, align_up(height, 16), align_up(div_up(width, 32), 64), align_up(div_up(height, 4), 16)};
      uv = {stride, align_up(uv_height, 16), align_up(div_up(uv_width, 16), 64), align_up(div_up(uv_height, 4), 16)};
    } else {        // NV12: tiles 32x8
      const uint64_t stride = align_up(width, 128);
      y = {stride, align_up(height, 32), align_up(div_up(width, 32), 64), align_up(div_up(height, 8), 16)};
      uv = {stride, align_up(uv_height, 32), align_up(div_up(uv_width, 16), 64), align_up(div_up(uv_height, 8), 16)};
    }
    pitch[0] = y.pitch, size[0] = plane_bytes(y.pitch, y.rows);
    pitch[1] = uv.pitch, size[1] = plane_bytes(uv.pitch, uv.rows);
    pitch[2] = y.meta_pitch, size[2] = plane_bytes(y.meta_pitch, y.meta_rows);
    pitch[3] = uv.meta_pitch, size[3] = plane_bytes(uv.meta_pitch, uv.meta_rows);
  }
  for (uint64_t p : pitch)
    if (p > 0xffff) [[unlikely]] return BlockError::BadArgument;
  const uint64_t total = size[0] + size[1] + size[2] + size[3];
  if (base >= kAddressLimit || total > kAddressLimit - base) [[unlikely]] return BlockError::BadArgument;
  // Y/RGB metadata first, then the Y/RGB pixels, then (YUV) the UV metadata and the UV pixels.
  uint64_t address[kMaxPlanes] = {};
  address[2] = base;
  address[0] = base + size[2];
  if (f.yuv()) {
    address[3] = base + size[0] + size[2];
    address[1] = address[3] + size[3];
  }
  for (uint32_t i = 0; i < kMaxPlanes; ++i) {
    out->plane_address[i] = static_cast<uint32_t>(address[i]);
    out->pitch[i] = static_cast<uint32_t>(pitch[i]);
    out->plane_size[i] = static_cast<uint32_t>(size[i]);
  }
  out->total_size = total;
  return BlockError::None;
}

}  // namespace hardware::qcom_display
