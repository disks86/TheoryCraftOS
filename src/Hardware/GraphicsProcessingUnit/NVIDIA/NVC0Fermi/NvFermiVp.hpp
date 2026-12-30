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

// The video decode command protocol of the Fermi MSVLD, MSPDEC and MSPPP firmware (docs/Hardware/Nvidia/NVC0Fermi.Video.md, which
// refers to NVE0Kepler.Video.md sections 3 to 8 for the parts shared by VP3, VP4 and VP5), as pure builders that touch no hardware:
//
//   - the engines' generation (VP4 below chipset 0xd0, VP5 from it) and the limits Mesa reports for each (Video.md 1, 5);
//   - the buffers of one decoder (Kepler 4): the bitstream buffer and its fixed layout, the intermediate buffer with its slice records,
//     bucket and macroblock ring, the reference buffer with one field-split slot per picture, the null slot and the temporary area;
//   - the VP4 vuc microcode of Video.md 2 (size checks, the trailing run stripped, the per-codec split and the fw_sizes word);
//   - the channel setup of Video.md 3 (the three objects on subchannels 5, 6 and 7, codec and timeout, the optional fence check);
//   - per frame: the stream parameters and the bitstream with its end sequence (Kepler 5.1), the BSP picture parameters of MPEG-1/2,
//     VC-1 and H.264 (5.2) with the command word and submission (5.3, 5.4); the VP picture parameters (6.2) and submission (6.1, 6.3,
//     with the VP4 microcode words); the PPP submission (8); every stage optionally with its semaphore release (3);
//   - the status area the firmware writes (7).
//
// Every address given to a method is a GPU virtual address shifted right by 8 (Kepler 3): the builders take byte addresses, refuse
// one that is not 256-byte aligned or outside the 40-bit space, and do the shift.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiBlockLinear.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

// ---- Engines and objects (Video.md 1, 3) ----

inline constexpr uint8_t kNvfSubcBsp = 5;
inline constexpr uint8_t kNvfSubcVp = 6;
inline constexpr uint8_t kNvfSubcPpp = 7;
// The classes are NvFermiChip.hpp's kNvfClassMsvld, kNvfClassMspdec, kNvfClassMsppp.
// SET_OBJECT data (10.6: class in bits 15:0, engine in bits 20:16): the handles Mesa binds, whose engine fields are the runlist IDs of 13.3.
inline constexpr uint32_t kNvfObjectBsp = 0x000390b1;
inline constexpr uint32_t kNvfObjectVp = 0x000190b2;
inline constexpr uint32_t kNvfObjectPpp = 0x000290b3;

// Methods shared by the three classes (Kepler 3).
inline constexpr uint32_t kNvfVpSetObject = 0x0000;
inline constexpr uint32_t kNvfVpCodec = 0x0200;
inline constexpr uint32_t kNvfVpTimeout = 0x0204;
inline constexpr uint32_t kNvfVpSemaphoreHigh = 0x0240;
inline constexpr uint32_t kNvfVpSemaphoreLow = 0x0244;
inline constexpr uint32_t kNvfVpSemaphorePayload = 0x0248;
inline constexpr uint32_t kNvfVpExecute = 0x0300;
inline constexpr uint32_t kNvfVpReleaseOnly = 0x0304;

enum class NvFermiVpCodec : uint8_t { Mpeg1, Mpeg2, Vc1, H264 };
const char* nvf_vp_codec_name(NvFermiVpCodec codec);

NvFermiVideo nvf_vp_generation(uint16_t chipset);   // Video.md 1: below 0xd0 VP4, from 0xd0 VP5

struct NvFermiVpLimits {
  uint32_t max_width = 0, max_height = 0, max_macroblocks = 0;
};
NvFermiVpLimits nvf_vp_limits(NvFermiVideo generation, NvFermiVpCodec codec);   // Video.md 5

// ---- Buffers (Kepler 4) ----

