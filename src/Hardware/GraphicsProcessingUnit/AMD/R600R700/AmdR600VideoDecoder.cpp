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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600VideoDecoder.hpp"

namespace hardware::amd_r600 {

namespace ud = uvd_decode;

namespace {
constexpr uint8_t kStartCode[3] = {0, 0, 1};
constexpr uint8_t kVc1FrameStartCode[4] = {0, 0, 1, 0x0D};
// 13.2: the VC-1 DPB is sized for the API's maximum reference count, two anchors for this codec (the formula's minimum of 5 wins).
constexpr uint32_t kVc1References = 2;

void put_le32(ByteView out, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) out[i] = static_cast<uint8_t>(value >> (8 * i));
}
}  // namespace

// --- AmdR600UvdStream ----------------------------------------------------------------------------------------------------------------

AmdR600UvdStream::AmdR600UvdStream(allocators::IAllocator& allocator, AmdR600VideoEngine& engine)
    : engine_(engine), message_(allocator), row_(allocator) {}

AmdR600UvdStream::~AmdR600UvdStream() { close(); }

void AmdR600UvdStream::wedge() { wedged_ = true; }

bool AmdR600UvdStream::run(ArrayView<uint32_t> ib, ArrayView<const AmdR600VideoBuffer* const> relocs, amd_radeon::RingFence* fence) {
  amd_radeon::CsError error = amd_radeon::CsError::Ok;
  const AmdR600VideoJob job = engine_.submit(ib, relocs, client_, fence, &error);
  return job == AmdR600VideoJob::Ok;
}

bool AmdR600UvdStream::session_message(bool create) {
  if (message_.size() != ud::kMessageBytes) [[unlikely]] return false;
  ByteView image = message_.writable_view();
  const ud::Status built = create ? ud::create_message(image, handle_, codec_, width_, height_, dpb_bytes_) : ud::destroy_message(image, handle_);
  if (built != ud::Status::Ok) [[unlikely]] return false;
  Set& set = sets_[0];   // (no decode is in flight when a session message goes)
  if (!engine_.write(set.message, 0, ConstByteView(image))) [[unlikely]] return false;
  uint32_t ib[ud::kMessageIbWords];
  uint32_t words = 0;
  if (!ud::message_ib(ArrayView<uint32_t>(ib, ud::kMessageIbWords), {0, 0}, &words)) [[unlikely]] return false;
  const AmdR600VideoBuffer* relocs[1] = {&set.message};
  amd_radeon::RingFence fence;
  if (!run(ArrayView<uint32_t>(ib, words), ArrayView<const AmdR600VideoBuffer* const>(relocs, 1), &fence)) [[unlikely]] return false;
  if (!engine_.wait(fence)) [[unlikely]] {
    wedge();
    return false;
  }
  return true;
}

bool AmdR600UvdStream::open(ud::Codec codec, uint32_t width, uint32_t height, uint32_t max_references) {
  close();
  if (wedged_ || !engine_.usable()) [[unlikely]] return false;
  uint32_t dpb = 0;
  ud::Target target;
  if (!ud::dpb_bytes(codec, width, height, max_references, &dpb) || !ud::target_layout(width, height, false, engine_.engine_config(), &target))
      [[unlikely]] {
    return false;
  }
  codec_ = codec;
  width_ = width;
  height_ = height;
  dpb_bytes_ = dpb;
  target_ = target;
  tile_config_ = ud::surface_tile_config(engine_.engine_config());
  message_.clear();
  if (!message_.put_zeros(ud::kMessageBytes)) [[unlikely]] return false;
  // 13.2 "Buffers": every buffer its own object, cleared once at creation.
  bool ok = engine_.allocate(AmdR600VideoMemory::Vram, dpb, false, true, &dpb_);
  for (Set& set : sets_) {
    ok = ok && engine_.allocate(AmdR600VideoMemory::Gtt, ud::kMessageBufferBytes, true, true, &set.message) &&
         engine_.allocate(AmdR600VideoMemory::Gtt, ud::initial_bitstream_bytes(width, height), false, true, &set.bitstream) &&
         engine_.allocate(AmdR600VideoMemory::Vram, target.bytes, false, true, &set.target);
    set.pending = false;
    set.fence = amd_radeon::RingFence{};
  }
  if (!ok) [[unlikely]] {
    free_buffers(false);
    return false;
  }
  client_ = engine_.new_client();
  // 13.2 sequence 1, as a submission that is waited for: a failed one is a failed create. A handle another stream holds is refused by
  // the stream check: the next one is tried.
  for (uint32_t attempt = 0; attempt < 4; ++attempt) {
    handle_ = engine_.new_handle();
    if (session_message(true)) {
      open_ = true;
      next_ = 0;
      frame_counter_ = 0;
      return true;
    }
    if (wedged_) break;
  }
  engine_.close_client(client_);
  free_buffers(wedged_);
  return false;
}

