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

// VC-1, JPEG and VP8 decode on the MFX engine (docs/Hardware/Intel/Gen8Broadwell.md 13.3; fields from Gen8Broadwell.VideoCommands.md).
//
//  - VC-1: MFD_VC1_LONG_PIC_STATE, MFX_VC1_PRED_PIPE_STATE, MFX_VC1_DIRECTMODE_STATE, MFD_VC1_BSD_OBJECT; the bitplane buffer layout
//    (one nibble per macroblock, two per byte, each row on a byte; every nibble 2 for a skipped picture); the advanced profile's
//    macroblock bit offset counted with the slice header's emulation-prevention bytes; gen8_mfx_vc1_picture.
//  - JPEG (baseline): MFX_JPEG_PIC_STATE, MFX_JPEG_HUFF_TABLE_STATE, MFX_QM_STATE per component, MFD_JPEG_BSD_OBJECT;
//    gen8_mfx_jpeg_picture in the PRM order of 13.3.
//  - VP8: MFX_VP8_PIC_STATE (all 38 dwords), MFD_VP8_BSD_OBJECT with partition 0 and up to eight token partitions;
//    gen8_mfx_vp8_picture.
//
// Every emitter checks its arguments against the fields' widths before it writes anything (BadArgument) and reports a full writer as
// NoSpace; the picture emitters check the whole picture first and write nothing on a refusal.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Mfx.hpp"

