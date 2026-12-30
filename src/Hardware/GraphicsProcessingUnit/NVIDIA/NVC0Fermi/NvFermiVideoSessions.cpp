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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVideoSessions.hpp"

#if defined(NVF_VIDEO_CODEC)

namespace hardware::nv_fermi {

namespace {

bool supported_profile(int profile_idc) { return profile_idc == 66 || profile_idc == 77 || profile_idc == 88 || profile_idc == 100; }

}  // namespace

bool NvFermiVdMicrocode::take(const NvFermiVideoCodec& codec, NvFermiVpCodec which) {
  generation = codec.generation();
  sizes = codec.ucode_sizes(which);
  image.clear();
  ready = codec.codec_ready(which) && image.append(codec.ucode(which));
  return ready;
}

// ---- MPEG-1 / MPEG-2 ----

NvFermiMpeg12Decoder::NvFermiMpeg12Decoder(allocators::IAllocator& allocator, NvFermiVideoCodec& codec, const DecoderConfig& config)
    : ucode_(allocator), config_(config), engine_(codec.shared()), cpu_(allocator), row_(allocator), out_(allocator) {
  (void)ucode_.take(codec, NvFermiVpCodec::Mpeg2);   // (one vuc file for MPEG-1 and MPEG-2; not ready: every sequence goes to the CPU)
  for (int8_t& h : hw_of_) h = -1;
  cpu_.set_offload(this);
}

void NvFermiMpeg12Decoder::reset() {
  cpu_.reset();
  for (int8_t& h : hw_of_) h = -1;
}

bool NvFermiMpeg12Decoder::accepts(const mpeg2::SequenceHeader& seq) {
  // A session whose engine was lost keeps the stream it started (its pictures go grey) rather than switching decoders mid-stream.
  if (engine_.lost()) return engine_.is_open();
  if (seq.chroma_format != 1 || seq.mb_width <= 0 || seq.mb_height <= 0) return false;
  const NvFermiVpCodec codec = seq.mpeg1 ? NvFermiVpCodec::Mpeg1 : NvFermiVpCodec::Mpeg2;
  const uint32_t width = static_cast<uint32_t>(seq.mb_width) * 16, height = static_cast<uint32_t>(seq.mb_height) * 16;
  if (engine_.is_open() && width == width_ && height == height_ && codec == stream_codec_) return true;
  if (!ucode_.ready || engine_.detached()) return false;   // (after a detach the CPU decoder takes the stream at its next sequence)
  NvFermiVpLayout layout;
  return nvf_vp_layout(ucode_.generation, codec, width, height, kNvfVdMpegSlots - 1, &layout) == NvFermiStatus::Ok;
}

bool NvFermiMpeg12Decoder::open_for(const mpeg2::SequenceHeader& seq) {
  stream_codec_ = seq.mpeg1 ? NvFermiVpCodec::Mpeg1 : NvFermiVpCodec::Mpeg2;
  width_ = static_cast<uint32_t>(seq.mb_width) * 16;
  height_ = static_cast<uint32_t>(seq.mb_height) * 16;
  for (int8_t& h : hw_of_) h = -1;
  // Two references (forward, backward) and the picture being decoded: max_references 2, the null slot 3.
  return engine_.open(stream_codec_, width_, height_, kNvfVdMpegSlots - 1, ucode_.image.view(), ucode_.sizes);
}

// The hardware slot the picture decodes into. The slots of the anchors the CPU decoder still holds stay taken; a second field goes into
// the slot of its first field.
bool NvFermiMpeg12Decoder::slot_for(const mpeg2::OffloadPicture& picture, uint8_t* slot) {
  if (picture.slot < 0 || picture.slot >= mpeg2::kPoolSize) [[unlikely]] return false;
  bool keep[mpeg2::kPoolSize] = {};
  for (int a : picture.anchor_slot) {
    if (a >= 0 && a < mpeg2::kPoolSize) keep[a] = true;
  }
  if (picture.second_field) keep[picture.slot] = true;
  bool taken[kNvfVdMpegSlots] = {};
  for (int i = 0; i < mpeg2::kPoolSize; ++i) {
    if (!keep[i]) hw_of_[i] = -1;
    if (hw_of_[i] >= 0) taken[hw_of_[i]] = true;
  }
  if (picture.second_field && hw_of_[picture.slot] >= 0) {
    *slot = static_cast<uint8_t>(hw_of_[picture.slot]);
    return true;
  }
  for (uint32_t s = 0; s < kNvfVdMpegSlots; ++s) {
    if (!taken[s]) {
      hw_of_[picture.slot] = static_cast<int8_t>(s);
      *slot = static_cast<uint8_t>(s);
      return true;
    }
  }
  return false;   // (cannot happen: at most two anchors are kept)
}

bool NvFermiMpeg12Decoder::read_back(const mpeg2::OffloadPicture& picture) {
  const bool field = picture.pic->structure != mpeg2::kFramePicture;
  const uint32_t first = field && picture.pic->structure == mpeg2::kBottomField ? 1 : 0, step = field ? 2 : 1;
  const uint32_t stride0 = static_cast<uint32_t>(picture.stride[0]);
  for (uint32_t y = first; y < height_; y += step) {
    ByteView to;
    if (!picture.plane[0].try_subview(uint64_t{y} * stride0, width_, &to) || !engine_.read_row(0, y, 0, to)) [[unlikely]] return false;
  }
  const uint32_t half_w = width_ / 2, half_h = height_ / 2;
  row_.clear();
  if (!row_.put_zeros(uint64_t{half_w} * 2)) [[unlikely]] return false;
  const ByteView row = row_.writable_view();
  for (uint32_t y = first; y < half_h; y += step) {
    ByteView u, v;
    if (!engine_.read_row(1, y, 0, row) ||
        !picture.plane[1].try_subview(uint64_t{y} * static_cast<uint32_t>(picture.stride[1]), half_w, &u) ||
        !picture.plane[2].try_subview(uint64_t{y} * static_cast<uint32_t>(picture.stride[2]), half_w, &v)) [[unlikely]] {
      return false;
    }
    for (uint32_t x = 0; x < half_w; ++x) {
      u[x] = row[uint64_t{x} * 2];
      v[x] = row[uint64_t{x} * 2 + 1];
    }
  }
  return true;
}

bool NvFermiMpeg12Decoder::decode_picture(const mpeg2::OffloadPicture& picture) {
  if (picture.seq == nullptr || picture.pic == nullptr || engine_.lost()) [[unlikely]] {
    ++failed_;
    return false;
  }
  const mpeg2::SequenceHeader& seq = *picture.seq;
  const NvFermiVpCodec codec = seq.mpeg1 ? NvFermiVpCodec::Mpeg1 : NvFermiVpCodec::Mpeg2;
  if (!engine_.is_open() || width_ != static_cast<uint32_t>(seq.mb_width) * 16 || height_ != static_cast<uint32_t>(seq.mb_height) * 16 ||
      codec != stream_codec_) {
    if (!open_for(seq)) [[unlikely]] {
      ++failed_;
      return false;
    }
  }
  uint8_t target = 0;
  if (!slot_for(picture, &target)) [[unlikely]] {
    ++failed_;
    return false;
  }
  const mpeg2::PictureHeader& pic = *picture.pic;
  NvFermiVpMpeg12Picture p;
  p.picture_structure = static_cast<uint8_t>(pic.structure);
  p.picture_coding_type = static_cast<uint8_t>(pic.type);
  p.intra_dc_precision = static_cast<uint8_t>(pic.intra_dc_precision);
  p.frame_pred_frame_dct = pic.frame_pred_frame_dct;
  p.concealment_motion_vectors = pic.concealment_motion_vectors;
  p.intra_vlc_format = pic.intra_vlc_format;
  p.alternate_scan = pic.alternate_scan;
  p.q_scale_type = pic.q_scale_type;
  p.top_field_first = pic.top_field_first;
  p.full_pel_forward = pic.full_pel[0];
  p.full_pel_backward = pic.full_pel[1];
  for (uint32_t d = 0; d < 2; ++d) {
    for (uint32_t c = 0; c < 2; ++c) p.f_code[d][c] = static_cast<uint8_t>(pic.f_code[d][c]);
  }
  // By position (raster), as Mesa's picture description holds them (status file: decisions).
  for (uint32_t i = 0; i < 64; ++i) {
    p.intra_matrix[i] = picture.intra_matrix[i];
    p.non_intra_matrix[i] = picture.non_intra_matrix[i];
  }
  NvFermiVdPicture job;
  job.slices = picture.slices;
  job.add_start_codes = false;   // (each slice carries its start code)
  job.slice_count = 1;
  job.mpeg12 = &p;
  job.target_slot = target;
  // Forward and backward references; one that is missing (an I picture, a P picture's backward) is the null slot (Kepler 6.3 step 4).
  const auto hw = [&](int pool) -> uint8_t {
    if (pool < 0 || pool >= mpeg2::kPoolSize || hw_of_[pool] < 0) return 0xff;
    return static_cast<uint8_t>(hw_of_[pool]);
  };
  job.ref_slots[0] = hw(picture.forward_slot);
  job.ref_slots[1] = hw(picture.backward_slot);
  // A second field may predict from the first field of its own frame: the slot it decodes into.
  if (picture.second_field && picture.backward_slot < 0 && job.ref_slots[0] == 0xff) job.ref_slots[0] = target;
  if (!engine_.decode(job) || !read_back(picture)) {
    ++failed_;
    return false;
  }
  ++decoded_;
  return true;
}

SubmitResult NvFermiMpeg12Decoder::submit(const VideoPacket& packet) {
  if (cpu_.ready()) return SubmitResult::Full;
  if (!cpu_.decode(packet.data, packet.pts_us)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

bool NvFermiMpeg12Decoder::receive(VideoFrame* frame) {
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

VideoFormat NvFermiMpeg12Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics NvFermiMpeg12Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_;
  return s;
}

// ---- H.264 ----

NvFermiH264Decoder::NvFermiH264Decoder(allocators::IAllocator& allocator, NvFermiVideoCodec& codec, const DecoderConfig& config)
    : allocator_(allocator), ucode_(allocator), config_(config), engine_(codec.shared()), parser_(allocator), slices_(allocator),
      nals_(allocator), out_(allocator) {
  h264::PictureInfo* slots[h264::kMaxPictures];
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    slots[i] = &infos_[i];
    hw_of_[i] = -1;
  }
  dpb_.attach(slots, h264::kMaxPictures);
  (void)ucode_.take(codec, NvFermiVpCodec::H264);
}

bool NvFermiH264Decoder::prepare() {
  if (!ucode_.ready) [[unlikely]] return false;
  if (!config_.codec_config.empty() && !parser_.configure(config_.codec_config)) [[unlikely]] return false;
  return true;
}

bool NvFermiH264Decoder::configure_stream(const h264::Sps& sps) {
  configured_ = false;
  engine_.close();
  if (sps.mb_w < 1 || sps.mb_h < 1 || sps.chroma_format_idc != 1 || sps.qpprime_bypass || !supported_profile(sps.profile_idc)) {
    return false;   // (the engine decodes 4:2:0 8-bit pictures: Video.md 5, status file decisions)
  }
  const uint32_t width = static_cast<uint32_t>(sps.mb_w) * 16, height = static_cast<uint32_t>(sps.mb_h) * 16;
  if (sps.crop_l < 0 || sps.crop_r < 0 || sps.crop_t < 0 || sps.crop_b < 0 || uint64_t(sps.crop_l) + uint64_t(sps.crop_r) >= width ||
      uint64_t(sps.crop_t) + uint64_t(sps.crop_b) >= height) [[unlikely]] {
    return false;
  }
  const uint32_t refs = sps.max_num_ref_frames < 1 ? 1 : sps.max_num_ref_frames > 16 ? 16 : static_cast<uint32_t>(sps.max_num_ref_frames);
  if (!engine_.open(NvFermiVpCodec::H264, width, height, refs, ucode_.image.view(), ucode_.sizes))
      [[unlikely]] {
    return false;
  }
  mb_w_ = sps.mb_w;
  mb_h_ = sps.mb_h;
  crop_x_ = static_cast<uint32_t>(sps.crop_l);
  crop_y_ = static_cast<uint32_t>(sps.crop_t);
  shown_w_ = width - crop_x_ - static_cast<uint32_t>(sps.crop_r);
  shown_h_ = height - crop_y_ - static_cast<uint32_t>(sps.crop_b);
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    infos_[i].has_memory = false;
    frames_[i].reset();
    hw_of_[i] = -1;
  }
  configured_ = true;
  return true;
}

bool NvFermiH264Decoder::ensure_frame(int slot) {
  if (!frames_[slot]) {
    frames_[slot] = UniquePointer<VideoFrameBuffer>::make(allocator_, allocator_);
    if (!frames_[slot]) [[unlikely]] return false;
  }
  return frames_[slot]->allocate({shown_w_, shown_h_, PixelFormat::Nv12});
}

void NvFermiH264Decoder::paint_grey(int slot, int parity) {
  if (!frames_[slot] || !frames_[slot]->valid()) return;
  VideoFrameBuffer& frame = *frames_[slot];
  if (parity < 0) {
    for (uint32_t p = 0; p < 2; ++p) frame.plane(p).fill(128);
    return;
  }
  // The lines of one field: frame row crop_y + y of luma, chroma row crop_y / 2 + y (4:2:0 fields interleave their chroma lines too).
  const uint32_t rows[2] = {shown_h_, frame.format().chroma_height()};
  const uint32_t first[2] = {crop_y_, crop_y_ / 2};
  for (uint32_t p = 0; p < 2; ++p) {
    const ByteView plane = frame.plane(p);
    const uint32_t stride = frame.format().plane_stride(p);
    for (uint32_t y = 0; y < rows[p]; ++y) {
      ByteView line;
      if (((first[p] + y) & 1) == static_cast<uint32_t>(parity) && plane.try_subview(uint64_t{y} * stride, stride, &line)) line.fill(128);
    }
  }
}

// Frees the hardware slots of pictures that are no longer references (Kepler 6.3: a non-reference frame's once both fields are done) and
// gives the current picture a free one; the second field of a pair goes into its first field's slot (`*into_first`).
bool NvFermiH264Decoder::assign_slot(const h264::PictureInfo& current, bool second_field, uint8_t* slot, bool* into_first) {
  const uint32_t slots = engine_.layout().max_references + 1;   // 0 .. max_references; the null slot after them
  const bool keep_current = second_field && hw_of_[current.slot] >= 0;
  bool taken[kNvfVpMaxReferences + 1] = {};
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    const h264::PictureInfo& p = infos_[i];
    if (&p == &current ? !keep_current : (!p.in_use || !p.is_ref)) hw_of_[i] = -1;
    if (hw_of_[i] >= 0) taken[hw_of_[i]] = true;
  }
  *into_first = keep_current;
  if (keep_current) {
    *slot = static_cast<uint8_t>(hw_of_[current.slot]);
    return true;
  }
  for (uint32_t s = 0; s < slots; ++s) {
    if (!taken[s]) {
      hw_of_[current.slot] = static_cast<int8_t>(s);
      *slot = static_cast<uint8_t>(s);
      return true;
    }
  }
  return false;   // more references than the stream's max_num_ref_frames: a damaged stream
}

