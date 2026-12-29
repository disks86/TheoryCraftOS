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

// AVC encoding on the Sandy Bridge video ring, the PAK half (docs/Hardware/Intel/Gen6SandyBridge.Video.md section 5):
//
//  - the buffer sizes and the coded-buffer layout of 5.2;
//  - the encode forms of MFX_AVC_IMG_STATE, MFX_AVC_QM_STATE (flat), MFC_AVC_FQM_STATE (flat), MFX_AVC_DIRECTMODE_STATE and
//    MFX_AVC_SLICE_STATE (5.2, 5.3), MFC_AVC_INSERT_OBJECT with the slice tails, MFC_AVC_PAK_OBJECT for intra and inter records;
//  - the macroblock records the PAK reads (the VME output layout of 5.1): built on the CPU here, because the VME message is not
//    publicly described (section 6), by an Intra16x16 mode decision over the source picture (`avc_intra_decide`);
//  - the first-level PAK batch (5.2 order, then the jump of 5.4) and the second-level slice batch (5.3), which ends with the reads of
//    the codec's status registers (5.5) into a status block;
//  - the status block's decoding and the re-encode decision of 5.6 (CQP once; CBR and VBR against a leaky-bucket HRD model).
//
// Every emitter checks its arguments and the writer's room first: on failure nothing is written (NoSpace for a short writer,
// BadArgument for an argument against the document). The bitstream headers (SPS, PPS, slice header) are IntelGen6EncodeSyntax.hpp's.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Mfx.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_gen6 {

// ---------------------------------------------------------------- 5.2 sizes and the coded buffer

struct MfxEncodeSizes {
  uint32_t intra_row_store = 0;        // 64 * w (3.2, AVC)
  uint32_t deblocking_row_store = 0;   // 4 * 64 * w
  uint32_t bsd_row_store = 0;          // 128 * w (5.2)
  uint32_t direct_mv_per_field = 0;    // 68 * w * h (5.2)
  uint32_t direct_mv_per_picture = 0;  // top and bottom
  uint32_t mb_status = 0;              // 16 bytes per macroblock
  uint32_t vme_output_intra = 0;       // 16 bytes per macroblock (5.1)
  uint32_t vme_output_inter = 0;       // 160 bytes per macroblock
};
// False outside 1 to 128 macroblocks.
[[nodiscard]] bool mfx_encode_sizes(uint32_t w, uint32_t h, MfxEncodeSizes* out);

// The coded buffer (5.2): a 4 KiB header (where this unit puts the status block), the bitstream from 4 KiB, the upper bound at the
// end of the buffer rounded down to 4 KiB.
inline constexpr uint32_t kAvcCodedHeaderBytes = 4096;
struct AvcCodedLayout {
  uint64_t bitstream = 0;       // graphics address of the PAK-BSE start
  uint64_t bitstream_end = 0;   // its upper bound
  uint64_t status = 0;          // the status block, in the header
  uint32_t capacity = 0;        // bitstream bytes the buffer holds
};
// `address` 4 KiB aligned, `bytes` at least 8 KiB, the whole buffer below 4 GiB.
[[nodiscard]] bool avc_coded_layout(uint64_t address, uint64_t bytes, AvcCodedLayout* out);

// ---------------------------------------------------------------- 5.2 picture state

