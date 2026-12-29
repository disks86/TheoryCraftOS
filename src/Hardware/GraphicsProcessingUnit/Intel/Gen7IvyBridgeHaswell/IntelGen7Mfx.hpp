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

// The decode batches of the video (BSD) engine's MFX pipeline, docs/Hardware/Intel/Gen7IvyBridgeHaswell.Video.md sections 1 to 4
// and 6, over the generated layouts of the MediaCommands companion (IntelGen7MediaLayouts.hpp):
//
//  - the command forms of each chip (Ivy Bridge and Bay Trail; Haswell before B0 with the short buffer-address forms; Haswell B0
//    and later with the long forms) and the scratch-buffer sizes of section 2 for every codec;
//  - the common commands (MI_FLUSH_DW with the video-cache invalidate, PIPE_MODE_SELECT, SURFACE_STATE, PIPE_BUF_ADDR_STATE,
//    IND_OBJ_BASE_ADDR_STATE, BSP_BUF_BASE_ADDR_STATE, QM_STATE), each checked against its field widths and written whole or not
//    at all;
//  - AVC: AVC_IMG_STATE, AVC_DIRECTMODE_STATE in both forms, AVC_REF_IDX_STATE entries, AVC_WEIGHTOFFSET_STATE, AVC_SLICE_STATE,
//    MFD_AVC_BSD_OBJECT, the phantom slices, and the whole picture batch of section 3;
//  - MPEG-2: MPEG2_PIC_STATE, the reference-slot rules, the field-position workaround, the slice length rule of each chip,
//    MFD_MPEG2_BSD_OBJECT, and the picture batch of section 4;
//  - JPEG: the Ivy Bridge workaround picture (an AVC decode of one macroblock), JPEG_PIC_STATE with the block counts,
//    JPEG_HUFF_TABLE_STATE, MFD_JPEG_BSD_OBJECT, and the picture batch of section 6.
//
// Every builder validates the whole job first and then checks for room, so a failed call leaves the writer as it was. Addresses
// are graphics addresses in the 32-bit space the engine uses on Gen7; the memory-object control bits are left 0 (the cacheability
// of the page-table entry), as the source does.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

// Section 1 "Haswell stepping and command lengths": which buffer-address forms the engine takes.
enum class MfxForm : uint8_t {
  Gen7,          // Ivy Bridge, Bay Trail
  Gen75Short,    // Haswell before B0 (PCI revision below 2): Gen7.5 picture states, Ivy Bridge buffer-address forms
  Gen75Long,     // Haswell B0 and later: the long forms with 64-bit addresses and attribute dwords
};
MfxForm mfx_form(const Gen7Variant& variant);
inline bool mfx_gen75(MfxForm form) { return form != MfxForm::Gen7; }
inline bool mfx_long(MfxForm form) { return form == MfxForm::Gen75Long; }

