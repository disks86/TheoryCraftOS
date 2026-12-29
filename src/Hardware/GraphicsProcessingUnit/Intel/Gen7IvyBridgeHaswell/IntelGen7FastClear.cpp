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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7FastClear.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

namespace rss = layout::gen7::render_surface_state;
namespace rssh = layout::gen75::render_surface_state;
namespace bse = layout::gen7::blend_state_entry;

static_assert(rss::kMcsEnable.mask() == 1u && rss::kAuxiliarySurfacePitch.mask() == (0x1ffu << 3) &&
              rss::kAuxiliarySurfaceBaseAddress.mask() == 0xfffff000u);
static_assert(rss::kRedClearColor.mask() == (1u << 31) && rss::kGreenClearColor.mask() == (1u << 30) &&
              rss::kBlueClearColor.mask() == (1u << 29) && rss::kAlphaClearColor.mask() == (1u << 28));
static_assert(rssh::kRedClearColor.mask() == rss::kRedClearColor.mask() && rssh::kAlphaClearColor.mask() == rss::kAlphaClearColor.mask() &&
              rssh::kAuxiliarySurfacePitch.mask() == rss::kAuxiliarySurfacePitch.mask());
static_assert(bse::kDwords == 2 && bse::kColorClampRange_ColorclampRtformat == 2);

constexpr uint32_t kYTileBytes = 128, kYTileRows = 32;
constexpr uint32_t kFloatZero = 0x00000000u, kFloatNegativeZero = 0x80000000u, kFloatOne = 0x3f800000u;

// Section 11's table for single-sampled fast clear: bits per pixel and tiling to the block, the rectangle alignment, its divisors and
// the resolve divisors.
struct FastClearRow {
  uint32_t bpp;
  SurfaceTiling tiling;
  uint8_t block_w, block_h;
  uint16_t align_w, align_h;
  uint8_t scale_x, scale_y;
  uint8_t resolve_x, resolve_y;
};
constexpr FastClearRow kFastClearTable[] = {
    {32, SurfaceTiling::X, 16, 2, 256, 64, 128, 32, 8, 1},  {64, SurfaceTiling::X, 8, 2, 128, 64, 64, 32, 4, 1},
    {128, SurfaceTiling::X, 4, 2, 64, 64, 32, 32, 2, 1},    {32, SurfaceTiling::Y, 8, 4, 128, 128, 64, 64, 4, 2},
    {64, SurfaceTiling::Y, 4, 4, 64, 128, 32, 64, 2, 2},    {128, SurfaceTiling::Y, 2, 4, 32, 128, 16, 64, 1, 2},
};

constexpr uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

bool contains(const char* text, const char* part) {
  for (; *text != 0; ++text) {
    const char* a = text;
    const char* b = part;
    while (*a != 0 && *b != 0 && *a == *b) ++a, ++b;
    if (*b == 0) return true;
  }
  return false;
}

