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

// Long-format HEVC (H.265) decode on the HCP pipe (docs/Hardware/Intel/XeHPG.VideoProgramming.md section 4), the picture and slice
// commands of one picture inside an XeHpgVideoFrame (IntelXeHpgVideo.hpp), for one VDBOX (legacy, not scalable, pipe working mode):
//
//  picture: HCP_PIPE_MODE_SELECT (decode, HEVC) through the frame (VD_CONTROL_STATE initialization, two MFX_WAIT),
//           HCP_SURFACE_STATE for the decoded picture (surface ID 0) and for the references (ID 5, the same format: references are
//           earlier outputs), HCP_PIPE_BUF_ADDR_STATE (destination, the row and column stores of 4.1, the current MV buffer, eight
//           reference pictures and their collocated MV buffers, empty slots on a present one's), HCP_IND_OBJ_BASE_ADDR_STATE (the
//           bitstream, base and upper bound on 4 KiB), HCP_QM_STATE twenty times (4x4, 8x8, 16x16 for intra / inter Y, Cb, Cr and
//           32x32 intra / inter Y; matrices in raster order with the DC values), HCP_PIC_STATE and, with tiles, HCP_TILE_STATE;
//  slices:  per slice segment HCP_SLICE_STATE, HCP_REF_IDX_STATE (list 0 for P and B, list 1 for B), HCP_WEIGHTOFFSET_STATE (each
//           list in use when weighted prediction applies to the slice type) and HCP_BSD_OBJECT. A slice segment that covers several
//           tiles is sent once per tile, its data cut at the entry points (the hardware decodes one tile per HCP_BSD_OBJECT).
//
// The inputs are the H.265 syntax elements (SPS, PPS with its range extension, slice segment header) as a parser has them: the
// reference picture set already resolved into at most eight slots (the pictures RefPicSetStCurrBefore / StCurrAfter / LtCurr name,
// 8.3.2), the reference lists built (8.3.4) as slot numbers, the scaling lists resolved by the prediction and default rules
// (7.3.4 / 7.4.5) in the up-right diagonal order of the bitstream, explicit tile sizes or uniform spacing.
//
// Not decoded here: screen content coding (pps / sps_scc_extension: the document has neither HCP_PALETTE_INITIALIZER_STATE nor the
// SCC fields), extended_precision_processing_flag (HCP_PIC_STATE has no field), 4:0:0 and separate colour planes (Chroma Subsampling
// has no 4:0:0 value and 4.1 no SAO row for it): Unsupported. Scalable decode over several VDBOXes is not part of this file.
//
// Every call checks everything first and then writes whole or nothing: BadArgument for an input against H.265 or a command field,
// Unsupported for the streams above, NoSpace when the writer is short, NotReady when the frame is not at the step.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoAvc.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xehpg {

inline constexpr uint32_t kHevcRefSlots = 8;           // HCP_PIPE_BUF_ADDR_STATE reference pictures / collocated MV buffers
inline constexpr uint32_t kHevcListEntries = 15;       // num_ref_idx_lX_active_minus1 <= 14
inline constexpr uint32_t kHevcMaxTileColumns = 20;    // num_tile_columns_minus1 <= 19 (HCP_TILE_STATE: 20 column positions)
inline constexpr uint32_t kHevcMaxTileRows = 22;       // num_tile_rows_minus1 <= 21
inline constexpr uint32_t kHevcQmCommands = 20;
inline constexpr uint32_t kHevcPictureDwords = 2 * 5 + 121 + 29 + kHevcQmCommands * 18 + 41;   // without HCP_TILE_STATE
inline constexpr uint32_t kHevcTileStateDwords = 17;

// HCP_SURFACE_STATE Surface Format values (XeHPG.CommandsVideo.md) the decoder writes.
enum class HevcSurfaceFormat : uint8_t { Yuy2 = 0, Ayuv = 2, Planar420_8 = 4, Y210 = 8, Y410 = 10, Y416 = 12, P010 = 13, P016 = 14 };