inline constexpr uint64_t kNvfVpBitstreamInitial = 1ull << 20;   // 1 MiB, grown in 1 MiB steps
inline constexpr uint64_t kNvfVpBitstreamStep = 1ull << 20;
inline constexpr uint32_t kNvfVpBspPictureOffset = 0x000;
inline constexpr uint32_t kNvfVpStreamOffset = 0x100;
inline constexpr uint32_t kNvfVpVpPictureOffset = 0x200;
inline constexpr uint32_t kNvfVpStatusOffset = 0x500;
inline constexpr uint32_t kNvfVpStatusBytes = 0x200;
inline constexpr uint32_t kNvfVpStreamDataOffset = 0x700;
inline constexpr uint32_t kNvfVpEndSequenceBytes = 16;
inline constexpr uint32_t kNvfVpBitstreamSlack = 0x100;          // the "plus 256 bytes" of the growth rule
inline constexpr uint64_t kNvfVpBitplaneBytes = 0x400;
inline constexpr uint64_t kNvfVpInterAlign = 4ull << 20;
inline constexpr uint32_t kNvfVpMaxReferences = 16;               // methods 0x0724-0x0734 and 0x0400-0x0434 (Kepler 6.3)
inline constexpr uint32_t kNvfVpMaxSlicesH264 = 0x1fff;           // 13 bits: 15:4 plus bit 20 (Kepler 5.3)
inline constexpr uint32_t kNvfVpMaxSlices = 0xfff;                // 12 bits for the other codecs
inline constexpr uint8_t kNvfVpKind = 0xfe;                       // every decoder buffer: generic 16Bx2 block linear (Kepler 3)
inline constexpr uint32_t kNvfVpTileMode = 0x10;                  // block height 2 GOBs
inline constexpr uint32_t kNvfVpUcodeBytes = 0x4000;              // the VP4 microcode buffer (Video.md 2)

// The fixed sizes of one decoder for a stream of `width` x `height` pixels with `max_references` reference slots. Offsets within a
// reference slot (y2, cbcr, cbcr2) are in 256-byte units, everything else in bytes.
struct NvFermiVpLayout {
  NvFermiVpCodec codec = NvFermiVpCodec::Mpeg2;
  uint32_t width = 0, height = 0;
  uint32_t mb_w = 0, mb_h = 0;           // mb(w), mb(h)
  uint32_t max_references = 0;
  uint64_t bitstream_bytes = 0;          // of each of the two bitstream buffers
  uint64_t inter_bytes = 0;              // of each of the two intermediate buffers
  uint32_t bucket_size = 0;              // 256-byte units (0 for MPEG-1/2, mb(w) * 3 otherwise)
  uint64_t ref_stride = 0;               // bytes per reference slot
  uint32_t y2 = 0, cbcr = 0, cbcr2 = 0;  // plane offsets in a slot, 256-byte units
  uint64_t tmp_stride = 0;               // H.264: bytes of co-located data per picture (0 for the others)
  uint64_t tmp_bytes = 0;                // the temporary area after the slots
  uint64_t ref_bytes = 0;                // ref_stride * (max_references + 2) + tmp_bytes
  bool bitplane = false;                 // the 0x400-byte bit-plane buffer is needed (MPEG-1/2 and VC-1)

  uint32_t null_slot() const { return max_references + 1; }
  uint64_t slot_offset(uint32_t slot) const { return ref_stride * slot; }
  uint64_t tmp_offset() const { return ref_stride * (uint64_t{max_references} + 2); }
};

// BadArgument for a zero size, a size above the generation's limits (macroblocks included), an MPEG-1/2 width that is not a multiple of
// 16 (Kepler 9), max_references of 0 or above 16, or above 2 for MPEG-1/2 and VC-1 (their forward and backward pictures).
[[nodiscard]] NvFermiStatus nvf_vp_layout(NvFermiVideo generation, NvFermiVpCodec codec, uint32_t width, uint32_t height,
                                          uint32_t max_references, NvFermiVpLayout* out);

