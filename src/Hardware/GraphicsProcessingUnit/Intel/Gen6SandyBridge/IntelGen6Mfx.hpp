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

// The multi-format codec engine (MFX) of the Sandy Bridge video ring, decode side (docs/Hardware/Intel/Gen6SandyBridge.Video.md
// sections 2 and 3):
//
//  - the command headers of 2.1 (lengths as the production driver writes them: the slice state is 11 dwords, the weight table 98, the
//    MPEG-2 picture state 4 and the VC-1 prediction pipe state 7, where the generated Mesa table is shorter);
//  - the common commands of 3.2: MI_FLUSH_DW with the video-cache invalidate (2.2), MFX_PIPE_MODE_SELECT, MFX_SURFACE_STATE (NV12,
//    Y-major tiled), MFX_PIPE_BUF_ADDR_STATE (24 dwords, 16 reference slots), MFX_BSP_BUF_BASE_ADDR_STATE,
//    MFX_IND_OBJ_BASE_ADDR_STATE; the scratch-buffer sizes of the 3.2 table and the NV12 surface layout the engine writes;
//  - the frame-store table of 3.3 (surface to slot, reused while still a reference);
//  - every per-codec command of 3.4 (AVC), 3.5 (MPEG-2) and 3.6 (VC-1).
//
// The batches of one picture (3.1) are in IntelGen6Decode.hpp. Every emitter checks its arguments and the writer's room first: on
// failure nothing is written (NoSpace for a short writer, BadArgument for an argument against the document).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Render.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_gen6 {

// ---------------------------------------------------------------- 2.1 headers

// (3 << 29) | (pipeline 2 << 27) | (opcode << 24) | (A << 21) | (B << 16) | (dwords - 2).
constexpr uint32_t mfx_header(uint32_t opcode, uint32_t sub_a, uint32_t sub_b, uint32_t dwords) {
  return (3u << 29) | (2u << 27) | (opcode << 24) | (sub_a << 21) | (sub_b << 16) | (dwords - 2u);
}

namespace mfx {
inline constexpr uint32_t kPipeModeSelectDwords = 4, kSurfaceStateDwords = 6, kPipeBufAddrDwords = 24, kIndObjBaseDwords = 11;
inline constexpr uint32_t kBspBufBaseDwords = 4;
inline constexpr uint32_t kAvcImgDwords = 13, kAvcQmFixedDwords = 2, kAvcDirectModeDwords = 69, kAvcSliceDwords = 11;
inline constexpr uint32_t kAvcRefIdxDwords = 10, kAvcWeightOffsetDwords = 98, kAvcBsdDwords = 6;
inline constexpr uint32_t kAvcFqmDwords = 113, kAvcInsertFixedDwords = 2, kAvcPakObjectDwords = 11;
inline constexpr uint32_t kVc1PicDwords = 6, kVc1PredPipeDwords = 7, kVc1DirectModeDwords = 3, kVc1BsdDwords = 4;
inline constexpr uint32_t kMpeg2PicDwords = 4, kMpeg2QmDwords = 18, kMpeg2BsdDwords = 5;
inline constexpr uint32_t kFlushDwords = 4;   // MI_FLUSH_DW, 4-dword form (2.2)

inline constexpr uint32_t kPipeModeSelect = mfx_header(0, 0, 0, kPipeModeSelectDwords);
inline constexpr uint32_t kSurfaceState = mfx_header(0, 0, 1, kSurfaceStateDwords);
inline constexpr uint32_t kPipeBufAddrState = mfx_header(0, 0, 2, kPipeBufAddrDwords);
inline constexpr uint32_t kIndObjBaseAddrState = mfx_header(0, 0, 3, kIndObjBaseDwords);
inline constexpr uint32_t kBspBufBaseAddrState = mfx_header(0, 0, 4, kBspBufBaseDwords);
inline constexpr uint32_t kAvcImgState = mfx_header(1, 0, 0, kAvcImgDwords);
inline constexpr uint32_t kAvcQmState = mfx_header(1, 0, 1, kAvcQmFixedDwords);    // length set per command
inline constexpr uint32_t kAvcDirectModeState = mfx_header(1, 0, 2, kAvcDirectModeDwords);
inline constexpr uint32_t kAvcSliceState = mfx_header(1, 0, 3, kAvcSliceDwords);
inline constexpr uint32_t kAvcRefIdxState = mfx_header(1, 0, 4, kAvcRefIdxDwords);
inline constexpr uint32_t kAvcWeightOffsetState = mfx_header(1, 0, 5, kAvcWeightOffsetDwords);
inline constexpr uint32_t kAvcBsdObject = mfx_header(1, 1, 8, kAvcBsdDwords);
inline constexpr uint32_t kAvcFqmState = mfx_header(1, 2, 2, kAvcFqmDwords);
inline constexpr uint32_t kAvcInsertObject = mfx_header(1, 2, 8, kAvcInsertFixedDwords);   // length set per command
inline constexpr uint32_t kAvcPakObject = mfx_header(1, 2, 9, kAvcPakObjectDwords);
inline constexpr uint32_t kVc1PicState = mfx_header(2, 0, 0, kVc1PicDwords);
inline constexpr uint32_t kVc1PredPipeState = mfx_header(2, 0, 1, kVc1PredPipeDwords);
inline constexpr uint32_t kVc1DirectModeState = mfx_header(2, 0, 2, kVc1DirectModeDwords);
inline constexpr uint32_t kVc1BsdObject = mfx_header(2, 1, 8, kVc1BsdDwords);
inline constexpr uint32_t kMpeg2PicState = mfx_header(3, 0, 0, kMpeg2PicDwords);
inline constexpr uint32_t kMpeg2QmState = mfx_header(3, 0, 1, kMpeg2QmDwords);
inline constexpr uint32_t kMpeg2BsdObject = mfx_header(3, 1, 8, kMpeg2BsdDwords);
inline constexpr uint32_t kFlushDw4 = 0x13000002;           // MI_FLUSH_DW, 4 dwords
inline constexpr uint32_t kFlushDwVideoInvalidate = 1u << 7;

inline constexpr uint32_t kMaxWidthMbs = 128, kMaxHeightMbs = 128;   // 2048 x 2048 (1)
inline constexpr uint32_t kFrameStores = 16;
inline constexpr uint32_t kRefListEntries = 32;
}  // namespace mfx