struct AvcEncodePicture {
  uint32_t width_mbs = 0, height_mbs = 0;   // 1 to 128
  bool cabac = false;
  bool transform_8x8 = false;
  bool direct_8x8_inference = true;
  uint32_t minimum_frame_size = 400;        // dword 4 31:16 (the driver's value)
  // Dword 5.
  bool intra_mb_size_report = true, inter_mb_size_report = true;
  bool frame_max_report = true, frame_min_report = true;
  bool mb_rate_control = true;
  bool force_inter_cbp_zero = true;
  bool frame_size_rate_control = true;
  // Dword 6: conformance limits in bits, 12 bits each (the driver: 0x800 intra, 0x600 inter).
  uint32_t intra_mb_max_bits = 0x800, inter_mb_max_bits = 0x600;
  // Dwords 8 to 11, raw (the driver's values).
  uint32_t slice_qp_delta_max = 0x01020304u, slice_qp_delta_min = 0xFEFDFCFBu;
  uint32_t frame_bitrate = 0x80601004u, frame_bitrate_delta = 0x00800001u;
};
[[nodiscard]] bool avc_encode_picture_valid(const AvcEncodePicture& picture);
// MFX_AVC_IMG_STATE for encoding: dword 1 w * h & 0xFFFF, dword 2 the size, dword 3 bit 12 only (frame, store 0, offsets 0), dword 4
// the minimum size, MV unpacked, 4:2:0, CABAC, direct 8x8 inference, transform 8x8, frame MBs only; dwords 5, 6, 8 to 11 as given.
[[nodiscard]] intel_mem::MemStatus emit_mfx_avc_img_state_encode(intel_mem::IntelMemCommandWriter& w, const AvcEncodePicture& picture);
// MFX_AVC_QM_STATE, flat (5.2): 58 dwords, mask 0xFF, every weight 16.
[[nodiscard]] intel_mem::MemStatus emit_mfx_avc_qm_state_flat(intel_mem::IntelMemCommandWriter& w);
// MFC_AVC_FQM_STATE, flat: 113 dwords, every dword 0x10001000.
[[nodiscard]] intel_mem::MemStatus emit_mfc_avc_fqm_state_flat(intel_mem::IntelMemCommandWriter& w);
inline constexpr uint32_t kAvcQmFlatDwords = 58;
inline constexpr uint32_t kAvcFqmFlatValue = 0x10001000u;
// MFX_AVC_DIRECTMODE_STATE for encoding: the 34 direct-MV buffers (16 stores top/bottom, then the current picture's), each 64-byte
// aligned or 0; the order counts of the 32 store entries are index / 2 (5.2), the current picture's 0.
struct AvcEncodeDirectMode {
  uint64_t mv[2u * mfx::kFrameStores + 2u] = {};
};
[[nodiscard]] intel_mem::MemStatus emit_mfx_avc_directmode_state_encode(intel_mem::IntelMemCommandWriter& w,
                                                                        const AvcEncodeDirectMode& direct);

// ---------------------------------------------------------------- 5.3 slice commands

// The rate-control fields of MFX_AVC_SLICE_STATE dwords 6, 8 and 9 (the driver's values by default).
struct AvcSliceRateControl {
  bool counter_enable = false;     // dword 6 bit 31
  bool reset_counter = true;       // bit 30
  uint32_t trigger_mode = 0;       // bits 29:28 (0 always, 1 gentle, 2 loose)
  uint32_t stable_tolerance = 4;   // bits 27:24
  bool panic_enable = false;       // bit 23
  bool panic_cbp = false;          // bit 22: panic by CBP rather than QP
  uint32_t max_qp_negative = 0, max_qp_positive = 0;   // dword 8 31:24 and 23:16
  uint32_t shrink_resistance = 0, shrink_init = 0;     // dword 8 15:12 and 11:8
  uint32_t grow_resistance = 0, grow_init = 0;         // dword 8 7:4 and 3:0
  uint8_t correct[6] = {};                             // dword 9, 4 bits each
};

struct AvcEncodeSlice {
  AvcSliceType type = AvcSliceType::I;
  uint32_t first_mb = 0;               // macroblock number (frame, no MBAFF)
  uint32_t mb_count = 0;               // macroblocks of the slice, at least 1
  uint32_t num_ref_idx_l0 = 0, num_ref_idx_l1 = 0;   // active references for P and B
  uint32_t qp = 26;                    // 0 to 51
  uint32_t cabac_init_idc = 0;         // 0 to 2
  uint32_t disable_deblocking_filter_idc = 0;   // 0 to 2
  int32_t slice_alpha_c0_offset_div2 = 0, slice_beta_offset_div2 = 0;   // -6 to 6
  bool direct_spatial_mv_pred = false;
  uint32_t bitstream_offset = 0;       // dword 7: byte offset of the slice's output in the PAK-BSE buffer (below 2^29)
  bool header_inserted = true;         // dword 6 bit 17
  bool data_present = true;            // bit 16
  bool tail_inserted = true;           // bit 15
  bool emulation_prevention = true;    // bit 13
  AvcSliceRateControl rate;
};
// MFX_AVC_SLICE_STATE for encoding (11 dwords, dword 10 zero): dwords 1 to 5 as for decoding with the slice's position and the next
// one's (the last: 0 and the picture height), dword 6 the flags above and bit 19 on the last slice of the picture, 7 to 9 as given.
[[nodiscard]] intel_mem::MemStatus emit_mfx_avc_slice_state_encode(intel_mem::IntelMemCommandWriter& w, const AvcEncodePicture& picture,
                                                                   const AvcEncodeSlice& slice);