// The bitstream buffer a frame of `stream_bytes` (slices, start codes included, without the end sequence) needs: the current size when it
// fits with the 256 spare bytes, else the next multiple of 1 MiB that does. 0 when the stream exceeds the 24-bit length field.
uint64_t nvf_vp_bitstream_size_for(uint64_t current, uint64_t stream_bytes);
// Grows the intermediate buffer to 4 x the bitstream buffer when that is larger (Kepler 4).
uint64_t nvf_vp_inter_size_for(uint64_t current, uint64_t bitstream_bytes);

// The per-frame parts of the intermediate buffer (Kepler 4), all in 256-byte units.
struct NvFermiVpFrameSizes {
  uint32_t slice_size = 0;    // (0x200 * slice_count) >> 8: one 512-byte record per slice
  uint32_t bucket_size = 0;
  uint32_t ring_size = 0;     // (inter_bytes >> 8) - bucket_size - slice_size
  uint32_t slice_count = 0;
};
// BadArgument for no slice, more than one slice outside H.264, more slices than the command word holds, or slice records and bucket that
// leave no ring.
[[nodiscard]] NvFermiStatus nvf_vp_frame_sizes(const NvFermiVpLayout& layout, uint64_t inter_bytes, uint32_t slice_count,
                                               NvFermiVpFrameSizes* out);

// ---- VP4 microcode (Video.md 2) ----

inline constexpr uint32_t kNvfVpUcodeMinimum = 1000;   // Mesa's presence test: the file must be larger
// The vuc file name of a codec ("nouveau/vuc-mpeg12-0", "nouveau/vuc-vc1-0", "nouveau/vuc-h264-0").
const char* nvf_vp_ucode_name(NvFermiVpCodec codec);
// Checks a vuc image and computes the fw_sizes word (Video.md 2): larger than 1000 bytes, smaller than 0x4000, a multiple of 256; the trailing run of 32-bit words equal to the last one is stripped, leaving L bytes; L's low
// byte must be the codec's marker (0xe0, 0xac, 0x70) and L must exceed the split S; fw_sizes = S << 16 | (L - S). NoFirmware for a
// file that fails a check (the codec is then not offered), BadArgument for an empty view.
[[nodiscard]] NvFermiStatus nvf_vp_ucode_check(NvFermiVpCodec codec, ConstByteView file, uint32_t* fw_sizes);

// ---- Channel setup (Video.md 3) ----

inline constexpr uint32_t kNvfVpSetupMethods = 9;
// The three SET_OBJECTs (subchannels 5, 6, 7), then on each subchannel 0x0200 = codec and 0x0204 = 0. BSP and VP take 1 MPEG-1/2,
// 2 VC-1, 3 H.264; PPP 3 for MPEG-1/2 and H.264, 2 for VC-1. NoSpace when `out` has fewer than kNvfVpSetupMethods entries.
[[nodiscard]] NvFermiStatus nvf_vp_setup_methods(NvFermiVpCodec codec, ArrayView<NvFermiPushMethod> out, uint32_t* count);

inline constexpr uint32_t kNvfVpFenceCheckMethods = 12;
// The fence check: on each subchannel the semaphore at fence + 0 (BSP), + 0x10 (VP), + 0x20 (PPP) with `sequence`, then 0x0304 = 0.
// BadArgument for a fence address outside 40 bits less 0x30 bytes or not 16-byte aligned.
[[nodiscard]] NvFermiStatus nvf_vp_fence_check_methods(uint64_t fence_va, uint32_t sequence, ArrayView<NvFermiPushMethod> out,
                                                       uint32_t* count);

// A semaphore release after a stage (0x0240-0x0248 with 0x0300 bit 0): `enabled` false gives 0x0300 = 0.
struct NvFermiVpSemaphore {
  bool enabled = false;
  uint64_t va = 0;            // 4-byte aligned, 40 bits
  uint32_t payload = 0;
};

// ---- Per-frame parameters (Kepler 5.2, 6.2, 8) ----

