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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6EncodeSyntax.hpp"
#include "Hardware/VideoCodec/Software/H264PictureEncoderCore.hpp"

namespace hardware::intel_gen6 {

using h264::enc::BitWriter;

namespace {

constexpr uint32_t kProfileBaseline = 66, kProfileMain = 77;
constexpr uint32_t kNalSlice = 1, kNalIdr = 5, kNalSps = 7, kNalPps = 8;
constexpr uint32_t kLog2MaxFrameNum = 4;

// Table A-1: level_idc, MaxMBPS, MaxFS, MaxBR (1000 bits/s, VCL).
struct Level {
  uint32_t idc;
  uint64_t max_mbps;
  uint32_t max_fs;
  uint64_t max_br;
};
constexpr Level kLevels[] = {
    {10, 1485, 99, 64},          {11, 3000, 396, 192},        {12, 6000, 396, 384},        {13, 11880, 396, 768},
    {20, 11880, 396, 2000},      {21, 19800, 792, 4000},      {22, 20250, 1620, 4000},     {30, 40500, 1620, 10000},
    {31, 108000, 3600, 14000},   {32, 216000, 5120, 20000},   {40, 245760, 8192, 20000},   {41, 245760, 8192, 50000},
    {42, 522240, 8704, 50000},   {50, 589824, 22080, 135000}, {51, 983040, 36864, 240000},
};

void start_nal(BitWriter& w, uint32_t ref_idc, uint32_t type) {
  w.put(0, 24);
  w.put(1, 8);       // 00 00 00 01
  w.put(0, 1);       // forbidden_zero_bit
  w.put(ref_idc, 2);
  w.put(type, 5);
}

// Copies the writer's bits (`bits` of them, already padded to a byte by the caller) into the NAL.
bool finish(BitWriter& w, uint64_t bits, AvcHeaderNal* out) {
  if (!w.ok() || bits > UINT32_MAX) [[unlikely]] return false;
  out->bytes.clear();
  if (!out->bytes.append(w.bytes())) [[unlikely]] return false;
  out->bits = static_cast<uint32_t>(bits);
  return true;
}

}  // namespace

AvcInsert AvcHeaderNal::insert(bool last) const {
  AvcInsert in;
  in.data = bytes.view();
  in.bits = bits;
  in.skip_emulation_bytes = kAvcNalPrefixBytes;
  in.emulation = true;
  in.last_header = last;
  return in;
}

bool avc_stream_config_valid(const AvcStreamConfig& c) {
  const bool size_ok = (c.width - 2u) < 2047u && (c.height - 2u) < 2047u && (c.width & 1u) == 0 && (c.height & 1u) == 0;
  const bool fps_ok = (c.fps_numerator == 0) == (c.fps_denominator == 0);
  return size_ok & fps_ok;
}

Optional<uint32_t> avc_level_for(const AvcStreamConfig& c) {
  if (!avc_stream_config_valid(c)) [[unlikely]] return {};
  const uint64_t w = c.width_mbs(), h = c.height_mbs();
  const uint64_t fs = w * h;
  for (const Level& l : kLevels) {
    // A.3.1: frame size, and each dimension at most sqrt(8 * MaxFS) macroblocks; macroblock rate; bitrate.
    const bool fs_ok = fs <= l.max_fs && w * w <= 8u * l.max_fs && h * h <= 8u * l.max_fs;
    const bool rate_ok = c.fps_numerator == 0 || fs * c.fps_numerator <= l.max_mbps * c.fps_denominator;
    const bool br_ok = c.bitrate == 0 || c.bitrate <= l.max_br * 1000u;
    if (fs_ok && rate_ok && br_ok) return l.idc;
  }
  return {};
}

bool avc_write_sps(const AvcStreamConfig& c, AvcHeaderNal* out) {
  if (!avc_stream_config_valid(c)) [[unlikely]] return false;
  uint32_t level = c.level_idc;
  if (level == 0) {
    const Optional<uint32_t> chosen = avc_level_for(c);
    if (!chosen) [[unlikely]] return false;
    level = *chosen;
  }
  if (level > 0xFFu) [[unlikely]] return false;
  BitWriter w(out->bytes.allocator());
  start_nal(w, 3, kNalSps);
  // Constrained Baseline (constraint_set0 and 1) for CAVLC, Main (constraint_set1) for CABAC.
  w.put(c.cabac ? kProfileMain : kProfileBaseline, 8);
  w.put(c.cabac ? 0x40u : 0xC0u, 8);
  w.put(level, 8);
  w.ue(0);                          // seq_parameter_set_id
  w.ue(kLog2MaxFrameNum - 4u);      // log2_max_frame_num_minus4
  w.ue(2);                          // pic_order_cnt_type
  w.ue(1);                          // max_num_ref_frames
  w.put(0, 1);                      // gaps_in_frame_num_value_allowed_flag
  w.ue(c.width_mbs() - 1u);
  w.ue(c.height_mbs() - 1u);        // pic_height_in_map_units_minus1 (frames only)
  w.put(1, 1);                      // frame_mbs_only_flag
  w.put(1, 1);                      // direct_8x8_inference_flag
  const uint32_t crop_right = (c.width_mbs() * 16u - c.width) / 2u, crop_bottom = (c.height_mbs() * 16u - c.height) / 2u;
  const bool crop = crop_right != 0 || crop_bottom != 0;
  w.put(crop ? 1u : 0u, 1);         // frame_cropping_flag (4:2:0: units of two samples)
  if (crop) {
    w.ue(0);
    w.ue(crop_right);
    w.ue(0);
    w.ue(crop_bottom);
  }
  const bool vui = c.fps_numerator != 0;
  w.put(vui ? 1u : 0u, 1);
  if (vui) {
    // E.1.1: only the timing information (a frame is two field ticks).
    w.put(0, 1);   // aspect_ratio_info_present_flag
    w.put(0, 1);   // overscan_info_present_flag
    w.put(0, 1);   // video_signal_type_present_flag
    w.put(0, 1);   // chroma_loc_info_present_flag
    w.put(1, 1);   // timing_info_present_flag
    if (c.fps_numerator > UINT32_MAX / 2u) [[unlikely]] return false;
    w.put(c.fps_denominator, 32);
    w.put(2u * c.fps_numerator, 32);
    w.put(1, 1);   // fixed_frame_rate_flag
    w.put(0, 1);   // nal_hrd_parameters_present_flag
    w.put(0, 1);   // vcl_hrd_parameters_present_flag
    w.put(0, 1);   // pic_struct_present_flag
    w.put(0, 1);   // bitstream_restriction_flag
  }
  w.trailing();
  return finish(w, w.bits(), out);
}

bool avc_write_pps(const AvcStreamConfig& c, AvcHeaderNal* out) {
  if (!avc_stream_config_valid(c)) [[unlikely]] return false;
  BitWriter w(out->bytes.allocator());
  start_nal(w, 3, kNalPps);
  w.ue(0);                    // pic_parameter_set_id
  w.ue(0);                    // seq_parameter_set_id
  w.put(c.cabac ? 1u : 0u, 1);   // entropy_coding_mode_flag
  w.put(0, 1);                // bottom_field_pic_order_in_frame_present_flag
  w.ue(0);                    // num_slice_groups_minus1
  w.ue(0);                    // num_ref_idx_l0_default_active_minus1
  w.ue(0);                    // num_ref_idx_l1_default_active_minus1
  w.put(0, 1);                // weighted_pred_flag
  w.put(0, 2);                // weighted_bipred_idc
  w.se(0);                    // pic_init_qp_minus26
  w.se(0);                    // pic_init_qs_minus26
  w.se(0);                    // chroma_qp_index_offset
  w.put(1, 1);                // deblocking_filter_control_present_flag
  w.put(0, 1);                // constrained_intra_pred_flag
  w.put(0, 1);                // redundant_pic_cnt_present_flag
  w.trailing();
  return finish(w, w.bits(), out);
}

bool avc_write_slice_header(const AvcStreamConfig& c, const AvcSliceHeaderInfo& s, AvcHeaderNal* out) {
  const bool ok = avc_stream_config_valid(c) && s.first_mb < c.width_mbs() * c.height_mbs() && s.qp <= 51u &&
                  s.disable_deblocking_filter_idc <= 2u && s.idr_pic_id <= 0xFFFFu && s.slice_alpha_c0_offset_div2 >= -6 &&
                  s.slice_alpha_c0_offset_div2 <= 6 && s.slice_beta_offset_div2 >= -6 && s.slice_beta_offset_div2 <= 6;
  if (!ok) [[unlikely]] return false;
  BitWriter w(out->bytes.allocator());
  start_nal(w, 3, s.idr ? kNalIdr : kNalSlice);
  w.ue(s.first_mb);
  w.ue(7);                               // slice_type: I, every slice of the picture
  w.ue(0);                               // pic_parameter_set_id
  w.put(s.idr ? 0u : s.frame_num & ((1u << kLog2MaxFrameNum) - 1u), kLog2MaxFrameNum);   // an IDR picture has frame_num 0
  if (s.idr) w.ue(s.idr_pic_id);
  // pic_order_cnt_type 2: no order-count syntax. dec_ref_pic_marking() (nal_ref_idc 3):
  if (s.idr) {
    w.put(0, 1);                         // no_output_of_prior_pics_flag
    w.put(0, 1);                         // long_term_reference_flag
  } else {
    w.put(0, 1);                         // adaptive_ref_pic_marking_mode_flag
  }
  w.se(static_cast<int>(s.qp) - 26);     // slice_qp_delta (pic_init_qp 26)
  w.ue(s.disable_deblocking_filter_idc);
  if (s.disable_deblocking_filter_idc != 1) {
    w.se(s.slice_alpha_c0_offset_div2);
    w.se(s.slice_beta_offset_div2);
  }
  if (c.cabac) w.align_with_ones();      // cabac_alignment_one_bit
  const uint64_t bits = w.bits();
  w.align_with_zeros();
  return finish(w, bits, out);
}

bool avc_escape(ConstByteView nal, ByteBuffer* out) {
  uint32_t zeros = 0;
  for (uint8_t byte : nal) {
    if (zeros >= 2 && byte <= 3u) {
      if (!out->put8(3)) [[unlikely]] return false;
      zeros = 0;
    }
    if (!out->put8(byte)) [[unlikely]] return false;
    zeros = byte == 0 ? zeros + 1u : 0u;
  }
  // 7.4.1: an RBSP that ends in a zero byte (cabac_zero_word) is followed by 0x03.
  if (nal.size() != 0 && nal[nal.size() - 1] == 0 && !out->put8(3)) [[unlikely]] return false;
  return true;
}

}  // namespace hardware::intel_gen6
