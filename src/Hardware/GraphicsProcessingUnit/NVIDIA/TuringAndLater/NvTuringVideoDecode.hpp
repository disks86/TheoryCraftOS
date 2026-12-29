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

// The video engines' push-buffer builders and memory structures of docs/Hardware/Nvidia/TuringAndLater.md 13.2 and 13.3:
//
// - 13.2, the methods every video engine shares (SET_APPLICATION_ID, SET_WATCHDOG_TIMER, the SEMAPHORE_A-D completion release or trap,
//   EXECUTE with its notify, awaken and predication fields), for the NVDEC, NVENC and NVJPG classes of the VideoMethods companion. The
//   field layout of SEMAPHORE_D differs per engine (PAYLOAD_SIZE is bit 24 on NVDEC, bit 2 on NVENC; NVJPG's STRUCTURE_SIZE is one bit
//   and it has no predication), and every builder writes the layout of the engine it is given.
// - 13.3, the NVDEC H.264 decode of one picture as NVK does it: `nvdec_h264_pic_s` and its `nvdec_dpb_entry_s` array, the slice offset
//   table, the session buffer sizes, the method sequence on subchannel 4 and the `nvdec_status_s` the engine writes back; and the HEVC
//   and VP9 buffer sizes of `nvdec_drv.h`.
//
// The builders append a whole group of methods or nothing (NvTuringPushGroup) and refuse a method the class does not define. Pure
// functions of their arguments: the kernel and the user-mode stack both use them. The video channel itself (runlist, SET_OBJECT on
// subchannel 4 with engine SW) is NvTuringChannel's; video channels run only under GSP-RM (13.1).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_turing {

enum class NvTuringVideoEngine : uint8_t { Nvdec, Nvenc, Nvjpg };

// The method set a video class is written with: the engine and the bit of the companion's per-method class masks (the index into
// vmthd::<engine>::kClasses). An NVDEC class the companion does not list (0xc4b0 on Turing, 0xb8b0 on GH100, 0xcdb0, 0xcfb0 on
// Blackwell) uses the TURING NVDEC set 0xc5b0, as NVK does on every chip (13.2). NVENC and NVJPG classes outside the companion are
// refused: neither engine has a mainline driver (13.4), so no source says their methods sit where the listed classes have them.
struct NvTuringVideoClass {
  NvTuringVideoEngine engine = NvTuringVideoEngine::Nvdec;
  uint32_t mask_bit = 0;
};
[[nodiscard]] bool nv_turing_video_class(uint16_t cls, NvTuringVideoClass* out);

// The subchannel NVK binds a video class on (13.2; on a video runlist the number is not decoded, 10.5).
inline constexpr uint32_t kNvTuringVideoSubchannel = 4;

// SET_APPLICATION_ID: one of the application values the companion lists for the class's engine (NVDEC 1 to 0x13 without 0xb, and
// 0x20; NVENC 1 to 7; NVJPG 1 and 2). The companion takes the values from the newest header of each engine; which subset an earlier
// firmware accepts is not tabulated (status file), and the firmware reports an application it does not run.
[[nodiscard]] bool nv_turing_video_set_application(nv_memfifo::NvMemFifoPushWriter& push, uint16_t cls, uint32_t application);

// SET_WATCHDOG_TIMER TIMER.
[[nodiscard]] bool nv_turing_video_set_watchdog(nv_memfifo::NvMemFifoPushWriter& push, uint16_t cls, uint32_t timer);

// SEMAPHORE_A (address bits 39:32), _B (31:0), _C (payload), then SEMAPHORE_D, which performs it after the work the preceding EXECUTE
// started (13.2). `four_words` writes the payload with a timestamp (STRUCTURE_SIZE FOUR, 16 bytes, which must then be 16-byte
// aligned); otherwise one word, 4-byte aligned. `trap` raises an unconditional trap instead of the release (OPERATION TRAP, NVDEC's
// TRAP_TYPE UNCONDITIONAL, NVENC's CONDITIONAL_TRAP FALSE). The address is below 2^40. The 64-bit payload form (PAYLOAD_SIZE with
// SET_SEMAPHORE_PAYLOAD_LOWER/UPPER) and the monitored fences are named by the headers but not described (status file) and not offered.
struct NvTuringVideoSemaphore {
  uint64_t address = 0;
  uint32_t payload = 0;
  bool four_words = false;
  bool trap = false;
  bool awaken = false;          // AWAKEN_ENABLE: raise the non-stall interrupt when written
  bool flush_disable = false;   // FLUSH_DISABLE
};
[[nodiscard]] bool nv_turing_video_semaphore(nv_memfifo::NvMemFifoPushWriter& push, uint16_t cls, const NvTuringVideoSemaphore& semaphore);

