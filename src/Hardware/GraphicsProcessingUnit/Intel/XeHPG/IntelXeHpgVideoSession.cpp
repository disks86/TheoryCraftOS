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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoSession.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kBitstreamMinimum = 256 * 1024;
constexpr uint64_t kBatchMinimumDwords = 4096;
constexpr uint32_t kSurfacePitchAlignment = 64;   // the 64-byte surface alignment of section 3 (MFX_SURFACE_STATE, cache lines)
constexpr uint8_t kGrey = 128;

uint64_t round_up(uint64_t v, uint64_t to) { return (v + to - 1) / to * to; }

}  // namespace

XeHpgAvcDecoder::XeHpgAvcDecoder(allocators::IAllocator& allocator, IXeHpgVideoEngine& engine, const DecoderConfig& config,
                                 IXeHpgVideoEngines* owner)
    : engine_(engine), owner_(owner), config_(config), parser_(allocator), slices_(allocator),
      slice_params_(allocator), out_(allocator) {
  h264::PictureInfo* slots[h264::kMaxPictures];
  for (int i = 0; i < h264::kMaxPictures; ++i) slots[i] = &infos_[i];
  dpb_.attach(slots, h264::kMaxPictures);
}

XeHpgAvcDecoder::~XeHpgAvcDecoder() {
  release_stream();
  drop(&batch_);
  drop(&status_);
  if (owner_) owner_->close(&engine_);
}

bool XeHpgAvcDecoder::prepare() {
  if (prepared_) return true;
  if (!config_.codec_config.empty() && !parser_.configure(config_.codec_config)) [[unlikely]] return false;
  if (!place(kPage, &status_)) [[unlikely]] return false;
  prepared_ = true;
  return true;
}

bool XeHpgAvcDecoder::place(uint64_t bytes, XeHpgVideoBuffer* buffer) {
  *buffer = XeHpgVideoBuffer();
  XeHpgVideoBuffer b;
  if (engine_.allocate(round_up(bytes, kPage), &b) != XeHpgStatus::Ok) [[unlikely]] return false;
  // What the engine gave must be what it promised: page aligned, below 2^48, at least the size asked for.
  if (!b.valid() || (b.gpu & (kPage - 1)) != 0 || b.gpu >= (1ull << 48) || b.cpu.size() < bytes) [[unlikely]] {
    engine_.release(&b);
    return false;
  }
  *buffer = b;
  return true;
}

void XeHpgAvcDecoder::drop(XeHpgVideoBuffer* buffer) {
  if (buffer->valid()) engine_.release(buffer);
  *buffer = XeHpgVideoBuffer();
}

void XeHpgAvcDecoder::release_stream() {
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    drop(&slots_[i].surface);
    drop(&slots_[i].mv);
    infos_[i].has_memory = false;
  }
  drop(&deblocking_row_);
  drop(&intra_row_);
  drop(&bsd_mpc_row_);
  drop(&mpr_row_);
  drop(&bitstream_);
  configured_ = false;
}

void XeHpgAvcDecoder::fail(XeHpgStatus status) {
  failed_ = true;
  last_error_ = status;
}

bool XeHpgAvcDecoder::configure_stream(const h264::Sps& sps) {
  release_stream();
  if (sps.mb_w < 1 || sps.mb_h < 1 || static_cast<uint32_t>(sps.mb_w) > kMaxMbsPerSide || static_cast<uint32_t>(sps.mb_h) > kMaxMbsPerSide ||
      sps.mb_w * sps.mb_h > 0xffff) [[unlikely]]
    return false;
  if ((sps.chroma_format_idc != 0 && sps.chroma_format_idc != 1) || sps.qpprime_bypass) [[unlikely]] return false;
  const uint32_t width = static_cast<uint32_t>(sps.mb_w) * 16, height = static_cast<uint32_t>(sps.mb_h) * 16;
  pitch_ = static_cast<uint32_t>(round_up(width, kSurfacePitchAlignment));
  uv_row_ = height;   // a multiple of 16 already (kAvcUvRowAlignment)
  surface_bytes_ = uint64_t{pitch_} * (uint64_t{uv_row_} + height / 2);
  uint64_t row[4] = {};
  const AvcBuffer kinds[4] = {AvcBuffer::DeblockingFilterRowStore, AvcBuffer::IntraRowStore, AvcBuffer::BsdMpcRowStore,
                              AvcBuffer::MprRowStore};
  for (uint32_t i = 0; i < 4; ++i)
    if (avc_buffer_size(kinds[i], width, height, &row[i]) != XeHpgStatus::Ok) [[unlikely]] return false;
  if (avc_buffer_size(AvcBuffer::DirectMvPerPicture, width, height, &mv_bytes_) != XeHpgStatus::Ok) [[unlikely]] return false;
  if (!place(row[0], &deblocking_row_) || !place(row[1], &intra_row_) || !place(row[2], &bsd_mpc_row_) || !place(row[3], &mpr_row_) ||
      !place(kBitstreamMinimum, &bitstream_)) [[unlikely]] {
    release_stream();
    return false;
  }
  mb_w_ = sps.mb_w;
  mb_h_ = sps.mb_h;
  monochrome_ = sps.chroma_format_idc == 0;
  configured_ = true;
  return true;
}

