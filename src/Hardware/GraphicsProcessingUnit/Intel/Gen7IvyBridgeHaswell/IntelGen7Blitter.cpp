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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Blitter.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"

namespace hardware::intel_gen7 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t kFourGiB = uint64_t(1) << 32;
// Coordinates are 16-bit fields that the blitter takes as signed: the largest usable value.
constexpr uint32_t kMaxCoordinate = 0x7fff;
constexpr uint32_t kLinearPitchLimit = 0x8000;     // rule 1: a signed 16-bit byte pitch
constexpr uint32_t kTiledPitchLimit = 0x8000 * 4;  // rule 1: a signed 16-bit dword pitch
constexpr uint32_t kTileBytes = 4096;

// The surface as the blitter sees it: pixels of 1, 2 or 4 bytes.
struct Plane {
  BlitSurface s;
  BlitDepth depth = BlitDepth::C32;
};

bool to_plane(const BlitSurface& surface, Plane* plane) {
  plane->s = surface;
  switch (surface.cpp) {
    case 1: plane->depth = BlitDepth::C8; return true;
    case 2: plane->depth = surface.argb1555 ? BlitDepth::Argb1555 : BlitDepth::Rgb565; return true;
    case 4: plane->depth = BlitDepth::C32; return true;
    case 8:
    case 16: {
      // Section 13, BR13: wider pixels are copied as two or four 32-bit pixels.
      const uint64_t width = uint64_t(surface.width) * (surface.cpp / 4u);
      if (width > 0xffffffffull) [[unlikely]] return false;
      plane->s.width = uint32_t(width);
      plane->s.cpp = 4;
      plane->depth = BlitDepth::C32;
      return true;
    }
    default: return false;
  }
}

// The bytes a tiled surface reaches: every tile row but the last in full, then the tile columns its width covers.
uint64_t tiled_extent(const BlitSurface& s) {
  const uint32_t tw = blit_tile_width(s.tiling), th = blit_tile_rows(s.tiling);
  const uint64_t tile_rows = (uint64_t(s.height) + th - 1) / th;
  const uint64_t tile_cols = (uint64_t(s.width) * s.cpp + tw - 1) / tw;
  return (tile_rows - 1) * th * s.pitch + tile_cols * kTileBytes;
}

