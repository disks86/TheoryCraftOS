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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHevc.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::nv_tegra {

namespace {

namespace M = nvdec_method;
namespace F = nvdec_field;
namespace L = nvdec_layout::nvdec_hevc_pic_s;
namespace V1 = nvdec_layout::nvdec_hevc_pic_v1_s;
namespace X = nvdec_layout::nvdec_hevc_main10_444_ext_s;
namespace V3 = nvdec_layout::nvdec_hevc_pic_v3_s;

constexpr uint64_t kFilterColumnBytes = 16 * 1024;
constexpr uint32_t kFilterParts = 6;
constexpr uint8_t kGrey = 0x80;

void put_le32(ByteView bytes, uint64_t index, uint32_t value) {
  const ByteView at = bytes.subview(index * 4, 4);
  for (uint32_t i = 0; i < 4; ++i) at[i] = static_cast<uint8_t>(value >> (8 * i));
}

void put_le16(ByteView bytes, uint64_t index, uint16_t value) {
  const ByteView at = bytes.subview(index * 2, 2);
  at[0] = static_cast<uint8_t>(value);
  at[1] = static_cast<uint8_t>(value >> 8);
}

// A signed value into a char field (two's complement).
bool put_signed8(ByteView s, const NvTegraVideoField& field, int value) {
  if (value < -128 || value > 127) [[unlikely]] return false;
  return video_put(s, field, static_cast<uint8_t>(static_cast<int8_t>(value)));
}

uint32_t ceil64(uint32_t v) { return (v + 63) / 64; }

}  // namespace

// --- tables

bool nvdec_hevc_scaling_list(const h265::ScalingList& list, ByteView out) {
  if (out.size() < kHevcScalingListBytes) [[unlikely]] return false;
  const ByteView s = out.first(kHevcScalingListBytes);
  for (uint32_t m = 0; m < 6; ++m) {
    if (!s.subview(kHevcScalingList4x4 + m * 16, 16).copy_from(ConstByteView(list.list[0][m], 16)) ||
        !s.subview(kHevcScalingList8x8 + m * 64, 64).copy_from(ConstByteView(list.list[1][m], 64)) ||
        !s.subview(kHevcScalingList16x16 + m * 64, 64).copy_from(ConstByteView(list.list[2][m], 64))) [[unlikely]] {
      return false;
    }
    s[kHevcScalingListDc16 + m] = list.dc[2][m];
  }
  // The 32x32 matrices of the luma component: H.265 matrixId 0 (intra) and 3 (inter).
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t matrix = i * 3;
    if (!s.subview(kHevcScalingList32x32 + i * 64, 64).copy_from(ConstByteView(list.list[3][matrix], 64))) [[unlikely]] return false;
    s[kHevcScalingListDc32 + i] = list.dc[3][matrix];
  }
  return true;
}

bool nvdec_hevc_tile_grid(const h265::Sps& sps, const h265::Pps& pps, uint16_t* widths, uint16_t* heights, uint32_t* columns, uint32_t* rows) {
  const int w = sps.pic_w_ctb, h = sps.pic_h_ctb;
  const int cols = pps.tiles_enabled ? pps.num_tile_cols : 1, rws = pps.tiles_enabled ? pps.num_tile_rows : 1;
  if (w <= 0 || h <= 0 || cols < 1 || rws < 1 || cols > static_cast<int>(kHevcMaxTileColumns) || rws > static_cast<int>(kHevcMaxTileRows) || cols > w ||
      rws > h) [[unlikely]] {
    return false;
  }
  if (!pps.tiles_enabled || pps.uniform_spacing) {
    // (6-3) and (6-4)
    for (int i = 0; i < cols; ++i) widths[i] = static_cast<uint16_t>(((i + 1) * w) / cols - (i * w) / cols);
    for (int j = 0; j < rws; ++j) heights[j] = static_cast<uint16_t>(((j + 1) * h) / rws - (j * h) / rws);
  } else {
    int used = 0;
    for (int i = 0; i < cols - 1; ++i) {
      const int width = pps.col_width_minus1[i] + 1;
      if (width < 1 || width > w - used - 1) [[unlikely]] return false;   // (the last column keeps at least one CTB)
      widths[i] = static_cast<uint16_t>(width);
      used += width;
    }
    widths[cols - 1] = static_cast<uint16_t>(w - used);
    used = 0;
    for (int j = 0; j < rws - 1; ++j) {
      const int height = pps.row_height_minus1[j] + 1;
      if (height < 1 || height > h - used - 1) [[unlikely]] return false;
      heights[j] = static_cast<uint16_t>(height);
      used += height;
    }
    heights[rws - 1] = static_cast<uint16_t>(h - used);
  }
  *columns = static_cast<uint32_t>(cols);
  *rows = static_cast<uint32_t>(rws);
  return true;
}

