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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklBlit.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklBlitter.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacketBuilder.hpp"

namespace hardware::intel_skl {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using intel_mem::PostSync;

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kFlushDwords = 4;   // MI_FLUSH_DW without a post-sync write (gen 8 and later)
constexpr uint32_t kLriDwords = 3;     // MI_LOAD_REGISTER_IMM of one register

// A 16-bit two's complement field value.
constexpr uint64_t field16(int32_t value) { return static_cast<uint16_t>(value); }

// The bytes one row of a tile spans, or 0 for linear.
uint32_t tile_width_bytes(Tiling tiling, uint32_t bytes_per_pixel) {
  TileShape shape;
  if (tiling == Tiling::Linear || !tile_shape(tiling, bytes_per_pixel, 1, &shape)) return 0;
  return shape.width_bytes;
}
uint32_t tile_height_rows(Tiling tiling, uint32_t bytes_per_pixel) {
  TileShape shape;
  if (tiling == Tiling::Linear || !tile_shape(tiling, bytes_per_pixel, 1, &shape)) return 1;
  return shape.height;
}

// The pitch field of a surface: bytes for linear, dwords for tiled (a multiple of the tile width). It must fit 16-bit two's complement
// below 32768 in its unit (the reference never blits with more). `linear_multiple` is the fast copy's linear pitch alignment (1 for the
// legacy commands).
[[nodiscard]] bool pitch_field(const BltSurface& s, uint32_t linear_multiple, int32_t* out) {
  const int64_t pitch = s.pitch;
  const uint64_t magnitude = static_cast<uint64_t>(pitch < 0 ? -pitch : pitch);
  int64_t value = pitch;
  if (s.tiling == Tiling::Linear) {
    if (magnitude % linear_multiple != 0) [[unlikely]] return false;
  } else {
    const uint32_t tile = tile_width_bytes(s.tiling, s.bytes_per_pixel);
    if (tile == 0 || magnitude % tile != 0) [[unlikely]] return false;
    value = pitch / 4;
  }
  if (value > kBltMaxCoordinate || value < -kBltMaxCoordinate) [[unlikely]] return false;
  *out = static_cast<int32_t>(value);
  return true;
}

// The address range [first, end) a rectangle of a surface can touch. Tiled surfaces cover whole tile rows (the bytes of one pixel row
// are spread over a tile row), linear ones the first to the last byte of the rows.
struct Span {
  int64_t first = 0, end = 0;
};
Span span_of(const BltSurface& s, const BltRect& r) {
  const int64_t bpp = s.bytes_per_pixel;
  const int64_t base = static_cast<int64_t>(s.address);
  int64_t row_first = r.y1, row_last = r.y2 - 1, x_first = int64_t{r.x1} * bpp, x_end = int64_t{r.x2} * bpp;
  if (s.tiling != Tiling::Linear) {
    const int64_t th = tile_height_rows(s.tiling, s.bytes_per_pixel);
    row_first = row_first / th * th;
    row_last = (row_last / th + 1) * th - 1;
    x_first = 0;
    x_end = s.pitch < 0 ? -int64_t{s.pitch} : s.pitch;
  }
  const int64_t a = base + row_first * s.pitch + x_first;
  const int64_t b = base + row_last * s.pitch + x_first;
  const int64_t lo = a < b ? a : b;
  const int64_t hi = (a < b ? b : a) + (x_end - x_first);
  return Span{lo, hi};
}
bool overlaps(const Span& a, const Span& b) { return a.first < b.end && b.first < a.end; }

constexpr bool legacy_tiling(Tiling t) { return t == Tiling::Linear || t == Tiling::X || t == Tiling::Y; }

// The immediate forms and their fixed parts.
struct ImmediateForm {
  uint32_t header;
  uint32_t fixed;
};
template <typename C>
constexpr ImmediateForm immediate_form() {
  static_assert(C::kImmediate, "not an immediate form");
  return ImmediateForm{C::kHeader, C::kDwords};
}
constexpr ImmediateForm kImmediateForms[] = {
    immediate_form<blt::XyTextImmediateBlt>(),          immediate_form<blt::XyMonoSrcCopyImmediateBlt>(),
    immediate_form<blt::XyPatBltImmediate>(),           immediate_form<blt::XyPatChromaBltImmediate>(),
    immediate_form<blt::XyFullImmediatePatternBlt>(),   immediate_form<blt::XyFullMonoSrcImmediatePatternBlt>(),
};

// Chunks of at most kBltChunk pixels in each direction, ordered so that an overlapping copy within one surface never reads a chunk an
// earlier chunk already wrote: bottom-up when the source lies above the destination, right to left when it lies left of it.
struct ChunkPlan {
  uint32_t columns = 0, rows = 0;
  bool reverse_x = false, reverse_y = false;
};
ChunkPlan plan_chunks(int32_t width, int32_t height, bool overlap, int32_t sx, int32_t sy, const BltRect& d) {
  ChunkPlan p;
  p.columns = static_cast<uint32_t>((width + kBltChunk - 1) / kBltChunk);
  p.rows = static_cast<uint32_t>((height + kBltChunk - 1) / kBltChunk);
  p.reverse_x = overlap && sx < d.x1;
  p.reverse_y = overlap && sy < d.y1;
  return p;
}
// Chunk n of a plan: offsets from the rectangle's start and the chunk's size.
void chunk_at(const ChunkPlan& p, uint32_t n, int32_t width, int32_t height, int32_t* dx, int32_t* dy, int32_t* w, int32_t* h) {
  uint32_t column = n % p.columns, row = n / p.columns;
  column = p.reverse_x ? p.columns - 1 - column : column;
  row = p.reverse_y ? p.rows - 1 - row : row;
  *dx = static_cast<int32_t>(column) * kBltChunk;
  *dy = static_cast<int32_t>(row) * kBltChunk;
  *w = width - *dx < kBltChunk ? width - *dx : kBltChunk;
  *h = height - *dy < kBltChunk ? height - *dy : kBltChunk;
}

}  // namespace