// EXECUTE: starts the operation the preceding methods set up. With `predicated`, SET_PREDICATION_OFFSET_UPPER/LOWER first and
// PREDICATION ENABLE with the operation (run when the 32-bit value at `predicate_address` is zero, or when it is not zero); only on the
// classes that have the predication methods (NVDEC 0xc6b0, 0xc7b0, 0xc9b0; NVENC 0xc7b7, 0xc9b7), the address below 2^40.
struct NvTuringVideoExecute {
  bool notify = false;
  bool notify_on_begin = false;   // NOTIFY_ON BEGIN (otherwise END)
  bool awaken = false;
  bool predicated = false;
  bool run_when_not_zero = false; // PREDICATION_OP NOT_EQUAL_ZERO (otherwise EQUAL_ZERO)
  uint64_t predicate_address = 0;
};
[[nodiscard]] bool nv_turing_video_execute(nv_memfifo::NvMemFifoPushWriter& push, uint16_t cls, const NvTuringVideoExecute& execute);

// ---- NVDEC H.264 (13.3) ----

inline constexpr uint32_t kNvTuringH264PictureWords = 764 / 4;   // nvdec_h264_pic_s
inline constexpr uint32_t kNvTuringH264Slots = 17;               // picture slots 0 to 16 (16 references and the current picture)
inline constexpr uint32_t kNvTuringH264DpbEntries = 16;
inline constexpr uint32_t kNvTuringH264GpTimerTimeout = 81000000;  // gptimer_timeout_value (13.3 step 1)
inline constexpr uint32_t kNvTuringNvdecStatusBytes = 4096;        // the status buffer NVK allocates (13.3 step 4)

// One reference picture (13.3 step 2).
struct NvTuringH264Reference {
  uint32_t slot = 0;              // picture slot 0 to 16: index and col_idx
  bool top_field = true;          // the fields present; both is a frame (state 3)
  bool bottom_field = true;
  bool long_term = false;         // marking 2 for the present fields (otherwise 1, short-term)
  bool non_existing = false;      // a frame_num gap filler
  bool is_field = false;          // field_pic_flag of the reference
  uint32_t field_order_count[2] = {0, 0};
  int32_t frame_index = 0;        // FrameIdx: frame_num, or the long-term frame index
};

// What one picture's `nvdec_h264_pic_s` holds (13.3 step 1). The flags and values are the stream's SPS, PPS and slice header syntax
// elements of the same name (ITU-T H.264 7.4.2.1, 7.4.2.2, 7.4.3).
struct NvTuringH264Picture {
  uint32_t bitstream_bytes = 0;   // the slice data; the stream length written is this plus the 16-byte end-of-sequence marker
  uint32_t slice_count = 0;       // 1 or more

  // SPS.
  uint32_t log2_max_pic_order_cnt_lsb_minus4 = 0;   // 0 to 12
  bool delta_pic_order_always_zero_flag = false;
  bool frame_mbs_only_flag = true;
  uint32_t width_in_mbs = 0;                         // pic_width_in_mbs_minus1 + 1, 1 to 1024
  uint32_t height_in_map_units = 0;                  // pic_height_in_map_units_minus1 + 1, 1 to 1024; FrameHeightInMbs doubles it for field coding
  bool mb_adaptive_frame_field_flag = false;         // MbaffFrameFlag = this && !field_pic_flag
  bool direct_8x8_inference_flag = false;
  uint32_t log2_max_frame_num_minus4 = 0;           // 0 to 12
  uint32_t chroma_format_idc = 1;                    // 0 to 3
  uint32_t pic_order_cnt_type = 0;                   // 0 to 2
  bool qpprime_y_zero_transform_bypass_flag = false;
  uint32_t max_num_ref_frames = 1;                   // 0 to 16 (only for ERROR_FRM_IDX and the coloc size)