namespace mfx {
// Command lengths in dwords as the source emits them (section 1 and the codec sections). Where Mesa's description file gives
// another length (AVC_IMG_STATE, AVC_SLICE_STATE, QM_STATE, MPEG2_PIC_STATE, JPEG_HUFF_TABLE_STATE), the field placement and the
// source agree on these.
inline constexpr uint32_t kFlushDwords = 4;
inline constexpr uint32_t kPipeModeSelectDwords = 5;
inline constexpr uint32_t kSurfaceStateDwords = 6;
inline constexpr uint32_t kPipeBufShortDwords = 24, kPipeBufLongDwords = 61;
inline constexpr uint32_t kIndObjShortDwords = 11, kIndObjLongDwords = 26;
inline constexpr uint32_t kBspShortDwords = 4, kBspLongDwords = 10;
inline constexpr uint32_t kQmStateDwords = 18;
inline constexpr uint32_t kAvcImgStateGen7Dwords = 16, kAvcImgStateGen75Dwords = 17;
inline constexpr uint32_t kAvcDirectModeShortDwords = 69, kAvcDirectModeLongDwords = 71;
inline constexpr uint32_t kAvcRefIdxDwords = 10;
inline constexpr uint32_t kAvcWeightOffsetDwords = 98;
inline constexpr uint32_t kAvcSliceStateDwords = 11;
inline constexpr uint32_t kAvcBsdObjectDwords = 6;
inline constexpr uint32_t kMpeg2PicStateDwords = 13;
inline constexpr uint32_t kMpeg2BsdObjectDwords = 5;
inline constexpr uint32_t kJpegPicStateDwords = 3;
inline constexpr uint32_t kJpegHuffTableDwords = 53;
inline constexpr uint32_t kJpegBsdObjectDwords = 6;
inline constexpr uint32_t kBatchEndDwords = 2;   // MI_BATCH_BUFFER_END and at most one MI_NOOP to end on a quadword

inline constexpr uint32_t kMaxDimension = 4096;            // rule 6: pictures up to 4096 x 4096 on all three chips
inline constexpr uint32_t kMaxMbs = kMaxDimension / 16;
inline constexpr uint32_t kBitstreamBound = 0x80000000u;   // rule 7: the 2 GiB access upper bound
inline constexpr uint32_t kTileBytes = 4096, kYTileWidth = 128;
inline constexpr uint32_t kBufferAlign = 64;                // the address fields hold bits 31:6
inline constexpr uint32_t kScratchAlign = 4096;             // section 2: every buffer is 4 KiB aligned
inline constexpr uint32_t kReferenceSlots = 16;
inline constexpr uint32_t kRefIdxEntries = 32;
inline constexpr uint8_t kRefIdxUnused = 0xFF;

// Surface formats (SURFACE_STATE DW3 bits 31:28) of section 1's table.
inline constexpr uint32_t kFormatYcrcbNormal = 0, kFormatYcrcbSwapY = 3, kFormatPlanar420 = 4, kFormatPlanar411 = 5,
                          kFormatPlanar422 = 6, kFormatR8g8b8a8 = 9, kFormatMonochrome = 12;
// PIPE_MODE_SELECT standard select.
inline constexpr uint32_t kStandardMpeg2 = 0, kStandardVc1 = 1, kStandardAvc = 2, kStandardJpeg = 3;
// QM types.
inline constexpr uint32_t kQmAvc4x4Intra = 0, kQmAvc4x4Inter = 1, kQmAvc8x8Intra = 2, kQmAvc8x8Inter = 3;
inline constexpr uint32_t kQmMpeg2Intra = 0, kQmMpeg2NonIntra = 1;
}  // namespace mfx

// ---------------------------------------------------------------------------------------------------------- scratch buffers

enum class MfxCodec : uint8_t { Avc, Mpeg2, Vc1, Jpeg };

// Section 2: bytes of each scratch buffer, each rounded up to 4 KiB (0 = not used by the codec). `direct_mv` is per decoded
// surface (AVC: the top-field buffer; `direct_mv_bottom` the second buffer a field-decoded surface needs on Ivy Bridge and Bay
// Trail; VC-1: the frame buffer and the bottom-field buffer of an interlaced sequence).
struct MfxScratchSizes {
  uint32_t intra_row = 0, deblocking_row = 0, bsd_mpc_row = 0, mpr_row = 0, bitplane = 0;
  uint32_t direct_mv = 0, direct_mv_bottom = 0;
};
// `width_mbs`, `height_mbs`: the frame in macroblocks (1 to 256). `interlaced` (VC-1): the sequence is interlaced, which adds the
// bottom-field direct MV buffer counted in 32-line units and halves the bitplane height for field pictures. False for a size out
// of range.
[[nodiscard]] bool mfx_scratch_sizes(MfxCodec codec, const Gen7Variant& variant, uint32_t width_mbs, uint32_t height_mbs,
                                     bool interlaced, MfxScratchSizes* out);

// ---------------------------------------------------------------------------------------------------------- common commands