bool nvdec_hevc_tile_sizes(const h265::Sps& sps, const h265::Pps& pps, ByteView out) {
  if (out.size() < kHevcTileTableBytes) [[unlikely]] return false;
  uint16_t widths[kHevcMaxTileColumns], heights[kHevcMaxTileRows];
  uint32_t columns = 0, rows = 0;
  if (!nvdec_hevc_tile_grid(sps, pps, widths, heights, &columns, &rows)) [[unlikely]] return false;
  const ByteView table = out.first(kHevcTileTableBytes);
  table.fill(0);
  uint64_t at = 0;
  for (uint32_t r = 0; r < rows; ++r) {
    for (uint32_t c = 0; c < columns; ++c) {
      put_le16(table, at++, widths[c]);
      put_le16(table, at++, heights[r]);
    }
  }
  return true;
}

NvTegraHevcBufferSizes nvdec_hevc_buffer_sizes(uint32_t width, uint32_t height) {
  NvTegraHevcBufferSizes s;
  if (width == 0 || height == 0 || width > kHevcMaxSize || height > kHevcMaxSize) [[unlikely]] return s;
  const uint64_t columns = ceil64(width), rows = ceil64(height);   // at most 64 each
  s.col_mv_picture = columns * 4 * rows * 4 * 16;                   // a multiple of 256
  s.col_mv = s.col_mv_picture * kHevcPictureIndices;
  s.filter_part = columns * kFilterColumnBytes;
  s.filter = s.filter_part * kFilterParts;
  const uint32_t part = static_cast<uint32_t>(s.filter_part / kNvdecAlignment);
  s.sao = part;
  s.bsd_control = part * 2;
  s.filter_above = part * 3;
  s.sao_above = part * 4;
  s.slice_edge = part * 5;
  return s;
}

Optional<NvTegraNvdecSurface> nvdec_hevc_surface(uint32_t width, uint32_t height) {
  if (width == 0 || height == 0 || width > kHevcMaxSize || height > kHevcMaxSize) [[unlikely]] return {};
  return nvdec_surface(ceil64(width) * 4, ceil64(height) * 4);
}

bool nvdec_hevc_supported(const h265::Sps& sps, const h265::Pps& pps) {
  if (sps.chroma_format_idc != 1 || sps.bit_depth_luma != 8 || sps.bit_depth_chroma != 8 || sps.range_extension_tools() || pps.range_extension_tools())
    return false;
  if (sps.width < static_cast<int>(kHevcMinWidth) || sps.height <= 0 || sps.width > static_cast<int>(kHevcMaxSize) ||
      sps.height > static_cast<int>(kHevcMaxSize) || sps.log2_ctb < 4 || sps.log2_ctb > 6) {
    return false;
  }
  uint16_t widths[kHevcMaxTileColumns], heights[kHevcMaxTileRows];
  uint32_t columns = 0, rows = 0;
  return nvdec_hevc_tile_grid(sps, pps, widths, heights, &columns, &rows);
}

