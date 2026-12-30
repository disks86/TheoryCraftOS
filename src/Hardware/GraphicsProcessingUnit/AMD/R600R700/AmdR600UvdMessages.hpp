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

// What a decoder sends the UVD engine of an R600/R700 (docs/Hardware/AMD/R600R700.md 13.2; the ruvd_msg, ruvd_h264 and ruvd_vc1 layouts
// of VideoCodecs.DecodeMessages.md): the create, decode and destroy messages with the fields Mesa's legacy path sets, the H.264 and
// VC-1 codec blocks, the DPB size of the legacy calculation, the NV12 decoding target (linear planes under the 9.4 rules, interlaced as
// two layers per plane), dt_surf_tile_config from the tiling configuration, the IB of type-0 writes padded to 16 words, the buffer
// rotation sizes and the stream handle.
//
// Nothing here touches hardware: messages are built into views the caller gives (cleared first), sizes are checked arithmetic.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Engine.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r600::uvd_decode {

// 13.2 availability: H.264 and VC-1 only; at most 2048 x 1152; NV12 output.
enum class Codec : uint8_t { H264, Vc1 };
inline constexpr uint32_t kMaxWidth = 2048, kMaxHeight = 1152;

// ruvd_msg (VideoCodecs.DecodeMessages.md).
inline constexpr uint32_t kMessageBytes = 3556;
inline constexpr uint32_t kMsgCreate = 0, kMsgDecode = 1, kMsgDestroy = 2;
inline constexpr uint32_t kStreamH264 = 0, kStreamVc1 = 1;
inline constexpr uint32_t kCodecBlockOffset = 0x0E0, kExtensionSupportOffset = 0xCE0;
inline constexpr uint32_t kH264BlockBytes = 1116, kVc1BlockBytes = 24;

// 13.2 "Buffers": the message page, the feedback area behind it, and the rotation of 4 sets.
inline constexpr uint32_t kFeedbackOffset = 0x1000, kFeedbackBytes = 2048;
inline constexpr uint32_t kMessageBufferBytes = kFeedbackOffset + kFeedbackBytes;
inline constexpr uint32_t kBufferSets = 4;
inline constexpr uint32_t kBitstreamAlignment = 128;

// The command codes of the IB (13.2 "IB contents"), and the registers it writes.
inline constexpr uint32_t kCmdMessage = 0, kCmdDpb = 1, kCmdTarget = 2, kCmdFeedback = 3, kCmdBitstream = 0x100;
inline constexpr uint32_t kRegData0 = 0xEF10, kRegData1 = 0xEF14, kRegCmd = 0xEF0C, kRegEngineCntl = 0xEF18;
inline constexpr uint32_t kIbWordMultiple = 16;
inline constexpr uint32_t kType2Filler = 0x80000000u;
inline constexpr uint32_t kRelocEntryWords = 4;

// 13.2 "Bitstream": the first size of a bitstream buffer, 512 bytes per 16 x 16 macroblock (width x height x 2).
uint64_t initial_bitstream_bytes(uint32_t width, uint32_t height);
// The slice data padded to 128 bytes (the bsd_size). False when it would overflow.
[[nodiscard]] bool padded_bitstream_bytes(uint64_t bytes, uint64_t* out);

// 13.2 "DPB size" (Mesa's legacy calculation). `max_references` the stream's maximum reference count (the API's value); false for a size
// outside 16 .. 2048 x 1152 or a result above 32 bits.
[[nodiscard]] bool dpb_bytes(Codec codec, uint32_t width, uint32_t height, uint32_t max_references, uint32_t* out);

// 13.2 "Decoding target layout".
struct Target {
  uint32_t width = 0, height = 0;          // aligned to 16 (height per field when interlaced, then doubled)
  bool interlaced = false;
  uint32_t luma_pitch = 0;                 // pixels (bytes)
  uint32_t chroma_pitch = 0;               // R8G8 elements
  uint32_t luma_rows = 0, chroma_rows = 0; // aligned rows of one layer
  uint64_t luma_layer_bytes = 0, chroma_layer_bytes = 0;
  uint64_t luma_top = 0, luma_bottom = 0;  // byte offsets in the target object
  uint64_t chroma_top = 0, chroma_bottom = 0;
  uint64_t bytes = 0;                      // the whole object
};
// False for a size outside 1 .. 2048 x 1152 or a tiling the 9.4 rules refuse.
[[nodiscard]] bool target_layout(uint32_t width, uint32_t height, bool interlaced, const AmdR600EngineConfig& engine, Target* out);

// 13.2 dt_surf_tile_config of a linear target: bank width, bank height and macro-tile aspect 1 (encoded 0), the bank count of the tiling
// configuration in bits 10:9 (2, 4, 8, 16 -> 0..3; 8 for any other count).
uint32_t surface_tile_config(const AmdR600EngineConfig& engine);

