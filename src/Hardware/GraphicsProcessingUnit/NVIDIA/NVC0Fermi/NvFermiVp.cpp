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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVp.hpp"

namespace hardware::nv_fermi {

namespace {

constexpr uint64_t kVaLimit = 1ull << 40;

constexpr uint32_t mb(uint32_t x) { return (x + 15) >> 4; }
constexpr uint32_t mb_half(uint32_t x) { return (x + 31) >> 5; }
constexpr uint32_t align64(uint32_t x) { return (x + 63) & ~63u; }
constexpr uint64_t align_up(uint64_t x, uint64_t a) { return (x + a - 1) & ~(a - 1); }

// A byte address as the methods take it (Kepler 3: shifted right by 8). False for one that is not 256-byte aligned or not below 2^40.
bool va8(uint64_t va, uint32_t* out) {
  if ((va & 0xff) != 0 || va >= kVaLimit) [[unlikely]] return false;
  *out = static_cast<uint32_t>(va >> 8);
  return true;
}

void put8(ByteView v, uint64_t at, uint32_t value) { v[at] = static_cast<uint8_t>(value); }
void put16(ByteView v, uint64_t at, uint32_t value) {
  v[at] = static_cast<uint8_t>(value);
  v[at + 1] = static_cast<uint8_t>(value >> 8);
}
void put32(ByteView v, uint64_t at, uint32_t value) {
  v[at] = static_cast<uint8_t>(value);
  v[at + 1] = static_cast<uint8_t>(value >> 8);
  v[at + 2] = static_cast<uint8_t>(value >> 16);
  v[at + 3] = static_cast<uint8_t>(value >> 24);
}
uint32_t get32(ConstByteView v, uint64_t at) {
  return uint32_t{v[at]} | uint32_t{v[at + 1]} << 8 | uint32_t{v[at + 2]} << 16 | uint32_t{v[at + 3]} << 24;
}
uint32_t get16(ConstByteView v, uint64_t at) { return uint32_t{v[at]} | uint32_t{v[at + 1]} << 8; }

// A two's-complement field of `bits` bits.
constexpr uint32_t sfield(int32_t value, uint32_t bits) { return static_cast<uint32_t>(value) & ((1u << bits) - 1); }

// The method list being built; full() once a put did not fit.
class Out {
 public:
  Out(ArrayView<NvFermiPushMethod> out, uint8_t subchannel) : out_(out), subchannel_(subchannel) {}
  void put(uint32_t method, uint32_t value) {
    if (n_ < out_.size()) {
      out_[n_] = NvFermiPushMethod{method, value, subchannel_};
    } else {
      overflow_ = true;
    }
    ++n_;
  }
  void on(uint8_t subchannel) { subchannel_ = subchannel; }
  [[nodiscard]] NvFermiStatus finish(uint32_t* count) const {
    if (overflow_) [[unlikely]] return NvFermiStatus::NoSpace;
    *count = n_;
    return NvFermiStatus::Ok;
  }

