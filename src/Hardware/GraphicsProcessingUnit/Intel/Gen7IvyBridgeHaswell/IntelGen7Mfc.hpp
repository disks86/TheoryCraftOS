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

// The packing (PAK) half of AVC encode on the video (BSD) engine, docs/Hardware/Intel/Gen7IvyBridgeHaswell.Video.md section 7
// steps 2 to 4, with the command values of the Gen6 encoder the Gen7 code shares (Gen6SandyBridge.Video.md section 5.2 to 5.4,
// a "(doc)" dependency), over the generated layouts of the MediaCommands companion:
//
//  - the picture batch: MI_FLUSH_DW, PIPE_MODE_SELECT for encode, SURFACE_STATE of the source picture, PIPE_BUF_ADDR_STATE with
//    the reconstructed picture, the source, the stream-out and macroblock status buffers, IND_OBJ_BASE_ADDR_STATE with the motion
//    estimation output as the indirect MV object and the coded buffer as the PAK-BSE object, BSP_BUF_BASE_ADDR_STATE,
//    AVC_IMG_STATE in its encode form, the flat QM and FQM states, AVC_DIRECTMODE_STATE, AVC_REF_IDX_STATE, then
//    MI_BATCH_BUFFER_START into the slice batch;
//  - the slice batch: per slice AVC_SLICE_STATE with its insertion flags, the packed headers (MFC_AVC_INSERT_OBJECT with the
//    emulation-prevention flag), one MFC_AVC_PAK_OBJECT per macroblock, the tail with the end marker; MI_NOOP and
//    MI_BATCH_BUFFER_END;
//  - the intra / inter choice from the motion estimation's two costs, and the coded size found by the end marker (step 4);
//  - MPEG-2's MFC_MPEG2_SLICEGROUP_STATE and its end marker.
//
// As the decode builders (IntelGen7Mfx), every builder validates the whole job before it writes, so a failed call leaves the
// writers as they were. The macroblock records of the motion-estimation kernels (the render engine half of step 1) are not read
// here: a macroblock comes in as the fields the PAK object takes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mfx.hpp"