// MI_FLUSH_DW with the video pipeline cache invalidate (rule 2).
[[nodiscard]] intel_mem::MemStatus mfx_flush(intel_mem::IntelMemCommandWriter& w);
// MI_BATCH_BUFFER_END, with an MI_NOOP after it when the count would otherwise be odd.
[[nodiscard]] intel_mem::MemStatus mfx_batch_end(intel_mem::IntelMemCommandWriter& w);

// PIPE_MODE_SELECT for decode: long format, VLD mode, one output enabled. DW2 = 0, so no error makes the engine stop.
[[nodiscard]] intel_mem::MemStatus mfx_pipe_mode_select(intel_mem::IntelMemCommandWriter& w, uint32_t standard, bool post_deblocking,
                                                        bool pre_deblocking);

// A Y-tiled, Y-major surface (rule 4). NV12 is format kFormatPlanar420 with `interleave_chroma` (the CbCr plane begins at row
// `cb_row`, `cr_row` 0); the planar JPEG outputs have the interleave off and the Cb and Cr planes at rows `cb_row` and `cr_row`;
// monochrome has neither.
struct MfxSurface {
  uint32_t address = 0;
  uint32_t width = 0, height = 0;   // pixels
  uint32_t pitch = 0;               // bytes, a multiple of the 128-byte tile width
  uint32_t format = mfx::kFormatPlanar420;
  bool interleave_chroma = true;
  uint32_t cb_row = 0, cr_row = 0;
};
[[nodiscard]] intel_mem::MemStatus check_mfx_surface(const MfxSurface& surface);
[[nodiscard]] intel_mem::MemStatus mfx_surface_state(intel_mem::IntelMemCommandWriter& w, const MfxSurface& surface);

// PIPE_BUF_ADDR_STATE for decode (0 = not used). Every address is 64-byte aligned.
struct MfxPipeBuffers {
  uint32_t pre_deblocking = 0, post_deblocking = 0;
  uint32_t intra_row = 0, deblocking_row = 0;
  uint32_t reference[mfx::kReferenceSlots] = {};
};
[[nodiscard]] intel_mem::MemStatus mfx_pipe_buf_addr_state(intel_mem::IntelMemCommandWriter& w, MfxForm form, const MfxPipeBuffers& b);
// IND_OBJ_BASE_ADDR_STATE: the bitstream buffer (4 KiB aligned) and the 2 GiB bound; the encoder objects 0.
[[nodiscard]] intel_mem::MemStatus mfx_ind_obj_base_addr_state(intel_mem::IntelMemCommandWriter& w, MfxForm form, uint32_t bitstream);
// BSP_BUF_BASE_ADDR_STATE (0 = not used).
[[nodiscard]] intel_mem::MemStatus mfx_bsp_buf_base_addr_state(intel_mem::IntelMemCommandWriter& w, MfxForm form, uint32_t bsd_mpc_row,
                                                               uint32_t mpr_row, uint32_t bitplane);
// QM_STATE: `type` in DW1, at most 64 one-byte entries from DW2, padded with zeroes.
[[nodiscard]] intel_mem::MemStatus mfx_qm_state(intel_mem::IntelMemCommandWriter& w, uint32_t type, ArrayView<const uint8_t> entries);

// The 8x8 zigzag scan: kZigzag8x8[i] is the raster position of the i-th coefficient in scan order. `out[kZigzag8x8[i]] = in[i]`
// turns a matrix sent in zigzag order (MPEG-2, JPEG, H.264 8x8 frame scan) into raster order; kZigzag4x4 is the same for 4x4.
extern const uint8_t kZigzag8x8[64];
extern const uint8_t kZigzag4x4[16];
void zigzag_to_raster_8x8(const uint8_t in[64], uint8_t out[64]);
void zigzag_to_raster_4x4(const uint8_t in[16], uint8_t out[16]);

// ---------------------------------------------------------------------------------------------------------- AVC (section 3)

enum class AvcStructure : uint8_t { Frame, TopField, BottomField };

