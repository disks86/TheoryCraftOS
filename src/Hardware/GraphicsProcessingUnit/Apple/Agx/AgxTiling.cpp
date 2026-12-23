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

#include "AgxTiling.hpp"

namespace hardware::agx {

namespace {
namespace V = fw::vertex;

constexpr uint32_t div_ceil(uint32_t a, uint32_t b) { return a / b + (a % b != 0); }
constexpr uint64_t div_ceil64(uint64_t a, uint64_t b) { return a / b + (a % b != 0); }
constexpr uint32_t align(uint32_t x, uint32_t n) { return div_ceil(x, n) * n; }

bool valid_utile(uint32_t w, uint32_t h) { return (w == 32 && h == 32) | (w == 32 && h == 16) | (w == 16 && h == 16); }
}  // namespace

Status agx_tile_info(const AgxTilingInputs& in, AgxTileInfo* out) {
  *out = AgxTileInfo();
  if (in.width == 0 || in.width > tiling::kMaxDimension || in.height == 0 || in.height > tiling::kMaxDimension) [[unlikely]] return Status::Invalid;
  if (in.layers == 0 || in.layers > tiling::kMaxLayers) [[unlikely]] return Status::Invalid;
  if (!valid_utile(in.utile_width, in.utile_height)) [[unlikely]] return Status::Invalid;
  if (in.samples != 1 && in.samples != 2 && in.samples != 4) [[unlikely]] return Status::Invalid;

  AgxTileInfo t;
  t.layers = in.layers;
  t.clusters = in.chip_clusters > 1 && (in.flags & tiling::kFlagNoVertexClustering) == 0 ? in.chip_clusters : 1;
  t.utiles_per_tile_x = tiling::kTilePixels / in.utile_width;
  t.utiles_per_tile_y = tiling::kTilePixels / in.utile_height;
  t.utiles_per_tile = t.utiles_per_tile_x * t.utiles_per_tile_y;
  t.tiles_x = div_ceil(in.width, tiling::kTilePixels);
  t.tiles_y = div_ceil(in.height, tiling::kTilePixels);
  t.tiles = t.tiles_x * t.tiles_y;
  t.tiles_per_mtile_x = align(div_ceil(t.tiles_x, tiling::kMacroTiles), 4);
  t.tiles_per_mtile_y = align(div_ceil(t.tiles_y, tiling::kMacroTiles), 4);
  t.tiles_per_mtile = t.tiles_per_mtile_x * t.tiles_per_mtile_y;
  t.utiles_per_mtile_x = t.tiles_per_mtile_x * t.utiles_per_tile_x;
  t.utiles_per_mtile_y = t.tiles_per_mtile_y * t.utiles_per_tile_y;
  // At most 512 tiles a side: every 32-bit product below stays far from overflow; the sizes multiplied by layers and clusters are 64-bit.
  constexpr uint32_t kMacroTileCount = tiling::kMacroTiles * tiling::kMacroTiles;
  t.rgn_size = align(5 * t.tiles_per_mtile * t.utiles_per_tile, 4) / 4;
  t.tilemap_size = uint64_t{4} * t.rgn_size * kMacroTileCount * t.layers;
  t.tpc_mtile_stride = 8 * t.utiles_per_tile * t.tiles_per_mtile / 4;
  t.tpc_size = uint64_t{4} * t.tpc_mtile_stride * kMacroTileCount * t.layers * t.clusters;
  if (t.clusters > 1) {
    t.meta1_layer_stride =
        static_cast<uint32_t>(div_ceil64(uint64_t{align(t.tiles_x, 2)} * align(t.tiles_y, 4) * t.utiles_per_tile, tiling::kMeta1Divisor));
  }
  t.meta1_blocks = in.g14x ? t.meta1_layer_stride : t.meta1_layer_stride * t.layers;
  t.layermeta_size = t.layers > 1 ? tiling::kLayerMetaBytes : 0;
  t.min_tvb_blocks = align(div_ceil(t.tiles, 128), 8);
  if (t.clusters > 1) {
    const uint32_t cluster_min = 7 + 2 * t.layers;
    t.min_tvb_blocks = t.min_tvb_blocks > cluster_min ? t.min_tvb_blocks : cluster_min;
  }
  t.te_screen = (t.tiles_y - 1) << 12 | (t.tiles_x - 1);
  const uint32_t mx = t.tiles_per_mtile_x, my = t.tiles_per_mtile_y;
  t.te_mtile1 = 3 * mx | (2 * mx) << 9 | mx << 18;
  t.te_mtile2 = 3 * my | (2 * my) << 9 | my << 18;
  t.unk_28 = t.layers > 1 ? (0xe000 | (t.layers - 1)) : 0x8000;
  *out = t;
  return Status::Ok;
}

void agx_write_tiling_parameters(AgxFwView& p, const AgxTileInfo& t, uint32_t width, uint32_t height, uint32_t ppp_ctrl, uint32_t helper_cfg) {
  p.set(V::TilingParameters::rgn_size, t.rgn_size);
  p.set(V::TilingParameters::unk_4, tiling::kTilingUnk4);
  p.set(V::TilingParameters::ppp_ctrl, ppp_ctrl);
  p.set(V::TilingParameters::x_max, width - 1);
  p.set(V::TilingParameters::y_max, height - 1);
  p.set(V::TilingParameters::te_screen, t.te_screen);
  p.set(V::TilingParameters::te_mtile1, t.te_mtile1);
  p.set(V::TilingParameters::te_mtile2, t.te_mtile2);
  p.set(V::TilingParameters::tiles_per_mtile, t.tiles_per_mtile);
  p.set(V::TilingParameters::tpc_stride, t.tpc_mtile_stride);
  p.set(V::TilingParameters::unk_24, tiling::kTilingUnk24);
  p.set(V::TilingParameters::unk_28, t.unk_28);
  p.set(V::TilingParameters::helper_cfg, helper_cfg);
}

}  // namespace hardware::agx