  // PPS.
  bool entropy_coding_mode_flag = false;
  bool bottom_field_pic_order_in_frame_present_flag = false;   // pic_order_present_flag
  uint32_t num_ref_idx_l0_default_active_minus1 = 0;           // 0 to 31
  uint32_t num_ref_idx_l1_default_active_minus1 = 0;           // 0 to 31
  bool weighted_pred_flag = false;
  uint32_t weighted_bipred_idc = 0;                  // 0 to 2
  int32_t pic_init_qp_minus26 = 0;                   // -26 to 25 (6-bit signed field)
  int32_t chroma_qp_index_offset = 0;                // -12 to 12
  int32_t second_chroma_qp_index_offset = 0;         // -12 to 12
  bool deblocking_filter_control_present_flag = false;
  bool constrained_intra_pred_flag = false;
  bool redundant_pic_cnt_present_flag = false;
  bool transform_8x8_mode_flag = false;
  bool lossless_ipred8x8_filter_enable = false;      // lossless_ipred8x8_filter_enable (High 4:4:4 lossless)
  // The weight-scale matrices in the structure's layout (WeightScale[6][4][4], WeightScale8x8[2][8][8]), copied as given; without
  // them every entry is 16 (flat, 13.3 step 1).
  bool has_scaling_lists = false;
  uint8_t weight_scale_4x4[6][16] = {};
  uint8_t weight_scale_8x8[2][64] = {};

  // Slice header and the current picture.
  bool field_pic_flag = false;
  bool bottom_field_flag = false;
  bool second_field = false;                         // the second field of a complementary field pair
  bool ref_pic_flag = false;                         // nal_ref_idc != 0
  uint32_t frame_num = 0;                            // 16 bits
  int32_t field_order_count[2] = {0, 0};             // TopFieldOrderCnt, BottomFieldOrderCnt
  uint32_t current_slot = 0;                         // CurrPicIdx and CurrColIdx, 0 to 16

  // The output surface (13.3 step 1): plane pitches in bytes, the image's GOB height log2 (video surfaces use 1; gob_height is written
  // as y_log2 - 1, so 1 to 8).
  uint32_t luma_pitch = 0;
  uint32_t chroma_pitch = 0;                         // even
  uint32_t gob_height_log2 = 1;
  // The two fields the 13.3 step list does not set and NVK leaves at zero; written as given.
  bool frame_surfaces = false;
  bool output_memory_layout = false;

  ArrayView<const NvTuringH264Reference> references;  // up to 16, written to dpb[0..size)
};

// The session buffers of one stream (13.3 step 4), in bytes; `history` in 256-byte units is the picture's HistBufferSize.
struct NvTuringH264SessionSizes {
  uint64_t coloc = 0;      // co-located motion vectors: not passed to the engine
  uint64_t mbhist = 0;     // macroblock history: mbhist_buffer_size and H264_SET_MBHIST_BUF_OFFSET
  uint64_t history = 0;    // history: SET_HISTORY_OFFSET
};
// False for a width, height or reference count outside the ranges above.
[[nodiscard]] bool nv_turing_h264_session_sizes(uint32_t width_in_mbs, uint32_t height_in_map_units, uint32_t max_num_ref_frames,
                                                NvTuringH264SessionSizes* out);

// Fills one `nvdec_dpb_entry_s` (four words): state 1 top field, 2 bottom field, 3 frame, and marking 1 short-term or 2 long-term for
// each field present. False (the words zeroed) for a view of another size, a slot above 16 or no field present.
[[nodiscard]] bool nv_turing_h264_dpb_entry(ArrayView<uint32_t> words, const NvTuringH264Reference& reference);

// Fills `words` (kNvTuringH264PictureWords) with the picture structure; the HistBufferSize and mbhist_buffer_size come from
// nv_turing_h264_session_sizes with the picture's width, height and max_num_ref_frames. False with the words zeroed for any value
// outside its range, a reference that does not fit, a stream length that overflows or a view of another size.
[[nodiscard]] bool nv_turing_h264_picture(ArrayView<uint32_t> words, const NvTuringH264Picture& picture);