// 2.1 enumerations.
enum class MfxCodec : uint8_t { Mpeg2 = 0, Vc1 = 1, Avc = 2 };

// ---------------------------------------------------------------- 3.2 sizes and the NV12 surface

// Scratch buffers of one stream, for a picture of `w` x `h` macroblocks (the 3.2 table); 0 for a buffer the codec does not use.
struct MfxScratchSizes {
  uint32_t intra_row_store = 0;
  uint32_t deblocking_row_store = 0;
  uint32_t bsd_mpc_row_store = 0;
  uint32_t mpr_row_store = 0;
  uint32_t direct_mv_per_field = 0;   // per picture: AVC needs this much for the top and as much again for the bottom field
  uint32_t direct_mv_per_picture = 0; // the whole per-picture allocation (AVC: both fields; VC-1: one)
  uint32_t bitplane = 0;
};
// False for sizes outside 1 to 128 macroblocks.
[[nodiscard]] bool mfx_decode_scratch_sizes(MfxCodec codec, uint32_t w, uint32_t h, MfxScratchSizes* out);

// A decoded picture as the engine writes it (1): NV12 in Y-major tiled memory. The luma plane is `luma_rows` rows (the height
// rounded up to a tile row), the interleaved chroma plane starts at row `chroma_row` (= luma_rows).
struct MfxSurface {
  uint64_t address = 0;          // graphics address, 4 KiB aligned
  uint32_t width = 0, height = 0;   // pixels, 1 to 2048
  uint32_t pitch = 0;            // bytes, a multiple of 128 (the Y tile's width), at most 128 KiB
  uint32_t chroma_row = 0;       // rows from the start to the chroma plane, at least `height`, a multiple of 32, below 8192
};
inline constexpr uint32_t kMfxTileWidth = 128, kMfxTileRows = 32, kMfxTileBytes = 4096;
// The layout this unit allocates for a `width` x `height` picture: the pitch and luma rows rounded up to whole Y tiles, the chroma
// plane after the luma plane, `bytes` the whole surface (whole tiles). False outside 1 to 2048.
struct MfxSurfaceLayout {
  uint32_t pitch = 0, luma_rows = 0, chroma_rows = 0;
  uint32_t bytes = 0;
};
[[nodiscard]] bool mfx_surface_layout(uint32_t width, uint32_t height, MfxSurfaceLayout* out);
[[nodiscard]] bool mfx_surface_valid(const MfxSurface& surface);