// MFC_AVC_INSERT_OBJECT: `data` the bytes as they go into the bitstream (packed into dwords first byte lowest, zero padded), `bits` how
// many of them are valid (1 to 32 * 4095). Dword 1: bits 13:8 the valid bits of the last data dword (1 to 32), 7:4 the leading bytes
// exempt from emulation prevention (0 to 15), 3 insert emulation-prevention bytes, 2 last header before the slice data, 1 end of slice.
struct AvcInsert {
  ConstByteView data;
  uint32_t bits = 0;
  uint32_t skip_emulation_bytes = 0;
  bool emulation = false;
  bool last_header = false;
  bool end_of_slice = false;
};
uint32_t avc_insert_dwords(uint32_t bits);   // 2 + the data dwords
[[nodiscard]] intel_mem::MemStatus emit_mfc_avc_insert_object(intel_mem::IntelMemCommandWriter& w, const AvcInsert& insert);
// The tail object after a slice's macroblocks (5.3): the last slice of the picture 2 zero dwords (40 bits, 2 bytes exempt), the others
// 1 zero dword (8 bits, 1 byte exempt); last header and end of slice set, no emulation prevention.
[[nodiscard]] intel_mem::MemStatus emit_mfc_avc_slice_tail(intel_mem::IntelMemCommandWriter& w, bool last_slice);

// One macroblock's record in the VME output buffer (5.1), intra form: 16 bytes. `msg[0]` bits 1:0 inter mode, 5:4 intra mode (0
// 16x16, 1 8x8, 2 4x4), 13 intra; `msg[1]` and `msg[2]` the luma prediction modes (16x16: bits 3:0 of `msg[1]`, H.264 numbering);
// `msg[3]` bits 6:2 the neighbour availability (A/E left 0x60, B top 0x10, C top-right 0x08, D top-left 0x04), bits 1:0 the chroma
// mode (the PAK object clears them: chroma is predicted DC).
struct AvcIntraRecord {
  uint32_t msg[4] = {};
};
inline constexpr uint32_t kAvcRecordIntraFlag = 1u << 13;
inline constexpr uint32_t kAvcAvailLeft = 0x60, kAvcAvailTop = 0x10, kAvcAvailTopRight = 0x08, kAvcAvailTopLeft = 0x04;
inline constexpr uint32_t kAvcIntraRecordBytes = 16, kAvcInterRecordBytes = 160;

// MFC_AVC_PAK_OBJECT of an intra macroblock (5.3): dwords 1, 2 zero; 3 the coded-DC flags (bits 19:17) and msg[0] bits 15:0; 4
// 0xFFFF << 16 | y << 8 | x; 5 0x000F000F; 6 bit 26 last of the slice, QP; 7 msg[1]; 8 msg[2]; 9 msg[3] & 0xFC; 10 the sizes.
struct AvcPakPosition {
  uint32_t x = 0, y = 0;          // macroblock column and row, below 128
  bool last_in_slice = false;
  uint32_t qp = 26;               // 0 to 51
  uint32_t max_bytes = 0, target_bytes = 0;   // dword 10 31:24 and 23:16 (0: no limit)
};
[[nodiscard]] intel_mem::MemStatus emit_mfc_avc_pak_object_intra(intel_mem::IntelMemCommandWriter& w, const AvcIntraRecord& record,
                                                                 const AvcPakPosition& at);
// The inter form: dword 1 the record's motion-vector count (bits 9:0), dword 2 the byte offset of its vectors in the VME output buffer
// (32-byte aligned, below 2^29), dword 3 msg[0], 7 msg[1], 8 and 9 the reference indices of lists 0 and 1.
struct AvcInterRecord {
  uint32_t msg0 = 0, msg1 = 0;
  uint32_t mv_count = 0;
  uint32_t mv_offset = 0;
  uint32_t ref_index[2] = {};
};
[[nodiscard]] intel_mem::MemStatus emit_mfc_avc_pak_object_inter(intel_mem::IntelMemCommandWriter& w, const AvcInterRecord& record,
                                                                 const AvcPakPosition& at);

// ---------------------------------------------------------------- CPU mode decision (the records of 5.1)

