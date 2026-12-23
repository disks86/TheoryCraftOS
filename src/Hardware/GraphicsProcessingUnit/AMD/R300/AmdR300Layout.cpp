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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Layout.hpp"

namespace hardware::amd_r300 {

namespace {
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300LayoutTables.inc"

// Column of kAlign for a tiling.
constexpr uint32_t align_column(bool macro, MicroTile micro) { return (macro ? 3u : 0u) + static_cast<uint32_t>(micro); }

// Row of kAlign for a pixel size; 5 for a size the table does not have.
constexpr uint32_t align_row(uint32_t bytes) {
  return bytes == 1 ? 0u : bytes == 2 ? 1u : bytes == 4 ? 2u : bytes == 8 ? 3u : bytes == 16 ? 4u : 5u;
}

// `value` rounded up to a multiple of the power of two `align` (both at most 2^20 here, so no wrap).
constexpr uint64_t align_up(uint64_t value, uint64_t align) { return (value + align - 1) & ~(align - 1); }

bool rs6xx(const AmdR300Chip& chip) { return chip.group() == Group::Rs600 || chip.group() == Group::Rs690; }

bool valid_samples(uint32_t samples) { return samples == 1 || samples == 2 || samples == 3 || samples == 4 || samples == 6; }

}  // namespace

bool tile_alignment(uint32_t bytes_per_pixel, bool macro, MicroTile micro, TileAlignment* out) {
  const uint32_t row = align_row(bytes_per_pixel);
  const uint32_t column = align_column(macro, micro);
  if (row >= 5 || static_cast<uint32_t>(micro) > 2) [[unlikely]] return false;
  const uint16_t* cell = kAlign[row][column];
  if (cell[0] == 0) return false;   // the table has no such tiling for this size
  out->width = cell[0];
  out->height = cell[1];
  return true;
}

bool texture_format_info(uint32_t code, bool second_table, FormatInfo* out) {
  const FormatRow* row = nullptr;
  if (second_table) {
    if (code >= sizeof(kFormatsSecond) / sizeof(kFormatsSecond[0])) [[unlikely]] return false;
    row = &kFormatsSecond[code];
  } else {
    if (code >= sizeof(kFormatsFirst) / sizeof(kFormatsFirst[0])) [[unlikely]] return false;
    row = &kFormatsFirst[code];
  }
  FormatInfo info;
  info.bits = row->bits;
  info.name = row->name;
  info.compressed = row->block;
  // Block formats are 4x4; the one-bit formats are counted as 8 x 1 blocks of one byte (11.18 "other block formats").
  info.block_width = row->block ? 4u : row->bits < 8 ? 8u / row->bits : 1u;
  info.block_height = row->block ? 4u : 1u;
  if (row->bits < 8) info.bits = 8;   // one byte per block
  *out = info;
  return true;
}

bool texture_format_supported(const AmdR300Chip& chip, uint32_t code, bool second_table) {
  FormatInfo info;
  if (!texture_format_info(code, second_table, &info)) [[unlikely]] return false;
  if (second_table) return chip.r500_group();
  if (code == 0x1F) return chip.capabilities().ati2n;   // ATI2N: R400 class and later
  return true;
}

uint32_t color_bytes_per_pixel(uint32_t format) { return format < 16 ? kColorBytes[format] : 0u; }

bool color_format_supported(const AmdR300Chip& chip, uint32_t format) {
  if (color_bytes_per_pixel(format) == 0) [[unlikely]] return false;
  return format != 5 || chip.r500_group();
}

MicroTile preferred_micro_tile(uint32_t bytes_per_pixel, uint32_t level_height, bool depth_buffer, bool scanout) {
  if (scanout) return MicroTile::Linear;
  if (level_height <= 1 && !depth_buffer) return MicroTile::Linear;
  if (bytes_per_pixel == 2) return MicroTile::Square;
  if (bytes_per_pixel == 1 || bytes_per_pixel == 4 || bytes_per_pixel == 8) return MicroTile::Tiled;
  return MicroTile::Linear;   // 16 bytes: no micro tiling
}

bool macro_tile_fits(const AmdR300Chip& chip, uint32_t level_width, uint32_t level_height, uint32_t bytes_per_pixel, MicroTile micro) {
  TileAlignment tile;
  if (!tile_alignment(bytes_per_pixel, true, micro, &tile)) return false;
  // RV350 and later: at least one macro tile in both directions; R300 and R350: strictly larger.
  if (chip.first_generation_host_interface()) return level_width > tile.width && level_height > tile.height;
  return level_width >= tile.width && level_height >= tile.height;
}

uint32_t max_texture_dimension(const AmdR300Chip& chip) { return chip.r500_group() ? 4096u : 2048u; }
uint32_t max_render_dimension(const AmdR300Chip& chip) { return chip.capabilities().max_render_dim; }

const char* layout_status_name(LayoutStatus status) {
  switch (status) {
    case LayoutStatus::Ok: return "ok";
    case LayoutStatus::BadSize: return "bad size";
    case LayoutStatus::TooLarge: return "too large";
    case LayoutStatus::BadLevels: return "bad level count";
    case LayoutStatus::BadFormat: return "bad format";
    case LayoutStatus::BadSamples: return "bad sample count";
    case LayoutStatus::BadTiling: return "bad tiling";
  }
  return "?";
}

LayoutStatus compute_layout(const AmdR300Chip& chip, const LayoutRequest& request, BufferLayout* out) {
  const uint32_t width = request.width, height = request.height;
  const uint32_t depth = request.kind == TextureKind::Texture3D ? request.depth : 1u;
  if (width == 0 || height == 0 || request.depth == 0) [[unlikely]] return LayoutStatus::BadSize;
  if (request.kind != TextureKind::Texture3D && request.depth != 1) [[unlikely]] return LayoutStatus::BadSize;
  if (request.kind == TextureKind::Cube && width != height) [[unlikely]] return LayoutStatus::BadSize;

  const uint32_t limit = request.render_target ? max_render_dimension(chip) : max_texture_dimension(chip);
  if (width > limit || height > limit || depth > max_texture_dimension(chip)) [[unlikely]] return LayoutStatus::TooLarge;

  FormatInfo format;
  if (!texture_format_info(request.format, request.second_table, &format)) [[unlikely]] return LayoutStatus::BadFormat;
  if (!texture_format_supported(chip, request.format, request.second_table)) [[unlikely]] return LayoutStatus::BadFormat;
  const bool blocks = format.block_width != 1 || format.block_height != 1;
  const uint32_t unit_bytes = format_block_bytes(format);

  // Levels: 1 to the full chain of the largest dimension.
  uint32_t largest = width > height ? width : height;
  largest = largest > depth ? largest : depth;
  const uint32_t chain = log2_floor(largest) + 1;
  if (request.levels == 0 || request.levels > chain || request.levels > kMaxLayoutLevels) [[unlikely]] return LayoutStatus::BadLevels;
  if (request.levels > 1 && (request.kind == TextureKind::Rectangle || request.samples > 1)) [[unlikely]] return LayoutStatus::BadLevels;

  // Multisampling (11.15): render targets only, 2D, pixel formats with a micro tiling.
  if (!valid_samples(request.samples)) [[unlikely]] return LayoutStatus::BadSamples;
  if (request.samples > 1) {
    if (!request.render_target || request.kind != TextureKind::Texture2D || blocks || unit_bytes == 16) [[unlikely]] {
      return LayoutStatus::BadSamples;
    }
    if (chip.r500_group()) {
      // R500 width limits: FP16 (8 bytes) at 6 samples 1360, at 4 samples 2048; 32-bit at 6 samples 2720.
      const bool over = (unit_bytes == 8 && request.samples == 6 && width > 1360) ||
                        (unit_bytes == 8 && request.samples == 4 && width > 2048) ||
                        (unit_bytes == 4 && request.samples == 6 && width > 2720);
      if (over) [[unlikely]] return LayoutStatus::TooLarge;
    }
  }

  if (request.tiling == TilingRequest::Fixed) {
    TileAlignment check;
    if (blocks && (request.fixed_macro || request.fixed_micro != MicroTile::Linear)) [[unlikely]] return LayoutStatus::BadTiling;
    if (!blocks && !tile_alignment(unit_bytes, request.fixed_macro, request.fixed_micro, &check)) [[unlikely]] {
      return LayoutStatus::BadTiling;
    }
  }

  // Rule 1: mipmapped, 3D and cube textures keep power-of-two levels.
  const bool pad = request.levels > 1 || request.kind == TextureKind::Texture3D || request.kind == TextureKind::Cube;
  // A single-level 2D or rectangle texture whose width is not a power of two is addressed by explicit pitch.
  const bool npot_pitch = (request.kind == TextureKind::Rectangle || request.kind == TextureKind::Texture2D) &&
                          request.levels == 1 && !is_power_of_two(width);
  const uint32_t faces = request.kind == TextureKind::Cube ? 6u : 1u;
  const bool small_rows = rs6xx(chip);

  BufferLayout layout;
  layout.format = format;
  layout.samples = request.samples;
  uint64_t offset = 0;
  for (uint32_t l = 0; l < request.levels; ++l) {
    uint32_t w = width >> l, h = height >> l, d = depth >> l;
    w = w ? w : 1u, h = h ? h : 1u, d = d ? d : 1u;
    if (pad) w = round_up_power_of_two(w), h = round_up_power_of_two(h), d = round_up_power_of_two(d);

    LevelLayout& level = layout.level[l];
    level.width = w, level.height = h, level.depth = d;
    uint64_t stride = 0, rows = 0;
    if (blocks) {
      // Rule 2 for block formats: the stride in bytes aligned to 32 (64 on RS600/RS690/RS740); never tiled.
      const uint64_t across = (static_cast<uint64_t>(w) + format.block_width - 1) / format.block_width;
      stride = align_up(across * unit_bytes, small_rows ? 64u : 32u);
      rows = (static_cast<uint64_t>(h) + format.block_height - 1) / format.block_height;
    } else {
      MicroTile micro = MicroTile::Linear;
      bool macro = false;
      if (request.samples > 1) {
        // Multisampled targets are always macro- and micro-tiled.
        micro = unit_bytes == 2 ? MicroTile::Square : MicroTile::Tiled;
        macro = true;
      } else if (request.tiling == TilingRequest::Auto) {
        micro = preferred_micro_tile(unit_bytes, h, request.depth_buffer, request.scanout);
        macro = macro_tile_fits(chip, w, h, unit_bytes, micro);
      } else if (request.tiling == TilingRequest::Fixed) {
        const bool no_micro = request.scanout || (h <= 1 && !request.depth_buffer);
        micro = no_micro ? MicroTile::Linear : request.fixed_micro;
        macro = request.fixed_macro && macro_tile_fits(chip, w, h, unit_bytes, micro);
      }
      TileAlignment tile;
      if (!tile_alignment(unit_bytes, macro, micro, &tile)) {
        // The fixed tiling turned off for this level may leave a column the table lacks: fall back to no micro tiling.
        micro = MicroTile::Linear;
        if (!tile_alignment(unit_bytes, macro, micro, &tile)) [[unlikely]] return LayoutStatus::BadTiling;
      }
      level.micro = micro, level.macro = macro;
      uint64_t tile_width = tile.width;
      if (macro && npot_pitch) tile_width *= 2;   // macro-tiled NPOT 2D addressed by explicit pitch: alignment doubled
      uint64_t aligned = align_up(w, tile_width);
      if (small_rows && micro == MicroTile::Linear) {
        // RS600/RS690/RS740: an untiled buffer's width is also a multiple of 64 / (bytes per pixel x tile height) pixels.
        const uint64_t multiple = 64u / (static_cast<uint64_t>(unit_bytes) * tile.height);
        if (multiple > 1) aligned = align_up(aligned, multiple);
      }
      stride = aligned * unit_bytes;
      if (small_rows && request.scanout) {
        // Scanout buffers: 256 bytes of row alignment when tiled, else 64 pixels.
        stride = (macro || micro != MicroTile::Linear) ? align_up(stride, 256) : align_up(aligned, 64) * unit_bytes;
      }
      rows = align_up(h, tile.height);
      if (request.depth_buffer && request.combined_clear && macro) {
        // Rule 3: three or more macro tiles of height become an even number.
        const uint64_t tiles = rows / tile.height;
        if (tiles >= 3 && (tiles & 1) != 0) rows += tile.height;
      }
    }
    level.stride_bytes = static_cast<uint32_t>(stride);
    level.rows = static_cast<uint32_t>(rows);
    level.offset = offset;
    level.bytes = stride * rows * request.samples * (faces == 6 ? 6u : d);
    offset += level.bytes;
    if (offset > 0xFFFFFFFFull) [[unlikely]] return LayoutStatus::TooLarge;   // GPU addresses are 32 bits
  }
  layout.level_count = request.levels;
  layout.total_bytes = offset;
  layout.pitch_texels = layout.level[0].stride_bytes / unit_bytes * format.block_width;
  layout.explicit_pitch = !request.render_target && !request.depth_buffer &&
                          (request.kind == TextureKind::Rectangle || request.kind == TextureKind::Texture2D) && request.levels == 1 &&
                          (!is_power_of_two(width) || layout.pitch_texels != width);
  // Pitch fields: TX_FORMAT2 holds pitch - 1 in 14 bits; RB3D_COLORPITCH / ZB_DEPTHPITCH hold the pitch in bits 13:1 / 13:2.
  if (layout.explicit_pitch && layout.pitch_texels > 0x4000) [[unlikely]] return LayoutStatus::TooLarge;
  if ((request.render_target || request.depth_buffer) && layout.pitch_texels > 0x3FFE) [[unlikely]] return LayoutStatus::TooLarge;
  *out = layout;
  return LayoutStatus::Ok;
}

}  // namespace hardware::amd_r300