bool nvdec_hevc_picture_setup(const NvTegraHevcPicture& p, ByteView out) {
  if (out.size() < L::kSize || p.picture == nullptr || p.picture->sps == nullptr || p.picture->pps == nullptr || p.picture->first == nullptr ||
      p.current_index >= kHevcPictureIndices) [[unlikely]] {
    return false;
  }
  const h265::OffloadPicture& o = *p.picture;
  const h265::Sps& sps = *o.sps;
  const h265::Pps& pps = *o.pps;
  const h265::SliceHeader& sh = *o.first;
  if (o.ref_count > kHevcPictureIndices - 1) [[unlikely]] return false;
  const ByteView s = out.first(L::kSize);
  s.fill(0);   // clear content (no encryption, no SSM), no histogram, frame kick mode, nothing for the engine to skip, no ECDMA, single layer
  const auto u = [](int v) { return static_cast<uint32_t>(v); };
  const auto b = [](bool v) { return static_cast<uint32_t>(v); };
  bool ok = true;
  // General
  ok &= video_put(s, L::stream_len, p.stream_bytes);
  ok &= video_put(s, L::tileformat, 0);   // the layout the Tegra programs use with pitch linear surfaces
  ok &= video_put(s, L::gob_height, 0);
  ok &= video_put(s, L::sw_start_code_e, 1);
  ok &= video_put(s, L::disp_output_mode, 0);
  uint8_t stride[8];
  for (uint32_t i = 0; i < 8; ++i) stride[i] = static_cast<uint8_t>(p.surface.pitch >> (8 * (i & 3)));
  ok &= video_put_bytes(s, L::framestride, ConstByteView(stride, sizeof(stride)));
  ok &= video_put(s, L::colMvBuffersize, static_cast<uint32_t>(p.buffers.col_mv_picture / kNvdecAlignment));
  ok &= video_put(s, L::HevcSaoBufferOffset, p.buffers.sao);
  ok &= video_put(s, L::HevcBsdCtrlOffset, p.buffers.bsd_control);
  // The sequence parameter set
  ok &= video_put(s, L::pic_width_in_luma_samples, u(sps.width));
  ok &= video_put(s, L::pic_height_in_luma_samples, u(sps.height));
  ok &= video_put(s, L::chroma_format_idc, u(sps.chroma_format_idc));
  ok &= video_put(s, L::bit_depth_luma, u(sps.bit_depth_luma));
  ok &= video_put(s, L::bit_depth_chroma, u(sps.bit_depth_chroma));
  ok &= video_put(s, L::log2_min_luma_coding_block_size, u(sps.log2_min_cb));
  ok &= video_put(s, L::log2_max_luma_coding_block_size, u(sps.log2_ctb));
  ok &= video_put(s, L::log2_min_transform_block_size, u(sps.log2_min_tb));
  ok &= video_put(s, L::log2_max_transform_block_size, u(sps.log2_max_tb));
  ok &= video_put(s, L::max_transform_hierarchy_depth_inter, u(sps.max_th_depth_inter));
  ok &= video_put(s, L::max_transform_hierarchy_depth_intra, u(sps.max_th_depth_intra));
  ok &= video_put(s, L::scalingListEnable, b(sps.scaling_list_enabled));
  ok &= video_put(s, L::amp_enable_flag, b(sps.amp));
  ok &= video_put(s, L::sample_adaptive_offset_enabled_flag, b(sps.sao));
  ok &= video_put(s, L::pcm_enabled_flag, b(sps.pcm));
  if (sps.pcm) {
    ok &= video_put(s, L::pcm_sample_bit_depth_luma, u(sps.pcm_bit_depth_luma));
    ok &= video_put(s, L::pcm_sample_bit_depth_chroma, u(sps.pcm_bit_depth_chroma));
    ok &= video_put(s, L::log2_min_pcm_luma_coding_block_size, u(sps.log2_min_pcm));
    ok &= video_put(s, L::log2_max_pcm_luma_coding_block_size, u(sps.log2_max_pcm));
    ok &= video_put(s, L::pcm_loop_filter_disabled_flag, b(sps.pcm_loop_filter_disabled));
  }
  ok &= video_put(s, L::sps_temporal_mvp_enabled_flag, b(sps.temporal_mvp));
  ok &= video_put(s, L::strong_intra_smoothing_enabled_flag, b(sps.strong_intra_smoothing));
  // The picture parameter set
  ok &= video_put(s, L::dependent_slice_segments_enabled_flag, b(pps.dependent_slice_segments));
  ok &= video_put(s, L::output_flag_present_flag, b(pps.output_flag_present));
  ok &= video_put(s, L::num_extra_slice_header_bits, u(pps.num_extra_slice_header_bits));
  ok &= video_put(s, L::sign_data_hiding_enabled_flag, b(pps.sign_data_hiding));
  ok &= video_put(s, L::cabac_init_present_flag, b(pps.cabac_init_present));
  ok &= video_put(s, L::num_ref_idx_l0_default_active, u(pps.num_ref_idx_default[0]));
  ok &= video_put(s, L::num_ref_idx_l1_default_active, u(pps.num_ref_idx_default[1]));
  ok &= video_put(s, L::init_qp, u(pps.init_qp));
  ok &= video_put(s, L::constrained_intra_pred_flag, b(pps.constrained_intra_pred));
  ok &= video_put(s, L::transform_skip_enabled_flag, b(pps.transform_skip));
  ok &= video_put(s, L::cu_qp_delta_enabled_flag, b(pps.cu_qp_delta_enabled));
  ok &= video_put(s, L::diff_cu_qp_delta_depth, u(pps.diff_cu_qp_delta_depth));
  ok &= put_signed8(s, L::pps_cb_qp_offset, pps.cb_qp_offset);
  ok &= put_signed8(s, L::pps_cr_qp_offset, pps.cr_qp_offset);
  ok &= put_signed8(s, L::pps_beta_offset, pps.beta_offset_div2 * 2);
  ok &= put_signed8(s, L::pps_tc_offset, pps.tc_offset_div2 * 2);
  ok &= video_put(s, L::pps_slice_chroma_qp_offsets_present_flag, b(pps.slice_chroma_qp_offsets_present));
  ok &= video_put(s, L::weighted_pred_flag, b(pps.weighted_pred));
  ok &= video_put(s, L::weighted_bipred_flag, b(pps.weighted_bipred));
  ok &= video_put(s, L::transquant_bypass_enabled_flag, b(pps.transquant_bypass));
  ok &= video_put(s, L::tiles_enabled_flag, b(pps.tiles_enabled));
  ok &= video_put(s, L::entropy_coding_sync_enabled_flag, b(pps.entropy_coding_sync));
  ok &= video_put(s, L::num_tile_columns, pps.tiles_enabled ? u(pps.num_tile_cols) : 1u);
  ok &= video_put(s, L::num_tile_rows, pps.tiles_enabled ? u(pps.num_tile_rows) : 1u);
  ok &= video_put(s, L::loop_filter_across_tiles_enabled_flag, b(pps.loop_filter_across_tiles));
  ok &= video_put(s, L::loop_filter_across_slices_enabled_flag, b(pps.loop_filter_across_slices));
  ok &= video_put(s, L::deblocking_filter_control_present_flag, b(pps.deblocking_control_present));
  ok &= video_put(s, L::deblocking_filter_override_enabled_flag, b(pps.deblocking_override_enabled));
  ok &= video_put(s, L::pps_deblocking_filter_disabled_flag, b(pps.deblocking_disabled));
  ok &= video_put(s, L::lists_modification_present_flag, b(pps.lists_modification_present));
  ok &= video_put(s, L::log2_parallel_merge_level, u(pps.log2_parallel_merge_level));
  ok &= video_put(s, L::slice_segment_header_extension_present_flag, b(pps.slice_header_extension_present));
  // The references by engine index
  uint16_t long_term = 0;
  uint8_t diffs[kHevcPictureIndices * 2] = {};
  for (uint32_t k = 0; k < o.ref_count; ++k) {
    const uint32_t index = p.ref_index[k];
    if (index >= kHevcPictureIndices || index == p.current_index) [[unlikely]] return false;
    const int diff = o.poc - o.refs[k].poc;
    if (diff < -32768 || diff > 32767) [[unlikely]] return false;
    const uint16_t d = static_cast<uint16_t>(static_cast<int16_t>(diff));
    diffs[index * 2] = static_cast<uint8_t>(d);
    diffs[index * 2 + 1] = static_cast<uint8_t>(d >> 8);
    if (o.refs[k].is_long) long_term = static_cast<uint16_t>(long_term | (0x8000u >> index));
  }
  ok &= video_put(s, L::num_ref_frames, o.ref_count);
  ok &= video_put(s, L::longtermflag, long_term);
  ok &= video_put_bytes(s, L::RefDiffPicOrderCnts, ConstByteView(diffs, sizeof(diffs)));
  // RefPicListTemp0 and RefPicListTemp1 (8-8, 8-10): the current sets, repeated, as engine indices.
  uint8_t set0[3 * h265::kMaxRefs], set1[3 * h265::kMaxRefs];
  uint32_t total = 0;
  const auto index_of = [&](uint8_t ref, uint8_t* out) {
    if (ref >= o.ref_count) [[unlikely]] return false;
    *out = p.ref_index[ref];
    return true;
  };
  for (uint32_t i = 0; i < o.st_before_count && i < h265::kMaxRefs; ++i) ok &= index_of(o.st_before[i], &set0[total++]);
  for (uint32_t i = 0; i < o.st_after_count && i < h265::kMaxRefs; ++i) ok &= index_of(o.st_after[i], &set0[total++]);
  for (uint32_t i = 0; i < o.lt_count && i < h265::kMaxRefs; ++i) ok &= index_of(o.lt_curr[i], &set0[total++]);
  if (!ok) [[unlikely]] return false;
  uint32_t n1 = 0;
  for (uint32_t i = 0; i < o.st_after_count && i < h265::kMaxRefs; ++i) set1[n1++] = p.ref_index[o.st_after[i]];
  for (uint32_t i = 0; i < o.st_before_count && i < h265::kMaxRefs; ++i) set1[n1++] = p.ref_index[o.st_before[i]];
  for (uint32_t i = 0; i < o.lt_count && i < h265::kMaxRefs; ++i) set1[n1++] = p.ref_index[o.lt_curr[i]];
  uint8_t list0[16] = {}, list1[16] = {};
  if (total > 0) {
    for (uint32_t i = 0; i < 16; ++i) {
      list0[i] = set0[i % total];
      list1[i] = set1[i % total];
    }
  }
  ok &= video_put_bytes(s, L::initreflistidxl0, ConstByteView(list0, 16));
  ok &= video_put_bytes(s, L::initreflistidxl1, ConstByteView(list1, 16));
  // The picture
  ok &= video_put(s, L::IDR_picture_flag, b(h265::is_idr(sh.nal_type)));
  ok &= video_put(s, L::RAP_picture_flag, b(h265::is_irap(sh.nal_type)));
  ok &= video_put(s, L::curr_pic_idx, p.current_index);
  ok &= video_put(s, L::pattern_id, 0);
  ok &= video_put(s, L::sw_hdr_skip_length, 0);
  // What the engine needs to read the slice headers past the reference picture sets it is not given
  ok &= video_put(s, L::separate_colour_plane_flag, 0);
  ok &= video_put(s, L::log2_max_pic_order_cnt_lsb_minus4, u(sps.log2_max_poc_lsb - 4));
  ok &= video_put(s, L::num_short_term_ref_pic_sets, u(sps.num_st_rps));
  ok &= video_put(s, L::num_long_term_ref_pics_sps, sps.long_term_ref_pics_present ? u(sps.num_lt_sps) : 0u);
  ok &= video_put(s, L::bBitParsingDisable, 0);
  ok &= video_put(s, L::num_delta_pocs_of_rps_idx, sh.st_rps_sps_flag ? 0u : u(sh.num_delta_pocs_ref_rps_idx));
  ok &= video_put(s, L::long_term_ref_pics_present_flag, b(sps.long_term_ref_pics_present));
  ok &= video_put(s, L::num_bits_short_term_ref_pics_in_slice, sh.st_rps_sps_flag ? 0u : u(sh.st_rps_bits));
  // v1: the range extension fields at their values for a sequence without the tools, the filter buffer partitions
  ByteView v1, ext, v3;
  ok &= s.try_subview(L::v1.offset, V1::kSize, &v1);
  ok &= s.try_subview(L::v3.offset, V3::kSize, &v3);
  if (!ok) [[unlikely]] return false;
  ok &= v1.try_subview(V1::hevc_main10_444_ext.offset, X::kSize, &ext);
  if (!ok) [[unlikely]] return false;
  ok &= video_put(ext, X::log2MaxTransformSkipSize, u(pps.log2_max_transform_skip - 2));
  ok &= video_put(ext, X::HevcFltAboveOffset, p.buffers.filter_above);
  ok &= video_put(ext, X::HevcSaoAboveOffset, p.buffers.sao_above);
  ok &= video_put(v1, V1::error_recovery_start_pos, 0);   // from the start of the frame
  // v3: frame kick mode (no slice level decoding), the slice edge partition
  ok &= video_put(v3, V3::slice_decoding_enable, 0);
  ok &= video_put(v3, V3::HevcSliceEdgeOffset, p.buffers.slice_edge);
  return ok;
}