struct NvFermiVpMpeg12Picture {
  uint8_t picture_structure = 3;       // 1 top field, 2 bottom field, 3 frame (always 3 for MPEG-1)
  uint8_t picture_coding_type = 1;     // 1 I, 2 P, 3 B
  uint8_t intra_dc_precision = 0;
  bool frame_pred_frame_dct = false, concealment_motion_vectors = false, intra_vlc_format = false, alternate_scan = false;
  bool q_scale_type = false, top_field_first = false;
  bool full_pel_forward = false, full_pel_backward = false;   // MPEG-1
  uint8_t f_code[2][2] = {{15, 15}, {15, 15}};               // [forward/backward][horizontal/vertical], as in the bitstream
  uint8_t intra_matrix[64] = {};
  uint8_t non_intra_matrix[64] = {};
};

struct NvFermiVpVc1Picture {
  uint8_t profile = 1;                 // 0 simple (refused by VP: Kepler 6.1), 1 main, 2 advanced
  bool postprocflag = false, pulldown = false, interlace = false, tfcntrflag = false, finterpflag = false, psf = false;
  bool multires = false, syncmarker = false, rangered = false, panscan_flag = false, refdist_flag = false;
  bool extended_mv = false, extended_dmv = false, overlap = false, vstransform = false, loopfilter = false, fastuvmc = false;
  uint8_t maxbframes = 0, dquant = 0, quantizer = 0;
  uint8_t pquant = 0;                  // PPP's method 0x0400 = PQUANT << 11 (5 bits)
};

struct NvFermiVpH264Reference {
  bool valid = false;
  uint8_t slot = 0;                    // its reference slot (0 .. max_references)
  bool top_is_reference = false, bottom_is_reference = false;
  bool long_term = false;
  bool field_coded = false;            // the reference was coded as fields
  uint8_t top_marking = 0, bottom_marking = 0;   // 0 unused, 1 short-term, 2 long-term (only for a decoded field)
  int32_t top_poc = 0, bottom_poc = 0;
  uint32_t frame_idx = 0;              // FrameNum, or LongTermFrameIdx
};

struct NvFermiVpH264Picture {
  uint8_t chroma_format_idc = 1;
  uint8_t log2_max_frame_num_minus4 = 0, pic_order_cnt_type = 0, log2_max_pic_order_cnt_lsb_minus4 = 0;
  bool delta_pic_order_always_zero = false, frame_mbs_only = true, direct_8x8_inference = false, entropy_coding_mode = false;
  bool bottom_field_pic_order_in_frame_present = false, weighted_pred = false, deblocking_filter_control_present = false;
  bool redundant_pic_cnt_present = false, transform_8x8_mode = false, mb_adaptive_frame_field = false, constrained_intra_pred = false;
  uint8_t num_ref_idx_l0_active_minus1 = 0, num_ref_idx_l1_active_minus1 = 0, weighted_bipred_idc = 0;
  int8_t pic_init_qp_minus26 = 0, chroma_qp_index_offset = 0, second_chroma_qp_index_offset = 0;
  bool field_pic = false, bottom_field = false;
  bool is_reference = false;
  bool second_field = false;           // the target slot already holds the opposite field of the same frame
  uint16_t frame_num = 0;
  uint8_t target_slot = 0;
  int32_t top_poc = 0, bottom_poc = 0;
  NvFermiVpH264Reference refs[kNvfVpMaxReferences];
  uint8_t scaling4[6][16] = {};        // raster order, as the parameter sets hold them
  uint8_t scaling8[2][64] = {};
};

