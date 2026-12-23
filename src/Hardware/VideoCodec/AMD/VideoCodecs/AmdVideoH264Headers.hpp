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

// The H.264 headers a VCN encode session writes itself (docs/Hardware/AMD/VideoCodecs.md 10.6, VideoCodecs.EncodeCommands.md part 3
// `radeon_enc_slice_header`; the syntax is ITU-T H.264 7.3).
//
// - The sequence and picture parameter sets go in front of every IDR picture's slice, written on the CPU as Annex B NAL units (start code,
//   NAL header, the RBSP with emulation-prevention bytes). The firmware writes only the slice NAL unit.
// - The slice header is handed to the firmware as the template of 10.6: up to 16 dwords of header bits, packed MSB first (the first bit is
//   bit 31 of dword 0; a byte at a time into bits 31:24, 23:16, 15:8, 7:0), and up to 16 instruction pairs. The template starts at the NAL
//   header byte: the firmware writes the start code, inserts first_mb_in_slice (FIRST_MB) and slice_qp_delta (SLICE_QP_DELTA) where the
//   instructions say, copies the rest (COPY with its bit count) and stops at END. The template carries no emulation-prevention bytes (the
//   firmware applies them to the NAL unit it writes).
//
// The stream these describe: Constrained Baseline (CAVLC), frames only, I and P pictures that are all references, one reference picture,
// one slice per picture, picture order count type 2 (the order count is twice the frame number), frame_num of 4 bits, pic_init_qp 26 (the
// firmware's slice_qp_delta is the picture's QP - 26), the deblocking filter controlled per slice, cropping for the padding of the aligned
// picture, and a VUI with the frame rate and a bitstream restriction of no reordering (a decoder outputs each picture at once).
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcnEncodePackets.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video::encode {

inline constexpr uint32_t kH264ProfileConstrainedBaseline = 66;
inline constexpr uint32_t kH264Log2MaxFrameNum = 4;            // frame_num is 4 bits wide and wraps at 16
inline constexpr uint32_t kH264PicInitQp = 26;                 // pic_init_qp_minus26 = 0
inline constexpr uint32_t kH264MaxParameterSetBytes = 128;     // SPS and PPS together, with start codes, always fit

struct H264StreamParams {
  uint32_t width = 0, height = 0;                  // the picture (even, 16 .. 8192)
  uint32_t aligned_width = 0, aligned_height = 0;  // the coded size: multiples of 16 at least as large (the session-init size)
  uint32_t level_idc = 0;                          // from h264_level()
  uint32_t fps_numerator = 30, fps_denominator = 1;
};

// The smallest level (Table A-1: MaxFS, MaxMBPS and the 8 x MaxFS bound on each side in macroblocks) whose limits hold the stream; 0 when
// even level 6.2 does not (or a frame rate of 0).
uint32_t h264_level(uint32_t aligned_width, uint32_t aligned_height, uint32_t fps_numerator, uint32_t fps_denominator);

// The SPS and the PPS as two Annex B NAL units into `out`; `*bytes` is their length. False (nothing usable) for parameters out of range
// (odd or zero sizes, an aligned size that is smaller, not a multiple of 16 or more than 16 larger, a level of 0, a frame rate of 0) or a
// view shorter than they need.
[[nodiscard]] bool write_h264_parameter_sets(const H264StreamParams& params, ByteView out, uint32_t* bytes);

struct H264SliceParams {
  bool idr = false;            // an IDR picture (an I slice, nal_unit_type 5) or a P picture (nal_unit_type 1)
  uint32_t frame_num = 0;      // below 1 << kH264Log2MaxFrameNum
  uint32_t idr_pic_id = 0;     // IDR only: below 65536; two IDR pictures in a row differ
  uint32_t disable_deblocking_filter_idc = 0;   // 0, 1 or 2
  int32_t alpha_c0_offset_div2 = 0, beta_offset_div2 = 0;   // -6 .. 6, when the filter is on
};

// The slice-header packet's template and instructions for one picture. False for a value out of range.
[[nodiscard]] bool h264_slice_header(const H264SliceParams& params, VcnEncSliceHeader* out);

}  // namespace hardware::amd_video::encode
