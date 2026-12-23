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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoHevcHeaders.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoBitstream.hpp"

namespace hardware::amd_video::encode {

namespace {

// Tables A.8 and A.9, tier Main: general_level_idc, MaxLumaPs, MaxLumaSr.
struct LevelLimit {
  uint32_t level_idc;
  uint64_t max_luma_ps, max_luma_sr;
};
constexpr LevelLimit kLevels[] = {
    {30, 36864, 552960},           {60, 122880, 3686400},         {63, 245760, 7372800},         {90, 552960, 16588800},
    {93, 983040, 33177600},        {120, 2228224, 66846720},      {123, 2228224, 133693440},     {150, 8912896, 267386880},
    {153, 8912896, 534773760},     {156, 8912896, 1069547520},    {180, 35651584, 1069547520},   {183, 35651584, 2139095040},
    {186, 35651584, 4278190080ull},
};

constexpr uint32_t kMaxSide = 8192;
constexpr uint32_t kMinCb = 1u << kHevcLog2MinCbSize, kCtb = 1u << kHevcLog2CtbSize;

bool stream_ok(const HevcStreamParams& p) {
  if (p.width < 16 || p.height < 16 || ((p.width | p.height) & 1) != 0 || p.width > kMaxSide || p.height > kMaxSide) [[unlikely]] return false;
  if (p.aligned_width < p.width || p.aligned_height < p.height || ((p.aligned_width | p.aligned_height) & (kMinCb - 1)) != 0 ||
      p.aligned_width - p.width >= kCtb || p.aligned_height - p.height >= kCtb) [[unlikely]] {
    return false;
  }
  return p.level_idc != 0 && p.fps_numerator != 0 && p.fps_denominator != 0;
}

// 7.3.3 profile_tier_level(1, 0): Main profile, tier Main, no sub-layers.
void profile_tier_level(BitSink& b, uint32_t level_idc) {
  b.put(0, 2);                  // general_profile_space
  b.bit(0);                     // general_tier_flag
  b.put(kHevcProfileMain, 5);   // general_profile_idc
  b.put(0x60000000u, 32);       // general_profile_compatibility_flag[1] and [2] (Main streams are Main 10 streams too)
  b.bit(1);                     // general_progressive_source_flag
  b.bit(0);                     // general_interlaced_source_flag
  b.bit(0);                     // general_non_packed_constraint_flag
  b.bit(1);                     // general_frame_only_constraint_flag
  b.put(0, 43);                 // general_reserved_zero_43bits
  b.bit(0);                     // general_reserved_zero_bit
  b.put(level_idc, 8);          // general_level_idc
}

// Two-byte NAL header (7.3.1.2): forbidden_zero_bit, nal_unit_type, nuh_layer_id 0, nuh_temporal_id_plus1 1.
void nal_header(uint32_t type, uint8_t out[2]) {
  out[0] = static_cast<uint8_t>(type << 1);
  out[1] = 1;
}

}  // namespace

uint32_t hevc_level(uint32_t aligned_width, uint32_t aligned_height, uint32_t fps_numerator, uint32_t fps_denominator) {
  if (fps_numerator == 0 || fps_denominator == 0) [[unlikely]] return 0;
  const uint64_t w = aligned_width, h = aligned_height, samples = w * h;
  for (const LevelLimit& level : kLevels) {
    const bool fits = samples <= level.max_luma_ps && w * w <= level.max_luma_ps * 8 && h * h <= level.max_luma_ps * 8 &&
                      samples * fps_numerator <= level.max_luma_sr * fps_denominator;
    if (fits) return level.level_idc;
  }
  return 0;
}

bool write_hevc_parameter_sets(const HevcStreamParams& p, ByteView out, uint32_t* bytes) {
  if (!stream_ok(p)) [[unlikely]] return false;

  uint8_t vps_bytes[32] = {};
  BitSink vps{ByteView(vps_bytes)};
  // 7.3.2.1
  vps.put(0, 4);                // vps_video_parameter_set_id
  vps.bit(1);                   // vps_base_layer_internal_flag
  vps.bit(1);                   // vps_base_layer_available_flag
  vps.put(0, 6);                // vps_max_layers_minus1
  vps.put(0, 3);                // vps_max_sub_layers_minus1
  vps.bit(1);                   // vps_temporal_id_nesting_flag
  vps.put(0xFFFF, 16);          // vps_reserved_0xffff_16bits
  profile_tier_level(vps, p.level_idc);
  vps.bit(1);                   // vps_sub_layer_ordering_info_present_flag
  vps.ue(1);                    // vps_max_dec_pic_buffering_minus1: the picture and its reference
  vps.ue(0);                    // vps_max_num_reorder_pics
  vps.ue(0);                    // vps_max_latency_increase_plus1
  vps.put(0, 6);                // vps_max_layer_id
  vps.ue(0);                    // vps_num_layer_sets_minus1
  vps.bit(0);                   // vps_timing_info_present_flag
  vps.bit(0);                   // vps_extension_flag
  vps.trailing();

  uint8_t sps_bytes[64] = {};
  BitSink sps{ByteView(sps_bytes)};
  // 7.3.2.2.1
  sps.put(0, 4);                // sps_video_parameter_set_id
  sps.put(0, 3);                // sps_max_sub_layers_minus1
  sps.bit(1);                   // sps_temporal_id_nesting_flag
  profile_tier_level(sps, p.level_idc);
  sps.ue(0);                    // sps_seq_parameter_set_id
  sps.ue(1);                    // chroma_format_idc: 4:2:0
  sps.ue(p.aligned_width);      // pic_width_in_luma_samples
  sps.ue(p.aligned_height);     // pic_height_in_luma_samples
  const bool crop = p.aligned_width != p.width || p.aligned_height != p.height;
  sps.bit(crop ? 1 : 0);        // conformance_window_flag
  if (crop) {
    // 4:2:0: the offsets count pairs of luma samples (SubWidthC = SubHeightC = 2); the padding is on the right and at the bottom.
    sps.ue(0);
    sps.ue((p.aligned_width - p.width) / 2);
    sps.ue(0);
    sps.ue((p.aligned_height - p.height) / 2);
  }
  sps.ue(0);                    // bit_depth_luma_minus8
  sps.ue(0);                    // bit_depth_chroma_minus8
  sps.ue(kHevcLog2MaxPocLsb - 4);   // log2_max_pic_order_cnt_lsb_minus4
  sps.bit(1);                   // sps_sub_layer_ordering_info_present_flag
  sps.ue(1);                    // sps_max_dec_pic_buffering_minus1
  sps.ue(0);                    // sps_max_num_reorder_pics: pictures come out in coding order
  sps.ue(0);                    // sps_max_latency_increase_plus1
  sps.ue(kHevcLog2MinCbSize - 3);                     // log2_min_luma_coding_block_size_minus3
  sps.ue(kHevcLog2CtbSize - kHevcLog2MinCbSize);      // log2_diff_max_min_luma_coding_block_size
  sps.ue(kHevcLog2MinTbSize - 2);                     // log2_min_luma_transform_block_size_minus2
  sps.ue(kHevcLog2MaxTbSize - kHevcLog2MinTbSize);    // log2_diff_max_min_luma_transform_block_size
  sps.ue(kHevcMaxTransformHierarchyDepth);            // max_transform_hierarchy_depth_inter
  sps.ue(kHevcMaxTransformHierarchyDepth);            // max_transform_hierarchy_depth_intra
  sps.bit(0);                   // scaling_list_enabled_flag
  sps.bit(0);                   // amp_enabled_flag
  sps.bit(0);                   // sample_adaptive_offset_enabled_flag
  sps.bit(0);                   // pcm_enabled_flag
  sps.ue(0);                    // num_short_term_ref_pic_sets: every slice header codes its set
  sps.bit(0);                   // long_term_ref_pics_present_flag
  sps.bit(0);                   // sps_temporal_mvp_enabled_flag
  sps.bit(0);                   // strong_intra_smoothing_enabled_flag
  sps.bit(1);                   // vui_parameters_present_flag
  // E.2.1
  sps.bit(0);                   // aspect_ratio_info_present_flag
  sps.bit(0);                   // overscan_info_present_flag
  sps.bit(0);                   // video_signal_type_present_flag
  sps.bit(0);                   // chroma_loc_info_present_flag
  sps.bit(0);                   // neutral_chroma_indication_flag
  sps.bit(0);                   // field_seq_flag
  sps.bit(0);                   // frame_field_info_present_flag
  sps.bit(0);                   // default_display_window_flag
  sps.bit(1);                   // vui_timing_info_present_flag
  sps.put(p.fps_denominator, 32);   // vui_num_units_in_tick
  sps.put(p.fps_numerator, 32);     // vui_time_scale: one tick per picture
  sps.bit(0);                   // vui_poc_proportional_to_timing_flag
  sps.bit(0);                   // vui_hrd_parameters_present_flag
  sps.bit(1);                   // bitstream_restriction_flag
  sps.bit(0);                   // tiles_fixed_structure_flag
  sps.bit(1);                   // motion_vectors_over_pic_boundaries_flag
  sps.bit(1);                   // restricted_ref_pic_lists_flag
  sps.ue(0);                    // min_spatial_segmentation_idc
  sps.ue(0);                    // max_bytes_per_pic_denom (no limit)
  sps.ue(0);                    // max_bits_per_min_cu_denom (no limit)
  sps.ue(15);                   // log2_max_mv_length_horizontal
  sps.ue(15);                   // log2_max_mv_length_vertical
  sps.bit(0);                   // sps_extension_present_flag
  sps.trailing();

  uint8_t pps_bytes[16] = {};
  BitSink pps{ByteView(pps_bytes)};
  // 7.3.2.3.1
  pps.ue(0);                    // pps_pic_parameter_set_id
  pps.ue(0);                    // pps_seq_parameter_set_id
  pps.bit(1);                   // dependent_slice_segments_enabled_flag
  pps.bit(0);                   // output_flag_present_flag
  pps.put(0, 3);                // num_extra_slice_header_bits
  pps.bit(0);                   // sign_data_hiding_enabled_flag
  pps.bit(0);                   // cabac_init_present_flag
  pps.ue(0);                    // num_ref_idx_l0_default_active_minus1
  pps.ue(0);                    // num_ref_idx_l1_default_active_minus1
  pps.se(static_cast<int32_t>(kHevcPicInitQp) - 26);   // init_qp_minus26
  pps.bit(0);                   // constrained_intra_pred_flag
  pps.bit(0);                   // transform_skip_enabled_flag
  pps.bit(0);                   // cu_qp_delta_enabled_flag
  pps.se(0);                    // pps_cb_qp_offset
  pps.se(0);                    // pps_cr_qp_offset
  pps.bit(0);                   // pps_slice_chroma_qp_offsets_present_flag
  pps.bit(0);                   // weighted_pred_flag
  pps.bit(0);                   // weighted_bipred_flag
  pps.bit(0);                   // transquant_bypass_enabled_flag
  pps.bit(0);                   // tiles_enabled_flag
  pps.bit(0);                   // entropy_coding_sync_enabled_flag
  pps.bit(0);                   // pps_loop_filter_across_slices_enabled_flag
  pps.bit(0);                   // deblocking_filter_control_present_flag: the filter on, offsets 0
  pps.bit(0);                   // pps_scaling_list_data_present_flag
  pps.bit(0);                   // lists_modification_present_flag
  pps.ue(0);                    // log2_parallel_merge_level_minus2
  pps.bit(0);                   // slice_segment_header_extension_present_flag
  pps.bit(0);                   // pps_extension_present_flag
  pps.trailing();
  if (!vps.ok() || !sps.ok() || !pps.ok()) [[unlikely]] return false;

  NalSink nal{out};
  uint8_t header[2];
  nal_header(kHevcNalVps, header);
  nal.nal(ConstByteView(header), ConstByteView(vps_bytes).first(vps.position() / 8));
  nal_header(kHevcNalSps, header);
  nal.nal(ConstByteView(header), ConstByteView(sps_bytes).first(sps.position() / 8));
  nal_header(kHevcNalPps, header);
  nal.nal(ConstByteView(header), ConstByteView(pps_bytes).first(pps.position() / 8));
  if (!nal.ok()) [[unlikely]] return false;
  *bytes = static_cast<uint32_t>(nal.size());
  return true;
}

bool hevc_slice_header(const HevcSliceParams& p, VcnEncSliceHeader* out) {
  if (!p.idr) {
    if (p.reference_distance == 0 || p.reference_distance >= (1u << kHevcLog2MaxPocLsb) || p.reference_distance > p.pic_order_cnt ||
        p.max_num_merge_cand == 0 || p.max_num_merge_cand > kHevcMaxMergeCandidates) [[unlikely]] {
      return false;
    }
  } else if (p.pic_order_cnt != 0) [[unlikely]] {
    return false;   // 8.3.1: an IDR picture has order count 0
  }
  SliceHeaderTemplate header;
  BitSink& bits = header.bits();

  // 7.3.1.2
  bits.bit(0);                                     // forbidden_zero_bit
  bits.put(p.idr ? kHevcNalIdrWRadl : kHevcNalTrailR, 6);
  bits.put(0, 6);                                  // nuh_layer_id
  bits.put(1, 3);                                  // nuh_temporal_id_plus1
  // 7.3.6.1
  header.insert(kRencodeHevcHeaderInstructionFirstSlice);   // first_slice_segment_in_pic_flag
  if (p.idr) bits.bit(0);                          // no_output_of_prior_pics_flag (IRAP)
  bits.ue(0);                                      // slice_pic_parameter_set_id
  header.insert(kRencodeHevcHeaderInstructionSliceSegment);        // dependent_slice_segment_flag, slice_segment_address
  header.insert(kRencodeHevcHeaderInstructionDependentSliceEnd);
  bits.ue(p.idr ? 2 : 1);                          // slice_type: I or P
  if (!p.idr) {
    bits.put(p.pic_order_cnt & ((1u << kHevcLog2MaxPocLsb) - 1), kHevcLog2MaxPocLsb);   // slice_pic_order_cnt_lsb
    bits.bit(0);                                   // short_term_ref_pic_set_sps_flag
    // 7.3.7 st_ref_pic_set(0): the picture `reference_distance` before, used by this one.
    bits.ue(1);                                    // num_negative_pics
    bits.ue(0);                                    // num_positive_pics
    bits.ue(p.reference_distance - 1);             // delta_poc_s0_minus1[0]
    bits.bit(1);                                   // used_by_curr_pic_s0_flag[0]
    // (no long-term pictures, no temporal motion vector prediction, no SAO)
    bits.bit(0);                                   // num_ref_idx_active_override_flag (the PPS's one reference)
    // (no list modification: NumPicTotalCurr is 1; no cabac_init_flag; no weighted prediction)
    bits.ue(kHevcMaxMergeCandidates - p.max_num_merge_cand);   // five_minus_max_num_merge_cand
  }
  header.insert(kRencodeHevcHeaderInstructionSliceQpDelta);   // slice_qp_delta
  // (no chroma QP offsets, no deblocking override, no loop filter across slices; no entry points, no header extension)
  return header.finish(out);
}

}  // namespace hardware::amd_video::encode