void AmdR600UvdStream::free_buffers(bool quarantine) {
  auto give_back = [&](AmdR600VideoBuffer& buffer) {
    if (quarantine) {
      engine_.quarantine(buffer);
    } else {
      engine_.release(buffer);
    }
  };
  give_back(dpb_);
  for (Set& set : sets_) {
    give_back(set.message);
    give_back(set.bitstream);
    give_back(set.target);
    set.pending = false;
    set.fence = amd_radeon::RingFence{};
  }
}

void AmdR600UvdStream::close() {
  if (!open_) return;
  for (uint32_t i = 0; i < ud::kBufferSets && !wedged_; ++i) {
    if (sets_[i].pending) (void)finish(static_cast<int>(i));
  }
  // 13.2 sequence 3 (when the engine still answers); the destroys of whatever is left go through the client's close.
  if (!wedged_ && engine_.usable()) (void)session_message(false);
  engine_.close_client(client_);
  free_buffers(wedged_);
  open_ = false;
  width_ = height_ = 0;
}

int AmdR600UvdStream::next_set() {
  if (!open_ || wedged_) [[unlikely]] return -1;
  const int set = static_cast<int>(next_);
  if (sets_[set].pending && !finish(set)) [[unlikely]] return -1;
  return set;
}

ud::DecodeCommon AmdR600UvdStream::common(uint64_t bitstream_bytes) {
  ud::DecodeCommon common;
  common.handle = handle_;
  common.feedback_number = ++frame_counter_;
  common.width = width_;
  common.height = height_;
  common.dpb_bytes = static_cast<uint32_t>(dpb_.bytes());
  common.bitstream_bytes = bitstream_bytes;
  common.target = &target_;
  common.surf_tile_config = tile_config_;
  return common;
}

bool AmdR600UvdStream::send(int index, ConstByteView bitstream) {
  if (!open_ || wedged_ || index < 0 || index >= int(ud::kBufferSets)) [[unlikely]] return false;
  Set& set = sets_[index];
  if (set.pending && !finish(index)) [[unlikely]] return false;
  if (bitstream.empty() || message_.size() != ud::kMessageBytes) [[unlikely]] return false;
  // 13.2 "Bitstream": grown when a picture needs more (the set is idle here, so the old object can go at once).
  if (bitstream.size() > set.bitstream.bytes()) {
    AmdR600VideoBuffer larger;
    if (!engine_.allocate(AmdR600VideoMemory::Gtt, bitstream.size(), false, true, &larger)) [[unlikely]] return false;
    engine_.release(set.bitstream);
    set.bitstream = static_cast<AmdR600VideoBuffer&&>(larger);
  }
  uint8_t feedback[4];
  put_le32(ByteView(feedback, 4), ud::kFeedbackBytes);
  if (!engine_.write(set.bitstream, 0, bitstream) || !engine_.write(set.message, 0, message_.view()) ||
      !engine_.write(set.message, ud::kFeedbackOffset, ConstByteView(feedback, 4))) [[unlikely]] {
    return false;
  }
  // 13.2 sequence 2: message (0), DPB (1), bitstream (0x100), target (2), feedback (3, at 0x1000 of the message buffer), then start.
  uint32_t ib[ud::kDecodeIbWords];
  uint32_t words = 0;
  const ud::DecodeBuffers refs{{0, 0}, {1, 0}, {2, 0}, {3, 0}, {0, ud::kFeedbackOffset}};
  if (!ud::decode_ib(ArrayView<uint32_t>(ib, ud::kDecodeIbWords), refs, &words)) [[unlikely]] return false;
  const AmdR600VideoBuffer* relocs[4] = {&set.message, &dpb_, &set.bitstream, &set.target};
  amd_radeon::RingFence fence;
  if (!run(ArrayView<uint32_t>(ib, words), ArrayView<const AmdR600VideoBuffer* const>(relocs, 4), &fence)) [[unlikely]] return false;
  set.fence = fence;
  set.pending = true;
  next_ = (next_ + 1) % ud::kBufferSets;
  ++sent_;
  return true;
}

