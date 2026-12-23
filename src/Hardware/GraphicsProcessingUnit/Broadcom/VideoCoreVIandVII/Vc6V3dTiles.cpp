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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dTiles.hpp"

namespace hardware::vc6_v3d {

namespace {
struct TileEntry {
  uint8_t width, height, log2_width_code, log2_height_code;
};
// Section 11.2: the one table both versions index.
constexpr TileEntry kTileTable[] = {{64, 64, 3, 3}, {64, 32, 3, 2}, {32, 32, 2, 2}, {32, 16, 2, 1}, {16, 16, 1, 1}, {16, 8, 1, 0}, {8, 8, 0, 0}};
constexpr uint32_t kTileEntries = sizeof(kTileTable) / sizeof(kTileTable[0]);

// 7.1 tile buffer: 16 KiB colour, 16 KiB depth, 8 KiB auxiliary depth.
constexpr uint32_t kColorBytes71 = 16 * 1024, kDepthBytes71 = 16 * 1024, kAuxDepthBytes71 = 8 * 1024;
constexpr uint32_t kColorWithAuxBytes71 = kColorBytes71 + kDepthBytes71;   // the main depth memory given to colour

bool fill(uint32_t index, TileSize* out) {
  if (index >= kTileEntries) [[unlikely]] return false;
  const TileEntry& e = kTileTable[index];
  out->width = e.width;
  out->height = e.height;
  out->log2_width_code = e.log2_width_code;
  out->log2_height_code = e.log2_height_code;
  out->index = index;
  return true;
}

uint32_t max_bpp(const TileConfig& config, uint32_t targets) {
  uint32_t m = 0;
  for (uint32_t i = 0; i < targets; ++i) {
    const uint32_t b = static_cast<uint32_t>(config.bpp[i]);
    m = b > m ? b : m;
  }
  return m;
}

bool bpp_valid(const TileConfig& config, uint32_t targets) {
  for (uint32_t i = 0; i < targets; ++i)
    if (static_cast<uint32_t>(config.bpp[i]) > 2) [[unlikely]] return false;
  return true;
}
}  // namespace

bool tile_size(uint32_t version, const TileConfig& config, TileSize* out) {
  const uint32_t targets = config.render_targets == 0 ? 1 : config.render_targets;
  const uint32_t limit = version >= 71 ? kMaxRenderTargets71 : kMaxRenderTargets42;
  if (targets > limit || (config.msaa && config.double_buffer) || !bpp_valid(config, targets)) [[unlikely]] return false;
  if (version < 71) {
    // 4.2: +1 for 2 targets, +2 for 3 or 4; +2 for MSAA or +1 for double-buffering; + the largest internal bpp enum.
    uint32_t index = targets >= 3 ? 2 : targets - 1;
    index += config.msaa ? 2 : config.double_buffer ? 1 : 0;
    index += max_bpp(config, targets);
    return fill(index, out);
  }
  // 7.1: the first entry where depth fits the auxiliary buffer and colour the main colour plus depth memory, or both fit their own memory.
  uint32_t color_bpp = 0;
  for (uint32_t i = 0; i < targets; ++i) color_bpp += internal_bytes(config.bpp[i]);
  if (config.msaa) color_bpp *= 4;
  const uint32_t depth_bpp = config.msaa ? 16 : 4;
  for (uint32_t index = 0; index < kTileEntries; ++index) {
    const uint32_t pixels = uint32_t{kTileTable[index].width} * kTileTable[index].height;
    const uint32_t color = color_bpp * pixels, depth = depth_bpp * pixels;
    const bool aux = depth <= kAuxDepthBytes71 && color <= kColorWithAuxBytes71;
    const bool split = depth <= kDepthBytes71 && color <= kColorBytes71;
    if (aux || split) return fill(index + (config.double_buffer ? 1 : 0), out);   // double-buffering moves one entry further
  }
  return false;
}

bool frame_tiles(uint32_t width, uint32_t height, const TileSize& tile, uint32_t max_framebuffer, FrameTiles* out) {
  *out = FrameTiles{};
  if (width == 0 || height == 0 || width > max_framebuffer || height > max_framebuffer || tile.width == 0 || tile.height == 0) [[unlikely]] return false;
  out->tiles_x = (width + tile.width - 1) / tile.width;
  out->tiles_y = (height + tile.height - 1) / tile.height;
  uint32_t sw = 1, sh = 1;
  for (;;) {
    const uint32_t fw = (out->tiles_x + sw - 1) / sw, fh = (out->tiles_y + sh - 1) / sh;
    if (fw * fh <= kMaxSupertiles && fw < kMaxSupertiles && fh < kMaxSupertiles) {
      out->supertile_width = sw;
      out->supertile_height = sh;
      out->frame_width_supertiles = fw;
      out->frame_height_supertiles = fh;
      return true;
    }
    // Grow in width and height alternately (width first).
    if (sw <= sh) ++sw;
    else ++sh;
    if (sw > kMaxSupertiles || sh > kMaxSupertiles) [[unlikely]] return false;
  }
}

bool place_render_targets_71(const TileSize& tile, const TileConfig& config, RenderTargetPlacement* out, uint32_t count) {
  const uint32_t targets = config.render_targets == 0 ? 1 : config.render_targets;
  if (targets > kMaxRenderTargets71 || count < targets || !bpp_valid(config, targets) || tile.width == 0) [[unlikely]] return false;
  uint32_t base = 0;
  for (uint32_t i = 0; i < targets; ++i) {
    const uint32_t words = internal_bytes(config.bpp[i]) / 4;   // 1, 2 or 4
    out[i].stride = tile.width * words / 2;
    out[i].base = base;
    base += tile.height * out[i].stride / 8;
  }
  return true;
}

ClearColorParts42 split_clear_color_42(const uint32_t color[4]) {
  ClearColorParts42 p;
  p.part1_low = color[0];
  p.part1_next24 = color[1] & 0xFFFFFFu;
  p.part2_mid_low = (color[1] >> 24) | ((color[2] & 0xFFFFFFu) << 8);
  p.part2_mid_high24 = (color[2] >> 24) | ((color[3] & 0xFFFFu) << 8);
  p.part3_high16 = color[3] >> 16;
  return p;
}

ClearColorParts71 split_clear_color_71(const uint32_t color[4]) {
  ClearColorParts71 p;
  p.part1_low = color[0];
  p.part2_40 = uint64_t{color[1]} | (uint64_t{color[2] & 0xFFu} << 32);
  p.part3_56 = uint64_t{color[2] >> 8} | (uint64_t{color[3]} << 24);
  return p;
}

// --- 11.7

const char* compute_error_name(ComputeError error) {
  static constexpr const char* kNames[] = {"ok", "bad size", "bad address", "too many batches"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

uint32_t choose_workgroups_per_supergroup(uint32_t workgroup_size, uint64_t total_workgroups, const ComputeDispatch& dispatch) {
  if (!dispatch.supergroups_allowed || workgroup_size % 16 == 0 || workgroup_size == 0) return 1;
  uint32_t limit = dispatch.max_workgroups_per_supergroup;
  limit = limit == 0 ? 1 : limit > 16 ? 16 : limit;
  if (total_workgroups < limit) limit = static_cast<uint32_t>(total_workgroups == 0 ? 1 : total_workgroups);
  if (dispatch.has_barrier) {
    // Two supergroups must fit while one waits: at most half of qpus * threads batches per supergroup.
    const uint32_t max_batches = dispatch.qpus * dispatch.threads / 2;
    uint32_t fit = 1;
    for (uint32_t n = 1; n <= limit; ++n)
      if ((n * workgroup_size + 15) / 16 <= max_batches) fit = n;
    limit = fit;
  }
  uint32_t best = 1, best_idle = 16;
  for (uint32_t n = 1; n <= limit; ++n) {
    const uint32_t idle = (16 - (n * workgroup_size) % 16) % 16;
    if (idle == 0) return n;
    if (idle < best_idle) {
      best_idle = idle;
      best = n;
    }
  }
  return best;
}

ComputeError compute_config(uint32_t version, bool batch_count_field, const ComputeDispatch& d, ComputeConfig* out) {
  *out = ComputeConfig{};
  for (uint32_t i = 0; i < 3; ++i)
    if (d.groups[i] > 0xFFFF || d.base[i] > 0xFFFF || d.local_size[i] == 0) [[unlikely]] return ComputeError::BadSize;
  const uint64_t wg_size = uint64_t{d.local_size[0]} * d.local_size[1] * d.local_size[2];
  if (wg_size == 0 || wg_size > 256) [[unlikely]] return ComputeError::BadSize;
  if ((d.shader_address & 7) != 0 || (d.uniforms_address & 3) != 0) [[unlikely]] return ComputeError::BadAddress;
  out->cfg[0] = d.groups[0] << 16 | d.base[0];
  out->cfg[1] = d.groups[1] << 16 | d.base[1];
  out->cfg[2] = d.groups[2] << 16 | d.base[2];
  out->workgroup_size = static_cast<uint32_t>(wg_size);
  const uint64_t total = uint64_t{d.groups[0]} * d.groups[1] * d.groups[2];
  out->empty = total == 0;
  const uint32_t per_sg = choose_workgroups_per_supergroup(out->workgroup_size, total, d);
  const uint32_t batches_per_sg = (per_sg * out->workgroup_size + 15) / 16;
  out->workgroups_per_supergroup = per_sg;
  out->batches_per_supergroup = batches_per_sg;
  out->cfg[3] = (out->workgroup_size & 0xFF) | (per_sg & 0xF) << 8 | (batches_per_sg - 1) << 12;
  const uint64_t whole = total / per_sg, rest = total % per_sg;
  out->total_batches = uint64_t{batches_per_sg} * whole + (rest * out->workgroup_size + 15) / 16;
  if (!out->empty) {
    const uint64_t field = batch_count_field ? out->total_batches : out->total_batches - 1;
    if (field > 0xFFFFFFFFull) [[unlikely]] return ComputeError::TooManyBatches;
    out->cfg[4] = static_cast<uint32_t>(field);
  }
  out->cfg[5] = d.shader_address | (d.four_threads ? 1u : 0u) | (d.single_segment ? 2u : 0u) | (d.propagate_nans && version < 71 ? 4u : 0u);
  out->cfg[6] = d.uniforms_address;
  return ComputeError::None;
}

bool indirect_cfg4(uint32_t workgroup_size, uint32_t x, uint32_t y, uint32_t z, bool batch_count_field, uint32_t* out) {
  if (x == 0 || y == 0 || z == 0 || workgroup_size == 0) return false;
  const uint64_t batches = uint64_t{(workgroup_size + 15) / 16} * x;
  // (x, y, z are up to 2^32 each: multiply step by step and stop once past 32 bits)
  if (batches > 0xFFFFFFFFull) [[unlikely]] return false;
  const uint64_t by = batches * y;
  if (by > 0xFFFFFFFFull) [[unlikely]] return false;
  const uint64_t byz = by * z;
  if (byz > 0xFFFFFFFFull + (batch_count_field ? 0 : 1)) [[unlikely]] return false;
  *out = static_cast<uint32_t>(batch_count_field ? byz : byz - 1);
  return true;
}

}  // namespace hardware::vc6_v3d
