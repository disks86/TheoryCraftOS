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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvenc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvencFields.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvencHevc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::nv_tegra {

namespace {

namespace M = nvenc_method;
namespace F = nvenc_field;
namespace L = nvenc_layout;

constexpr uint64_t kPersistentStateBytes = 256;   // nvenc_persistent_state_s
static_assert(L::nvenc_persistent_state_s::kSize == kPersistentStateBytes);
constexpr uint32_t kStatusBufferBytes = 256;
static_assert(L::nvenc_pic_stat_s::kSize <= kStatusBufferBytes);

// The session's surfaces and buffers.
constexpr uint32_t kInputSlot = 0, kReconSlot = 1;                  // reconstructions in slots 1 and 2
constexpr uint32_t kBitstreamBuffer = 0, kHistoryBuffer = 1, kRcBuffer = 2;

uint64_t round_up(uint64_t value, uint64_t step) { return (value + step - 1) / step * step; }

// --- ITU-T H.264 Table A-1 (levels 1b and the bit rates aside): MaxMBPS, MaxFS, MaxVmvR.
struct Level {
  uint8_t idc;
  uint32_t max_mbps, max_fs, vertical_range;
};
constexpr Level kLevels[] = {
    {10, 1485, 99, 64},        {11, 3000, 396, 128},       {12, 6000, 396, 128},       {13, 11880, 396, 128},     {20, 11880, 396, 128},
    {21, 19800, 792, 256},     {22, 20250, 1620, 256},     {30, 40500, 1620, 256},     {31, 108000, 3600, 512},   {32, 216000, 5120, 512},
    {40, 245760, 8192, 512},   {41, 245760, 8192, 512},    {42, 522240, 8704, 512},    {50, 589824, 22080, 512},  {51, 983040, 36864, 512},
    {52, 2073600, 36864, 512}, {60, 4177920, 139264, 8192}, {61, 8355840, 139264, 8192}, {62, 16711680, 139264, 8192},
};

// --- the parameter sets: bits MSB first into a small RBSP, then the NAL unit with emulation prevention.
class RbspWriter {
 public:
  void bit(uint32_t value) {
    if (bits_ >= kBytes * 8) [[unlikely]] {
      overflow_ = true;
      return;
    }
    if (value & 1u) data_[bits_ / 8] = static_cast<uint8_t>(data_[bits_ / 8] | (0x80u >> (bits_ % 8)));
    ++bits_;
  }
  void put(uint32_t value, uint32_t count) {
    for (uint32_t i = count; i > 0; --i) bit(value >> (i - 1));
  }
  void ue(uint32_t value) {
    const uint64_t x = uint64_t{value} + 1;
    const uint32_t length = 63u - static_cast<uint32_t>(__builtin_clzll(x));   // (x >= 1)
    put(0, length);
    for (uint32_t i = length + 1; i > 0; --i) bit(static_cast<uint32_t>(x >> (i - 1)));
  }
  void se(int32_t value) { ue(value > 0 ? static_cast<uint32_t>(2 * value - 1) : static_cast<uint32_t>(-2 * value)); }
  void trailing() {
    bit(1);
    while (bits_ % 8 != 0 && !overflow_) bit(0);
  }
  bool ok() const { return !overflow_; }
  ConstByteView bytes() const { return ConstByteView(data_, (bits_ + 7) / 8); }

 private:
  static constexpr uint32_t kBytes = 96;
  uint8_t data_[kBytes] = {};
  uint32_t bits_ = 0;
  bool overflow_ = false;
};

// A NAL unit (four-byte start code, the header byte, the RBSP with emulation prevention bytes) at `*at` in `out`. False when it does not fit.
bool put_nal(uint8_t header, const RbspWriter& rbsp, ByteView out, uint32_t* at) {
  if (!rbsp.ok()) [[unlikely]] return false;
  uint32_t n = *at;
  auto put = [&](uint8_t byte) {
    if (n >= out.size()) return false;
    out[n++] = byte;
    return true;
  };
  bool ok = put(0) && put(0) && put(0) && put(1) && put(header);
  uint32_t zeros = 0;
  for (uint8_t byte : rbsp.bytes()) {
    if (zeros >= 2 && byte <= 3) {   // 7.4.1: 00 00 followed by 00..03 gets an emulation_prevention_three_byte
      ok &= put(3);
      zeros = 0;
    }
    ok &= put(byte);
    zeros = byte == 0 ? zeros + 1 : 0;
  }
  if (!ok) [[unlikely]] return false;
  *at = n;
  return true;
}

using Writer = NvencFieldWriter;

void surface_config(Writer w, const NvTegraNvencH264Picture& p, bool* ok) {
  namespace C = L::nvenc_h264_surface_cfg_s;
  w.put(C::frame_width_minus1, p.sequence.mb_width * 16 - 1);
  w.put(C::frame_height_minus1, p.sequence.mb_height * 16 - 1);
  w.put(C::sfc_pitch, p.surface.pitch);
  w.put(C::sfc_pitch_chroma, p.surface.pitch);
  w.put(C::sfc_trans_mode, 0);
  w.put(C::luma_top_frm_offset, 0);         // (each plane has its own method)
  w.put(C::luma_bot_offset, 0);
  w.put(C::chroma_top_frm_offset, 0);
  w.put(C::chroma_bot_offset, 0);
  w.put(C::block_height, 0);
  w.put(C::tiled_16x16, 0);
  w.put(C::memory_mode, 0);                 // pitch linear (status file, "NVENC H.264 details")
  w.put(C::nv21_enable, 0);                 // U before V
  w.put(C::input_bl_mode, 0);
  *ok &= w.ok;
}

uint32_t qp_for(uint32_t quality) {
  const uint32_t q = quality < 1 ? 1 : quality > 100 ? 100 : quality;
  return 51 - (q * 41 + 50) / 100;
}

// Repeats the last sample (or, for interleaved chroma, the last pair) of the first `width` bytes of `row` to its end.
void pad_row(ByteView row, uint32_t width, uint32_t unit) {
  for (uint32_t x = width; x + unit <= row.size(); x += unit) {
    for (uint32_t k = 0; k < unit; ++k) row[x + k] = row[width - unit + k];
  }
}

// Copies `width` samples of `source` into `row`, then pads it.
void padded_row(ConstByteView source, uint32_t width, uint32_t unit, ByteView row) {
  (void)row.first(width).copy_from(source.first(width));
  pad_row(row, width, unit);
}

// A plane of a frame as a view: `rows` rows of `width` bytes at `stride`; empty when the frame does not give it.
ConstByteView frame_plane(const VideoFrame& frame, uint32_t index, uint32_t width, uint32_t rows) {
  if (frame.plane[index] == nullptr || frame.stride[index] < width || rows == 0) [[unlikely]] return ConstByteView();
  return ConstByteView(frame.plane[index], uint64_t{frame.stride[index]} * (rows - 1) + width);
}

}  // namespace

// --- levels and parameter sets

uint8_t nvenc_h264_level(uint32_t mb_width, uint32_t mb_height, uint32_t fps_numerator, uint32_t fps_denominator) {
  if (mb_width == 0 || mb_height == 0 || fps_numerator == 0 || fps_denominator == 0) [[unlikely]] return 0;
  const uint64_t frame = uint64_t{mb_width} * mb_height;
  for (const Level& level : kLevels) {
    const bool fits = frame <= level.max_fs && uint64_t{mb_width} * mb_width <= 8ull * level.max_fs &&
                      uint64_t{mb_height} * mb_height <= 8ull * level.max_fs && frame * fps_numerator <= uint64_t{level.max_mbps} * fps_denominator;
    if (fits) return level.idc;
  }
  return 0;
}

uint32_t nvenc_h264_vertical_range(uint8_t level_idc) {
  for (const Level& level : kLevels) {
    if (level.idc == level_idc) return level.vertical_range;
  }
  return 0;
}

uint32_t nvenc_h264_headers(const NvTegraNvencSequence& q, ByteView out) {
  if (q.mb_width == 0 || q.mb_height == 0 || q.width == 0 || q.height == 0 || q.width > q.mb_width * 16 || q.height > q.mb_height * 16 ||
      q.mb_width * 16 - q.width >= 16 || q.mb_height * 16 - q.height >= 16 || (q.width & 1) || (q.height & 1) || q.level_idc == 0 ||
      q.fps_numerator == 0 || q.fps_denominator == 0 || q.fps_numerator > 0x7FFFFFFFu) [[unlikely]] {
    return 0;
  }
  RbspWriter sps;
  sps.put(100, 8);         // profile_idc: High
  sps.put(0, 8);           // constraint_set0..5_flag, reserved_zero_2bits
  sps.put(q.level_idc, 8);
  sps.ue(0);               // seq_parameter_set_id
  sps.ue(1);               // chroma_format_idc: 4:2:0
  sps.ue(0);               // bit_depth_luma_minus8
  sps.ue(0);               // bit_depth_chroma_minus8
  sps.bit(0);              // qpprime_y_zero_transform_bypass_flag
  sps.bit(0);              // seq_scaling_matrix_present_flag
  sps.ue(kNvencLog2MaxFrameNum - 4);
  sps.ue(2);               // pic_order_cnt_type
  sps.ue(1);               // max_num_ref_frames
  sps.bit(0);              // gaps_in_frame_num_value_allowed_flag
  sps.ue(q.mb_width - 1);
  sps.ue(q.mb_height - 1);
  sps.bit(1);              // frame_mbs_only_flag
  sps.bit(1);              // direct_8x8_inference_flag
  const uint32_t crop_right = (q.mb_width * 16 - q.width) / 2, crop_bottom = (q.mb_height * 16 - q.height) / 2;   // CropUnitX = CropUnitY = 2
  const bool crop = crop_right != 0 || crop_bottom != 0;
  sps.bit(crop ? 1 : 0);
  if (crop) {
    sps.ue(0);
    sps.ue(crop_right);
    sps.ue(0);
    sps.ue(crop_bottom);
  }
  sps.bit(1);              // vui_parameters_present_flag (E.1.1)
  sps.bit(0);              // aspect_ratio_info_present_flag
  sps.bit(0);              // overscan_info_present_flag
  sps.bit(1);              // video_signal_type_present_flag
  sps.put(5, 3);           // video_format: unspecified
  sps.bit(q.full_range ? 1 : 0);
  sps.bit(1);              // colour_description_present_flag
  sps.put(6, 8);           // colour_primaries, transfer_characteristics, matrix_coefficients: BT.601 (SMPTE 170M)
  sps.put(6, 8);
  sps.put(6, 8);
  sps.bit(0);              // chroma_loc_info_present_flag
  sps.bit(1);              // timing_info_present_flag
  sps.put(q.fps_denominator, 32);       // num_units_in_tick
  sps.put(q.fps_numerator * 2, 32);     // time_scale (two ticks a frame)
  sps.bit(1);              // fixed_frame_rate_flag
  sps.bit(0);              // nal_hrd_parameters_present_flag
  sps.bit(0);              // vcl_hrd_parameters_present_flag
  sps.bit(0);              // pic_struct_present_flag
  sps.bit(1);              // bitstream_restriction_flag
  sps.bit(1);              // motion_vectors_over_pic_boundaries_flag
  sps.ue(2);               // max_bytes_per_pic_denom (the default)
  sps.ue(1);               // max_bits_per_mb_denom (the default)
  sps.ue(15);              // log2_max_mv_length_horizontal, _vertical (the defaults)
  sps.ue(15);
  sps.ue(0);               // max_num_reorder_frames: no B pictures
  sps.ue(1);               // max_dec_frame_buffering
  sps.trailing();

  RbspWriter pps;
  pps.ue(0);               // pic_parameter_set_id
  pps.ue(0);               // seq_parameter_set_id
  pps.bit(1);              // entropy_coding_mode_flag: CABAC
  pps.bit(0);              // bottom_field_pic_order_in_frame_present_flag
  pps.ue(0);               // num_slice_groups_minus1
  pps.ue(0);               // num_ref_idx_l0_default_active_minus1
  pps.ue(0);               // num_ref_idx_l1_default_active_minus1
  pps.bit(0);              // weighted_pred_flag
  pps.put(0, 2);           // weighted_bipred_idc
  pps.se(0);               // pic_init_qp_minus26
  pps.se(0);               // pic_init_qs_minus26
  pps.se(0);               // chroma_qp_index_offset
  pps.bit(1);              // deblocking_filter_control_present_flag
  pps.bit(0);              // constrained_intra_pred_flag
  pps.bit(0);              // redundant_pic_cnt_present_flag
  pps.bit(1);              // transform_8x8_mode_flag
  pps.bit(0);              // pic_scaling_matrix_present_flag
  pps.se(0);               // second_chroma_qp_index_offset
  pps.trailing();

  uint32_t at = 0;
  if (!put_nal(0x67, sps, out, &at) || !put_nal(0x68, pps, out, &at)) [[unlikely]] return 0;
  return at;
}

// --- the picture setup

uint32_t nvenc_control_params() {
  return F::kSetControlParamsCodecTypeH264 << F::kSetControlParamsCodecTypeShift | F::kSetControlParamsRcmodeConstqp << F::kSetControlParamsRcmodeShift;
}

bool nvenc_h264_picture_setup(const NvTegraNvencH264Picture& p, ByteView out) {
  namespace S = L::nvenc_h264_drv_pic_setup_s;
  if (out.size() < kNvencSetupBytes || p.sequence.mb_width == 0 || p.sequence.mb_height == 0 || p.sequence.mb_width > kNvencMaxMbWidth ||
      p.sequence.mb_height > kNvencMaxMbHeight || p.qp_i > 51 || p.qp_p > 51) [[unlikely]] {
    return false;
  }
  const uint32_t vertical = nvenc_h264_vertical_range(p.sequence.level_idc);
  if (vertical == 0) [[unlikely]] return false;
  out.first(kNvencSetupBytes).fill(0);
  Writer w{out.first(kNvencSetupBytes)};
  const bool inter = p.type == NvTegraNvencPictureType::P;
  const uint8_t qp = inter ? p.qp_p : p.qp_i;
  const uint32_t mbs = p.sequence.mb_width * p.sequence.mb_height;

  w.put(S::magic, p.magic);
  bool ok = true;
  surface_config(w.sub(S::refpic_cfg), p, &ok);
  surface_config(w.sub(S::input_cfg), p, &ok);
  surface_config(w.sub(S::outputpic_cfg), p, &ok);
  {
    namespace Q = L::nvenc_h264_sps_data_s;
    Writer s = w.sub(S::sps_data);
    s.put(Q::profile_idc, 100);
    s.put(Q::level_idc, p.sequence.level_idc);
    s.put(Q::chroma_format_idc, 1);
    s.put(Q::pic_order_cnt_type, 2);
    s.put(Q::log2_max_frame_num_minus4, kNvencLog2MaxFrameNum - 4);
    s.put(Q::log2_max_pic_order_cnt_lsb_minus4, 0);
    s.put(Q::frame_mbs_only, 1);
    ok &= s.ok;
  }
  {
    namespace Q = L::nvenc_h264_pps_data_s;
    Writer s = w.sub(S::pps_data);
    s.put(Q::pic_param_set_id, 0);
    s.put(Q::entropy_coding_mode_flag, 1);
    s.put(Q::num_ref_idx_l0_active_minus1, 0);
    s.put(Q::num_ref_idx_l1_active_minus1, 0);
    s.put(Q::weighted_bipred_idc, 0);
    s.put_signed(Q::pic_init_qp_minus26, 0);
    s.put_signed(Q::chroma_qp_index_offset, 0);
    s.put_signed(Q::second_chroma_qp_index_offset, 0);
    s.put(Q::constrained_intra_pred_flag, 0);
    s.put(Q::deblocking_filter_control_present_flag, 1);
    s.put(Q::transform_8x8_mode_flag, 1);
    s.put(Q::pic_order_present_flag, 0);
    s.put(Q::weighted_pred_flag, 0);
    ok &= s.ok;
  }
  {
    // CONSTQP: the QP, minimum and maximum per picture type in P, B, I order (as rhopbi names them; status file, "NVENC H.264 details").
    namespace R = L::nvenc_h264_rc_s;
    Writer r = w.sub(S::rate_control);
    const uint8_t qps[3] = {p.qp_p, p.qp_p, p.qp_i}, low[3] = {0, 0, 0}, high[3] = {51, 51, 51};
    r.ok &= video_put_bytes(r.s, R::QP, ConstByteView(qps, 3));
    r.ok &= video_put_bytes(r.s, R::minQP, ConstByteView(low, 3));
    r.ok &= video_put_bytes(r.s, R::maxQP, ConstByteView(high, 3));
    const uint64_t fps = (uint64_t{p.sequence.fps_numerator} + p.sequence.fps_denominator / 2) / p.sequence.fps_denominator;
    r.put(R::framerate, static_cast<uint32_t>(fps == 0 ? 1 : fps > 0x7FFFFFFF ? 0x7FFFFFFF : fps));
    r.put(R::gop_length, p.gop_length);
    r.put(R::session_max_qp, 51);
    ok &= r.ok;
  }
  {
    namespace C = L::nvenc_h264_pic_control_s;
    Writer c = w.sub(S::pic_control);
    c.fill(C::l0, 0xFF);   // (-1: no entry)
    c.fill(C::l1, 0xFF);
    if (inter) {
      ByteView l0;
      if (c.s.try_subview(C::l0.offset, 1, &l0)) l0[0] = 0;   // list 0 entry 0: SET_IN_REF_PIC0
    }
    c.put(C::frame_num, p.frame_num);
    c.put(C::pic_order_cnt_lsb, 0);
    c.put(C::idr_pic_id, p.idr_pic_id);
    c.put(C::num_forced_slices_minus1, 0);
    c.put(C::num_me_controls_minus1, 0);
    c.put(C::num_md_controls_minus1, 0);
    c.put(C::num_q_controls_minus1, 0);
    c.put(C::slice_control_offset, kNvencSliceControlOffset);
    c.put(C::me_control_offset, kNvencMeControlOffset);
    c.put(C::md_control_offset, kNvencMdControlOffset);
    c.put(C::q_control_offset, kNvencQuantControlOffset);
    c.put(C::hist_buf_size, p.history_bytes);
    c.put(C::bitstream_buf_size, p.bitstream_bytes);
    c.put(C::bitstream_start_pos, p.bitstream_start);
    c.put(C::pic_struct, 0);   // frame
    c.put(C::pic_type, static_cast<uint32_t>(p.type));
    c.put(C::ref_pic_flag, 1);
    c.put(C::slice_mode, 0);
    c.put(C::base_view, 1);
    c.put(C::codec, 0);
    c.put(C::e4byteStartCode, 1);
    c.put(C::bit_depth_minus_8, 0);
    ok &= c.ok;
  }
  w.put(S::gpTimer_timeout_val, 0);   // (GPTIMER_ON is not sent)
  ok &= w.ok;

  Writer slice{out.subview(kNvencSliceControlOffset, L::nvenc_h264_slice_control_s::kSize)};
  {
    namespace C = L::nvenc_h264_slice_control_s;
    slice.put(C::num_mb, mbs);
    slice.put(C::qp_avr, qp);
    slice.put_signed(C::slice_alpha_c0_offset_div2, 0);
    slice.put_signed(C::slice_beta_offset_div2, 0);
    slice.put(C::qp_slice_min, 0);
    slice.put(C::qp_slice_max, 51);
    slice.put(C::force_intra, inter ? 0 : 1);
    slice.put(C::disable_deblocking_filter_idc, 0);
    slice.put(C::cabac_init_idc, 0);
    slice.put(C::disable_slice_header, 0);
    slice.put(C::num_ref_idx_active_override_flag, inter ? 1 : 0);
    slice.put(C::num_ref_idx_l0_active_minus1, 0);
    slice.put(C::num_ref_idx_l1_active_minus1, 0);
    slice.put(C::me_control_idx, 0);
    slice.put(C::md_control_idx, 0);
    slice.put(C::q_control_idx, 0);
    // ref_pic_cmd_cfg: no reordering, no memory management operations (the sliding window keeps the one reference frame).
    ok &= slice.ok;
  }
  Writer me{out.subview(kNvencMeControlOffset, L::nvenc_h264_me_control_s::kSize)};
  {
    // The vectors within the level's limits (Table A-1: horizontal [-2048, 2047.75], vertical MaxVmvR).
    namespace C = L::nvenc_h264_me_limit_mv_s;
    Writer limit = me.sub(L::nvenc_h264_me_control_s::limit_mv);
    limit.put(C::mv_limit_enable, 1);
    limit.put_signed(C::left_mvx_int, -2048);
    limit.put(C::left_mvx_frac, 0);
    limit.put_signed(C::right_mvx_int, 2047);
    limit.put(C::right_mvx_frac, 3);
    limit.put_signed(C::top_mvy_int, -static_cast<int32_t>(vertical < 512 ? vertical : 512));
    limit.put(C::top_mvy_frac, 0);
    limit.put_signed(C::bottom_mvy_int, static_cast<int32_t>(vertical < 512 ? vertical : 512) - 1);
    limit.put(C::bottom_mvy_frac, 3);
    ok &= limit.ok && me.ok;
  }
  Writer md{out.subview(kNvencMdControlOffset, L::nvenc_h264_md_control_s::kSize)};
  {
    namespace C = L::nvenc_h264_md_control_s;
    md.put(C::intra_luma4x4_mode_enable, 0x1FF);     // all nine modes
    md.put(C::intra_luma8x8_mode_enable, 0x1FF);
    md.put(C::intra_luma16x16_mode_enable, 0xF);     // all four
    md.put(C::intra_chroma_mode_enable, 0xF);
    md.put(C::l0_part_16x16_enable, 1);
    md.put(C::l0_part_16x8_enable, 1);
    md.put(C::l0_part_8x16_enable, 1);
    md.put(C::l0_part_8x8_enable, 1);
    md.put(C::l0_part_8x4_enable, 1);
    md.put(C::l0_part_4x8_enable, 1);
    md.put(C::l0_part_4x4_enable, 1);
    md.put(C::pskip_enable, inter ? 1 : 0);
    md.put(C::bskip_enable, 0);
    ok &= md.ok;
  }
  // The quantiser control stays zero (no dead-zone tables, no saturation).
  return ok;
}

// --- the status

bool NvTegraNvencStatus::magic_mismatch() const {
  const uint32_t word = ucode_error_status << 2 | error_status;
  return ucode_error_status == nvenc_error::kEMagicNumberMismatch || word == 0x30000004u;   // (ENC_ERROR_H264_BAD_MAGIC)
}

Optional<NvTegraNvencStatus> nvenc_read_status(ConstByteView status) {
  namespace S = L::nvenc_pic_stat_s;
  if (status.size() < S::kSize) [[unlikely]] return Optional<NvTegraNvencStatus>();
  NvTegraNvencStatus s;
  bool ok = true;
  auto get = [&](const NvTegraVideoField& field) {
    const Optional<uint32_t> v = video_get(status, field);
    ok &= v.has_value();
    return v.has_value() ? *v : 0u;
  };
  s.picture_index = get(S::picture_index);
  s.error_status = get(S::error_status);
  s.ucode_error_status = get(S::ucode_error_status);
  s.total_bit_count = get(S::total_bit_count);
  s.pic_type = get(S::pic_type);
  s.num_slices = get(S::num_slices);
  s.avg_qp = get(S::avgQP);
  s.cycle_count = get(S::cycle_count);
  s.bitstream_start_pos = get(S::bitstream_start_pos);
  s.last_valid_byte_offset = get(S::last_valid_byte_offset);
  s.intra_mb_count = get(S::intra_mb_count);
  s.inter_mb_count = get(S::inter_mb_count);
  if (!ok) [[unlikely]] return Optional<NvTegraNvencStatus>();
  return s;
}

const char* nvenc_error_name(uint32_t value) {
  for (const NvTegraNvencErrorName& e : kNvencDriverErrors) {
    if (e.value == value) return e.name;
  }
  for (const NvTegraNvencErrorName& e : kNvencClassErrors) {
    if (e.value == value) return e.name;
  }
  return nullptr;
}

Optional<NvTegraNvencOutput> nvenc_output(const NvTegraNvencStatus& status, uint32_t expected_start, ConstByteView buffer) {
  const uint32_t bytes = status.total_bit_count / 8;
  if ((status.total_bit_count & 7) != 0 || status.bitstream_start_pos != expected_start || status.num_slices == 0 || bytes < 5 ||
      uint64_t{expected_start} + bytes > buffer.size() || status.last_valid_byte_offset != expected_start + bytes - 1) [[unlikely]] {
    return Optional<NvTegraNvencOutput>();
  }
  const ConstByteView start = buffer.subview(expected_start, 4);
  if (start[0] != 0 || start[1] != 0 || start[2] != 0 || start[3] != 1) [[unlikely]] return Optional<NvTegraNvencOutput>();
  NvTegraNvencOutput out;
  out.offset = expected_start;
  out.bytes = bytes;
  return out;
}

// --- the interface revision

Optional<uint32_t> NvTegraNvencRevision::settle(IProber& prober) {
  kernel::ScopedMutex guard(mutex_);
  if (known_) return kNvencMagics[index_].value;
  if (refused_) return Optional<uint32_t>();
  for (uint32_t i = 0; i < kNvencMagicCount; ++i) {
    const Probe result = prober.probe(kNvencMagics[i].value);
    if (result == Probe::Failed) [[unlikely]] return Optional<uint32_t>();   // nothing learnt: asked again next time
    if (result == Probe::Accepted) {
      known_ = true;
      index_ = i;
      return kNvencMagics[i].value;
    }
  }
  refused_ = true;
  return Optional<uint32_t>();
}

bool NvTegraNvencRevision::known() {
  kernel::ScopedMutex guard(mutex_);
  return known_;
}

bool NvTegraNvencRevision::refused_all() {
  kernel::ScopedMutex guard(mutex_);
  return refused_;
}

const char* NvTegraNvencRevision::name() {
  kernel::ScopedMutex guard(mutex_);
  return known_ ? kNvencMagics[index_].name : "";
}

// --- the encoder

NvTegraNvencH264Encoder::NvTegraNvencH264Encoder(allocators::IAllocator& allocator, SharedPointer<NvTegraNvdecLink> link,
                                                 SharedPointer<NvTegraNvencRevision> revision, const EncoderConfig& config)
    : config_(config),
      revision_(util::move(revision)),
      session_(util::move(link)),
      nv12_(allocator),
      packet_(allocator),
      cpu_(allocator),
      cpu_out_(allocator),
      cpu_slices_(allocator),
      planes_(allocator) {}

bool NvTegraNvencH264Encoder::prepare() {
  error_ = Error::Config;
  const EncoderConfig& c = config_;
  if (prepared_ || !revision_ || c.codec != VideoCodec::H264 ||
      (c.input != PixelFormat::Bgra8888 && c.input != PixelFormat::I420 && c.input != PixelFormat::Nv12) || c.width < 2 || c.height < 2 ||
      (c.width & 1) || (c.height & 1) || c.width > kNvencMaxMbWidth * 16 || c.height > kNvencMaxMbHeight * 16 || c.fps_numerator == 0 ||
      c.fps_denominator == 0 || c.fps_numerator > 0x7FFFFFFFu) [[unlikely]] {
    return false;
  }
  sequence_.width = c.width;
  sequence_.height = c.height;
  sequence_.mb_width = (c.width + 15) / 16;
  sequence_.mb_height = (c.height + 15) / 16;
  sequence_.fps_numerator = c.fps_numerator;
  sequence_.fps_denominator = c.fps_denominator;
  sequence_.level_idc = nvenc_h264_level(sequence_.mb_width, sequence_.mb_height, c.fps_numerator, c.fps_denominator);
  if (sequence_.level_idc == 0) [[unlikely]] return false;
  const Optional<NvTegraNvdecSurface> layout = nvdec_surface(sequence_.mb_width, sequence_.mb_height);
  if (!layout) [[unlikely]] return false;
  layout_ = *layout;
  qp_i_ = static_cast<uint8_t>(qp_for(c.quality));
  qp_p_ = static_cast<uint8_t>(qp_i_ + 2 > 51 ? 51 : qp_i_ + 2);
  interval_ = c.keyframe_interval == 0 ? 1 : c.keyframe_interval;

  error_ = Error::Session;
  session_error_ = session_.open();
  if (session_error_ != NvTegraNvdecSession::Error::None) [[unlikely]] return false;
  {
    NvTegraNvdecSession::Use use(session_);
    if (!use.ok()) [[unlikely]] {
      session_error_ = NvTegraNvdecSession::Error::Closed;
      return false;
    }
    session_error_ = session_.set_layout(layout_);
    if (session_error_ != NvTegraNvdecSession::Error::None) [[unlikely]] return false;
    error_ = Error::Memory;
    if (!buffers()) [[unlikely]] return false;
  }
  const uint64_t plane = uint64_t{sequence_.mb_width} * 16 * sequence_.mb_height * 16;
  planes_.clear();
  if (!planes_.put_zeros(plane * 3 / 2 * 3)) [[unlikely]] return false;   // source, reconstruction, reference
  const Optional<uint32_t> magic = revision_->settle(*this);
  if (!magic) [[unlikely]] {
    error_ = revision_->refused_all() ? Error::NoRevision : Error::NoProbe;
    session_.close();
    return false;
  }
  magic_ = *magic;
  error_ = Error::None;
  prepared_ = true;
  return true;
}

bool NvTegraNvencH264Encoder::buffers() {
  const uint64_t mbs = uint64_t{sequence_.mb_width} * sequence_.mb_height;
  const uint64_t bitstream = round_up(mbs * kNvencBitstreamBytesPerMb + kNvencHeaderRoom, kNvdecAlignment);
  return session_.surface(kInputSlot) != nullptr && session_.surface(kReconSlot) != nullptr && session_.surface(kReconSlot + 1) != nullptr &&
         session_.buffer(kBitstreamBuffer, bitstream) != nullptr && session_.buffer(kHistoryBuffer, round_up(mbs * kNvencHistoryBytesPerMb, kNvdecAlignment)) != nullptr &&
         session_.buffer(kRcBuffer, kPersistentStateBytes) != nullptr;
}

uint32_t nvenc_qp_for_quality(uint32_t quality) { return qp_for(quality); }

bool nvenc_fill_surface(const VideoFrame& frame, uint32_t w, uint32_t h, uint32_t coded_w, uint32_t rows, const NvTegraNvdecSurface& layout,
                        VideoFrameBuffer& converted_frame, ByteView surface, bool* full_range) {
  const VideoFrame* source = &frame;
  VideoFrame converted;
  if (frame.format.pixel_format == PixelFormat::Bgra8888) {
    if (!converted_frame.allocate(VideoFormat{frame.format.width, frame.format.height, PixelFormat::Nv12}) || !convert_frame(frame, converted_frame)) [[unlikely]] {
      return false;
    }
    converted = converted_frame.frame(frame.pts_us, true);
    source = &converted;
  }
  const uint32_t cw = w / 2, ch = h / 2;
  if (w == 0 || h == 0 || coded_w < w || rows < h || coded_w > layout.pitch || rows > layout.rows || (rows & 1)) [[unlikely]] return false;
  const ConstByteView y = frame_plane(*source, 0, w, h);
  if (y.empty() || surface.size() < layout.bytes) [[unlikely]] return false;
  for (uint32_t r = 0; r < rows; ++r) {
    const uint32_t from = r < h ? r : h - 1;
    padded_row(y.subview(uint64_t{from} * source->stride[0]), w, 1, surface.subview(uint64_t{r} * layout.pitch, coded_w));
  }
  const ByteView chroma = surface.subview(layout.chroma_offset);
  if (source->format.pixel_format == PixelFormat::Nv12) {
    const ConstByteView uv = frame_plane(*source, 1, w, ch);
    if (uv.empty()) [[unlikely]] return false;
    for (uint32_t r = 0; r < rows / 2; ++r) {
      const uint32_t from = r < ch ? r : ch - 1;
      padded_row(uv.subview(uint64_t{from} * source->stride[1]), w, 2, chroma.subview(uint64_t{r} * layout.pitch, coded_w));
    }
  } else {
    const ConstByteView u = frame_plane(*source, 1, cw, ch), v = frame_plane(*source, 2, cw, ch);
    if (u.empty() || v.empty()) [[unlikely]] return false;
    for (uint32_t r = 0; r < rows / 2; ++r) {
      const uint32_t from = r < ch ? r : ch - 1;
      const ConstByteView ur = u.subview(uint64_t{from} * source->stride[1], cw), vr = v.subview(uint64_t{from} * source->stride[2], cw);
      ByteView row = chroma.subview(uint64_t{r} * layout.pitch, coded_w);
      for (uint32_t x = 0; x < cw; ++x) {
        row[2 * x] = ur[x];
        row[2 * x + 1] = vr[x];
      }
      pad_row(row, w, 2);
    }
  }
  // The YUV formats say their range; a converted Bgra8888 picture is full range (ColorConvert.hpp).
  *full_range = frame.format.pixel_format == PixelFormat::Bgra8888 || !frame.limited_range;
  return true;
}

bool NvTegraNvencH264Encoder::fill_input(const VideoFrame& frame) {
  NvTegraBuffer* input = session_.surface(kInputSlot);
  if (input == nullptr) [[unlikely]] return false;
  return nvenc_fill_surface(frame, sequence_.width, sequence_.height, sequence_.mb_width * 16, sequence_.mb_height * 16, layout_, nv12_, input->view(),
                            &sequence_.full_range);
}

void NvTegraNvencH264Encoder::fill_grey() {
  NvTegraBuffer* input = session_.surface(kInputSlot);
  if (input != nullptr) input->view().fill(0x80);
}

NvTegraNvencH264Encoder::EngineResult NvTegraNvencH264Encoder::encode_on_engine(uint32_t magic, NvTegraNvencPictureType type, uint32_t header_bytes,
                                                                                NvTegraNvencStatus* status, NvTegraNvencOutput* output) {
  const bool inter = type == NvTegraNvencPictureType::P;
  NvTegraBuffer* input = session_.surface(kInputSlot);
  NvTegraBuffer* recon = session_.surface(kReconSlot + recon_);
  NvTegraBuffer* reference = session_.surface(kReconSlot + (recon_ ^ 1));
  NvTegraBuffer* bitstream = session_.buffer(kBitstreamBuffer, 1);
  NvTegraBuffer* history = session_.buffer(kHistoryBuffer, 1);
  NvTegraBuffer* rc = session_.buffer(kRcBuffer, 1);
  if (input == nullptr || recon == nullptr || reference == nullptr || bitstream == nullptr || history == nullptr || rc == nullptr ||
      bitstream->size() > 0xFFFFFFFFull || history->size() > 0xFFFFFFFFull) [[unlikely]] {
    return EngineResult::Failed;
  }
  NvTegraNvencH264Picture p;
  p.magic = magic;
  p.sequence = sequence_;
  p.surface = layout_;
  p.type = type;
  p.frame_num = frame_num_;
  p.idr_pic_id = idr_pic_id_;
  p.qp_i = qp_i_;
  p.qp_p = qp_p_;
  p.gop_length = interval_;
  p.bitstream_bytes = static_cast<uint32_t>(bitstream->size());
  p.bitstream_start = header_bytes;
  p.history_bytes = static_cast<uint32_t>(history->size());
  if (!nvenc_h264_picture_setup(p, session_.picture_setup())) [[unlikely]] return EngineResult::Failed;
  const uint64_t in = session_.address(*input), out = session_.address(*recon), ref = session_.address(*reference);
  const Optional<uint32_t> setup = nvdec_address(session_.address(*session_.setup_buffer()));
  const Optional<uint32_t> in_luma = nvdec_address(in), in_chroma = nvdec_address(in + layout_.chroma_offset);
  const Optional<uint32_t> out_luma = nvdec_address(out), out_chroma = nvdec_address(out + layout_.chroma_offset);
  const Optional<uint32_t> ref_luma = nvdec_address(ref), ref_chroma = nvdec_address(ref + layout_.chroma_offset);
  const Optional<uint32_t> bits = nvdec_address(session_.address(*bitstream)), hist = nvdec_address(session_.address(*history)),
                           state = nvdec_address(session_.address(*rc));
  if (!setup || !in_luma || !in_chroma || !out_luma || !out_chroma || !ref_luma || !ref_chroma || !bits || !hist || !state) [[unlikely]] {
    return EngineResult::Failed;
  }
  NvTegraNvdecMethod methods[16] = {
      {M::kSetApplicationId, F::kSetApplicationIdIdNvencH264},
      {M::kSetControlParams, nvenc_control_params()},
      {M::kSetInDrvPicSetup, *setup},
      {M::kSetInCurPic, *in_luma},
      {M::kSetInCurPicChromaU, *in_chroma},
      {M::kSetOutRefPicLuma, *out_luma},
      {M::kSetOutRefPicChroma, *out_chroma},
      {M::kSetOutBitstream, *bits},
      {M::kSetIohistory, *hist},
      {M::kSetIoRcProcess, *state},
      {M::kSetPictureIndex, picture_index_++},
  };
  uint32_t count = 11;
  if (inter) {
    methods[count++] = {M::kSetInRefPic0Luma, *ref_luma};
    methods[count++] = {M::kSetInRefPic0Chroma, *ref_chroma};
  }
  input->clean();
  reference->clean();
  rc->clean();
  NvTegraBuffer* const written[2] = {bitstream, recon};   // (cleaned before the job: the parameter sets in front of the slices; read after it)
  NvTegraNvdecStatus ignored;                              // (the session reads NVDEC's status layout; NVENC's is read below)
  if (session_.run(ArrayView<const NvTegraNvdecMethod>(methods, count), ArrayView<NvTegraBuffer* const>(written, 2), &ignored) !=
      NvTegraNvdecSession::Error::None) [[unlikely]] {
    return EngineResult::Failed;
  }
  rc->invalidate();
  const Optional<NvTegraNvencStatus> s = nvenc_read_status(session_.status_buffer()->view());
  if (!s) [[unlikely]] return EngineResult::Failed;
  *status = *s;
  last_status_ = *s;
  if (!s->clean()) [[unlikely]] return EngineResult::Refused;
  const Optional<NvTegraNvencOutput> o = nvenc_output(*s, header_bytes, static_cast<const NvTegraBuffer*>(bitstream)->view());
  if (!o) [[unlikely]] return EngineResult::Refused;
  *output = *o;
  return EngineResult::Encoded;
}

NvTegraNvencRevision::Probe NvTegraNvencH264Encoder::probe(uint32_t magic) {
  NvTegraNvdecSession::Use use(session_);
  if (!use.ok()) [[unlikely]] return NvTegraNvencRevision::Probe::Failed;
  ++engine_stats_.probes;
  fill_grey();
  NvTegraBuffer* bitstream = session_.buffer(kBitstreamBuffer, 1);
  if (bitstream == nullptr) [[unlikely]] return NvTegraNvencRevision::Probe::Failed;
  sequence_.full_range = true;
  const uint32_t header_bytes = nvenc_h264_headers(sequence_, bitstream->view());
  if (header_bytes == 0) [[unlikely]] return NvTegraNvencRevision::Probe::Failed;
  NvTegraNvencStatus status;
  NvTegraNvencOutput output;
  const EngineResult result = encode_on_engine(magic, NvTegraNvencPictureType::Idr, header_bytes, &status, &output);
  if (result == EngineResult::Failed) [[unlikely]] return NvTegraNvencRevision::Probe::Failed;
  return status.magic_mismatch() ? NvTegraNvencRevision::Probe::Mismatch : NvTegraNvencRevision::Probe::Accepted;
}

bool NvTegraNvencH264Encoder::deinterleave(const NvTegraBuffer& surface, ByteView y, ByteView u, ByteView v) {
  const uint32_t w = sequence_.mb_width * 16, rows = sequence_.mb_height * 16, cw = w / 2;
  const ConstByteView s = surface.view();
  if (s.size() < layout_.bytes || y.size() < uint64_t{w} * rows || u.size() < uint64_t{cw} * rows / 2 || v.size() < uint64_t{cw} * rows / 2) [[unlikely]] {
    return false;
  }
  for (uint32_t r = 0; r < rows; ++r) (void)y.subview(uint64_t{r} * w, w).copy_from(s.subview(uint64_t{r} * layout_.pitch, w));
  for (uint32_t r = 0; r < rows / 2; ++r) {
    const ConstByteView row = s.subview(layout_.chroma_offset + uint64_t{r} * layout_.pitch, w);
    ByteView ur = u.subview(uint64_t{r} * cw, cw), vr = v.subview(uint64_t{r} * cw, cw);
    for (uint32_t x = 0; x < cw; ++x) {
      ur[x] = row[2 * x];
      vr[x] = row[2 * x + 1];
    }
  }
  return true;
}

void NvTegraNvencH264Encoder::interleave(ConstByteView y, ConstByteView u, ConstByteView v, NvTegraBuffer& surface) {
  const uint32_t w = sequence_.mb_width * 16, rows = sequence_.mb_height * 16, cw = w / 2;
  ByteView s = surface.view();
  if (s.size() < layout_.bytes) [[unlikely]] return;
  for (uint32_t r = 0; r < rows; ++r) (void)s.subview(uint64_t{r} * layout_.pitch, w).copy_from(y.subview(uint64_t{r} * w, w));
  for (uint32_t r = 0; r < rows / 2; ++r) {
    ByteView row = s.subview(layout_.chroma_offset + uint64_t{r} * layout_.pitch, w);
    const ConstByteView ur = u.subview(uint64_t{r} * cw, cw), vr = v.subview(uint64_t{r} * cw, cw);
    for (uint32_t x = 0; x < cw; ++x) {
      row[2 * x] = ur[x];
      row[2 * x + 1] = vr[x];
    }
  }
}

bool NvTegraNvencH264Encoder::encode_on_cpu(NvTegraNvencPictureType type, ConstByteView headers) {
  const bool inter = type == NvTegraNvencPictureType::P;
  NvTegraBuffer* input = session_.surface(kInputSlot);
  NvTegraBuffer* recon = session_.surface(kReconSlot + recon_);
  NvTegraBuffer* reference = session_.surface(kReconSlot + (recon_ ^ 1));
  if (input == nullptr || recon == nullptr || reference == nullptr) [[unlikely]] return false;
  const uint32_t w = sequence_.mb_width * 16, rows = sequence_.mb_height * 16;
  const uint64_t luma = uint64_t{w} * rows, chroma = luma / 4, picture = luma + 2 * chroma;
  ByteView all = planes_.writable_view();
  if (all.size() < 3 * picture) [[unlikely]] return false;
  auto planes = [&](uint32_t which, ByteView* y, ByteView* u, ByteView* v) {
    const ByteView p = all.subview(which * picture, picture);
    *y = p.first(luma);
    *u = p.subview(luma, chroma);
    *v = p.subview(luma + chroma, chroma);
  };
  ByteView sy, su, sv, ry, ru, rv, fy, fu, fv;
  planes(0, &sy, &su, &sv);
  planes(1, &ry, &ru, &rv);
  planes(2, &fy, &fu, &fv);
  if (!deinterleave(*input, sy, su, sv)) [[unlikely]] return false;
  H264EncReference ref;
  if (inter) {
    if (!deinterleave(*reference, fy, fu, fv)) [[unlikely]] return false;
    ref.picture = H264EncPlanes{fy, fu, fv, w, rows};
    ref.identity = 1;
    ref.poc = static_cast<int32_t>(2 * ((frame_num_ + (1u << kNvencLog2MaxFrameNum) - 1) % (1u << kNvencLog2MaxFrameNum)));
  }
  H264EncPicture pic;
  pic.mb_width = sequence_.mb_width;
  pic.mb_height = sequence_.mb_height;
  pic.entropy = H264EncEntropy::Cabac;
  pic.transform_8x8 = true;
  pic.direct = H264EncDirect::None;
  pic.log2_max_frame_num = kNvencLog2MaxFrameNum;
  pic.pic_order_cnt_type = 2;
  pic.log2_max_poc_lsb = 4;
  pic.type = inter ? H264EncFrameType::P : H264EncFrameType::Idr;
  pic.idr_pic_id = idr_pic_id_;
  pic.frame_num = frame_num_;
  pic.poc = 2 * frame_num_;
  pic.reference = true;
  if (inter) pic.list[0] = ArrayView<const H264EncReference>(&ref, 1);
  pic.qp = inter ? qp_p_ : qp_i_;
  cpu_out_.clear();
  H264EncStatistics statistics;
  const H264EncResult result = cpu_.encode(pic, H264EncPlanes{sy, su, sv, w, rows}, H264EncWritablePlanes{ry, ru, rv, w, rows}, &cpu_out_, &cpu_slices_, &statistics);
  if (result != H264EncResult::Ok) [[unlikely]] return false;
  interleave(ry, ru, rv, *recon);
  packet_.clear();
  return packet_.append(headers) && packet_.append(cpu_out_.view());
}

SubmitResult NvTegraNvencH264Encoder::submit(const VideoFrame& frame) {
  if (!prepared_) [[unlikely]] return SubmitResult::Invalid;
  if (pending_) return SubmitResult::Full;
  const VideoFormat expected{config_.width, config_.height, config_.input};
  if (frame.format != expected) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  NvTegraNvdecSession::Use use(session_);
  if (!use.ok() || !fill_input(frame)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  const bool idr = force_idr_ || !has_reference_ || since_idr_ >= interval_;
  const NvTegraNvencPictureType type = idr ? NvTegraNvencPictureType::Idr : NvTegraNvencPictureType::P;
  if (idr) frame_num_ = 0;
  NvTegraBuffer* bitstream = session_.buffer(kBitstreamBuffer, 1);
  if (bitstream == nullptr) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  uint32_t header_bytes = 0;
  if (idr) {
    header_bytes = nvenc_h264_headers(sequence_, bitstream->view());
    if (header_bytes == 0) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
  }
  NvTegraNvencStatus status;
  NvTegraNvencOutput output;
  const EngineResult result = encode_on_engine(magic_, type, header_bytes, &status, &output);
  bool done = false;
  if (result == EngineResult::Encoded) {
    const ConstByteView written = static_cast<const NvTegraBuffer*>(bitstream)->view();
    packet_.clear();
    done = packet_.append(written.first(uint64_t{output.offset} + output.bytes));
    if (done) ++engine_stats_.pictures;
  } else {
    if (result == EngineResult::Failed) {
      ++engine_stats_.failed;
    } else {
      ++engine_stats_.refused;
    }
  }
  if (!done) {
    // The CPU encodes the picture into the same stream (the parameter sets the CPU wrote are in front of where the engine would have written).
    uint8_t headers[256];
    const uint32_t n = idr ? nvenc_h264_headers(sequence_, ByteView(headers, sizeof headers)) : 0;
    if ((idr && n == 0) || !encode_on_cpu(type, ConstByteView(headers, n))) [[unlikely]] {
      force_idr_ = true;   // (the reconstruction is not known: the next picture starts again)
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    ++engine_stats_.cpu_pictures;
  }
  if (idr) {
    idr_pic_id_ = (idr_pic_id_ + 1) & 0xFFFF;
    since_idr_ = 0;
    force_idr_ = false;
  }
  ++since_idr_;
  frame_num_ = (frame_num_ + 1) % (1u << kNvencLog2MaxFrameNum);
  recon_ ^= 1;
  has_reference_ = true;
  pending_ = true;
  pending_keyframe_ = idr;
  pending_pts_ = frame.pts_us;
  ++stats_.frames;
  return SubmitResult::Accepted;
}

bool NvTegraNvencH264Encoder::receive(VideoPacket* packet) {
  if (!pending_ || packet == nullptr) return false;
  pending_ = false;
  packet->data = packet_.view();
  packet->pts_us = pending_pts_;
  packet->keyframe = pending_keyframe_;
  ++stats_.packets;
  stats_.bytes += packet_.size();
  return true;
}

// --- the device

bool NvTegraNvencDevice::start(const NvTegraNvdecLink::Config& config) {
  shutdown();
  const uint32_t cls = config.client.host1x_class;
  if (config.host1x == nullptr || config.allocator == nullptr || config.host1x->soc() == nullptr ||
      (cls != host1x_class::kNvEnc && cls != host1x_class::kNvEnc1) || (config.client.shared_domain && config.shared == nullptr)) [[unlikely]] {
    return false;
  }
  NvTegraNvdecLink::Config c = config;
  c.setup_bytes = kNvencHevcSetupBytes > kNvencSetupBytes ? kNvencHevcSetupBytes : kNvencSetupBytes;   // (one link for both codecs)
  c.status_method = M::kSetOutEncStatus;
  link_ = SharedPointer<NvTegraNvdecLink>::make(*config.allocator, c);
  revision_ = SharedPointer<NvTegraNvencRevision>::make(*config.allocator);
  if (!link_ || !revision_) [[unlikely]] {
    link_ = SharedPointer<NvTegraNvdecLink>();
    revision_ = SharedPointer<NvTegraNvencRevision>();
    return false;
  }
  allocator_ = config.allocator;
  info_ = VideoCodecInfo();
  info_.hardware_engine = true;
  info_.accelerated = true;
  info_.encode_codecs = codec_mask(VideoCodec::H264) | codec_mask(VideoCodec::Hevc);
  info_.accelerated_encode_codecs = info_.encode_codecs;
  info_.max_width = kNvencMaxMbWidth * 16;
  info_.max_height = kNvencMaxMbHeight * 16;
  summary_.clear();
  (void)summary_.append(cls == host1x_class::kNvEnc ? "NVENC" : "NVENC1");
  (void)summary_.append(" on ");
  (void)summary_.append(config.host1x->soc()->name);
  (void)summary_.append(": H.264 and HEVC encode");
  last_error_ = "";
  return true;
}

void NvTegraNvencDevice::shutdown() {
  if (link_) link_->shut_down();
  link_ = SharedPointer<NvTegraNvdecLink>();
}

UniquePointer<IVideoDecoder> NvTegraNvencDevice::create_decoder(const DecoderConfig& config) {
  (void)config;
  last_error_ = "decoding not offered";   // (an encoder: info_ lists no decode codecs)
  return UniquePointer<IVideoDecoder>();
}

UniquePointer<IVideoEncoder> NvTegraNvencDevice::create_encoder(const EncoderConfig& config) {
  if (!running() || allocator_ == nullptr || !revision_) [[unlikely]] {
    last_error_ = "not running";
    return UniquePointer<IVideoEncoder>();
  }
  if (config.codec != VideoCodec::H264 && config.codec != VideoCodec::Hevc) [[unlikely]] {
    last_error_ = "codec not offered";
    return UniquePointer<IVideoEncoder>();
  }
  if (revision_->refused_all()) [[unlikely]] {
    last_error_ = "the firmware refuses every interface revision";
    return UniquePointer<IVideoEncoder>();
  }
  if (config.codec == VideoCodec::Hevc) return make_encoder<NvTegraNvencHevcEncoder>(config);
  return make_encoder<NvTegraNvencH264Encoder>(config);
}

template <typename Encoder>
UniquePointer<IVideoEncoder> NvTegraNvencDevice::make_encoder(const EncoderConfig& config) {
  UniquePointer<Encoder> encoder = UniquePointer<Encoder>::make(*allocator_, *allocator_, link_, revision_, config);
  if (!encoder) [[unlikely]] {
    last_error_ = "out of memory";
    return UniquePointer<IVideoEncoder>();
  }
  if (!encoder->prepare()) [[unlikely]] {
    switch (encoder->error()) {
      case NvTegraNvencH264Encoder::Error::Config: last_error_ = "configuration not offered"; break;
      case NvTegraNvencH264Encoder::Error::Session: last_error_ = nvdec_session_error_name(encoder->session_error()); break;
      case NvTegraNvencH264Encoder::Error::Memory: last_error_ = "out of memory"; break;
      case NvTegraNvencH264Encoder::Error::NoRevision: last_error_ = "the firmware refuses every interface revision"; break;
      case NvTegraNvencH264Encoder::Error::NoProbe: last_error_ = "the interface revision could not be asked"; break;
      case NvTegraNvencH264Encoder::Error::None: last_error_ = ""; break;
    }
    return UniquePointer<IVideoEncoder>();
  }
  last_error_ = "";
  return UniquePointer<IVideoEncoder>(util::move(encoder));
}

}  // namespace hardware::nv_tegra