// ---------------------------------------------------------------- 3.3 frame stores

// The table from reference surface to frame-store slot (3.3). A key is any non-zero value that names a surface (its graphics
// address). update() frees the slots of surfaces that are no longer references and puts new references in free slots, keeping the slot
// of a surface that stays a reference. Owned by one decoding session (not shared between threads).
class MfxFrameStores {
 public:
  // `references`: the keys of every surface the next picture may refer to (duplicates allowed, 0 not). False (and the table unchanged)
  // for more than 16 distinct surfaces or a zero key.
  [[nodiscard]] bool update(ArrayView<const uint64_t> references);
  Optional<uint32_t> slot_of(uint64_t key) const;
  uint64_t key(uint32_t slot) const { return slot < mfx::kFrameStores ? keys_[slot] : 0; }
  uint32_t used() const;
  void clear();

 private:
  uint64_t keys_[mfx::kFrameStores] = {};
};

// ---------------------------------------------------------------- common commands (2.2, 3.2)

// MI_FLUSH_DW (4 dwords, 0x13000002) with bit 7, no post-sync operation: the start of every picture.
[[nodiscard]] intel_mem::MemStatus emit_mfx_flush(intel_mem::IntelMemCommandWriter& w);

struct MfxPipeMode {
  MfxCodec codec = MfxCodec::Avc;
  bool encode = false;
  bool pre_deblocking_output = false;
  bool post_deblocking_output = false;
  bool stream_out = false;     // encode only
};
// Dword 1: codec, decode/encode, the two outputs, stream-out, VLD; dword 2: boundary strength always computed (bit 0), stop on
// every error class (bits 4:2 zero), bit 6 set. Decoding needs exactly one output, stream-out only when encoding.
[[nodiscard]] intel_mem::MemStatus emit_mfx_pipe_mode_select(intel_mem::IntelMemCommandWriter& w, const MfxPipeMode& mode);
[[nodiscard]] intel_mem::MemStatus emit_mfx_surface_state(intel_mem::IntelMemCommandWriter& w, const MfxSurface& surface);

// The buffers of MFX_PIPE_BUF_ADDR_STATE: graphics addresses, 64-byte aligned, below 4 GiB; 0 for none.
struct MfxPipeBuffers {
  uint64_t pre_deblocking = 0;
  uint64_t post_deblocking = 0;
  uint64_t source = 0;          // encode: the uncompressed picture
  uint64_t stream_out = 0;      // encode
  uint64_t intra_row_store = 0;
  uint64_t deblocking_row_store = 0;
  uint64_t references[mfx::kFrameStores] = {};
  uint64_t mb_status = 0;       // encode
};
[[nodiscard]] intel_mem::MemStatus emit_mfx_pipe_buf_addr_state(intel_mem::IntelMemCommandWriter& w, const MfxPipeBuffers& buffers);
// Dword 1 the bitstream-parser / MPC row store, dword 2 the MPR row store, dword 3 the VC-1 bit plane (64-byte aligned, 0 for none).
[[nodiscard]] intel_mem::MemStatus emit_mfx_bsp_buf_base_addr_state(intel_mem::IntelMemCommandWriter& w, uint64_t bsd_mpc_row_store,
                                                                    uint64_t mpr_row_store, uint64_t bitplane);
// Decode: dword 1 the base of the slice-data buffer (4 KiB aligned, non-zero), every other dword 0.
[[nodiscard]] intel_mem::MemStatus emit_mfx_ind_obj_base_decode(intel_mem::IntelMemCommandWriter& w, uint64_t slice_data);
// Encode (5.2): dword 3 the VME output, dwords 9 and 10 the PAK-BSE start and upper bound (4 KiB aligned, start below the bound).
[[nodiscard]] intel_mem::MemStatus emit_mfx_ind_obj_base_encode(intel_mem::IntelMemCommandWriter& w, uint64_t vme_output,
                                                                uint64_t bitstream, uint64_t bitstream_end);

// ---------------------------------------------------------------- AVC (3.4)

