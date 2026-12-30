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

// The host's part of VP9 decoding on NVDEC (docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.4, section 5: nvdec_vp9_pic_s, nvdec_vp9EntropyProbs_t,
// nvdec_vp9EntropyCounts_t). The picture structure carries the compressed header's results (transform_mode, comp_pred_mode, comp_fixed_ref,
// comp_var_ref) and the probability table is a separate buffer, so the host reads the compressed header (the forward updates), gives the engine the
// probabilities of the frame, and adapts them afterwards from the symbol counts the engine writes into the counter buffer (the backward adaptation of
// the VP9 specification, 8.4.2-8.4.4). This file holds that work, free of any hardware:
//
//   - nv_vp9_parse_header(): the few uncompressed-header fields the CPU decoder's offload description does not carry (the frame context index as coded,
//     before an intra frame resets it to 0, and the loop filter's delta updates);
//   - nv_vp9_read_compressed_header(): the compressed header applied to a frame context;
//   - nv_vp9_adapt(): the backward adaptation;
//   - nv_vp9_write_probabilities() / nv_vp9_read_counts(): the frame context in the engine's layout and the engine's counts in the decoder's.
//
// The probability and count types are the CPU decoder's (Vp9Core.hpp), so the defaults and trees are the same tables.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/Software/Vp9Core.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_tegra {

// What nv_vp9_parse_header() reads.
struct NvTegraVp9Header {
  bool show_existing_frame = false;
  bool intra = false;                 // a key frame or an intra-only frame
  bool error_resilient = false;
  int reset_frame_context = 0;
  int frame_context_idx = 0;          // as coded
  int filter_level = 0, sharpness_level = 0;
  bool mode_ref_delta_enabled = false, mode_ref_delta_update = false;
  bool ref_delta_present[vp9::MAX_REF_FRAMES] = {};
  int8_t ref_delta[vp9::MAX_REF_FRAMES] = {};
  bool mode_delta_present[2] = {};
  int8_t mode_delta[2] = {};
};
// False when the header is truncated or not a VP9 frame header (frame marker, sync code, profile 4 and above).
[[nodiscard]] bool nv_vp9_parse_header(ConstByteView frame, NvTegraVp9Header* out);

// The loop filter deltas a stream carries from frame to frame (reset by every intra or error-resilient frame).
struct NvTegraVp9LoopFilterDeltas {
  int8_t ref[vp9::MAX_REF_FRAMES] = {1, 0, -1, -1};
  int8_t mode[2] = {0, 0};
  void reset() { *this = NvTegraVp9LoopFilterDeltas(); }
  // This frame's updates (when its header has mode_ref_delta_update).
  void apply(const NvTegraVp9Header& header);
};

// The probabilities of a frame that does not depend on the past (an intra frame, an error-resilient frame): every default (VP9 8.4.1 setup_past_independence).
void nv_vp9_default_context(vp9::FrameContext* fc);

// The compressed header's results.
struct NvTegraVp9Compressed {
  int tx_mode = vp9::ONLY_4X4;
  int reference_mode = 0;             // 0 single, 1 compound, 2 select
  int comp_fixed_ref = 0;
  int comp_var_ref[2] = {0, 0};
};
// Reads the compressed header `data` of `frame` (whose uncompressed header the CPU decoder read) and applies its updates to `fc`. False when the
// header is damaged: its marker bit is set, it ends before its last symbol, or an update is out of range.
[[nodiscard]] bool nv_vp9_read_compressed_header(ConstByteView data, const vp9::OffloadFrame& frame, vp9::FrameContext* fc, NvTegraVp9Compressed* out);

// The backward adaptation of a frame decoded with `fc` from the saved context `pre` and the engine's `counts` (VP9 8.4.2: the coefficients always, the
// modes and motion vectors of inter frames). Call only when the frame is neither error resilient nor in frame parallel mode. `last_key` is whether the
// frame before it was a key frame (the coefficient update factor).
void nv_vp9_adapt(const vp9::FrameContext& pre, const vp9::FrameCounts& counts, const vp9::OffloadFrame& frame, int tx_mode, bool last_key,
                  vp9::FrameContext* fc);

// nvdec_vp9EntropyProbs_t for `fc` and the frame's segmentation (zeroed first). False when `out` is smaller than the structure.
[[nodiscard]] bool nv_vp9_write_probabilities(const vp9::FrameContext& fc, const vp9::Segmentation& seg, ByteView out);
// nvdec_vp9EntropyCounts_t as the decoder's counts. False when `counts` is smaller than the structure.
[[nodiscard]] bool nv_vp9_read_counts(ConstByteView counts, vp9::FrameCounts* out);

// The tiles of the tile data (everything behind the compressed header): each but the last has a 4-byte big-endian size before it (VP9 6.4).
struct NvTegraVp9Tile {
  uint32_t offset = 0;   // of the tile's data in the tile data
  uint32_t bytes = 0;
};
inline constexpr uint32_t kNvVp9MaxTiles = 64 * 4;   // 1 << log2_tile_cols (at most 6) times 1 << log2_tile_rows (at most 2)
// The tiles in raster order, `count` of them. False when a size runs past the data, a tile is empty, or the counts exceed the limits.
[[nodiscard]] bool nv_vp9_tiles(ConstByteView tile_data, int log2_tile_cols, int log2_tile_rows, ArrayView<NvTegraVp9Tile> out, uint32_t* count);

}  // namespace hardware::nv_tegra
