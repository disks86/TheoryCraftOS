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

// Long-format AVC (H.264) decode on the MFX pipe (docs/Hardware/Intel/XeHPG.VideoProgramming.md section 3), the picture and slice
// commands of one picture inside an XeHpgVideoFrame (IntelXeHpgVideo.hpp):
//
//  picture: MFX_PIPE_MODE_SELECT (decode, AVC, VLD, long format; pre- or post-deblocking output) between the frame's MFX_WAITs,
//           MFX_SURFACE_STATE (the NV12 destination), MFX_PIPE_BUF_ADDR_STATE (destination, row stores, 16 reference frame stores),
//           MFX_IND_OBJ_BASE_ADDR_STATE (the bitstream), MFX_BSP_BUF_BASE_ADDR_STATE (BSD/MPC and MPR row stores),
//           MFD_AVC_PICID_STATE (no remapping: the frame store ID is the DPB slot), MFX_AVC_IMG_STATE, MFX_QM_STATE four times
//           (intra / inter 4x4, intra / inter 8x8) and MFX_AVC_DIRECTMODE_STATE (the MV buffers of the slots and of the picture, the
//           POC list);
//  slices:  a phantom slice (MFX_AVC_SLICE_STATE from macroblock 0 and a zero-length MFD_AVC_BSD_OBJECT) when the first slice does
//           not start at macroblock 0; per slice MFX_AVC_REF_IDX_STATE (list 0 for P, both lists for B), MFX_AVC_WEIGHTOFFSET_STATE
//           when the weights are explicit (list 0 for P with weighted_pred_flag, both lists for B with weighted_bipred_idc 1), then
//           MFX_AVC_SLICE_STATE and MFD_AVC_BSD_OBJECT.
//
// The inputs are the H.264 syntax elements (SPS, PPS, slice header) as a parser has them, with the reference picture lists already
// built (8.2.4) and the scaling lists already resolved by the fall-back rules (7.4.2.1.1) in the order the bitstream codes them. Every
// call checks everything first and then writes whole or nothing: BadArgument for an input against H.264 or a command field, NoSpace
// when the writer is short, NotReady when the frame is not at the step (XeHpgVideoFrame's rules).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideo.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xehpg {

inline constexpr uint32_t kAvcFrameStores = 16;          // DPB slots = frame store IDs (MFX_PIPE_BUF_ADDR_STATE references)
inline constexpr uint32_t kAvcListEntries = 32;          // reference list entries per list (MFX_AVC_REF_IDX_STATE)
inline constexpr uint32_t kAvcUvRowAlignment = 16;       // the chroma plane's start row (MFX_SURFACE_STATE Y offset for Cb / Cr)
inline constexpr uint32_t kAvcRefEntryUnused = 0x80;     // MFX_AVC_REF_IDX_STATE: an entry past the active ones (non-existing)
inline constexpr uint32_t kAvcPictureDwords = 6 + 65 + 26 + 10 + 10 + 21 + 4 * 18 + 71;   // the picture commands after the pipe mode

enum class AvcPictureStructure : uint8_t { Frame, TopField, BottomField };

// An NV12 surface: the luma plane at `address` (64-byte aligned), the interleaved Cb/Cr plane `uv_row` rows below it.
struct AvcSurface {
  uint64_t address = 0;
  uint32_t pitch = 0;             // bytes per row (1 to 2^17)
  uint32_t width = 0, height = 0; // pixels (1 to 16384)
  uint32_t uv_row = 0;            // a multiple of 16, at least `height`
  bool tiled = false;             // Y-major tiled (Tile4) rather than linear
};
struct VideoBuffer {
  uint64_t address = 0;           // 64-byte aligned, below 2^48
  uint64_t bytes = 0;
};

// The effective scaling lists (after the fall-back rules), in the zig-zag order of the bitstream; flat 16 where none is coded.
struct AvcScalingLists {
  uint8_t list4x4[6][16];         // Intra Y, Cb, Cr, Inter Y, Cb, Cr
  uint8_t list8x8[2][64];         // Intra Y, Inter Y
};

struct AvcPictureParams {
  // SPS.
  uint16_t width_mbs = 0;                     // PicWidthInMbs
  uint16_t height_mbs = 0;                    // FrameHeightInMbs (of the frame, also when this picture is a field)
  uint8_t chroma_format_idc = 1;              // 0 (monochrome) or 1 (4:2:0): MFX decodes no other
  bool frame_mbs_only = true;
  bool mb_adaptive_frame_field = false;
  bool direct_8x8_inference = false;
  uint8_t log2_max_frame_num_minus4 = 0;      // 0 to 12
  uint8_t pic_order_cnt_type = 0;             // 0 to 2
  uint8_t log2_max_pic_order_cnt_lsb_minus4 = 0;   // 0 to 12
  bool delta_pic_order_always_zero = false;
  // PPS.
  bool entropy_coding_mode = false;           // CABAC
  bool bottom_field_pic_order_in_frame_present = false;
  uint8_t num_slice_groups_minus1 = 0;        // 0 to 7
  uint8_t slice_group_map_type = 0;           // 0 to 6
  uint16_t slice_group_change_rate_minus1 = 0;
  uint8_t num_ref_idx_l0_default_active_minus1 = 0, num_ref_idx_l1_default_active_minus1 = 0;   // 0 to 31
  bool weighted_pred = false;
  uint8_t weighted_bipred_idc = 0;            // 0 to 2
  int8_t pic_init_qp_minus26 = 0;             // -26 to 25
  int8_t chroma_qp_index_offset = 0, second_chroma_qp_index_offset = 0;   // -12 to 12
  bool deblocking_filter_control_present = false;
  bool constrained_intra_pred = false;
  bool redundant_pic_cnt_present = false;
  bool transform_8x8_mode = false;
  AvcScalingLists scaling{};
  // This picture.
  AvcPictureStructure structure = AvcPictureStructure::Frame;
  bool reference = true;                      // nal_ref_idc != 0
  uint16_t frame_num = 0;
  int32_t top_poc = 0, bottom_poc = 0;
  bool deblocking = true;                     // write the post-deblocking output (false: the pre-deblocking one, no slice filters)
};