void NvFermiH264Decoder::fill_picture(const h264::Sps& sps, const h264::Pps& pps, const h264::SliceHeader& header,
                                      const h264::PictureInfo& current, uint8_t slot, bool second_field, NvFermiVpH264Picture* out,
                                      NvFermiVdPicture* job) const {
  NvFermiVpH264Picture& p = *out;
  p.chroma_format_idc = static_cast<uint8_t>(sps.chroma_format_idc);
  p.log2_max_frame_num_minus4 = static_cast<uint8_t>(sps.log2_max_frame_num - 4);
  p.pic_order_cnt_type = static_cast<uint8_t>(sps.poc_type);
  p.log2_max_pic_order_cnt_lsb_minus4 = static_cast<uint8_t>(sps.log2_max_poc_lsb - 4);
  p.delta_pic_order_always_zero = sps.delta_pic_order_always_zero;
  p.frame_mbs_only = sps.frame_mbs_only;
  p.direct_8x8_inference = sps.direct_8x8_inference;
  p.entropy_coding_mode = pps.cabac;
  p.bottom_field_pic_order_in_frame_present = pps.bottom_field_pic_order;
  p.weighted_pred = pps.weighted_pred;
  p.deblocking_filter_control_present = pps.deblocking_control;
  p.redundant_pic_cnt_present = pps.redundant_pic_cnt_present;
  p.transform_8x8_mode = pps.transform_8x8;
  p.mb_adaptive_frame_field = sps.mbaff;
  p.constrained_intra_pred = pps.constrained_intra_pred;
  p.num_ref_idx_l0_active_minus1 = static_cast<uint8_t>(pps.num_ref_idx_default[0] - 1);
  p.num_ref_idx_l1_active_minus1 = static_cast<uint8_t>(pps.num_ref_idx_default[1] - 1);
  p.weighted_bipred_idc = static_cast<uint8_t>(pps.weighted_bipred_idc);
  p.pic_init_qp_minus26 = static_cast<int8_t>(pps.pic_init_qp - 26);
  p.chroma_qp_index_offset = static_cast<int8_t>(pps.chroma_qp_offset[0]);
  p.second_chroma_qp_index_offset = static_cast<int8_t>(pps.chroma_qp_offset[1]);
  p.field_pic = header.field_pic;
  p.bottom_field = header.bottom_field;
  p.is_reference = header.nal_ref_idc != 0;
  p.second_field = second_field;   // (the target slot holds the opposite field of this frame)
  p.frame_num = static_cast<uint16_t>(header.frame_num);
  p.target_slot = slot;
  p.top_poc = current.top_poc;
  p.bottom_poc = current.bottom_poc;
  parser_.parameter_sets()->effective_scaling(sps, pps, p.scaling4, p.scaling8);
  // The references the buffer holds now, in its slot order (the engine keeps their samples in their slots). The frame of a second field
  // is one of them when its first field is a reference (a P or B second field may predict from it).
  uint32_t r = 0;
  for (int i = 0; i < h264::kMaxPictures && r < kNvfVpMaxReferences; ++i) {
    const h264::PictureInfo& ref = infos_[i];
    const bool own_first_field = &ref == &current && second_field && (ref.field_ref[0] | ref.field_ref[1]) != 0;
    if ((&ref == &current && !own_first_field) || !ref.in_use || !ref.is_ref || hw_of_[i] < 0) continue;
    NvFermiVpH264Reference& e = p.refs[r];
    e.valid = true;
    e.slot = static_cast<uint8_t>(hw_of_[i]);
    e.top_is_reference = ref.field_ref[0] != 0;
    e.bottom_is_reference = ref.field_ref[1] != 0;
    e.long_term = ref.is_long;
    e.field_coded = ref.field_coded;
    // Kepler 6.2: a field's marking only when that field has been decoded.
    e.top_marking = (ref.decoded & 1) != 0 ? ref.field_ref[0] : 0;
    e.bottom_marking = (ref.decoded & 2) != 0 ? ref.field_ref[1] : 0;
    e.top_poc = ref.top_poc;
    e.bottom_poc = ref.bottom_poc;
    e.frame_idx = static_cast<uint32_t>(ref.is_long ? ref.long_term_idx : ref.frame_num);
    job->ref_slots[r] = e.slot;
    ++r;
  }
  job->h264 = out;
  job->target_slot = slot;
}

