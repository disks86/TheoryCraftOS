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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVp.hpp"

namespace hardware::nv_kepler {

namespace mf = nv_memfifo;
using S = NvKeplerStatus;

namespace {

constexpr uint32_t mb(uint32_t x) { return (x + 15) >> 4; }
constexpr uint32_t mb_half(uint32_t x) { return (x + 31) >> 5; }
constexpr uint64_t align_up(uint64_t x, uint64_t a) { return (x + a - 1) & ~(a - 1); }

void put8(ByteView v, uint32_t at, uint32_t value) { v[at] = static_cast<uint8_t>(value); }
void put16(ByteView v, uint32_t at, uint32_t value) {
  v[at] = static_cast<uint8_t>(value);
  v[at + 1] = static_cast<uint8_t>(value >> 8);
}
void put32(ByteView v, uint32_t at, uint32_t value) {
  for (uint32_t k = 0; k < 4; ++k) v[at + k] = static_cast<uint8_t>(value >> (8 * k));
}
uint32_t get32(ConstByteView v, uint32_t at) {
  return uint32_t{v[at]} | uint32_t{v[at + 1]} << 8 | uint32_t{v[at + 2]} << 16 | uint32_t{v[at + 3]} << 24;
}
uint32_t get16(ConstByteView v, uint32_t at) { return uint32_t{v[at]} | uint32_t{v[at + 1]} << 8; }

// A GPU address in the 256-byte units of the methods (Video.md 3).
[[nodiscard]] bool units(uint64_t address, uint32_t* out) {
  if ((address & 0xff) != 0 || (address >> 8) > 0xffffffffull) [[unlikely]] return false;
  *out = static_cast<uint32_t>(address >> 8);
  return true;
}

constexpr bool is_mpeg(NvKeplerVpCodec c) { return c == NvKeplerVpCodec::Mpeg1 || c == NvKeplerVpCodec::Mpeg2; }
constexpr bool valid_codec(NvKeplerVpCodec c) { return static_cast<uint32_t>(c) <= static_cast<uint32_t>(NvKeplerVpCodec::H264); }

// The six plane offsets of the VP picture parameters (6.2): 0, y2, 0, cbcr, cbcr2, cbcr.
void put_planes(ByteView v, uint32_t at, const NvKeplerVpLayout& l) {
  const uint32_t planes[6] = {0, l.y2, 0, l.cbcr, l.cbcr2, l.cbcr};
  for (uint32_t i = 0; i < 6; ++i) put32(v, at + 4 * i, planes[i]);
}

[[nodiscard]] bool burst(mf::NvMemFifoPushWriter& push, uint32_t method, ArrayView<const uint32_t> words) {
  return push.increasing(kNvKeplerVpSubchannel, method, words);
}

// The semaphore words (0x0240-0x0248) when there is one, then EXECUTE.
[[nodiscard]] bool execute(mf::NvMemFifoPushWriter& push, const NvKeplerVpSemaphore& s) {
  if (s.address == 0) return push.method(kNvKeplerVpSubchannel, vpm::kExecute, 0);
  const uint32_t words[3] = {static_cast<uint32_t>(s.address >> 32) & 0xff, static_cast<uint32_t>(s.address), s.payload};
  return burst(push, vpm::kSemaphoreHigh, ArrayView<const uint32_t>(words, 3)) &&
         push.method(kNvKeplerVpSubchannel, vpm::kExecute, vpm::kExecuteRelease);
}
[[nodiscard]] bool semaphore_valid(const NvKeplerVpSemaphore& s) { return s.address == 0 || ((s.address & 3) == 0 && (s.address >> 40) == 0); }

// Runs `emit` and rewinds the writer when it fails: a burst is written whole or not at all.
template <typename Emit>
[[nodiscard]] S whole(mf::NvMemFifoPushWriter& push, Emit&& emit) {
  const uint64_t mark = push.size();
  if (emit()) return S::Ok;
  (void)push.rewind(mark);
  return S::OutOfMemory;
}

}  // namespace

NvKeplerVpLimits nvk_vp_limits(NvKeplerVpCodec codec) {
  switch (codec) {
    case NvKeplerVpCodec::Mpeg1:
    case NvKeplerVpCodec::Mpeg2: return {4032, 4048, 65536, 2};
    case NvKeplerVpCodec::Vc1: return {2048, 2048, 8190, 2};
    case NvKeplerVpCodec::H264: return {4032, 4080, 65536, kNvKeplerVpMaxH264References};
  }
  return {};
}

S nvk_vp_layout(NvKeplerVpCodec codec, uint32_t width, uint32_t height, uint32_t max_references, NvKeplerVpLayout* out) {
  if (out == nullptr || !valid_codec(codec)) [[unlikely]] return S::BadArgument;
  const NvKeplerVpLimits limits = nvk_vp_limits(codec);
  if (width == 0 || height == 0 || width > limits.max_width || height > limits.max_height) [[unlikely]] return S::BadArgument;
  if (uint64_t{mb(width)} * mb(height) > limits.max_macroblocks) [[unlikely]] return S::BadArgument;
  if (is_mpeg(codec) && (width & 15) != 0) [[unlikely]] return S::BadArgument;
  if (max_references == 0 || max_references > limits.max_references) [[unlikely]] return S::BadArgument;
  NvKeplerVpLayout l;
  l.codec = codec;
  l.width = width;
  l.height = height;
  l.mb_width = mb(width);
  l.mb_height = mb(height);
  l.max_references = max_references;
  l.bitstream_bytes = kNvKeplerVpBitstreamStep;
  const uint64_t inter = align_up(uint64_t{width} * height * 2, kNvKeplerVpIntermediateAlign);
  l.intermediate_bytes = inter > 4 * l.bitstream_bytes ? inter : 4 * l.bitstream_bytes;
  l.bucket_units = is_mpeg(codec) ? 0 : l.mb_width * 3;
  const uint32_t a64 = static_cast<uint32_t>(align_up(height, 64));
  l.ref_stride = uint64_t{l.mb_width} * 16 * (uint64_t{mb_half(height)} * 32 + a64 / 2);
  l.y2 = mb_half(height) * l.mb_width;
  l.cbcr = 2 * l.y2;
  l.cbcr2 = l.cbcr + l.mb_width * (a64 >> 6);
  l.tmp_offset = l.ref_stride * (uint64_t{max_references} + 2);
  if (codec == NvKeplerVpCodec::H264) {
    l.tmp_stride = uint64_t{16} * mb_half(width) * a64 * 3 / 2;
    l.tmp_bytes = l.tmp_stride * (uint64_t{max_references} + 1);
  } else if (codec == NvKeplerVpCodec::Vc1) {
    l.tmp_bytes = uint64_t{l.mb_height} * 16 * l.mb_width * 16;
  }
  l.reference_bytes = l.tmp_offset + l.tmp_bytes;
  l.bitplane = codec != NvKeplerVpCodec::H264;
  *out = l;
  return S::Ok;
}

S nvk_vp_fit_stream(NvKeplerVpLayout& layout, uint64_t stream_bytes, bool* grown) {
  if (grown == nullptr || stream_bytes == 0 || stream_bytes > 0xffffff) [[unlikely]] return S::BadArgument;
  *grown = false;
  const uint64_t need = kNvKeplerVpStream + stream_bytes + kNvKeplerVpStreamSlack;
  if (need <= layout.bitstream_bytes) return S::Ok;
  layout.bitstream_bytes = align_up(need, kNvKeplerVpBitstreamStep);
  if (layout.intermediate_bytes < 4 * layout.bitstream_bytes) layout.intermediate_bytes = 4 * layout.bitstream_bytes;
  *grown = true;
  return S::Ok;
}

S nvk_vp_inter_sizes(const NvKeplerVpLayout& layout, uint32_t slices, NvKeplerVpInterSizes* out) {
  if (out == nullptr || slices == 0) [[unlikely]] return S::BadArgument;
  const bool h264 = layout.codec == NvKeplerVpCodec::H264;
  if (slices > (h264 ? kNvKeplerVpMaxSlices : 0xfffu)) [[unlikely]] return S::BadArgument;
  const uint32_t counted = h264 ? slices : 1;   // MPEG-1/2 and VC-1 keep one slice record (Video.md 4)
  NvKeplerVpInterSizes s;
  s.slice_units = (kNvKeplerVpSliceRecordBytes * counted) >> 8;
  s.bucket_units = layout.bucket_units;
  const uint64_t total = layout.intermediate_bytes >> 8;
  const uint64_t used = uint64_t{s.slice_units} + s.bucket_units;
  // The ring's byte size goes into a 32-bit method (5.4: ring_size << 8).
  if (total <= used || total - used > 0xffffffu) [[unlikely]] return S::BadArgument;
  s.ring_units = static_cast<uint32_t>(total - used);
  *out = s;
  return S::Ok;
}

// ---- Bitstream buffer contents ----

S nvk_vp_bsp_mpeg12(ByteView picture, const NvKeplerVpLayout& layout, const NvKeplerVpMpeg12Picture& p) {
  if (picture.size() < 0x100 || !is_mpeg(layout.codec)) [[unlikely]] return S::BadArgument;
  if (p.picture_structure < 1 || p.picture_structure > 3 || p.picture_coding_type < 1 || p.picture_coding_type > 4 ||
      p.intra_dc_precision > 3) [[unlikely]]
    return S::BadArgument;
  for (const auto& dir : p.f_code)
    for (const uint8_t f : dir)
      if (f > 15) [[unlikely]] return S::BadArgument;
  ByteView v = picture.first(0x100);
  v.fill(0);
  put16(v, 0x00, layout.width);
  put16(v, 0x02, layout.height);
  put8(v, 0x04, p.picture_structure);
  put8(v, 0x05, p.picture_coding_type);
  put8(v, 0x06, p.intra_dc_precision);
  put8(v, 0x07, p.frame_pred_frame_dct);
  put8(v, 0x08, p.concealment_motion_vectors);
  put8(v, 0x09, p.intra_vlc_format);
  put8(v, 0x0c, p.f_code[0][0] + 1u);
  put8(v, 0x0d, p.f_code[0][1] + 1u);
  put8(v, 0x0e, p.f_code[1][0] + 1u);
  put8(v, 0x0f, p.f_code[1][1] + 1u);
  return S::Ok;
}

S nvk_vp_bsp_vc1(ByteView picture, const NvKeplerVpLayout& layout, const NvKeplerVpVc1Picture& p) {
  if (picture.size() < 0x100 || layout.codec != NvKeplerVpCodec::Vc1 || p.profile > 2) [[unlikely]] return S::BadArgument;
  ByteView v = picture.first(0x100);
  v.fill(0);
  put16(v, 0x00, layout.width);
  put16(v, 0x02, layout.height);
  const uint8_t bytes[] = {p.profile,   p.postprocflag, p.pulldown,  p.interlace,    p.tfcntrflag,  p.finterpflag,
                           p.psf,       0,              p.multires,  p.syncmarker,   p.rangered,    p.maxbframes,
                           p.dquant,    p.panscan_flag, p.refdist_flag, p.quantizer, p.extended_mv, p.extended_dmv,
                           p.overlap,   p.vstransform};
  for (uint32_t i = 0; i < sizeof(bytes); ++i) put8(v, 0x04 + i, bytes[i]);
  return S::Ok;
}

S nvk_vp_bsp_h264(ByteView picture, const NvKeplerVpLayout& layout, const NvKeplerVpH264Picture& p) {
  if (picture.size() < 0x100 || layout.codec != NvKeplerVpCodec::H264) [[unlikely]] return S::BadArgument;
  if (p.chroma_format_idc > 3 || p.log2_max_frame_num_minus4 > 12 || p.pic_order_cnt_type > 2 || p.log2_max_pic_order_cnt_lsb_minus4 > 12 ||
      p.num_ref_idx_l0_active_minus1 > 31 || p.num_ref_idx_l1_active_minus1 > 31 || p.weighted_bipred_idc > 2 ||
      p.pic_init_qp_minus26 < -26 || p.pic_init_qp_minus26 > 25) [[unlikely]]
    return S::BadArgument;
  ByteView v = picture.first(0x100);
  v.fill(0);
  const uint32_t words[] = {p.chroma_format_idc,
                            p.log2_max_frame_num_minus4,
                            p.pic_order_cnt_type,
                            p.log2_max_pic_order_cnt_lsb_minus4,
                            p.delta_pic_order_always_zero,
                            p.frame_mbs_only,
                            p.direct_8x8_inference,
                            layout.mb_width,
                            layout.mb_height,
                            p.entropy_coding_mode,
                            p.bottom_field_pic_order_in_frame_present,
                            0,
                            0,
                            0,
                            p.num_ref_idx_l0_active_minus1,
                            p.num_ref_idx_l1_active_minus1,
                            p.weighted_pred,
                            p.weighted_bipred_idc,
                            static_cast<uint32_t>(static_cast<int32_t>(p.pic_init_qp_minus26)),
                            p.deblocking_filter_control_present,
                            p.redundant_pic_cnt_present,
                            p.transform_8x8_mode,
                            p.mb_adaptive_frame_field && !p.field_pic};
  for (uint32_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) put32(v, 4 * i, words[i]);
  put8(v, 0x5c, p.field_pic);
  put8(v, 0x5d, p.field_pic && p.bottom_field);
  return S::Ok;
}

S nvk_vp_stream_parameters(ByteView parameters, uint32_t stream_bytes) {
  if (parameters.size() < 0x100 || stream_bytes == 0 || stream_bytes > 0xffffff) [[unlikely]] return S::BadArgument;
  ByteView v = parameters.first(0x100);
  v.fill(0);
  put32(v, 0x00, stream_bytes);   // bits 31:24, the address high bits, 0: the stream starts at the 0x700 address of method 0x0708
  put32(v, 0x10, 1);
  return S::Ok;
}

uint32_t nvk_vp_end_marker(NvKeplerVpCodec codec) {
  switch (codec) {
    case NvKeplerVpCodec::Mpeg1:
    case NvKeplerVpCodec::Mpeg2: return 0xb7010000u;
    case NvKeplerVpCodec::Vc1: return 0x0a010000u;
    case NvKeplerVpCodec::H264: return 0x0b010000u;
  }
  return 0;
}

S nvk_vp_end_sequence(ByteView at, NvKeplerVpCodec codec) {
  if (at.size() < kNvKeplerVpEndBytes || !valid_codec(codec)) [[unlikely]] return S::BadArgument;
  const uint32_t marker = nvk_vp_end_marker(codec);
  put32(at, 0, marker);
  put32(at, 4, 0);
  put32(at, 8, marker);
  put32(at, 12, 0);
  return S::Ok;
}

S nvk_vp_vp_mpeg12(ByteView picture, NvKeplerVpCodec codec, const NvKeplerVpLayout& layout, const NvKeplerVpInterSizes& sizes,
                   const NvKeplerVpMpeg12Picture& p) {
  if (picture.size() < kNvKeplerVpVpPictureBytes || !is_mpeg(codec) || layout.codec != codec) [[unlikely]] return S::BadArgument;
  if (p.picture_structure < 1 || p.picture_structure > 3 || p.picture_coding_type < 1 || p.picture_coding_type > 4 ||
      p.intra_dc_precision > 3) [[unlikely]]
    return S::BadArgument;
  for (const auto& dir : p.f_code)
    for (const uint8_t f : dir)
      if (f > 15) [[unlikely]] return S::BadArgument;
  ByteView v = picture.first(kNvKeplerVpVpPictureBytes);
  v.fill(0);
  const uint32_t structure = codec == NvKeplerVpCodec::Mpeg1 ? 3u : p.picture_structure;
  put16(v, 0x00, layout.mb_width);
  put16(v, 0x02, layout.mb_height);
  put32(v, 0x04, layout.mb_width * 16);   // the width rounded up to 16
  put32(v, 0x08, layout.mb_width * 16);
  put_planes(v, 0x0c, layout);
  put32(v, 0x24, sizes.bucket_units);
  put32(v, 0x28, sizes.ring_units);
  put16(v, 0x2e, p.alternate_scan);
  put16(v, 0x30, structure < 3 && structure == 2u - (p.top_field_first ? 1u : 0u));
  put16(v, 0x32, structure);
  put16(v, 0x3a, p.picture_coding_type == 1);
  put32(v, 0x3c, p.f_code[0][0] + 1u);
  put32(v, 0x40, p.f_code[0][1] + 1u);
  put32(v, 0x44, p.f_code[1][0] + 1u);
  put32(v, 0x48, p.f_code[1][1] + 1u);
  put32(v, 0x4c, p.picture_coding_type);
  put32(v, 0x50, p.intra_dc_precision);
  put32(v, 0x54, p.q_scale_type);
  put32(v, 0x58, p.top_field_first);
  put32(v, 0x5c, p.full_pel_forward_vector);
  put32(v, 0x60, p.full_pel_backward_vector);
  if (!v.subview(0x64, 64).copy_from(ConstByteView(p.intra_matrix, 64)) ||
      !v.subview(0xa4, 64).copy_from(ConstByteView(p.non_intra_matrix, 64))) [[unlikely]]
    return S::BadArgument;
  return S::Ok;
}

S nvk_vp_vp_vc1(ByteView picture, const NvKeplerVpLayout& layout, const NvKeplerVpInterSizes& sizes, const NvKeplerVpVc1Picture& p) {
  if (picture.size() < kNvKeplerVpVpPictureBytes || layout.codec != NvKeplerVpCodec::Vc1 || p.profile > 2) [[unlikely]] return S::BadArgument;
  ByteView v = picture.first(kNvKeplerVpVpPictureBytes);
  v.fill(0);
  put32(v, 0x00, sizes.bucket_units);
  put32(v, 0x08, sizes.ring_units);
  put32(v, 0x0c, layout.mb_width * 16);
  put32(v, 0x10, layout.mb_width * 16);
  put_planes(v, 0x14, layout);
  put16(v, 0x2c, layout.width);
  put16(v, 0x2e, layout.mb_height * 16);
  put8(v, 0x30, p.profile);
  put8(v, 0x31, p.loopfilter);
  put8(v, 0x32, p.fastuvmc);
  put8(v, 0x33, p.dquant);
  put8(v, 0x34, p.overlap);
  put8(v, 0x35, p.quantizer);
  return S::Ok;
}

S nvk_vp_vp_h264(ByteView picture, const NvKeplerVpLayout& layout, const NvKeplerVpInterSizes& sizes, const NvKeplerVpH264Picture& p) {
  if (picture.size() < kNvKeplerVpVpPictureBytes || layout.codec != NvKeplerVpCodec::H264) [[unlikely]] return S::BadArgument;
  if (p.references.size() > kNvKeplerVpMaxH264References || p.target_slot > layout.max_references || p.chroma_format_idc > 3 ||
      p.log2_max_frame_num_minus4 > 12 || p.pic_order_cnt_type > 2 || p.weighted_bipred_idc > 2 || p.frame_num > 0xffff ||
      p.pic_init_qp_minus26 < -26 || p.pic_init_qp_minus26 > 25 || p.chroma_qp_index_offset < -12 || p.chroma_qp_index_offset > 12 ||
      p.second_chroma_qp_index_offset < -12 || p.second_chroma_qp_index_offset > 12) [[unlikely]]
    return S::BadArgument;
  for (const NvKeplerVpH264Reference& r : p.references) {
    if (r.slot > layout.max_references || r.top_marking > 2 || r.bottom_marking > 2) [[unlikely]] return S::BadArgument;
  }
  ByteView v = picture.first(kNvKeplerVpVpPictureBytes);
  v.fill(0);
  put16(v, 0x00, layout.mb_width);
  put16(v, 0x02, layout.mb_height);
  put32(v, 0x04, layout.mb_width * 16);
  put32(v, 0x08, layout.mb_width * 16);
  put_planes(v, 0x0c, layout);
  put32(v, 0x24, static_cast<uint32_t>(layout.tmp_stride >> 8));
  put32(v, 0x28, sizes.bucket_units);
  put32(v, 0x2c, sizes.ring_units);
  const uint32_t flags = uint32_t{p.mb_adaptive_frame_field && !p.field_pic} | uint32_t{p.direct_8x8_inference} << 1 |
                         uint32_t{p.weighted_pred} << 2 | uint32_t{p.constrained_intra_pred} << 3 | uint32_t{p.is_reference} << 4 |
                         uint32_t{p.field_pic} << 5 | uint32_t{p.field_pic && p.bottom_field} << 6 | uint32_t{p.second_field} << 7 |
                         uint32_t{p.log2_max_frame_num_minus4 & 0xfu} << 8 | uint32_t{p.chroma_format_idc & 3u} << 12 |
                         uint32_t{p.pic_order_cnt_type & 3u} << 14 | (static_cast<uint32_t>(p.pic_init_qp_minus26) & 0x3fu) << 16 |
                         (static_cast<uint32_t>(p.chroma_qp_index_offset) & 0x1fu) << 22 |
                         (static_cast<uint32_t>(p.second_chroma_qp_index_offset) & 0x1fu) << 27;
  put32(v, 0x30, flags);
  put32(v, 0x34, uint32_t{p.weighted_bipred_idc} | uint32_t{p.target_slot} << 9 | (p.frame_num & 0xffffu) << 14);   // queue index 0
  put32(v, 0x38, static_cast<uint32_t>(p.top_poc));
  put32(v, 0x3c, static_cast<uint32_t>(p.bottom_poc));
  uint32_t at = 0x40;
  uint32_t index = 1;
  for (const NvKeplerVpH264Reference& r : p.references) {
    const bool frame = !r.field_coded;   // the "is reference" bits are only filled for references decoded as frames
    const uint32_t word = index | uint32_t{r.slot} << 7 | uint32_t{frame && r.top_is_reference} << 12 |
                          uint32_t{frame && r.bottom_is_reference} << 13 | uint32_t{r.long_term} << 14 | uint32_t{r.field_coded} << 16 |
                          uint32_t{r.top_marking} << 17 | uint32_t{r.bottom_marking} << 21;
    put32(v, at, word);
    put32(v, at + 4, static_cast<uint32_t>(r.top_poc));
    put32(v, at + 8, static_cast<uint32_t>(r.bottom_poc));
    put32(v, at + 12, r.frame_idx);
    at += 16;
    ++index;
  }
  if (!v.subview(0x140, 96).copy_from(ConstByteView(&p.scaling4x4[0][0], 96)) ||
      !v.subview(0x1a0, 128).copy_from(ConstByteView(&p.scaling8x8[0][0], 128))) [[unlikely]]
    return S::BadArgument;
  return S::Ok;
}

// ---- Command words ----

S nvk_vp_bsp_command(NvKeplerVpCodec codec, uint32_t slices, uint32_t* out) {
  if (out == nullptr || !valid_codec(codec) || slices == 0) [[unlikely]] return S::BadArgument;
  const bool h264 = codec == NvKeplerVpCodec::H264;
  if (slices > (h264 ? kNvKeplerVpMaxSlices : 0xfffu)) [[unlikely]] return S::BadArgument;
  *out = static_cast<uint32_t>(codec) | (slices & 0xfffu) << 4 | ((slices >> 12) & 1u) << 20 | 1u << 17;   // watchdog on
  return S::Ok;
}

S nvk_vp_vp_command(NvKeplerVpCodec codec, uint8_t vc1_profile, uint32_t* out) {
  if (out == nullptr || !valid_codec(codec)) [[unlikely]] return S::BadArgument;
  switch (codec) {
    case NvKeplerVpCodec::Mpeg1: *out = 0x00001010; return S::Ok;
    case NvKeplerVpCodec::Mpeg2: *out = 0x00001011; return S::Ok;
    case NvKeplerVpCodec::Vc1:
      if (vc1_profile > 2) [[unlikely]] return S::BadArgument;
      if (vc1_profile == 0) [[unlikely]] return S::Unsupported;
      *out = 0x00000012;
      return S::Ok;
    case NvKeplerVpCodec::H264: *out = 0x00001113; return S::Ok;
  }
  return S::BadArgument;
}

uint32_t nvk_vp_ppp_mode(NvKeplerVpCodec codec) { return 0x1410u + static_cast<uint32_t>(codec); }

uint32_t nvk_vp_codec_select(NvKeplerVpStage stage, NvKeplerVpCodec codec) {
  if (stage == NvKeplerVpStage::Ppp) return codec == NvKeplerVpCodec::Vc1 ? 2u : 3u;
  return is_mpeg(codec) ? 1u : codec == NvKeplerVpCodec::Vc1 ? 2u : 3u;
}

// ---- Method bursts ----

S nvk_vp_bind(mf::NvMemFifoPushWriter& push, uint16_t object_class) {
  if (object_class == 0) [[unlikely]] return S::BadArgument;
  return whole(push, [&] { return push.set_object(kNvKeplerVpSubchannel, object_class); });
}

S nvk_vp_select_codec(mf::NvMemFifoPushWriter& push, NvKeplerVpStage stage, NvKeplerVpCodec codec) {
  if (!valid_codec(codec)) [[unlikely]] return S::BadArgument;
  const uint32_t words[2] = {nvk_vp_codec_select(stage, codec), 0};
  return whole(push, [&] { return burst(push, vpm::kCodecSelect, ArrayView<const uint32_t>(words, 2)); });
}

S nvk_vp_release_only(mf::NvMemFifoPushWriter& push, const NvKeplerVpSemaphore& semaphore) {
  if (semaphore.address == 0 || !semaphore_valid(semaphore)) [[unlikely]] return S::BadArgument;
  const uint32_t words[3] = {static_cast<uint32_t>(semaphore.address >> 32) & 0xff, static_cast<uint32_t>(semaphore.address), semaphore.payload};
  return whole(push, [&] {
    return burst(push, vpm::kSemaphoreHigh, ArrayView<const uint32_t>(words, 3)) && push.method(kNvKeplerVpSubchannel, vpm::kSemaphoreReleaseOnly, 0);
  });
}

S nvk_vp_bsp_submit(mf::NvMemFifoPushWriter& push, const NvKeplerVpBspJob& job) {
  if (job.layout == nullptr || job.layout->codec != job.codec || !semaphore_valid(job.semaphore)) [[unlikely]] return S::BadArgument;
  const NvKeplerVpLayout& l = *job.layout;
  uint32_t command = 0, bs = 0, inter = 0, plane = 0;
  NvKeplerVpInterSizes sizes;
  S s = nvk_vp_bsp_command(job.codec, job.slices, &command);
  if (s == S::Ok) s = nvk_vp_inter_sizes(l, job.slices, &sizes);
  if (s != S::Ok) [[unlikely]] return s;
  if (!units(job.bitstream, &bs) || !units(job.intermediate, &inter) || bs > 0xffffffffu - 7 ||
      inter > 0xffffffffu - (sizes.slice_units + sizes.bucket_units) || (l.bitplane && !units(job.bitplane, &plane))) [[unlikely]]
    return S::BadArgument;
  const uint32_t stream[5] = {command, bs + 1, bs + 7, bs + 5, job.sequence};
  const uint32_t ring = inter + sizes.slice_units + sizes.bucket_units;
  const uint32_t ring_bytes = sizes.ring_units << 8;
  return whole(push, [&] {
    if (!burst(push, vpm::kCommand, ArrayView<const uint32_t>(stream, 5))) return false;
    if (job.codec == NvKeplerVpCodec::H264) {
      const uint32_t p[8] = {bs, inter, sizes.slice_units << 8, ring, ring_bytes, inter + sizes.slice_units, sizes.bucket_units << 8, 0};
      if (!burst(push, vpm::kParameters, ArrayView<const uint32_t>(p, 8))) return false;
    } else {
      const uint32_t p[6] = {bs, inter, ring, ring_bytes, plane, kNvKeplerVpBitplaneBytes};
      if (!burst(push, vpm::kParameters, ArrayView<const uint32_t>(p, 6))) return false;
    }
    return execute(push, job.semaphore);
  });
}

S nvk_vp_vp_submit(mf::NvMemFifoPushWriter& push, const NvKeplerVpVpJob& job) {
  if (job.layout == nullptr || job.layout->codec != job.codec || !semaphore_valid(job.semaphore)) [[unlikely]] return S::BadArgument;
  const NvKeplerVpLayout& l = *job.layout;
  uint32_t command = 0, bs = 0, inter = 0;
  NvKeplerVpInterSizes sizes;
  S s = nvk_vp_vp_command(job.codec, job.vc1_profile, &command);
  if (s == S::Ok) s = nvk_vp_inter_sizes(l, job.slices, &sizes);
  if (s != S::Ok) [[unlikely]] return s;
  // The list entries the methods carry: the picture parameters' (H.264: up to 16) or the two anchors.
  const uint32_t entries = l.max_references < kNvKeplerVpMaxH264References ? l.max_references : kNvKeplerVpMaxH264References;
  if (job.target_slot > l.max_references || job.reference_slots.size() > entries || (job.references & 0xff) != 0 ||
      (l.ref_stride & 0xff) != 0 || job.references > (uint64_t{0xffffffff} << 8) - l.reference_bytes) [[unlikely]]
    return S::BadArgument;
  for (const uint8_t slot : job.reference_slots) {
    if (slot > l.null_slot()) [[unlikely]] return S::BadArgument;
  }
  if (!units(job.bitstream, &bs) || !units(job.intermediate, &inter) || bs > 0xffffffffu - 7 ||
      inter > 0xffffffffu - (sizes.slice_units + sizes.bucket_units)) [[unlikely]]
    return S::BadArgument;
  const uint64_t base = job.references >> 8;
  const auto slot_address = [&](uint32_t slot) { return static_cast<uint32_t>(base + (l.ref_stride * slot >> 8)); };
  // Each list entry's slot: the given one, else the last valid one before it, else the null slot.
  uint32_t slots[kNvKeplerVpMaxH264References];
  uint32_t last = l.null_slot();
  for (uint32_t r = 0; r < entries; ++r) {
    if (r < job.reference_slots.size() && job.reference_slots[r] != l.null_slot()) last = job.reference_slots[r];
    slots[r] = last;
  }
  if (entries < 2) slots[1] = slots[0];
  const uint32_t ring = inter + sizes.slice_units + sizes.bucket_units;
  return whole(push, [&] {
    const uint32_t first[7] = {command, job.sequence, 0, 0, bs + 2, inter, ring};
    if (!burst(push, vpm::kCommand, ArrayView<const uint32_t>(first, 7))) return false;
    if (sizes.bucket_units != 0) {
      const uint32_t tmp[2] = {static_cast<uint32_t>(base + (l.tmp_offset >> 8)), inter + sizes.slice_units};
      if (!burst(push, vpm::kVpTemporary, ArrayView<const uint32_t>(tmp, 2))) return false;
    }
    const uint32_t pictures[5] = {bs + 5, 0, slot_address(job.target_slot), slot_address(slots[0]), slot_address(slots[1])};
    if (!burst(push, vpm::kVpStatus, ArrayView<const uint32_t>(pictures, 5))) return false;
    if (entries > 2) {
      uint32_t more[kNvKeplerVpMaxH264References - 2];
      for (uint32_t r = 2; r < entries; ++r) more[r - 2] = slot_address(slots[r]);
      if (!burst(push, vpm::kParameters, ArrayView<const uint32_t>(more, entries - 2))) return false;
    }
    if (job.codec == NvKeplerVpCodec::H264 && !push.method(kNvKeplerVpSubchannel, vpm::kVpSliceCount, job.slices)) return false;
    return execute(push, job.semaphore);
  });
}

S nvk_vp_output(uint32_t width, uint32_t height, NvKeplerVpOutput* out) {
  if (out == nullptr || width == 0 || height == 0 || width > 4096 || height > 4096) [[unlikely]] return S::BadArgument;
  NvKeplerVpOutput o;
  o.width = width;
  o.height = height;
  const auto plane = [](uint32_t row_bytes, uint32_t rows) {
    NvKeplerVpPlane p;
    p.row_bytes = row_bytes;
    p.pitch = static_cast<uint32_t>(align_up(row_bytes, 64));
    p.rows = rows;
    p.layer_bytes = align_up(align_up(rows, kNvKeplerVpBlockRows) * p.pitch, kNvKeplerVpBlockBytes);
    return p;
  };
  o.luma = plane(width, (height + 1) / 2);
  o.chroma = plane(((width + 1) / 2) * 2, (o.luma.rows + 1) / 2);
  *out = o;
  return S::Ok;
}

uint64_t nvk_vp_tiled_offset(const NvKeplerVpPlane& plane, uint32_t x, uint32_t y) {
  const uint64_t gobs_x = plane.pitch / 64;
  return (uint64_t{y} / kNvKeplerVpBlockRows) * gobs_x * kNvKeplerVpBlockBytes + uint64_t{x / 64} * kNvKeplerVpBlockBytes +
         uint64_t{(y % kNvKeplerVpBlockRows) / 8} * 512 + uint64_t{y % 8} * 64 + x % 64;
}

S nvk_vp_read_fields(ConstByteView surface, const NvKeplerVpPlane& plane, uint32_t x0, uint32_t first_row, uint32_t row_bytes, uint32_t rows,
                     ByteView out, uint32_t out_stride) {
  if (row_bytes == 0 || rows == 0) return S::Ok;
  if (surface.size() < plane.bytes() || x0 > plane.row_bytes || row_bytes > plane.row_bytes - x0 || first_row > 2 * plane.rows ||
      rows > 2 * plane.rows - first_row || out_stride < row_bytes || out.size() < uint64_t{out_stride} * (rows - 1) + row_bytes) [[unlikely]]
    return S::BadArgument;
  for (uint32_t j = 0; j < rows; ++j) {
    const uint32_t y = first_row + j;
    const uint64_t layer = (y & 1) != 0 ? plane.layer_bytes : 0;
    const uint32_t field_row = y >> 1;
    ByteView row = out.subview(uint64_t{out_stride} * j, row_bytes);
    uint32_t x = 0;
    while (x < row_bytes) {
      // One run inside a 64-byte GOB row.
      const uint32_t at = x0 + x;
      const uint32_t run_end = (at | 63u) + 1;
      const uint32_t run = (run_end - at) < (row_bytes - x) ? run_end - at : row_bytes - x;
      if (!row.subview(x, run).copy_from(surface.subview(layer + nvk_vp_tiled_offset(plane, at, field_row), run))) [[unlikely]]
        return S::BadArgument;
      x += run;
    }
  }
  return S::Ok;
}

S nvk_vp_ppp_submit(mf::NvMemFifoPushWriter& push, const NvKeplerVpPppJob& job) {
  if (job.layout == nullptr || job.output == nullptr || job.layout->codec != job.codec || !semaphore_valid(job.semaphore)) [[unlikely]]
    return S::BadArgument;
  const NvKeplerVpLayout& l = *job.layout;
  const NvKeplerVpOutput& o = *job.output;
  if (job.slot > l.max_references || (job.references & 0xff) != 0 || job.references > (uint64_t{0xffffffff} << 8) - l.reference_bytes ||
      mb(o.width) > 0xff || l.mb_width > 0xff || l.mb_height > 0xff || job.pquant > 31) [[unlikely]]
    return S::BadArgument;
  uint32_t y0 = 0, y1 = 0, c0 = 0, c1 = 0;
  if (!units(job.luma, &y0) || !units(job.luma + o.luma.layer_bytes, &y1) || !units(job.chroma, &c0) ||
      !units(job.chroma + o.chroma.layer_bytes, &c1)) [[unlikely]]
    return S::BadArgument;
  const uint32_t slot = static_cast<uint32_t>((job.references + l.slot_offset(job.slot)) >> 8);
  const uint32_t out_stride = mb(o.width), in_stride = l.mb_width;
  const uint32_t words[10] = {out_stride << 24 | out_stride << 16 | nvk_vp_ppp_mode(job.codec),
                              in_stride << 24 | in_stride << 16 | l.mb_height << 8 | l.mb_width,
                              slot,
                              slot + l.y2,
                              slot + l.cbcr,
                              slot + l.cbcr2,
                              y0,
                              y1,
                              c0,
                              c1};
  const uint32_t tail[2] = {job.sequence, 0x10};
  return whole(push, [&] {
    if (!burst(push, vpm::kCommand, ArrayView<const uint32_t>(words, 10))) return false;
    if (job.codec == NvKeplerVpCodec::Vc1 && !push.method(kNvKeplerVpSubchannel, vpm::kParameters, job.pquant << 11)) return false;
    if (!burst(push, vpm::kPppSequence, ArrayView<const uint32_t>(tail, 2))) return false;
    return execute(push, job.semaphore);
  });
}

S nvk_vp_read_status(ConstByteView status, uint32_t sequence, NvKeplerVpFrameStatus* out) {
  if (out == nullptr || status.size() < kNvKeplerVpStatusBytes) [[unlikely]] return S::BadArgument;
  const uint32_t i = sequence & 15;
  NvKeplerVpFrameStatus s;
  s.bsp_sequence = get32(status, 0x000);
  s.bsp_offset = get32(status, 0x004);
  s.bsp_status = get32(status, 0x008 + 4 * i);
  s.vp_sequence = get32(status, 0x100);
  s.vp_status = get32(status, 0x108 + 4 * i);
  s.vp_row = static_cast<uint16_t>(get16(status, 0x148 + 2 * i));
  s.vp_stage = get32(status, 0x168);
  *out = s;
  return S::Ok;
}

}  // namespace hardware::nv_kepler
