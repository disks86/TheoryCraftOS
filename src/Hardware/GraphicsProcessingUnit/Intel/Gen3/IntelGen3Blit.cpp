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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Blit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Commands.hpp"

namespace hardware::intel_gen3 {

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint32_t kCoordinateLimit = 0xFFFF;   // 10.4: XY coordinates are 16-bit
constexpr uint32_t kMaxTiledPitch = 8192;       // 9.3

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

// 32 bpp: header bits 21 (write alpha) and 20 (write RGB) (10.4).
constexpr uint32_t write_bits(BlitDepth depth) { return depth == BlitDepth::Bpp32 ? mi::kBltWriteRgba : 0u; }

constexpr uint32_t color_of(BlitDepth depth, uint32_t color) {
  return depth == BlitDepth::Bpp8 ? (color & 0xFFu) : depth == BlitDepth::Bpp32 ? color : (color & 0xFFFFu);
}

// Whether `rows` rows of `row_bytes` bytes starting `x_bytes` into row `y` stay inside the surface's rows and its bound bytes.
bool inside(const BlitSurface& s, uint64_t x_bytes, uint64_t y, uint64_t row_bytes, uint64_t rows) {
  if (rows == 0 || row_bytes == 0) [[unlikely]] return false;
  if (x_bytes > s.pitch || row_bytes > s.pitch - x_bytes) [[unlikely]] return false;   // a row must not run into the next one
  const uint64_t last_row = y + rows - 1;
  // (last_row * pitch + x_bytes + row_bytes) <= bytes, without overflow: pitch <= 0xFFFF and rows <= 0x1FFFF keep it below 2^34.
  return last_row * s.pitch + x_bytes + row_bytes <= s.bytes;
}

bool rect_ok(const BlitRect& r) { return r.x1 < r.x2 && r.y1 < r.y2 && r.x2 <= kCoordinateLimit && r.y2 <= kCoordinateLimit; }

}  // namespace

Status blit_check_surface(const Chip& chip, const BlitSurface& s) {
  if (s.bytes == 0 || s.address >= k4G || s.bytes > k4G - s.address) [[unlikely]] return Status::BadArgument;
  if (s.pitch == 0 || s.pitch > 0xFFFFu) [[unlikely]] return Status::BadArgument;
  if (s.tiling != Tiling::None) {
    if (!s.fenced) [[unlikely]] return Status::BadArgument;   // 10.4: the blitter detiles only through a fence
    const uint32_t tile_width = tile_shape(chip, s.tiling).width;
    if (!power_of_two(s.pitch) || s.pitch > kMaxTiledPitch || s.pitch % tile_width != 0) [[unlikely]] return Status::BadArgument;
  }
  return Status::Ok;
}

Status emit_xy_color_blt(const Chip& chip, intel_mem::IntelMemCommandWriter& w, const BlitSurface& dst, const BlitRect& r, uint32_t color, uint8_t rop) {
  const Status checked = blit_check_surface(chip, dst);
  if (checked != Status::Ok) [[unlikely]] return checked;
  const uint32_t cpp = blit_bytes_per_pixel(dst.depth);
  if (!rect_ok(r) || !inside(dst, uint64_t{r.x1} * cpp, r.y1, uint64_t{r.x2 - r.x1} * cpp, r.y2 - r.y1)) [[unlikely]] return Status::BadArgument;
  if (!w.room(kXyColorBltDwords)) [[unlikely]] return Status::NoSpace;
  const uint32_t dwords[kXyColorBltDwords] = {
      mesa::kXyColorBltCmd | write_bits(dst.depth), blit_br13(dst.pitch, rop, dst.depth), (r.y1 << 16) | r.x1, (r.y2 << 16) | r.x2,
      static_cast<uint32_t>(dst.address), color_of(dst.depth, color)};
  return w.emit(ArrayView<const uint32_t>(dwords, kXyColorBltDwords)) ? Status::Ok : Status::NoSpace;
}