bool blt_resolve(int32_t* src_x, int32_t* src_y, BltRect* dst) {
  // A negative start on either side skips the same number of pixels on both sides.
  const int32_t skip_x = *src_x < 0 ? -*src_x : 0;
  const int32_t skip_y = *src_y < 0 ? -*src_y : 0;
  *src_x += skip_x;
  *src_y += skip_y;
  dst->x1 += skip_x;
  dst->y1 += skip_y;
  const int32_t skip_dx = dst->x1 < 0 ? -dst->x1 : 0;
  const int32_t skip_dy = dst->y1 < 0 ? -dst->y1 : 0;
  dst->x1 += skip_dx;
  dst->y1 += skip_dy;
  *src_x += skip_dx;
  *src_y += skip_dy;
  return dst->x2 > dst->x1 && dst->y2 > dst->y1;
}

MemStatus IntelSklBlitter::check_legacy_surface(const BltSurface& s, uint32_t* pitch, uint32_t* color_depth) const {
  if (!legacy_tiling(s.tiling)) [[unlikely]] return MemStatus::Unsupported;   // Yf, Ys only through the fast copy; W never
  constexpr uint8_t kDepth[5] = {0xFF, 0, 1, 0xFF, 3};   // 8-bit, 565 (1555 below), 32-bit
  if (s.bytes_per_pixel == 0 || s.bytes_per_pixel > 4 || kDepth[s.bytes_per_pixel] == 0xFF) [[unlikely]] return MemStatus::BadArgument;
  if (s.address >= kAddressLimit) [[unlikely]] return MemStatus::BadArgument;
  if (s.tiling == Tiling::Linear && (s.address & 63) != 0) [[unlikely]] return MemStatus::BadArgument;
  int32_t field = 0;
  if (!pitch_field(s, 1, &field)) [[unlikely]] return MemStatus::BadArgument;
  *pitch = static_cast<uint16_t>(field);   // 16-bit two's complement
  *color_depth = s.bytes_per_pixel == 2 && s.rgb1555 ? 2u : kDepth[s.bytes_per_pixel];
  return MemStatus::Ok;
}

