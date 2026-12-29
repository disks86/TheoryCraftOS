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

// AVC (H.264) decode on the MFX engine (docs/Hardware/Intel/Gen8Broadwell.md 13.2; fields from Gen8Broadwell.VideoCommands.md).
//
//  - The picture state: MFX_QM_STATE per scaling list (the 8x8 lists only with transform_8x8_mode), MFD_AVC_PICID_STATE and
//    MFX_AVC_IMG_STATE (with the encode fields 13.4 needs, see Gen8AvcImgEncode).
//  - The slice state: MFX_AVC_DIRECTMODE_STATE, MFX_AVC_REF_IDX_STATE per list used, MFX_AVC_WEIGHTOFFSET_STATE for explicit weighted
//    prediction, MFX_AVC_SLICE_STATE with the next slice's position, MFD_AVC_BSD_OBJECT.
//  - gen8_mfx_avc_picture: one whole picture in the order of 13.1 and 13.2, with the phantom slice in front when the first slice does
//    not start at macroblock 0, and the output (pre- or post-deblocking) chosen from the slices' deblocking indicators.
//
// Every emitter checks its arguments before it writes its first dword (BadArgument) and reports a full writer as NoSpace; the picture
// emitter checks the whole picture before it writes anything.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Mfx.hpp"