bool AmdR600UvdStream::finish(int index) {
  if (index < 0 || index >= int(ud::kBufferSets)) [[unlikely]] return false;
  Set& set = sets_[index];
  if (!set.pending) return !wedged_;
  set.pending = false;
  if (!engine_.wait(set.fence)) [[unlikely]] {
    wedge();
    return false;
  }
  return true;
}

bool AmdR600UvdStream::read_nv12(int index, uint32_t x, uint32_t y, uint32_t width, uint32_t height, VideoFrameBuffer& frame) {
  if (index < 0 || index >= int(ud::kBufferSets) || sets_[index].pending || wedged_) [[unlikely]] return false;
  if (x > target_.width || width > target_.width - x || y > height_ || height > height_ - y || (x & 1) != 0 || (y & 1) != 0) [[unlikely]] {
    return false;
  }
  if (!frame.valid() || frame.format().pixel_format != PixelFormat::Nv12 || frame.format().width != width || frame.format().height != height)
      [[unlikely]] {
    return false;
  }
  const AmdR600VideoBuffer& target = sets_[index].target;
  const ByteView luma = frame.plane(0), chroma = frame.plane(1);
  const uint32_t luma_stride = frame.format().plane_stride(0), chroma_stride = frame.format().plane_stride(1);
  for (uint32_t row = 0; row < height; ++row) {
    ByteView line;
    if (!luma.try_subview(uint64_t{row} * luma_stride, width, &line) ||
        !engine_.read(target, target_.luma_top + uint64_t{target_.luma_pitch} * (y + row) + x, line)) [[unlikely]] {
      return false;
    }
  }
  const uint32_t chroma_rows = frame.format().chroma_height(), chroma_bytes = 2 * frame.format().chroma_width();
  const uint64_t chroma_pitch_bytes = uint64_t{target_.chroma_pitch} * 2;   // R8G8 elements
  for (uint32_t row = 0; row < chroma_rows; ++row) {
    ByteView line;
    if (!chroma.try_subview(uint64_t{row} * chroma_stride, chroma_bytes, &line) ||
        !engine_.read(target, target_.chroma_top + chroma_pitch_bytes * (y / 2 + row) + x, line)) [[unlikely]] {
      return false;
    }
  }
  return true;
}

bool AmdR600UvdStream::read_i420(int index, ArrayView<const ByteView> planes, ArrayView<const int> strides) {
  if (index < 0 || index >= int(ud::kBufferSets) || sets_[index].pending || wedged_ || planes.size() < 3 || strides.size() < 3) [[unlikely]] {
    return false;
  }
  const AmdR600VideoBuffer& target = sets_[index].target;
  for (uint32_t row = 0; row < height_; ++row) {
    ByteView line;
    if (strides[0] <= 0 || !planes[0].try_subview(uint64_t{row} * static_cast<uint32_t>(strides[0]), width_, &line) ||
        !engine_.read(target, target_.luma_top + uint64_t{target_.luma_pitch} * row, line)) [[unlikely]] {
      return false;
    }
  }
  const uint32_t half_w = width_ / 2, half_h = height_ / 2;
  row_.clear();
  if (!row_.put_zeros(uint64_t{half_w} * 2)) [[unlikely]] return false;
  const ByteView pairs = row_.writable_view();
  const uint64_t chroma_pitch_bytes = uint64_t{target_.chroma_pitch} * 2;
  for (uint32_t row = 0; row < half_h; ++row) {
    ByteView u, v;
    if (strides[1] <= 0 || strides[2] <= 0 || !engine_.read(target, target_.chroma_top + chroma_pitch_bytes * row, pairs) ||
        !planes[1].try_subview(uint64_t{row} * static_cast<uint32_t>(strides[1]), half_w, &u) ||
        !planes[2].try_subview(uint64_t{row} * static_cast<uint32_t>(strides[2]), half_w, &v)) [[unlikely]] {
      return false;
    }
    for (uint32_t i = 0; i < half_w; ++i) {
      u[i] = pairs[uint64_t{i} * 2];
      v[i] = pairs[uint64_t{i} * 2 + 1];
    }
  }
  return true;
}