// --- the decoder

NvTegraHevcDecoder::NvTegraHevcDecoder(allocators::IAllocator& allocator, SharedPointer<NvTegraNvdecLink> link, const DecoderConfig& config)
    : config_(config), cpu_(allocator), session_(util::move(link)), out_(allocator) {}

bool NvTegraHevcDecoder::prepare() {
  if (config_.codec != VideoCodec::Hevc) [[unlikely]] {
    error_ = NvTegraNvdecSession::Error::Closed;
    return false;
  }
  error_ = session_.open();
  if (error_ != NvTegraNvdecSession::Error::None) [[unlikely]] return false;
  prepared_ = true;   // (before the record is read: accepts() may be asked from then on)
  cpu_.set_offload(this);
  // An MP4's hvcC record (its parameter sets, and length-prefixed NAL units from then on); without one, an Annex B stream.
  if (!config_.codec_config.empty() && !cpu_.configure(config_.codec_config)) [[unlikely]] {
    prepared_ = false;
    session_.close();
    error_ = NvTegraNvdecSession::Error::Closed;
    return false;
  }
  return true;
}

void NvTegraHevcDecoder::forget_indices() {
  for (IndexState& i : indices_) i = IndexState();
}

void NvTegraHevcDecoder::reset() {
  cpu_.reset();
  forget_indices();
  on_cpu_ = false;
}

