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

// The AV1 headers a VCN 4+ encode session writes itself (docs/Hardware/AMD/VideoCodecs.md 10.6, VideoCodecs.EncodeCommands.md part 1
// RENCODE_AV1_BITSTREAM_INSTRUCTION_* and RENCODE_OBU_*, part 3 `radeon_enc_obu_instruction`; the syntax is the AV1 Bitstream & Decoding
// Process Specification, sections 5.3 to 5.11).
//
// - The temporal delimiter (5.6) and the sequence header OBU (5.5) are written on the CPU in front of what the engine writes: the
//   delimiter before every temporal unit, the sequence header before every key frame. Every OBU has obu_has_size_field 1 and no extension.
// - The frame OBU (or a frame header OBU and a tile group OBU) is handed to the firmware as a stream of bitstream instructions inside the
//   `bitstream_instruction_av1` packet. Each instruction is [size in bytes][instruction] with, for COPY, [number of bits][the bits, MSB
//   first from bit 31 of the first dword, ceil(bits / 32) dwords] and, for OBU_START, [the RENCODE_OBU_START_TYPE_*]. The firmware
//   copies the COPY bits, opens an OBU at OBU_START, writes the leb128 obu_size of the OBU it is in at OBU_SIZE, writes the syntax
//   element groups it chooses itself where their instruction stands (tile_info and quantization_params on VCN 4, the base_q_idx and
//   context_update_tile_id on VCN 5, delta_q_params, delta_lf_params, loop_filter_params, cdef_params, read_tx_mode,
//   allow_high_precision_mv, read_interpolation_filter), the tile group (its byte_alignment, tile_start_and_end_present_flag, tile sizes and
//   the tile data) at TILE_GROUP_OBU, closes the OBU at OBU_END, and stops at END.
//
// The stream these describe: profile 0 (Main, 4:2:0), 8 bits, studio range, no timing information, one operating point, 64 x 64
// superblocks, no filter-intra, no intra edge filter, no inter-intra or masked compound, no warped or dual-filter motion, order hints of
// 8 bits without distance weighting or reference motion vectors, screen content tools off (so integer motion vectors are not forced), no
// super-resolution, CDEF as the session chooses, no loop restoration, no film grain. Frames are shown, with show_existing_frame 0; key
// frames refresh every slot; inter frames name their references in ref_frame_idx and are coded with primary_ref_frame PRIMARY_REF_NONE (the
// default CDFs), error_resilient_mode 0, frame_size_override_flag 0, the frame size of the sequence header and a render size for the
// picture inside it, is_motion_mode_switchable 0, no segmentation, single reference (reference_select 0), reduced_tx_set 0, and every global
// motion the identity. The coded frame size is the session's aligned size; the render size is the picture's.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcnEncodePackets.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video::encode {

inline constexpr uint32_t kAv1OrderHintBits = 8;
inline constexpr uint32_t kAv1PrimaryRefNone = 7;
inline constexpr uint32_t kAv1MaxLevelIdx = 31;                // seq_level_idx 31: no level limits
inline constexpr uint32_t kAv1MaxStreamHeaderBytes = 48;       // a temporal delimiter and the sequence header OBU always fit
inline constexpr uint32_t kAv1MaxInstructionDwords = 160;      // the longest instruction stream (VCN 5, tiles, frame header + tile group)
inline constexpr uint32_t kAv1MaxSide = 65536;                 // frame_width_minus_1 has at most 16 bits
// The OBU types of 6.2.2 (the RENCODE_OBU_TYPE_* values of part 1).
inline constexpr uint32_t kAv1ObuSequenceHeader = 1, kAv1ObuTemporalDelimiter = 2, kAv1ObuFrameHeader = 3, kAv1ObuTileGroup = 4,
                          kAv1ObuFrame = 6;

// The smallest seq_level_idx of Annex A.3 whose MaxPicSize, MaxHSize, MaxVSize and MaxDisplayRate hold a stream of `width` x `height`
// at fps_numerator / fps_denominator frames a second (kAv1MaxLevelIdx when none of the defined levels does; 0 for a zero size or rate).
uint32_t av1_level(uint32_t width, uint32_t height, uint32_t fps_numerator, uint32_t fps_denominator);

// The uniform tile layout with the fewest tiles 5.9.15 allows for a coded frame (TileColsLog2 = minLog2TileCols, TileRowsLog2 = the
// rows minLog2Tiles still needs), and the bounds the tile_info() syntax loops over.
struct Av1TileLayout {
  uint32_t sb_cols = 0, sb_rows = 0;
  uint32_t min_log2_cols = 0, max_log2_cols = 0, min_log2_rows = 0, max_log2_rows = 0;
  uint32_t cols_log2 = 0, rows_log2 = 0;
  uint32_t cols = 0, rows = 0;                     // TileCols, TileRows
  uint32_t col_width_sb = 0, row_height_sb = 0;    // every tile but the last of its row / column
  uint32_t count() const { return cols * rows; }
};
[[nodiscard]] bool av1_tile_layout(uint32_t coded_width, uint32_t coded_height, Av1TileLayout* out);

struct Av1StreamParams {
  uint32_t width = 0, height = 0;                  // the picture: the render size (1 .. kAv1MaxSide)
  uint32_t coded_width = 0, coded_height = 0;      // the session-init (aligned) size: the frame size, at least the picture's
  uint32_t level_idx = 0;                          // seq_level_idx (av1_level of the coded size; at most kAv1MaxLevelIdx)
  bool enable_cdef = false;
};

// A temporal delimiter OBU and, with `sequence_header`, the sequence header OBU into `out`; `*bytes` is their length. False (nothing
// usable) for parameters out of range or a view too short.
[[nodiscard]] bool write_av1_stream_headers(const Av1StreamParams& params, bool sequence_header, ByteView out, uint32_t* bytes);

struct Av1FrameParams {
  VcnEncodeGeneration generation = VcnEncodeGeneration::Vcn4;   // Vcn4 or Vcn5: who writes tile_info and the quantiser
  bool key = true;                    // KEY_FRAME, or INTER_FRAME
  uint32_t order_hint = 0;            // (its kAv1OrderHintBits low bits are sent)
  uint8_t refresh_frame_flags = 0;    // inter frames (a shown key frame refreshes every slot)
  uint8_t ref_frame_idx[7] = {};      // inter frames: the slot LAST .. ALTREF refer to (0 .. 7)
  bool disable_cdf_update = false;
  bool disable_frame_end_update_cdf = false;   // (sent only when disable_cdf_update is 0)
  bool frame_obu = true;              // one OBU_FRAME, or an OBU_FRAME_HEADER followed by an OBU_TILE_GROUP
  // VCN 5: the uniform tile layout the session writes in tile_info() (the tile configuration packet must say the same), the size bytes of
  // every tile but the last, and the DC / AC quantiser deltas of quantization_params() (-64 .. 63; 0 sends delta_coded 0).
  Av1TileLayout tiles;
  uint32_t tile_size_bytes_minus_1 = 3;
  int32_t delta_q_y_dc = 0, delta_q_u_dc = 0, delta_q_u_ac = 0;
};

// The bitstream instruction stream of one frame into `out` (*dwords: its length). False for parameters out of range, a VCN 5 frame whose
// tile layout does not belong to `stream`'s coded size, or a view too short.
[[nodiscard]] bool av1_frame_instructions(const Av1StreamParams& stream, const Av1FrameParams& frame, ArrayView<uint32_t> out,
                                          uint32_t* dwords);

}  // namespace hardware::amd_video::encode