enum class AvcStructure : uint8_t { Frame = 0, TopField = 1, BottomField = 3 };
enum class AvcSliceType : uint8_t { P = 0, B = 1, I = 2 };   // SP decodes as P, SI as I

struct AvcPicture {
  uint32_t width_mbs = 0, height_mbs = 0;   // frame height, also for field pictures
  AvcStructure structure = AvcStructure::Frame;
  bool scaling_matrices = false;            // the stream carries scaling matrices (MFX_AVC_QM_STATE is sent)
  int32_t chroma_qp_index_offset = 0, second_chroma_qp_index_offset = 0;   // -12 to 12
  bool mbaff = false;                       // mb_adaptive_frame_field_flag
  bool frame_mbs_only = true;
  bool transform_8x8 = false;
  bool direct_8x8_inference = false;
  bool constrained_intra_pred = false;
  bool reference = true;                    // nal_ref_idc != 0
  bool cabac = false;
  uint32_t chroma_format_idc = 1;           // 0 monochrome or 1 4:2:0 (1)

  bool field() const { return structure != AvcStructure::Frame; }
  bool mbaff_frame() const { return mbaff && !field(); }
  // Rows of macroblocks of the picture being decoded (half the frame for a field).
  uint32_t picture_height_mbs() const { return field() ? height_mbs / 2u : height_mbs; }
};
[[nodiscard]] bool avc_picture_valid(const AvcPicture& picture);
// 13 dwords, dwords 5 to 12 zero.
[[nodiscard]] intel_mem::MemStatus emit_mfx_avc_img_state(intel_mem::IntelMemCommandWriter& w, const AvcPicture& picture);

// Scaling lists as the stream (VA-API) gives them, copied unchanged: six 4x4 lists (intra Y, Cb, Cr, inter Y, Cb, Cr), two 8x8 lists
// (intra Y, inter Y).
struct AvcScalingLists {
  uint8_t list4x4[6][16] = {};
  uint8_t list8x8[2][64] = {};
};
// 26 dwords (mask 0x3F) or, with `with_8x8`, 58 dwords (mask 0xFF).
uint32_t avc_qm_dwords(bool with_8x8);
[[nodiscard]] intel_mem::MemStatus emit_mfx_avc_qm_state(intel_mem::IntelMemCommandWriter& w, const AvcScalingLists& lists, bool with_8x8);

// MFX_AVC_DIRECTMODE_STATE: per frame store the direct-mode MV buffers (top, bottom; a frame without a separate bottom buffer gives
// the top twice) and order counts (top, bottom); the same for the current picture. Empty stores are 0.
struct AvcDirectMode {
  uint64_t mv_top[mfx::kFrameStores] = {}, mv_bottom[mfx::kFrameStores] = {};
  int32_t poc_top[mfx::kFrameStores] = {}, poc_bottom[mfx::kFrameStores] = {};
  uint64_t current_mv_top = 0, current_mv_bottom = 0;
  int32_t current_poc_top = 0, current_poc_bottom = 0;
};
[[nodiscard]] intel_mem::MemStatus emit_mfx_avc_directmode_state(intel_mem::IntelMemCommandWriter& w, const AvcDirectMode& direct);

// One entry of a reference list (3.4): bit 6 long-term, bit 5 a whole frame, bits 4:1 the slot, bit 0 the bottom field; 0xFF unused;
// an entry whose picture is in no slot has bit 7 set.
struct AvcRefEntry {
  bool present = false;          // false: an unused entry (0xFF)
  Optional<uint32_t> slot;       // the frame store; empty: the picture is in no slot
  bool long_term = false;
  bool frame = true;             // refers to a whole frame, not one field
  bool bottom = false;
};
[[nodiscard]] bool avc_ref_entry_byte(const AvcRefEntry& entry, uint8_t* out);
inline constexpr uint8_t kAvcRefUnused = 0xFF;
inline constexpr uint8_t kAvcRefNotInSlot = 0x80;
// Dword 1 the list number (0 or 1), then 32 bytes, entry n in byte n.
[[nodiscard]] intel_mem::MemStatus emit_mfx_avc_ref_idx_state(intel_mem::IntelMemCommandWriter& w, uint32_t list,
                                                              const uint8_t (&entries)[mfx::kRefListEntries]);

