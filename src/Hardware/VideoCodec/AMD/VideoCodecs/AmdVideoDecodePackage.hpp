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

// The VCN 4+ unified-queue decode IB (docs/Hardware/AMD/VideoCodecs.md section 10.7, VideoCodecs.DecodeMessages.md
// `rvcn_decode_buffer_t` and `rvcn_decode_ib_package_t`): the engine-info packet of type decode (with the optional signature packet), then
// the decode buffer package {8 + 132, RDECODE_IB_PARAM_DECODE_BUFFER} whose 132-byte payload names every buffer of one decode job.
//
// On VCN 1-3 the same buffers are passed to the firmware through GPCOM register writes in the IB; from VCN 4 on the unified queue takes them
// in this package, around the same decode message (rvcn_dec_message_*) that the user-mode or kernel decoder already builds.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"

namespace hardware::amd_video {

// RDECODE_IB_PARAM_* (DecodeMessages, "Constants from ac_vcn_dec.h").
namespace dec_param {
inline constexpr uint32_t kDecodeBuffer = 0x1, kQueryBuffer = 0x2, kPredicationBuffer = 0x3, kUmd64BitFence = 0x5, kUmdRecordTimestamp = 0x6,
                          kUmdReportEventStatus = 0x7, kUmdCopyMemory = 0x8, kUmdWriteMemory = 0x9, kFeedbackBuffer = 0xA,
                          kDynamicReflistBuffer = 0xC;
}

// RDECODE_CMDBUF_FLAGS_* (valid_buf_flag bits).
namespace dec_flag {
inline constexpr uint32_t kMsg = 0x1, kDpb = 0x2, kBitstream = 0x4, kTarget = 0x8, kFeedback = 0x10, kPictureParam = 0x20, kMbControl = 0x40,
                          kIdctCoef = 0x80, kPreempt = 0x100, kItScaling = 0x200, kScalerTarget = 0x400, kContext = 0x800, kProbTable = 0x1000,
                          kQuery = 0x2000, kPredication = 0x4000, kSclrCoef = 0x8000, kRecordTimestamp = 0x10000, kReportEventStatus = 0x20000,
                          kSubsampleSizeInfo = 0x40000, kLumaHist = 0x80000, kSessionContext = 0x100000, kRefBuffer = 0x200000;
}

// The 132-byte rvcn_decode_buffer_t as 33 dwords, and the package that carries it.
inline constexpr uint32_t kDecodeBufferBytes = 132, kDecodeBufferDwords = kDecodeBufferBytes / 4;
inline constexpr uint32_t kDecodePackageBytes = 8 + kDecodeBufferBytes;   // package_size, package_type, then the buffer
static_assert(kDecodeBufferDwords == 33);

// The buffers of one decode job. An address of 0 means "not used": its flag stays clear and its two dwords are 0. Every address the package
// carries is a GPU virtual address of the submitting VMID.
struct DecodeBuffers {
  uint64_t message = 0;          // RDECODE_CMDBUF_FLAGS_MSG_BUFFER: required
  uint64_t dpb = 0;              // DPB_BUFFER
  uint64_t target = 0;           // DECODING_TARGET_BUFFER
  uint64_t session_context = 0;  // SESSION_CONTEXT_BUFFER
  uint64_t bitstream = 0;        // BITSTREAM_BUFFER
  uint64_t context = 0;          // CONTEXT_BUFFER
  uint64_t feedback = 0;         // FEEDBACK_BUFFER
  uint64_t luma_hist = 0;        // LUMA_HIST_BUFFER
  uint64_t prob_table = 0;       // PROB_TBL_BUFFER
  uint64_t sclr_coeff = 0;       // SCLR_COEF_BUFFER
  uint64_t it_scaling = 0;       // IT_SCALING_BUFFER
  uint64_t sclr_target = 0;      // SCALER_TARGET_BUFFER
  uint64_t subsample = 0;        // SUBSAMPLE_SIZE_INFO_BUFFER
  uint64_t mpeg2_pic_param = 0;  // PICTURE_PARAM_BUFFER
  uint64_t mpeg2_mb_control = 0; // MB_CONTROL_BUFFER
  uint64_t mpeg2_idct_coeff = 0; // IDCT_COEF_BUFFER
  // Flags without an address slot in the structure: only RDECODE_CMDBUF_FLAGS_REF_BUFFER (VCN 5 DPB tier 3, the references come in the
  // dynamic reference list package) is accepted here.
  uint32_t extra_flags = 0;
};

// valid_buf_flag for the buffers: the OR of the flags of every non-zero address and extra_flags.
uint32_t decode_buffer_flags(const DecodeBuffers& buffers);

// The 33 dwords of rvcn_decode_buffer_t (address hi before lo in every pair). False (nothing written) for a missing message buffer, an
// extra flag other than REF_BUFFER, or an address that is not a 48-bit GPU virtual address in canonical form.
[[nodiscard]] bool write_decode_buffer(DwordWriter& w, const DecodeBuffers& buffers);

// A whole unified decode IB: (signature), engine info (decode), the decode buffer package; sizes and checksum filled in. False when the view is
// too short or the buffers are refused (the view's content is then unspecified and must not be submitted).
[[nodiscard]] bool unified_decode_ib(DwordWriter& w, const DecodeBuffers& buffers, bool signature);

}  // namespace hardware::amd_video