bool NvFermiH264Decoder::read_back(int slot, int parity) {
  VideoFrameBuffer& frame = *frames_[slot];
  const ByteView luma = frame.plane(0), chroma = frame.plane(1);
  const uint32_t luma_stride = frame.format().plane_stride(0), chroma_stride = frame.format().plane_stride(1);
  // A field picture: only the frame lines of its parity (PPP converted the whole slot, whose other field is another picture's or stale).
  const auto wanted = [parity](uint32_t frame_row) { return parity < 0 || (frame_row & 1) == static_cast<uint32_t>(parity); };
  for (uint32_t y = 0; y < shown_h_; ++y) {
    if (!wanted(crop_y_ + y)) continue;
    if (!engine_.read_row(0, crop_y_ + y, crop_x_, luma.subview(uint64_t{y} * luma_stride, shown_w_))) [[unlikely]] return false;
  }
  // Chroma: the crop is in luma samples; an odd crop or width leaves the last pair's second byte to the frame's edge.
  const uint32_t chroma_rows = frame.format().chroma_height(), chroma_bytes = 2 * frame.format().chroma_width();
  const uint32_t cx = crop_x_ & ~1u;
  const uint32_t chroma_room = (static_cast<uint32_t>(mb_w_) * 16 / 2) * 2 - cx;
  const uint32_t copy = chroma_bytes < chroma_room ? chroma_bytes : chroma_room;
  for (uint32_t y = 0; y < chroma_rows; ++y) {
    if (!wanted(crop_y_ / 2 + y)) continue;
    if (!engine_.read_row(1, crop_y_ / 2 + y, cx, chroma.subview(uint64_t{y} * chroma_stride, copy))) [[unlikely]] return false;
  }
  return true;
}

