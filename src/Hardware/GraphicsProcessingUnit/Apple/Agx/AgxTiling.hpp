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

// Tiling geometry of a render pass (Agx.md 10.14; Agx.Firmware.md 7.1 and 13.2): tiles, macro-tiles, the region and tile-map sizes, the
// TPC stride and size, the cluster metadata stride, the minimum tiler heap, and the TilingParameters the vertex pass gets on G13 and G14.
// Integer arithmetic only; the byte sizes are 64-bit (they are multiplied by the layer and cluster counts).
#pragma once
#include <stdint.h>
#include "AgxFirmwareStruct.hpp"
#include "AgxStatus.hpp"

namespace hardware::agx {

namespace tiling {
inline constexpr uint32_t kTilePixels = 32;
inline constexpr uint32_t kMacroTiles = 4;             // 4 x 4 macro-tiles
inline constexpr uint32_t kMaxDimension = 16384;
inline constexpr uint32_t kMaxLayers = 2048;           // see the status file: the document gives no layer limit
inline constexpr uint32_t kLayerMetaBytes = 0x100;     // per layer when layers > 1
inline constexpr uint32_t kMeta1Divisor = 0x1980;
inline constexpr uint32_t kTilingUnk4 = 0x88, kTilingUnk24 = 0x100;
// drm_asahi_cmd_render flags (17.4).
inline constexpr uint32_t kFlagVertexScratch = 1u << 0, kFlagProcessEmptyTiles = 1u << 1, kFlagNoVertexClustering = 1u << 2,
                          kFlagDbiasIsInt = 1u << 18;
inline constexpr uint32_t kKnownFlags = kFlagVertexScratch | kFlagProcessEmptyTiles | kFlagNoVertexClustering | kFlagDbiasIsInt;
}  // namespace tiling

struct AgxTilingInputs {
  uint32_t width = 0, height = 0, layers = 0;
  uint32_t utile_width = 0, utile_height = 0;
  uint32_t samples = 0;
  uint32_t flags = 0;              // NO_VERTEX_CLUSTERING decides the cluster count
  uint32_t chip_clusters = 1;      // the chip's cluster count
  bool g14x = false;               // meta1_blocks is per layer before G14X
};

struct AgxTileInfo {
  uint32_t clusters = 1;           // the chip's when it has several and the render allows clustering, else 1
  uint32_t utiles_per_tile_x = 0, utiles_per_tile_y = 0, utiles_per_tile = 0;
  uint32_t tiles_x = 0, tiles_y = 0, tiles = 0;
  uint32_t tiles_per_mtile_x = 0, tiles_per_mtile_y = 0, tiles_per_mtile = 0;
  uint32_t utiles_per_mtile_x = 0, utiles_per_mtile_y = 0;
  uint32_t rgn_size = 0;
  uint64_t tilemap_size = 0;
  uint32_t tpc_mtile_stride = 0;
  uint64_t tpc_size = 0;
  uint32_t meta1_layer_stride = 0, meta1_blocks = 0;
  uint32_t layermeta_size = 0;
  uint32_t min_tvb_blocks = 0;
  uint32_t layers = 0;
  // TilingParameters words (13.2).
  uint32_t te_screen = 0, te_mtile1 = 0, te_mtile2 = 0, unk_28 = 0;
};

// Invalid for a width or height of 0 or above 16384, a layer count of 0 or above 2048, a utile size other than 32 x 32, 32 x 16 or 16 x 16,
// or a sample count other than 1, 2 and 4 (10.14).
[[nodiscard]] Status agx_tile_info(const AgxTilingInputs& inputs, AgxTileInfo* out);
// TilingParameters (Agx.Firmware.md 7.1, 13.2) of a vertex pass: `ppp_ctrl` and the vertex helper's cfg come from the user's command.
void agx_write_tiling_parameters(AgxFwView& params, const AgxTileInfo& info, uint32_t width, uint32_t height, uint32_t ppp_ctrl, uint32_t helper_cfg);

}  // namespace hardware::agx