 private:
  ArrayView<NvFermiPushMethod> out_;
  uint8_t subchannel_;
  uint32_t n_ = 0;
  bool overflow_ = false;
};

bool semaphore_valid(const NvFermiVpSemaphore& s) { return !s.enabled || ((s.va & 3) == 0 && s.va < kVaLimit); }

void put_execute(Out& out, const NvFermiVpSemaphore& s) {
  if (s.enabled) {
    out.put(kNvfVpSemaphoreHigh, static_cast<uint32_t>(s.va >> 32));
    out.put(kNvfVpSemaphoreLow, static_cast<uint32_t>(s.va));
    out.put(kNvfVpSemaphorePayload, s.payload);
  }
  out.put(kNvfVpExecute, s.enabled ? 1u : 0u);
}

uint32_t bsp_vp_codec(NvFermiVpCodec codec) {
  constexpr uint32_t kTable[4] = {1, 1, 2, 3};
  return kTable[static_cast<uint8_t>(codec) & 3];
}
uint32_t ppp_codec(NvFermiVpCodec codec) {
  constexpr uint32_t kTable[4] = {3, 3, 2, 3};
  return kTable[static_cast<uint8_t>(codec) & 3];
}

bool is_mpeg(NvFermiVpCodec codec) { return codec == NvFermiVpCodec::Mpeg1 || codec == NvFermiVpCodec::Mpeg2; }

// The six plane offsets of a slot as the VP parameters list them (Kepler 6.2): 0, y2, 0, cbcr, cbcr2, cbcr.
void put_planes(ByteView v, uint64_t at, const NvFermiVpLayout& layout) {
  put32(v, at + 0x00, 0);
  put32(v, at + 0x04, layout.y2);
  put32(v, at + 0x08, 0);
  put32(v, at + 0x0c, layout.cbcr);
  put32(v, at + 0x10, layout.cbcr2);
  put32(v, at + 0x14, layout.cbcr);
}

[[nodiscard]] bool header_view(ByteView buffer, uint32_t offset, uint32_t bytes, ByteView* out) {
  if (buffer.size() < kNvfVpStreamDataOffset) [[unlikely]] return false;
  *out = buffer.subview(offset, bytes);
  out->fill(0);
  return true;
}

}  // namespace

const char* nvf_vp_codec_name(NvFermiVpCodec codec) {
  switch (codec) {
    case NvFermiVpCodec::Mpeg1: return "MPEG-1";
    case NvFermiVpCodec::Mpeg2: return "MPEG-2";
    case NvFermiVpCodec::Vc1: return "VC-1";
    case NvFermiVpCodec::H264: return "H.264";
  }
  return "?";
}

NvFermiVideo nvf_vp_generation(uint16_t chipset) { return chipset < 0xd0 ? NvFermiVideo::Vp4 : NvFermiVideo::Vp5; }

NvFermiVpLimits nvf_vp_limits(NvFermiVideo generation, NvFermiVpCodec codec) {
  // Video.md 5: [generation][MPEG, VC-1, H.264].
  constexpr NvFermiVpLimits kLimits[2][3] = {
      {{2048, 2048, 8192}, {2048, 2048, 8190}, {2048, 2048, 8192}},
      {{4032, 4048, 65536}, {2048, 2048, 8190}, {4032, 4080, 65536}},
  };
  const uint32_t g = generation == NvFermiVideo::Vp5 ? 1 : 0;
  const uint32_t c = is_mpeg(codec) ? 0 : codec == NvFermiVpCodec::Vc1 ? 1 : 2;
  return kLimits[g][c];
}

NvFermiStatus nvf_vp_layout(NvFermiVideo generation, NvFermiVpCodec codec, uint32_t width, uint32_t height, uint32_t max_references,
                            NvFermiVpLayout* out) {
  const NvFermiVpLimits limits = nvf_vp_limits(generation, codec);
  if (width == 0 || height == 0 || width > limits.max_width || height > limits.max_height) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  if (uint64_t{mb(width)} * mb(height) > limits.max_macroblocks) [[unlikely]] return NvFermiStatus::BadArgument;
  if (is_mpeg(codec) && (width & 15) != 0) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint32_t ref_limit = codec == NvFermiVpCodec::H264 ? kNvfVpMaxReferences : 2;
  if (max_references == 0 || max_references > ref_limit) [[unlikely]] return NvFermiStatus::BadArgument;

  NvFermiVpLayout l;
  l.codec = codec;
  l.width = width;
  l.height = height;
  l.mb_w = mb(width);
  l.mb_h = mb(height);
  l.max_references = max_references;
  l.bitstream_bytes = kNvfVpBitstreamInitial;
  l.inter_bytes = nvf_vp_inter_size_for(align_up(uint64_t{width} * height * 2, kNvfVpInterAlign), l.bitstream_bytes);
  l.bucket_size = is_mpeg(codec) ? 0 : l.mb_w * 3;
  l.ref_stride = uint64_t{l.mb_w} * 16 * (uint64_t{mb_half(height)} * 32 + align64(height) / 2);
  l.y2 = mb_half(height) * l.mb_w;
  l.cbcr = 2 * l.y2;
  l.cbcr2 = l.cbcr + l.mb_w * (align64(height) >> 6);
  if (codec == NvFermiVpCodec::H264) {
    l.tmp_stride = uint64_t{16} * mb_half(width) * align64(height) * 3 / 2;
    l.tmp_bytes = l.tmp_stride * (uint64_t{max_references} + 1);
  } else if (codec == NvFermiVpCodec::Vc1) {
    l.tmp_bytes = uint64_t{l.mb_h} * 16 * l.mb_w * 16;
  }
  l.ref_bytes = l.tmp_offset() + l.tmp_bytes;
  l.bitplane = codec != NvFermiVpCodec::H264;
  *out = l;
  return NvFermiStatus::Ok;
}

uint64_t nvf_vp_bitstream_size_for(uint64_t current, uint64_t stream_bytes) {
  // The length field of the stream parameters is 24 bits and counts the end sequence.
  if (stream_bytes > 0xffffffull - kNvfVpEndSequenceBytes) [[unlikely]] return 0;
  const uint64_t need = kNvfVpStreamDataOffset + stream_bytes + kNvfVpEndSequenceBytes + kNvfVpBitstreamSlack;
  if (need <= current) return current;
  return align_up(need, kNvfVpBitstreamStep);
}

uint64_t nvf_vp_inter_size_for(uint64_t current, uint64_t bitstream_bytes) {
  const uint64_t minimum = bitstream_bytes * 4;
  return current < minimum ? minimum : current;
}

NvFermiStatus nvf_vp_frame_sizes(const NvFermiVpLayout& layout, uint64_t inter_bytes, uint32_t slice_count, NvFermiVpFrameSizes* out) {
  const bool h264 = layout.codec == NvFermiVpCodec::H264;
  if (slice_count == 0 || (!h264 && slice_count != 1) || slice_count > kNvfVpMaxSlicesH264) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  // The ring size goes to a method as bytes (ring_size << 8), so the buffer must stay below 4 GiB.
  if (inter_bytes >= (1ull << 32) || (inter_bytes & 0xff) != 0) [[unlikely]] return NvFermiStatus::BadArgument;
  NvFermiVpFrameSizes s;
  s.slice_count = slice_count;
  s.slice_size = (0x200u * slice_count) >> 8;
  s.bucket_size = layout.bucket_size;
  const uint64_t units = inter_bytes >> 8;
  if (units <= uint64_t{s.slice_size} + s.bucket_size) [[unlikely]] return NvFermiStatus::BadArgument;
  s.ring_size = static_cast<uint32_t>(units - s.slice_size - s.bucket_size);
  *out = s;
  return NvFermiStatus::Ok;
}

const char* nvf_vp_ucode_name(NvFermiVpCodec codec) {
  if (codec == NvFermiVpCodec::Vc1) return "nouveau/vuc-vc1-0";
  if (codec == NvFermiVpCodec::H264) return "nouveau/vuc-h264-0";
  return "nouveau/vuc-mpeg12-0";
}

NvFermiStatus nvf_vp_ucode_check(NvFermiVpCodec codec, ConstByteView file, uint32_t* fw_sizes) {
  if (file.empty()) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint64_t size = file.size();
  if (size <= kNvfVpUcodeMinimum || size >= kNvfVpUcodeBytes || (size & 0xff) != 0) [[unlikely]] return NvFermiStatus::NoFirmware;
  // Strip the trailing run of words equal to the last one (Mesa nouveau_vp3_load_firmware: the end pointer walks back while the word
  // equals the last word, so the whole run goes).
  const uint32_t last = get32(file, size - 4);
  uint64_t end = size - 4;   // offset of the word under test
  while (end > 0 && get32(file, end) == last) end -= 4;
  if (get32(file, end) == last) [[unlikely]] return NvFermiStatus::NoFirmware;   // the whole file is one repeated word
  const uint64_t length = end + 4;
  uint32_t marker = 0xe0, split = 0x2e0;
  if (codec == NvFermiVpCodec::Vc1) {
    marker = 0xac;
    split = 0x3ac;
  } else if (codec == NvFermiVpCodec::H264) {
    marker = 0x70;
    split = 0x370;
  }
  if ((length & 0xff) != marker || length <= split) [[unlikely]] return NvFermiStatus::NoFirmware;
  *fw_sizes = split << 16 | static_cast<uint32_t>(length - split);
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_vp_setup_methods(NvFermiVpCodec codec, ArrayView<NvFermiPushMethod> out_view, uint32_t* count) {
  Out out(out_view, kNvfSubcBsp);
  out.put(kNvfVpSetObject, kNvfObjectBsp);
  out.on(kNvfSubcVp);
  out.put(kNvfVpSetObject, kNvfObjectVp);
  out.on(kNvfSubcPpp);
  out.put(kNvfVpSetObject, kNvfObjectPpp);
  out.on(kNvfSubcBsp);
  out.put(kNvfVpCodec, bsp_vp_codec(codec));
  out.put(kNvfVpTimeout, 0);
  out.on(kNvfSubcVp);
  out.put(kNvfVpCodec, bsp_vp_codec(codec));
  out.put(kNvfVpTimeout, 0);
  out.on(kNvfSubcPpp);
  out.put(kNvfVpCodec, ppp_codec(codec));
  out.put(kNvfVpTimeout, 0);
  return out.finish(count);
}

NvFermiStatus nvf_vp_fence_check_methods(uint64_t fence_va, uint32_t sequence, ArrayView<NvFermiPushMethod> out_view, uint32_t* count) {
  if ((fence_va & 15) != 0 || fence_va > kVaLimit - 0x30) [[unlikely]] return NvFermiStatus::BadArgument;
  constexpr uint8_t kSubc[3] = {kNvfSubcBsp, kNvfSubcVp, kNvfSubcPpp};
  Out out(out_view, kNvfSubcBsp);
  for (uint32_t i = 0; i < 3; ++i) {
    const uint64_t va = fence_va + uint64_t{i} * 0x10;
    out.on(kSubc[i]);
    out.put(kNvfVpSemaphoreHigh, static_cast<uint32_t>(va >> 32));
    out.put(kNvfVpSemaphoreLow, static_cast<uint32_t>(va));
    out.put(kNvfVpSemaphorePayload, sequence);
    out.put(kNvfVpReleaseOnly, 0);
  }
  return out.finish(count);
}

// ---- Picture parameters ----

NvFermiStatus nvf_vp_bsp_mpeg12(const NvFermiVpLayout& layout, const NvFermiVpMpeg12Picture& p, ByteView buffer) {
  if (!is_mpeg(layout.codec) || p.picture_structure < 1 || p.picture_structure > 3) [[unlikely]] return NvFermiStatus::BadArgument;
  for (const auto& dir : p.f_code) {
    for (uint8_t f : dir) {
      if (f > 15) [[unlikely]] return NvFermiStatus::BadArgument;
    }
  }
  ByteView v;
  if (!header_view(buffer, kNvfVpBspPictureOffset, 0x100, &v)) [[unlikely]] return NvFermiStatus::BadArgument;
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
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_vp_bsp_vc1(const NvFermiVpLayout& layout, const NvFermiVpVc1Picture& p, ByteView buffer) {
  if (layout.codec != NvFermiVpCodec::Vc1 || p.profile > 2) [[unlikely]] return NvFermiStatus::BadArgument;
  ByteView v;
  if (!header_view(buffer, kNvfVpBspPictureOffset, 0x100, &v)) [[unlikely]] return NvFermiStatus::BadArgument;
  put16(v, 0x00, layout.width);
  put16(v, 0x02, layout.height);
  put8(v, 0x04, p.profile);
  put8(v, 0x05, p.postprocflag);
  put8(v, 0x06, p.pulldown);
  put8(v, 0x07, p.interlace);
  put8(v, 0x08, p.tfcntrflag);
  put8(v, 0x09, p.finterpflag);
  put8(v, 0x0a, p.psf);
  put8(v, 0x0c, p.multires);
  put8(v, 0x0d, p.syncmarker);
  put8(v, 0x0e, p.rangered);
  put8(v, 0x0f, p.maxbframes);
  put8(v, 0x10, p.dquant);
  put8(v, 0x11, p.panscan_flag);
  put8(v, 0x12, p.refdist_flag);
  put8(v, 0x13, p.quantizer);
  put8(v, 0x14, p.extended_mv);
  put8(v, 0x15, p.extended_dmv);
  put8(v, 0x16, p.overlap);
  put8(v, 0x17, p.vstransform);
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_vp_bsp_h264(const NvFermiVpLayout& layout, const NvFermiVpH264Picture& p, ByteView buffer) {
  if (layout.codec != NvFermiVpCodec::H264 || p.chroma_format_idc > 1 || p.log2_max_frame_num_minus4 > 12 ||
      p.pic_order_cnt_type > 2 || p.log2_max_pic_order_cnt_lsb_minus4 > 12 || p.num_ref_idx_l0_active_minus1 > 31 ||
      p.num_ref_idx_l1_active_minus1 > 31 || p.weighted_bipred_idc > 2) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  ByteView v;
  if (!header_view(buffer, kNvfVpBspPictureOffset, 0x100, &v)) [[unlikely]] return NvFermiStatus::BadArgument;
  put32(v, 0x00, p.chroma_format_idc);
  put32(v, 0x04, p.log2_max_frame_num_minus4);
  put32(v, 0x08, p.pic_order_cnt_type);
  put32(v, 0x0c, p.log2_max_pic_order_cnt_lsb_minus4);
  put32(v, 0x10, p.delta_pic_order_always_zero);
  put32(v, 0x14, p.frame_mbs_only);
  put32(v, 0x18, p.direct_8x8_inference);
  put32(v, 0x1c, layout.mb_w);
  put32(v, 0x20, layout.mb_h);
  put32(v, 0x24, p.entropy_coding_mode);
  put32(v, 0x28, p.bottom_field_pic_order_in_frame_present);
  put32(v, 0x38, p.num_ref_idx_l0_active_minus1);
  put32(v, 0x3c, p.num_ref_idx_l1_active_minus1);
  put32(v, 0x40, p.weighted_pred);
  put32(v, 0x44, p.weighted_bipred_idc);
  put32(v, 0x48, static_cast<uint32_t>(int32_t{p.pic_init_qp_minus26}));
  put32(v, 0x4c, p.deblocking_filter_control_present);
  put32(v, 0x50, p.redundant_pic_cnt_present);
  put32(v, 0x54, p.transform_8x8_mode);
  put32(v, 0x58, p.field_pic ? 0u : uint32_t{p.mb_adaptive_frame_field});
  put8(v, 0x5c, p.field_pic);
  put8(v, 0x5d, p.bottom_field);
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_vp_vp_mpeg12(const NvFermiVpLayout& layout, const NvFermiVpFrameSizes& sizes, const NvFermiVpMpeg12Picture& p,
                               ByteView buffer) {
  if (!is_mpeg(layout.codec) || p.picture_structure < 1 || p.picture_structure > 3) [[unlikely]] return NvFermiStatus::BadArgument;
  ByteView v;
  if (!header_view(buffer, kNvfVpVpPictureOffset, 0x300, &v)) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint32_t stride = align_up(layout.width, 16);
  const bool mpeg1 = layout.codec == NvFermiVpCodec::Mpeg1;
  const uint32_t structure = mpeg1 ? 3u : p.picture_structure;
  put16(v, 0x00, layout.mb_w);
  put16(v, 0x02, layout.mb_h);
  put32(v, 0x04, stride);
  put32(v, 0x08, stride);
  put_planes(v, 0x0c, layout);
  put32(v, 0x24, sizes.bucket_size);
  put32(v, 0x28, sizes.ring_size);
  // The second field in display order: a field picture whose structure is the one that does not come first.
  const bool second = structure < 3 && structure == 2u - p.top_field_first;
  put16(v, 0x2e, p.alternate_scan);
  put16(v, 0x30, second);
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
  put32(v, 0x5c, p.full_pel_forward);
  put32(v, 0x60, p.full_pel_backward);
  for (uint32_t i = 0; i < 64; ++i) {
    v[0x64 + i] = p.intra_matrix[i];
    v[0xa4 + i] = p.non_intra_matrix[i];
  }
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_vp_vp_vc1(const NvFermiVpLayout& layout, const NvFermiVpFrameSizes& sizes, const NvFermiVpVc1Picture& p,
                            ByteView buffer) {
  if (layout.codec != NvFermiVpCodec::Vc1 || p.profile > 2) [[unlikely]] return NvFermiStatus::BadArgument;
  ByteView v;
  if (!header_view(buffer, kNvfVpVpPictureOffset, 0x300, &v)) [[unlikely]] return NvFermiStatus::BadArgument;
  put32(v, 0x00, sizes.bucket_size);
  put32(v, 0x08, sizes.ring_size);
  put32(v, 0x0c, layout.mb_w * 16);
  put32(v, 0x10, layout.mb_w * 16);
  put_planes(v, 0x14, layout);
  put16(v, 0x2c, layout.width);
  put16(v, 0x2e, align_up(layout.height, 16));
  put8(v, 0x30, p.profile);
  put8(v, 0x31, p.loopfilter);
  put8(v, 0x32, p.fastuvmc);
  put8(v, 0x33, p.dquant);
  put8(v, 0x34, p.overlap);
  put8(v, 0x35, p.quantizer);
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_vp_vp_h264(const NvFermiVpLayout& layout, const NvFermiVpFrameSizes& sizes, const NvFermiVpH264Picture& p,
                             ByteView buffer) {
  if (layout.codec != NvFermiVpCodec::H264 || p.target_slot > layout.max_references || p.chroma_format_idc > 1 ||
      p.log2_max_frame_num_minus4 > 12 || p.pic_order_cnt_type > 2 || p.weighted_bipred_idc > 2 || p.pic_init_qp_minus26 < -26 ||
      p.pic_init_qp_minus26 > 25 || p.chroma_qp_index_offset < -12 || p.chroma_qp_index_offset > 12 ||
      p.second_chroma_qp_index_offset < -12 || p.second_chroma_qp_index_offset > 12) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  for (const NvFermiVpH264Reference& r : p.refs) {
    if (r.valid && (r.slot > layout.max_references || r.top_marking > 2 || r.bottom_marking > 2)) [[unlikely]] {
      return NvFermiStatus::BadArgument;
    }
  }
  if ((layout.tmp_stride >> 8) > 0xffffffffull) [[unlikely]] return NvFermiStatus::BadArgument;
  ByteView v;
  if (!header_view(buffer, kNvfVpVpPictureOffset, 0x300, &v)) [[unlikely]] return NvFermiStatus::BadArgument;
  put16(v, 0x00, layout.mb_w);
  put16(v, 0x02, layout.mb_h);
  put32(v, 0x04, layout.mb_w * 16);
  put32(v, 0x08, layout.mb_w * 16);
  put_planes(v, 0x0c, layout);
  put32(v, 0x24, static_cast<uint32_t>(layout.tmp_stride >> 8));
  put32(v, 0x28, sizes.bucket_size);
  put32(v, 0x2c, sizes.ring_size);
  const uint32_t flags = uint32_t{!p.field_pic && p.mb_adaptive_frame_field} | uint32_t{p.direct_8x8_inference} << 1 |
                         uint32_t{p.weighted_pred} << 2 | uint32_t{p.constrained_intra_pred} << 3 | uint32_t{p.is_reference} << 4 |
                         uint32_t{p.field_pic} << 5 | uint32_t{p.bottom_field} << 6 | uint32_t{p.second_field} << 7 |
                         uint32_t{p.log2_max_frame_num_minus4} << 8 | uint32_t{p.chroma_format_idc} << 12 |
                         uint32_t{p.pic_order_cnt_type} << 14 | sfield(p.pic_init_qp_minus26, 6) << 16 |
                         sfield(p.chroma_qp_index_offset, 5) << 22 | sfield(p.second_chroma_qp_index_offset, 5) << 27;
  put32(v, 0x30, flags);
  // Bits 8:2: the current picture's index in the decoder's queue, 0 as in Mesa.
  put32(v, 0x34, uint32_t{p.weighted_bipred_idc} | uint32_t{p.target_slot} << 9 | uint32_t{p.frame_num} << 14);
  put32(v, 0x38, static_cast<uint32_t>(p.top_poc));
  put32(v, 0x3c, static_cast<uint32_t>(p.bottom_poc));
  for (uint32_t r = 0; r < kNvfVpMaxReferences; ++r) {
    const NvFermiVpH264Reference& ref = p.refs[r];
    if (!ref.valid) continue;
    const uint64_t at = 0x40 + uint64_t{r} * 16;
    // Bits 12/13 only for references decoded as frames (Kepler 6.2); field-coded ones carry their state in the markings.
    const bool frame = !ref.field_coded;
    const uint32_t word = (r + 1) | uint32_t{ref.slot} << 7 | uint32_t{frame && ref.top_is_reference} << 12 |
                          uint32_t{frame && ref.bottom_is_reference} << 13 | uint32_t{ref.long_term} << 14 |
                          uint32_t{ref.field_coded} << 16 | uint32_t{ref.top_marking} << 17 | uint32_t{ref.bottom_marking} << 21;
    put32(v, at + 0x0, word);
    put32(v, at + 0x4, static_cast<uint32_t>(ref.top_poc));
    put32(v, at + 0x8, static_cast<uint32_t>(ref.bottom_poc));
    put32(v, at + 0xc, ref.frame_idx);
  }
  for (uint32_t list = 0; list < 6; ++list) {
    for (uint32_t i = 0; i < 16; ++i) v[0x140 + list * 16 + i] = p.scaling4[list][i];
  }
  for (uint32_t list = 0; list < 2; ++list) {
    for (uint32_t i = 0; i < 64; ++i) v[0x1a0 + list * 64 + i] = p.scaling8[list][i];
  }
  return NvFermiStatus::Ok;
}

uint32_t nvf_vp_end_marker(NvFermiVpCodec codec) {
  if (codec == NvFermiVpCodec::Vc1) return 0x0a010000;
  if (codec == NvFermiVpCodec::H264) return 0x0b010000;
  return 0xb7010000;
}

NvFermiStatus nvf_vp_place_bitstream(NvFermiVpCodec codec, ArrayView<const ConstByteView> slices, bool add_start_codes, ByteView buffer,
                                     uint32_t* stream_bytes) {
  if (slices.empty() || buffer.size() < kNvfVpStreamDataOffset) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint64_t prefix = add_start_codes ? 3 : 0;
  uint64_t total = 0;
  for (const ConstByteView& s : slices) {
    if (s.empty()) [[unlikely]] return NvFermiStatus::BadArgument;
    if (s.size() > (1ull << 32)) [[unlikely]] return NvFermiStatus::NoSpace;
    total += s.size() + prefix;
  }
  if (nvf_vp_bitstream_size_for(buffer.size(), total) != buffer.size()) [[unlikely]] return NvFermiStatus::NoSpace;
  const uint64_t length = total + kNvfVpEndSequenceBytes;
  ByteView data = buffer.subview(kNvfVpStreamDataOffset);
  uint64_t at = 0;
  constexpr uint8_t kStartCode[3] = {0, 0, 1};
  for (const ConstByteView& s : slices) {
    if (add_start_codes) {
      (void)data.subview(at, 3).copy_from(ConstByteView(kStartCode));
      at += 3;
    }
    (void)data.subview(at, s.size()).copy_from(s);
    at += s.size();
  }
  const uint32_t marker = nvf_vp_end_marker(codec);
  put32(data, at + 0, marker);
  put32(data, at + 4, 0);
  put32(data, at + 8, marker);
  put32(data, at + 12, 0);
  ByteView params = buffer.subview(kNvfVpStreamOffset, 0x100);
  params.fill(0);
  put32(params, 0x00, static_cast<uint32_t>(length));   // bits 31:24 (address high) 0
  put32(params, 0x10, 1);
  buffer.subview(kNvfVpStatusOffset, kNvfVpStatusBytes).fill(0);
  *stream_bytes = static_cast<uint32_t>(length);
  return NvFermiStatus::Ok;
}

// ---- Submissions ----

uint32_t nvf_vp_bsp_command(NvFermiVpCodec codec, uint32_t slice_count) {
  const uint32_t type = static_cast<uint8_t>(codec);   // 0 MPEG-1, 1 MPEG-2, 2 VC-1, 3 H.264
  uint32_t word = type | (slice_count & 0xfff) << 4 | 1u << 17;
  if (codec == NvFermiVpCodec::H264) word |= ((slice_count >> 12) & 1) << 20;
  return word;
}

uint32_t nvf_vp_vp_command(NvFermiVpCodec codec, bool mpeg2_structure_4) {
  switch (codec) {
    case NvFermiVpCodec::Mpeg1: return 0x00001010;
    case NvFermiVpCodec::Mpeg2: return mpeg2_structure_4 ? 0x00001111 : 0x00001011;
    case NvFermiVpCodec::Vc1: return 0x00000012;
    case NvFermiVpCodec::H264: return 0x00001113;
  }
  return 0;
}

NvFermiStatus nvf_vp_bsp_methods(const NvFermiVpFrame& frame, const NvFermiVpSemaphore& semaphore, ArrayView<NvFermiPushMethod> out_view,
                                 uint32_t* count) {
  if (frame.layout == nullptr || !semaphore_valid(semaphore)) [[unlikely]] return NvFermiStatus::BadArgument;
  const NvFermiVpLayout& layout = *frame.layout;
  const NvFermiVpFrameSizes& s = frame.sizes;
  const bool h264 = layout.codec == NvFermiVpCodec::H264;
  if (s.slice_count == 0 || s.slice_count > (h264 ? kNvfVpMaxSlicesH264 : kNvfVpMaxSlices) || s.ring_size > 0xffffff ||
      s.slice_size > 0xffffff || s.bucket_size > 0xffffff) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  uint32_t bits = 0, inter = 0, bitplane = 0;
  if (!va8(frame.bitstream_va, &bits) || !va8(frame.inter_va, &inter) || bits > 0xffffffffu - 7) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  if (layout.bitplane && !va8(frame.bitplane_va, &bitplane)) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint64_t ring = uint64_t{inter} + s.slice_size + s.bucket_size;
  const uint64_t bucket = uint64_t{inter} + s.slice_size;
  if (ring > 0xffffffffu) [[unlikely]] return NvFermiStatus::BadArgument;

  Out out(out_view, kNvfSubcBsp);
  out.put(0x0700, nvf_vp_bsp_command(layout.codec, s.slice_count));
  out.put(0x0704, bits + 1);   // stream parameters
  out.put(0x0708, bits + 7);   // raw stream
  out.put(0x070c, bits + 5);   // status area
  out.put(0x0710, frame.sequence);
  if (!h264) {
    out.put(0x0400, bits);
    out.put(0x0404, inter);
    out.put(0x0408, static_cast<uint32_t>(ring));
    out.put(0x040c, s.ring_size << 8);
    out.put(0x0410, bitplane);
    out.put(0x0414, static_cast<uint32_t>(kNvfVpBitplaneBytes));
  } else {
    out.put(0x0400, bits);
    out.put(0x0404, inter);
    out.put(0x0408, s.slice_size << 8);
    out.put(0x040c, static_cast<uint32_t>(ring));
    out.put(0x0410, s.ring_size << 8);
    out.put(0x0414, static_cast<uint32_t>(bucket));
    out.put(0x0418, s.bucket_size << 8);
    out.put(0x041c, 0);
  }
  put_execute(out, semaphore);
  return out.finish(count);
}

NvFermiStatus nvf_vp_vp_methods(const NvFermiVpFrame& frame, const NvFermiVpSemaphore& semaphore, ArrayView<NvFermiPushMethod> out_view,
                                uint32_t* count) {
  if (frame.layout == nullptr || !semaphore_valid(semaphore)) [[unlikely]] return NvFermiStatus::BadArgument;
  const NvFermiVpLayout& layout = *frame.layout;
  const NvFermiVpFrameSizes& s = frame.sizes;
  const bool h264 = layout.codec == NvFermiVpCodec::H264;
  if (layout.codec == NvFermiVpCodec::Vc1 && frame.vc1_profile == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  if (frame.target_slot > layout.max_references || s.slice_count == 0 || s.slice_count > kNvfVpMaxSlicesH264) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  uint32_t bits = 0, inter = 0, ref = 0, ucode = 0;
  if (!va8(frame.bitstream_va, &bits) || !va8(frame.inter_va, &inter) || !va8(frame.ref_va, &ref) || bits > 0xffffffffu - 5 ||
      !va8(frame.ucode_va, &ucode)) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  // Slot addresses: the reference buffer, the slot strides and the temporary area must stay inside the 32-bit method fields.
  if ((layout.ref_stride & 0xff) != 0 || uint64_t{ref} + (layout.ref_bytes >> 8) > 0xffffffffu) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  const uint64_t ring = uint64_t{inter} + s.slice_size + s.bucket_size;
  if (ring > 0xffffffffu) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint32_t stride8 = static_cast<uint32_t>(layout.ref_stride >> 8);
  auto slot_va = [&](uint32_t slot) { return ref + slot * stride8; };

  // The reference slots: an unused one repeats the last valid one before it, else the null slot.
  uint32_t refs[kNvfVpMaxReferences];
  const uint32_t ref_count = h264 ? layout.max_references : 2;
  uint32_t previous = slot_va(layout.null_slot());
  for (uint32_t r = 0; r < kNvfVpMaxReferences; ++r) {
    const uint8_t slot = frame.ref_slots[r];
    if (r < ref_count && slot != 0xff) {
      if (slot > layout.max_references) [[unlikely]] return NvFermiStatus::BadArgument;
      previous = slot_va(slot);
    }
    refs[r] = previous;
  }

  Out out(out_view, kNvfSubcVp);
  out.put(0x0700, nvf_vp_vp_command(layout.codec, frame.mpeg2_frame_structure_4));
  out.put(0x0704, frame.sequence);
  out.put(0x0708, 0);
  out.put(0x070c, frame.ucode_sizes);
  out.put(0x0710, bits + 2);   // VP picture parameters
  out.put(0x0714, inter);
  out.put(0x0718, static_cast<uint32_t>(ring));
  if (s.bucket_size != 0) {
    out.put(0x071c, ref + static_cast<uint32_t>(layout.tmp_offset() >> 8));
    out.put(0x0720, inter + s.slice_size);
  }
  out.put(0x0724, bits + 5);   // status area
  out.put(0x0728, ucode);
  out.put(0x072c, slot_va(frame.target_slot));
  out.put(0x0730, refs[0]);
  out.put(0x0734, refs[1]);
  for (uint32_t r = 2; r < ref_count; ++r) out.put(0x0400 + (r - 2) * 4, refs[r]);
  if (h264) out.put(0x0438, s.slice_count);
  put_execute(out, semaphore);
  return out.finish(count);
}

NvFermiStatus nvf_vp_output_layout(uint32_t width, uint32_t height, NvFermiVpOutputLayout* out) {
  if (width == 0 || height == 0 || width > 8192 || height > 8192) [[unlikely]] return NvFermiStatus::BadArgument;
  NvFermiVpOutputLayout o;
  constexpr uint32_t kBlockRows = kNvfGobHeight * 2;   // tile mode 0x10: 2 GOBs
  o.luma_pitch = static_cast<uint32_t>(align_up(width, kNvfGobWidth));
  o.luma_rows = static_cast<uint32_t>(align_up((height + 1) / 2, kBlockRows));
  o.chroma_pitch = static_cast<uint32_t>(align_up((width / 2) * 2, kNvfGobWidth));
  o.chroma_rows = static_cast<uint32_t>(align_up((height / 2 + 1) / 2, kBlockRows));
  o.luma_layer = uint64_t{o.luma_pitch} * o.luma_rows;
  o.chroma_layer = uint64_t{o.chroma_pitch} * o.chroma_rows;
  *out = o;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_vp_ppp_methods(const NvFermiVpFrame& frame, const NvFermiVpOutput& output, uint8_t vc1_pquant,
                                 const NvFermiVpSemaphore& semaphore, ArrayView<NvFermiPushMethod> out_view, uint32_t* count) {
  if (frame.layout == nullptr || !semaphore_valid(semaphore) || vc1_pquant > 31) [[unlikely]] return NvFermiStatus::BadArgument;
  const NvFermiVpLayout& layout = *frame.layout;
  if (frame.target_slot > layout.max_references || output.width == 0 || output.height == 0) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  // The stride fields are 8 bits of macroblocks (bits 23:16 and 31:24), the input size 8 bits each.
  const uint32_t out_stride = mb(output.width);
  if (out_stride > 0xff || layout.mb_w > 0xff || layout.mb_h > 0xff) [[unlikely]] return NvFermiStatus::BadArgument;
  uint32_t ref = 0, luma = 0, chroma = 0;
  if (!va8(frame.ref_va, &ref) || !va8(output.luma_va, &luma) || !va8(output.chroma_va, &chroma)) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  if ((output.luma_bytes & 0x1ff) != 0 || (output.chroma_bytes & 0x1ff) != 0 || output.luma_bytes == 0 || output.chroma_bytes == 0)
      [[unlikely]] {
    return NvFermiStatus::BadArgument;   // each layer must start 256-byte aligned
  }
  if ((layout.ref_stride & 0xff) != 0 || uint64_t{ref} + (layout.ref_bytes >> 8) > 0xffffffffu ||
      uint64_t{luma} + (output.luma_bytes >> 8) > 0xffffffffu || uint64_t{chroma} + (output.chroma_bytes >> 8) > 0xffffffffu)
      [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  uint32_t mode = 0x1413;
  if (layout.codec == NvFermiVpCodec::Mpeg1) mode = 0x1410;
  if (layout.codec == NvFermiVpCodec::Mpeg2) mode = 0x1411;
  if (layout.codec == NvFermiVpCodec::Vc1) mode = 0x1412;
  const uint32_t slot = ref + frame.target_slot * static_cast<uint32_t>(layout.ref_stride >> 8);

  Out out(out_view, kNvfSubcPpp);
  out.put(0x0700, out_stride << 24 | out_stride << 16 | mode);
  out.put(0x0704, layout.mb_w << 24 | layout.mb_w << 16 | layout.mb_h << 8 | layout.mb_w);
  out.put(0x0708, slot);
  out.put(0x070c, slot + layout.y2);
  out.put(0x0710, slot + layout.cbcr);
  out.put(0x0714, slot + layout.cbcr2);
  out.put(0x0718, luma);
  out.put(0x071c, luma + static_cast<uint32_t>(output.luma_bytes >> 9));
  out.put(0x0720, chroma);
  out.put(0x0724, chroma + static_cast<uint32_t>(output.chroma_bytes >> 9));
  if (layout.codec == NvFermiVpCodec::Vc1) out.put(0x0400, uint32_t{vc1_pquant} << 11);
  out.put(0x0734, frame.sequence);
  out.put(0x0738, 0x10);
  put_execute(out, semaphore);
  return out.finish(count);
}

NvFermiStatus nvf_vp_read_status(ConstByteView area, uint32_t sequence, NvFermiVpStatus* out) {
  if (area.size() < kNvfVpStatusBytes) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint32_t slot = sequence & 15;
  NvFermiVpStatus s;
  s.bsp_sequence = get32(area, 0x000);
  s.bsp_position = get32(area, 0x004);
  s.bsp_frame_status = get32(area, 0x008 + slot * 4);
  s.vp_sequence = get32(area, 0x100);
  s.vp_position = get32(area, 0x104);
  s.vp_frame_status = get32(area, 0x108 + slot * 4);
  s.vp_row = static_cast<uint16_t>(get16(area, 0x148 + slot * 2));
  s.vp_stage = get32(area, 0x168);
  s.end_positions = static_cast<uint16_t>(get16(area, 0x16c));
  s.interrupt_records = static_cast<uint16_t>(get16(area, 0x16e));
  s.bsp_done = s.bsp_sequence == sequence && s.bsp_frame_status == 2;
  s.vp_done = s.vp_sequence == sequence && (s.vp_stage & 0xff) == 0xff;
  s.vp_error = s.vp_frame_status > 1;
  *out = s;
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