// One DPB slot (frame store).
struct AvcReference {
  bool present = false;
  uint64_t surface = 0;                       // the decoded picture (same layout as the destination), 64-byte aligned
  uint64_t mv_buffer = 0;                     // its direct-mode MV buffer, 64-byte aligned
  bool long_term = false;
  bool top_used = false, bottom_used = false; // which fields are used for reference
  int32_t top_poc = 0, bottom_poc = 0;
};

struct AvcDecodeTarget {
  AvcSurface output;
  VideoBuffer mv_buffer;                        // the picture's direct-mode MV buffer (avc_buffer_size DirectMvPerPicture)
  VideoBuffer bitstream;                        // the slice data base and its size
  VideoBuffer deblocking_row_store, intra_row_store, bsd_mpc_row_store, mpr_row_store;   // avc_buffer_size, each
  uint8_t mocs = 0;                           // MEMORYADDRESSATTRIBUTES MOCS of every buffer (0 to 127)
};

struct AvcRefPic {
  uint8_t slot = 0;                           // the DPB slot (frame store ID)
  bool field = false;                         // a field reference (field pictures)
  bool bottom = false;                        // the bottom field
};

struct AvcSliceParams {
  uint8_t slice_type = 2;                     // slice_type 0 to 9 (P, B, I, SP, SI, and +5)
  uint32_t first_mb_in_slice = 0;
  uint32_t data_offset = 0;                   // the slice NAL unit's payload from the bitstream base (below 2^29)
  uint32_t data_bytes = 0;
  uint32_t header_bits = 0;                   // bits from data_offset to the first macroblock (the slice header, emulation bytes counted)
  int8_t slice_qp_delta = 0;
  uint8_t cabac_init_idc = 0;                 // 0 to 2
  uint8_t disable_deblocking_filter_idc = 0;  // 0 to 2
  int8_t slice_alpha_c0_offset_div2 = 0, slice_beta_offset_div2 = 0;   // -6 to 6
  bool direct_spatial_mv_pred = false;
  uint8_t num_ref_idx_l0_active_minus1 = 0, num_ref_idx_l1_active_minus1 = 0;   // 0 to 31
  AvcRefPic ref_list[2][kAvcListEntries];
  uint8_t luma_log2_weight_denom = 0, chroma_log2_weight_denom = 0;   // 0 to 7
  int16_t weights[2][kAvcListEntries][3][2] = {};   // [list][entry][Y, Cb, Cr][weight, offset]
};

// The MFX slice type (0 P, 1 B, 2 I) of a slice_type; 0xff for one above 9.
uint8_t avc_mfx_slice_type(uint8_t slice_type);
// One MFX_AVC_REF_IDX_STATE entry: bit 0 bottom field, bits 4:1 frame store, bit 5 field, bit 6 long term.
uint8_t avc_ref_idx_entry(const AvcRefPic& ref, bool long_term);
// The H.264 zig-zag (frame) scans: element i of a list in bitstream order is at raster position kAvcZigzag4x4[i] / kAvcZigzag8x8[i].
extern const uint8_t kAvcZigzag4x4[16];
extern const uint8_t kAvcZigzag8x8[64];

// Section 3 steps 1 to 13: the pipe-mode select (through the frame, which brackets it with MFX_WAIT) and the picture commands. `dpb` has
// kAvcFrameStores entries.
[[nodiscard]] XeHpgStatus emit_avc_picture(XeHpgVideoFrame& frame, intel_mem::IntelMemCommandWriter& w, const AvcPictureParams& picture,
                                           ArrayView<const AvcReference> dpb, const AvcDecodeTarget& target);
// The slice commands of the picture, in decoding order (first_mb_in_slice increasing). After emit_avc_picture.
[[nodiscard]] XeHpgStatus emit_avc_slices(XeHpgVideoFrame& frame, intel_mem::IntelMemCommandWriter& w, const AvcPictureParams& picture,
                                          ArrayView<const AvcReference> dpb, const AvcDecodeTarget& target,
                                          ArrayView<const AvcSliceParams> slices);
// Dwords emit_avc_slices writes for `slices` (0 for an empty list or a slice type above 9).
uint64_t avc_slice_dwords(const AvcPictureParams& picture, ArrayView<const AvcSliceParams> slices);

// The single commands, for tests and other users (each checks its inputs; `out` is the command's whole length).
[[nodiscard]] XeHpgStatus encode_avc_pipe_mode_select(const AvcPictureParams& picture, ArrayView<uint32_t> out);
[[nodiscard]] XeHpgStatus encode_avc_img_state(const AvcPictureParams& picture, ArrayView<const AvcReference> dpb, ArrayView<uint32_t> out);
[[nodiscard]] XeHpgStatus encode_avc_slice_state(const AvcPictureParams& picture, const AvcSliceParams& slice, uint32_t start_mb,
                                                 uint32_t next_mb, bool last, ArrayView<uint32_t> out);

}  // namespace hardware::intel_xehpg