MemStatus check_plane(const BlitSurface& s) {
  if (s.width == 0 || s.height == 0) [[unlikely]] return MemStatus::BadArgument;
  if ((s.pitch & 3u) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (uint64_t(s.width) * s.cpp > s.pitch) [[unlikely]] return MemStatus::BadArgument;
  if ((s.address % s.cpp) != 0) [[unlikely]] return MemStatus::BadArgument;
  uint64_t extent = 0;
  if (s.tiling == BlitTiling::Linear) {
    if (s.pitch >= kLinearPitchLimit) [[unlikely]] return MemStatus::BadArgument;
    extent = uint64_t(s.height - 1) * s.pitch + uint64_t(s.width) * s.cpp;
  } else {
    const uint32_t tw = blit_tile_width(s.tiling);
    if (s.pitch >= kTiledPitchLimit || (s.pitch % tw) != 0) [[unlikely]] return MemStatus::BadArgument;
    if ((s.address & (kTileBytes - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
    extent = tiled_extent(s);
  }
  if (extent > kFourGiB - s.address) [[unlikely]] return MemStatus::BadArgument;
  return MemStatus::Ok;
}

uint32_t pitch_field(const BlitSurface& s) { return s.tiling == BlitTiling::Linear ? s.pitch : s.pitch / 4u; }

uint32_t depth_flags(BlitDepth depth) { return depth == BlitDepth::C32 ? (blt::kWriteAlpha | blt::kWriteColor) : 0u; }

constexpr uint32_t xy(uint32_t x, uint32_t y) { return (y << 16) | x; }

// A rectangle inside a plane, in the 16-bit coordinate range.
bool rect_ok(const BlitSurface& s, uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2) {
  return x1 < x2 && y1 < y2 && x2 <= kMaxCoordinate && y2 <= kMaxCoordinate && x2 <= s.width && y2 <= s.height;
}

MemStatus checked_plane(const BlitSurface& surface, Plane* plane) {
  if (!to_plane(surface, plane)) [[unlikely]] return MemStatus::BadArgument;
  return check_plane(plane->s);
}

// The surface moved to the piece that starts at (px, py): on a linear surface to that pixel, on a tiled one to the tile that holds
// it (whole tile rows and columns keep the 4 KiB alignment); (*lx, *ly) is the piece's origin in the moved surface.
BlitSurface rebase(const BlitSurface& s, uint32_t px, uint32_t py, uint32_t* lx, uint32_t* ly) {
  BlitSurface out = s;
  uint64_t offset = 0;
  if (s.tiling == BlitTiling::Linear) {
    offset = uint64_t(py) * s.pitch + uint64_t(px) * s.cpp;
    *lx = 0;
    *ly = 0;
  } else {
    const uint32_t tw = blit_tile_width(s.tiling), th = blit_tile_rows(s.tiling);
    const uint32_t tile_row = py / th, tile_col = uint32_t(uint64_t(px) * s.cpp / tw);
    offset = uint64_t(tile_row) * th * s.pitch + uint64_t(tile_col) * kTileBytes;
    *lx = px - tile_col * (tw / s.cpp);
    *ly = py - tile_row * th;
  }
  // The checked surface ends below 4 GiB and the piece lies inside it, so the moved address fits.
  out.address = uint32_t(s.address + offset);
  out.width = s.width - (px - *lx);
  out.height = s.height - (py - *ly);
  // The moved surface keeps the pitch; its rows to the right of the original start are still inside the pitch.
  return out;
}

bool same_layout(const BlitSurface& a, const BlitSurface& b) {
  return a.address == b.address && a.pitch == b.pitch && a.tiling == b.tiling && a.cpp == b.cpp;
}

uint64_t surface_end(const BlitSurface& s) {
  if (s.tiling == BlitTiling::Linear) return uint64_t(s.address) + uint64_t(s.height - 1) * s.pitch + uint64_t(s.width) * s.cpp;
  return uint64_t(s.address) + tiled_extent(s);
}

uint64_t pieces(uint32_t length, uint32_t piece) { return (uint64_t(length) + piece - 1) / piece; }

// How a copy is cut: piece sizes and the walk direction (rule 3, and rule 5's overlapping copies).
struct CopyPlan {
  uint32_t piece_w = blt::kMaxPiece, piece_h = blt::kMaxPiece;
  bool rows_reversed = false, cols_reversed = false;
  bool same_object = false;
};

MemStatus plan_copy(const BlitSurface& src, uint32_t sx, uint32_t sy, const BlitSurface& dst, const BlitRect& r, CopyPlan* plan) {
  *plan = CopyPlan{};
  plan->same_object = src.object != 0 && src.object == dst.object;
  if (!plan->same_object) return MemStatus::Ok;
  if (!same_layout(src, dst)) {
    // Two views of one object: only allowed when their memory does not meet.
    const bool apart = surface_end(src) <= dst.address || surface_end(dst) <= src.address;
    return apart ? MemStatus::Ok : MemStatus::BadArgument;
  }
  const bool overlap = sx < uint64_t(r.x) + r.width && r.x < uint64_t(sx) + r.width && sy < uint64_t(r.y) + r.height &&
                       r.y < uint64_t(sy) + r.height;
  if (!overlap) return MemStatus::Ok;
  plan->rows_reversed = r.y > sy;
  plan->cols_reversed = r.x > sx;
  // No piece may overlap its own source, whatever order the blitter walks one command in: cut strips no taller (or, for a
  // horizontal move, no wider) than the distance moved.
  if (r.y != sy) {
    const uint32_t dy = r.y > sy ? r.y - sy : sy - r.y;
    plan->piece_h = dy < blt::kMaxPiece ? dy : blt::kMaxPiece;
  } else if (r.x != sx) {
    const uint32_t dx = r.x > sx ? r.x - sx : sx - r.x;
    plan->piece_w = dx < blt::kMaxPiece ? dx : blt::kMaxPiece;
  }
  return MemStatus::Ok;
}

}  // namespace

uint32_t blit_command_dwords(uint8_t opcode) {
  for (const doc::BlitCommand& c : doc::kBlitCommands)
    if (c.opcode == opcode) return c.dwords;
  return 0;
}

uint32_t blit_tile_width(BlitTiling tiling) { return tiling == BlitTiling::X ? 512u : tiling == BlitTiling::Y ? 128u : 0u; }
uint32_t blit_tile_rows(BlitTiling tiling) { return tiling == BlitTiling::X ? 8u : tiling == BlitTiling::Y ? 32u : 0u; }

MemStatus check_blit_surface(const BlitSurface& surface) {
  Plane p;
  return checked_plane(surface, &p);
}

MemStatus blit_br13(const BlitSurface& surface, uint8_t rop, uint32_t* br13) {
  Plane p;
  const MemStatus st = checked_plane(surface, &p);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  *br13 = pitch_field(p.s) | (uint32_t(rop) << 16) | (uint32_t(p.depth) << 24);
  return MemStatus::Ok;
}

MemStatus xy_color_blt(IntelMemCommandWriter& w, const BlitSurface& dst, uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2,
                       uint32_t color, uint8_t rop) {
  Plane p;
  const MemStatus st = checked_plane(dst, &p);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (dst.cpp > 4) [[unlikely]] return MemStatus::Unsupported;   // one colour dword cannot fill 8- or 16-byte pixels
  if (!rect_ok(p.s, x1, y1, x2, y2)) [[unlikely]] return MemStatus::BadArgument;
  if (dst.cpp < 4 && (color >> (8u * dst.cpp)) != 0) [[unlikely]] return MemStatus::BadArgument;
  constexpr uint32_t kDwords = 6;
  if (!w.room(kDwords)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t flags = depth_flags(p.depth) | (p.s.tiling != BlitTiling::Linear ? blt::kDstTiled : 0u);
  const uint32_t words[kDwords] = {blit_dw0(doc::blit_opcode::kXyColorBlt, flags, kDwords),
                                   pitch_field(p.s) | (uint32_t(rop) << 16) | (uint32_t(p.depth) << 24),
                                   xy(x1, y1), xy(x2, y2), p.s.address, color};
  return w.emit(ArrayView<const uint32_t>(words, kDwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus xy_src_copy_blt(IntelMemCommandWriter& w, const BlitSurface& src, uint32_t sx, uint32_t sy, const BlitSurface& dst, uint32_t x1,
                          uint32_t y1, uint32_t x2, uint32_t y2, uint8_t rop) {
  Plane ps, pd;
  MemStatus st = checked_plane(src, &ps);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = checked_plane(dst, &pd);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (src.cpp != dst.cpp) [[unlikely]] return MemStatus::BadArgument;
  if (!rect_ok(pd.s, x1, y1, x2, y2)) [[unlikely]] return MemStatus::BadArgument;
  if (!rect_ok(ps.s, sx, sy, sx + (x2 - x1), sy + (y2 - y1))) [[unlikely]] return MemStatus::BadArgument;
  constexpr uint32_t kDwords = 8;
  if (!w.room(kDwords)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t flags = depth_flags(pd.depth) | (pd.s.tiling != BlitTiling::Linear ? blt::kDstTiled : 0u) |
                         (ps.s.tiling != BlitTiling::Linear ? blt::kSrcTiled : 0u);
  const uint32_t words[kDwords] = {blit_dw0(doc::blit_opcode::kXySrcCopyBlt, flags, kDwords),
                                   pitch_field(pd.s) | (uint32_t(rop) << 16) | (uint32_t(pd.depth) << 24),
                                   xy(x1, y1), xy(x2, y2), pd.s.address, xy(sx, sy), pitch_field(ps.s), ps.s.address};
  return w.emit(ArrayView<const uint32_t>(words, kDwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus xy_setup_clip_blt(IntelMemCommandWriter& w, uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2) {
  if (x1 > x2 || y1 > y2 || x2 > kMaxCoordinate || y2 > kMaxCoordinate) [[unlikely]] return MemStatus::BadArgument;
  constexpr uint32_t kDwords = 3;
  if (!w.room(kDwords)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t words[kDwords] = {blit_dw0(doc::blit_opcode::kXySetupClipBlt, 0, kDwords), xy(x1, y1), xy(x2, y2)};
  return w.emit(ArrayView<const uint32_t>(words, kDwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus xy_setup_blt(IntelMemCommandWriter& w, const BlitSurface& dst, const BlitSetup& setup) {
  Plane p;
  const MemStatus st = checked_plane(dst, &p);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (dst.cpp > 4) [[unlikely]] return MemStatus::Unsupported;   // the colours are one dword
  const BlitRect& c = setup.clip;
  const uint64_t cx2 = uint64_t(c.x) + c.width, cy2 = uint64_t(c.y) + c.height;
  if (cx2 > kMaxCoordinate || cy2 > kMaxCoordinate) [[unlikely]] return MemStatus::BadArgument;
  if (dst.cpp < 4 && ((setup.background | setup.foreground) >> (8u * dst.cpp)) != 0) [[unlikely]] return MemStatus::BadArgument;
  constexpr uint32_t kDwords = 8;
  if (!w.room(kDwords)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t flags = depth_flags(p.depth) | (p.s.tiling != BlitTiling::Linear ? blt::kDstTiled : 0u);
  const uint32_t br13 = pitch_field(p.s) | (uint32_t(setup.rop) << 16) | (uint32_t(p.depth) << 24) |
                        (setup.for_text ? blt::kBr13TextBit : 0u);
  const uint32_t words[kDwords] = {blit_dw0(doc::blit_opcode::kXySetupBlt, flags, kDwords),
                                   br13,
                                   xy(c.x, c.y),
                                   xy(uint32_t(cx2), uint32_t(cy2)),
                                   p.s.address,
                                   setup.background,
                                   setup.foreground,
                                   setup.pattern_base};
  return w.emit(ArrayView<const uint32_t>(words, kDwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus xy_text_immediate_blt(IntelMemCommandWriter& w, uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2,
                                ArrayView<const uint32_t> glyph_bits, bool byte_packed) {
  constexpr uint32_t kFixed = 3;
  if (x1 >= x2 || y1 >= y2 || x2 > kMaxCoordinate || y2 > kMaxCoordinate) [[unlikely]] return MemStatus::BadArgument;
  if (glyph_bits.size() == 0 || glyph_bits.size() > blt::kMaxLengthField + 2u - kFixed) [[unlikely]] return MemStatus::BadArgument;
  // The mono bits must cover the rectangle: one bit per pixel, rows padded to a byte (byte packed) or to a dword.
  const uint64_t w_px = x2 - x1, h_px = y2 - y1;
  const uint64_t bits = byte_packed ? w_px * h_px : (w_px + 31) / 32 * 32 * h_px;
  const uint64_t need = byte_packed ? (bits + 31) / 32 : bits / 32;
  if (glyph_bits.size() < need) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t dwords = kFixed + uint32_t(glyph_bits.size());
  if (!w.room(dwords)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t words[kFixed] = {blit_dw0(doc::blit_opcode::kXyTextImmediateBlt, byte_packed ? blt::kTextBytePacked : 0u, dwords),
                                  xy(x1, y1), xy(x2, y2)};
  if (!w.emit(ArrayView<const uint32_t>(words, kFixed)) || !w.emit(glyph_bits)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus blit_flush(IntelMemCommandWriter& w) {
  namespace f = layout::gen7::mi_flush_dw;
  static_assert(f::kDwords == blt::kFlushDwords, "the Gen7 MI_FLUSH_DW of the Commands companion is 4 dwords");
  if (!w.room(f::kDwords)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t words[f::kDwords] = {f::kHeader | (f::kDwords - f::kBias), 0, 0, 0};
  return w.emit(ArrayView<const uint32_t>(words, f::kDwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

// ---------------------------------------------------------------------------------------------------------------- the batch

uint32_t IntelGen7BlitBatch::swctrl_cost(uint32_t want) const {
  if (want == swctrl_) return 0;
  return (holds_blits_ ? blt::kFlushDwords : 0u) + blt::kSwctrlLoadDwords;
}

void IntelGen7BlitBatch::emit_swctrl(uint32_t want) {
  // The caller checked the room for swctrl_cost(want).
  if (want == swctrl_) return;
  if (holds_blits_) (void)blit_flush(w_);
  namespace l = layout::gen7::mi_load_register_imm;
  const uint32_t words[l::kDwords] = {l::kHeader | (l::kDwords - l::kBias), kBcsSwctrl,
                                      ((kBcsSwctrlSrcY | kBcsSwctrlDstY) << 16) | want};
  (void)w_.emit(ArrayView<const uint32_t>(words, l::kDwords));
  swctrl_ = want;
}

uint64_t IntelGen7BlitBatch::fill_dwords(const BlitSurface& dst, const BlitRect& rect) {
  Plane p;
  if (!to_plane(dst, &p) || rect.width == 0 || rect.height == 0) return 0;
  const uint64_t width = uint64_t(rect.width) * (dst.cpp > 4 ? dst.cpp / 4 : 1);
  return pieces(uint32_t(width > 0xffffffffull ? 0xffffffffull : width), blt::kMaxPiece) * pieces(rect.height, blt::kMaxPiece) * 6u;
}

uint64_t IntelGen7BlitBatch::copy_dwords(const BlitSurface& src, const BlitSurface& dst, const BlitRect& rect) {
  // Without the source position only the general cut is known; copy() checks the exact count before it writes.
  Plane p;
  if (!to_plane(dst, &p) || rect.width == 0 || rect.height == 0) return 0;
  const bool same = src.object != 0 && src.object == dst.object;
  const uint64_t width = uint64_t(rect.width) * (dst.cpp > 4 ? dst.cpp / 4 : 1);
  return pieces(uint32_t(width > 0xffffffffull ? 0xffffffffull : width), blt::kMaxPiece) * pieces(rect.height, blt::kMaxPiece) *
         (same ? 11u : 8u);
}

MemStatus IntelGen7BlitBatch::fill(const BlitSurface& dst, const BlitRect& rect, uint32_t color, uint8_t rop) {
  Plane p;
  const MemStatus st = checked_plane(dst, &p);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (dst.cpp > 4) [[unlikely]] return MemStatus::Unsupported;
  if (dst.cpp < 4 && (color >> (8u * dst.cpp)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (uint64_t(rect.x) + rect.width > dst.width || uint64_t(rect.y) + rect.height > dst.height) [[unlikely]] return MemStatus::BadArgument;
  if (rect.width == 0 || rect.height == 0) return MemStatus::Ok;

  const uint32_t want = (p.s.tiling == BlitTiling::Y ? kBcsSwctrlDstY : 0u) | (swctrl_ & kBcsSwctrlSrcY);
  const uint64_t cols = pieces(rect.width, blt::kMaxPiece), rows = pieces(rect.height, blt::kMaxPiece);
  if (!w_.room(swctrl_cost(want) + cols * rows * 6u)) [[unlikely]] return MemStatus::NoSpace;
  emit_swctrl(want);
  for (uint64_t r = 0; r < rows; ++r) {
    const uint32_t py = rect.y + uint32_t(r) * blt::kMaxPiece;
    const uint32_t ph = rect.y + rect.height - py < blt::kMaxPiece ? rect.y + rect.height - py : blt::kMaxPiece;
    for (uint64_t c = 0; c < cols; ++c) {
      const uint32_t px = rect.x + uint32_t(c) * blt::kMaxPiece;
      const uint32_t pw = rect.x + rect.width - px < blt::kMaxPiece ? rect.x + rect.width - px : blt::kMaxPiece;
      uint32_t lx = 0, ly = 0;
      const BlitSurface piece = rebase(p.s, px, py, &lx, &ly);
      const MemStatus e = xy_color_blt(w_, piece, lx, ly, lx + pw, ly + ph, color, rop);
      if (e != MemStatus::Ok) [[unlikely]] return e;   // cannot happen: the surface and the room were checked
      holds_blits_ = true;
    }
  }
  return MemStatus::Ok;
}

MemStatus IntelGen7BlitBatch::copy(const BlitSurface& src, uint32_t sx, uint32_t sy, const BlitSurface& dst, const BlitRect& rect,
                                   uint8_t rop) {
  Plane ps, pd;
  MemStatus st = checked_plane(src, &ps);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = checked_plane(dst, &pd);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (src.cpp != dst.cpp) [[unlikely]] return MemStatus::BadArgument;
  if (uint64_t(rect.x) + rect.width > dst.width || uint64_t(rect.y) + rect.height > dst.height) [[unlikely]] return MemStatus::BadArgument;
  if (uint64_t(sx) + rect.width > src.width || uint64_t(sy) + rect.height > src.height) [[unlikely]] return MemStatus::BadArgument;
  if (rect.width == 0 || rect.height == 0) return MemStatus::Ok;

  // Everything from here on is in blitter pixels (8- and 16-byte pixels count two or four).
  const uint32_t scale = dst.cpp > 4 ? dst.cpp / 4 : 1;
  BlitRect r{rect.x * scale, rect.y, rect.width * scale, rect.height};
  const uint32_t psx = sx * scale;
  CopyPlan plan;
  st = plan_copy(ps.s, psx, sy, pd.s, r, &plan);
  if (st != MemStatus::Ok) [[unlikely]] return st;

  const uint32_t want = (ps.s.tiling == BlitTiling::Y ? kBcsSwctrlSrcY : 0u) | (pd.s.tiling == BlitTiling::Y ? kBcsSwctrlDstY : 0u);
  const uint64_t cols = pieces(r.width, plan.piece_w), rows = pieces(r.height, plan.piece_h);
  const uint64_t per_piece = 8u + (plan.same_object ? 3u : 0u);
  if (!w_.room(swctrl_cost(want) + cols * rows * per_piece)) [[unlikely]] return MemStatus::NoSpace;
  emit_swctrl(want);
  for (uint64_t ri = 0; ri < rows; ++ri) {
    const uint64_t row = plan.rows_reversed ? rows - 1 - ri : ri;
    const uint32_t oy = uint32_t(row) * plan.piece_h;
    const uint32_t ph = r.height - oy < plan.piece_h ? r.height - oy : plan.piece_h;
    for (uint64_t ci = 0; ci < cols; ++ci) {
      const uint64_t col = plan.cols_reversed ? cols - 1 - ci : ci;
      const uint32_t ox = uint32_t(col) * plan.piece_w;
      const uint32_t pw = r.width - ox < plan.piece_w ? r.width - ox : plan.piece_w;
      uint32_t dlx = 0, dly = 0, slx = 0, sly = 0;
      const BlitSurface dpiece = rebase(pd.s, r.x + ox, r.y + oy, &dlx, &dly);
      const BlitSurface spiece = rebase(ps.s, psx + ox, sy + oy, &slx, &sly);
      MemStatus e = xy_src_copy_blt(w_, spiece, slx, sly, dpiece, dlx, dly, dlx + pw, dly + ph, rop);
      if (e != MemStatus::Ok) [[unlikely]] return e;   // cannot happen: the surfaces and the room were checked
      holds_blits_ = true;
      if (plan.same_object) {
        e = xy_setup_clip_blt(w_, 0, 0, 0, 0);   // rule 5
        if (e != MemStatus::Ok) [[unlikely]] return e;
      }
    }
  }
  return MemStatus::Ok;
}

MemStatus IntelGen7BlitBatch::finish() {
  if (!holds_blits_ && swctrl_ == 0) return MemStatus::Ok;
  if (!w_.room(swctrl_cost(0) + blt::kFlushDwords)) [[unlikely]] return MemStatus::NoSpace;
  emit_swctrl(0);
  (void)blit_flush(w_);
  holds_blits_ = false;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
