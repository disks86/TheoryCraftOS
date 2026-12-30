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

// The VP5 decode protocol of the Kepler video firmware (docs/Hardware/Nvidia/NVE0Kepler.Video.md, status file L3): the pure part, with
// no hardware and no stream parser behind it.
//
//   - Sizes (Video.md 4): the bitstream buffer (1 MiB, grown in 1 MiB steps), the intermediate buffer (align(w * h * 2, 4 MiB), at least
//     four bitstream buffers), its slice records, bucket and macroblock ring, the reference buffer of field-split picture slots with
//     the null slot and the temporary area, the bit-plane buffer; and the output surfaces MSPPP writes (two-layer R8 and R8G8 arrays,
//     block linear with 2-GOB blocks, one layer per field; Mesa's video layout, see the status file).
//   - The structures the firmware reads from the bitstream buffer: BSP picture parameters (5.2) for MPEG-1/2, VC-1 and H.264, the
//     stream parameters (5.1) and the end sequence, VP picture parameters (6.2) for the three codecs, and the status area it writes (7).
//   - The command words (5.3, 6.1, 8) and the method bursts of each engine (3, 5.4, 6.3, 8), on subchannel 2 of the engine's channel,
//     with the optional completion semaphore (0x0240-0x0248, EXECUTE bit 0).
//
// Every address handed to the methods is a GPU virtual address in 256-byte units (32 bits: the 40-bit space); a builder refuses an
// address that is not 256-byte aligned or does not fit. A builder writes the whole burst or nothing (the push writer is rewound).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_kepler {

enum class NvKeplerVpCodec : uint8_t { Mpeg1, Mpeg2, Vc1, H264 };
// The engine a burst is for (Video.md 1).
enum class NvKeplerVpStage : uint8_t { Bsp, Vp, Ppp };

inline constexpr uint32_t kNvKeplerVpSubchannel = 2;   // Video.md 1: the object is bound on subchannel 2 of each channel

// Methods common to the three classes (Video.md 3), and the bases of the parameter and command bursts.
namespace vpm {
inline constexpr uint32_t kCodecSelect = 0x0200;
inline constexpr uint32_t kWatchdogTimeout = 0x0204;
inline constexpr uint32_t kSemaphoreHigh = 0x0240;
inline constexpr uint32_t kSemaphoreLow = 0x0244;
inline constexpr uint32_t kSemaphorePayload = 0x0248;
inline constexpr uint32_t kExecute = 0x0300;
inline constexpr uint32_t kExecuteRelease = 0x1;       // bit 0: release the semaphore when the work is complete
inline constexpr uint32_t kSemaphoreReleaseOnly = 0x0304;
inline constexpr uint32_t kParameters = 0x0400;
inline constexpr uint32_t kCommand = 0x0700;
inline constexpr uint32_t kVpTemporary = 0x071c;       // 6.3 step 2
inline constexpr uint32_t kVpStatus = 0x0724;          // 6.3 step 3
inline constexpr uint32_t kVpSliceCount = 0x0438;      // 6.3 step 5
inline constexpr uint32_t kPppSequence = 0x0734;       // 8 step 3
}  // namespace vpm

// The bitstream buffer (Video.md 4).
inline constexpr uint32_t kNvKeplerVpBspPicture = 0x000;
inline constexpr uint32_t kNvKeplerVpStreamParameters = 0x100;
inline constexpr uint32_t kNvKeplerVpVpPicture = 0x200;
inline constexpr uint32_t kNvKeplerVpVpPictureBytes = 0x300;
inline constexpr uint32_t kNvKeplerVpStatus = 0x500;
inline constexpr uint32_t kNvKeplerVpStatusBytes = 0x200;
inline constexpr uint32_t kNvKeplerVpStream = 0x700;
inline constexpr uint64_t kNvKeplerVpBitstreamStep = uint64_t{1} << 20;   // initial size and growth step
inline constexpr uint64_t kNvKeplerVpStreamSlack = 256;                    // a frame's stream plus this must fit
inline constexpr uint64_t kNvKeplerVpIntermediateAlign = uint64_t{4} << 20;
inline constexpr uint32_t kNvKeplerVpBitplaneBytes = 0x400;
inline constexpr uint32_t kNvKeplerVpEndBytes = 16;                        // the end sequence (5.1)
inline constexpr uint32_t kNvKeplerVpSliceRecordBytes = 0x200;             // one record per slice in the intermediate buffer
inline constexpr uint32_t kNvKeplerVpMaxSlices = 0x1fff;                   // 13 bits of the BSP command word (5.3)
inline constexpr uint32_t kNvKeplerVpMaxH264References = 16;               // VP picture parameters hold 16 reference entries
inline constexpr uint8_t kNvKeplerVpKind = 0xfe;                           // 3: generic 16Bx2 block linear
inline constexpr uint32_t kNvKeplerVpTileMode = 0x10;                      // 3: block height 2 GOBs
inline constexpr uint32_t kNvKeplerVpBlockRows = 16;                       // 8-row GOBs, 2 a block
inline constexpr uint32_t kNvKeplerVpBlockBytes = 1024;                    // one 64-byte by 16-row block