namespace hardware::intel_gen8 {

// ---------------------------------------------------------------- VC-1

struct Gen8Vc1Picture {
  uint32_t width_mbs = 0, height_mbs = 0;   // 1 to 256; the height in the picture's own rows (field rows for field interlace)
  // DW2
  bool dmv_surface_valid = false;
  bool implicit_quantizer = false;
  bool interpolation_rounder = false;
  bool syncmarker = false;
  uint8_t mv_mode = 0;                      // 0, 1, 8 or 9
  bool range_reduction_scale = false;
  bool range_reduction = false;
  bool loop_filter = false;
  bool overlap_smoothing = false;
  bool second_field = false;
  bool advanced_profile = false;            // DW2 bit 0
  // DW3
  uint8_t condover = 0;                     // 2 bits
  uint8_t picture_type = 0;                 // 3 bits
  uint8_t frame_coding_mode = 0;            // 2 bits: 0 progressive, 1 frame interlace, 2 and 3 field interlace
  uint8_t altpquant = 0, pquant = 0;        // 5 bits each
  uint8_t bscale_factor = 0;
  // DW4
  uint8_t unified_mv_mode = 0;              // 2 bits
  bool four_mv_switch = false, fast_uvmc = false, ref_field_polarity = false, two_references = false;
  uint8_t backward_ref_distance = 0, forward_ref_distance = 0;   // 4 bits each
  uint8_t extended_dmv_range = 0, extended_mv_range = 0;         // 2 bits each
  uint8_t altpquant_edge_mask = 0;          // 4 bits
  uint8_t altpquant_config = 0;             // 2 bits
  bool half_qp = false, pquant_uniform = false;
  // DW5
  bool bitplane_present = false;
  uint8_t raw_coded = 0;                    // bits 30:24: forward, mvtype, skip, direct, overflags, acpred, fieldtx coded raw
  uint8_t mv_table = 0;                     // 3 bits
  uint8_t four_mv_bp_table = 0, two_mv_bp_table = 0, transform_type = 0;   // 2 bits each
  bool transform_type_mb = false;
  uint8_t mb_mode_table = 0;                // 3 bits
  uint8_t transform_ac_y = 0, transform_ac_uv = 0;   // 2 bits each
  bool transform_dc_table = false;
  uint8_t cbp_table = 0;                    // 3 bits
};
// The bitplane buffer's pitch: ceil(W / 2) bytes (DW2 31:24 holds it minus 1).
[[nodiscard]] constexpr uint32_t gen8_vc1_bitplane_pitch(uint32_t width_mbs) { return (width_mbs + 1) / 2; }
[[nodiscard]] MemStatus gen8_mfd_vc1_long_pic_state(IntelMemCommandWriter& w, const Gen8Vc1Picture& picture);

// Intensity compensation: per direction (single forward, double forward, single backward, double backward) two scale/shift pairs.
struct Gen8Vc1LumaCompensation {
  uint8_t scale1 = 0, scale2 = 0, shift1 = 0, shift2 = 0;   // 6 bits each
};
struct Gen8Vc1PredPipe {
  uint8_t double_forward = 0, double_backward = 0, single_forward = 0, single_backward = 0;   // the enables, 2 bits each
  uint8_t boundary_replication = 0;         // reference frame boundary replication mode, 4 bits
  Gen8Vc1LumaCompensation single_fwd, double_fwd, single_bwd, double_bwd;
};
[[nodiscard]] MemStatus gen8_mfx_vc1_pred_pipe_state(IntelMemCommandWriter& w, const Gen8Vc1PredPipe& pred);

// The direct-MV buffers: the current picture's (written) and the backward reference's (read).
[[nodiscard]] MemStatus gen8_mfx_vc1_directmode_state(IntelMemCommandWriter& w, const Gen8MfxAddress& write, const Gen8MfxAddress& read);

struct Gen8Vc1Slice {
  uint32_t offset = 0;            // of the slice data from the indirect base
  uint32_t size = 0;              // bytes (24 bits)
  uint32_t macroblock_bits = 0;   // bit offset of the first macroblock in the slice data (see gen8_vc1_macroblock_bit_offset)
  uint32_t start_row = 0;         // the slice's first macroblock row
};
[[nodiscard]] MemStatus gen8_mfd_vc1_bsd_object(IntelMemCommandWriter& w, const Gen8Vc1Slice& slice, uint32_t next_row);

// 13.3 rule 4: the advanced profile's slice header keeps its emulation-prevention bytes (0x00 0x00 0x03 before a byte of 0 to 3), so
// the first macroblock's bit offset counts them. `header_bits` is the offset without them; `data` the slice's bytes as stored. Simple
// and main profile streams have none: the offset is returned as it is. False when the header runs past the data.
[[nodiscard]] bool gen8_vc1_macroblock_bit_offset(ConstByteView data, uint32_t header_bits, bool advanced_profile, uint32_t* out);

// The bitplane buffer from VA-API's layout (one nibble per macroblock in raster order over the whole picture, the even macroblock in
// the high nibble) into the engine's (each row on its own ceil(W / 2) bytes, the even macroblock in the low nibble). `skipped`
// writes 2 in every nibble and ignores `source`. False for a source or destination too small.
[[nodiscard]] bool gen8_vc1_pack_bitplane(ConstByteView source, uint32_t width_mbs, uint32_t height_mbs, bool skipped, ByteView destination);

struct Gen8Vc1Decode {
  Gen8Vc1Picture picture;
  Gen8MfxSurface output;
  uint64_t output_address = 0;
  uint64_t references[2] = {};    // forward, backward (0: none) in slots 0 and 1; empty slots get the first one given, or the output
  bool skipped = false;           // a skipped picture: the pre-deblocking output whatever the loop filter
  Gen8MfxAddress bitstream;
  uint64_t bitstream_end = 0;
  uint64_t intra_row = 0, deblocking_row = 0, bsd_mpc_row = 0;   // gen8_mfx_scratch(Vc1, ...)
  uint64_t bitplane = 0;          // the packed bitplane buffer (0 when the picture has none)
  Gen8MfxAddress direct_mv_write, direct_mv_read;
  Gen8Vc1PredPipe pred;
  ArrayView<const Gen8Vc1Slice> slices;
};
[[nodiscard]] uint64_t gen8_mfx_vc1_picture_dwords(const Gen8Vc1Decode& decode);
// Flush with invalidate, pipe mode (post-deblocking when the loop filter is on and the picture is not skipped), surface, buffers,
// indirect base, BSP (with the bitplane), picture state, prediction pipe, direct mode, the slices, flush.
[[nodiscard]] MemStatus gen8_mfx_vc1_picture(IntelMemCommandWriter& w, const Gen8Vc1Decode& decode);

// ---------------------------------------------------------------- JPEG

struct Gen8JpegPicture {
  uint8_t input_format = 0;       // input chroma format, 3 bits
  uint8_t rotation = 0;           // 2 bits
  uint8_t output_format = 0;      // 4 bits
  bool vertical_up_sampling = false, horizontal_down_sampling = false, vertical_down_sampling = false, average_down_sampling = false;
  uint32_t width_blocks = 0, height_blocks = 0;   // 8x8 blocks, 1 to 8192
};
[[nodiscard]] MemStatus gen8_mfx_jpeg_pic_state(IntelMemCommandWriter& w, const Gen8JpegPicture& picture);

// One Huffman table pair as the DHT segment gives it.
struct Gen8JpegHuffman {
  uint8_t id = 0;                 // 0 luma, 1 chroma
  uint8_t dc_bits[12] = {};       // code counts of lengths 1 to 12 (the DC table has at most 12 values)
  uint8_t dc_values[12] = {};
  uint8_t ac_bits[16] = {};       // code counts of lengths 1 to 16
  uint8_t ac_values[162] = {};
};
[[nodiscard]] MemStatus gen8_mfx_jpeg_huff_table_state(IntelMemCommandWriter& w, const Gen8JpegHuffman& table);

struct Gen8JpegQuant {
  uint8_t type = 0;               // 0 Y, 1 Cb, 2 Cr, 3 alpha
  uint8_t raster[64] = {};        // in raster order (gen8_mpeg2_raster_from_zigzag turns a DQT table's zig-zag order into it)
};

struct Gen8JpegScan {
  uint32_t offset = 0;            // of the scan data from the indirect base
  uint32_t size = 0;
  uint32_t mcu_column = 0, mcu_row = 0;   // the first MCU, 13 bits each
  bool interleaved = false;
  uint8_t components = 0;         // mask of the scan's components (bit 0 Y, 1 Cb, 2 Cr), not 0
  uint32_t mcu_count = 0;         // 1 to 2^26 - 1
  uint16_t restart_interval = 0;
};
[[nodiscard]] MemStatus gen8_mfd_jpeg_bsd_object(IntelMemCommandWriter& w, const Gen8JpegScan& scan);

struct Gen8JpegDecode {
  Gen8JpegPicture picture;
  Gen8MfxSurface output;          // three planes: interleaved_chroma false, Cb and Cr row offsets
  uint64_t output_address = 0;
  Gen8MfxAddress bitstream;
  uint64_t bitstream_end = 0;
  ArrayView<const Gen8JpegHuffman> huffman;   // 1 or 2 tables, distinct IDs
  ArrayView<const Gen8JpegQuant> quant;       // 1 to 4, distinct types
  ArrayView<const Gen8JpegScan> scans;
};
[[nodiscard]] uint64_t gen8_mfx_jpeg_picture_dwords(const Gen8JpegDecode& decode);
// Flush with invalidate, pipe mode (pre-deblocking output), surface, indirect base, buffers, picture state, the Huffman tables, the
// quantiser tables, a BSD object per scan, flush.
[[nodiscard]] MemStatus gen8_mfx_jpeg_picture(IntelMemCommandWriter& w, const Gen8JpegDecode& decode);

// ---------------------------------------------------------------- VP8

struct Gen8Vp8Picture {
  uint32_t width_mbs = 0, height_mbs = 0;   // 1 to 256
  // DW2
  uint8_t log2_partitions = 0;              // token partitions: 1, 2, 4, 8
  uint8_t sharpness = 0;                    // 3 bits
  bool altref_sign_bias = false, golden_sign_bias = false;
  bool mode_ref_lf_delta = false;
  bool mb_no_coeff_skip = false;
  bool update_mb_segment_map = false;
  bool segmentation = false;
  bool segment_stream_in = false, segment_stream_out = false;
  bool key_frame = false;
  bool simple_filter = false;               // filter_type
  bool chroma_full_pixel = false;           // version 3
  bool bilinear_mc = false;                 // McFilterSelect: version 1 to 3
  uint8_t filter_level[4] = {};             // per segment, 6 bits (segment 0 without segmentation)
  // Per segment: Y1 DC, Y1 AC, UV DC, UV AC, Y2 DC, Y2 AC (9 bits each).
  uint16_t quant[4][6] = {};
  Gen8MfxAddress coeff_probs;               // the coefficient probability buffer (64-byte aligned)
  uint8_t segment_tree_probs[3] = {};
  uint8_t prob_skip_false = 0, prob_intra = 0, prob_last = 0, prob_golden = 0;
  uint8_t y_mode_probs[4] = {};
  uint8_t uv_mode_probs[3] = {};
  uint8_t mv_probs[2][19] = {};
  int8_t ref_lf_delta[4] = {};              // intra, last, golden, altref: -63 to 63
  int8_t mode_lf_delta[4] = {};             // B_PRED, ZEROMV, NEAREST/NEAR/NEW, SPLITMV
  Gen8MfxAddress segmentation_map;
};
[[nodiscard]] MemStatus gen8_mfx_vp8_pic_state(IntelMemCommandWriter& w, const Gen8Vp8Picture& picture);

struct Gen8Vp8Partitions {
  uint8_t bool_count = 0;         // partition 0's bool decoder state after the frame header: bit count (5 bits)
  uint8_t bool_range = 0;
  uint8_t bool_value = 0;
  uint8_t first_mb_bit = 0;       // bit offset of the first macroblock (3 bits)
  uint32_t offset[9] = {};        // partition 0, then the token partitions, from the indirect base
  uint32_t size[9] = {};          // bytes, 24 bits
};
// MFD_VP8_BSD_OBJECT for `picture`'s 1 << log2_partitions token partitions (the rest written 0).
[[nodiscard]] MemStatus gen8_mfd_vp8_bsd_object(IntelMemCommandWriter& w, const Gen8Vp8Picture& picture, const Gen8Vp8Partitions& partitions);

struct Gen8Vp8Decode {
  Gen8Vp8Picture picture;
  Gen8MfxSurface output;
  uint64_t output_address = 0;
  uint64_t references[3] = {};    // last, golden, altref in slots 0 to 2 (0: none); empty slots get the first one given, or the output
  Gen8MfxAddress bitstream;
  uint64_t bitstream_end = 0;
  uint64_t intra_row = 0, deblocking_row = 0, bsd_mpc_row = 0, mpr_row = 0;   // gen8_mfx_scratch(Vp8, ...)
  Gen8Vp8Partitions partitions;
};
[[nodiscard]] uint64_t gen8_mfx_vp8_picture_dwords(const Gen8Vp8Decode& decode);
// Flush with invalidate, pipe mode (post-deblocking when a filter level in use is not 0), surface, buffers, indirect base (before the
// picture state, 13.3), BSP, picture state, BSD object, flush.
[[nodiscard]] MemStatus gen8_mfx_vp8_picture(IntelMemCommandWriter& w, const Gen8Vp8Decode& decode);

}  // namespace hardware::intel_gen8