// The slice offset table (13.3 step 3): the start of each slice as a byte offset from the bitstream base, then the end of the last
// slice; `out` holds starts.size() + 1 words. False (nothing written) for no slices, starts that decrease, or an end before the last
// start.
[[nodiscard]] bool nv_turing_h264_slice_offsets(ArrayView<uint32_t> out, ArrayView<const uint32_t> starts, uint32_t end);

// The GPU virtual addresses of one H.264 decode (13.3 step 5). Every address is 256-byte aligned and below 2^40 (the methods carry
// address >> 8 in 32 bits). Picture slots without a surface are 0.
struct NvTuringH264Decode {
  uint64_t picture_setup = 0;      // the nvdec_h264_pic_s
  uint64_t bitstream = 0;
  uint64_t slice_offsets = 0;
  uint64_t coloc = 0;
  uint64_t history = 0;
  uint64_t status = 0;             // the nvdec_status_s buffer
  uint64_t mbhist = 0;
  uint64_t luma[kNvTuringH264Slots] = {};
  uint64_t chroma[kNvTuringH264Slots] = {};
  uint32_t frame_counter = 0;      // SET_PICTURE_INDEX; ERROR_FRM_IDX is it modulo max_num_ref_frames
  uint32_t max_num_ref_frames = 1; // 0 to 16
  NvTuringVideoSemaphore completion;   // the release after EXECUTE
};
// SET_APPLICATION_ID H264, SET_CONTROL_PARAMS {CODEC_TYPE H264, GPTIMER_ON, ERR_CONCEAL_ON, MBTIMER_ON, ERROR_FRM_IDX}, the buffer
// offsets, the 17 luma and chroma slot offsets, H264_SET_MBHIST_BUF_OFFSET, EXECUTE {NOTIFY 0, NOTIFY_ON END, AWAKEN 0}, then the
// completion semaphore, as one group on an NVDEC class.
[[nodiscard]] bool nv_turing_nvdec_h264_decode(nv_memfifo::NvMemFifoPushWriter& push, uint16_t nvdec_class, const NvTuringH264Decode& decode);

// What the engine wrote to the status buffer (`nvdec_status_s`, 56 bytes): macroblocks decoded and in error, the cycle count, the
// error status (0, or one of the companion's decode error codes) and the slice header error code.
struct NvTuringNvdecStatus {
  uint32_t mbs_correctly_decoded = 0;
  uint32_t mbs_in_error = 0;
  uint32_t cycle_count = 0;
  uint32_t error_status = 0;
  uint32_t slice_header_error_code = 0;
  bool ok() const { return error_status == 0 && mbs_in_error == 0 && slice_header_error_code == 0; }
};
// False when the view is shorter than the structure.
[[nodiscard]] bool nv_turing_nvdec_read_status(ArrayView<const uint32_t> words, NvTuringNvdecStatus* out);

// ---- Buffer sizes of the other codecs (13.3, nvdec_drv.h) ----

struct NvTuringHevcBufferSizes {
  uint64_t deblock_top = 0;     // align((align(width, 16) / 16 + 2) * 640, 256)
  uint64_t deblock_left = 0;    // align((align(height, 16) / 16 + 2) * 512, 256)
  uint64_t sao_left = 0;        // align((align(height, 16) / 16 + 2) * 768, 256)
};
struct NvTuringVp9BufferSizes {
  uint64_t deblock_top = 0;     // align((align(width, 64) / 64 + 2) * 2048, 256)
  uint64_t deblock_left = 0;    // align((align(height, 64) / 64 + 2) * 1664, 256)
  uint64_t hint_dump = 0;       // align(2048 * ceil(width / 64) * ceil(height / 64), 256)
  uint64_t segment_map = 0;     // 32 bytes per 64x64 CTB
};
// Width and height in pixels, 1 to 65536; false otherwise.
[[nodiscard]] bool nv_turing_hevc_buffer_sizes(uint32_t width, uint32_t height, NvTuringHevcBufferSizes* out);
[[nodiscard]] bool nv_turing_vp9_buffer_sizes(uint32_t width, uint32_t height, NvTuringVp9BufferSizes* out);

}  // namespace hardware::nv_turing
