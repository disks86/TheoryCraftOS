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

// The H.265 headers a VCN encode session writes itself (docs/Hardware/AMD/VideoCodecs.md 10.6, VideoCodecs.EncodeCommands.md part 3
// `radeon_enc_slice_header_hevc`; the syntax is ITU-T H.265 7.3).
//
// - The video, sequence and picture parameter sets go in front of every IDR picture's slice, written on the CPU as Annex B NAL units. The
//   firmware writes only the slice segment NAL unit.
// - The slice segment header is handed to the firmware as the template of 10.6 (see AmdVideoBitstream.hpp): it starts at the two NAL
//   header bytes; the firmware writes the start code, first_slice_segment_in_pic_flag (FIRST_SLICE), the slice segment address and
//   dependent flag of later segments (SLICE_SEGMENT; nothing for the first segment, DEPENDENT_SLICE_END marks where a dependent segment's
//   header would stop), slice_qp_delta (SLICE_QP_DELTA), copies the rest, then the header's byte_alignment() and the slice data, with
//   emulation prevention over the NAL unit.
//
// The stream these describe is what the VCN encoder codes (the coding-block and transform shape is the firmware's, fixed): Main profile,
// tier Main, 4:2:0 8-bit, coding tree blocks of 64, coding blocks down to 8, transform blocks 4 to 32 with a hierarchy depth of 4 (inter
// and intra), no AMP, no SAO, no PCM, no scaling lists, no temporal motion vector prediction, no long-term pictures, the reference picture
// set coded in each slice header (one picture before the current one), picture order count LSBs of 8 bits, dependent slice segments
// enabled (the firmware's SLICE_SEGMENT instruction writes the flag), no cu_qp_delta (rate control NONE), no transform skip, init_qp 26
// (the firmware's slice_qp_delta is the picture's QP - 26), the deblocking filter on with offsets 0 and not across slices, one slice per
// picture, a conformance window for the padding of the aligned picture, and a VUI with the frame rate.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcnEncodePackets.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video::encode {

inline constexpr uint32_t kHevcProfileMain = 1;
inline constexpr uint32_t kHevcLog2CtbSize = 6;                // 64 x 64 coding tree blocks
inline constexpr uint32_t kHevcLog2MinCbSize = 3;              // log2_min_luma_coding_block_size_minus3 = 0
inline constexpr uint32_t kHevcLog2MinTbSize = 2;
inline constexpr uint32_t kHevcLog2MaxTbSize = 5;
inline constexpr uint32_t kHevcMaxTransformHierarchyDepth = 4;   // inter and intra
inline constexpr uint32_t kHevcLog2MaxPocLsb = 8;
inline constexpr uint32_t kHevcPicInitQp = 26;
inline constexpr uint32_t kHevcMaxMergeCandidates = 5;
inline constexpr uint32_t kHevcMaxParameterSetBytes = 192;     // VPS, SPS and PPS together, with start codes, always fit
// nal_unit_type (Table 7-1).
inline constexpr uint32_t kHevcNalTrailR = 1, kHevcNalIdrWRadl = 19, kHevcNalVps = 32, kHevcNalSps = 33, kHevcNalPps = 34;

struct HevcStreamParams {
  uint32_t width = 0, height = 0;                  // the picture (even, 16 .. 8192)
  uint32_t aligned_width = 0, aligned_height = 0;  // the coded size (the session-init size): multiples of 8, less than 64 larger
  uint32_t level_idc = 0;                          // general_level_idc from hevc_level()
  uint32_t fps_numerator = 30, fps_denominator = 1;
};

// general_level_idc (30 x the level) of the smallest level of Tables A.8 and A.9 (MaxLumaPs, MaxLumaSr and the sqrt(8 x MaxLumaPs)
// bound on each side) whose limits hold the stream, tier Main; 0 when even level 6.2 does not (or a frame rate of 0).
uint32_t hevc_level(uint32_t aligned_width, uint32_t aligned_height, uint32_t fps_numerator, uint32_t fps_denominator);

// The VPS, the SPS and the PPS as three Annex B NAL units into `out`; `*bytes` is their length. False (nothing usable) for parameters
// out of range or a view shorter than they need.
[[nodiscard]] bool write_hevc_parameter_sets(const HevcStreamParams& params, ByteView out, uint32_t* bytes);

struct HevcSliceParams {
  bool idr = false;                  // an IDR picture (IDR_W_RADL, an I slice) or a P picture (TRAIL_R)
  uint32_t pic_order_cnt = 0;        // P: the picture's order count since the IDR (its 8 low bits are sent)
  uint32_t reference_distance = 1;   // P: how many pictures before this one the reference is (1 .. 1 << kHevcLog2MaxPocLsb - 1)
  uint32_t max_num_merge_cand = kHevcMaxMergeCandidates;   // P: 1 .. 5
};

// The slice-header packet's template and instructions for one picture. False for a value out of range.
[[nodiscard]] bool hevc_slice_header(const HevcSliceParams& params, VcnEncSliceHeader* out);

}  // namespace hardware::amd_video::encode
