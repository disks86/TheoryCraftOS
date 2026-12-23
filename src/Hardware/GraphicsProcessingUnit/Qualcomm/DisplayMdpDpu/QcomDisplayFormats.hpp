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

// Scan-out and writeback pixel formats (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.6, 9.2, DisplayMdpDpu.Formats.md): the format table
// (generated), the SRC_FORMAT / UNPACK_PATTERN encodings, the surface layout of linear and UBWC buffers (plane addresses and
// strides), FETCH_CONFIG and the UBWC_STATIC_CTRL value per UBWC encoder version.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayFormatIds.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

enum class FetchType : uint8_t { Interleaved = 0, Planar = 1, PseudoPlanar = 2 };
enum class ChromaSampling : uint8_t { Full = 0, H2v1 = 1, H1v2 = 2, Yuv420 = 3 };
enum class FetchMode : uint8_t { Linear = 0, Tile = 1, Ubwc = 2 };
inline constexpr uint8_t kFormatUnpackTight = 1u << 0, kFormatUnpackAlignMsb = 1u << 1, kFormatDx = 1u << 2, kFormatYuv = 1u << 3,
                         kFormatCompressed = 1u << 4;

// One row of the Formats companion.
struct PixelFormat {
  FormatId id;
  FetchType fetch;
  ChromaSampling chroma;
  FetchMode mode;
  uint8_t planes;
  uint8_t bytes_per_pixel;   // plane 0
  bool alpha;
  uint8_t element[4];        // e0..e3: G/Y 0, B/Cb 1, R/Cr 2, A 3
  uint8_t bpc_g, bpc_b, bpc_r, bpc_a;
  uint8_t unpack_count;
  uint8_t flags;
  uint8_t tile_height;       // lines
  constexpr bool yuv() const { return (flags & kFormatYuv) != 0; }
  constexpr bool dx() const { return (flags & kFormatDx) != 0; }
  constexpr bool ubwc() const { return mode == FetchMode::Ubwc; }
};

// The format by id: the linear row, or the UBWC row when `ubwc` (null when the companion has no such row).
const PixelFormat* find_format(FormatId id, bool ubwc);

// Subsampling factors of a chroma code.
constexpr uint32_t chroma_h_sub(ChromaSampling c) { return (c == ChromaSampling::H2v1 || c == ChromaSampling::Yuv420) ? 2 : 1; }
constexpr uint32_t chroma_v_sub(ChromaSampling c) { return (c == ChromaSampling::H1v2 || c == ChromaSampling::Yuv420) ? 2 : 1; }

namespace src_format {
inline constexpr uint32_t kAlphaPresent = 1u << 8, kRot90 = 1u << 11, kDx = 1u << 14, kYuv = 1u << 15, kUnpackTight = 1u << 17,
                          kUnpackAlignMsb = 1u << 18, kSolidFill = 1u << 22;
}
// SRC_FORMAT (5.6) for a format; with `rotate90` the H2V1 and H1V2 chroma codes are swapped and ROT90 set.
uint32_t encode_src_format(const PixelFormat& format, bool rotate90);
constexpr uint32_t encode_unpack_pattern(const PixelFormat& format) {
  return uint32_t{format.element[3]} << 24 | uint32_t{format.element[2]} << 16 | uint32_t{format.element[1]} << 8 | format.element[0];
}

// FETCH_CONFIG for tiled and UBWC formats: 0x87 | (highest_bank_bit - 13) << 18.
constexpr uint32_t encode_fetch_config(uint32_t highest_bank_bit) { return 0x87u | ((highest_bank_bit - 13u) & 7u) << 18; }

// UBWC_STATIC_CTRL (5.6) for a UBWC format. `ubwc_version` is `major << 28 | minor << 16`.
// Versions above 6.0 use the downstream driver's rule for majors >= 5 (Linux has no value; see the status file).
[[nodiscard]] BlockError encode_ubwc_static_ctrl(const PixelFormat& format, uint32_t ubwc_version, uint32_t swizzle, uint32_t highest_bank_bit,
                                                 uint32_t* out);

// --- surface layout (9.2)
inline constexpr uint32_t kMaxSurfaceDimension = 0x3fff;
inline constexpr uint32_t kMaxPlanes = 4;

// What the buffer provides: for linear surfaces the plane addresses and pitches; for UBWC surfaces the base address only.
struct SurfaceBuffer {
  uint64_t address[kMaxPlanes];
  uint32_t pitch[kMaxPlanes];
};

// The SSPP's view: SRC0..SRC3 and the four pitches (YSTRIDE0 = pitch0 | pitch1 << 16, YSTRIDE1 = pitch2 | pitch3 << 16).
struct SurfaceLayout {
  uint32_t plane_address[kMaxPlanes];
  uint32_t pitch[kMaxPlanes];
  uint32_t plane_size[kMaxPlanes];   // UBWC: the 4096-aligned size of each plane; linear: 0 (from the buffer)
  uint64_t total_size;               // UBWC: bytes from the base address; linear: 0
  uint32_t ystride0() const { return pitch[0] | pitch[1] << 16; }
  uint32_t ystride1() const { return pitch[2] | pitch[3] << 16; }
};

// Checks the buffer against the format and lays it out. BadArgument for a size above 0x3fff, a YUV size that is not a multiple of the
// chroma subsampling, a pitch below the minimum or above 16 bits, or an address beyond 32 bits.
[[nodiscard]] BlockError layout_surface(const PixelFormat& format, uint32_t width, uint32_t height, const SurfaceBuffer& buffer, SurfaceLayout* out);

}  // namespace hardware::qcom_display