bool XeHpgAvcDecoder::ensure_slot(int slot) {
  if (slot < 0 || slot >= h264::kMaxPictures) [[unlikely]] return false;
  Slot& s = slots_[slot];
  if (s.surface.valid() && s.mv.valid()) return true;
  drop(&s.surface);
  drop(&s.mv);
  if (!place(surface_bytes_, &s.surface) || !place(mv_bytes_, &s.mv)) [[unlikely]] {
    drop(&s.surface);
    drop(&s.mv);
    return false;
  }
  return true;
}

bool XeHpgAvcDecoder::ensure_bitstream(uint64_t bytes) {
  if (bitstream_.valid() && bitstream_.cpu.size() >= bytes) return true;
  uint64_t wanted = bitstream_.valid() ? bitstream_.cpu.size() * 2 : kBitstreamMinimum;
  if (wanted < bytes) wanted = bytes;
  drop(&bitstream_);   // no batch runs between submit() calls
  return place(wanted, &bitstream_);
}

bool XeHpgAvcDecoder::ensure_batch(uint64_t dwords) {
  if (dwords > (UINT64_MAX / 4)) [[unlikely]] return false;
  if (batch_.valid() && batch_.cpu.size() / 4 >= dwords) return true;
  const uint64_t wanted = dwords < kBatchMinimumDwords ? kBatchMinimumDwords : dwords;
  drop(&batch_);
  return place(wanted * 4, &batch_);
}

void XeHpgAvcDecoder::fill_grey(int slot) {
  Slot& s = slots_[slot];
  if (s.surface.valid()) s.surface.cpu.fill(kGrey);
  if (s.mv.valid()) s.mv.cpu.fill(0);
}

// A "non-existing" frame of a gap in frame_num (8.2.5.2): memory for its slot, and samples (any: the standard leaves them open) copied
// from the reference before it, as the CPU decoder does, or mid-grey.
bool XeHpgAvcDecoder::prepare_non_existing(void* context, h264::PictureInfo* frame, const h264::PictureInfo* previous) {
  XeHpgAvcDecoder& self = *static_cast<XeHpgAvcDecoder*>(context);
  if (!self.ensure_slot(frame->slot)) [[unlikely]] return false;
  frame->has_memory = true;
  if (previous == frame) return true;
  Slot& to = self.slots_[frame->slot];
  if (previous && previous->slot >= 0 && previous->slot < h264::kMaxPictures) {
    const Slot& from = self.slots_[previous->slot];
    if (from.surface.valid() && from.mv.valid() && to.surface.cpu.copy_from(from.surface.cpu) && to.mv.cpu.copy_from(from.mv.cpu))
      return true;
  }
  self.fill_grey(frame->slot);
  return true;
}