// Writes the BSP picture parameters (bitstream buffer + 0x000, 256 bytes cleared first). `buffer` is the whole bitstream buffer.
// BadArgument for a buffer smaller than the fixed header (0x700 bytes) or a value outside its field.
[[nodiscard]] NvFermiStatus nvf_vp_bsp_mpeg12(const NvFermiVpLayout& layout, const NvFermiVpMpeg12Picture& picture, ByteView buffer);
[[nodiscard]] NvFermiStatus nvf_vp_bsp_vc1(const NvFermiVpLayout& layout, const NvFermiVpVc1Picture& picture, ByteView buffer);
[[nodiscard]] NvFermiStatus nvf_vp_bsp_h264(const NvFermiVpLayout& layout, const NvFermiVpH264Picture& picture, ByteView buffer);

// Writes the VP picture parameters (bitstream buffer + 0x200, 0x300 bytes cleared first), with the frame's sizes.
[[nodiscard]] NvFermiStatus nvf_vp_vp_mpeg12(const NvFermiVpLayout& layout, const NvFermiVpFrameSizes& sizes,
                                             const NvFermiVpMpeg12Picture& picture, ByteView buffer);
[[nodiscard]] NvFermiStatus nvf_vp_vp_vc1(const NvFermiVpLayout& layout, const NvFermiVpFrameSizes& sizes,
                                          const NvFermiVpVc1Picture& picture, ByteView buffer);
[[nodiscard]] NvFermiStatus nvf_vp_vp_h264(const NvFermiVpLayout& layout, const NvFermiVpFrameSizes& sizes,
                                           const NvFermiVpH264Picture& picture, ByteView buffer);

// Places one frame's bitstream (Kepler 5.1, 5.4 step 1): the slices back to back from +0x700 (each prefixed with 00 00 01 when
// `add_start_codes`), the end sequence (marker, 0, marker, 0), the stream parameters at +0x100 (0x100..0x1ff cleared; total length with
// the end sequence, 0x110 = 1), and the status area cleared. `*stream_bytes` gets the total length. NoSpace when the frame does not fit
// the buffer with the 256 spare bytes (nvf_vp_bitstream_size_for says how large it must be), BadArgument for no slice.
[[nodiscard]] NvFermiStatus nvf_vp_place_bitstream(NvFermiVpCodec codec, ArrayView<const ConstByteView> slices, bool add_start_codes,
                                                   ByteView buffer, uint32_t* stream_bytes);
uint32_t nvf_vp_end_marker(NvFermiVpCodec codec);   // 0xb7010000, 0x0a010000, 0x0b010000

// ---- Submissions (Kepler 5.3-5.4, 6.1, 6.3, 8) ----

// The addresses and numbers of one frame. All addresses are channel VAs of the buffers' starts, 256-byte aligned.
struct NvFermiVpFrame {
  const NvFermiVpLayout* layout = nullptr;
  NvFermiVpFrameSizes sizes;
  uint32_t sequence = 0;               // the frame sequence number
  uint64_t bitstream_va = 0;           // this frame's bitstream buffer
  uint64_t inter_va = 0;               // this frame's intermediate buffer
  uint64_t bitplane_va = 0;            // MPEG-1/2 and VC-1
  uint64_t ref_va = 0;                 // the reference buffer
  uint8_t target_slot = 0;
  // Reference slots of the picture (MPEG-1/2, VC-1: 0 forward, 1 backward; H.264: in the order of NvFermiVpH264Picture::refs); a slot
  // of 0xff is unused and gets the last valid reference before it, or the null slot (Kepler 6.3 step 4).
  uint8_t ref_slots[kNvfVpMaxReferences] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                            0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  bool mpeg2_frame_structure_4 = false; // MPEG-2 given as picture_structure 4 (never produced by Mesa; command 0x1111)
  uint8_t vc1_profile = 1;
  // VP4: the microcode words (Video.md 2); both 0 on VP5.
  uint32_t ucode_sizes = 0;
  uint64_t ucode_va = 0;
};

inline constexpr uint32_t kNvfVpBspMaxMethods = 5 + 8 + 4;
inline constexpr uint32_t kNvfVpVpMaxMethods = 7 + 2 + 5 + 14 + 1 + 4;
inline constexpr uint32_t kNvfVpPppMaxMethods = 10 + 1 + 2 + 4;