bool NvTegraHevcDecoder::accepts(const h265::Sps& sps, const h265::Pps& pps) {
  if (prepared_ && nvdec_hevc_supported(sps, pps)) {
    on_cpu_ = false;
    return true;
  }
  // Decoded on the CPU (asked at every picture: counted once per run of refused pictures). The engine's surfaces no longer hold the references.
  if (!on_cpu_) ++engine_stats_.cpu_sequences;
  on_cpu_ = true;
  forget_indices();
  return false;
}

// A reference the engine did not decode: its index's surface becomes mid-grey (as H.265 8.3.3 makes an unavailable reference) with no motion.
bool NvTegraHevcDecoder::stand_in(uint32_t index) {
  const NvTegraHevcBufferSizes sizes = nvdec_hevc_buffer_sizes(buffer_width_, buffer_height_);
  NvTegraBuffer* surface = session_.surface(index);
  NvTegraBuffer* motion = session_.buffer(kBufferColMv, sizes.col_mv);   // (the picture's: run_picture() made it this size)
  ByteView region;
  if (surface == nullptr || motion == nullptr || !motion->view().try_subview(sizes.col_mv_picture * index, sizes.col_mv_picture, &region)) [[unlikely]] {
    return false;
  }
  surface->view().fill(kGrey);
  surface->clean();
  motion->invalidate();
  region.fill(0);
  motion->clean();
  ++engine_stats_.missing_references;
  return true;
}