// --- H.264 -----------------------------------------------------------------------------------------------------------------------------

bool AmdR600H264Decoder::takes(const h264::Sps& sps) {
  uint32_t profile = 0;
  if (!ud::h264_profile_code(static_cast<uint32_t>(sps.profile_idc), &profile)) return false;
  if (sps.mb_w < 1 || sps.mb_h < 1 || sps.chroma_format_idc != 1 || !sps.frame_mbs_only || sps.mbaff) return false;
  const uint64_t width = uint64_t{static_cast<uint32_t>(sps.mb_w)} * 16, height = uint64_t{static_cast<uint32_t>(sps.mb_h)} * 16;
  if (width > ud::kMaxWidth || height > ud::kMaxHeight) return false;
  if (sps.crop_l < 0 || sps.crop_r < 0 || sps.crop_t < 0 || sps.crop_b < 0) [[unlikely]] return false;
  return uint64_t(sps.crop_l) + uint64_t(sps.crop_r) < width && uint64_t(sps.crop_t) + uint64_t(sps.crop_b) < height;
}

bool AmdR600H264Decoder::fill_picture(const h264::ParameterSets& sets, const h264::Sps& sps, const h264::Pps& pps,
                                      const h264::SliceHeader& first, int32_t top_poc, int32_t bottom_poc,
                                      ArrayView<const h264::PictureInfo* const> references, ud::H264Picture* out) {
  if (pps.num_slice_groups < 1 || pps.num_slice_groups > 8 || sps.log2_max_frame_num < 4) [[unlikely]] return false;
  ud::H264Picture p;
  p.profile_idc = static_cast<uint32_t>(sps.profile_idc);
  p.level_idc = static_cast<uint32_t>(sps.level_idc);
  p.direct_8x8_inference = sps.direct_8x8_inference;
  p.mb_adaptive_frame_field = sps.mbaff;
  p.frame_mbs_only = sps.frame_mbs_only;
  p.delta_pic_order_always_zero = sps.delta_pic_order_always_zero;
  p.transform_8x8_mode = pps.transform_8x8;
  p.redundant_pic_cnt_present = pps.redundant_pic_cnt_present;
  p.constrained_intra_pred = pps.constrained_intra_pred;
  p.deblocking_filter_control_present = pps.deblocking_control;
  p.weighted_pred = pps.weighted_pred;
  p.bottom_field_pic_order_in_frame_present = pps.bottom_field_pic_order;
  p.entropy_coding_mode = pps.cabac;
  p.weighted_bipred_idc = static_cast<uint32_t>(pps.weighted_bipred_idc & 3);
  p.bit_depth_luma_minus8 = 0;     // (the profiles these chips take are 8-bit)
  p.bit_depth_chroma_minus8 = 0;
  p.log2_max_frame_num_minus4 = static_cast<uint32_t>(sps.log2_max_frame_num - 4);
  p.pic_order_cnt_type = static_cast<uint32_t>(sps.poc_type);
  p.log2_max_pic_order_cnt_lsb_minus4 = static_cast<uint32_t>(sps.log2_max_poc_lsb > 4 ? sps.log2_max_poc_lsb - 4 : 0);
  p.chroma_format = static_cast<uint32_t>(sps.chroma_format_idc);
  p.num_slice_groups_minus1 = static_cast<uint32_t>(pps.num_slice_groups - 1);
  p.pic_init_qp_minus26 = pps.pic_init_qp - 26;
  p.chroma_qp_index_offset = pps.chroma_qp_offset[0];
  p.second_chroma_qp_index_offset = pps.chroma_qp_offset[1];
  uint8_t w4[6][16], w8[2][64];
  sets.effective_scaling(sps, pps, w4, w8);
  h264::ParameterSets::scaling_to_bitstream_order(w4, w8, p.scaling_list_4x4, p.scaling_list_8x8);
  p.num_ref_frames = static_cast<uint32_t>(sps.max_num_ref_frames);
  const int l0 = first.num_ref_override ? first.num_ref_idx[0] : pps.num_ref_idx_default[0];
  const int l1 = first.num_ref_override ? first.num_ref_idx[1] : pps.num_ref_idx_default[1];
  p.num_ref_idx_l0_active_minus1 = static_cast<uint32_t>(l0 > 0 ? l0 - 1 : 0);
  p.num_ref_idx_l1_active_minus1 = static_cast<uint32_t>(l1 > 0 ? l1 - 1 : 0);
  p.frame_num = static_cast<uint32_t>(first.frame_num);
  p.curr_field_order_cnt[0] = top_poc;
  p.curr_field_order_cnt[1] = bottom_poc;
  // 13.2: the references only through their frame numbers (LongTermFrameIdx for a long-term one) and order counts.
  uint32_t n = 0;
  for (const h264::PictureInfo* reference : references) {
    if (reference == nullptr || n >= 16) continue;
    p.frame_num_list[n] = static_cast<uint32_t>(reference->is_long ? reference->long_term_idx : reference->frame_num);
    p.field_order_cnt_list[n][0] = reference->top_poc;
    p.field_order_cnt_list[n][1] = reference->bottom_poc;
    ++n;
  }
  *out = p;
  return true;
}

