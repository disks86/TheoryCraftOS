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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7AvcHeaders.hpp"

namespace hardware::intel_gen7 {

// ---------------------------------------------------------------------------------------------------------- bit writer

void AvcBitWriter::bits(uint32_t value, uint32_t count) {
  if (!ok_ || count > 32) [[unlikely]] {
    ok_ = false;
    return;
  }
  if (count > out_.size() * 8u - bits_) [[unlikely]] {
    ok_ = false;
    return;
  }
  for (uint32_t i = count; i > 0; --i) {
    const uint32_t b = (value >> (i - 1u)) & 1u;
    const uint64_t byte = bits_ >> 3;
    const uint32_t shift = 7u - uint32_t(bits_ & 7u);
    // Set or clear the bit, so that the output need not be cleared first.
    out_[byte] = uint8_t((out_[byte] & ~(1u << shift)) | (b << shift));
    ++bits_;
  }
}

void AvcBitWriter::ue(uint32_t value) {
  if (value == 0xFFFFFFFFu) [[unlikely]] {
    ok_ = false;
    return;
  }
  // Exp-Golomb: n leading zeroes, then value + 1 in n + 1 bits.
  const uint32_t code = value + 1u;
  const uint32_t n = 31u - uint32_t(__builtin_clz(code));
  bits(0, n);
  bits(code, n + 1u);
}

void AvcBitWriter::se(int32_t value) {
  if (value == int32_t(0x80000000u)) [[unlikely]] {
    ok_ = false;
    return;
  }
  // 9.1.1: k > 0 is 2k - 1, k <= 0 is -2k.
  const uint32_t magnitude = value < 0 ? uint32_t(-value) : uint32_t(value);
  ue(value > 0 ? 2u * magnitude - 1u : 2u * magnitude);
}

void AvcBitWriter::trailing() {
  bit(true);
  while ((bits_ & 7u) != 0 && ok_) bit(false);
}

// ---------------------------------------------------------------------------------------------------------- checks

bool avc_sequence_ok(const AvcEncodeSequence& s) {
  if (s.width == 0 || s.height == 0 || s.width > 4096 || s.height > 4096 || (s.width & 1u) != 0 || (s.height & 1u) != 0)
      [[unlikely]]
    return false;
  if (s.profile_idc != 66 && s.profile_idc != 77 && s.profile_idc != 100) [[unlikely]] return false;
  if (s.level_idc == 0 || s.level_idc > 255 || s.sps_id > 31 || s.pps_id > 255) [[unlikely]] return false;
  if (s.log2_max_frame_num < 4 || s.log2_max_frame_num > 16 || s.log2_max_poc_lsb < 4 || s.log2_max_poc_lsb > 16) [[unlikely]]
    return false;
  if (s.max_num_ref_frames > 16) [[unlikely]] return false;
  if (s.num_ref_idx_default_l0 == 0 || s.num_ref_idx_default_l0 > 32 || s.num_ref_idx_default_l1 == 0 ||
      s.num_ref_idx_default_l1 > 32) [[unlikely]]
    return false;
  if (s.pic_init_qp < 0 || s.pic_init_qp > 51 || s.chroma_qp_index_offset < -12 || s.chroma_qp_index_offset > 12) [[unlikely]]
    return false;
  // A.2.1: Baseline has neither CABAC nor the 8x8 transform; A.2.2: Main has no 8x8 transform.
  if (s.profile_idc == 66 && s.cabac) [[unlikely]] return false;
  if (s.profile_idc != 100 && s.transform_8x8) [[unlikely]] return false;
  return true;
}

bool avc_slice_header_ok(const AvcEncodeSequence& s, const AvcEncodeSliceHeader& h) {
  if (!avc_sequence_ok(s)) [[unlikely]] return false;
  if (uint32_t(h.type) > uint32_t(AvcEncodeSliceType::I)) [[unlikely]] return false;
  if (h.first_mb >= s.width_mbs() * s.height_mbs()) [[unlikely]] return false;
  if (h.frame_num >= (1u << s.log2_max_frame_num) || h.poc_lsb >= (1u << s.log2_max_poc_lsb) || h.idr_pic_id > 65535) [[unlikely]]
    return false;
  // 7.4.3: an IDR picture has frame_num 0, is a reference and holds I slices only.
  if (h.idr && (h.frame_num != 0 || !h.reference || h.type != AvcEncodeSliceType::I)) [[unlikely]] return false;
  if (s.profile_idc == 66 && h.type == AvcEncodeSliceType::B) [[unlikely]] return false;   // A.2.1: no B slices
  if (h.type != AvcEncodeSliceType::I && (h.num_ref_idx_l0 == 0 || h.num_ref_idx_l0 > 32)) [[unlikely]] return false;
  if (h.type == AvcEncodeSliceType::B && (h.num_ref_idx_l1 == 0 || h.num_ref_idx_l1 > 32)) [[unlikely]] return false;
  if (h.cabac_init_idc > 2 || h.slice_qp < 0 || h.slice_qp > 51 || h.disable_deblocking_filter_idc > 2) [[unlikely]] return false;
  if (h.slice_alpha_c0_offset_div2 < -6 || h.slice_alpha_c0_offset_div2 > 6 || h.slice_beta_offset_div2 < -6 ||
      h.slice_beta_offset_div2 > 6) [[unlikely]]
    return false;
  // Without deblocking_filter_control_present the header carries no deblocking fields: only the defaults can be coded.
  if (!s.deblocking_filter_control_present &&
      (h.disable_deblocking_filter_idc != 0 || h.slice_alpha_c0_offset_div2 != 0 || h.slice_beta_offset_div2 != 0)) [[unlikely]]
    return false;
  return true;
}

namespace {

void nal_start(AvcBitWriter& w, uint32_t nal_ref_idc, uint32_t type) {
  w.bits(1, 32);                                     // 00 00 00 01
  w.bits(0, 1);                                      // forbidden_zero_bit
  w.bits(nal_ref_idc, 2);
  w.bits(type, 5);
}

bool finish(const AvcBitWriter& w, AvcPackedHeader* header) {
  if (!w.ok()) [[unlikely]] return false;
  header->bytes = uint32_t(w.byte_count());
  header->bits = w.bit_count();
  return true;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------- 7.3.2.1

bool avc_write_sps(const AvcEncodeSequence& s, ByteView out, AvcPackedHeader* header) {
  if (!avc_sequence_ok(s)) [[unlikely]] return false;
  AvcBitWriter w(out);
  nal_start(w, 3, kAvcNalSps);
  w.bits(s.profile_idc, 8);
  // constraint_set0..5_flag and reserved_zero_2bits: constraint_set1 for Baseline (a stream also decodable as Main: no CABAC,
  // no B slices, A.2.1.1), none otherwise.
  w.bits(s.profile_idc == 66 ? 0x40u : 0u, 8);
  w.bits(s.level_idc, 8);
  w.ue(s.sps_id);
  if (s.profile_idc == 100) {
    w.ue(1);          // chroma_format_idc 4:2:0
    w.ue(0);          // bit_depth_luma_minus8
    w.ue(0);          // bit_depth_chroma_minus8
    w.bit(false);     // qpprime_y_zero_transform_bypass_flag
    w.bit(false);     // seq_scaling_matrix_present_flag
  }
  w.ue(s.log2_max_frame_num - 4u);
  w.ue(0);            // pic_order_cnt_type
  w.ue(s.log2_max_poc_lsb - 4u);
  w.ue(s.max_num_ref_frames);
  w.bit(false);       // gaps_in_frame_num_value_allowed_flag
  w.ue(s.width_mbs() - 1u);
  w.ue(s.height_mbs() - 1u);   // pic_height_in_map_units_minus1 (frame_mbs_only)
  w.bit(true);        // frame_mbs_only_flag
  w.bit(s.direct_8x8_inference);
  // Frame cropping in 4:2:0 frame units of 2 x 2 samples (7.4.2.1.1: CropUnitX = CropUnitY = 2).
  const uint32_t crop_right = (s.width_mbs() * 16u - s.width) / 2u, crop_bottom = (s.height_mbs() * 16u - s.height) / 2u;
  const bool crop = crop_right != 0 || crop_bottom != 0;
  w.bit(crop);
  if (crop) {
    w.ue(0);
    w.ue(crop_right);
    w.ue(0);
    w.ue(crop_bottom);
  }
  w.bit(false);       // vui_parameters_present_flag
  w.trailing();
  return finish(w, header);
}

// ---------------------------------------------------------------------------------------------------------- 7.3.2.2

bool avc_write_pps(const AvcEncodeSequence& s, ByteView out, AvcPackedHeader* header) {
  if (!avc_sequence_ok(s)) [[unlikely]] return false;
  AvcBitWriter w(out);
  nal_start(w, 3, kAvcNalPps);
  w.ue(s.pps_id);
  w.ue(s.sps_id);
  w.bit(s.cabac);
  w.bit(false);       // bottom_field_pic_order_in_frame_present_flag
  w.ue(0);            // num_slice_groups_minus1
  w.ue(s.num_ref_idx_default_l0 - 1u);
  w.ue(s.num_ref_idx_default_l1 - 1u);
  w.bit(false);       // weighted_pred_flag
  w.bits(0, 2);       // weighted_bipred_idc
  w.se(s.pic_init_qp - 26);
  w.se(0);            // pic_init_qs_minus26
  w.se(s.chroma_qp_index_offset);
  w.bit(s.deblocking_filter_control_present);
  w.bit(s.constrained_intra_pred);
  w.bit(false);       // redundant_pic_cnt_present_flag
  if (s.profile_idc == 100) {
    w.bit(s.transform_8x8);
    w.bit(false);     // pic_scaling_matrix_present_flag
    w.se(s.chroma_qp_index_offset);   // second_chroma_qp_index_offset
  }
  w.trailing();
  return finish(w, header);
}

// ---------------------------------------------------------------------------------------------------------- 7.3.3

bool avc_write_slice_header(const AvcEncodeSequence& s, const AvcEncodeSliceHeader& h, ByteView out, AvcPackedHeader* header) {
  if (!avc_slice_header_ok(s, h)) [[unlikely]] return false;
  AvcBitWriter w(out);
  nal_start(w, h.reference ? 3u : 0u, h.idr ? kAvcNalIdr : kAvcNalSlice);
  w.ue(h.first_mb);
  w.ue(uint32_t(h.type));
  w.ue(s.pps_id);
  w.bits(h.frame_num, s.log2_max_frame_num);
  if (h.idr) w.ue(h.idr_pic_id);
  w.bits(h.poc_lsb, s.log2_max_poc_lsb);
  if (h.type == AvcEncodeSliceType::B) w.bit(h.direct_spatial_mv_pred);
  if (h.type != AvcEncodeSliceType::I) {
    const bool override = h.num_ref_idx_l0 != s.num_ref_idx_default_l0 ||
                          (h.type == AvcEncodeSliceType::B && h.num_ref_idx_l1 != s.num_ref_idx_default_l1);
    w.bit(override);
    if (override) {
      w.ue(h.num_ref_idx_l0 - 1u);
      if (h.type == AvcEncodeSliceType::B) w.ue(h.num_ref_idx_l1 - 1u);
    }
    w.bit(false);     // ref_pic_list_modification_flag_l0
    if (h.type == AvcEncodeSliceType::B) w.bit(false);   // ..._l1
  }
  if (h.reference) {
    // dec_ref_pic_marking(): an IDR picture keeps prior pictures' output and is a short-term reference; others use the sliding
    // window.
    if (h.idr) {
      w.bit(false);   // no_output_of_prior_pics_flag
      w.bit(false);   // long_term_reference_flag
    } else {
      w.bit(false);   // adaptive_ref_pic_marking_mode_flag
    }
  }
  if (s.cabac && h.type != AvcEncodeSliceType::I) w.ue(h.cabac_init_idc);
  w.se(h.slice_qp - s.pic_init_qp);
  if (s.deblocking_filter_control_present) {
    w.ue(h.disable_deblocking_filter_idc);
    if (h.disable_deblocking_filter_idc != 1) {
      w.se(h.slice_alpha_c0_offset_div2);
      w.se(h.slice_beta_offset_div2);
    }
  }
  return finish(w, header);
}

// ---------------------------------------------------------------------------------------------------------- B.1

bool avc_escape(ConstByteView in, uint32_t skip, ByteView out, uint32_t* written) {
  uint64_t o = 0;
  uint32_t zeros = 0;
  uint64_t i = 0;
  for (uint8_t b : in) {
    if (i >= skip) {
      if (zeros >= 2 && b <= 3) {
        if (o >= out.size()) [[unlikely]] return false;
        out[o++] = 3;
        zeros = 0;
      }
      zeros = b == 0 ? zeros + 1u : 0u;
    }
    if (o >= out.size()) [[unlikely]] return false;
    out[o++] = b;
    ++i;
  }
  *written = uint32_t(o);
  return true;
}

}  // namespace hardware::intel_gen7
