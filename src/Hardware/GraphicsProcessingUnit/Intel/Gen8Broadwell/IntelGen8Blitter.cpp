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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Blitter.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"

namespace hardware::intel_gen8 {
namespace {

constexpr uint64_t kAddressLimit = 1ull << 48;
constexpr uint32_t kMaxPitchField = 32767;
constexpr uint32_t kPatternDwords = 64;   // 8 x 8 at 32 bits per pixel

constexpr uint32_t header(uint32_t opcode) { return (2u << 29) | (opcode << 22); }

// 13.7, in table order.
constexpr Gen8BlitCommandInfo kCommands[kGen8BlitCommandCount] = {
    {"XY_SETUP_BLT", 0x01, header(0x01), 10, false},
    {"XY_SETUP_CLIP_BLT", 0x03, header(0x03), 3, false},
    {"XY_SETUP_MONO_PATTERN_SL_BLT", 0x11, header(0x11), 10, false},
    {"XY_PIXEL_BLT", 0x24, header(0x24), 2, false},
    {"XY_SCANLINES_BLT", 0x25, header(0x25), 3, false},
    {"XY_TEXT_IMMEDIATE_BLT", 0x31, header(0x31), 3, true},
    {"XY_COLOR_BLT", 0x50, header(0x50), 7, false},
    {"XY_PAT_BLT", 0x51, header(0x51), 8, false},
    {"XY_MONO_PAT_BLT", 0x52, header(0x52), 10, false},
    {"XY_SRC_COPY_BLT", 0x53, header(0x53), 10, false},
    {"XY_MONO_SRC_COPY_BLT", 0x54, header(0x54), 10, false},
    {"XY_FULL_MONO_PATTERN_BLT", 0x57, header(0x57), 14, false},
    {"XY_FULL_MONO_PATTERN_MONO_SRC_BLT", 0x58, header(0x58), 14, false},
    {"XY_MONO_SRC_COPY_IMMEDIATE_BLT", 0x71, header(0x71), 8, true},
    {"XY_PAT_BLT_IMMEDIATE", 0x72, header(0x72), 6, true},
};

// Only the opcode, the type and the length are the encoder's; flags live in bits 21:8.
constexpr uint32_t kFlagBits = 0x003fff00u;

constexpr bool in_i16(int32_t v) { return v >= -32768 && v <= 32767; }
constexpr uint32_t xy(int32_t x, int32_t y) {
  return (uint32_t{static_cast<uint16_t>(y)} << 16) | static_cast<uint16_t>(x);
}
bool rect_ok(const Gen8BlitRect& r) { return in_i16(r.x1) && in_i16(r.y1) && in_i16(r.x2) && in_i16(r.y2) && r.x2 > r.x1 && r.y2 > r.y1; }

uint32_t depth_flags(Gen8BlitDepth depth) { return depth == Gen8BlitDepth::Bpp32 ? (kBltWriteAlpha | kBltWriteRgb) : 0u; }
uint32_t tiled(const Gen8BlitSurface& s, uint32_t bit) { return s.tiling != Gen8BlitTiling::Linear ? bit : 0u; }

bool surface_ok(const Gen8BlitSurface& s, uint32_t* pitch) { return s.address < kAddressLimit && gen8_blit_pitch(s, pitch); }

MemStatus put(IntelMemCommandWriter& w, ArrayView<const uint32_t> d) { return w.emit(d) ? MemStatus::Ok : MemStatus::NoSpace; }

constexpr uint32_t dw0(Gen8BlitCommand c, uint32_t flags, uint32_t total) { return kCommands[static_cast<uint32_t>(c)].dw0 | flags | (total - 2); }

}  // namespace

const Gen8BlitCommandInfo& gen8_blit_command(Gen8BlitCommand command) {
  const uint32_t i = static_cast<uint32_t>(command);
  return kCommands[i < kGen8BlitCommandCount ? i : 0];
}

bool gen8_blit_pitch(const Gen8BlitSurface& s, uint32_t* field) {
  if (s.pitch == 0 || (s.pitch & 3) != 0) [[unlikely]] return false;
  const uint32_t value = s.tiling == Gen8BlitTiling::Linear ? s.pitch : s.pitch / 4;
  if (value > kMaxPitchField) [[unlikely]] return false;
  *field = value;
  return true;
}

MemStatus IntelGen8Blitter::color_blt(IntelMemCommandWriter& w, const Gen8BlitSurface& dst, Gen8BlitDepth depth, uint8_t rop,
                                      const Gen8BlitRect& r, uint32_t color) {
  uint32_t pitch = 0;
  if (!surface_ok(dst, &pitch) || !rect_ok(r)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t d[7] = {dw0(Gen8BlitCommand::ColorBlt, depth_flags(depth) | tiled(dst, kBltDstTiled), 7),
                         gen8_br13(depth, rop, pitch),
                         xy(r.x1, r.y1),
                         xy(r.x2, r.y2),
                         static_cast<uint32_t>(dst.address),
                         static_cast<uint32_t>(dst.address >> 32),
                         color};
  return put(w, ArrayView<const uint32_t>(d));
}

MemStatus IntelGen8Blitter::src_copy_blt(IntelMemCommandWriter& w, const Gen8BlitSurface& dst, const Gen8BlitSurface& src, Gen8BlitDepth depth,
                                         uint8_t rop, const Gen8BlitRect& r, int32_t src_x, int32_t src_y) {
  uint32_t dst_pitch = 0, src_pitch = 0;
  if (!surface_ok(dst, &dst_pitch) || !surface_ok(src, &src_pitch) || !rect_ok(r)) [[unlikely]] return MemStatus::BadArgument;
  // Only destination coordinates may be negative; the source rectangle must fit the fields too.
  if (src_x < 0 || src_y < 0 || src_x > 32767 || src_y > 32767) [[unlikely]] return MemStatus::BadArgument;
  if (int64_t{src_x} + (r.x2 - r.x1) > 32768 || int64_t{src_y} + (r.y2 - r.y1) > 32768) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t d[10] = {dw0(Gen8BlitCommand::SrcCopyBlt, depth_flags(depth) | tiled(dst, kBltDstTiled) | tiled(src, kBltSrcTiled), 10),
                          gen8_br13(depth, rop, dst_pitch),
                          xy(r.x1, r.y1),
                          xy(r.x2, r.y2),
                          static_cast<uint32_t>(dst.address),
                          static_cast<uint32_t>(dst.address >> 32),
                          xy(src_x, src_y),
                          src_pitch,
                          static_cast<uint32_t>(src.address),
                          static_cast<uint32_t>(src.address >> 32)};
  return put(w, ArrayView<const uint32_t>(d));
}

MemStatus IntelGen8Blitter::setup_mono_pattern_sl_blt(IntelMemCommandWriter& w, const Gen8BlitSurface& dst, Gen8BlitDepth depth, uint8_t rop,
                                                      bool solid, const Gen8BlitRect* clip, uint32_t background, uint32_t foreground,
                                                      uint64_t pattern) {
  uint32_t pitch = 0;
  if (!surface_ok(dst, &pitch) || (clip != nullptr && !rect_ok(*clip))) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t d[10] = {dw0(Gen8BlitCommand::SetupMonoPatternSlBlt, depth_flags(depth) | tiled(dst, kBltDstTiled), 10),
                          gen8_br13(depth, rop, pitch, solid ? kBr13SolidPattern : 0u),
                          clip != nullptr ? xy(clip->x1, clip->y1) : 0u,
                          clip != nullptr ? xy(clip->x2, clip->y2) : 0u,
                          static_cast<uint32_t>(dst.address),
                          static_cast<uint32_t>(dst.address >> 32),
                          background,
                          foreground,
                          static_cast<uint32_t>(pattern),
                          static_cast<uint32_t>(pattern >> 32)};
  return put(w, ArrayView<const uint32_t>(d));
}

MemStatus IntelGen8Blitter::setup_blt(IntelMemCommandWriter& w, const Gen8BlitSurface& dst, Gen8BlitDepth depth, uint8_t rop,
                                      const Gen8BlitRect* clip, bool mono_transparency, uint32_t background, uint32_t foreground,
                                      uint64_t pattern_base) {
  uint32_t pitch = 0;
  if (!surface_ok(dst, &pitch) || (clip != nullptr && !rect_ok(*clip)) || pattern_base >= kAddressLimit) [[unlikely]]
    return MemStatus::BadArgument;
  const uint32_t extra = (clip != nullptr ? kBr13ClippingEnabled : 0u) | (mono_transparency ? kBr13MonoSourceTransparency : 0u);
  const uint32_t d[10] = {dw0(Gen8BlitCommand::SetupBlt, depth_flags(depth) | tiled(dst, kBltDstTiled), 10),
                          gen8_br13(depth, rop, pitch, extra),
                          clip != nullptr ? xy(clip->x1, clip->y1) : 0u,
                          clip != nullptr ? xy(clip->x2, clip->y2) : 0u,
                          static_cast<uint32_t>(dst.address),
                          static_cast<uint32_t>(dst.address >> 32),
                          background,
                          foreground,
                          static_cast<uint32_t>(pattern_base),
                          static_cast<uint32_t>(pattern_base >> 32)};
  return put(w, ArrayView<const uint32_t>(d));
}

MemStatus IntelGen8Blitter::scanlines_blt(IntelMemCommandWriter& w, bool dst_tiled, const Gen8BlitRect& r) {
  if (!rect_ok(r)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t d[3] = {dw0(Gen8BlitCommand::ScanlinesBlt, dst_tiled ? kBltDstTiled : 0u, 3), xy(r.x1, r.y1), xy(r.x2, r.y2)};
  return put(w, ArrayView<const uint32_t>(d));
}

MemStatus IntelGen8Blitter::setup_clip_blt(IntelMemCommandWriter& w, const Gen8BlitRect& clip) {
  if (!rect_ok(clip)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t d[3] = {dw0(Gen8BlitCommand::SetupClipBlt, 0, 3), xy(clip.x1, clip.y1), xy(clip.x2, clip.y2)};
  return put(w, ArrayView<const uint32_t>(d));
}

MemStatus IntelGen8Blitter::pixel_blt(IntelMemCommandWriter& w, bool dst_tiled, int32_t x, int32_t y) {
  if (!in_i16(x) || !in_i16(y)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t d[2] = {dw0(Gen8BlitCommand::PixelBlt, dst_tiled ? kBltDstTiled : 0u, 2), xy(x, y)};
  return put(w, ArrayView<const uint32_t>(d));
}

MemStatus IntelGen8Blitter::text_immediate_blt(IntelMemCommandWriter& w, bool dst_tiled, bool byte_packed, const Gen8BlitRect& r,
                                               ArrayView<const uint32_t> data) {
  // The length field is 8 bits: at most 255 + 2 dwords in all.
  if (!rect_ok(r) || data.size() == 0 || data.size() > 257 - 3) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t total = 3 + static_cast<uint32_t>(data.size());
  if (!w.room(total)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint32_t d[3] = {dw0(Gen8BlitCommand::TextImmediateBlt, (dst_tiled ? kBltDstTiled : 0u) | (byte_packed ? 1u << 16 : 0u), total),
                         xy(r.x1, r.y1), xy(r.x2, r.y2)};
  MemStatus s = put(w, ArrayView<const uint32_t>(d));
  if (s == MemStatus::Ok) s = put(w, data);
  return s;
}

MemStatus IntelGen8Blitter::pat_blt_immediate(IntelMemCommandWriter& w, const Gen8BlitSurface& dst, uint8_t rop, const Gen8BlitRect& r,
                                              ArrayView<const uint32_t> pattern) {
  uint32_t pitch = 0;
  if (!surface_ok(dst, &pitch) || !rect_ok(r) || pattern.size() != kPatternDwords) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t total = 6 + kPatternDwords;
  if (!w.room(total)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint32_t d[6] = {dw0(Gen8BlitCommand::PatBltImmediate, depth_flags(Gen8BlitDepth::Bpp32) | tiled(dst, kBltDstTiled), total),
                         gen8_br13(Gen8BlitDepth::Bpp32, rop, pitch),
                         xy(r.x1, r.y1),
                         xy(r.x2, r.y2),
                         static_cast<uint32_t>(dst.address),
                         static_cast<uint32_t>(dst.address >> 32)};
  MemStatus s = put(w, ArrayView<const uint32_t>(d));
  if (s == MemStatus::Ok) s = put(w, pattern);
  return s;
}

MemStatus IntelGen8Blitter::emit_raw(IntelMemCommandWriter& w, Gen8BlitCommand command, uint32_t flags, ArrayView<const uint32_t> body) {
  const uint32_t i = static_cast<uint32_t>(command);
  if (i >= kGen8BlitCommandCount || (flags & ~kFlagBits) != 0) [[unlikely]] return MemStatus::BadArgument;
  const Gen8BlitCommandInfo& info = kCommands[i];
  const uint64_t total = 1 + body.size();
  if (info.immediate ? (total <= info.length || total > 257) : total != info.length) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(total)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  MemStatus s = w.emit(info.dw0 | flags | static_cast<uint32_t>(total - 2)) ? MemStatus::Ok : MemStatus::NoSpace;
  if (s == MemStatus::Ok) s = put(w, body);
  return s;
}

MemStatus IntelGen8Blitter::begin_y_tiling(IntelMemCommandWriter& w, bool first_in_batch, bool src_y, bool dst_y) {
  if (!w.room((first_in_batch ? 0 : 4) + 3)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  MemStatus s = MemStatus::Ok;
  if (!first_in_batch) s = intel_mem::IntelMemCommands(800).flush_dw(w, 0);
  if (s == MemStatus::Ok) {
    const uint32_t value = kBcsSwctrlMasks | (src_y ? kBcsSwctrlSrcY : 0u) | (dst_y ? kBcsSwctrlDstY : 0u);
    const uint32_t lri[3] = {hw::mi_lri_header(1, false), kBcsSwctrl, value};
    s = put(w, ArrayView<const uint32_t>(lri));
  }
  return s;
}

MemStatus IntelGen8Blitter::end_y_tiling(IntelMemCommandWriter& w) {
  if (!w.room(4 + 3)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  MemStatus s = intel_mem::IntelMemCommands(800).flush_dw(w, 0);
  if (s == MemStatus::Ok) {
    const uint32_t lri[3] = {hw::mi_lri_header(1, false), kBcsSwctrl, kBcsSwctrlMasks};
    s = put(w, ArrayView<const uint32_t>(lri));
  }
  return s;
}

}  // namespace hardware::intel_gen8