// The limits Mesa reports for VP5 (Video.md 9).
struct NvKeplerVpLimits {
  uint32_t max_width = 0, max_height = 0, max_macroblocks = 0;
  uint32_t max_references = 0;   // reference pictures a decoder keeps (MPEG and VC-1: the two anchors)
};
NvKeplerVpLimits nvk_vp_limits(NvKeplerVpCodec codec);

// The buffers of one decoder (Video.md 4) for a picture size and a number of references.
struct NvKeplerVpLayout {
  NvKeplerVpCodec codec = NvKeplerVpCodec::H264;
  uint32_t width = 0, height = 0;          // the decoder's (coded) size in pixels
  uint32_t mb_width = 0, mb_height = 0;    // mb(w), mb(h)
  uint32_t max_references = 0;             // slots 0..max_references hold pictures; max_references + 1 is the null slot
  uint64_t bitstream_bytes = 0;            // each of the two bitstream buffers
  uint64_t intermediate_bytes = 0;         // each of the two intermediate buffers
  uint32_t bucket_units = 0;               // bucket_size, 256-byte units
  uint64_t ref_stride = 0;                 // bytes of one picture slot
  uint32_t y2 = 0, cbcr = 0, cbcr2 = 0;    // plane offsets in a slot, 256-byte units (4: luma second field, chroma first and second)
  uint64_t tmp_stride = 0;                 // H.264: bytes of one picture's co-located motion data
  uint64_t tmp_offset = 0;                 // the temporary area: ref_stride * (max_references + 2)
  uint64_t tmp_bytes = 0;
  uint64_t reference_bytes = 0;            // the whole reference buffer
  bool bitplane = false;                   // MPEG-1/2 and VC-1 have the 0x400-byte bit-plane buffer

  uint32_t null_slot() const { return max_references + 1; }
  uint64_t slot_offset(uint32_t slot) const { return ref_stride * slot; }
};
// BadArgument for a size outside table 9 (or not a multiple of 16 wide for MPEG-1/2), max_references 0 or above the codec's limit.
[[nodiscard]] NvKeplerStatus nvk_vp_layout(NvKeplerVpCodec codec, uint32_t width, uint32_t height, uint32_t max_references,
                                           NvKeplerVpLayout* out);
// A frame whose raw stream (end sequence included) is `stream_bytes` needs a bitstream buffer of at least 0x700 + stream + 256 bytes:
// the buffer grows in 1 MiB steps, and the intermediate buffer to at least four times it. `*grown` says whether the sizes changed (the
// buffers must then be allocated again). BadArgument for a stream the 24-bit length field cannot describe.
[[nodiscard]] NvKeplerStatus nvk_vp_fit_stream(NvKeplerVpLayout& layout, uint64_t stream_bytes, bool* grown);

// The intermediate buffer of one frame (Video.md 4), 256-byte units: the slice records at 0, the bucket at slice_units, the ring after.
struct NvKeplerVpInterSizes {
  uint32_t slice_units = 0, bucket_units = 0, ring_units = 0;
  uint64_t bucket_offset() const { return uint64_t{slice_units} << 8; }
  uint64_t ring_offset() const { return (uint64_t{slice_units} + bucket_units) << 8; }
};
// BadArgument for no slices, more than 8191 (or more than one for MPEG-1/2 and VC-1, which count one), or no room left for the ring.
[[nodiscard]] NvKeplerStatus nvk_vp_inter_sizes(const NvKeplerVpLayout& layout, uint32_t slices, NvKeplerVpInterSizes* out);

// ---- Picture descriptions ----