namespace hardware::intel_gen8 {

enum class Gen8AvcStructure : uint8_t { Frame = 0, TopField = 1, BottomField = 3 };

struct Gen8AvcPicture {
  uint32_t width_mbs = 0;                // 1 to 256
  uint32_t height_mbs = 0;               // frame height in macroblocks, 1 to 256 (even unless frame_mbs_only)
  Gen8AvcStructure structure = Gen8AvcStructure::Frame;
  int8_t chroma_qp_offset = 0;           // chroma_qp_index_offset, -12 to 12
  int8_t second_chroma_qp_offset = 0;    // second_chroma_qp_index_offset, -12 to 12
  bool weighted_pred = false;            // weighted_pred_flag
  uint8_t weighted_bipred_idc = 0;       // 0 default, 1 explicit, 2 implicit
  uint8_t chroma_format_idc = 1;         // 0 monochrome, 1 4:2:0 (4:2:2 and 4:4:4 are not supported by the engine)
  bool cabac = false;                    // entropy_coding_mode_flag
  bool reference = true;                 // nal_ref_idc != 0 (DW4 bit 6 is the inverse)
  bool constrained_intra_pred = false;
  bool direct_8x8_inference = false;
  bool transform_8x8 = false;            // transform_8x8_mode_flag
  bool frame_mbs_only = true;
  bool mb_adaptive_frame_field = false;  // the MBAFF frame bit is this and a frame picture
};

// The fields of MFX_AVC_IMG_STATE that only the encoder (PAK, 13.4) uses; zero for decode.
struct Gen8AvcImgEncode {
  uint16_t min_frame_size = 0;           // DW4 31:16, in the units of min_frame_size_units
  bool mb_stat_enabled = false;          // DW4 bit 15
  bool mv_unpacked = false;              // DW4 bit 12
  bool mb_mv_format_follow = false;      // DW4 bit 8
  bool trellis_quantization = false;     // DW5 bit 31
  uint8_t trellis_rounding = 0;          // DW5 30:28 (0 to 6)
  bool trellis_chroma_disable = false;   // DW5 bit 27
  bool non_first_pass = false;           // DW5 bit 16
  uint8_t min_frame_size_units = 0;      // DW5 11:10
  bool mb_rate_control = false;          // DW5 bit 9
  bool force_ipcm_mask = false;          // DW5 bit 7
  bool frame_size_under_mask = false;    // DW5 bit 3 (report frames below the minimum)
  bool frame_size_over_mask = false;     // DW5 bit 2
  bool inter_mb_max_size_mask = false;   // DW5 bit 1
  bool intra_mb_max_size_mask = false;   // DW5 bit 0
  uint16_t inter_mb_max_size = 0;        // DW6 27:16 (12 bits)
  uint16_t intra_mb_max_size = 0;        // DW6 11:0
  bool top_mb_trans_8x8 = false;         // DW7 bit 0
  uint8_t slice_delta_qp_max[4] = {};    // DW8
  uint8_t slice_delta_qp_min[4] = {};    // DW9
  uint16_t frame_bitrate_max = 0;        // DW10 29:16 (14 bits)
  bool frame_bitrate_max_kilobytes = false, frame_bitrate_max_new_mode = false;
  uint16_t frame_bitrate_min = 0;        // DW10 13:0
  bool frame_bitrate_min_kilobytes = false, frame_bitrate_min_new_mode = false;
  bool slice_stats_stream_out = false;   // DW11 bit 31
  uint16_t frame_bitrate_max_delta = 0;  // DW11 30:16 (15 bits)
  uint16_t frame_bitrate_min_delta = 0;  // DW11 14:0
  // DW13 to DW16: the sequence and picture parameters the PAK writes into the stream's conformance checks.
  bool mmco5 = false;                    // DW13 bit 29
  uint8_t num_ref_frames = 0;            // 5 bits
  uint8_t active_refs_l1 = 0, active_refs_l0 = 0;   // 6 bits each
  uint8_t initial_qp = 0;                // 0 to 51
  uint8_t log2_max_poc_lsb_minus4 = 0, log2_max_frame_num_minus4 = 0;   // 0 to 12
  bool deblocking_filter_control_present = false;
  uint8_t num_slice_groups_minus1 = 0;   // 3 bits
  bool redundant_pic_cnt_present = false;
  uint8_t slice_group_map_type = 0;      // 3 bits
  uint8_t pic_order_cnt_type = 0;        // 0 to 2
  bool delta_pic_order_always_zero = false;
  bool pic_order_present = false;        // bottom_field_pic_order_in_frame_present_flag
  uint16_t frame_num = 0;                // DW15 31:16
  uint16_t slice_group_change_rate = 0;  // DW15 15:0
  bool inter_view_order_disable = false; // DW16 (MVC)
  uint8_t max_view_idx_l1 = 0, max_view_idx_l0 = 0;   // 4 bits each
  uint16_t current_view_id = 0;          // 10 bits
};

// MFX_AVC_IMG_STATE. `encode` null for decode (DW5 to DW16 zero).
[[nodiscard]] MemStatus gen8_mfx_avc_img_state(IntelMemCommandWriter& w, const Gen8AvcPicture& picture, const Gen8AvcImgEncode* encode);

// The six 4x4 lists (intra Y, Cb, Cr, then inter Y, Cb, Cr) and the two 8x8 lists (intra Y, inter Y), each in the order the bitstream
// and VA-API give them.
struct Gen8AvcScalingLists {
  uint8_t list4x4[6][16];
  uint8_t list8x8[2][64];
};
// The flat lists (every entry 16) of a stream that codes none.
void gen8_avc_flat_scaling_lists(Gen8AvcScalingLists* lists);
// MFX_QM_STATE type 0 (4x4 intra: Y, Cb, Cr), type 1 (4x4 inter), and with transform_8x8 type 2 (8x8 intra) and 3 (8x8 inter).
[[nodiscard]] MemStatus gen8_mfx_avc_qm(IntelMemCommandWriter& w, const Gen8AvcScalingLists& lists, bool transform_8x8);

// MFD_AVC_PICID_STATE: `remapping` true enables the 16-bit picture IDs (DW1 = 0).
[[nodiscard]] MemStatus gen8_mfd_avc_picid_state(IntelMemCommandWriter& w, bool remapping, const uint16_t (&picture_ids)[16]);

struct Gen8AvcDirectMode {
  uint64_t references[16] = {};          // direct-MV buffer of each reference slot (64-byte aligned)
  uint8_t references_mocs = 0;
  uint64_t current = 0;                  // the current picture's direct-MV buffer (written)
  uint8_t current_mocs = 0;
  int32_t poc[16][2] = {};               // top and bottom POC of each slot
  int32_t current_poc[2] = {};
};
[[nodiscard]] MemStatus gen8_mfx_avc_directmode_state(IntelMemCommandWriter& w, const Gen8AvcDirectMode& direct);

// A reference list entry (13.2): bit 6 long-term, bit 5 frame, bits 4:1 slot, bit 0 bottom field.
inline constexpr uint8_t kGen8AvcRefUnused = 0xff;
[[nodiscard]] constexpr uint8_t gen8_avc_ref_entry(uint32_t slot, bool long_term, bool frame, bool bottom) {
  return static_cast<uint8_t>((long_term ? 1u << 6 : 0u) | (frame ? 1u << 5 : 0u) | ((slot & 15u) << 1) | (bottom ? 1u : 0u));
}
// MFX_AVC_REF_IDX_STATE for list 0 or 1: 32 entries, each kGen8AvcRefUnused or an entry of gen8_avc_ref_entry.
[[nodiscard]] MemStatus gen8_mfx_avc_ref_idx_state(IntelMemCommandWriter& w, uint32_t list, const uint8_t (&entries)[32]);

// One list's table: per entry luma weight, luma offset, Cb weight, Cb offset, Cr weight, Cr offset.
struct Gen8AvcWeightTable {
  int16_t entries[32][6] = {};
};
[[nodiscard]] MemStatus gen8_mfx_avc_weightoffset_state(IntelMemCommandWriter& w, uint32_t list, const Gen8AvcWeightTable& table);

enum class Gen8AvcSliceType : uint8_t { P = 0, B = 1, I = 2 };
// The H.264 slice_type (0 to 9) to the engine's: SP is decoded as P, SI as I.
[[nodiscard]] bool gen8_avc_slice_type(uint32_t h264_slice_type, Gen8AvcSliceType* out);

struct Gen8AvcSlice {
  Gen8AvcSliceType type = Gen8AvcSliceType::I;
  uint8_t num_ref_idx_l0 = 0, num_ref_idx_l1 = 0;   // active entries (num_ref_idx_lX_active_minus1 + 1), 1 to 32 where used
  uint8_t luma_log2_weight_denom = 0, chroma_log2_weight_denom = 0;   // 0 to 7
  bool direct_spatial_mv_pred = false;
  uint8_t disable_deblocking_filter_idc = 0;        // 0 to 2
  uint8_t cabac_init_idc = 0;                       // 0 to 2
  uint8_t qp = 26;                                  // SliceQPY, 0 to 51
  int8_t alpha_c0_offset_div2 = 0, beta_offset_div2 = 0;   // -6 to 6
  uint32_t first_mb_in_slice = 0;                   // in macroblock pairs for an MBAFF frame
  // The slice in the bitstream buffer.
  uint32_t offset = 0;                              // of the slice NAL unit from the indirect base
  uint32_t size = 0;                                // bytes of slice data
  uint32_t header_bits = 0;                         // bit offset of the first macroblock in the NAL payload, emulation bytes removed
  uint8_t ref_list[2][32] = {};                     // the entries of RefPicList0 / RefPicList1 (kGen8AvcRefUnused past the end)
  const Gen8AvcWeightTable* weights[2] = {};        // explicit weighted prediction: l0 (P and B), l1 (B)
};

// The position of a slice's first macroblock in the picture: column, and row in the picture's own rows (field rows for a field
// picture; an MBAFF frame counts pairs, so its rows step by two).
struct Gen8AvcPosition {
  uint32_t column = 0, row = 0;
};
[[nodiscard]] Gen8AvcPosition gen8_avc_slice_position(const Gen8AvcPicture& picture, uint32_t first_mb_in_slice);
// The row after the picture's last row (the "picture end" given as the last slice's next position).
[[nodiscard]] uint32_t gen8_avc_picture_rows(const Gen8AvcPicture& picture);

// The fields of MFX_AVC_SLICE_STATE that only the encoder (PAK, 13.4) uses: DW6 to DW10.
struct Gen8AvcSliceEncode {
  // DW6
  bool rate_control_counter = false, reset_rate_control_counter = false;
  uint8_t rc_trigger_mode = 0;              // 0 always, 1 gentle, 2 loose
  uint8_t rc_stable_tolerance = 0;          // 4 bits
  bool rc_panic = false, rc_panic_cbp = false;
  bool direct_conversion_disable = false, skip_conversion_disable = false;
  bool header_insertion = false;            // bit 17: the slice batch inserts headers
  bool slice_data_insertion = false;        // bit 16
  bool tail_insertion = false;              // bit 15
  bool emulation_byte_insert = false;       // bit 13
  bool cabac_zero_word_insert = false;      // bit 12
  uint8_t slice_id = 0;                     // 4 bits
  uint8_t stream_id = 0;                    // 2 bits
  uint32_t pak_bse_offset = 0;              // DW7: the slice's start in the PAK-BSE object (29 bits)
  // DW8
  uint8_t qp_max_negative = 0, qp_max_positive = 0;
  uint8_t shrink_resistance = 0, shrink_init = 0, grow_resistance = 0, grow_init = 0;   // 4 bits each
  // DW9
  bool round_inter_enable = false;
  uint8_t round_inter = 0;                  // 3 bits: (n + 1) / 16
  bool round_intra_enable = false;
  uint8_t round_intra = 0;
  uint8_t correct[6] = {};                  // 4 bits each, correct1 in bits 3:0
  uint8_t clamp[8] = {};                    // DW10, 4 bits each, cv0 in bits 3:0
};

// MFX_AVC_SLICE_STATE for `slice` of `picture`, `next` the next slice's first macroblock (or the picture end for the last one).
// `encode` null for decode (DW6 holds only the last-slice bit, DW7 to DW10 zero). The slice's bitstream fields are not read here.
[[nodiscard]] MemStatus gen8_mfx_avc_slice_state(IntelMemCommandWriter& w, const Gen8AvcPicture& picture, const Gen8AvcSlice& slice,
                                                 Gen8AvcPosition next, bool last, const Gen8AvcSliceEncode* encode = nullptr);
// MFD_AVC_BSD_OBJECT for `slice`; the first macroblock's byte is rounded up for CABAC (cabac_alignment_one_bit).
[[nodiscard]] MemStatus gen8_mfd_avc_bsd_object(IntelMemCommandWriter& w, const Gen8AvcPicture& picture, const Gen8AvcSlice& slice, bool last);
// The phantom slice of 13.2: a slice state covering macroblocks 0 up to `first` and a BSD object of length 0.
[[nodiscard]] MemStatus gen8_mfx_avc_phantom_slice(IntelMemCommandWriter& w, const Gen8AvcPicture& picture, Gen8AvcPosition first);

struct Gen8AvcDecode {
  Gen8AvcPicture picture;
  Gen8MfxSurface output;                 // NV12 (or monochrome), surface ID 0
  uint64_t output_address = 0;
  uint64_t references[16] = {};          // reference pictures per slot (0: slot unused)
  uint8_t references_mocs = 0;
  Gen8MfxAddress bitstream;
  uint64_t bitstream_end = 0;
  // Scratch from gen8_mfx_scratch(Avc, ...): the row stores (64-byte aligned).
  uint64_t intra_row = 0, deblocking_row = 0, bsd_mpc_row = 0, mpr_row = 0;
  const Gen8AvcScalingLists* scaling = nullptr;   // null: flat
  bool picture_id_remapping = true;
  uint16_t picture_ids[16] = {};
  Gen8AvcDirectMode direct;              // the direct-MV buffers and POCs (slots of `references`)
  ArrayView<const Gen8AvcSlice> slices;
};
// The dwords gen8_mfx_avc_picture writes for `decode` (0 when it would refuse it).
[[nodiscard]] uint64_t gen8_mfx_avc_picture_dwords(const Gen8AvcDecode& decode);
// One AVC picture: flush with invalidate, pipe mode, surface, buffers, indirect base, BSP, QM, PICID, IMG; the phantom slice if the
// first slice does not start at macroblock 0; per slice the direct mode, reference lists, weight tables, slice state and BSD object;
// the closing flush. Empty reference slots get the first slot in use (or the output picture), so that no slot points at an unmapped
// address; the same for direct-MV slots, which get the current picture's buffer. BadArgument for no slices, slices out of order or
// outside the picture, or any field the emitters refuse; NoSpace when the writer cannot hold the whole picture. Nothing is written on
// a refusal.
[[nodiscard]] MemStatus gen8_mfx_avc_picture(IntelMemCommandWriter& w, const Gen8AvcDecode& decode);

}  // namespace hardware::intel_gen8