// Explicit weights of one list: per entry luma weight, luma offset, Cb weight, Cb offset, Cr weight, Cr offset.
struct AvcWeightTable {
  int16_t entries[mfx::kRefListEntries][6] = {};
};
[[nodiscard]] intel_mem::MemStatus emit_mfx_avc_weightoffset_state(intel_mem::IntelMemCommandWriter& w, uint32_t list,
                                                                   const AvcWeightTable& table);

struct AvcSlice {
  AvcSliceType type = AvcSliceType::I;
  uint32_t first_mb_in_slice = 0;          // the syntax element (macroblock pairs in an MBAFF frame)
  uint32_t luma_log2_weight_denom = 0, chroma_log2_weight_denom = 0;   // 0 to 7
  uint32_t num_ref_idx_l0 = 0, num_ref_idx_l1 = 0;                     // active references, 1 to 32 where used
  int32_t slice_alpha_c0_offset_div2 = 0, slice_beta_offset_div2 = 0;  // -6 to 6
  uint32_t slice_qp = 26;                  // 26 + pic_init_qp_minus26 + slice_qp_delta, 0 to 51
  uint32_t cabac_init_idc = 0;
  uint32_t disable_deblocking_filter_idc = 0;   // 0 to 2
  bool direct_spatial_mv_pred = false;
  bool weighted_pred_flag = false;         // the PPS's, for P slices
  uint32_t weighted_bipred_idc = 0;        // the PPS's, for B slices (0 to 2)
  // The slice in the slice-data buffer (VA-API's slice_data_size and slice_data_offset) and the bit offset of its first macroblock
  // from the slice header start (after emulation-prevention bytes are removed; rounded up to a byte with CABAC).
  uint32_t data_size = 0, data_offset = 0;
  uint32_t first_mb_bit_offset = 0;
  AvcRefEntry ref_list[2][mfx::kRefListEntries];
  AvcWeightTable weights[2];
};
// The weighted-prediction indicator of dword 3 (weighted_pred_flag for P, weighted_bipred_idc for B, 0 for I).
uint32_t avc_weighted_prediction(const AvcSlice& slice);
// Whether MFX_AVC_WEIGHTOFFSET_STATE is sent, and for how many lists.
uint32_t avc_weight_lists(const AvcSlice& slice);
// Whether MFX_AVC_REF_IDX_STATE is sent, and for how many lists.
uint32_t avc_ref_lists(const AvcSlice& slice);

// Positions of the slice state (3.4): horizontal and vertical position of a macroblock number of the slice syntax.
struct AvcMbPosition {
  uint32_t mb_number = 0;   // dword 4 bits 14:0
  uint32_t x = 0, y = 0;
};
AvcMbPosition avc_mb_position(const AvcPicture& picture, uint32_t first_mb_in_slice);

// MFX_AVC_SLICE_STATE for decoding (11 dwords, 7 to 10 zero). `next`: the next slice of the picture, empty for the last (whose next
// position is (0, picture height)). With implicit weighted bi-prediction both denominators are written as 5. `zero_refs` writes the
// reference counts as 0 (3.3: no reference surface bound).
[[nodiscard]] intel_mem::MemStatus emit_mfx_avc_slice_state(intel_mem::IntelMemCommandWriter& w, const AvcPicture& picture,
                                                            const AvcSlice& slice, const AvcSlice* next, bool zero_refs);
// MFD_AVC_BSD_OBJECT: dword 1 = data_size - data_offset, dword 2 = data_offset, dword 4 the first macroblock's byte and bit.
[[nodiscard]] intel_mem::MemStatus emit_mfd_avc_bsd_object(intel_mem::IntelMemCommandWriter& w, const AvcSlice& slice);
// The phantom slices of 3.4: before a first slice that does not start at macroblock 0 (`first_real`), and after the last slice.
// Each is a slice state and an all-zero MFD_AVC_BSD_OBJECT.
inline constexpr uint32_t kAvcPhantomDwords = mfx::kAvcSliceDwords + mfx::kAvcBsdDwords;
[[nodiscard]] intel_mem::MemStatus emit_avc_phantom_slice_first(intel_mem::IntelMemCommandWriter& w, const AvcPicture& picture,
                                                                const AvcSlice& first_real);
[[nodiscard]] intel_mem::MemStatus emit_avc_phantom_slice_last(intel_mem::IntelMemCommandWriter& w, const AvcPicture& picture);