struct AvcPicture {
  uint32_t width_mbs = 0, height_mbs = 0;   // of the frame
  AvcStructure structure = AvcStructure::Frame;
  bool mbaff = false;                       // MbaffFrameFlag (a frame picture of an MBAFF sequence)
  bool frame_mbs_only = true;
  int32_t chroma_qp_index_offset = 0, second_chroma_qp_index_offset = 0;   // -12 .. 12
  bool weighted_pred = false;
  uint32_t weighted_bipred_idc = 0;         // 0, 1 explicit, 2 implicit
  uint32_t chroma_format_idc = 1;           // 0 monochrome or 1 4:2:0 (the engine takes no other)
  bool cabac = false;
  bool reference = true;                    // nal_ref_idc != 0
  bool constrained_intra_pred = false;
  bool direct_8x8_inference = false;
  bool transform_8x8_mode = false;
};
[[nodiscard]] intel_mem::MemStatus avc_img_state(intel_mem::IntelMemCommandWriter& w, MfxForm form, const AvcPicture& picture);

// One frame store of the engine's DPB (section 3 step 2): the slot a reference keeps while it stays in the DPB.
struct AvcFrameStore {
  bool used = false;
  uint32_t direct_mv_top = 0, direct_mv_bottom = 0;   // the bottom buffer 0 when the surface has none of its own
  int32_t poc_top = 0, poc_bottom = 0;
};
struct AvcDirectMode {
  AvcFrameStore slots[mfx::kReferenceSlots];
  uint32_t current_top = 0, current_bottom = 0;        // the current picture's direct MV buffers (bottom 0: the top one)
  int32_t current_poc_top = 0, current_poc_bottom = 0;
};
[[nodiscard]] intel_mem::MemStatus avc_directmode_state(intel_mem::IntelMemCommandWriter& w, MfxForm form, const AvcDirectMode& d);

// An AVC_REF_IDX_STATE entry: bit 6 long term, bit 5 a frame (both fields or none named), bits 4:1 the frame-store slot, bit 0
// a bottom field alone. A picture the stream marks "not used for reference" is entered as long term (the caller passes
// long_term). `avc_ref_idx_missing()` is the entry of a picture that is not in the DPB (bit 7, slot 0).
struct AvcRefPicture {
  uint8_t slot = 0;          // 0 .. 15
  bool long_term = false;
  bool frame = true;
  bool bottom_field = false;
};
[[nodiscard]] bool avc_ref_idx_entry(const AvcRefPicture& picture, uint8_t* out);
constexpr uint8_t avc_ref_idx_missing() { return 0x80; }
[[nodiscard]] intel_mem::MemStatus avc_ref_idx_state(intel_mem::IntelMemCommandWriter& w, uint32_t list,
                                                     const uint8_t entries[mfx::kRefIdxEntries]);

// One list of AVC_WEIGHTOFFSET_STATE: per entry luma weight, luma offset, Cb weight, Cb offset, Cr weight, Cr offset.
struct AvcWeightTable {
  int16_t entry[mfx::kRefIdxEntries][6] = {};
};
[[nodiscard]] intel_mem::MemStatus avc_weightoffset_state(intel_mem::IntelMemCommandWriter& w, uint32_t list, const AvcWeightTable& t);

struct AvcSlice {
  uint32_t slice_type = 2;                      // H.264 slice_type 0 .. 9 (taken % 5: 0 P, 1 B, 2 I, 3 SP, 4 SI)
  uint32_t first_mb = 0;                        // first_mb_in_slice
  uint32_t num_ref_idx_l0 = 0, num_ref_idx_l1 = 0;   // active counts (minus1 + 1), at most 32
  uint32_t luma_log2_weight_denom = 0, chroma_log2_weight_denom = 0;
  bool direct_spatial_mv_pred = false;
  uint32_t disable_deblocking_filter_idc = 0;
  uint32_t cabac_init_idc = 0;
  int32_t pic_init_qp = 26;                     // 26 + pic_init_qp_minus26
  int32_t slice_qp_delta = 0;
  int32_t slice_alpha_c0_offset_div2 = 0, slice_beta_offset_div2 = 0;
  // The slice in the bitstream buffer, as stored: its offset, its bytes from the slice NAL start to its end, and the bit offset of
  // the macroblock data from that offset (emulation-prevention bytes of the header counted).
  uint32_t data_offset = 0, data_size = 0, header_bit_offset = 0;
  uint8_t ref_list[2][mfx::kRefIdxEntries] = {};    // encoded AVC_REF_IDX_STATE entries; unused ones kRefIdxUnused
  AvcWeightTable weights[2];
};
// The engine's slice type (0 P, 1 B, 2 I): SP counts as P, SI as I.
uint32_t avc_engine_slice_type(uint32_t slice_type);
// The slice QP (26 + pic_init_qp_minus26 + slice_qp_delta), or -1 when it is out of 0 .. 51.
int32_t avc_slice_qp(const AvcSlice& slice);