// MPEG-1/2 (ISO 13818-2 picture header and coding extension; MPEG-1 as picture_structure 3, frame_pred_frame_dct 1).
struct NvKeplerVpMpeg12Picture {
  uint8_t picture_structure = 3;      // 1 top field, 2 bottom field, 3 frame
  uint8_t picture_coding_type = 1;    // 1 I, 2 P, 3 B
  uint8_t intra_dc_precision = 0;
  bool frame_pred_frame_dct = true;
  bool concealment_motion_vectors = false;
  bool intra_vlc_format = false;
  bool alternate_scan = false;
  bool q_scale_type = false;
  bool top_field_first = false;
  bool full_pel_forward_vector = false, full_pel_backward_vector = false;   // MPEG-1
  uint8_t f_code[2][2] = {{15, 15}, {15, 15}};   // as in the bitstream: [forward/backward][horizontal/vertical]
  uint8_t intra_matrix[64] = {};
  uint8_t non_intra_matrix[64] = {};
};

// VC-1 (SMPTE 421M sequence, entry-point and picture layer values Mesa passes).
struct NvKeplerVpVc1Picture {
  uint8_t profile = 1;   // 0 simple, 1 main, 2 advanced
  bool postprocflag = false, pulldown = false, interlace = false, tfcntrflag = false, finterpflag = false, psf = false;
  bool multires = false, syncmarker = false, rangered = false;
  uint8_t maxbframes = 0, dquant = 0, quantizer = 0;
  bool panscan_flag = false, refdist_flag = false, extended_mv = false, extended_dmv = false, overlap = false, vstransform = false;
  bool loopfilter = false, fastuvmc = false;
};

// One reference entry of the H.264 VP picture parameters (6.2, 0x40 + r * 16).
struct NvKeplerVpH264Reference {
  uint8_t slot = 0;                  // its picture slot
  bool top_is_reference = false;     // only written for a reference decoded as a frame (6.2)
  bool bottom_is_reference = false;
  bool long_term = false;
  bool field_coded = false;          // bit 16: the slot was decoded as field pictures
  uint8_t top_marking = 0;           // 0 unused, 1 short-term, 2 long-term; only when that field has been decoded
  uint8_t bottom_marking = 0;
  int32_t top_poc = 0, bottom_poc = 0;
  uint32_t frame_idx = 0;            // FrameNum, or LongTermFrameIdx for a long-term reference
};

// H.264 (ISO 14496-10 SPS, PPS and the current picture).
struct NvKeplerVpH264Picture {
  // Sequence parameter set
  uint8_t chroma_format_idc = 1;
  uint8_t log2_max_frame_num_minus4 = 0;
  uint8_t pic_order_cnt_type = 0;
  uint8_t log2_max_pic_order_cnt_lsb_minus4 = 0;
  bool delta_pic_order_always_zero = false;
  bool frame_mbs_only = true;
  bool mb_adaptive_frame_field = false;   // the SPS flag; written as 0 for a field picture
  bool direct_8x8_inference = false;
  // Picture parameter set
  bool entropy_coding_mode = false;
  bool bottom_field_pic_order_in_frame_present = false;
  uint8_t num_ref_idx_l0_active_minus1 = 0, num_ref_idx_l1_active_minus1 = 0;
  bool weighted_pred = false;
  uint8_t weighted_bipred_idc = 0;
  int8_t pic_init_qp_minus26 = 0;
  int8_t chroma_qp_index_offset = 0, second_chroma_qp_index_offset = 0;
  bool deblocking_filter_control_present = false;
  bool redundant_pic_cnt_present = false;
  bool transform_8x8_mode = false;
  bool constrained_intra_pred = false;
  // The picture
  bool field_pic = false, bottom_field = false;
  bool second_field = false;              // the target slot already holds the other field of this frame
  bool is_reference = false;              // nal_ref_idc != 0
  uint32_t frame_num = 0;
  uint8_t target_slot = 0;
  int32_t top_poc = 0, bottom_poc = 0;    // TopFieldOrderCnt, BottomFieldOrderCnt
  uint8_t scaling4x4[6][16] = {};         // as the picture uses them (fall-backs applied), raster order
  uint8_t scaling8x8[2][64] = {};         // intra Y, inter Y
  ArrayView<const NvKeplerVpH264Reference> references;   // at most 16
};

// ---- Bitstream buffer contents ----

// BSP picture parameters (5.2) into the 256 bytes at +0x000 (cleared first). BadArgument for a view shorter than 0x100 or a value
// outside its field.
[[nodiscard]] NvKeplerStatus nvk_vp_bsp_mpeg12(ByteView picture, const NvKeplerVpLayout& layout, const NvKeplerVpMpeg12Picture& p);
[[nodiscard]] NvKeplerStatus nvk_vp_bsp_vc1(ByteView picture, const NvKeplerVpLayout& layout, const NvKeplerVpVc1Picture& p);
[[nodiscard]] NvKeplerStatus nvk_vp_bsp_h264(ByteView picture, const NvKeplerVpLayout& layout, const NvKeplerVpH264Picture& p);