// The scaling factors after the prediction and default rules, each list in up-right diagonal order (H.265 6.5.3); DC values for the
// 16x16 and 32x32 lists. matrixId as in H.265: 0-2 intra Y, Cb, Cr, 3-5 inter Y, Cb, Cr; 32x32: 0 intra Y, 1 inter Y.
struct HevcScalingLists {
  uint8_t list4x4[6][16];
  uint8_t list8x8[6][64];
  uint8_t list16x16[6][64];
  uint8_t list32x32[2][64];
  uint8_t dc16x16[6];
  uint8_t dc32x32[2];
};

struct HevcPictureParams {
  // SPS.
  uint16_t width = 0, height = 0;                          // pic_width / height_in_luma_samples (multiples of MinCbSizeY)
  uint8_t chroma_format_idc = 1;                           // 1 to 3 (0: Unsupported)
  bool separate_colour_plane = false;                      // Unsupported
  uint8_t bit_depth_luma_minus8 = 0, bit_depth_chroma_minus8 = 0;   // 0 to 4
  uint8_t log2_min_luma_coding_block_size_minus3 = 0;
  uint8_t log2_diff_max_min_luma_coding_block_size = 0;
  uint8_t log2_min_luma_transform_block_size_minus2 = 0;
  uint8_t log2_diff_max_min_luma_transform_block_size = 0;
  uint8_t max_transform_hierarchy_depth_inter = 0, max_transform_hierarchy_depth_intra = 0;
  bool amp = false;
  bool sample_adaptive_offset = false;
  bool pcm = false;
  uint8_t pcm_sample_bit_depth_luma_minus1 = 0, pcm_sample_bit_depth_chroma_minus1 = 0;
  uint8_t log2_min_pcm_luma_coding_block_size_minus3 = 0, log2_diff_max_min_pcm_luma_coding_block_size = 0;
  bool pcm_loop_filter_disabled = false;
  bool strong_intra_smoothing = false;
  // SPS range extension.
  bool sps_range_extension = false;
  bool transform_skip_rotation = false, transform_skip_context = false, implicit_rdpcm = false, explicit_rdpcm = false;
  bool extended_precision_processing = false;              // Unsupported
  bool intra_smoothing_disabled = false, high_precision_offsets = false, persistent_rice_adaptation = false;
  bool cabac_bypass_alignment = false;
  bool scc_extension = false;                              // sps / pps_scc_extension_flag: Unsupported
  // PPS.
  bool sign_data_hiding = false;
  bool constrained_intra_pred = false;
  bool transform_skip = false;
  bool cu_qp_delta = false;
  uint8_t diff_cu_qp_delta_depth = 0;
  int8_t init_qp_minus26 = 0;                              // -(26 + QpBdOffsetY) to 25
  int8_t pps_cb_qp_offset = 0, pps_cr_qp_offset = 0;       // -12 to 12
  bool weighted_pred = false, weighted_bipred = false;
  bool transquant_bypass = false;
  bool tiles = false;
  bool entropy_coding_sync = false;
  uint8_t num_tile_columns_minus1 = 0, num_tile_rows_minus1 = 0;
  bool uniform_spacing = true;
  uint16_t column_width_minus1[kHevcMaxTileColumns - 1] = {};   // the first num_tile_columns_minus1 (the last is the rest)
  uint16_t row_height_minus1[kHevcMaxTileRows - 1] = {};
  bool loop_filter_across_tiles = true;                    // inferred 1 when not present
  uint8_t log2_parallel_merge_level_minus2 = 0;
  // PPS range extension.
  uint8_t log2_max_transform_skip_block_size_minus2 = 0;
  bool cross_component_prediction = false;
  bool chroma_qp_offset_list = false;
  uint8_t diff_cu_chroma_qp_offset_depth = 0;
  uint8_t chroma_qp_offset_list_len_minus1 = 0;            // 0 to 5
  int8_t cb_qp_offset_list[6] = {}, cr_qp_offset_list[6] = {};   // -12 to 12
  uint8_t log2_sao_offset_scale_luma = 0, log2_sao_offset_scale_chroma = 0;   // 0 to max(0, BitDepth - 10)
  // Scaling lists (scaling_list_enabled_flag; flat 16 when off).
  bool scaling_list = false;
  HevcScalingLists scaling{};
  // This picture.
  int32_t poc = 0;                                         // PicOrderCntVal
  bool field_pic = false, bottom_field = false;            // a field picture (field_seq_flag / pic_struct SEI)
};