bool NvTegraHevcDecoder::assign_indices(const h265::OffloadPicture& o, NvTegraHevcPicture* p) {
  if (o.ref_count > kHevcPictureIndices - 1) [[unlikely]] return false;   // (a buffer of more than 16 pictures: not a conforming stream)
  bool live[kHevcPictureIndices] = {};
  bool missing[h265::kMaxRefs] = {};
  for (uint32_t k = 0; k < o.ref_count; ++k) {
    const h265::OffloadReference& r = o.refs[k];
    missing[k] = true;
    for (uint32_t i = 0; i < kHevcPictureIndices; ++i) {
      if (indices_[i].slot == r.slot && indices_[i].poc == r.poc && !live[i]) {
        p->ref_index[k] = static_cast<uint8_t>(i);
        live[i] = true;
        missing[k] = false;
        break;
      }
    }
  }
  // Every index no reference holds is free: the current picture takes the first, each missing reference one of the others.
  const auto take = [&]() -> int {
    for (uint32_t i = 0; i < kHevcPictureIndices; ++i) {
      if (!live[i]) {
        live[i] = true;
        indices_[i] = IndexState();
        return static_cast<int>(i);
      }
    }
    return -1;
  };
  const int current = take();
  if (current < 0) [[unlikely]] return false;
  p->current_index = static_cast<uint32_t>(current);
  for (uint32_t k = 0; k < o.ref_count; ++k) {
    if (!missing[k]) continue;
    const int index = take();
    if (index < 0 || !stand_in(static_cast<uint32_t>(index))) [[unlikely]] return false;
    indices_[index].slot = o.refs[k].slot;
    indices_[index].poc = o.refs[k].poc;
    p->ref_index[k] = static_cast<uint8_t>(index);
  }
  return true;
}

bool NvTegraHevcDecoder::gather_slices(const h265::OffloadPicture& o, uint32_t* stream_bytes) {
  const uint64_t count = o.slices.size();
  if (count == 0 || count >= 0xFFFFFFFFu) [[unlikely]] return false;
  uint64_t total = 0;
  for (const ConstByteView& nal : o.slices) {
    if (nal.empty() || nal.size() > 0xFFFFFFFFull - sizeof(kHevcStartCode) - total) [[unlikely]] return false;
    total += sizeof(kHevcStartCode) + nal.size();
  }
  if (session_.reserve(total, static_cast<uint32_t>(count + 1)) != NvTegraNvdecSession::Error::None) [[unlikely]] return false;
  const ByteView data = session_.slice_data();
  const ByteView offsets = session_.slice_offsets();
  uint64_t at = 0, index = 0;
  for (const ConstByteView& nal : o.slices) {
    put_le32(offsets, index++, static_cast<uint32_t>(at));
    if (!data.subview(at, sizeof(kHevcStartCode)).copy_from(ConstByteView(kHevcStartCode, sizeof(kHevcStartCode)))) [[unlikely]] return false;
    at += sizeof(kHevcStartCode);
    if (!data.subview(at, nal.size()).copy_from(nal)) [[unlikely]] return false;
    at += nal.size();
  }
  put_le32(offsets, index, static_cast<uint32_t>(at));
  *stream_bytes = static_cast<uint32_t>(total);
  return true;
}