// AVC_SLICE_STATE. `next` is the next slice of the picture, or null for the last (whose next position is row H, or H / 2 for a
// field picture, column 0). `references_bound` false forces both counts to 0 (rule 8).
[[nodiscard]] intel_mem::MemStatus avc_slice_state(intel_mem::IntelMemCommandWriter& w, const AvcPicture& picture, const AvcSlice& slice,
                                                   const AvcSlice* next, bool references_bound);
// MFD_AVC_BSD_OBJECT. With CABAC the macroblock bit offset is rounded up to a whole byte.
[[nodiscard]] intel_mem::MemStatus avc_bsd_object(intel_mem::IntelMemCommandWriter& w, const AvcPicture& picture, const AvcSlice& slice,
                                                  bool last_slice);
// The phantom slice before the first real slice (which starts at `first_real_mb`): AVC_SLICE_STATE with only the next position,
// then an all-zero MFD_AVC_BSD_OBJECT.
[[nodiscard]] intel_mem::MemStatus avc_phantom_head(intel_mem::IntelMemCommandWriter& w, const AvcPicture& picture, uint32_t first_real_mb);
// The phantom slice for a missing tail: it starts at row H (H / 2 for a field picture), column 0, with W x H (halved for a field
// picture) as its macroblock number, and next position 0.
[[nodiscard]] intel_mem::MemStatus avc_phantom_tail(intel_mem::IntelMemCommandWriter& w, const AvcPicture& picture);

// Scaling lists in raster order (section 3 step 4): the six 4x4 lists (intra Y, Cb, Cr, inter Y, Cb, Cr) and the two 8x8 luma
// lists (intra, inter). Flat (every entry 16) when the stream sends none.
struct AvcMatrices {
  uint8_t list4x4[6][16];
  uint8_t list8x8[2][64];
};
void avc_flat_matrices(AvcMatrices* out);

struct AvcDecodeJob {
  MfxForm form = MfxForm::Gen7;
  AvcPicture picture;
  MfxSurface output;                         // NV12
  uint32_t bitstream = 0;                    // the slice data buffer (4 KiB aligned); the slices' offsets are relative to it
  uint32_t intra_row = 0, deblocking_row = 0, bsd_mpc_row = 0, mpr_row = 0;
  uint32_t reference[mfx::kReferenceSlots] = {};   // the frame-store surfaces (0 = empty slot)
  AvcDirectMode direct;
  const AvcMatrices* matrices = nullptr;     // null: flat
  ArrayView<const AvcSlice> slices;          // the picture's slices in stream order (at least one)
  bool tail_missing = false;                 // the slices stop before the end of the picture: add the tail phantom
};
// Dwords build_avc_decode writes for `job` (0 if the job is invalid).
uint64_t avc_decode_dwords(const AvcDecodeJob& job);
// The whole batch of section 3, ending with MI_BATCH_BUFFER_END. BadArgument for an invalid job, NoSpace without room; either way
// nothing is written.
[[nodiscard]] intel_mem::MemStatus build_avc_decode(intel_mem::IntelMemCommandWriter& w, const AvcDecodeJob& job);

// ---------------------------------------------------------------------------------------------------------- MPEG-2 (section 4)