// One of the eight reference slots: a picture of the current reference picture set.
struct HevcReference {
  bool present = false;
  uint64_t surface = 0;            // the decoded picture (the destination's layout), 64-byte aligned
  uint64_t mv_buffer = 0;          // its MV temporal buffer (hevc_buffer_size MvTemporal), 64-byte aligned
  int32_t poc = 0;
  bool long_term = false;
  bool field_pic = false, bottom_field = false;
};

struct HevcSurface {
  uint64_t address = 0;            // 64-byte aligned
  uint32_t pitch = 0;              // bytes per row (1 to 2^17)
  uint32_t uv_row = 0;             // 4:2:0 (planar): the chroma plane's row, a multiple of MinCbSizeY, at least the height; else 0
  bool tiled = false;              // Tile4 (Tiled Resource Mode TILEF) rather than linear
};

struct HevcDecodeTarget {
  HevcSurface output;
  VideoBuffer mv_buffer;           // this picture's MV temporal buffer
  VideoBuffer bitstream;           // the slice NAL units
  VideoBuffer deblocking_line, deblocking_tile_line, deblocking_tile_column;
  VideoBuffer metadata_line, metadata_tile_line, metadata_tile_column;
  VideoBuffer sao_line, sao_tile_line, sao_tile_column;
  VideoBuffer mv_up_right_column, intra_up_right_column, intra_left_recon_column;
  uint8_t mocs = 0;                // MEMORYADDRESSATTRIBUTES MOCS of every buffer (0 to 127)
};

struct HevcSliceParams {
  uint32_t slice_segment_address = 0;
  bool dependent_slice_segment = false;
  uint8_t slice_type = 2;          // 0 B, 1 P, 2 I (H.265 Table 7-7, the HCP values)
  uint32_t data_offset = 0;        // the slice segment NAL unit (its header) from the bitstream base
  uint32_t data_bytes = 0;         // the NAL unit's bytes, emulation prevention bytes included
  uint16_t header_bytes = 0;       // NAL unit and slice segment header up to slice_segment_data(), emulation prevention bytes excluded
  uint16_t header_emulation_bytes = 0;   // emulation prevention bytes inside those header bytes
  ArrayView<const uint32_t> entry_point_offsets_minus1;   // as coded (used to cut a slice segment that covers several tiles)
  bool sao_luma = false, sao_chroma = false;
  int8_t slice_qp_delta = 0;
  int8_t slice_cb_qp_offset = 0, slice_cr_qp_offset = 0;   // -12 to 12, and with the PPS offset
  bool cu_chroma_qp_offset = false;
  bool deblocking_filter_disabled = false;
  int8_t beta_offset_div2 = 0, tc_offset_div2 = 0;          // -6 to 6 (the PPS values when not overridden)
  bool loop_filter_across_slices = false;
  bool temporal_mvp = false;
  bool mvd_l1_zero = false;
  bool cabac_init = false;
  bool collocated_from_l0 = true;  // inferred 1 when not present
  uint8_t collocated_ref_idx = 0;
  uint8_t five_minus_max_num_merge_cand = 0;               // 0 to 4
  uint8_t num_ref_idx_l0_active_minus1 = 0, num_ref_idx_l1_active_minus1 = 0;   // 0 to 14
  uint8_t ref_list[2][kHevcListEntries] = {};              // reference slots (0 to 7)
  // pred_weight_table() (zero where luma / chroma_weight_lX_flag is 0).
  uint8_t luma_log2_weight_denom = 0;                      // 0 to 7
  int8_t delta_chroma_log2_weight_denom = 0;               // ChromaLog2WeightDenom = luma + delta in 0 to 7
  int16_t delta_luma_weight[2][kHevcListEntries] = {};     // -128 to 127
  int16_t luma_offset[2][kHevcListEntries] = {};           // -128 to 127, or the high-precision range
  int16_t delta_chroma_weight[2][kHevcListEntries][2] = {};
  int16_t delta_chroma_offset[2][kHevcListEntries][2] = {};   // -4 * wpOffsetHalfRangeC to 4 * wpOffsetHalfRangeC - 1
};