void NvTegraHevcDecoder::read_back(const h265::OffloadPicture& o, const NvTegraBuffer& surface) {
  const NvTegraNvdecSurface& layout = session_.layout();
  if (o.stride[0] <= 0 || o.stride[1] <= 0 || o.stride[2] <= 0) [[unlikely]] return;
  const uint32_t width = static_cast<uint32_t>(o.sps->width), height = static_cast<uint32_t>(o.sps->height);
  const uint64_t stride_y = static_cast<uint64_t>(o.stride[0]), stride_u = static_cast<uint64_t>(o.stride[1]), stride_v = static_cast<uint64_t>(o.stride[2]);
  const ConstByteView source = surface.view();
  for (uint32_t y = 0; y < height; ++y) {
    ConstByteView from;
    ByteView to;
    if (!source.try_subview(uint64_t{y} * layout.pitch, width, &from) || !o.plane[0].try_subview(y * stride_y, width, &to)) [[unlikely]] return;
    (void)to.copy_from(from);
  }
  const uint32_t chroma_width = (width + 1) / 2, chroma_height = (height + 1) / 2;
  for (uint32_t y = 0; y < chroma_height; ++y) {
    ConstByteView from;
    ByteView cb, cr;
    if (!source.try_subview(layout.chroma_offset + uint64_t{y} * layout.pitch, uint64_t{chroma_width} * 2, &from) ||
        !o.plane[1].try_subview(y * stride_u, chroma_width, &cb) || !o.plane[2].try_subview(y * stride_v, chroma_width, &cr)) [[unlikely]] {
      return;
    }
    for (uint32_t x = 0; x < chroma_width; ++x) {
      cb[x] = from[2 * x];
      cr[x] = from[2 * x + 1];
    }
  }
}

bool NvTegraHevcDecoder::decode_picture(const h265::OffloadPicture& o) {
  NvTegraNvdecSession::Use use(session_);
  if (!use.ok() || !run_picture(o)) [[unlikely]] {
    ++engine_stats_.failed;
    return false;
  }
  ++engine_stats_.pictures;
  return true;
}

