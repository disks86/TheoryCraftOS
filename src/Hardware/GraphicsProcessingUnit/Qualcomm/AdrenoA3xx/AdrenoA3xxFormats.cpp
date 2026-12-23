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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"

namespace hardware::adreno_a3xx {

namespace {

// The table is in enum order (the generator emits both from the same rows).
constexpr bool table_in_order() {
  for (uint32_t i = 0; i < fmt::kFormatCount; ++i)
    if (static_cast<uint32_t>(fmt::kFormats[i].format) != i) return false;
  return true;
}
static_assert(table_in_order());

}  // namespace

const fmt::FormatRow* format_row(Format format) {
  const uint32_t i = static_cast<uint32_t>(format);
  return i < fmt::kFormatCount ? &fmt::kFormats[i] : nullptr;
}

bool vertex_format_supported(Format format) {
  const fmt::FormatRow* r = format_row(format);
  return r && r->vertex != fmt::kNone;
}

bool texture_format_supported(Format format) {
  const fmt::FormatRow* r = format_row(format);
  return r && r->texture != fmt::kNone;
}

bool render_format_supported(Format format) {
  const fmt::FormatRow* r = format_row(format);
  // Depth formats have a colour column only for resolves and restores (they are rendered through RB_DEPTH_INFO).
  return r && r->color != fmt::kNone && r->kind != fmt::Kind::Depth && !r->stencil;
}

bool depth_format_supported(Format format) {
  const fmt::FormatRow* r = format_row(format);
  return r && r->depth != fmt::kNone;
}

bool is_integer(Format format) {
  const fmt::FormatRow* r = format_row(format);
  return r && (r->kind == fmt::Kind::Uint || r->kind == fmt::Kind::Sint);
}

bool is_srgb(Format format) {
  const fmt::FormatRow* r = format_row(format);
  return r && r->kind == fmt::Kind::Srgb;
}

bool is_float(Format format) {
  const fmt::FormatRow* r = format_row(format);
  return r && r->kind == fmt::Kind::Float;
}

uint8_t fs_output_format(Format format) {
  const fmt::FormatRow* r = format_row(format);
  return r ? r->fs_output : fmt::kNone;
}

uint8_t render_swap(Format format, bool tiled) {
  const fmt::FormatRow* r = format_row(format);
  if (!r || tiled) return static_cast<uint8_t>(enums::a3xx_color_swap::kWzyx);
  return r->swap;
}

uint32_t texture_swizzle_bits(Format format, const ViewSwizzle& view) {
  const fmt::FormatRow* r = format_row(format);
  const uint32_t own = r ? r->swizzle : 0x688;   // identity (X Y Z W) for an unknown format
  const Swizzle picks[4] = {view.r, view.g, view.b, view.a};
  uint32_t bits = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t pick = static_cast<uint32_t>(picks[i]);
    // A constant stays a constant; an API channel becomes the fetched component (or constant) the format maps it to.
    const uint32_t value = pick < 4 ? (own >> (3 * pick)) & 7 : (pick <= 5 ? pick : 4u);
    bits |= value << (3 * i);
  }
  // SWIZ_X 6:4, SWIZ_Y 9:7, SWIZ_Z 12:10, SWIZ_W 15:13.
  return reg::kTexConst0_SwizX.place(bits & 7) | reg::kTexConst0_SwizY.place((bits >> 3) & 7) | reg::kTexConst0_SwizZ.place((bits >> 6) & 7) |
         reg::kTexConst0_SwizW.place((bits >> 9) & 7);
}

int32_t native_component(Format format, uint32_t channel) {
  const fmt::FormatRow* r = format_row(format);
  if (!r || channel > 3) [[unlikely]] return -1;
  const uint32_t v = (r->swizzle >> (3 * channel)) & 7;
  return v < 4 ? static_cast<int32_t>(v) : -1;
}

uint8_t depth_format(Format format) {
  const fmt::FormatRow* r = format_row(format);
  return r ? r->depth : fmt::kNone;
}

uint32_t depth_gmem_cpp(Format format) {
  switch (depth_format(format)) {
    case enums::adreno_rb_depth_format::kDepthx16: return 2;
    case enums::adreno_rb_depth_format::kDepthx248: return 4;
    case enums::adreno_rb_depth_format::kDepthx32: return 4;   // the S8X24 part of Z32_FLOAT_S8X24_UINT is a separate stencil buffer
    default: return 0;
  }
}

uint32_t separate_stencil_cpp(Format format) {
  return format == Format::Z32FloatS8x24Uint || format == Format::S8Uint ? 1u : 0u;
}

Format restore_view(Format format) {
  const fmt::FormatRow* r = format_row(format);
  return r ? r->restore : Format::Count;
}

bool blend_needs_clamp(Format format) { return !is_float(format); }

bool blend2_allowed(Format format) {
  const fmt::FormatRow* r = format_row(format);
  return r && r->alpha;
}

bool partial_write_reads_dest(Format format, uint8_t write_mask) {
  const fmt::FormatRow* r = format_row(format);
  if (!r || r->min_bits >= 8 || r->min_bits == 0) return false;
  const uint8_t all = static_cast<uint8_t>((1u << r->channels) - 1u);
  return (write_mask & all) != all;
}

uint32_t output_component(Format format) {
  const fmt::FormatRow* r = format_row(format);
  return r && r->alpha_only ? 3u : 0u;
}

}  // namespace hardware::adreno_a3xx