// H.264 Intra16x16 prediction modes (8.3.3).
enum class AvcIntra16Mode : uint8_t { Vertical = 0, Horizontal = 1, Dc = 2, Plane = 3 };
// An 8-bit luma plane of whole macroblocks.
struct AvcLumaPlane {
  ConstByteView samples;
  uint32_t pitch = 0;
  uint32_t width_mbs = 0, height_mbs = 0;
};
// The neighbours a macroblock may predict from: left when x != 0, top when y is not the slice's first row, top-left and top-right when
// both hold (and a top-right macroblock exists). Slices start at whole rows (`slice_first_row`).
uint32_t avc_intra_availability(uint32_t x, uint32_t y, uint32_t width_mbs, uint32_t slice_first_row);
// The 16x16 prediction of `mode` from the source plane's neighbours (what the record's mode means; the PAK predicts from its own
// reconstruction). False when the mode needs a neighbour `availability` does not have.
[[nodiscard]] bool avc_intra16_predict(const AvcLumaPlane& plane, uint32_t x, uint32_t y, uint32_t availability, AvcIntra16Mode mode,
                                       uint8_t (&out)[256]);
// The mode of least SAD against the source macroblock among those its neighbours allow (ties: DC, vertical, horizontal, plane), and
// the record for it. False when the plane is too small for the macroblock.
[[nodiscard]] bool avc_intra_decide(const AvcLumaPlane& plane, uint32_t x, uint32_t y, uint32_t slice_first_row, AvcIntraRecord* record,
                                    uint32_t* sad);
// Records for a whole picture cut into slices of `rows_per_slice` macroblock rows, written into `out` (16 bytes each, raster order).
[[nodiscard]] bool avc_intra_records(const AvcLumaPlane& plane, uint32_t rows_per_slice, ArrayView<uint8_t> out);

// ---------------------------------------------------------------- 5.5 status registers

// The status block the slice batch writes: one dword per register of 5.5, in the order of `kVideoStatusRegisters`.
inline constexpr uint32_t kAvcStatusDwords = 11;
inline constexpr uint32_t kAvcStatusBytes = kAvcStatusDwords * 4u;
// MI_FLUSH_DW, then MI_STORE_REGISTER_MEM (GGTT, 9.2 erratum) of every register to `block` + 4 n. `block` 64-byte aligned, below 4 GiB.
[[nodiscard]] intel_mem::MemStatus emit_avc_status_reads(intel_mem::IntelMemCommandWriter& w, uint64_t block);
inline constexpr uint32_t kAvcStatusReadDwords = mfx::kFlushDwords + 3u * kAvcStatusDwords;

struct AvcEncodeStatus {
  uint32_t error_flags = 0;              // MFC_VIN_AVD_ERROR_FLAGS
  uint32_t error_count = 0;              // bits 11:0
  uint32_t slice_bytes = 0, slice_bits = 0;
  uint32_t cabac_zero_words = 0, padding_bytes = 0;
  uint32_t status_mask = 0, status_control = 0;
  uint32_t frame_bytes = 0, frame_bits = 0, cabac_bins = 0;
  bool mb_conformance_exceeded() const { return (status_control & 1u) != 0; }
  bool frame_size_violated() const { return (status_control & 2u) != 0; }
  int32_t suggested_qp_change() const { return static_cast<int8_t>((status_control >> 16) & 0xFFu); }
};
// Reads a status block (little-endian dwords). False when it is short.
[[nodiscard]] bool avc_parse_status(ConstByteView block, AvcEncodeStatus* out);

// ---------------------------------------------------------------- 5.6 rate control