bool NvTegraHevcDecoder::run_picture(const h265::OffloadPicture& o) {
  if (o.sps == nullptr || o.pps == nullptr || o.first == nullptr || o.ref_count > static_cast<uint32_t>(h265::kMaxRefs)) [[unlikely]] return false;
  const h265::Sps& sps = *o.sps;
  if (!nvdec_hevc_supported(sps, *o.pps)) [[unlikely]] return false;
  const uint32_t width = static_cast<uint32_t>(sps.width), height = static_cast<uint32_t>(sps.height);
  const Optional<NvTegraNvdecSurface> layout = nvdec_hevc_surface(width, height);
  if (!layout) [[unlikely]] return false;
  if (!(session_.layout() == *layout)) {
    forget_indices();   // (new surfaces hold nothing)
    if (session_.set_layout(*layout) != NvTegraNvdecSession::Error::None) [[unlikely]] return false;
  }
  NvTegraHevcPicture p;
  p.picture = &o;
  p.surface = *layout;
  p.buffers = nvdec_hevc_buffer_sizes(width, height);
  NvTegraBuffer* motion = session_.buffer(kBufferColMv, p.buffers.col_mv);
  NvTegraBuffer* filter = session_.buffer(kBufferFilter, p.buffers.filter);
  NvTegraBuffer* scaling = session_.buffer(kBufferScaling, kHevcScalingListBytes);
  NvTegraBuffer* tiles = session_.buffer(kBufferTiles, kHevcTileTableBytes);
  if (motion == nullptr || filter == nullptr || scaling == nullptr || tiles == nullptr) [[unlikely]] {
    forget_indices();   // (a buffer made anew lost the motion it held)
    buffer_width_ = buffer_height_ = 0;
    return false;
  }
  if (width != buffer_width_ || height != buffer_height_) {
    // A new size: the motion of the old one means nothing (the pictures that had it are on other surfaces now).
    motion->view().fill(0);
    filter->view().fill(0);
    motion->clean();
    filter->clean();
    buffer_width_ = width;
    buffer_height_ = height;
  }
  // The current picture's index is no reference's: free until the job has finished.
  if (!assign_indices(o, &p)) [[unlikely]] return false;
  if (!gather_slices(o, &p.stream_bytes)) [[unlikely]] return false;
  const h265::ScalingList& list = o.pps->scaling_list_present ? o.pps->scaling : sps.scaling;
  if (!nvdec_hevc_scaling_list(list, scaling->view()) || !nvdec_hevc_tile_sizes(sps, *o.pps, tiles->view())) [[unlikely]] return false;
  if (!nvdec_hevc_picture_setup(p, session_.picture_setup())) [[unlikely]] return false;
  NvTegraBuffer* target = session_.surface(p.current_index);
  if (target == nullptr) [[unlikely]] return false;

  // The surface of each engine index: the reference's, or the current picture's for an index that holds none.
  NvTegraBuffer* by_index[kHevcPictureIndices];
  for (NvTegraBuffer*& s : by_index) s = target;
  for (uint32_t k = 0; k < o.ref_count; ++k) {
    NvTegraBuffer* surface = session_.surface(p.ref_index[k]);
    if (surface == nullptr) [[unlikely]] return false;
    by_index[p.ref_index[k]] = surface;
  }
  const auto at = [this](const NvTegraBuffer* buffer) { return nvdec_address(session_.address(*buffer)); };
  const Optional<uint32_t> setup = at(session_.setup_buffer()), slices = at(session_.slice_buffer()), offsets = at(session_.offset_buffer());
  const Optional<uint32_t> col_mv = at(motion), filter_address = at(filter), scaling_address = at(scaling), tile_address = at(tiles);
  const Optional<uint32_t> sao = nvdec_address(session_.address(*filter) + uint64_t{p.buffers.sao} * kNvdecAlignment);
  if (!setup || !slices || !offsets || !col_mv || !filter_address || !scaling_address || !tile_address || !sao) [[unlikely]] return false;
  NvTegraNvdecMethod methods[13 + 2 * kHevcPictureIndices];
  uint32_t n = 0;
  methods[n++] = {M::kSetApplicationId, F::kSetApplicationIdIdHevc};
  methods[n++] = {M::kSetControlParams, nvdec_control_params(F::kSetControlParamsCodecTypeHevc)};
  methods[n++] = {M::kSetDrvPicSetupOffset, *setup};
  methods[n++] = {M::kSetInBufBaseOffset, *slices};
  methods[n++] = {M::kSetSliceOffsetsBufOffset, *offsets};
  methods[n++] = {M::kSetColocDataOffset, *col_mv};
  methods[n++] = {M::kHevcSetScalingListOffset, *scaling_address};
  methods[n++] = {M::kHevcSetTileSizesOffset, *tile_address};
  methods[n++] = {M::kHevcSetFilterBufferOffset, *filter_address};
  methods[n++] = {M::kHevcSetSaoBufferOffset, *sao};
  for (uint32_t i = 0; i < kHevcPictureIndices; ++i) {
    const uint64_t base = session_.address(*by_index[i]);
    const Optional<uint32_t> luma = nvdec_address(base), chroma = nvdec_address(base + layout->chroma_offset);
    if (!luma || !chroma) [[unlikely]] return false;
    methods[n++] = {M::kSetPictureLumaOffset0 + 4 * i, *luma};
    methods[n++] = {M::kSetPictureChromaOffset0 + 4 * i, *chroma};
  }
  methods[n++] = {M::kSetPictureIndex, picture_index_++};
  scaling->clean();
  tiles->clean();
  NvTegraBuffer* const written[3] = {target, motion, filter};
  NvTegraNvdecStatus status;
  if (session_.run(ArrayView<const NvTegraNvdecMethod>(methods, n), ArrayView<NvTegraBuffer* const>(written, 3), &status) !=
      NvTegraNvdecSession::Error::None) [[unlikely]] {
    return false;
  }
  last_status_ = status;
  if (!status.clean()) [[unlikely]] ++engine_stats_.damaged;
  read_back(o, *target);
  indices_[p.current_index].slot = o.slot;
  indices_[p.current_index].poc = o.poc;
  return true;
}

SubmitResult NvTegraHevcDecoder::submit(const VideoPacket& packet) {
  if (!prepared_ || !session_.is_open()) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (cpu_.ready()) return SubmitResult::Full;
  if (!cpu_.decode(packet.data, packet.pts_us)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

bool NvTegraHevcDecoder::receive(VideoFrame* frame) {
  if (!prepared_ || !session_.is_open()) [[unlikely]] return false;
  VideoFrame in;
  if (!cpu_.receive(&in)) return false;
  if (!out_.allocate({in.format.width, in.format.height, config_.output}) || !convert_frame(in, out_)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  *frame = out_.frame(in.pts_us, in.keyframe);
  frame->limited_range = in.limited_range && config_.output != PixelFormat::Bgra8888;
  ++stats_.frames;
  return true;
}

VideoFormat NvTegraHevcDecoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics NvTegraHevcDecoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += engine_stats_.failed + engine_stats_.damaged;
  return s;
}

}  // namespace hardware::nv_tegra