[[nodiscard]] MemStatus commit(intel_mem::IntelMemCommandWriter& writer, const intel_mem::IntelMemCommandWriter& local) {
  if (!local.ok() || !writer.room(local.count())) [[unlikely]] return MemStatus::NoSpace;
  if (!writer.emit(ArrayView<const uint32_t>(local.written()))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

[[nodiscard]] MemStatus emit_color_op(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control, const Gen7Variant& variant,
                                      const ScratchTarget& scratch, const McsPlan& plan, const ClearRect& rect,
                                      const ColorOpPlacement& p, uint32_t ps_bits) {
  uint32_t staging[kColorOpMaxDwords];
  intel_mem::IntelMemCommandWriter w{ArrayView<uint32_t>(staging)};
  IntelGen7PipeControl counter = pipe_control;
  RectDraw r;
  r.x0 = rect.x0;
  r.y0 = rect.y0;
  r.x1 = rect.x1;
  r.y1 = rect.y1;
  r.samples = plan.samples;
  r.vertex_address = p.vertex_address;
  r.vertex_mocs = p.vertex_mocs;
  r.depth_stencil_state = p.depth_stencil_state;
  r.color_calc_state = p.color_calc_state;
  r.blend_state = p.blend_state;
  r.ps_kernel = p.ps_kernel;
  r.ps_binding_table = p.ps_binding_table;
  r.ps_binding_entries = p.ps_binding_entries;
  r.ps_grf_start = p.ps_grf_start;
  r.ps_constants = p.ps_constants;
  r.constant_mocs = p.constant_mocs;
  r.ps_bits = ps_bits;
  r.gs_was_enabled = p.gs_was_enabled;
  MemStatus s = emit_rect_draw(w, counter, variant, scratch, r);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  s = counter.emit(w, PipeControlRequest{pc::kRenderTargetFlush | pc::kCsStall});
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const MemStatus c = commit(writer, w);
  if (c != MemStatus::Ok) [[unlikely]] return c;
  pipe_control = counter;
  return MemStatus::Ok;
}

}  // namespace

MemStatus plan_mcs(const Gen7Variant& variant, const SurfaceDesc& desc, const SurfaceLayout& layout, McsPlan* out) {
  if (desc.kind != SurfaceKind::Color || layout.cpp == 0 || layout.phys_width == 0 || layout.phys_height == 0) [[unlikely]]
    return MemStatus::BadArgument;
  const formats::Format* format = find_surface_format(desc.format);
  if (format == nullptr) [[unlikely]] return MemStatus::BadArgument;
  *out = McsPlan{};
  out->samples = desc.samples;

  if (desc.samples > 1) {
    // Multisampled colour with the array layout and an MCS: 1 byte per pixel (4x) or 4 (8x), every layer, Y tiles.
    if (layout.msaa != MsaaLayout::Array || layout.mcs_bytes_per_pixel == 0) [[unlikely]] return MemStatus::Unsupported;
    if (contains(format->name, "SINT")) [[unlikely]] return MemStatus::Unsupported;   // signed-integer channels: no MCS on Gen7
    const uint32_t bpp = desc.samples == 4 ? 1u : desc.samples == 8 ? 4u : 0u;
    if (bpp == 0 || bpp != layout.mcs_bytes_per_pixel) [[unlikely]] return MemStatus::BadArgument;
    const uint32_t layers = desc.layers == 0 ? 1u : desc.layers;
    const uint64_t row_bytes = uint64_t{layout.phys_width} * bpp;
    const uint64_t layer_rows = align_up(layout.phys_height, 4);
    const uint64_t rows = layer_rows * layers;
    if (row_bytes > UINT32_MAX - kYTileBytes || rows > UINT32_MAX - kYTileRows) [[unlikely]] return MemStatus::BadArgument;
    out->kind = McsKind::Multisample;
    out->pitch = align_up(static_cast<uint32_t>(row_bytes), kYTileBytes);
    out->rows = align_up(static_cast<uint32_t>(rows), kYTileRows);
    out->size = uint64_t{out->pitch} * out->rows;
    out->align_width = desc.samples == 4 ? 16 : 4;
    out->align_height = 4;
    out->scale_x = desc.samples == 4 ? 8 : 2;
    out->scale_y = 2;
    out->initial_byte = 0xff;   // all ones: "fast-cleared"
    return MemStatus::Ok;
  }

  // Single-sampled fast clear.
  if ((format->chips[formats::kFastClear] & format_chip_bit(variant)) == 0 || !desc.render_target) [[unlikely]]
    return MemStatus::Unsupported;
  if (desc.levels != 1 || desc.layers != 1 || desc.depth != 1 || desc.dim != SurfaceDim::D2) [[unlikely]] return MemStatus::Unsupported;
  const FastClearRow* row = nullptr;
  for (const FastClearRow& r : kFastClearTable)
    if (r.bpp == layout.cpp * 8 && r.tiling == layout.tiling) row = &r;
  if (row == nullptr) [[unlikely]] return MemStatus::Unsupported;   // not 32/64/128 bits, or linear
  out->kind = McsKind::FastClear;
  out->block_width = row->block_w;
  out->block_height = row->block_h;
  // Haswell: twice the alignment (the divisors do not change).
  out->align_width = variant.hsw() ? row->align_w * 2u : row->align_w;
  out->align_height = variant.hsw() ? row->align_h * 2u : row->align_h;
  out->scale_x = row->scale_x;
  out->scale_y = row->scale_y;
  out->resolve_x = row->resolve_x;
  out->resolve_y = row->resolve_y;
  const uint32_t bits_per_row = (layout.phys_width + row->block_w - 1) / row->block_w;
  const uint32_t block_rows = (layout.phys_height + row->block_h - 1) / row->block_h;
  out->pitch = align_up((bits_per_row + 7) / 8, kYTileBytes);
  out->rows = align_up(block_rows, kYTileRows);
  out->size = uint64_t{out->pitch} * out->rows;
  out->initial_byte = 0;   // no block marked clear: the colour data is what it is
  return MemStatus::Ok;
}

MemStatus mcs_surface_dw6(const McsPlan& plan, uint32_t mcs_address, uint32_t* dw6) {
  const uint32_t tiles = plan.pitch / kYTileBytes;
  if ((mcs_address & 0xfffu) != 0 || tiles == 0 || plan.pitch % kYTileBytes != 0 || !rss::kAuxiliarySurfacePitch.fits(tiles - 1)) [[unlikely]]
    return MemStatus::BadArgument;
  *dw6 = rss::kAuxiliarySurfaceBaseAddress.place(mcs_address >> 12) | rss::kAuxiliarySurfacePitch.place(tiles - 1) | rss::kMcsEnable.place(1);
  return MemStatus::Ok;
}

bool fast_clear_color(const Gen7Variant& variant, uint16_t format, const uint32_t (&rgba)[4], uint32_t* dw7_bits) {
  const formats::Format* f = find_surface_format(format);
  if (f == nullptr || (f->chips[formats::kFastClear] & format_chip_bit(variant)) == 0) return false;
  if (contains(f->name, "UINT") || contains(f->name, "SINT")) return false;
  const layout::Field fields[4] = {rss::kRedClearColor, rss::kGreenClearColor, rss::kBlueClearColor, rss::kAlphaClearColor};
  uint32_t bits = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t c = rgba[i];
    const bool one = c == kFloatOne;
    if (!one && c != kFloatZero && c != kFloatNegativeZero) return false;
    bits |= fields[i].place(one ? 1u : 0u);
  }
  *dw7_bits = bits;
  return true;
}