AmdR600H264Decoder::AmdR600H264Decoder(allocators::IAllocator& allocator, AmdR600VideoEngine& engine, const DecoderConfig& config)
    : allocator_(allocator), engine_(engine), config_(config), stream_(allocator, engine), parser_(allocator), slices_(allocator),
      bits_(allocator), out_(allocator) {
  h264::PictureInfo* slots[h264::kMaxPictures];
  for (int i = 0; i < h264::kMaxPictures; ++i) slots[i] = &infos_[i];
  dpb_.attach(slots, h264::kMaxPictures);
}

AmdR600H264Decoder::~AmdR600H264Decoder() {
  complete_all();
  stream_.close();
}

bool AmdR600H264Decoder::prepare() {
  if (!engine_.usable()) return false;
  if (config_.codec_config.empty()) return true;
  if (!parser_.configure(config_.codec_config)) [[unlikely]] return false;
  const h264::ParameterSets* sets = parser_.parameter_sets();
  if (!sets) return true;
  for (const h264::Sps& sps : sets->sps) {
    if (!sps.valid) continue;
    dpb_.set_sps(&sps);
    return configure(sps);   // (a stream with another size reconfigures at its first picture)
  }
  return true;
}

bool AmdR600H264Decoder::configure(const h264::Sps& sps) {
  complete_all();
  configured_ = false;
  if (!takes(sps)) return false;
  const uint32_t width = static_cast<uint32_t>(sps.mb_w) * 16, height = static_cast<uint32_t>(sps.mb_h) * 16;
  if (!stream_.open(ud::Codec::H264, width, height, static_cast<uint32_t>(sps.max_num_ref_frames > 0 ? sps.max_num_ref_frames : 1))) {
    return false;
  }
  mb_w_ = sps.mb_w;
  mb_h_ = sps.mb_h;
  crop_x_ = static_cast<uint32_t>(sps.crop_l);
  crop_y_ = static_cast<uint32_t>(sps.crop_t);
  shown_w_ = width - crop_x_ - static_cast<uint32_t>(sps.crop_r);
  shown_h_ = height - crop_y_ - static_cast<uint32_t>(sps.crop_b);
  full_range_ = sps.full_range;
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    infos_[i].has_memory = false;
    frames_[i].reset();
  }
  configured_ = true;
  return true;
}

bool AmdR600H264Decoder::ensure_frame(int slot) {
  if (!frames_[slot]) {
    frames_[slot] = UniquePointer<VideoFrameBuffer>::make(allocator_, allocator_);
    if (!frames_[slot]) [[unlikely]] return false;
  }
  return frames_[slot]->allocate({shown_w_, shown_h_, PixelFormat::Nv12});
}

void AmdR600H264Decoder::paint_grey(int slot) {
  if (!frames_[slot] || !frames_[slot]->valid()) return;
  for (uint32_t p = 0; p < 2; ++p) frames_[slot]->plane(p).fill(128);
}

