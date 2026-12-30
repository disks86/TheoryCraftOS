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

// The unit's own helpers for the NVENC picture set-ups (NvTegraNvenc.cpp, NvTegraNvencHevc.cpp): a writer of generated fields that collects every
// failure, and the input surface filled from a frame. Not used outside the unit.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvdec.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_tegra {

// Writes fields of one structure inside `s`; `ok` stays true only while every write fits its field and the structure.
struct NvencFieldWriter {
  ByteView s;
  bool ok = true;
  void put(const NvTegraVideoField& field, uint32_t value) { ok &= video_put(s, field, value); }
  // A signed bit field: its two's complement low bits.
  void put_signed(const NvTegraVideoField& field, int32_t value) {
    const uint32_t width = field.width != 0 ? field.width : field.bytes * 8;
    const int64_t low = -(int64_t{1} << (width - 1)), high = (int64_t{1} << (width - 1)) - 1;
    if (value < low || value > high) [[unlikely]] {
      ok = false;
      return;
    }
    const uint32_t mask = width >= 32 ? ~0u : ((1u << width) - 1);
    put(field, static_cast<uint32_t>(value) & mask);
  }
  // Every byte of a byte-aligned field (an array or a nested structure).
  void fill(const NvTegraVideoField& field, uint8_t value) {
    ByteView bytes;
    if (field.width != 0 || !s.try_subview(field.offset, field.bytes, &bytes)) [[unlikely]] {
      ok = false;
      return;
    }
    bytes.fill(value);
  }
  // Byte `index` of a byte array field.
  void put_byte(const NvTegraVideoField& field, uint32_t index, uint8_t value) {
    ByteView bytes;
    if (field.width != 0 || index >= field.bytes || !s.try_subview(field.offset + index, 1, &bytes)) [[unlikely]] {
      ok = false;
      return;
    }
    bytes[0] = value;
  }
  // A nested structure (or array) as a writer of its own.
  NvencFieldWriter sub(const NvTegraVideoField& field) {
    NvencFieldWriter w;
    if (field.width != 0 || !s.try_subview(field.offset, field.bytes, &w.s)) [[unlikely]] {
      ok = false;
      w.ok = false;
    }
    return w;
  }
};

// Fills the pitch-linear NV12 surface `surface` (`layout`) from `frame` (Bgra8888 through `converted`, I420 or NV12 of `width` x `height`):
// the picture in the top left, its last column and row repeated out to `coded_width` x `coded_rows`. `*full_range` is the range the picture
// has (a converted Bgra8888 picture is full range). False when a plane is missing or too small, or the surface is.
[[nodiscard]] bool nvenc_fill_surface(const VideoFrame& frame, uint32_t width, uint32_t height, uint32_t coded_width, uint32_t coded_rows,
                                      const NvTegraNvdecSurface& layout, VideoFrameBuffer& converted, ByteView surface, bool* full_range);

// The constant QP of an I picture for EncoderConfig::quality (1 .. 100, clamped): 51 down to 10.
uint32_t nvenc_qp_for_quality(uint32_t quality);

}  // namespace hardware::nv_tegra
