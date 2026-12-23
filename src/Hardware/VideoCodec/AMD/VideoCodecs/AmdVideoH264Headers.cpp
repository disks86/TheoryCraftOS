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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoH264Headers.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoBitstream.hpp"

namespace hardware::amd_video::encode {

namespace {

// Table A-1: level_idc, MaxMBPS, MaxFS.
struct LevelLimit {
  uint32_t level_idc, max_mbps, max_fs;
};
constexpr LevelLimit kLevels[] = {
    {10, 1485, 99},          {11, 3000, 396},         {12, 6000, 396},         {13, 11880, 396},        {20, 11880, 396},
    {21, 19800, 792},        {22, 20250, 1620},       {30, 40500, 1620},       {31, 108000, 3600},      {32, 216000, 5120},
    {40, 245760, 8192},      {41, 245760, 8192},      {42, 522240, 8704},      {50, 589824, 22080},     {51, 983040, 36864},
    {52, 2073600, 36864},    {60, 4177920, 139264},   {61, 8355840, 139264},   {62, 16711680, 139264},
};

constexpr uint32_t kNalRefIdcReference = 3;
constexpr uint32_t kNalSliceNonIdr = 1, kNalSliceIdr = 5, kNalSps = 7, kNalPps = 8;
constexpr uint32_t kMaxSide = 8192;

bool stream_ok(const H264StreamParams& p) {
  if (p.width == 0 || p.height == 0 || ((p.width | p.height) & 1) != 0 || p.width > kMaxSide || p.height > kMaxSide) [[unlikely]] return false;
  if (p.aligned_width < p.width || p.aligned_height < p.height || ((p.aligned_width | p.aligned_height) & 15) != 0 ||
      p.aligned_width - p.width >= 16 || p.aligned_height - p.height >= 16) [[unlikely]] {
    return false;
  }
  return p.level_idc != 0 && p.fps_numerator != 0 && p.fps_denominator != 0 && p.fps_numerator <= 0x7FFFFFFFu;
}

}  // namespace

uint32_t h264_level(uint32_t aligned_width, uint32_t aligned_height, uint32_t fps_numerator, uint32_t fps_denominator) {
  if (fps_numerator == 0 || fps_denominator == 0) [[unlikely]] return 0;
  const uint64_t mbs_w = aligned_width / 16, mbs_h = aligned_height / 16, frame = mbs_w * mbs_h;
  for (const LevelLimit& level : kLevels) {
    const bool fits = frame <= level.max_fs && mbs_w * mbs_w <= uint64_t{level.max_fs} * 8 && mbs_h * mbs_h <= uint64_t{level.max_fs} * 8 &&
                      frame * fps_numerator <= uint64_t{level.max_mbps} * fps_denominator;
    if (fits) return level.level_idc;
  }
  return 0;
}

bool write_h264_parameter_sets(const H264StreamParams& p, ByteView out, uint32_t* bytes) {
  if (!stream_ok(p)) [[unlikely]] return false;
  uint8_t sps_bytes[64] = {};
  BitSink sps{ByteView(sps_bytes)};
  // 7.3.2.1.1
  sps.put(kH264ProfileConstrainedBaseline, 8);
  sps.put(0xC0, 8);                       // constraint_set0_flag and constraint_set1_flag (Constrained Baseline), the rest 0
  sps.put(p.level_idc, 8);
  sps.ue(0);                              // seq_parameter_set_id
  sps.ue(kH264Log2MaxFrameNum - 4);       // log2_max_frame_num_minus4
  sps.ue(2);                              // pic_order_cnt_type
  sps.ue(1);                              // max_num_ref_frames
  sps.bit(0);                             // gaps_in_frame_num_value_allowed_flag
  sps.ue(p.aligned_width / 16 - 1);       // pic_width_in_mbs_minus1
  sps.ue(p.aligned_height / 16 - 1);      // pic_height_in_map_units_minus1
  sps.bit(1);                             // frame_mbs_only_flag
  sps.bit(1);                             // direct_8x8_inference_flag
  const bool crop = p.aligned_width != p.width || p.aligned_height != p.height;
  sps.bit(crop ? 1 : 0);                  // frame_cropping_flag
  if (crop) {
    // 4:2:0 frames: the offsets count pairs of samples (CropUnitX = CropUnitY = 2).
    sps.ue(0);
    sps.ue((p.aligned_width - p.width) / 2);
    sps.ue(0);
    sps.ue((p.aligned_height - p.height) / 2);
  }
  sps.bit(1);                             // vui_parameters_present_flag
  // E.1.1
  sps.bit(0);                             // aspect_ratio_info_present_flag
  sps.bit(0);                             // overscan_info_present_flag
  sps.bit(0);                             // video_signal_type_present_flag
  sps.bit(0);                             // chroma_loc_info_present_flag
  sps.bit(1);                             // timing_info_present_flag
  sps.put(p.fps_denominator, 32);         // num_units_in_tick
  sps.put(uint64_t{p.fps_numerator} * 2, 32);   // time_scale: two ticks per frame
  sps.bit(1);                             // fixed_frame_rate_flag
  sps.bit(0);                             // nal_hrd_parameters_present_flag
  sps.bit(0);                             // vcl_hrd_parameters_present_flag
  sps.bit(0);                             // pic_struct_present_flag
  sps.bit(1);                             // bitstream_restriction_flag
  sps.bit(1);                             // motion_vectors_over_pic_boundaries_flag
  sps.ue(0);                              // max_bytes_per_pic_denom (no limit)
  sps.ue(0);                              // max_bits_per_mb_denom (no limit)
  sps.ue(15);                             // log2_max_mv_length_horizontal
  sps.ue(15);                             // log2_max_mv_length_vertical
  sps.ue(0);                              // max_num_reorder_frames
  sps.ue(1);                              // max_dec_frame_buffering
  sps.trailing();

  uint8_t pps_bytes[16] = {};
  BitSink pps{ByteView(pps_bytes)};
  // 7.3.2.2
  pps.ue(0);                              // pic_parameter_set_id
  pps.ue(0);                              // seq_parameter_set_id
  pps.bit(0);                             // entropy_coding_mode_flag (CAVLC)
  pps.bit(0);                             // bottom_field_pic_order_in_frame_present_flag
  pps.ue(0);                              // num_slice_groups_minus1
  pps.ue(0);                              // num_ref_idx_l0_default_active_minus1
  pps.ue(0);                              // num_ref_idx_l1_default_active_minus1
  pps.bit(0);                             // weighted_pred_flag
  pps.put(0, 2);                          // weighted_bipred_idc
  pps.se(static_cast<int32_t>(kH264PicInitQp) - 26);   // pic_init_qp_minus26
  pps.se(0);                              // pic_init_qs_minus26
  pps.se(0);                              // chroma_qp_index_offset
  pps.bit(1);                             // deblocking_filter_control_present_flag
  pps.bit(0);                             // constrained_intra_pred_flag
  pps.bit(0);                             // redundant_pic_cnt_present_flag
  pps.trailing();
  if (!sps.ok() || !pps.ok()) [[unlikely]] return false;

  NalSink nal{out};
  const uint8_t sps_header[] = {static_cast<uint8_t>((kNalRefIdcReference << 5) | kNalSps)};
  const uint8_t pps_header[] = {static_cast<uint8_t>((kNalRefIdcReference << 5) | kNalPps)};
  nal.nal(ConstByteView(sps_header), ConstByteView(sps_bytes).first(sps.position() / 8));
  nal.nal(ConstByteView(pps_header), ConstByteView(pps_bytes).first(pps.position() / 8));
  if (!nal.ok()) [[unlikely]] return false;
  *bytes = static_cast<uint32_t>(nal.size());
  return true;
}

bool h264_slice_header(const H264SliceParams& p, VcnEncSliceHeader* out) {
  const bool filter_off = p.disable_deblocking_filter_idc == 1;
  if (p.frame_num >= (1u << kH264Log2MaxFrameNum) || p.idr_pic_id > 0xFFFF || p.disable_deblocking_filter_idc > 2) [[unlikely]] return false;
  if (p.idr && p.frame_num != 0) [[unlikely]] return false;   // 7.4.3: an IDR picture has frame_num 0
  if (!filter_off && (p.alpha_c0_offset_div2 < -6 || p.alpha_c0_offset_div2 > 6 || p.beta_offset_div2 < -6 || p.beta_offset_div2 > 6))
      [[unlikely]] {
    return false;
  }
  SliceHeaderTemplate header;
  BitSink& bits = header.bits();
  auto insert = [&](uint32_t instruction) { header.insert(instruction); };

  // 7.3.1: forbidden_zero_bit, nal_ref_idc (every picture is a reference), nal_unit_type.
  bits.bit(0);
  bits.put(kNalRefIdcReference, 2);
  bits.put(p.idr ? kNalSliceIdr : kNalSliceNonIdr, 5);
  // 7.3.3
  insert(kRencodeH264HeaderInstructionFirstMb);   // first_mb_in_slice
  bits.ue(p.idr ? 7 : 5);                         // slice_type: I or P, every slice of the picture the same (+5)
  bits.ue(0);                                     // pic_parameter_set_id
  bits.put(p.frame_num, kH264Log2MaxFrameNum);    // frame_num
  if (p.idr) bits.ue(p.idr_pic_id);
  // pic_order_cnt_type 2: no order count fields; no redundant_pic_cnt.
  if (!p.idr) {
    bits.bit(0);                                  // num_ref_idx_active_override_flag
    bits.bit(0);                                  // ref_pic_list_modification_flag_l0
  }
  // 7.3.3.3 dec_ref_pic_marking (nal_ref_idc != 0)
  if (p.idr) {
    bits.bit(0);                                  // no_output_of_prior_pics_flag
    bits.bit(0);                                  // long_term_reference_flag
  } else {
    bits.bit(0);                                  // adaptive_ref_pic_marking_mode_flag (sliding window)
  }
  // CAVLC: no cabac_init_idc.
  insert(kRencodeH264HeaderInstructionSliceQpDelta);   // slice_qp_delta
  bits.ue(p.disable_deblocking_filter_idc);
  if (!filter_off) {
    bits.se(p.alpha_c0_offset_div2);
    bits.se(p.beta_offset_div2);
  }
  return header.finish(out);
}

}  // namespace hardware::amd_video::encode