struct Mpeg2Picture {
  uint32_t width_mbs = 0, height_mbs = 0;    // of the frame
  uint32_t picture_coding_type = 1;          // 1 I, 2 P, 3 B
  uint32_t f_code[2][2] = {{15, 15}, {15, 15}};
  uint32_t intra_dc_precision = 0;
  uint32_t picture_structure = 3;            // 1 top field, 2 bottom field, 3 frame
  bool top_field_first = false, frame_pred_frame_dct = true, concealment_motion_vectors = false, q_scale_type = false,
       intra_vlc_format = false, alternate_scan = false;
  bool second_field = false;                 // the second field of a field pair
  bool field() const { return picture_structure != 3; }
};
// MPEG2_PIC_STATE; on Haswell DW3 bit 31 (the engine's own slice concealment) is set.
[[nodiscard]] intel_mem::MemStatus mpeg2_pic_state(intel_mem::IntelMemCommandWriter& w, const Gen7Variant& variant, const Mpeg2Picture& p);

// Section 4 step 2: the 16 reference slots from the forward and backward reference surfaces (0 = none) and the current surface.
[[nodiscard]] bool mpeg2_reference_slots(const Mpeg2Picture& p, uint32_t forward, uint32_t backward, uint32_t current,
                                         uint32_t out[mfx::kReferenceSlots]);

struct Mpeg2Slice {
  uint32_t data_offset = 0;        // of the slice in the bitstream buffer
  uint32_t data_size = 0;          // bytes from data_offset to the end of the slice data the caller has
  uint32_t mb_bit_offset = 0;      // bit offset of the first macroblock from data_offset
  uint32_t vertical_position = 0;  // slice_vertical_position - 1 (the macroblock row) as the stream gives it
  uint32_t horizontal_position = 0;
  uint32_t quantiser_scale_code = 1;
};
// Section 4 step 5: whether the slice rows of a field picture were given in frame rows (a row at or beyond the field height,
// or two consecutive slices two rows apart), so that every row must be halved.
bool mpeg2_rows_in_frame_units(const Mpeg2Picture& p, ArrayView<const Mpeg2Slice> slices);
// Section 4 step 4, DW1: the length from the first macroblock's byte. Ivy Bridge and Bay Trail stop it at the next start code
// (00 00 01) inside the slice's bytes; Haswell takes the whole remaining size. `buffer` is the bitstream buffer's contents.
[[nodiscard]] bool mpeg2_slice_length(const Gen7Variant& variant, ConstByteView buffer, const Mpeg2Slice& slice, uint32_t* out);

struct Mpeg2DecodeJob {
  const Gen7Variant* variant = nullptr;
  Mpeg2Picture picture;
  MfxSurface output;                     // NV12
  uint32_t bitstream = 0;
  ConstByteView bitstream_bytes;         // the buffer's contents (the Ivy Bridge length rule reads them)
  uint32_t bsd_mpc_row = 0;
  uint32_t forward = 0, backward = 0;    // reference surfaces (0 = none)
  const uint8_t* intra_matrix = nullptr;       // 64 entries in zigzag order as the stream loads them, or null
  const uint8_t* non_intra_matrix = nullptr;
  ArrayView<const Mpeg2Slice> slices;
};
uint64_t mpeg2_decode_dwords(const Mpeg2DecodeJob& job);
[[nodiscard]] intel_mem::MemStatus build_mpeg2_decode(intel_mem::IntelMemCommandWriter& w, const Mpeg2DecodeJob& job);

// ---------------------------------------------------------------------------------------------------------- JPEG (section 6)