MemStatus IntelSklBlitter::fill(IntelMemCommandWriter& w, const BltSurface& dst, BltRect rect, uint32_t color, uint8_t byte_mask, uint8_t rop) {
  last_dwords_ = last_commands_ = 0;
  if (rop_reads_source(rop)) [[unlikely]] return MemStatus::BadArgument;
  uint32_t pitch = 0, depth = 0;
  const MemStatus checked = check_legacy_surface(dst, &pitch, &depth);
  if (checked != MemStatus::Ok) [[unlikely]] return checked;
  if (dst.bytes_per_pixel == 4 && (byte_mask & 3) == 0) [[unlikely]] return MemStatus::BadArgument;
  if (byte_mask > 3) [[unlikely]] return MemStatus::BadArgument;
  if (rect.x1 < -kBltMaxCoordinate || rect.y1 < -kBltMaxCoordinate || rect.x2 > kBltMaxCoordinate || rect.y2 > kBltMaxCoordinate)
      [[unlikely]] return MemStatus::BadArgument;
  // Negative destination coordinates are clipped to 0 by the engine; an empty rectangle is dropped.
  rect.x1 = rect.x1 < 0 ? 0 : rect.x1;
  rect.y1 = rect.y1 < 0 ? 0 : rect.y1;
  if (rect.x2 <= rect.x1 || rect.y2 <= rect.y1) return MemStatus::Ok;
  const bool y_tiled = dst.tiling == Tiling::Y;
  const uint32_t total = blt::XyColorBlt::kDwords + (y_tiled ? 2 * (kFlushDwords + kLriDwords) : 0);
  if (!w.room(total)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint64_t start = w.count();
  PacketBuilder b(w);
  if (y_tiled) {
    b.raw(commands_.flush_dw(w, 0));
    b.raw(commands_.load_register_imm(w, kBcsSwctrl, kBcsSwctrlMask | kBcsSwctrlDestinationY));
  }
  using C = blt::XyColorBlt;
  b.begin<C>();
  b.set(C::kN32bppByteMask, dst.bytes_per_pixel == 4 ? byte_mask : 0);
  b.set(C::kTilingEnable, dst.tiling != Tiling::Linear);
  b.set(C::kColorDepth, depth);
  b.set(C::kRasterOperation, rop);
  b.set(C::kDestinationPitchInDwords, pitch);
  b.set(C::kDestinationX1CoordinateLeft, field16(rect.x1));
  b.set(C::kDestinationY1CoordinateTop, field16(rect.y1));
  b.set(C::kDestinationX2CoordinateRight, field16(rect.x2));
  b.set(C::kDestinationY2CoordinateBottom, field16(rect.y2));
  b.set(C::kDestinationBaseAddress, dst.address);
  b.set(C::kSolidPatternColor, color);
  if (y_tiled) {
    b.raw(commands_.flush_dw(w, 0));
    b.raw(commands_.load_register_imm(w, kBcsSwctrl, kBcsSwctrlMask));
  }
  if (!b.ok()) [[unlikely]] return b.status();
  fast_.valid = false;   // the engine flushes by itself between legacy and fast-copy commands
  last_dwords_ = static_cast<uint32_t>(w.count() - start);
  last_commands_ = 1;
  return MemStatus::Ok;
}

MemStatus IntelSklBlitter::copy(IntelMemCommandWriter& w, const BltSurface& src, int32_t src_x, int32_t src_y, const BltSurface& dst,
                                BltRect rect, uint8_t byte_mask, uint8_t rop) {
  last_dwords_ = last_commands_ = 0;
  if (!rop_reads_source(rop) || rop_reads_pattern(rop)) [[unlikely]] return MemStatus::BadArgument;
  uint32_t src_pitch = 0, dst_pitch = 0, src_depth = 0, depth = 0;
  MemStatus checked = check_legacy_surface(src, &src_pitch, &src_depth);
  if (checked == MemStatus::Ok) checked = check_legacy_surface(dst, &dst_pitch, &depth);
  if (checked != MemStatus::Ok) [[unlikely]] return checked;
  if (src.bytes_per_pixel != dst.bytes_per_pixel || src_depth != depth) [[unlikely]] return MemStatus::BadArgument;
  if (byte_mask > 3 || (dst.bytes_per_pixel == 4 && byte_mask == 0)) [[unlikely]] return MemStatus::BadArgument;
  if (src.cacheable && dst.cacheable) [[unlikely]] return MemStatus::Unsupported;
  // Negative pitches only when both surfaces are linear or both tiled.
  if ((src.pitch < 0 || dst.pitch < 0) && ((src.tiling == Tiling::Linear) != (dst.tiling == Tiling::Linear))) [[unlikely]]
    return MemStatus::BadArgument;
  if (src_x < -kBltMaxCoordinate || src_y < -kBltMaxCoordinate || rect.x1 < -kBltMaxCoordinate || rect.y1 < -kBltMaxCoordinate ||
      rect.x2 > kBltMaxCoordinate || rect.y2 > kBltMaxCoordinate) [[unlikely]]
    return MemStatus::BadArgument;
  if (!blt_resolve(&src_x, &src_y, &rect)) return MemStatus::Ok;   // nothing left: the engine drops it
  const int32_t width = rect.x2 - rect.x1, height = rect.y2 - rect.y1;
  if (src_x > kBltMaxCoordinate - width || src_y > kBltMaxCoordinate - height) [[unlikely]] return MemStatus::BadArgument;
  const BltRect src_rect{src_x, src_y, src_x + width, src_y + height};
  const bool overlap = overlaps(span_of(src, src_rect), span_of(dst, rect));
  if (overlap) {
    // The engine orders an overlapping copy itself only within one surface (equal base addresses), and only when both pitches have
    // the same sign.
    if (src.address != dst.address || (src.pitch < 0) != (dst.pitch < 0)) [[unlikely]] return MemStatus::BadArgument;
  }
  const ChunkPlan plan = plan_chunks(width, height, overlap, src_x, src_y, rect);
  const uint32_t chunks = plan.columns * plan.rows;
  const uint32_t swctrl = (src.tiling == Tiling::Y ? kBcsSwctrlSourceY : 0) | (dst.tiling == Tiling::Y ? kBcsSwctrlDestinationY : 0);
  const uint32_t total = chunks * blt::XySrcCopyBlt::kDwords + (swctrl != 0 ? 2 * (kFlushDwords + kLriDwords) : 0);
  if (!w.room(total)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint64_t start = w.count();
  PacketBuilder b(w);
  if (swctrl != 0) {
    // BCS_SWCTRL is in the power context: set, blit and restore in one batch, each change after an MI_FLUSH_DW.
    b.raw(commands_.flush_dw(w, 0));
    b.raw(commands_.load_register_imm(w, kBcsSwctrl, kBcsSwctrlMask | swctrl));
  }
  using C = blt::XySrcCopyBlt;
  for (uint32_t n = 0; n < chunks; ++n) {
    int32_t dx = 0, dy = 0, cw = 0, ch = 0;
    chunk_at(plan, n, width, height, &dx, &dy, &cw, &ch);
    b.begin<C>();
    b.set(C::kN32bppByteMask, dst.bytes_per_pixel == 4 ? byte_mask : 0);
    b.set(C::kSrcTilingEnable, src.tiling != Tiling::Linear);
    b.set(C::kDestTilingEnable, dst.tiling != Tiling::Linear);
    b.set(C::kColorDepth, depth);
    b.set(C::kRasterOperation, rop);
    b.set(C::kDestinationPitchInDwords, dst_pitch);
    b.set(C::kDestinationX1CoordinateLeft, field16(rect.x1 + dx));
    b.set(C::kDestinationY1CoordinateTop, field16(rect.y1 + dy));
    b.set(C::kDestinationX2CoordinateRight, field16(rect.x1 + dx + cw));
    b.set(C::kDestinationY2CoordinateBottom, field16(rect.y1 + dy + ch));
    b.set(C::kDestinationBaseAddress, dst.address);
    b.set(C::kSourceX1CoordinateLeft, field16(src_x + dx));
    b.set(C::kSourceY1CoordinateTop, field16(src_y + dy));
    b.set(C::kSourcePitchDoubleWordAlignedAndInDwords, src_pitch);
    b.set(C::kSourceBaseAddress, src.address);
  }
  if (swctrl != 0) {
    b.raw(commands_.flush_dw(w, 0));
    b.raw(commands_.load_register_imm(w, kBcsSwctrl, kBcsSwctrlMask));
  }
  if (!b.ok()) [[unlikely]] return b.status();
  fast_.valid = false;
  last_dwords_ = static_cast<uint32_t>(w.count() - start);
  last_commands_ = chunks;
  return MemStatus::Ok;
}

MemStatus IntelSklBlitter::fast_copy(IntelMemCommandWriter& w, const BltSurface& src, int32_t src_x, int32_t src_y, const BltSurface& dst,
                                     BltRect rect) {
  last_dwords_ = last_commands_ = 0;
  // Colour depth codes by bytes per pixel (565/1555 by the surface flag); 8 and 16 bytes only with 64 KiB tiling.
  constexpr uint8_t kDepth[17] = {0xFF, 0, 1, 0xFF, 3, 0xFF, 0xFF, 0xFF, 4, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 5};
  const uint32_t bpp = src.bytes_per_pixel;
  if (bpp == 0 || bpp > 16 || kDepth[bpp] == 0xFF || dst.bytes_per_pixel != bpp || src.rgb1555 != dst.rgb1555) [[unlikely]]
    return MemStatus::BadArgument;
  if (src.tiling == Tiling::W || dst.tiling == Tiling::W) [[unlikely]] return MemStatus::Unsupported;
  if (bpp >= 8 && (src.tiling != Tiling::Ys || dst.tiling != Tiling::Ys)) [[unlikely]] return MemStatus::Unsupported;
  if (dst.compressed_front_buffer || (src.cacheable && dst.cacheable)) [[unlikely]] return MemStatus::Unsupported;
  if (src.address >= kAddressLimit || dst.address >= kAddressLimit || ((src.address | dst.address) & 63) != 0) [[unlikely]]
    return MemStatus::BadArgument;
  // Linear pitches: a multiple of 16 bytes, 64 on Skylake before C0 and Broxton before B0.
  const bool early = identity_.stepping_before(intel_mem::Platform::Skylake, Stepping::C0) ||
                     identity_.stepping_before(intel_mem::Platform::Broxton, Stepping::B0);
  const uint32_t linear_multiple = early ? 64 : 16;
  int32_t src_pitch = 0, dst_pitch = 0;
  if (!pitch_field(src, linear_multiple, &src_pitch) || !pitch_field(dst, linear_multiple, &dst_pitch)) [[unlikely]]
    return MemStatus::BadArgument;
  if ((src.pitch < 0 || dst.pitch < 0) && ((src.tiling == Tiling::Linear) != (dst.tiling == Tiling::Linear))) [[unlikely]]
    return MemStatus::BadArgument;
  if (src_x < -kBltMaxCoordinate || src_y < -kBltMaxCoordinate || rect.x1 < -kBltMaxCoordinate || rect.y1 < -kBltMaxCoordinate ||
      rect.x2 > kBltMaxCoordinate || rect.y2 > kBltMaxCoordinate) [[unlikely]]
    return MemStatus::BadArgument;
  if (!blt_resolve(&src_x, &src_y, &rect)) return MemStatus::Ok;
  const int32_t width = rect.x2 - rect.x1, height = rect.y2 - rect.y1;
  if (src_x > kBltMaxCoordinate - width || src_y > kBltMaxCoordinate - height) [[unlikely]] return MemStatus::BadArgument;
  // Start pixels of linear surfaces on a 16-byte boundary.
  if ((src.tiling == Tiling::Linear && (uint64_t(src_x) * bpp) % 16 != 0) ||
      (dst.tiling == Tiling::Linear && (uint64_t(rect.x1) * bpp) % 16 != 0)) [[unlikely]]
    return MemStatus::BadArgument;
  const BltRect src_rect{src_x, src_y, src_x + width, src_y + height};
  if (overlaps(span_of(src, src_rect), span_of(dst, rect))) [[unlikely]] return MemStatus::BadArgument;   // no overlap handling at all

  // The tiling fields: method 0 linear, 1 X, 2 Y (Yf with the Tile Y Type bit), 3 Ys.
  auto method = [](Tiling t) -> uint32_t { return t == Tiling::X ? 1 : (t == Tiling::Y || t == Tiling::Yf) ? 2 : t == Tiling::Ys ? 3 : 0; };
  using C = blt::XyFastCopyBlt;
  const uint32_t tiling_bits = method(src.tiling) << C::kSourceTilingMethod.shift | method(dst.tiling) << C::kDestinationTilingMethod.shift |
                               uint32_t(src.tiling == Tiling::Yf) << 31 | uint32_t(dst.tiling == Tiling::Yf) << 30;
  const bool flush_first = fast_.valid && (fast_.tiling_bits != tiling_bits || (fast_.dst == dst.address && fast_.src != src.address));
  const ChunkPlan plan = plan_chunks(width, height, false, src_x, src_y, rect);
  const uint32_t chunks = plan.columns * plan.rows;
  const uint32_t total = chunks * C::kDwords + (flush_first ? kFlushDwords : 0);
  if (!w.room(total)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint64_t start = w.count();
  PacketBuilder b(w);
  if (flush_first) b.raw(commands_.flush_dw(w, 0));
  for (uint32_t n = 0; n < chunks; ++n) {
    int32_t dx = 0, dy = 0, cw = 0, ch = 0;
    chunk_at(plan, n, width, height, &dx, &dy, &cw, &ch);
    b.begin<C>();
    b.set(C::kSourceTilingMethod, method(src.tiling));
    b.set(C::kDestinationTilingMethod, method(dst.tiling));
    b.set(C::kTileYTypeForSource, src.tiling == Tiling::Yf);
    b.set(C::kTileYTypeForDestination, dst.tiling == Tiling::Yf);
    b.set(C::kColorDepth, bpp == 2 && src.rgb1555 ? 2u : kDepth[bpp]);
    b.set(C::kDestinationPitchSigned, field16(dst_pitch));
    b.set(C::kDestinationX1CoordinateLeft, field16(rect.x1 + dx));
    b.set(C::kDestinationY1CoordinateTop, field16(rect.y1 + dy));
    b.set(C::kDestinationX2CoordinateRight, field16(rect.x1 + dx + cw));
    b.set(C::kDestinationY2CoordinateBottom, field16(rect.y1 + dy + ch));
    b.set(C::kDestinationBaseAddress, dst.address);
    b.set(C::kSourceX1CoordinateLeft, field16(src_x + dx));
    b.set(C::kSourceY1CoordinateTop, field16(src_y + dy));
    b.set(C::kSourcePitchDoubleWordAligned, field16(src_pitch));
    b.set(C::kSourceAddress, src.address);
  }
  if (!b.ok()) [[unlikely]] return b.status();
  fast_ = FastState{true, src.address, dst.address, tiling_bits};
  last_dwords_ = static_cast<uint32_t>(w.count() - start);
  last_commands_ = chunks;
  return MemStatus::Ok;
}

MemStatus IntelSklBlitter::finish(IntelMemCommandWriter& w, PostSync post, uint64_t address, uint64_t value) {
  last_dwords_ = last_commands_ = 0;
  const uint64_t start = w.count();
  const MemStatus status = commands_.flush_dw(w, 0, post, address, value, true);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  fast_.valid = false;
  last_dwords_ = static_cast<uint32_t>(w.count() - start);
  return MemStatus::Ok;
}

MemStatus IntelSklBlitter::begin_immediate(IntelMemCommandWriter& w, uint32_t header, ArrayView<const uint32_t> payload,
                                           ArrayView<uint32_t>* packet) {
  if (!packet) [[unlikely]] return MemStatus::BadArgument;
  uint32_t fixed = 0;
  for (const ImmediateForm& form : kImmediateForms) fixed = form.header == header ? form.fixed : fixed;
  if (fixed == 0 || payload.size() > 0xFF) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t padded = static_cast<uint32_t>(payload.size()) + static_cast<uint32_t>(payload.size() & 1);
  const uint32_t total = fixed + padded;
  if (total - 2 > 0xFF) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(total)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  ArrayView<uint32_t> view;
  const MemStatus status = begin_packet(w, header, 8, 2, total, &view);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  for (uint64_t i = 0; i < payload.size(); ++i) view[fixed + i] = payload[i];
  *packet = view.first(fixed);
  return MemStatus::Ok;
}

}  // namespace hardware::intel_skl