// The stream parameters (5.1) into the 256 bytes at +0x100 (cleared first): the length of the raw stream at +0x700 including the end
// sequence, 1 at +0x110, a clear stream. BadArgument for a length the 24-bit field cannot hold, or a short view.
[[nodiscard]] NvKeplerStatus nvk_vp_stream_parameters(ByteView parameters, uint32_t stream_bytes);
// The end sequence (5.1): marker, 0, marker, 0 as little-endian words into 16 bytes.
uint32_t nvk_vp_end_marker(NvKeplerVpCodec codec);
[[nodiscard]] NvKeplerStatus nvk_vp_end_sequence(ByteView at, NvKeplerVpCodec codec);

// VP picture parameters (6.2) into the 0x300 bytes at +0x200 (cleared first). The plane offsets, strides and sizes come from the layout
// and the frame's intermediate sizes.
[[nodiscard]] NvKeplerStatus nvk_vp_vp_mpeg12(ByteView picture, NvKeplerVpCodec codec, const NvKeplerVpLayout& layout,
                                              const NvKeplerVpInterSizes& sizes, const NvKeplerVpMpeg12Picture& p);
[[nodiscard]] NvKeplerStatus nvk_vp_vp_vc1(ByteView picture, const NvKeplerVpLayout& layout, const NvKeplerVpInterSizes& sizes,
                                           const NvKeplerVpVc1Picture& p);
[[nodiscard]] NvKeplerStatus nvk_vp_vp_h264(ByteView picture, const NvKeplerVpLayout& layout, const NvKeplerVpInterSizes& sizes,
                                            const NvKeplerVpH264Picture& p);

// ---- Command words ----

// 5.3: stream type, slice count (bits 15:4 and, for H.264, bit 20), the watchdog on. BadArgument for a slice count out of range.
[[nodiscard]] NvKeplerStatus nvk_vp_bsp_command(NvKeplerVpCodec codec, uint32_t slices, uint32_t* out);
// 6.1: Mesa's fixed values (MPEG-2 always 0x1011: the picture_structure 4 form is never produced). Unsupported for a VC-1
// simple-profile stream (Mesa refuses it), BadArgument for a VC-1 profile above 2.
[[nodiscard]] NvKeplerStatus nvk_vp_vp_command(NvKeplerVpCodec codec, uint8_t vc1_profile, uint32_t* out);
// 8: the MSPPP mode (0x1410 + codec) and the codec select value of 3 for each engine.
uint32_t nvk_vp_ppp_mode(NvKeplerVpCodec codec);
uint32_t nvk_vp_codec_select(NvKeplerVpStage stage, NvKeplerVpCodec codec);

// ---- Method bursts ----

// The completion semaphore of a burst (0 address: none, EXECUTE = 0).
struct NvKeplerVpSemaphore {
  uint64_t address = 0;   // 4-byte aligned GPU address below 2^40
  uint32_t payload = 0;
};

// 3: the object on subchannel 2, then the codec select and the watchdog timeout (two-word burst at 0x0200).
[[nodiscard]] NvKeplerStatus nvk_vp_bind(nv_memfifo::NvMemFifoPushWriter& push, uint16_t object_class);
[[nodiscard]] NvKeplerStatus nvk_vp_select_codec(nv_memfifo::NvMemFifoPushWriter& push, NvKeplerVpStage stage, NvKeplerVpCodec codec);
// 3: the semaphore words (0x0240-0x0248) and the release-only method 0x0304 = 0: the engine writes the payload without starting any
// work (Mesa's check that the fence mechanism works). BadArgument for no address or a misaligned one.
[[nodiscard]] NvKeplerStatus nvk_vp_release_only(nv_memfifo::NvMemFifoPushWriter& push, const NvKeplerVpSemaphore& semaphore);

// 5.4: one frame on MSVLD.
struct NvKeplerVpBspJob {
  NvKeplerVpCodec codec = NvKeplerVpCodec::H264;
  const NvKeplerVpLayout* layout = nullptr;
  uint64_t bitstream = 0;      // GPU address of the bitstream buffer
  uint64_t intermediate = 0;   // GPU address of this frame's intermediate buffer
  uint64_t bitplane = 0;       // GPU address of the bit-plane buffer (MPEG-1/2 and VC-1)
  uint32_t slices = 1;
  uint32_t sequence = 0;       // the frame sequence number
  NvKeplerVpSemaphore semaphore;
};
[[nodiscard]] NvKeplerStatus nvk_vp_bsp_submit(nv_memfifo::NvMemFifoPushWriter& push, const NvKeplerVpBspJob& job);