// JPEG_PIC_STATE input formats.
enum class JpegSampling : uint8_t {
  Yuv400 = 0, Yuv420 = 1, Yuv422H2Y = 2, Yuv444 = 3, Yuv411 = 4, Yuv422V2Y = 5, Yuv422H4Y = 6, Yuv422V4Y = 7,
};
// JPEG_PIC_STATE rotation (2 and 3 are not in angle order).
enum class JpegRotation : uint8_t { None = 0, Rotate90 = 1, Rotate270 = 2, Rotate180 = 3 };
// Step 4: the frame in 8x8 luma blocks.
[[nodiscard]] bool jpeg_blocks(JpegSampling sampling, uint32_t width, uint32_t height, uint32_t* width_blocks, uint32_t* height_blocks);
[[nodiscard]] intel_mem::MemStatus jpeg_pic_state(intel_mem::IntelMemCommandWriter& w, JpegSampling sampling, JpegRotation rotation,
                                                  uint32_t width, uint32_t height);

// One Huffman table pair (step 5): the DC code counts and values, the AC code counts and values (162 used).
struct JpegHuffmanTable {
  uint8_t dc_bits[12] = {};     // codes of length 1 .. 12 (the DHT counts 1 .. 16; lengths 13 .. 16 must be 0 for DC)
  uint8_t dc_values[12] = {};
  uint8_t ac_bits[16] = {};
  uint8_t ac_values[162] = {};
};
[[nodiscard]] intel_mem::MemStatus jpeg_huff_table_state(intel_mem::IntelMemCommandWriter& w, uint32_t id, const JpegHuffmanTable& t);

struct JpegScan {
  uint32_t data_offset = 0, data_size = 0;
  uint32_t mcu_x = 0, mcu_y = 0;      // position of the scan in MCUs
  uint32_t component_mask = 1;        // bit 0 Y, 1 Cb, 2 Cr
  uint32_t mcu_count = 0;
  uint32_t restart_interval = 0;
  uint32_t dc_table[3] = {}, ac_table[3] = {};   // the Huffman table IDs of each component of the scan (0 or 1)
};
[[nodiscard]] intel_mem::MemStatus jpeg_bsd_object(intel_mem::IntelMemCommandWriter& w, const JpegScan& scan);

// The workaround picture (step 2): a 16x16 NV12 surface, the 4 KiB slice buffer holding kJpegWorkaroundSlice, an 8 KiB intra
// row store, an 11520-byte BSD/MPC and a 7680-byte MPR row store.
inline constexpr uint32_t kJpegWorkaroundIntraRowBytes = 8192, kJpegWorkaroundBsdMpcBytes = 11520, kJpegWorkaroundMprBytes = 7680;
inline constexpr uint32_t kJpegWorkaroundSliceBytes = 14, kJpegWorkaroundSliceBitOffset = 40, kJpegWorkaroundQp = 28;
extern const uint8_t kJpegWorkaroundSlice[kJpegWorkaroundSliceBytes];
struct JpegWorkaround {
  MfxSurface surface;     // 16 x 16 NV12
  uint32_t slice = 0;     // the slice buffer (4 KiB aligned)
  uint32_t intra_row = 0, bsd_mpc_row = 0, mpr_row = 0;
};
uint64_t jpeg_workaround_dwords(MfxForm form);
[[nodiscard]] intel_mem::MemStatus jpeg_workaround(intel_mem::IntelMemCommandWriter& w, MfxForm form, const JpegWorkaround& wa);

struct JpegDecodeJob {
  MfxForm form = MfxForm::Gen7;
  JpegWorkaround workaround;
  JpegSampling sampling = JpegSampling::Yuv420;
  JpegRotation rotation = JpegRotation::None;
  uint32_t width = 0, height = 0;    // of the frame, pixels
  MfxSurface output;                 // planar (interleave off)
  uint32_t bitstream = 0;
  // Quantisation tables in zigzag order as the DQT sends them, per component (Y, Cb, Cr, alpha); null = not loaded.
  const uint8_t* quant[4] = {};
  // Huffman tables 0 and 1; null = not in use.
  const JpegHuffmanTable* huffman[2] = {};
  ArrayView<const JpegScan> scans;
};
uint64_t jpeg_decode_dwords(const JpegDecodeJob& job);
[[nodiscard]] intel_mem::MemStatus build_jpeg_decode(intel_mem::IntelMemCommandWriter& w, const JpegDecodeJob& job);

}  // namespace hardware::intel_gen7