bool NvFermiH264Decoder::decode_picture(ConstByteView packet, ArrayView<const H264Slice> group, int64_t pts) {
  const H264Slice& first = group[0];
  const h264::Sps* sps = parser_.sps_for(first.header);
  const h264::Pps* pps = parser_.pps_for(first.header);
  if (sps == nullptr || pps == nullptr) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  // As the CPU decoder: nothing decodes before an IDR picture (an I picture will do to start with).
  if (waiting_for_idr_ && !first.header.idr() && first.header.type != h264::kSliceI) return false;
  if (!configured_ || mb_w_ != sps->mb_w || mb_h_ != sps->mb_h) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  sps_ = sps;
  dpb_.set_sps(sps);
  h264::PictureInfo* cur = dpb_.begin_picture(first.header, pts);
  if (cur == nullptr) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  if (!ensure_frame(cur->slot)) [[unlikely]] {
    dpb_.abort_picture();
    ++stats_.errors;
    return false;
  }
  cur->has_memory = true;
  waiting_for_idr_ = false;
  // The picture's structure (1 top field, 2 bottom field, 3 frame) and whether it completes a field pair.
  const bool field = dpb_.structure() != 3;
  const int parity = field ? (dpb_.structure() == 2 ? 1 : 0) : -1;
  const bool second = field && dpb_.second_field();
  if (field && !second) paint_grey(cur->slot, -1);   // (the other field stays grey unless its picture comes)

  bool decoded = false;
  uint8_t slot = 0;
  bool into_first = false;
  nals_.clear();
  bool gathered = true;
  for (const H264Slice& s : group) {
    ConstByteView nal;
    if (!packet.try_subview(s.nal_offset, s.nal_size, &nal) || nal.empty() || !nals_.push_back(nal)) [[unlikely]] gathered = false;
  }
  if (gathered && group.size() <= kNvfVpMaxSlicesH264 && assign_slot(*cur, second, &slot, &into_first)) {
    NvFermiVpH264Picture picture;
    NvFermiVdPicture job;
    job.slices = nals_.view();
    job.add_start_codes = true;
    job.slice_count = static_cast<uint32_t>(group.size());
    fill_picture(*sps, *pps, first.header, *cur, slot, into_first, &picture, &job);
    decoded = engine_.decode(job) && read_back(cur->slot, parity);
  }
  if (!decoded) {
    // A picture the engine could not decode: mid-grey, as the CPU decoder shows what it cannot decode, and the buffer kept in order.
    ++stats_.errors;
    paint_grey(cur->slot, parity);
  } else {
    ++decoded_;
  }
  dpb_.finish_picture(group[group.size() - 1].header);
  return decoded;
}