uint32_t nvf_vp_bsp_command(NvFermiVpCodec codec, uint32_t slice_count);   // Kepler 5.3 (watchdog on)
uint32_t nvf_vp_vp_command(NvFermiVpCodec codec, bool mpeg2_structure_4);  // Kepler 6.1

// BSP (Kepler 5.4 steps 2-5), on subchannel 5. BadArgument for a missing layout, a misaligned or out-of-range address, a slice count the
// command word cannot hold; NoSpace when `out` is short.
[[nodiscard]] NvFermiStatus nvf_vp_bsp_methods(const NvFermiVpFrame& frame, const NvFermiVpSemaphore& semaphore,
                                               ArrayView<NvFermiPushMethod> out, uint32_t* count);
// VP (Kepler 6.3), on subchannel 6. Also BadArgument for a target or reference slot beyond max_references and for VC-1 simple profile.
[[nodiscard]] NvFermiStatus nvf_vp_vp_methods(const NvFermiVpFrame& frame, const NvFermiVpSemaphore& semaphore,
                                              ArrayView<NvFermiPushMethod> out, uint32_t* count);

// The output surfaces of PPP (Kepler 8): NV12 as two interlaced R8 / R8G8 two-layer arrays, block linear (kind 0xfe, block height 2).
struct NvFermiVpOutput {
  uint32_t width = 0, height = 0;       // the surface's picture size
  uint64_t luma_va = 0, chroma_va = 0;  // 256-byte aligned
  uint64_t luma_bytes = 0, chroma_bytes = 0;   // whole surfaces (both layers): layer 1 starts at half of it
};
// The layout of the output surfaces of a `width` x `height` picture: each layer is (width) x ((height + 1) / 2) R8 for luma and
// (width / 2) x ((height / 2 + 1) / 2) R8G8 for chroma, pitch rounded to 64 bytes, rows to the 16 of a 2-GOB block.
struct NvFermiVpOutputLayout {
  uint32_t luma_pitch = 0, luma_rows = 0;      // per layer
  uint32_t chroma_pitch = 0, chroma_rows = 0;  // bytes per row (2 per chroma sample pair)
  uint64_t luma_layer = 0, chroma_layer = 0;   // bytes per layer
};
[[nodiscard]] NvFermiStatus nvf_vp_output_layout(uint32_t width, uint32_t height, NvFermiVpOutputLayout* out);

// PPP (Kepler 8), on subchannel 7: the burst 0x0700-0x0724 converting the target slot, VC-1's 0x0400, then 0x0734/0x0738.
[[nodiscard]] NvFermiStatus nvf_vp_ppp_methods(const NvFermiVpFrame& frame, const NvFermiVpOutput& output, uint8_t vc1_pquant,
                                               const NvFermiVpSemaphore& semaphore, ArrayView<NvFermiPushMethod> out,
                                               uint32_t* count);

// ---- Status area (Kepler 7) ----

struct NvFermiVpStatus {
  uint32_t bsp_sequence = 0, bsp_position = 0;
  uint32_t bsp_frame_status = 0;        // of frame (sequence & 15)
  uint32_t vp_sequence = 0, vp_position = 0;
  uint32_t vp_frame_status = 0;
  uint16_t vp_row = 0;                  // macroblock row reached
  uint32_t vp_stage = 0;
  uint16_t end_positions = 0, interrupt_records = 0;
  bool bsp_done = false;                // bsp_sequence is the frame's and its status is 2 (a successful parse)
  bool vp_done = false;                 // vp_sequence is the frame's and the stage's low byte is 0xff
  bool vp_error = false;                // VP's status for the frame above 1
};
// Reads the status area (`area` = the 0x200 bytes at +0x500) for frame `sequence`. BadArgument for a short view.
[[nodiscard]] NvFermiStatus nvf_vp_read_status(ConstByteView area, uint32_t sequence, NvFermiVpStatus* out);

}  // namespace hardware::nv_fermi