enum class AvcRateMode : uint8_t { Cqp, Cbr, Vbr };
struct AvcRateConfig {
  AvcRateMode mode = AvcRateMode::Cqp;
  uint32_t qp = 26;                       // CQP, and the first picture's QP otherwise
  uint32_t min_qp = 10, max_qp = 51;
  uint64_t bitrate = 0;                   // bits per second (CBR target, VBR maximum)
  uint32_t fps_numerator = 30, fps_denominator = 1;
  uint64_t buffer_bits = 0;               // HRD buffer size (0: one second)
  uint64_t initial_fullness = 0;          // bits in the buffer at the start (0: half the buffer)
  uint32_t max_attempts = 4;              // encodes of one picture before the encoder gives up
};
// The decoder buffer of the HRD (C.1, a leaky bucket): it fills at the bitrate and each picture takes its size out at its removal time.
struct AvcRateState {
  AvcRateConfig config;
  uint64_t buffer_bits = 0;
  uint64_t fullness = 0;     // bits in the buffer before the next picture is removed
  uint64_t per_picture = 0;  // bits that arrive per picture interval
  uint32_t qp = 26;          // the next picture's QP
  uint32_t attempt = 0;      // encodes of the current picture so far
};
[[nodiscard]] bool avc_rate_start(const AvcRateConfig& config, AvcRateState* state);
enum class AvcRateVerdict : uint8_t {
  Accept,     // keep the picture
  Reencode,   // encode it again with `state.qp`
  GiveUp,     // the QP is at its limit or the attempts are spent: keep the picture anyway
};
// After an encode of `bits` at `state.qp`: CQP accepts. CBR and VBR take the picture out of the buffer; an underflow (the picture is
// larger than the buffer holds) raises the QP, and for CBR a buffer that would overflow after the next interval (the picture is too
// small to keep the rate) lowers it; VBR never re-encodes a small picture. The change is the hardware's suggestion when it gives one,
// else the QP step that makes the size match (6 per doubling). Accept and GiveUp commit the picture to the buffer and set the next QP.
AvcRateVerdict avc_rate_update(AvcRateState* state, uint64_t bits, int32_t suggested_qp_change);

// ---------------------------------------------------------------- the PAK batches (5.2, 5.3, 5.4)

// What the PAK of one picture points at. Graphics addresses below 4 GiB, 64-byte aligned (4 KiB where noted).
struct AvcPakTarget {
  MfxSurface reconstructed;        // post-deblocking output (NV12, Y-tiled)
  MfxSurface source;               // the uncompressed picture
  uint64_t stream_out = 0;
  uint64_t intra_row_store = 0, deblocking_row_store = 0, bsd_row_store = 0;
  uint64_t mb_status = 0;
  uint64_t references[mfx::kFrameStores] = {};
  uint64_t vme_output = 0;         // 4 KiB aligned
  AvcCodedLayout coded;
  AvcEncodeDirectMode direct;
};
struct AvcPakJob {
  AvcEncodePicture picture;
  AvcPakTarget target;
  uint64_t slice_batch = 0;        // graphics address of the second-level batch (8-byte aligned)
};
// The first-level batch (5.2): MI_FLUSH_DW, MFX_PIPE_MODE_SELECT (encode, stream-out, post-deblocking), MFX_SURFACE_STATE (the
// reconstructed picture), MFX_PIPE_BUF_ADDR_STATE, MFX_IND_OBJ_BASE_ADDR_STATE, MFX_BSP_BUF_BASE_ADDR_STATE, MFX_AVC_IMG_STATE, the flat
// MFX_AVC_QM_STATE and MFC_AVC_FQM_STATE, MFX_AVC_DIRECTMODE_STATE, MFX_AVC_REF_IDX_STATE (only when a reference is bound), then
// MI_BATCH_BUFFER_START of the slice batch (bit 8). `*dwords` 0 on failure.
[[nodiscard]] intel_mem::MemStatus build_avc_pak_batch(const AvcPakJob& job, ArrayView<uint32_t> space, uint32_t* dwords);

// One slice of the second-level batch: its state and the headers inserted before its macroblocks (the parameter sets on the first
// slice of a key picture, then the slice header, which is the last header).
struct AvcPakSlice {
  AvcEncodeSlice state;
  ArrayView<const AvcInsert> headers;
};
// The second-level batch (5.3): per slice MFX_AVC_SLICE_STATE, the header objects, one MFC_AVC_PAK_OBJECT per macroblock from
// `records` (16-byte intra records, raster order) with the slice's QP, the tail object; then the status reads into `status_block`, a
// zero dword and MI_BATCH_BUFFER_END. The slices must cover the picture in order without gaps.
[[nodiscard]] intel_mem::MemStatus build_avc_slice_batch(const AvcEncodePicture& picture, ArrayView<const AvcPakSlice> slices,
                                                         ConstByteView records, uint64_t status_block, ArrayView<uint32_t> space,
                                                         uint32_t* dwords);
// The dwords build_avc_slice_batch needs for these slices (to size the buffer).
uint64_t avc_slice_batch_dwords(const AvcEncodePicture& picture, ArrayView<const AvcPakSlice> slices);

}  // namespace hardware::intel_gen6