void AmdR600H264Decoder::complete(int set) {
  Pending& p = pending_[set];
  if (p.slot < 0) return;
  const bool ok = stream_.finish(set) && frames_[p.slot] &&
                  stream_.read_nv12(set, crop_x_, crop_y_, shown_w_, shown_h_, *frames_[p.slot]);
  if (ok) {
    ++decoded_;
  } else {
    ++stats_.errors;
    paint_grey(p.slot);   // (as the CPU decoder shows what it cannot decode)
  }
  p = Pending{};
}

void AmdR600H264Decoder::complete_all() {
  // In the order they were sent (the rotation), so a failure wedges no later than it would have.
  for (uint32_t i = 0; i < ud::kBufferSets; ++i) complete(static_cast<int>(i));
}

SubmitResult AmdR600H264Decoder::submit(const VideoPacket& packet) {
  if (stream_.wedged()) [[unlikely]] {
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
    if (!sps) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    if (!configured_ || mb_w_ != sps->mb_w || mb_h_ != sps->mb_h) {
      // Nothing decodes before the first IDR picture (an I picture will do), and a new size needs a new stream: what is held of the old
      // size goes out first.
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
      if (!configure(*sps)) [[unlikely]] {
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
    decode_picture(packet.data, all.subview(i, j - i), packet.pts_us);
    i = j;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

// The slices of one picture, each behind a start code, padded with zeros to the multiple of 128 bytes the message names (13.2).
bool AmdR600H264Decoder::gather(ConstByteView packet, ArrayView<const H264Slice> slices) {
  bits_.clear();
  for (const H264Slice& slice : slices) {
    ConstByteView nal;
    if (!packet.try_subview(slice.nal_offset, slice.nal_size, &nal) || nal.empty()) [[unlikely]] return false;
    if (!bits_.append(ConstByteView(kStartCode)) || !bits_.append(nal)) [[unlikely]] return false;
  }
  uint64_t padded = 0;
  if (bits_.size() == 0 || !ud::padded_bitstream_bytes(bits_.size(), &padded)) [[unlikely]] return false;
  return bits_.put_zeros(padded - bits_.size());
}

void AmdR600H264Decoder::decode_picture(ConstByteView packet, ArrayView<const H264Slice> group, int64_t pts) {
  const H264Slice& first = group[0];
  const h264::Sps* sps = parser_.sps_for(first.header);
  const h264::Pps* pps = parser_.pps_for(first.header);
  if (!sps || !pps) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  if (waiting_for_idr_ && !first.header.idr() && first.header.type != h264::kSliceI) return;
  if (!configured_ || mb_w_ != sps->mb_w || mb_h_ != sps->mb_h) [[unlikely]] {   // (a size change inside one packet)
    ++stats_.errors;
    return;
  }
  sps_ = sps;
  dpb_.set_sps(sps);
  // The set this picture goes into: the picture it held before is read back first.
  const int upcoming = stream_.peek_set();
  if (upcoming >= 0) complete(upcoming);
  const int set = upcoming >= 0 ? stream_.next_set() : -1;
  h264::PictureInfo* cur = dpb_.begin_picture(first.header, pts);
  if (!cur) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  if (!ensure_frame(cur->slot)) [[unlikely]] {
    dpb_.abort_picture();
    ++stats_.errors;
    return;
  }
  cur->has_memory = true;
  waiting_for_idr_ = false;
  const h264::PictureInfo* refs[16];
  uint32_t ref_count = 0;
  for (int slot = 0; slot < h264::kMaxPictures; ++slot) {
    const h264::PictureInfo& p = infos_[slot];
    if (&p == cur || !p.is_ref || ref_count >= 16) continue;
    refs[ref_count++] = &p;
  }
  bool sent = false;
  ud::H264Picture picture;
  if (set >= 0 && fill_picture(*parser_.parameter_sets(), *sps, *pps, first.header, cur->top_poc, cur->bottom_poc,
                               ArrayView<const h264::PictureInfo* const>(refs, ref_count), &picture) &&
      gather(packet, group)) {
    const ud::DecodeCommon common = stream_.common(bits_.size());
    if (ud::h264_decode_message(stream_.message(), common, picture) == ud::Status::Ok && stream_.send(set, bits_.view())) {
      pending_[set] = Pending{set, cur->slot};
      sent = true;
    }
  }
  if (!sent) {
    // A picture the engine was not given (damaged stream, refused, a wedged engine): mid-grey, and the DPB stays in order.
    ++stats_.errors;
    paint_grey(cur->slot);
  }
  dpb_.finish_picture(group[group.size() - 1].header);
}

bool AmdR600H264Decoder::receive(VideoFrame* frame) {
  if (!dpb_.output_ready()) return false;
  complete_all();   // (the picture to output may still be in the engine)
  h264::PictureInfo* p = dpb_.take_output();
  if (!p || !sps_) return false;
  if (!frames_[p->slot] || !frames_[p->slot]->valid()) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  VideoFrame in = frames_[p->slot]->frame(p->pts, p->keyframe);
  in.limited_range = !full_range_;
  if (!out_.allocate({shown_w_, shown_h_, config_.output}) || !convert_frame(in, out_)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  *frame = out_.frame(p->pts, p->keyframe);
  frame->limited_range = in.limited_range && config_.output != PixelFormat::Bgra8888;
  ++stats_.frames;
  return true;
}

void AmdR600H264Decoder::flush() { dpb_.bump_output(true); }

void AmdR600H264Decoder::reset() {
  complete_all();
  dpb_.reset();
  waiting_for_idr_ = true;
  parser_.reset();
}

VideoFormat AmdR600H264Decoder::output_format() const {
  VideoFormat f;
  if (configured_) {
    f.width = shown_w_;
    f.height = shown_h_;
    f.pixel_format = config_.output;
  }
  return f;
}

// --- VC-1 ------------------------------------------------------------------------------------------------------------------------------

void AmdR600Vc1Decoder::fill_picture(const vc1::SequenceHeader& seq, ud::Vc1Picture* out) {
  ud::Vc1Picture p;
  p.profile = seq.profile == vc1::kAdvanced ? ud::Vc1Profile::Advanced : seq.profile == vc1::kSimple ? ud::Vc1Profile::Simple : ud::Vc1Profile::Main;
  p.postprocflag = seq.postprocflag;
  p.pulldown = seq.broadcast;   // (the sequence header's PULLDOWN flag)
  p.interlace = seq.interlace;
  p.tfcntrflag = seq.tfcntrflag;
  p.finterpflag = seq.finterpflag;
  p.psf = seq.psf;
  p.range_mapy_flag = seq.range_mapy_flag;
  p.range_mapy = static_cast<uint32_t>(seq.range_mapy) & 7;
  p.range_mapuv_flag = seq.range_mapuv_flag;
  p.range_mapuv = static_cast<uint32_t>(seq.range_mapuv) & 7;
  p.multires = seq.multires;
  p.maxbframes = static_cast<uint32_t>(seq.max_b_frames) & 7;
  p.overlap = seq.overlap;
  p.quantizer = static_cast<uint32_t>(seq.quantizer_mode) & 3;
  p.panscan_flag = seq.panscanflag;
  p.refdist_flag = seq.refdist_flag;
  p.vstransform = seq.vstransform;
  p.syncmarker = seq.resync_marker;
  p.rangered = seq.rangered;
  p.extended_dmv = seq.extended_dmv;
  p.loopfilter = seq.loop_filter;
  p.fastuvmc = seq.fastuvmc;
  p.extended_mv = seq.extended_mv;
  p.dquant = static_cast<uint32_t>(seq.dquant) & 3;
  *out = p;
}

bool AmdR600Vc1Decoder::takes(const vc1::SequenceHeader& seq) {
  if (seq.mb_width <= 0 || seq.mb_height <= 0 || seq.interlace || seq.profile == vc1::kComplex) return false;
  const uint64_t width = uint64_t{static_cast<uint32_t>(seq.mb_width)} * 16, height = uint64_t{static_cast<uint32_t>(seq.mb_height)} * 16;
  return width <= ud::kMaxWidth && height <= ud::kMaxHeight;
}

AmdR600Vc1Decoder::AmdR600Vc1Decoder(allocators::IAllocator& allocator, AmdR600VideoEngine& engine, const DecoderConfig& config)
    : engine_(engine), config_(config), stream_(allocator, engine), cpu_(allocator), bits_(allocator), out_(allocator) {}

AmdR600Vc1Decoder::~AmdR600Vc1Decoder() {
  cpu_.set_offload(nullptr);
  stream_.close();
}

bool AmdR600Vc1Decoder::prepare() {
  if (!engine_.usable()) return false;
  cpu_.set_offload(this);
  if (!config_.codec_config.empty() && !cpu_.configure(config_.codec_config, config_.width, config_.height)) [[unlikely]] {
    cpu_.set_offload(nullptr);
    return false;
  }
  return true;
}

bool AmdR600Vc1Decoder::accepts(const vc1::SequenceHeader& seq) {
  // A wedged engine still owns the stream it was decoding (its pictures come out grey); one that never started can go to the CPU.
  if (stream_.wedged()) return stream_.is_open();
  return takes(seq);
}

// The frame as the engine takes it (13.2): an Advanced profile frame's units each behind their start code (a frame given without one
// gets the frame start code), a Simple or Main profile frame as the container stores it; padded to 128 bytes.
bool AmdR600Vc1Decoder::gather(const vc1::OffloadPicture& picture) {
  bits_.clear();
  bool first = true;
  for (const ConstByteView& unit : picture.units) {
    if (unit.empty()) [[unlikely]] return false;
    const bool coded = unit.size() >= 4 && unit[0] == 0 && unit[1] == 0 && unit[2] == 1;
    if (first && !coded && picture.seq->profile == vc1::kAdvanced && !bits_.append(ConstByteView(kVc1FrameStartCode))) [[unlikely]] {
      return false;
    }
    if (!bits_.append(unit)) [[unlikely]] return false;
    first = false;
  }
  uint64_t padded = 0;
  if (bits_.size() == 0 || !ud::padded_bitstream_bytes(bits_.size(), &padded)) [[unlikely]] return false;
  return bits_.put_zeros(padded - bits_.size());
}

bool AmdR600Vc1Decoder::decode_picture(const vc1::OffloadPicture& picture) {
  if (!picture.seq || !picture.pic || stream_.wedged()) [[unlikely]] {
    ++failed_;
    return false;
  }
  const vc1::SequenceHeader& seq = *picture.seq;
  const uint32_t width = static_cast<uint32_t>(seq.mb_width) * 16, height = static_cast<uint32_t>(seq.mb_height) * 16;
  if (!stream_.is_open() || stream_.width() != width || stream_.height() != height) {
    if (!stream_.open(ud::Codec::Vc1, width, height, kVc1References)) [[unlikely]] {
      ++failed_;
      return false;
    }
  }
  if (picture.pic->skipped) return true;   // (the CPU decoder has copied the picture it repeats; the engine is sent nothing)
  ud::Vc1Picture state;
  fill_picture(seq, &state);
  const int set = stream_.next_set();
  if (set < 0 || !gather(picture)) [[unlikely]] {
    ++failed_;
    return false;
  }
  const ud::DecodeCommon common = stream_.common(bits_.size());
  if (ud::vc1_decode_message(stream_.message(), common, state) != ud::Status::Ok || !stream_.send(set, bits_.view()) ||
      !stream_.finish(set)) [[unlikely]] {
    ++failed_;
    return false;
  }
  const ByteView planes[3] = {picture.plane[0], picture.plane[1], picture.plane[2]};
  const int strides[3] = {picture.stride[0], picture.stride[1], picture.stride[2]};
  if (!stream_.read_i420(set, ArrayView<const ByteView>(planes, 3), ArrayView<const int>(strides, 3))) [[unlikely]] {
    ++failed_;
    return false;
  }
  ++decoded_;
  return true;
}

SubmitResult AmdR600Vc1Decoder::submit(const VideoPacket& packet) {
  if (cpu_.ready()) return SubmitResult::Full;
  if (!cpu_.decode(packet.data, packet.pts_us)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

bool AmdR600Vc1Decoder::receive(VideoFrame* frame) {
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

VideoFormat AmdR600Vc1Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics AmdR600Vc1Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_;
  return s;
}

}  // namespace hardware::amd_r600