// 6.3: one frame on MSPDEC.
struct NvKeplerVpVpJob {
  NvKeplerVpCodec codec = NvKeplerVpCodec::H264;
  uint8_t vc1_profile = 1;
  const NvKeplerVpLayout* layout = nullptr;
  uint64_t bitstream = 0, intermediate = 0, references = 0;   // GPU addresses of the buffers
  uint32_t slices = 1;
  uint32_t sequence = 0;
  uint32_t target_slot = 0;
  // The reference slots in the order of the picture parameters (H.264: the entries of 6.2; MPEG and VC-1: forward, backward); an
  // entry without a picture takes the slot of the last valid one before it, or the null slot (6.3 step 4).
  ArrayView<const uint8_t> reference_slots;
  NvKeplerVpSemaphore semaphore;
};
[[nodiscard]] NvKeplerStatus nvk_vp_vp_submit(nv_memfifo::NvMemFifoPushWriter& push, const NvKeplerVpVpJob& job);

// The output surfaces of MSPPP (Video.md 8): a two-layer R8 luma array of width x (height + 1) / 2 and a two-layer R8G8 chroma array of
// half that, one layer per field, each block linear with 2-GOB blocks (pitch aligned to 64 bytes, layer rows to 16, layers to 1 KiB).
struct NvKeplerVpPlane {
  uint32_t pitch = 0;          // bytes of a row (a multiple of 64)
  uint32_t rows = 0;           // rows of one layer
  uint32_t row_bytes = 0;      // bytes of pixels in a row
  uint64_t layer_bytes = 0;    // the second layer starts here
  uint64_t bytes() const { return layer_bytes * 2; }
};
struct NvKeplerVpOutput {
  uint32_t width = 0, height = 0;
  NvKeplerVpPlane luma, chroma;
};
[[nodiscard]] NvKeplerStatus nvk_vp_output(uint32_t width, uint32_t height, NvKeplerVpOutput* out);
// The byte offset of byte `x` of row `y` in a layer of a plane (block linear, 64-byte by 8-row GOBs, two a block, as a mapping with
// the surface's kind shows them, NVE0Kepler.md 9.8).
uint64_t nvk_vp_tiled_offset(const NvKeplerVpPlane& plane, uint32_t x, uint32_t y);
// Copies the frame rows [first_row, first_row + rows) of a plane (frame row y = row y / 2 of layer y % 2), bytes [x0, x0 + row_bytes)
// of each, into `out` at `out_stride`. BadArgument when the rectangle leaves the plane or `out` is too small.
[[nodiscard]] NvKeplerStatus nvk_vp_read_fields(ConstByteView surface, const NvKeplerVpPlane& plane, uint32_t x0, uint32_t first_row,
                                                uint32_t row_bytes, uint32_t rows, ByteView out, uint32_t out_stride);

// 8: one picture on MSPPP.
struct NvKeplerVpPppJob {
  NvKeplerVpCodec codec = NvKeplerVpCodec::H264;
  const NvKeplerVpLayout* layout = nullptr;
  const NvKeplerVpOutput* output = nullptr;
  uint64_t references = 0;     // GPU address of the reference buffer
  uint32_t slot = 0;           // the picture to convert
  uint64_t luma = 0, chroma = 0;   // GPU addresses of the output surfaces
  uint32_t pquant = 0;         // VC-1: PQUANT (0x0400 = PQUANT << 11)
  uint32_t sequence = 0;
  NvKeplerVpSemaphore semaphore;
};
[[nodiscard]] NvKeplerStatus nvk_vp_ppp_submit(nv_memfifo::NvMemFifoPushWriter& push, const NvKeplerVpPppJob& job);

// ---- Status area (7) ----
struct NvKeplerVpFrameStatus {
  uint32_t bsp_sequence = 0;    // last frame BSP processed
  uint32_t bsp_offset = 0;      // byte offset reached
  uint32_t bsp_status = 0;      // of the asked frame (sequence & 15); 2 is a successful parse
  uint32_t vp_sequence = 0;
  uint32_t vp_status = 0;       // 0 and 1 mean no error
  uint16_t vp_row = 0;          // macroblock row reached
  uint32_t vp_stage = 0;
  bool bsp_ok() const { return bsp_status == 2; }
  bool vp_ok() const { return vp_status <= 1; }
  bool vp_finished() const { return (vp_stage & 0xff) == 0xff; }
};
[[nodiscard]] NvKeplerStatus nvk_vp_read_status(ConstByteView status, uint32_t sequence, NvKeplerVpFrameStatus* out);

}  // namespace hardware::nv_kepler