SubmitResult NvFermiH264Decoder::submit(const VideoPacket& packet) {
  if (engine_.lost()) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (dpb_.output_ready()) return SubmitResult::Full;
  if (!parser_.parse(packet.data, &slices_)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  const ArrayView<const H264Slice> all = slices_.view();
  if (!all.empty()) {
    const H264Slice& first = all[0];
    const h264::Sps* sps = parser_.sps_for(first.header);
    if (sps == nullptr) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    if (!configured_ || mb_w_ != sps->mb_w || mb_h_ != sps->mb_h) {
      // Nothing decodes before the first IDR (or I) picture, and a new size needs a new layout: first let every picture of the old one out.
      if (!configured_ && !first.header.idr() && first.header.type != h264::kSliceI) [[unlikely]] {
        ++stats_.errors;
        return SubmitResult::Invalid;
      }
      dpb_.bump_output(true);
      if (dpb_.output_ready()) {
        parser_.reset();   // (the packet comes again)
        return SubmitResult::Full;
      }
      dpb_.set_sps(sps);
      dpb_.clear_pictures();
      if (!configure_stream(*sps)) [[unlikely]] {
        ++stats_.errors;
        return SubmitResult::Invalid;
      }
    }
  }
  uint64_t i = 0;
  const uint64_t n = all.size();
  while (i < n) {
    uint64_t j = i + 1;
    while (j < n && !all[j].starts_picture) ++j;
    (void)decode_picture(packet.data, all.subview(i, j - i), packet.pts_us);
    i = j;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

bool NvFermiH264Decoder::receive(VideoFrame* frame) {
  h264::PictureInfo* p = dpb_.take_output();
  if (p == nullptr || sps_ == nullptr) return false;
  if (!frames_[p->slot] || !frames_[p->slot]->valid()) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  VideoFrame in = frames_[p->slot]->frame(p->pts, p->keyframe);
  in.limited_range = !sps_->full_range;
  if (!out_.allocate({shown_w_, shown_h_, config_.output}) || !convert_frame(in, out_)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  *frame = out_.frame(p->pts, p->keyframe);
  frame->limited_range = in.limited_range && config_.output != PixelFormat::Bgra8888;
  ++stats_.frames;
  return true;
}

void NvFermiH264Decoder::reset() {
  dpb_.reset();
  for (int8_t& h : hw_of_) h = -1;
  waiting_for_idr_ = true;
  parser_.reset();
}

VideoFormat NvFermiH264Decoder::output_format() const {
  VideoFormat f;
  if (sps_ != nullptr && configured_) {
    f.width = shown_w_;
    f.height = shown_h_;
    f.pixel_format = config_.output;
  }
  return f;
}

VideoCodecStatistics NvFermiH264Decoder::statistics() const { return stats_; }

// ---- VC-1 ----

namespace {

// The frame start code (SMPTE 421M annex E) that Mesa's VDPAU state tracker puts in front of an Advanced profile frame given without one.
constexpr uint8_t kVc1FrameStartCode[4] = {0x00, 0x00, 0x01, 0x0d};

bool has_start_code(ConstByteView unit) { return unit.size() >= 4 && unit[0] == 0 && unit[1] == 0 && unit[2] == 1; }

}  // namespace

NvFermiStatus nvf_vd_vc1_picture(const vc1::SequenceHeader& seq, const vc1::PictureHeader& pic, NvFermiVpVc1Picture* out) {
  // Kepler 5.2 / 6.2: profile 1 main, 2 advanced (simple is refused by VP, Kepler 6.1; Complex has no engine value).
  if ((seq.profile != vc1::kMain && seq.profile != vc1::kAdvanced) || pic.pq < 1 || pic.pq > 31) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  NvFermiVpVc1Picture p;
  p.profile = seq.profile == vc1::kAdvanced ? 2 : 1;
  p.postprocflag = seq.postprocflag;
  p.pulldown = seq.broadcast;           // (the sequence header's PULLDOWN flag)
  p.interlace = seq.interlace;
  p.tfcntrflag = seq.tfcntrflag;
  p.finterpflag = seq.finterpflag;
  p.psf = seq.psf;
  p.multires = seq.multires;
  p.syncmarker = seq.resync_marker;
  p.rangered = seq.rangered;
  // The entry point's fields (Advanced profile), which Vc1Decoder has put over the sequence's.
  p.panscan_flag = seq.panscanflag;
  p.refdist_flag = seq.refdist_flag;
  p.extended_mv = seq.extended_mv;
  p.extended_dmv = seq.extended_dmv;
  p.overlap = seq.overlap;
  p.vstransform = seq.vstransform;
  p.loopfilter = seq.loop_filter;
  p.fastuvmc = seq.fastuvmc;
  p.maxbframes = static_cast<uint8_t>(seq.max_b_frames);
  p.dquant = static_cast<uint8_t>(seq.dquant);
  p.quantizer = static_cast<uint8_t>(seq.quantizer_mode);
  p.pquant = static_cast<uint8_t>(pic.pq);
  *out = p;
  return NvFermiStatus::Ok;
}

NvFermiVc1Decoder::NvFermiVc1Decoder(allocators::IAllocator& allocator, NvFermiVideoCodec& codec, const DecoderConfig& config)
    : ucode_(allocator), config_(config), engine_(codec.shared()), cpu_(allocator), units_(allocator), row_(allocator), out_(allocator) {
  (void)ucode_.take(codec, NvFermiVpCodec::Vc1);
  for (int8_t& h : hw_of_) h = -1;
}

bool NvFermiVc1Decoder::prepare() {
  if (!ucode_.ready) [[unlikely]] return false;
  cpu_.set_offload(this);
  // Simple and Main profile: the sequence header is the codec configuration (read with the offload in place, which is asked about the
  // stream then). Advanced profile has it in the stream, or the configuration holds its units.
  if (!config_.codec_config.empty() && !cpu_.configure(config_.codec_config, config_.width, config_.height)) [[unlikely]] return false;
  return true;
}

void NvFermiVc1Decoder::reset() {
  cpu_.reset();
  for (int8_t& h : hw_of_) h = -1;
}

bool NvFermiVc1Decoder::accepts(const vc1::SequenceHeader& seq) {
  // A session whose engine was lost keeps the stream it started (its pictures go grey) rather than switching decoders mid-stream.
  if (engine_.lost()) return engine_.is_open();
  if (seq.profile != vc1::kMain && seq.profile != vc1::kAdvanced) return false;   // Simple: Kepler 6.1
  if (seq.interlace || seq.postprocflag) return false;                             // Kepler 6.2 and 8 (see the header)
  // Mesa's VC-1 PPP takes whole macroblocks only (nvc0_video_ppp.c asserts both sizes are multiples of 16; status file decisions).
  if (seq.width <= 0 || seq.height <= 0 || ((seq.width | seq.height) & 15) != 0) return false;
  const uint32_t width = static_cast<uint32_t>(seq.width), height = static_cast<uint32_t>(seq.height);
  if (engine_.is_open() && width == width_ && height == height_) return true;
  if (!ucode_.ready || engine_.detached()) return false;   // (after a detach the CPU decoder takes the stream at its next sequence)
  NvFermiVpLayout layout;
  return nvf_vp_layout(ucode_.generation, NvFermiVpCodec::Vc1, width, height, kNvfVdVc1Slots - 1, &layout) == NvFermiStatus::Ok;
}

bool NvFermiVc1Decoder::open_for(const vc1::SequenceHeader& seq) {
  width_ = static_cast<uint32_t>(seq.width);
  height_ = static_cast<uint32_t>(seq.height);
  for (int8_t& h : hw_of_) h = -1;
  // Two references (forward, backward) and the picture being decoded: max_references 2, the null slot 3.
  return engine_.open(NvFermiVpCodec::Vc1, width_, height_, kNvfVdVc1Slots - 1, ucode_.image.view(), ucode_.sizes);
}

// Frees the hardware slots of pool entries that are no longer anchors and marks the ones still taken.
void NvFermiVc1Decoder::release_unkept(const vc1::OffloadPicture& picture, bool* taken) {
  bool keep[vc1::kPoolSize] = {};
  for (int a : picture.anchor_slot) {
    if (a >= 0 && a < vc1::kPoolSize) keep[a] = true;
  }
  for (int i = 0; i < vc1::kPoolSize; ++i) {
    if (!keep[i]) hw_of_[i] = -1;
    if (hw_of_[i] >= 0) taken[hw_of_[i]] = true;
  }
}

// The picture's units for the bitstream buffer, in stream order; an Advanced profile frame without a start code gets the frame's.
bool NvFermiVc1Decoder::gather(const vc1::OffloadPicture& picture) {
  units_.clear();
  if (picture.units.empty()) [[unlikely]] return false;
  if (picture.seq->profile == vc1::kAdvanced && !has_start_code(picture.units[0]) &&
      !units_.push_back(ConstByteView(kVc1FrameStartCode, sizeof kVc1FrameStartCode))) [[unlikely]] {
    return false;
  }
  for (const ConstByteView& unit : picture.units) {
    if (unit.empty() || !units_.push_back(unit)) [[unlikely]] return false;
  }
  return true;
}

bool NvFermiVc1Decoder::read_back(const vc1::OffloadPicture& picture) {
  const uint32_t stride0 = static_cast<uint32_t>(picture.stride[0]);
  for (uint32_t y = 0; y < height_; ++y) {
    ByteView to;
    if (!picture.plane[0].try_subview(uint64_t{y} * stride0, width_, &to) || !engine_.read_row(0, y, 0, to)) [[unlikely]] return false;
  }
  const uint32_t half_w = width_ / 2, half_h = height_ / 2;
  row_.clear();
  if (!row_.put_zeros(uint64_t{half_w} * 2)) [[unlikely]] return false;
  const ByteView row = row_.writable_view();
  for (uint32_t y = 0; y < half_h; ++y) {
    ByteView u, v;
    if (!engine_.read_row(1, y, 0, row) ||
        !picture.plane[1].try_subview(uint64_t{y} * static_cast<uint32_t>(picture.stride[1]), half_w, &u) ||
        !picture.plane[2].try_subview(uint64_t{y} * static_cast<uint32_t>(picture.stride[2]), half_w, &v)) [[unlikely]] {
      return false;
    }
    for (uint32_t x = 0; x < half_w; ++x) {
      u[x] = row[uint64_t{x} * 2];
      v[x] = row[uint64_t{x} * 2 + 1];
    }
  }
  return true;
}

bool NvFermiVc1Decoder::decode_picture(const vc1::OffloadPicture& picture) {
  if (picture.seq == nullptr || picture.pic == nullptr || engine_.lost() || picture.slot < 0 || picture.slot >= vc1::kPoolSize) [[unlikely]] {
    ++failed_;
    return false;
  }
  const vc1::SequenceHeader& seq = *picture.seq;
  if (!engine_.is_open() || width_ != static_cast<uint32_t>(seq.width) || height_ != static_cast<uint32_t>(seq.height)) {
    if (!open_for(seq)) [[unlikely]] {
      ++failed_;
      return false;
    }
  }
  const auto hw = [&](int pool) -> uint8_t {
    if (pool < 0 || pool >= vc1::kPoolSize || hw_of_[pool] < 0) return 0xff;
    return static_cast<uint8_t>(hw_of_[pool]);
  };
  bool taken[kNvfVdVc1Slots] = {};
  release_unkept(picture, taken);
  if (picture.pic->skipped) {
    // The CPU decoder has copied the anchor the picture repeats (Advanced profile PTYPE "skipped", Main profile an empty frame): the
    // engine is sent nothing, and the picture shares that anchor's slot as a reference for the pictures after it.
    const uint8_t from = hw(picture.forward_slot);
    if (from == 0xff) [[unlikely]] {
      ++failed_;
      return false;
    }
    hw_of_[picture.slot] = static_cast<int8_t>(from);
    ++repeated_;
    return true;
  }
  uint8_t target = 0xff;
  for (uint32_t s = 0; s < kNvfVdVc1Slots && target == 0xff; ++s) {
    if (!taken[s]) target = static_cast<uint8_t>(s);
  }
  NvFermiVpVc1Picture p;
  if (target == 0xff || nvf_vd_vc1_picture(seq, *picture.pic, &p) != NvFermiStatus::Ok || !gather(picture)) [[unlikely]] {
    ++failed_;
    return false;
  }
  hw_of_[picture.slot] = static_cast<int8_t>(target);
  NvFermiVdPicture job;
  job.slices = units_.view();
  job.add_start_codes = false;   // (the units carry their own, or got the frame's above)
  job.slice_count = 1;           // (Kepler 4: one slice record for VC-1; the firmware finds the slice units in the stream)
  job.vc1 = &p;
  job.vc1_pquant = p.pquant;
  job.target_slot = target;
  // Forward and backward anchors; one that is missing (an I picture, a P picture's backward) is the null slot (Kepler 6.3 step 4).
  job.ref_slots[0] = hw(picture.forward_slot);
  job.ref_slots[1] = hw(picture.backward_slot);
  if (!engine_.decode(job) || !read_back(picture)) {
    hw_of_[picture.slot] = -1;
    ++failed_;
    return false;
  }
  ++decoded_;
  return true;
}

SubmitResult NvFermiVc1Decoder::submit(const VideoPacket& packet) {
  if (cpu_.ready()) return SubmitResult::Full;
  if (!cpu_.decode(packet.data, packet.pts_us)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

bool NvFermiVc1Decoder::receive(VideoFrame* frame) {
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

VideoFormat NvFermiVc1Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics NvFermiVc1Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_;
  return s;
}

UniquePointer<IVideoDecoder> nvf_vd_create_session(allocators::IAllocator& allocator, NvFermiVideoCodec& codec, const DecoderConfig& config) {
  if (config.codec == VideoCodec::Vc1) {
    UniquePointer<NvFermiVc1Decoder> session = UniquePointer<NvFermiVc1Decoder>::make(allocator, allocator, codec, config);
    if (!session || !session->prepare()) return UniquePointer<IVideoDecoder>();
    return UniquePointer<IVideoDecoder>(static_cast<UniquePointer<NvFermiVc1Decoder>&&>(session));
  }
  if (config.codec == VideoCodec::Mpeg2) {
    if (!config.codec_config.empty()) return UniquePointer<IVideoDecoder>();   // (MPEG-2 has no configuration record)
    return UniquePointer<IVideoDecoder>(UniquePointer<NvFermiMpeg12Decoder>::make(allocator, allocator, codec, config));
  }
  if (config.codec == VideoCodec::H264) {
    UniquePointer<NvFermiH264Decoder> session = UniquePointer<NvFermiH264Decoder>::make(allocator, allocator, codec, config);
    if (!session || !session->prepare()) return UniquePointer<IVideoDecoder>();
    return UniquePointer<IVideoDecoder>(static_cast<UniquePointer<NvFermiH264Decoder>&&>(session));
  }
  return UniquePointer<IVideoDecoder>();
}

}  // namespace hardware::nv_fermi

#endif  // defined(NVF_VIDEO_CODEC)
