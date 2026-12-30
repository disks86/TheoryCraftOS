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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvencHevc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvencFields.hpp"
#include "Utility/AllocatedView.hpp"

namespace hardware::nv_tegra {

namespace {

namespace M = nvenc_method;
namespace F = nvenc_field;
namespace L = nvenc_layout;

constexpr uint64_t kPersistentStateBytes = L::nvenc_persistent_state_s::kSize;
static_assert(L::nvenc_h265_pic_stat_s::kSize <= 256);   // (the session's status buffer)

// The session's surfaces and buffers (as the H.264 encoder's).
constexpr uint32_t kInputSlot = 0, kReconSlot = 1;
constexpr uint32_t kBitstreamBuffer = 0, kHistoryBuffer = 1, kRcBuffer = 2;
constexpr uint32_t kHeaderRoom = 4096;

uint64_t round_up(uint64_t value, uint64_t step) { return (value + step - 1) / step * step; }

// --- ITU-T H.265 Table A.8, Main tier (MaxLumaPs, MaxLumaSr) with general_level_idc = 30 x the level.
struct Level {
  uint8_t idc;
  uint64_t max_luma_ps, max_luma_sr;
};
constexpr Level kLevels[] = {
    {30, 36864, 552960},         {60, 122880, 3686400},        {63, 245760, 7372800},        {90, 552960, 16588800},
    {93, 983040, 33177600},      {120, 2228224, 66846720},     {123, 2228224, 133693440},    {150, 8912896, 267386880},
    {153, 8912896, 534773760},   {156, 8912896, 1069547520},   {180, 35651584, 1069547520},  {183, 35651584, 2139095040},
    {186, 35651584, 4278190080},
};

// An element of an array field (`stride` bytes each).
NvTegraVideoField element(const NvTegraVideoField& array, uint32_t index, uint32_t stride) {
  return NvTegraVideoField{array.offset + index * stride, stride, 0, 0};
}

void surface_config(NvencFieldWriter w, const NvTegraNvencHevcPicture& p, bool* ok) {
  namespace C = L::nvenc_h265_surface_cfg_s;
  w.put(C::frame_width_minus1, p.sequence.coded_width - 1);
  w.put(C::frame_height_minus1, p.sequence.coded_height - 1);
  w.put(C::sfc_pitch, p.surface.pitch);
  w.put(C::sfc_pitch_chroma, p.surface.pitch);
  w.put(C::sfc_trans_mode, 0);
  w.put(C::luma_top_frm_offset, 0);   // (each plane has its own method)
  w.put(C::luma_bot_offset, 0);
  w.put(C::chroma_top_frm_offset, 0);
  w.put(C::chroma_bot_offset, 0);
  w.put(C::block_height, 0);
  w.put(C::tiled_16x16, 0);
  w.put(C::memory_mode, 0);           // pitch linear
  w.put(C::nv21_enable, 0);           // U before V
  w.put(C::input_bl_mode, 0);
  *ok &= w.ok;
}

}  // namespace

// --- levels, the sequence and its parameter sets

uint8_t nvenc_h265_level(uint32_t coded_width, uint32_t coded_height, uint32_t fps_numerator, uint32_t fps_denominator) {
  if (coded_width == 0 || coded_height == 0 || fps_numerator == 0 || fps_denominator == 0) [[unlikely]] return 0;
  const uint64_t size = uint64_t{coded_width} * coded_height;
  for (const Level& level : kLevels) {
    const bool fits = size <= level.max_luma_ps && uint64_t{coded_width} * coded_width <= 8 * level.max_luma_ps &&
                      uint64_t{coded_height} * coded_height <= 8 * level.max_luma_ps && size * fps_numerator <= level.max_luma_sr * fps_denominator;
    if (fits) return level.idc;
  }
  return 0;
}

uint32_t nvenc_h265_ceil_log2(uint32_t value) {
  return value <= 1 ? 0 : 32u - static_cast<uint32_t>(__builtin_clz(value - 1));   // (value - 1 >= 1)
}

Optional<NvTegraNvencHevcSequence> nvenc_h265_sequence(uint32_t width, uint32_t height, uint32_t fps_numerator, uint32_t fps_denominator) {
  if (width < 2 || height < 2 || (width & 1) || (height & 1) || width > kNvencHevcMaxSize || height > kNvencHevcMaxSize || fps_numerator == 0 ||
      fps_denominator == 0 || fps_numerator > 0x7FFFFFFFu) [[unlikely]] {
    return Optional<NvTegraNvencHevcSequence>();
  }
  NvTegraNvencHevcSequence q;
  q.width = width;
  q.height = height;
  const uint32_t w8 = (width + 7) & ~7u, h8 = (height + 7) & ~7u;
  q.coded_width = w8 < 16 ? 16 : w8;
  q.coded_height = h8 < 16 ? 16 : h8;
  const uint32_t ctb = 1u << kNvencHevcLog2Ctb;
  q.ctb_width = (q.coded_width + ctb - 1) / ctb;
  q.ctb_height = (q.coded_height + ctb - 1) / ctb;
  q.fps_numerator = fps_numerator;
  q.fps_denominator = fps_denominator;
  q.level_idc = nvenc_h265_level(q.coded_width, q.coded_height, fps_numerator, fps_denominator);
  if (q.level_idc == 0) [[unlikely]] return Optional<NvTegraNvencHevcSequence>();
  return q;
}

H265EncSequence nvenc_h265_encoder_sequence(const NvTegraNvencHevcSequence& q) {
  H265EncSequence s;
  s.width = q.coded_width;
  s.height = q.coded_height;
  s.bit_depth = 8;
  s.log2_ctb = kNvencHevcLog2Ctb;
  s.log2_min_cb = 3;
  s.log2_min_tb = 2;
  s.log2_max_tb = 5;
  s.max_th_depth_inter = 1;
  s.max_th_depth_intra = 1;
  s.log2_max_poc_lsb = kNvencHevcLog2MaxPocLsb;
  s.amp = false;
  s.sao = false;
  s.long_term_refs = false;
  s.constrained_intra_pred = false;
  s.transform_skip = false;
  s.loop_filter_across_slices = true;
  return s;
}

bool nvenc_h265_headers(const NvTegraNvencHevcSequence& q, ByteBuffer* out) {
  if (out == nullptr || q.level_idc == 0) [[unlikely]] return false;
  return H265PictureEncoder::write_parameter_sets(nvenc_h265_encoder_sequence(q), q.width, q.height, 0, q.level_idc, 1, out);
}

// --- the picture setup

uint32_t nvenc_h265_control_params() {
  return kNvencCodecTypeHevc << F::kSetControlParamsCodecTypeShift | F::kSetControlParamsRcmodeConstqp << F::kSetControlParamsRcmodeShift;
}

bool nvenc_h265_picture_setup(const NvTegraNvencHevcPicture& p, ByteView out) {
  namespace S = L::nvenc_h265_drv_pic_setup_s;
  const NvTegraNvencHevcSequence& q = p.sequence;
  const bool idr = p.type == NvTegraNvencPictureType::Idr, inter = p.type == NvTegraNvencPictureType::P;
  if (out.size() < kNvencHevcSetupBytes || (!idr && !inter) || q.coded_width < 16 || q.coded_height < 16 || q.coded_width > kNvencHevcMaxSize ||
      q.coded_height > kNvencHevcMaxSize || q.ctb_width == 0 || q.ctb_height == 0 || q.level_idc == 0 || p.qp_i > 51 || p.qp_p > 51 ||
      (idr && p.poc != 0) || (inter && p.poc == 0) || p.surface.pitch < q.ctb_width << kNvencHevcLog2Ctb ||
      p.surface.rows < q.ctb_height << kNvencHevcLog2Ctb) [[unlikely]] {
    return false;
  }
  out.first(kNvencHevcSetupBytes).fill(0);
  NvencFieldWriter w{out.first(kNvencHevcSetupBytes)};
  const uint8_t qp = inter ? p.qp_p : p.qp_i;
  bool ok = true;

  w.put(S::magic, p.magic);
  surface_config(w.sub(S::refpic_cfg), p, &ok);
  surface_config(w.sub(S::input_cfg), p, &ok);
  surface_config(w.sub(S::outputpic_cfg), p, &ok);
  {
    // The SPS of nvenc_h265_headers. The size codes: log2 - 3 for coding blocks, log2 - 2 for transform blocks (status file, "NVENC HEVC details").
    namespace Q = L::nvenc_h265_sps_data_s;
    NvencFieldWriter s = w.sub(S::sps_data);
    s.put(Q::chroma_format_idc, 1);
    s.put(Q::separate_colour_plane_flag, 0);
    s.put(Q::log2_max_pic_order_cnt_lsb_minus4, kNvencHevcLog2MaxPocLsb - 4);
    s.put(Q::min_cu_size, 3 - 3);
    s.put(Q::max_cu_size, kNvencHevcLog2Ctb - 3);
    s.put(Q::min_tu_size, 2 - 2);
    s.put(Q::max_tu_size, 5 - 2);
    s.put(Q::max_transform_depth_inter, 1);
    s.put(Q::max_transform_depth_intra, 1);
    s.put(Q::pcm_enabled_flag, 0);
    s.put(Q::pcm_loop_filter_disable_flag, 0);
    s.put(Q::long_term_ref_pics_present_flag, 0);
    s.put(Q::amp_enabled_flag, 0);
    s.put(Q::strong_intra_smoothing_enabled_flag, 0);
    s.put(Q::num_short_term_ref_pic_sets, 0);
    s.put(Q::num_long_term_ref_pics_sps, 0);
    s.put(Q::bit_depth_minus_8, 0);
    s.put(Q::sample_adaptive_offset_enabled_flag, 0);
    s.put(Q::sps_temporal_mvp_enabled_flag, 0);
    ok &= s.ok;
  }
  {
    namespace Q = L::nvenc_h265_pps_data_s;
    NvencFieldWriter s = w.sub(S::pps_data);
    s.put(Q::pic_param_set_id, 0);
    s.put(Q::num_ref_idx_l0_active_minus1, 0);
    s.put(Q::num_ref_idx_l1_active_minus1, 0);
    s.put(Q::constrained_intra_pred_flag, 0);
    s.put(Q::transquant_bypass_enabled_flag, 0);
    s.put(Q::transform_skip_enabled_flag, 0);
    s.put(Q::deblocking_filter_override_enabled_flag, 0);
    s.put(Q::pps_loop_filter_across_slices_enabled_flag, 1);
    s.put(Q::cu_qp_delta_enabled_flag, 1);
    s.put(Q::lists_modification_present_flag, 1);
    s.put(Q::output_flag_present_flag, 0);
    s.put(Q::cabac_init_present_flag, 0);
    s.put(Q::pps_slice_chroma_qp_offsets_present, 0);
    s.put(Q::weighted_pred_flag, 0);
    s.put(Q::weighted_bipred_flag, 0);
    s.put_signed(Q::pic_init_qp_minus26, 0);
    s.put_signed(Q::pps_cb_qp_offset, 0);
    s.put_signed(Q::pps_cr_qp_offset, 0);
    s.put(Q::dependent_slice_segments_enabled_flag, 0);
    s.put(Q::sign_data_hiding_enabled_flag, 0);
    s.put(Q::diff_cu_qp_delta_depth, 0);
    s.put(Q::log2_parallel_merge_level_minus2, 0);
    s.put(Q::num_extra_slice_header_bits, 0);
    ok &= s.ok;
  }
  {
    // CONSTQP: the QP, minimum and maximum per picture type in P, B, I order (as for H.264).
    namespace R = L::nvenc_h265_rc_s;
    NvencFieldWriter r = w.sub(S::rate_control);
    const uint8_t qps[3] = {p.qp_p, p.qp_p, p.qp_i}, low[3] = {0, 0, 0}, high[3] = {51, 51, 51};
    r.ok &= video_put_bytes(r.s, R::QP, ConstByteView(qps, 3));
    r.ok &= video_put_bytes(r.s, R::minQP, ConstByteView(low, 3));
    r.ok &= video_put_bytes(r.s, R::maxQP, ConstByteView(high, 3));
    const uint64_t fps = (uint64_t{q.fps_numerator} + q.fps_denominator / 2) / q.fps_denominator;
    r.put(R::framerate, static_cast<uint32_t>(fps == 0 ? 1 : fps > 0x7FFFFFFF ? 0x7FFFFFFF : fps));
    r.put(R::gop_length, p.gop_length);
    r.put(R::session_max_qp, 51);
    ok &= r.ok;
  }
  {
    namespace C = L::nvenc_h265_pic_control_s;
    NvencFieldWriter c = w.sub(S::pic_control);
    c.fill(C::l0, 0xFF);   // (-1: no entry)
    c.fill(C::l1, 0xFF);
    if (inter) {
      c.put_byte(C::l0, 0, 0);                                                        // list 0 entry 0: SET_IN_REF_PIC0
      c.put_byte(C::temp_dist_l0, 0, 1);                                              // its POC distance
      c.put_byte(C::poc_entry_l0, 0, static_cast<uint8_t>((p.poc - 1) & 0xFFu));     // its POC (low bits)
    }
    c.put(C::no_output_of_prior_pics_flag, 0);
    c.put(C::pic_output_flag, 1);
    c.put(C::pic_order_cnt_lsb, p.poc & ((1u << kNvencHevcLog2MaxPocLsb) - 1));
    c.put(C::num_forced_slices_minus1, 0);
    c.put(C::num_me_controls_minus1, 0);
    c.put(C::num_md_controls_minus1, 0);
    c.put(C::num_q_controls_minus1, 0);
    c.put(C::slice_control_offset, kNvencHevcSliceControlOffset);
    c.put(C::me_control_offset, kNvencHevcMeControlOffset);
    c.put(C::md_control_offset, kNvencHevcMdControlOffset);
    c.put(C::q_control_offset, kNvencHevcQuantControlOffset);
    c.put(C::hist_buf_size, p.history_bytes);
    c.put(C::bitstream_buf_size, p.bitstream_bytes);
    c.put(C::bitstream_start_pos, p.bitstream_start);
    c.put(C::pic_type, static_cast<uint32_t>(p.type));
    c.put(C::ref_pic_flag, 1);
    c.put(C::slice_mode, 0);
    c.put(C::cabac_zero_word_enable, 0);
    c.put(C::codec, 0);
    c.put(C::ceil_log2_pic_size_in_ctbs, nvenc_h265_ceil_log2(q.ctbs()));
    c.put(C::sao_luma_mode, 0);
    c.put(C::sao_chroma_mode, 0);
    c.put(C::short_term_ref_pic_set_sps_flag, 0);   // the set in the slice header
    c.put(C::short_term_ref_pic_set_idx, 0);
    c.put(C::e4byteStartCode, 1);
    c.put(C::nal_unit_type, idr ? kNvencHevcNalIdrWRadl : kNvencHevcNalTrailR);
    c.put(C::nuh_layer_id, 0);
    c.put(C::nuh_temporal_id_plus1, 1);
    {
      namespace R = L::nvenc_h265_strps_s;
      NvencFieldWriter rps = c.sub(C::short_term_rps);
      rps.put(R::inter_ref_pic_set_prediction_flag, 0);
      rps.put(R::num_negative_pics, inter ? 1 : 0);
      rps.put(R::num_positive_pics, 0);
      if (inter) {
        rps.put(element(R::delta_poc_s0_minus1, 0, R::delta_poc_s0_minus1_kStride), 0);   // the picture before
        rps.put(R::used_by_curr_pic_s0_flag, 1);
      }
      ok &= rps.ok;
    }
    {
      namespace R = L::nvenc_h265_ref_pic_list_modification_s;
      NvencFieldWriter mod = c.sub(C::ref_pic_list_modification);
      mod.put(R::NumPocTotalCurr, inter ? 1 : 0);
      mod.put(R::ref_pic_list_mod_flag_l0, 0);
      mod.put(R::ref_pic_list_mod_flag_l1, 0);
      ok &= mod.ok;
    }
    c.put(C::longTermFlag, 0);
    ok &= c.ok;
  }
  w.put(S::gpTimer_timeout_val, 0);   // (GPTIMER_ON is not sent)
  ok &= w.ok;

  NvencFieldWriter slice{out.subview(kNvencHevcSliceControlOffset, L::nvenc_h265_slice_control_s::kSize)};
  {
    namespace C = L::nvenc_h265_slice_control_s;
    slice.put(C::num_ctus, q.ctbs());
    slice.put(C::qp_avr, qp);
    slice.put(C::dependent_slice_segment_flag, 0);
    slice.put(C::slice_type, static_cast<uint32_t>(inter ? NvTegraNvencHevcSliceType::P : NvTegraNvencHevcSliceType::I));
    slice.put(C::five_minus_max_num_merge_cand, 0);
    slice.put(C::cabac_init_flag, 0);
    slice.put(C::deblocking_filter_override_flag, 0);
    slice.put(C::slice_deblocking_filter_disabled_flag, 0);
    slice.put(C::slice_loop_filter_across_slices_enabled_flag, 1);
    slice.put(C::qp_slice_min, 0);
    slice.put(C::qp_slice_max, 51);
    slice.put(C::force_intra, inter ? 0 : 1);
    slice.put(C::slice_sao_luma_flag, 0);
    slice.put(C::slice_sao_chroma_flag, 0);
    slice.put_signed(C::slice_beta_offset_div2, 0);
    slice.put_signed(C::slice_tc_offset_div2, 0);
    slice.put_signed(C::slice_cb_qp_offset, 0);
    slice.put_signed(C::slice_cr_qp_offset, 0);
    slice.put(C::slice_temporal_mvp_enabled_flag, 0);
    slice.put(C::num_ref_idx_active_override_flag, inter ? 1 : 0);
    slice.put(C::num_ref_idx_l0_active_minus1, 0);
    slice.put(C::num_ref_idx_l1_active_minus1, 0);
    slice.put(C::me_control_idx, 0);
    slice.put(C::md_control_idx, 0);
    slice.put(C::q_control_idx, 0);
    ok &= slice.ok;
  }
  // The motion-search control stays zero: no vector limit (H.265 vectors reach beyond the limit fields), the engine's default search.
  NvencFieldWriter md{out.subview(kNvencHevcMdControlOffset, L::nvenc_h265_md_control_s::kSize)};
  {
    namespace C = L::nvenc_h265_md_control_s;
    md.put(C::h265_intra_luma4x4_mode_enable, 0xFFFFFFFFu);   // all 35 luma modes at every size
    md.put(C::h265_intra_luma8x8_mode_enable, 0xFFFFFFFFu);
    md.put(C::h265_intra_luma16x16_mode_enable, 0xFFFFFFFFu);
    md.put(C::h265_intra_luma32x32_mode_enable, 0xFFFFFFFFu);
    md.put(C::h265_intra_luma64x64_mode_enable, 0);           // (no 64x64 coding blocks)
    md.put(C::h265_intra_luma_mode_enable_leftbits, 0x3FFFFFFFu);
    md.put(C::h265_intra_chroma_mode_enable, 0x1F);           // the five chroma modes
    // Symmetric partitions only (the SPS has no AMP); NxN inter partitions never (8x8 is the smallest coding block).
    md.put(C::cu16x16_part_2Nx2N_enable, 1);
    md.put(C::cu16x16_part_2NxN_enable, 1);
    md.put(C::cu16x16_part_Nx2N_enable, 1);
    md.put(C::cu32x32_part_2Nx2N_enable, 1);
    md.put(C::cu32x32_part_2NxN_enable, 1);
    md.put(C::cu32x32_part_Nx2N_enable, 1);
    md.put(C::intra_mode_4x4_enable, 1);
    md.put(C::intra_mode_8x8_enable, 1);
    md.put(C::intra_mode_16x16_enable, 1);
    md.put(C::intra_mode_32x32_enable, 1);
    md.put(C::intra_mode_64x64_enable, 0);
    md.put(C::tusize_4x4_enable, 1);
    md.put(C::tusize_8x8_enable, 1);
    md.put(C::tusize_16x16_enable, 1);
    md.put(C::tusize_32x32_enable, 1);
    md.put(C::pskip_enable, inter ? 1 : 0);
    ok &= md.ok;
  }
  // The quantiser control stays zero.
  return ok;
}

Optional<NvTegraNvencStatus> nvenc_h265_read_status(ConstByteView status) {
  namespace S = L::nvenc_h265_pic_stat_s;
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
  const uint64_t intra = uint64_t{get(S::intra_cu32x32_count)} + get(S::intra_cu16x16_count) + get(S::intra_cu8x8_count);
  const uint64_t inter = uint64_t{get(S::inter_cu32x32_count)} + get(S::inter_cu16x16_count) + get(S::inter_cu8x8_count);
  s.intra_mb_count = static_cast<uint32_t>(intra > 0xFFFFFFFFu ? 0xFFFFFFFFu : intra);
  s.inter_mb_count = static_cast<uint32_t>(inter > 0xFFFFFFFFu ? 0xFFFFFFFFu : inter);
  if (!ok) [[unlikely]] return Optional<NvTegraNvencStatus>();
  return s;
}

// --- the encoder

NvTegraNvencHevcEncoder::NvTegraNvencHevcEncoder(allocators::IAllocator& allocator, SharedPointer<NvTegraNvdecLink> link,
                                                 SharedPointer<NvTegraNvencRevision> revision, const EncoderConfig& config)
    : allocator_(allocator),
      config_(config),
      revision_(util::move(revision)),
      session_(util::move(link)),
      nv12_(allocator),
      headers_(allocator),
      packet_(allocator),
      cpu_(allocator),
      cpu_out_(allocator),
      cpu_slices_(allocator) {}

NvTegraNvencHevcEncoder::~NvTegraNvencHevcEncoder() { release_view(allocator_, samples_); }

bool NvTegraNvencHevcEncoder::prepare() {
  error_ = Error::Config;
  const EncoderConfig& c = config_;
  if (prepared_ || !revision_ || c.codec != VideoCodec::Hevc ||
      (c.input != PixelFormat::Bgra8888 && c.input != PixelFormat::I420 && c.input != PixelFormat::Nv12)) [[unlikely]] {
    return false;
  }
  const Optional<NvTegraNvencHevcSequence> sequence = nvenc_h265_sequence(c.width, c.height, c.fps_numerator, c.fps_denominator);
  if (!sequence) [[unlikely]] return false;
  sequence_ = *sequence;
  const Optional<NvTegraNvdecSurface> layout = nvdec_surface(sequence_.ctb_width * 2, sequence_.ctb_height * 2);
  if (!layout) [[unlikely]] return false;
  layout_ = *layout;
  qp_i_ = static_cast<uint8_t>(nvenc_qp_for_quality(c.quality));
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
  const uint64_t luma = uint64_t{sequence_.coded_width} * sequence_.coded_height;
  const uint64_t picture = luma + 2 * (uint64_t{sequence_.coded_width / 2} * (sequence_.coded_height / 2));
  release_view(allocator_, samples_);
  samples_ = allocate_view<uint16_t>(allocator_, picture * 3);   // source, reconstruction, reference
  if (samples_.empty()) [[unlikely]] return false;
  samples_.fill(0);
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

bool NvTegraNvencHevcEncoder::buffers() {
  const uint64_t ctbs = sequence_.ctbs();
  const uint64_t bitstream = round_up(ctbs * kNvencHevcBitstreamBytesPerCtb + kHeaderRoom, kNvdecAlignment);
  return session_.surface(kInputSlot) != nullptr && session_.surface(kReconSlot) != nullptr && session_.surface(kReconSlot + 1) != nullptr &&
         session_.buffer(kBitstreamBuffer, bitstream) != nullptr &&
         session_.buffer(kHistoryBuffer, round_up(ctbs * kNvencHevcHistoryBytesPerCtb, kNvdecAlignment)) != nullptr &&
         session_.buffer(kRcBuffer, kPersistentStateBytes) != nullptr;
}

void NvTegraNvencHevcEncoder::fill_grey() {
  NvTegraBuffer* input = session_.surface(kInputSlot);
  if (input != nullptr) input->view().fill(0x80);
}

uint32_t NvTegraNvencHevcEncoder::write_headers() {
  headers_.clear();
  NvTegraBuffer* bitstream = session_.buffer(kBitstreamBuffer, 1);
  if (bitstream == nullptr || !nvenc_h265_headers(sequence_, &headers_) || headers_.size() > kHeaderRoom) [[unlikely]] return 0;
  ByteView into;
  if (!bitstream->view().try_subview(0, headers_.size(), &into)) [[unlikely]] return 0;
  (void)into.copy_from(headers_.view());
  return static_cast<uint32_t>(headers_.size());
}

NvTegraNvencHevcEncoder::EngineResult NvTegraNvencHevcEncoder::encode_on_engine(uint32_t magic, NvTegraNvencPictureType type, uint32_t header_bytes,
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
  NvTegraNvencHevcPicture p;
  p.magic = magic;
  p.sequence = sequence_;
  p.surface = layout_;
  p.type = type;
  p.poc = poc_;
  p.qp_i = qp_i_;
  p.qp_p = qp_p_;
  p.gop_length = interval_;
  p.bitstream_bytes = static_cast<uint32_t>(bitstream->size());
  p.bitstream_start = header_bytes;
  p.history_bytes = static_cast<uint32_t>(history->size());
  if (!nvenc_h265_picture_setup(p, session_.picture_setup())) [[unlikely]] return EngineResult::Failed;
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
      {M::kSetApplicationId, F::kSetApplicationIdIdNvencH265},
      {M::kSetControlParams, nvenc_h265_control_params()},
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
  const Optional<NvTegraNvencStatus> s = nvenc_h265_read_status(session_.status_buffer()->view());
  if (!s) [[unlikely]] return EngineResult::Failed;
  *status = *s;
  last_status_ = *s;
  if (!s->clean()) [[unlikely]] return EngineResult::Refused;
  const Optional<NvTegraNvencOutput> o = nvenc_output(*s, header_bytes, static_cast<const NvTegraBuffer*>(bitstream)->view());
  if (!o) [[unlikely]] return EngineResult::Refused;
  *output = *o;
  return EngineResult::Encoded;
}

NvTegraNvencRevision::Probe NvTegraNvencHevcEncoder::probe(uint32_t magic) {
  NvTegraNvdecSession::Use use(session_);
  if (!use.ok()) [[unlikely]] return NvTegraNvencRevision::Probe::Failed;
  ++engine_stats_.probes;
  fill_grey();
  const uint32_t header_bytes = write_headers();
  if (header_bytes == 0) [[unlikely]] return NvTegraNvencRevision::Probe::Failed;
  poc_ = 0;
  NvTegraNvencStatus status;
  NvTegraNvencOutput output;
  const EngineResult result = encode_on_engine(magic, NvTegraNvencPictureType::Idr, header_bytes, &status, &output);
  if (result == EngineResult::Failed) [[unlikely]] return NvTegraNvencRevision::Probe::Failed;
  return status.magic_mismatch() ? NvTegraNvencRevision::Probe::Mismatch : NvTegraNvencRevision::Probe::Accepted;
}

EncWritablePlanes16 NvTegraNvencHevcEncoder::picture_planes(uint32_t which) const {
  const uint32_t w = sequence_.coded_width, h = sequence_.coded_height;
  const uint64_t luma = uint64_t{w} * h, chroma = uint64_t{w / 2} * (h / 2), picture = luma + 2 * chroma;
  ArrayView<uint16_t> all;
  if (!samples_.try_subview(which * picture, picture, &all)) [[unlikely]] return EncWritablePlanes16();
  return EncWritablePlanes16{all.first(luma), all.subview(luma, chroma), all.subview(luma + chroma, chroma), w, h};
}

bool NvTegraNvencHevcEncoder::to_planes(const NvTegraBuffer& surface, const EncWritablePlanes16& planes) const {
  const uint32_t w = sequence_.coded_width, h = sequence_.coded_height, cw = w / 2;
  const ConstByteView s = surface.view();
  if (!planes.fits() || planes.width != w || planes.height != h || s.size() < layout_.bytes) [[unlikely]] return false;
  for (uint32_t r = 0; r < h; ++r) {
    const ConstByteView row = s.subview(uint64_t{r} * layout_.pitch, w);
    ArrayView<uint16_t> out = planes.y.subview(uint64_t{r} * w, w);
    for (uint32_t x = 0; x < w; ++x) out[x] = row[x];
  }
  for (uint32_t r = 0; r < h / 2; ++r) {
    const ConstByteView row = s.subview(layout_.chroma_offset + uint64_t{r} * layout_.pitch, w);
    ArrayView<uint16_t> u = planes.u.subview(uint64_t{r} * cw, cw), v = planes.v.subview(uint64_t{r} * cw, cw);
    for (uint32_t x = 0; x < cw; ++x) {
      u[x] = row[2 * x];
      v[x] = row[2 * x + 1];
    }
  }
  return true;
}

void NvTegraNvencHevcEncoder::from_planes(const EncPlanes16& planes, NvTegraBuffer& surface) const {
  const uint32_t w = sequence_.coded_width, h = sequence_.coded_height, cw = w / 2;
  ByteView s = surface.view();
  if (!planes.fits() || planes.width != w || planes.height != h || s.size() < layout_.bytes) [[unlikely]] return;
  for (uint32_t r = 0; r < h; ++r) {
    ByteView row = s.subview(uint64_t{r} * layout_.pitch, w);
    const ArrayView<const uint16_t> in = planes.y.subview(uint64_t{r} * w, w);
    for (uint32_t x = 0; x < w; ++x) row[x] = static_cast<uint8_t>(in[x]);   // (8-bit samples)
  }
  for (uint32_t r = 0; r < h / 2; ++r) {
    ByteView row = s.subview(layout_.chroma_offset + uint64_t{r} * layout_.pitch, w);
    const ArrayView<const uint16_t> u = planes.u.subview(uint64_t{r} * cw, cw), v = planes.v.subview(uint64_t{r} * cw, cw);
    for (uint32_t x = 0; x < cw; ++x) {
      row[2 * x] = static_cast<uint8_t>(u[x]);
      row[2 * x + 1] = static_cast<uint8_t>(v[x]);
    }
  }
}

bool NvTegraNvencHevcEncoder::encode_on_cpu(NvTegraNvencPictureType type) {
  const bool inter = type == NvTegraNvencPictureType::P;
  NvTegraBuffer* input = session_.surface(kInputSlot);
  NvTegraBuffer* recon = session_.surface(kReconSlot + recon_);
  NvTegraBuffer* reference = session_.surface(kReconSlot + (recon_ ^ 1));
  if (input == nullptr || recon == nullptr || reference == nullptr) [[unlikely]] return false;
  const EncWritablePlanes16 source = picture_planes(0), reconstruction = picture_planes(1), previous = picture_planes(2);
  if (!to_planes(*input, source)) [[unlikely]] return false;
  H265EncReference ref;
  const uint8_t list0[1] = {0};
  H265EncPicture pic;
  pic.seq = nvenc_h265_encoder_sequence(sequence_);
  pic.type = inter ? H265EncFrameType::P : H265EncFrameType::Idr;
  pic.pps_id = 0;
  pic.poc = static_cast<int32_t>(poc_);
  pic.temporal_id = 0;
  pic.reference = true;
  if (inter) {
    if (!to_planes(*reference, previous)) [[unlikely]] return false;
    ref.picture = previous.view();
    ref.poc = static_cast<int32_t>(poc_) - 1;
    ref.long_term = false;
    ref.used_by_current = true;
    pic.dpb = ArrayView<const H265EncReference>(&ref, 1);
    pic.list[0] = ArrayView<const uint8_t>(list0, 1);
  }
  pic.qp = static_cast<int8_t>(inter ? qp_p_ : qp_i_);
  cpu_out_.clear();
  EncStatistics statistics;
  const H265EncResult result = cpu_.encode(pic, source.view(), reconstruction, &cpu_out_, &cpu_slices_, &statistics);
  if (result != H265EncResult::Ok) [[unlikely]] return false;
  from_planes(reconstruction.view(), *recon);
  packet_.clear();
  return (inter || packet_.append(headers_.view())) && packet_.append(cpu_out_.view());
}

SubmitResult NvTegraNvencHevcEncoder::submit(const VideoFrame& frame) {
  if (!prepared_) [[unlikely]] return SubmitResult::Invalid;
  if (pending_) return SubmitResult::Full;
  const VideoFormat expected{config_.width, config_.height, config_.input};
  if (frame.format != expected) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  NvTegraNvdecSession::Use use(session_);
  NvTegraBuffer* input = use.ok() ? session_.surface(kInputSlot) : nullptr;
  if (input == nullptr ||
      !nvenc_fill_surface(frame, sequence_.width, sequence_.height, sequence_.ctb_width << kNvencHevcLog2Ctb, sequence_.ctb_height << kNvencHevcLog2Ctb,
                          layout_, nv12_, input->view(), &full_range_)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  const bool idr = force_idr_ || !has_reference_ || poc_ >= interval_;
  const NvTegraNvencPictureType type = idr ? NvTegraNvencPictureType::Idr : NvTegraNvencPictureType::P;
  if (idr) poc_ = 0;
  NvTegraBuffer* bitstream = session_.buffer(kBitstreamBuffer, 1);
  if (bitstream == nullptr) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  uint32_t header_bytes = 0;
  if (idr) {
    header_bytes = write_headers();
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
  } else if (result == EngineResult::Failed) {
    ++engine_stats_.failed;
  } else {
    ++engine_stats_.refused;
  }
  if (!done) {
    // The CPU encodes the picture into the same stream (the parameter sets in headers_ in front of an IDR picture).
    if (!encode_on_cpu(type)) [[unlikely]] {
      force_idr_ = true;   // (the reconstruction is not known: the next picture starts again)
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    ++engine_stats_.cpu_pictures;
  }
  if (idr) force_idr_ = false;
  ++poc_;
  recon_ ^= 1;
  has_reference_ = true;
  pending_ = true;
  pending_keyframe_ = idr;
  pending_pts_ = frame.pts_us;
  ++stats_.frames;
  return SubmitResult::Accepted;
}

bool NvTegraNvencHevcEncoder::receive(VideoPacket* packet) {
  if (!pending_ || packet == nullptr) return false;
  pending_ = false;
  packet->data = packet_.view();
  packet->pts_us = pending_pts_;
  packet->keyframe = pending_keyframe_;
  ++stats_.packets;
  stats_.bytes += packet_.size();
  return true;
}

}  // namespace hardware::nv_tegra