// ---------------------------------------------------------------- MPEG-2 (3.5)

struct Mpeg2Picture {
  uint32_t width_mbs = 0, height_mbs = 0;   // the frame's
  uint32_t picture_coding_type = 1;         // 1 I, 2 P, 3 B
  uint32_t f_code[2][2] = {{15, 15}, {15, 15}};
  uint32_t intra_dc_precision = 0;
  uint32_t picture_structure = 3;           // 1 top field, 2 bottom field, 3 frame
  bool top_field_first = false;             // the bitstream's flag (frames)
  bool first_field = true;                  // field pictures: this is the first field of the frame
  bool frame_pred_frame_dct = false, concealment_motion_vectors = false, q_scale_type = false, intra_vlc_format = false;
  bool alternate_scan = false;

  bool field() const { return picture_structure != 3; }
  uint32_t picture_height_mbs() const { return field() ? height_mbs / 2u : height_mbs; }
  // Dword 1 bit 11: for a frame the flag; for a field picture whether the top field comes first, from which field this is and
  // whether it is the first.
  bool top_field_first_bit() const;
};
[[nodiscard]] intel_mem::MemStatus emit_mfx_mpeg2_pic_state(intel_mem::IntelMemCommandWriter& w, const Mpeg2Picture& picture);
// `matrix`: the 64 bytes in the bitstream's zig-zag order; written in raster order. `type` 0 intra, 1 non-intra.
[[nodiscard]] intel_mem::MemStatus emit_mfx_mpeg2_qm_state(intel_mem::IntelMemCommandWriter& w, uint32_t type,
                                                           const uint8_t (&zigzag_matrix)[64]);
// The zig-zag scan order of MPEG-2 (raster index of the n-th coefficient).
extern const uint8_t kMpeg2ZigZag[64];

struct Mpeg2Slice {
  uint32_t data_offset = 0, data_size = 0;   // of the slice in the slice-data buffer
  uint32_t mb_bit_offset = 0;                // of the first macroblock from data_offset
  uint32_t vertical_position = 0;            // slice_vertical_position (macroblock rows; see mpeg2_fix_positions)
  uint32_t horizontal_position = 0;
  uint32_t quantiser_scale_code = 1;         // 1 to 31
};
// Some clients report the vertical position of a field picture's slices in frame rows: when any slice lies beyond the field height,
// every vertical position is halved (3.5).
void mpeg2_fix_positions(const Mpeg2Picture& picture, ArrayView<Mpeg2Slice> slices);
// MFD_MPEG2_BSD_OBJECT: `next` the next slice, empty for the last (which runs to the end of the picture).
[[nodiscard]] intel_mem::MemStatus emit_mfd_mpeg2_bsd_object(intel_mem::IntelMemCommandWriter& w, const Mpeg2Picture& picture,
                                                             const Mpeg2Slice& slice, const Mpeg2Slice* next);

// ---------------------------------------------------------------- VC-1 (3.6)

enum class Vc1Profile : uint8_t { Simple = 0, Main = 1, Advanced = 2 };
enum class Vc1PictureType : uint8_t { I = 0, P = 1, B = 2, BI = 3, Skipped = 4 };