Status emit_xy_src_copy_blt(const Chip& chip, intel_mem::IntelMemCommandWriter& w, const BlitSurface& dst, const BlitRect& r, const BlitSurface& src,
                            uint32_t src_x, uint32_t src_y, uint8_t rop) {
  Status checked = blit_check_surface(chip, dst);
  if (checked != Status::Ok) [[unlikely]] return checked;
  checked = blit_check_surface(chip, src);
  if (checked != Status::Ok) [[unlikely]] return checked;
  if (src.depth != dst.depth || !rect_ok(r)) [[unlikely]] return Status::BadArgument;
  const uint32_t cpp = blit_bytes_per_pixel(dst.depth), width = r.x2 - r.x1, height = r.y2 - r.y1;
  if (src_x > kCoordinateLimit - width || src_y > kCoordinateLimit - height) [[unlikely]] return Status::BadArgument;
  if (!inside(dst, uint64_t{r.x1} * cpp, r.y1, uint64_t{width} * cpp, height)) [[unlikely]] return Status::BadArgument;
  if (!inside(src, uint64_t{src_x} * cpp, src_y, uint64_t{width} * cpp, height)) [[unlikely]] return Status::BadArgument;
  if (!w.room(kXySrcCopyBltDwords)) [[unlikely]] return Status::NoSpace;
  const uint32_t dwords[kXySrcCopyBltDwords] = {mesa::kXySrcCopyBltCmd | write_bits(dst.depth),
                                                blit_br13(dst.pitch, rop, dst.depth),
                                                (r.y1 << 16) | r.x1,
                                                (r.y2 << 16) | r.x2,
                                                static_cast<uint32_t>(dst.address),
                                                (src_y << 16) | src_x,
                                                src.pitch,
                                                static_cast<uint32_t>(src.address)};
  return w.emit(ArrayView<const uint32_t>(dwords, kXySrcCopyBltDwords)) ? Status::Ok : Status::NoSpace;
}

Status emit_color_blt(const Chip& chip, intel_mem::IntelMemCommandWriter& w, const BlitSurface& dst, uint32_t width_bytes, uint32_t height,
                      uint32_t color, uint8_t rop) {
  const Status checked = blit_check_surface(chip, dst);
  if (checked != Status::Ok) [[unlikely]] return checked;
  if (width_bytes == 0 || height == 0 || width_bytes > 0xFFFFu || height > 0xFFFFu) [[unlikely]] return Status::BadArgument;
  if (width_bytes % blit_bytes_per_pixel(dst.depth) != 0 || !inside(dst, 0, 0, width_bytes, height)) [[unlikely]] return Status::BadArgument;
  if (!w.room(kColorBltDwords)) [[unlikely]] return Status::NoSpace;
  const uint32_t dwords[kColorBltDwords] = {mi::kColorBltCmd | write_bits(dst.depth), blit_br13(dst.pitch, rop, dst.depth),
                                            (height << 16) | width_bytes, static_cast<uint32_t>(dst.address), color_of(dst.depth, color)};
  return w.emit(ArrayView<const uint32_t>(dwords, kColorBltDwords)) ? Status::Ok : Status::NoSpace;
}

Status emit_src_copy_blt(const Chip& chip, intel_mem::IntelMemCommandWriter& w, const BlitSurface& dst, uint32_t width_bytes, uint32_t height,
                         const BlitSurface& src, uint8_t rop) {
  Status checked = blit_check_surface(chip, dst);
  if (checked != Status::Ok) [[unlikely]] return checked;
  checked = blit_check_surface(chip, src);
  if (checked != Status::Ok) [[unlikely]] return checked;
  if (src.depth != dst.depth || width_bytes == 0 || height == 0 || width_bytes > 0xFFFFu || height > 0xFFFFu) [[unlikely]] return Status::BadArgument;
  if (width_bytes % blit_bytes_per_pixel(dst.depth) != 0) [[unlikely]] return Status::BadArgument;
  if (!inside(dst, 0, 0, width_bytes, height) || !inside(src, 0, 0, width_bytes, height)) [[unlikely]] return Status::BadArgument;
  if (!w.room(kSrcCopyBltDwords)) [[unlikely]] return Status::NoSpace;
  // 10.4: SRC_COPY_BLT is 6 dwords, so its length field is 4.
  const uint32_t dwords[kSrcCopyBltDwords] = {mi::kSrcCopyBltCmd | (kSrcCopyBltDwords - 2) | write_bits(dst.depth),
                                              blit_br13(dst.pitch, rop, dst.depth),
                                              (height << 16) | width_bytes,
                                              static_cast<uint32_t>(dst.address),
                                              src.pitch,
                                              static_cast<uint32_t>(src.address)};
  return w.emit(ArrayView<const uint32_t>(dwords, kSrcCopyBltDwords)) ? Status::Ok : Status::NoSpace;
}

Status emit_batch_end(intel_mem::IntelMemCommandWriter& w) {
  const bool pad = (w.count() & 1u) == 0;   // the end makes the count odd: one MI_NOOP evens it
  if (!w.room(pad ? 2 : 1)) [[unlikely]] return Status::NoSpace;
  if (!w.emit(mi::kMiBatchBufferEnd)) [[unlikely]] return Status::NoSpace;
  if (pad && !w.emit(mi::kMiNoop)) [[unlikely]] return Status::NoSpace;
  return Status::Ok;
}

}  // namespace hardware::intel_gen3