namespace hardware::intel_gen7 {

namespace mfc {
inline constexpr uint32_t kFqmStateDwords = 34;                 // the layout's length; 4x4 types use 24 payload dwords, 8x8 32
inline constexpr uint32_t kFqm4x4PayloadDwords = 24, kFqm8x8PayloadDwords = 32;
inline constexpr uint32_t kFqmFlatEntry = 0x1000;               // 65536 / 16: the forward form of the flat matrix
inline constexpr uint32_t kPakObjectGen7Dwords = 11, kPakObjectGen75Dwords = 12;
inline constexpr uint32_t kSliceGroupStateDwords = 8;
inline constexpr uint32_t kBatchStartDwords = 2;
inline constexpr uint32_t kSliceBatchEndDwords = 2;             // a zero dword, then MI_BATCH_BUFFER_END
inline constexpr uint32_t kInsertHeaderDwords = 2;              // DW0 and DW1 before the payload
inline constexpr uint32_t kMaxInsertPayloadDwords = 0xFFFu;   // the 12-bit length field holds length - 2
inline constexpr uint32_t kAvcInsertObjectHeader = 0x71480000u; // MFC_AVC_INSERT_OBJECT (pipeline 2, opcode 1, A 2, B 8)
inline constexpr uint32_t kMfxInsertObjectHeader = 0x70480000u; // MFX_INSERT_OBJECT (the common form, MPEG-2)
inline constexpr uint32_t kPakCbp = 0xFFFFu;                    // DW4 bits 31:16: every block may carry coefficients
inline constexpr uint32_t kPakDw5 = 0x000F000Fu;
inline constexpr uint32_t kPakIntraCodedDc = 7u << 17;          // DW3 bits 19:17: the DC of Y, Cb and Cr coded
inline constexpr uint32_t kPakIntraFlag = 1u << 13;             // the intra bit of the motion estimation's mode dword
inline constexpr uint32_t kRateControlStableTolerance = 4;
// Step 4: the end markers and the bytes the tails insert.
inline constexpr uint8_t kAvcEndMarker[5] = {0, 0, 0, 0, 0};
inline constexpr uint8_t kMpeg2EndMarker[5] = {0, 0, 0, 0, 0xB0};
inline constexpr uint32_t kAvcSliceBatchReserve = 16384;        // rule 1: the batch space of an AVC encode frame
}  // namespace mfc

// PIPE_MODE_SELECT for encode: codec select 1, stream-out on, the post-deblocking (reconstructed) output on. `standard` is
// mfx::kStandardAvc or mfx::kStandardMpeg2.
[[nodiscard]] intel_mem::MemStatus mfc_pipe_mode_select(intel_mem::IntelMemCommandWriter& w, uint32_t standard);

// PIPE_BUF_ADDR_STATE for encode (0 = not used; the reconstructed picture and the source are required). 64-byte aligned.
struct MfcPipeBuffers {
  uint32_t reconstructed = 0;   // DW2 (post-deblocking output)
  uint32_t source = 0;          // DW3 (original uncompressed picture)
  uint32_t stream_out = 0;      // DW4
  uint32_t intra_row = 0, deblocking_row = 0;
  uint32_t reference[mfx::kReferenceSlots] = {};
  uint32_t mb_status = 0;       // DW23 in the short form, DW52 in the long one (16 bytes per macroblock)
};
[[nodiscard]] intel_mem::MemStatus mfc_pipe_buf_addr_state(intel_mem::IntelMemCommandWriter& w, MfxForm form, const MfcPipeBuffers& b);

// IND_OBJ_BASE_ADDR_STATE for encode: the indirect MV object (the motion estimation output, 4 KiB aligned, 0 for a picture without
// one) with the 2 GiB bound, and the PAK-BSE object from `pak_start` to `pak_end` (both 4 KiB aligned, start below end). The long
// form's PAK-BSE upper bound is not listed by the companion; it is written in DW24, three dwords after the address, where every other
// object of that form keeps its bound (status file gap).
[[nodiscard]] intel_mem::MemStatus mfc_ind_obj_base_addr_state(intel_mem::IntelMemCommandWriter& w, MfxForm form, uint32_t mv_object,
                                                               uint32_t pak_start, uint32_t pak_end);

// FQM_STATE of the flat matrix for an AVC type (mfx::kQmAvc4x4Intra .. kQmAvc8x8Inter): every 16-bit entry kFqmFlatEntry over the
// type's payload, the rest of the command 0.
[[nodiscard]] intel_mem::MemStatus mfc_fqm_flat(intel_mem::IntelMemCommandWriter& w, uint32_t type);
// QM_STATE of the flat matrix for an AVC type: 48 entries of 16 (Y, Cb, Cr) for a 4x4 type, 64 for an 8x8 type.
[[nodiscard]] intel_mem::MemStatus mfc_qm_flat(intel_mem::IntelMemCommandWriter& w, uint32_t type);

// The picture of an AVC encode: always a progressive frame, 4:2:0.
struct AvcEncodePicture {
  uint32_t width_mbs = 0, height_mbs = 0;
  bool cabac = false;
  bool transform_8x8 = false;
  bool direct_8x8_inference = true;
  bool constrained_intra_pred = false;
  bool reference = true;
  int32_t chroma_qp_index_offset = 0;
  // Step 5: a second pass over the same frame with a new QP (AVC_IMG_STATE DW5 bit 16).
  bool non_first_pass = false;
  // DW4 bits 31:16 (bytes; 0 none) and DW6: the per-macroblock conformance limits in bits, with the maximum-bit controls of DW5
  // bits 0 and 1 on (the source's 0x800 and 0x600).
  uint32_t minimum_frame_size = 0;
  uint32_t intra_mb_max_bits = 0x800, inter_mb_max_bits = 0x600;
  bool mb_rate_control = false;   // DW5 bit 9
};
[[nodiscard]] bool avc_encode_picture_ok(const AvcEncodePicture& p);
// AVC_IMG_STATE for encode: the decode fields of a frame, MV unpacked (the motion estimation writes unpacked vectors), the
// conformance limits, the slice QP delta limits 0x01020304 / 0xFEFDFCFB and the frame bit-rate words 0x80601004 / 0x00800001 of
// the source. The bit-stream pointer is loaded once per frame (DW4 bit 14 clear): the slices follow each other in the coded buffer.
[[nodiscard]] intel_mem::MemStatus avc_encode_img_state(intel_mem::IntelMemCommandWriter& w, MfxForm form, const AvcEncodePicture& p);

// One macroblock's PAK object, from the motion estimation's result for it (Gen6SandyBridge.Video.md section 5.2's table).
struct AvcPakMacroblock {
  uint32_t x = 0, y = 0;            // macroblock column and row (below 256)
  bool intra = false;               // the mode decision (avc_pak_choose_intra)
  uint32_t mode = 0;                // the motion estimation's mode dword (macroblock type, shape and flags): DW3 (intra: bits 15:0)
  uint32_t intra_modes[3] = {};     // intra: its three prediction-mode dwords (DW7, DW8, DW9 with bits 1:0 cleared)
  uint32_t inter_modes = 0;         // inter: the second mode dword (sub-macroblock shapes and directions), DW7
  uint32_t ref_idx[2] = {};         // inter: the reference indices of lists 0 and 1, DW8 and DW9
  uint32_t mv_count = 0;            // inter: motion vectors in the indirect MV object (DW1, 10 bits)
  uint32_t mv_offset = 0;           // inter: their byte offset from the MV object's start (DW2, 29 bits)
  uint32_t qp = 26;                 // 0 .. 51
  uint32_t target_size = 0, max_size = 0;   // DW10 bits 23:16 and 31:24, bytes (0 none)
};
// The source's mode decision: inter when its rate-distortion cost is below the intra one.
constexpr bool avc_pak_choose_intra(uint32_t intra_cost, uint32_t inter_cost) { return !(inter_cost < intra_cost); }
// MFC_AVC_PAK_OBJECT (11 dwords on Ivy Bridge and Bay Trail, 12 on Haswell, DW11 0). `last` sets DW6 bit 26.
[[nodiscard]] intel_mem::MemStatus avc_pak_object(intel_mem::IntelMemCommandWriter& w, MfxForm form, const AvcPakMacroblock& mb, bool last);

// A packed header or tail inserted into the coded stream (MFC_AVC_INSERT_OBJECT, MFX_INSERT_OBJECT for MPEG-2): `bytes` in stream
// order (copied into the payload dwords as they are in memory), `bits` of them valid, at least 1. `skip_bytes` (at most 15) leading
// bytes are not escaped (the start code and NAL header).
struct MfcInsert {
  ConstByteView bytes;
  uint64_t bits = 0;
  uint32_t skip_bytes = 0;
  bool emulation = false;   // DW1 bit 3: the engine inserts emulation-prevention bytes
  bool last_header = false; // DW1 bit 2: the last header before the slice data
  bool end_of_slice = false;// DW1 bit 1
};
// Dwords of the insert object (0 for an invalid one).
uint32_t mfc_insert_dwords(const MfcInsert& insert);
[[nodiscard]] intel_mem::MemStatus mfc_insert_object(intel_mem::IntelMemCommandWriter& w, uint32_t header, const MfcInsert& insert);
// Step 4's tails: the last slice's two zero dwords with 8 bits valid in the second (five zero bytes: the AVC end marker); other
// slices one zero dword with 8 bits valid.
[[nodiscard]] intel_mem::MemStatus avc_slice_tail(intel_mem::IntelMemCommandWriter& w, bool last_slice);

struct AvcEncodeSlice {
  uint32_t type = 2;                     // the engine's slice type: 0 P, 1 B, 2 I
  uint32_t first_mb = 0, mb_count = 0;
  uint32_t num_ref_idx_l0 = 0, num_ref_idx_l1 = 0;
  uint32_t qp = 26;
  uint32_t cabac_init_idc = 0;
  uint32_t disable_deblocking_filter_idc = 0;
  int32_t slice_alpha_c0_offset_div2 = 0, slice_beta_offset_div2 = 0;
  bool direct_spatial_mv_pred = true;
  ArrayView<const MfcInsert> headers;    // SPS, PPS, SEI ... and the slice header (at least one; the last one is the slice header)
  ArrayView<const AvcPakMacroblock> macroblocks;   // mb_count of them, in raster order from first_mb
};
// AVC_SLICE_STATE for encode: the decode fields, the next slice's position (row H, column 0 for the last), the insertion flags
// (header inserted, slice data present, tail inserted, emulation bytes in the slice data), the last-slice bit, the rate-control
// counters reset at the start of the slice with the stable tolerance 4, the slice output appended (DW7 0).
[[nodiscard]] intel_mem::MemStatus avc_encode_slice_state(intel_mem::IntelMemCommandWriter& w, const AvcEncodePicture& p,
                                                          const AvcEncodeSlice& s, uint32_t slice_id, bool last);

struct AvcEncodeJob {
  MfxForm form = MfxForm::Gen7;
  AvcEncodePicture picture;
  MfxSurface source;                    // NV12, Y-tiled
  MfcPipeBuffers buffers;               // `buffers.source` must be source.address
  uint32_t bsd_mpc_row = 0;             // 128 x W bytes
  uint32_t mv_object = 0;               // the motion estimation output (needed when a macroblock is inter)
  uint32_t pak_start = 0, pak_end = 0;  // the coded buffer's PAK-BSE range
  AvcDirectMode direct;
  uint8_t ref_list[2][mfx::kRefIdxEntries] = {};   // AVC_REF_IDX_STATE entries (P and B pictures)
  uint32_t slice_batch = 0;             // PPGTT address of the slice batch (dword aligned)
  ArrayView<const AvcEncodeSlice> slices;   // covering the picture in order
};
[[nodiscard]] bool avc_encode_job_ok(const AvcEncodeJob& job);
uint64_t avc_encode_picture_dwords(const AvcEncodeJob& job);
uint64_t avc_encode_slice_dwords(const AvcEncodeJob& job);
// The two batches of step 2 and 3: the picture batch into `picture` (ending with the jump to job.slice_batch) and the slice batch
// into `slices`. BadArgument for an invalid job, NoSpace when either writer has no room; either way nothing is written.
[[nodiscard]] intel_mem::MemStatus build_avc_encode(intel_mem::IntelMemCommandWriter& picture, intel_mem::IntelMemCommandWriter& slices,
                                                    const AvcEncodeJob& job);

// Step 4: the coded size, the offset of the codec's end marker in the PAK-BSE output. `Ok` with `*size`; `Overflow` when the marker is
// not in `coded` (the output did not fit its buffer).
enum class MfcCodedStatus : uint8_t { Ok, Overflow, BadArgument };
[[nodiscard]] MfcCodedStatus mfc_coded_size(MfxCodec codec, ConstByteView coded, uint32_t* size);

// MFC_MPEG2_SLICEGROUP_STATE (MediaCommands companion): one slice group from (first_x, first_y) to the next group's first
// macroblock (next_x, next_y; the picture's height in rows for the last).
struct Mpeg2SliceGroup {
  uint32_t slice_id = 0;
  bool intra = false;
  bool first_header_disable = false;
  bool header_insertion = false, tail_insertion = false, data_insertion = false;
  bool last = false;
  uint32_t first_x = 0, first_y = 0, next_x = 0, next_y = 0;
  uint32_t qp = 1;              // quantiser_scale_code 1 .. 31
  bool skip = false;
  uint32_t pak_bse_offset = 0;  // 29 bits
};
[[nodiscard]] intel_mem::MemStatus mpeg2_slicegroup_state(intel_mem::IntelMemCommandWriter& w, const Mpeg2SliceGroup& g);

}  // namespace hardware::intel_gen7