struct Vc1Picture {
  uint32_t width_mbs = 0, height_mbs = 0;
  Vc1Profile profile = Vc1Profile::Main;
  uint32_t frame_coding_mode = 0;          // 0 progressive (the only one decoded: 1)
  Vc1PictureType type = Vc1PictureType::I;
  uint32_t conditional_overlap = 0;        // CONDOVER: 0 none, 2 all, 3 per macroblock
  bool pic_quantizer_type = false;
  bool half_qp = false;
  uint32_t dq_profile = 0;                 // 0 to 3
  uint32_t dq_edge_mask = 0;               // 4 bits
  uint32_t pquant = 1;                     // 1 to 31
  bool implicit_quantizer = false;         // QUANTIZER = 0 in the entry point
  bool overlap_flag = false;               // OVERLAP of the sequence / entry point
  bool loop_filter = false;
  uint32_t alt_pquant = 0;
  bool sync_marker = false;
  uint32_t reference_distance = 0;         // 0 to 31
  uint32_t mv_mode = 1;                    // unified: 0 mixed, 1 one MV, 2 half-pel, 3 half-pel bilinear
  bool fast_uvmc = false;
  bool four_mv_switch = false;
  uint32_t extended_mv_range = 0, extended_dmv_range = 0;
  uint32_t raw_bitplanes = 0;              // bits 0 to 6: field tx, AC pred, overflags, direct, skip, MV type, forward MB raw
  bool bitplane_present = false;           // any bit plane coded non-raw (or a skipped picture)
  uint32_t cbp_table = 0, intra_transform_dc_table = 0, ac_coding_set_idx1 = 0, ac_coding_set_idx2 = 0;
  uint32_t mb_mode_table = 0;
  bool mb_level_transform_type = false;
  uint32_t frame_level_transform_type = 0;
  uint32_t two_mv_block_pattern_table = 0, four_mv_block_pattern_table = 0, mv_table = 0;
  uint32_t bfraction = 0;                  // the BFRACTION code, 0 to 20
  bool backward_reference_is_p = false;    // B pictures: the backward reference was a P picture
  bool rounding_control = false;
  bool intensity_compensation = false;
  uint32_t luma_scale = 0, luma_shift = 0; // 6 bits each
  bool range_reduction_frame = false;
  uint32_t interpolation = 0;              // 0 half-pel bicubic, 1 quarter-pel bicubic, 2 half-pel bilinear
};
extern const uint8_t kVc1BFractionScale[21];
// The overlap smoothing bit of dword 2 by the VC-1 rules, only with OVERLAP set: simple and main profile when PQUANT >= 9 and the
// picture is not a B picture; advanced profile for P pictures when PQUANT >= 9, for I and BI pictures when PQUANT >= 9 or CONDOVER is
// not 0 (every or selected block boundaries).
bool vc1_overlap_smoothing(const Vc1Picture& picture);
// The picture type the engine is given (a skipped picture is a P picture).
uint32_t vc1_engine_picture_type(const Vc1Picture& picture);
// The backward reference distance of B pictures: reference_distance - ((scale * reference_distance) >> 8) - 1, at least 0.
uint32_t vc1_backward_reference_distance(const Vc1Picture& picture);
[[nodiscard]] intel_mem::MemStatus emit_mfx_vc1_pic_state(intel_mem::IntelMemCommandWriter& w, const Vc1Picture& picture);
[[nodiscard]] intel_mem::MemStatus emit_mfx_vc1_pred_pipe_state(intel_mem::IntelMemCommandWriter& w, const Vc1Picture& picture);
// Dword 1 the buffer the current picture writes (P and skipped pictures), dword 2 the one read (B pictures); 64-byte aligned or 0.
[[nodiscard]] intel_mem::MemStatus emit_mfx_vc1_directmode_state(intel_mem::IntelMemCommandWriter& w, uint64_t write_buffer,
                                                                 uint64_t read_buffer);

// The bit-plane buffer: 4 bits per macroblock, two per byte (the even macroblock of a row in the low nibble, the odd one in the high
// nibble), rows of (w + 1) / 2 bytes. Bytes for a picture of w x h macroblocks.
uint32_t vc1_bitplane_bytes(uint32_t w, uint32_t h);
// Packs per-macroblock bit-plane values (`values[y * w + x]`, the 4-bit value of each macroblock as VA-API's combined planes give it)
// into the hardware layout, every byte written. False when `values` or `out` is short or a value has more than 4 bits.
// vc1_skipped_bitplane() fills the buffer of a skipped picture (every macroblock 2).
[[nodiscard]] bool vc1_pack_bitplane(uint32_t w, uint32_t h, ArrayView<const uint8_t> values, ArrayView<uint8_t> out);
[[nodiscard]] bool vc1_skipped_bitplane(uint32_t w, uint32_t h, ArrayView<uint8_t> out);

struct Vc1Slice {
  uint32_t data_offset = 0, data_size = 0;
  uint32_t mb_bit_offset = 0;              // of the first macroblock from data_offset (advanced profile: recomputed by the caller
                                           // over the header without emulation-prevention bytes)
  uint32_t vertical_position = 0;          // first macroblock row of the slice
};
// `next_row`: the next slice's vertical position, the picture height for the last.
[[nodiscard]] intel_mem::MemStatus emit_mfd_vc1_bsd_object(intel_mem::IntelMemCommandWriter& w, const Vc1Slice& slice, uint32_t next_row);

}  // namespace hardware::intel_gen6