// The up-right diagonal scans (H.265 6.5.3): element i of a list in bitstream order is at raster position kHevcDiag4x4[i] / kHevcDiag8x8[i].
extern const uint8_t kHevcDiag4x4[16];
extern const uint8_t kHevcDiag8x8[64];

// The output format the decoder writes for the stream's chroma format and bit depth (Unsupported for 4:0:0).
[[nodiscard]] XeHpgStatus hevc_surface_format(const HevcPictureParams& picture, HevcSurfaceFormat* out);
// ChromaOffsetLX (H.265 7-56) of a slice's entry: list, entry, component (0 Cb, 1 Cr).
int32_t hevc_chroma_offset(const HevcPictureParams& picture, const HevcSliceParams& slice, uint32_t list, uint32_t entry, uint32_t c);
// Column (or row) boundaries in CTBs of the picture's tiles: `bounds` gets count + 1 entries from 0 to the picture's width (height).
// False for a tile layout against 6.5.1.
[[nodiscard]] bool hevc_tile_bounds(const HevcPictureParams& picture, bool columns, uint32_t* bounds, uint32_t* count);

// Section 4 picture steps 2 to 9: the pipe-mode select through the frame and the picture commands. `refs` has kHevcRefSlots entries.
[[nodiscard]] XeHpgStatus emit_hevc_picture(XeHpgVideoFrame& frame, intel_mem::IntelMemCommandWriter& w, const HevcPictureParams& picture,
                                            ArrayView<const HevcReference> refs, const HevcDecodeTarget& target);
// The slice commands of the picture, slice segments in decoding order. After emit_hevc_picture.
[[nodiscard]] XeHpgStatus emit_hevc_slices(XeHpgVideoFrame& frame, intel_mem::IntelMemCommandWriter& w, const HevcPictureParams& picture,
                                           ArrayView<const HevcReference> refs, const HevcDecodeTarget& target,
                                           ArrayView<const HevcSliceParams> slices);
// Dwords emit_hevc_picture writes after the pipe-mode select, and emit_hevc_slices for `slices` (0 when they are invalid).
uint32_t hevc_picture_dwords(const HevcPictureParams& picture);
uint64_t hevc_slice_dwords(const HevcPictureParams& picture, ArrayView<const HevcReference> refs, const HevcDecodeTarget& target,
                           ArrayView<const HevcSliceParams> slices);

// The single commands, for tests and other users (each checks its inputs; `out` is the command's whole length).
[[nodiscard]] XeHpgStatus encode_hevc_pipe_mode_select(ArrayView<uint32_t> out);
[[nodiscard]] XeHpgStatus encode_hevc_pic_state(const HevcPictureParams& picture, ArrayView<uint32_t> out);
[[nodiscard]] XeHpgStatus encode_hevc_tile_state(const HevcPictureParams& picture, ArrayView<uint32_t> out);

// HCP_SLICE_STATE bits the media driver programs that XeHPG.CommandsVideo.md does not list (see the status file, open gaps).
inline constexpr uint32_t kHcpSliceLastSliceOfTileColumnBit = 25;     // dword 3
inline constexpr uint32_t kHcpSliceDependentDueToTileSplitBit = 0;    // dword 7

}  // namespace hardware::intel_xehpg