MemStatus fast_clear_rect(const McsPlan& plan, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, ClearRect* out) {
  if (x0 >= x1 || y0 >= y1 || plan.align_width == 0 || plan.align_height == 0 || plan.scale_x == 0 || plan.scale_y == 0) [[unlikely]]
    return MemStatus::BadArgument;
  if (x1 > UINT32_MAX - plan.align_width || y1 > UINT32_MAX - plan.align_height) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t ax0 = x0 & ~(plan.align_width - 1), ay0 = y0 & ~(plan.align_height - 1);
  const uint32_t ax1 = align_up(x1, plan.align_width), ay1 = align_up(y1, plan.align_height);
  out->x0 = ax0 / plan.scale_x;
  out->y0 = ay0 / plan.scale_y;
  out->x1 = ax1 / plan.scale_x;
  out->y1 = ay1 / plan.scale_y;
  return MemStatus::Ok;
}

MemStatus resolve_rect(const McsPlan& plan, uint32_t width, uint32_t height, ClearRect* out) {
  if (plan.kind != McsKind::FastClear || width == 0 || height == 0 || plan.resolve_x == 0 || plan.resolve_y == 0) [[unlikely]]
    return MemStatus::BadArgument;
  out->x0 = 0;
  out->y0 = 0;
  out->x1 = (width + plan.resolve_x - 1) / plan.resolve_x;
  out->y1 = (height + plan.resolve_y - 1) / plan.resolve_y;
  return MemStatus::Ok;
}

void color_op_blend_state(uint32_t (&entry)[2]) {
  entry[0] = bse::kColorBufferBlendEnable.place(0);
  entry[1] = bse::kPreBlendColorClampEnable.place(1) | bse::kPostBlendColorClampEnable.place(1) |
             bse::kColorClampRange.place(bse::kColorClampRange_ColorclampRtformat);
}

MemStatus emit_fast_clear(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control, const Gen7Variant& variant,
                          const ScratchTarget& scratch, const McsPlan& plan, const ClearRect& rect, const ColorOpPlacement& placement) {
  return emit_color_op(writer, pipe_control, variant, scratch, plan, rect, placement, kPsFastClear);
}

MemStatus emit_resolve(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control, const Gen7Variant& variant,
                       const ScratchTarget& scratch, const McsPlan& plan, const ClearRect& rect, const ColorOpPlacement& placement) {
  if (plan.kind != McsKind::FastClear) [[unlikely]] return MemStatus::BadArgument;
  return emit_color_op(writer, pipe_control, variant, scratch, plan, rect, placement, kPsResolve);
}

}  // namespace hardware::intel_gen7