SubmitResult XeHpgAvcDecoder::submit(const VideoPacket& packet) {
  if (!prepared_ || failed_) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (dpb_.output_ready()) return SubmitResult::Full;
  if (!parser_.parse(packet.data, &slices_)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  ArrayView<const H264Slice> all = slices_.view();
  if (!all.empty()) {
    const H264Slice& first = all[0];
    const h264::Sps* sps = parser_.sps_for(first.header);
    if (!sps) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    if (!configured_ || mb_w_ != sps->mb_w || mb_h_ != sps->mb_h) {
      // A new picture size needs new buffers: everything of the old size goes out first. Before the first picture that can be decoded
      // (an IDR or I picture) nothing is set up: the packet is taken and skipped, as the CPU decoder skips it.
      if (!configured_ && !first.header.idr() && first.header.type != h264::kSliceI) {
        ++stats_.packets;
        stats_.bytes += packet.data.size();
        return SubmitResult::Accepted;
      }
      dpb_.bump_output(true);
      if (dpb_.output_ready()) {
        parser_.reset();   // the packet comes again after receive()
        return SubmitResult::Full;
      }
      dpb_.set_sps(sps);
      dpb_.clear_pictures();
      if (!configure_stream(*sps)) [[unlikely]] {
        ++stats_.errors;
        return SubmitResult::Invalid;
      }
    }
    if (!ensure_bitstream(packet.data.size()) || !bitstream_.cpu.first(packet.data.size()).copy_from(packet.data)) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
  }
  uint64_t i = 0;
  const uint64_t n = all.size();
  while (i < n && !failed_) {
    uint64_t j = i + 1;
    while (j < n && !all[j].starts_picture) ++j;
    (void)decode_picture(all.subview(i, j - i), packet.data.size(), packet.pts_us);
    i = j;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

bool XeHpgAvcDecoder::decode_picture(ArrayView<const H264Slice> group, uint64_t packet_bytes, int64_t pts) {
  const H264Slice& first = group[0];
  const h264::Sps* sps = parser_.sps_for(first.header);
  const h264::Pps* pps = parser_.pps_for(first.header);
  const h264::ParameterSets* sets = parser_.parameter_sets();
  if (!sps || !pps || !sets) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  // Nothing decodes before an IDR picture (an I picture will do to start with).
  if (waiting_for_idr_ && !first.header.idr() && first.header.type != h264::kSliceI) return false;
  if (!configured_ || mb_w_ != sps->mb_w || mb_h_ != sps->mb_h) [[unlikely]] {   // a size change in the middle of a packet
    ++stats_.errors;
    return false;
  }
  sps_ = sps;
  dpb_.set_sps(sps);
  if (!dpb_.fill_frame_num_gap(first.header, &XeHpgAvcDecoder::prepare_non_existing, this)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  h264::PictureInfo* cur = dpb_.begin_picture(first.header, pts);
  if (!cur) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  if (!ensure_slot(cur->slot)) [[unlikely]] {
    dpb_.abort_picture();
    ++stats_.errors;
    return false;
  }
  cur->has_memory = true;
  waiting_for_idr_ = false;

  XeHpgStatus st = XeHpgStatus::Ok;
  AvcPictureParams picture;
  st = avc_picture_from_stream(*sets, *sps, *pps, first.header, dpb_.structure(), dpb_.top_poc(), dpb_.bottom_poc(), &picture);
  AvcReference stores[kAvcFrameStores];
  AvcFrameStoreMap map;
  if (st == XeHpgStatus::Ok) {
    const h264::PictureInfo* slots[h264::kMaxPictures];
    AvcSlotMemory memory[h264::kMaxPictures];
    for (int k = 0; k < h264::kMaxPictures; ++k) {
      slots[k] = &infos_[k];
      memory[k].surface = slots_[k].surface.valid() ? slots_[k].surface.gpu : 0;
      memory[k].mv_buffer = slots_[k].mv.valid() ? slots_[k].mv.gpu : 0;
    }
    st = avc_frame_stores(ArrayView<const h264::PictureInfo* const>(slots, h264::kMaxPictures), *cur, dpb_.second_field(),
                          ArrayView<const AvcSlotMemory>(memory, h264::kMaxPictures), ArrayView<AvcReference>(stores, kAvcFrameStores),
                          &map);
  }
  if (st == XeHpgStatus::Ok) {
    slice_params_.clear();
    for (const H264Slice& slice : group) {
      dpb_.build_ref_lists(slice.header);
      AvcSliceParams params;
      st = avc_slice_from_stream(*pps, slice, dpb_, map, 0, &params);
      if (st != XeHpgStatus::Ok) [[unlikely]] break;
      if (!slice_params_.push_back(params)) [[unlikely]] {
        st = XeHpgStatus::OutOfMemory;
        break;
      }
    }
  }
  if (st == XeHpgStatus::Ok) st = build_and_run(picture, ArrayView<const AvcReference>(stores, kAvcFrameStores), slots_[cur->slot], packet_bytes);
  const bool decoded = st == XeHpgStatus::Ok;
  if (!decoded) {
    // A picture the engine could not decode (a damaged or unsupported stream, or the engine failed): mid-grey, and the buffer kept in
    // order. Memory of an engine that stopped is left alone: it may still be written.
    ++stats_.errors;
    last_error_ = st;
    if (st == XeHpgStatus::Dead || st == XeHpgStatus::Timeout) fail(st);
    else fill_grey(cur->slot);
  }
  dpb_.finish_picture(group[group.size() - 1].header);
  return decoded;
}

XeHpgStatus XeHpgAvcDecoder::build_and_run(const AvcPictureParams& picture, ArrayView<const AvcReference> stores, const Slot& target,
                                           uint64_t packet_bytes) {
  const XeHpgIdentity& identity = engine_.identity();
  VideoFrameSetup setup;
  setup.codec = VideoCodec::Avc;
  setup.instance = engine_.vcs_instance();
  setup.status_slot = status_.gpu;
  setup.status_ggtt = engine_.ggtt_addresses();
  setup.submission = submission_;
  ArrayView<const AvcSliceParams> slices = slice_params_.view();
  const uint64_t slice_dwords = avc_slice_dwords(picture, slices);
  if (slice_dwords == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint64_t dwords = kVideoBeginMaxDwords + video_pipe_mode_dwords(VideoCodec::Avc) + kAvcPictureDwords + slice_dwords +
                          video_end_dwords(setup);
  if (!ensure_batch(dwords)) [[unlikely]] return XeHpgStatus::OutOfMemory;
  ArrayView<uint32_t> words;
  if (!batch_.cpu.try_cast<uint32_t>(&words)) [[unlikely]] return XeHpgStatus::Invalid;

  AvcDecodeTarget t;
  t.output.address = target.surface.gpu;
  t.output.pitch = pitch_;
  t.output.width = static_cast<uint32_t>(mb_w_) * 16;
  t.output.height = static_cast<uint32_t>(mb_h_) * 16;
  t.output.uv_row = uv_row_;
  t.output.tiled = false;
  t.mv_buffer = VideoBuffer{target.mv.gpu, mv_bytes_};
  t.bitstream = VideoBuffer{bitstream_.gpu, packet_bytes};
  t.deblocking_row_store = VideoBuffer{deblocking_row_.gpu, deblocking_row_.cpu.size()};
  t.intra_row_store = VideoBuffer{intra_row_.gpu, intra_row_.cpu.size()};
  t.bsd_mpc_row_store = VideoBuffer{bsd_mpc_row_.gpu, bsd_mpc_row_.cpu.size()};
  t.mpr_row_store = VideoBuffer{mpr_row_.gpu, mpr_row_.cpu.size()};
  t.mocs = engine_.mocs();

  intel_mem::IntelMemCommandWriter w(words);
  XeHpgVideoFrame frame(identity, w, setup);
  XeHpgStatus st = frame.begin();
  if (st == XeHpgStatus::Ok) st = emit_avc_picture(frame, w, picture, stores, t);
  if (st == XeHpgStatus::Ok) st = emit_avc_slices(frame, w, picture, stores, t, slices);
  if (st == XeHpgStatus::Ok) st = frame.end();
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;

  // Monochrome: the engine writes no chroma; the plane reads as mid-grey, as the CPU decoder's does.
  if (monochrome_) {
    ByteView chroma;
    const uint64_t at = uint64_t{pitch_} * uv_row_, bytes = uint64_t{pitch_} * (t.output.height / 2);
    if (target.surface.cpu.try_subview(at, bytes, &chroma)) chroma.fill(kGrey);
  }
  ByteView slot = status_.cpu.first(kVideoStatusSlotBytes);
  slot.fill(0);
  ++submission_;
  st = engine_.run(batch_, w.count());
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  VideoDecodeStatus status;
  st = read_video_status(setup, slot, &status);
  if (st == XeHpgStatus::NotReady) [[unlikely]] return XeHpgStatus::Invalid;   // the engine said done, the end tag never landed
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  last_status_ = status;
  // MFX conceals the macroblocks it could not decode: the picture is kept, the error counted.
  if (status.error) ++stats_.errors;
  return XeHpgStatus::Ok;
}

bool XeHpgAvcDecoder::receive(VideoFrame* frame) {
  h264::PictureInfo* p = dpb_.take_output();
  if (!p || !sps_) return false;
  const h264::Sps& s = *sps_;
  const uint32_t width = static_cast<uint32_t>(s.mb_w * 16 - s.crop_l - s.crop_r);
  const uint32_t height = static_cast<uint32_t>(s.mb_h * 16 - s.crop_t - s.crop_b);
  const Slot& slot = slots_[p->slot];
  // The cropped picture inside the surface (4:2:0 crops are even: 7.4.2.1.1 CropUnitX / CropUnitY).
  const uint64_t luma_at = uint64_t{pitch_} * static_cast<uint64_t>(s.crop_t) + static_cast<uint64_t>(s.crop_l);
  const uint64_t chroma_at = uint64_t{pitch_} * (uint64_t{uv_row_} + static_cast<uint64_t>(s.crop_t) / 2) + static_cast<uint64_t>(s.crop_l);
  const uint64_t luma_bytes = uint64_t{pitch_} * (height - 1) + width;
  const uint64_t chroma_bytes = uint64_t{pitch_} * ((height + 1) / 2 - 1) + width;
  ByteView luma, chroma;
  if (!slot.surface.valid() || !slot.surface.cpu.try_subview(luma_at, luma_bytes, &luma) ||
      !slot.surface.cpu.try_subview(chroma_at, chroma_bytes, &chroma)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  VideoFrame in;
  in.format = VideoFormat{width, height, PixelFormat::Nv12};
  in.plane[0] = luma.data();
  in.plane[1] = chroma.data();
  in.stride[0] = in.stride[1] = pitch_;
  in.pts_us = p->pts;
  in.keyframe = p->keyframe;
  in.limited_range = !s.full_range;
  in.video_signal_type = s.video_signal_type;
  in.matrix_coefficients = s.matrix_coefficients;
  if (!out_.allocate({width, height, config_.output}) || !convert_frame(in, out_)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  *frame = out_.frame(p->pts, p->keyframe);
  // Going to RGB the range is undone; the YUV formats keep the stream's.
  frame->limited_range = in.limited_range && config_.output != PixelFormat::Bgra8888;
  frame->video_signal_type = s.video_signal_type;
  frame->matrix_coefficients = s.matrix_coefficients;
  ++stats_.frames;
  return true;
}

void XeHpgAvcDecoder::reset() {
  dpb_.reset();
  waiting_for_idr_ = true;
  parser_.reset();
}

VideoFormat XeHpgAvcDecoder::output_format() const {
  VideoFormat f;
  if (sps_ && configured_) {
    f.width = static_cast<uint32_t>(sps_->mb_w * 16 - sps_->crop_l - sps_->crop_r);
    f.height = static_cast<uint32_t>(sps_->mb_h * 16 - sps_->crop_t - sps_->crop_b);
    f.pixel_format = config_.output;
  }
  return f;
}

// --- The codec device.

XeHpgVideoCodecDevice::XeHpgVideoCodecDevice(allocators::IAllocator& allocator, IXeHpgVideoEngines& engines)
    : allocator_(allocator), engines_(engines) {}

bool XeHpgVideoCodecDevice::initialize() {
  const XeHpgIdentity& identity = engines_.identity();
  info_ = VideoCodecInfo();
  info_.hardware_engine = true;
  info_.accelerated = true;
  info_.decode_codecs = codec_mask(hardware::VideoCodec::H264);
  info_.accelerated_decode_codecs = info_.decode_codecs;
  info_.max_width = info_.max_height = XeHpgAvcDecoder::kMaxMbsPerSide * 16;
  summary_ = identity.dg2_class() ? "Xe-HPM video engine (DG2 / ATS-M): H.264 decode on MFX"
                                 : "Xe-LPM+ video engine (Meteor Lake / Arrow Lake media GT): H.264 decode on MFX";
  started_ = true;
  return true;
}

UniquePointer<IVideoDecoder> XeHpgVideoCodecDevice::create_decoder(const DecoderConfig& config) {
  if (!started_ || config.codec != hardware::VideoCodec::H264) return UniquePointer<IVideoDecoder>();
  if (config.width > info_.max_width || config.height > info_.max_height) return UniquePointer<IVideoDecoder>();
  IXeHpgVideoEngine* engine = engines_.open(config.codec);
  if (!engine) return UniquePointer<IVideoDecoder>();
  UniquePointer<XeHpgAvcDecoder> session = UniquePointer<XeHpgAvcDecoder>::make(allocator_, allocator_, *engine, config, &engines_);
  if (!session) [[unlikely]] {
    engines_.close(engine);
    return UniquePointer<IVideoDecoder>();
  }
  if (!session->prepare()) [[unlikely]] return UniquePointer<IVideoDecoder>();   // the session's destructor closes the engine
  return UniquePointer<IVideoDecoder>(util::move(session));
}

UniquePointer<IVideoEncoder> XeHpgVideoCodecDevice::create_encoder(const EncoderConfig& config) {
  (void)config;
  return UniquePointer<IVideoEncoder>();
}

}  // namespace hardware::intel_xehpg