// The H.264 picture (13.2 "H.264 block"): the parameter sets' values as the API passes them.
struct H264Picture {
  uint32_t profile_idc = 0;                // 66 baseline / constrained baseline, 77 main, 100 high; others are refused
  uint32_t level_idc = 0;
  // SPS flags
  bool direct_8x8_inference = false, mb_adaptive_frame_field = false, frame_mbs_only = false, delta_pic_order_always_zero = false;
  // PPS flags
  bool transform_8x8_mode = false, redundant_pic_cnt_present = false, constrained_intra_pred = false,
       deblocking_filter_control_present = false, weighted_pred = false, bottom_field_pic_order_in_frame_present = false,
       entropy_coding_mode = false;
  uint32_t weighted_bipred_idc = 0;        // 0..2
  uint32_t bit_depth_luma_minus8 = 0, bit_depth_chroma_minus8 = 0, log2_max_frame_num_minus4 = 0, pic_order_cnt_type = 0,
           log2_max_pic_order_cnt_lsb_minus4 = 0, chroma_format = 1, num_slice_groups_minus1 = 0, slice_group_map_type = 0,
           slice_group_change_rate_minus1 = 0;
  int32_t pic_init_qp_minus26 = 0, chroma_qp_index_offset = 0, second_chroma_qp_index_offset = 0;
  uint8_t scaling_list_4x4[6][16] = {};
  uint8_t scaling_list_8x8[2][64] = {};
  uint32_t num_ref_frames = 0, num_ref_idx_l0_active_minus1 = 0, num_ref_idx_l1_active_minus1 = 0;
  uint32_t frame_num = 0;
  uint32_t frame_num_list[16] = {};
  int32_t curr_field_order_cnt[2] = {};
  int32_t field_order_cnt_list[16][2] = {};
};
// The ruvd_h264 profile code: 0, 1 or 2; false for a profile Mesa does not map.
[[nodiscard]] bool h264_profile_code(uint32_t profile_idc, uint32_t* out);

// The VC-1 picture (13.2 "VC-1 block").
enum class Vc1Profile : uint8_t { Simple = 0, Main = 1, Advanced = 2 };
struct Vc1Picture {
  Vc1Profile profile = Vc1Profile::Simple;
  bool postprocflag = false, pulldown = false, interlace = false, tfcntrflag = false, finterpflag = false, psf = false;
  bool range_mapy_flag = false, range_mapuv_flag = false, multires = false, overlap = false, panscan_flag = false,
       refdist_flag = false, vstransform = false;
  uint32_t range_mapy = 0, range_mapuv = 0;      // 3 bits
  uint32_t maxbframes = 0;                       // 3 bits
  uint32_t quantizer = 0;                        // 2 bits
  // Main and advanced profile only:
  bool syncmarker = false, rangered = false, extended_dmv = false, loopfilter = false, fastuvmc = false, extended_mv = false;
  uint32_t dquant = 0;                           // 2 bits
};
// The VC-1 level code of a profile (1, 2, 4).
uint32_t vc1_level(Vc1Profile profile);
uint32_t vc1_sps_flags(const Vc1Picture& picture);
uint32_t vc1_pps_flags(const Vc1Picture& picture);
uint32_t h264_sps_flags(const H264Picture& picture);
uint32_t h264_pps_flags(const H264Picture& picture);

enum class Status : uint8_t { Ok, ShortBuffer, BadSize, BadHandle, BadProfile, BadValue };

// 13.2 sequence 1: the create message. `handle` non-zero.
[[nodiscard]] Status create_message(ByteView out, uint32_t handle, Codec codec, uint32_t width, uint32_t height, uint32_t dpb_bytes);
// 13.2 sequence 3: the destroy message (only size, type and handle).
[[nodiscard]] Status destroy_message(ByteView out, uint32_t handle);

// The per-picture values of a decode message.
struct DecodeCommon {
  uint32_t handle = 0;
  uint32_t feedback_number = 0;            // the frame counter
  uint32_t width = 0, height = 0;          // the stream's size (aligned to 16 in the message for H.264)
  uint32_t dpb_bytes = 0;                  // the DPB object's size
  uint64_t bitstream_bytes = 0;            // already padded to 128
  const Target* target = nullptr;
  uint32_t surf_tile_config = 0;           // surface_tile_config()
};
[[nodiscard]] Status h264_decode_message(ByteView out, const DecodeCommon& common, const H264Picture& picture);
[[nodiscard]] Status vc1_decode_message(ByteView out, const DecodeCommon& common, const Vc1Picture& picture);

// 13.2 "IB contents": one buffer reference (relocation index and byte offset in that buffer object).
struct BufferRef {
  uint32_t reloc = 0;
  uint32_t offset = 0;
};
// The IB of a create or destroy (the message command only), padded; `*words` is its length (16). False when `out` is short.
[[nodiscard]] bool message_ib(ArrayView<uint32_t> out, BufferRef message, uint32_t* words);
// The IB of a decode: message, DPB, bitstream, target, feedback, then UVD_ENGINE_CNTL = 1; padded (32 words).
struct DecodeBuffers {
  BufferRef message, dpb, bitstream, target, feedback;
};
[[nodiscard]] bool decode_ib(ArrayView<uint32_t> out, const DecodeBuffers& buffers, uint32_t* words);
inline constexpr uint32_t kMessageIbWords = 16, kDecodeIbWords = 32;

// 13.2 "Stream handle": the process id with its 32 bits reversed, XORed with a counter incremented for each decoder; a value of 0 (which
// the kernel refuses) takes the next counter value. Not thread-safe on its own: one per process, under the caller's lock.
class HandleSource {
 public:
  explicit HandleSource(uint32_t process_id) : base_(reverse_bits(process_id)) {}
  uint32_t next();
  static uint32_t reverse_bits(uint32_t value);

 private:
  uint32_t base_;
  uint32_t counter_ = 0;
};

}  // namespace hardware::amd_r600::uvd_decode
