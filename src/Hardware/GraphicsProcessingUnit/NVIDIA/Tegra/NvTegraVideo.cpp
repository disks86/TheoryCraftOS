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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHevc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVc1.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVp9.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::nv_tegra {

namespace {

namespace M = nvdec_method;
namespace F = nvdec_field;

void put_le32(ByteView bytes, uint64_t index, uint32_t value) {
  const ByteView at = bytes.subview(index * 4, 4);
  for (uint32_t i = 0; i < 4; ++i) at[i] = static_cast<uint8_t>(value >> (8 * i));
}

}  // namespace

// --- MPEG-1/2

NvTegraMpeg2Decoder::NvTegraMpeg2Decoder(allocators::IAllocator& allocator, SharedPointer<NvTegraNvdecLink> link, const DecoderConfig& config)
    : config_(config), cpu_(allocator), session_(util::move(link)), out_(allocator) {}

bool NvTegraMpeg2Decoder::prepare() {
  if (config_.codec != VideoCodec::Mpeg2 || !config_.codec_config.empty()) [[unlikely]] {   // (MPEG-2 has no configuration record)
    error_ = NvTegraNvdecSession::Error::Closed;
    return false;
  }
  error_ = session_.open();
  if (error_ != NvTegraNvdecSession::Error::None) [[unlikely]] return false;
  cpu_.set_offload(this);
  prepared_ = true;
  return true;
}

void NvTegraMpeg2Decoder::forget_surfaces() {
  for (bool& h : holds_) h = false;
}

void NvTegraMpeg2Decoder::reset() {
  cpu_.reset();
  forget_surfaces();
}

bool NvTegraMpeg2Decoder::accepts(const mpeg2::SequenceHeader& seq) {
  const bool fits = seq.chroma_format == 1 && nvdec_surface(static_cast<uint32_t>(seq.mb_width), static_cast<uint32_t>(seq.mb_height)).has_value();
  if (prepared_ && fits) return true;
  // Decoded on the CPU: no surface holds its pictures.
  forget_surfaces();
  ++engine_stats_.cpu_sequences;
  return false;
}

NvTegraBuffer* NvTegraMpeg2Decoder::reference(int slot, NvTegraBuffer* fallback) {
  if (slot < 0) return fallback;
  const uint32_t s = static_cast<uint32_t>(slot);
  if (s >= NvTegraNvdecSession::kMaxSlots || !holds_[s]) {
    ++engine_stats_.missing_references;
    return fallback;
  }
  return session_.surface(s);
}

bool NvTegraMpeg2Decoder::gather_slices(const mpeg2::OffloadPicture& picture, uint32_t* stream_bytes) {
  const uint64_t count = picture.slices.size();
  if (count == 0 || count >= 0xFFFFFFFFu) [[unlikely]] return false;
  uint64_t total = sizeof(kMpeg2Termination);
  for (const ConstByteView& slice : picture.slices) {
    if (slice.size() > 0xFFFFFFFFull - total) [[unlikely]] return false;   // the stream length and the offsets are 32-bit
    total += slice.size();
  }
  if (session_.reserve(total, static_cast<uint32_t>(count + 1)) != NvTegraNvdecSession::Error::None) [[unlikely]] return false;
  const ByteView data = session_.slice_data();
  const ByteView offsets = session_.slice_offsets();
  uint64_t at = 0;
  uint64_t index = 0;
  for (const ConstByteView& slice : picture.slices) {
    put_le32(offsets, index++, static_cast<uint32_t>(at));
    if (!data.subview(at, slice.size()).copy_from(slice)) [[unlikely]] return false;
    at += slice.size();
  }
  // The termination sequence counts as the last entry of the offsets (2.4 step 5), not as a slice.
  put_le32(offsets, index, static_cast<uint32_t>(at));
  if (!data.subview(at, sizeof(kMpeg2Termination)).copy_from(ConstByteView(kMpeg2Termination, sizeof(kMpeg2Termination)))) [[unlikely]] return false;
  *stream_bytes = static_cast<uint32_t>(total);
  return true;
}

void NvTegraMpeg2Decoder::read_back(const mpeg2::OffloadPicture& picture, const NvTegraBuffer& surface) {
  const NvTegraNvdecSurface& layout = session_.layout();
  const uint32_t width = static_cast<uint32_t>(picture.seq->mb_width) * 16;
  const uint32_t rows = layout.rows;
  // A field picture fills every other line of the frame (and of its chroma): the top field the even ones.
  const int structure = picture.pic->structure;
  const uint32_t first = structure == mpeg2::kBottomField ? 1 : 0;
  const uint32_t step = structure == mpeg2::kFramePicture ? 1 : 2;
  const ConstByteView source = surface.view();
  if (picture.stride[0] <= 0 || picture.stride[1] <= 0 || picture.stride[2] <= 0) [[unlikely]] return;
  const uint64_t stride_y = static_cast<uint64_t>(picture.stride[0]), stride_u = static_cast<uint64_t>(picture.stride[1]),
                 stride_v = static_cast<uint64_t>(picture.stride[2]);
  for (uint32_t y = first; y < rows; y += step) {
    ConstByteView from;
    ByteView to;
    if (!source.try_subview(uint64_t{y} * layout.pitch, width, &from) || !picture.plane[0].try_subview(y * stride_y, width, &to)) [[unlikely]] return;
    (void)to.copy_from(from);
  }
  const uint32_t chroma_width = width / 2;
  for (uint32_t y = first; y < rows / 2; y += step) {
    ConstByteView from;
    ByteView u, v;
    if (!source.try_subview(layout.chroma_offset + uint64_t{y} * layout.pitch, uint64_t{chroma_width} * 2, &from) ||
        !picture.plane[1].try_subview(y * stride_u, chroma_width, &u) || !picture.plane[2].try_subview(y * stride_v, chroma_width, &v)) [[unlikely]] {
      return;
    }
    for (uint32_t x = 0; x < chroma_width; ++x) {
      u[x] = from[2 * x];
      v[x] = from[2 * x + 1];
    }
  }
}

bool NvTegraMpeg2Decoder::decode_picture(const mpeg2::OffloadPicture& picture) {
  NvTegraNvdecSession::Use use(session_);
  const auto fail = [this]() {
    ++engine_stats_.failed;
    return false;
  };
  if (!use.ok() || picture.seq == nullptr || picture.pic == nullptr || picture.slot < 0 ||
      picture.slot >= static_cast<int>(NvTegraNvdecSession::kMaxSlots)) [[unlikely]] {
    return fail();
  }
  const mpeg2::SequenceHeader& seq = *picture.seq;
  const Optional<NvTegraNvdecSurface> layout = nvdec_surface(static_cast<uint32_t>(seq.mb_width), static_cast<uint32_t>(seq.mb_height));
  if (!layout) [[unlikely]] return fail();
  if (!(session_.layout() == *layout)) {
    forget_surfaces();
    if (session_.set_layout(*layout) != NvTegraNvdecSession::Error::None) [[unlikely]] return fail();
  }
  const uint32_t slot = static_cast<uint32_t>(picture.slot);
  // A first field or a frame replaces what the slot held; a second field completes the frame its first field went into (and may predict from it).
  if (!picture.second_field) holds_[slot] = false;
  NvTegraBuffer* target = session_.surface(slot);
  if (target == nullptr) [[unlikely]] return fail();
  NvTegraBuffer* forward = reference(picture.forward_slot, nullptr);
  NvTegraBuffer* backward = reference(picture.backward_slot, nullptr);
  NvTegraBuffer* surface1 = forward != nullptr ? forward : backward != nullptr ? backward : target;
  NvTegraBuffer* surface2 = backward != nullptr ? backward : target;

  uint32_t stream_bytes = 0;
  if (!gather_slices(picture, &stream_bytes)) [[unlikely]] return fail();
  if (!nvdec_mpeg2_picture_setup(picture, *layout, stream_bytes, static_cast<uint32_t>(picture.slices.size()), session_.picture_setup())) [[unlikely]] {
    return fail();
  }
  const Optional<uint32_t> setup = nvdec_address(session_.address(*session_.setup_buffer()));
  const Optional<uint32_t> slices = nvdec_address(session_.address(*session_.slice_buffer()));
  const Optional<uint32_t> offsets = nvdec_address(session_.address(*session_.offset_buffer()));
  NvTegraBuffer* const surfaces[3] = {target, surface1, surface2};
  Optional<uint32_t> luma[3], chroma[3];
  bool addressed = setup && slices && offsets;
  for (uint32_t i = 0; i < 3; ++i) {
    const uint64_t base = session_.address(*surfaces[i]);
    luma[i] = nvdec_address(base);
    chroma[i] = nvdec_address(base + layout->chroma_offset);
    addressed &= luma[i].has_value() && chroma[i].has_value();
  }
  if (!addressed) [[unlikely]] return fail();
  const uint32_t codec = seq.mpeg1 ? F::kSetControlParamsCodecTypeMpeg1 : F::kSetControlParamsCodecTypeMpeg2;
  const NvTegraNvdecMethod methods[] = {
      {M::kSetApplicationId, F::kSetApplicationIdIdMpeg12},
      {M::kSetControlParams, nvdec_control_params(codec)},
      {M::kSetDrvPicSetupOffset, *setup},
      {M::kSetInBufBaseOffset, *slices},
      {M::kSetSliceOffsetsBufOffset, *offsets},
      {M::kSetPictureLumaOffset0, *luma[0]},
      {M::kSetPictureChromaOffset0, *chroma[0]},
      {M::kSetPictureLumaOffset1, *luma[1]},
      {M::kSetPictureChromaOffset1, *chroma[1]},
      {M::kSetPictureLumaOffset2, *luma[2]},
      {M::kSetPictureChromaOffset2, *chroma[2]},
      {M::kSetPictureIndex, picture_index_++},
  };
  NvTegraBuffer* const written[1] = {target};
  NvTegraNvdecStatus status;
  if (session_.run(ArrayView<const NvTegraNvdecMethod>(methods, sizeof(methods) / sizeof(methods[0])), ArrayView<NvTegraBuffer* const>(written, 1),
                   &status) != NvTegraNvdecSession::Error::None) [[unlikely]] {
    return fail();
  }
  last_status_ = status;
  if (!status.clean()) [[unlikely]] ++engine_stats_.damaged;
  read_back(picture, *target);
  holds_[slot] = true;
  ++engine_stats_.pictures;
  return true;
}

SubmitResult NvTegraMpeg2Decoder::submit(const VideoPacket& packet) {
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

bool NvTegraMpeg2Decoder::receive(VideoFrame* frame) {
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

VideoFormat NvTegraMpeg2Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics NvTegraMpeg2Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += engine_stats_.failed + engine_stats_.damaged;
  return s;
}

// --- the device

bool NvTegraVideoDevice::start(const NvTegraNvdecLink::Config& config) {
  shutdown();
  const uint32_t cls = config.client.host1x_class;
  if (config.host1x == nullptr || config.allocator == nullptr || config.host1x->soc() == nullptr ||
      (cls != host1x_class::kNvDec && cls != host1x_class::kNvDec1) || (config.client.shared_domain && config.shared == nullptr)) [[unlikely]] {
    return false;
  }
  link_ = SharedPointer<NvTegraNvdecLink>::make(*config.allocator, config);
  if (!link_) [[unlikely]] return false;
  allocator_ = config.allocator;
  info_ = VideoCodecInfo();
  info_.hardware_engine = true;
  info_.accelerated = true;
  info_.decode_codecs = codec_mask(VideoCodec::Mpeg2) | codec_mask(VideoCodec::Vc1) | codec_mask(VideoCodec::Vp9) | codec_mask(VideoCodec::Hevc);
  info_.accelerated_decode_codecs = info_.decode_codecs;
  info_.max_width = kNvdecMaxMbWidth * 16;
  info_.max_height = kNvdecMaxMbHeight * 16;
  set_encoder(encoder_);
  summary_.clear();
  (void)summary_.append(cls == host1x_class::kNvDec ? "NVDEC" : "NVDEC1");
  (void)summary_.append(" on ");
  (void)summary_.append(config.host1x->soc()->name);
  (void)summary_.append(": MPEG-1/2, VC-1, VP9, HEVC decode");
  last_error_ = "";
  return true;
}

void NvTegraVideoDevice::shutdown() {
  if (link_) link_->shut_down();
  link_ = SharedPointer<NvTegraNvdecLink>();
}

UniquePointer<IVideoDecoder> NvTegraVideoDevice::create_decoder(const DecoderConfig& config) {
  if (!running() || allocator_ == nullptr) [[unlikely]] {
    last_error_ = "not running";
    return UniquePointer<IVideoDecoder>();
  }
  if (config.codec == VideoCodec::Mpeg2) return made(UniquePointer<NvTegraMpeg2Decoder>::make(*allocator_, *allocator_, link_, config));
  if (config.codec == VideoCodec::Vc1) return made(UniquePointer<NvTegraVc1Decoder>::make(*allocator_, *allocator_, link_, config));
  if (config.codec == VideoCodec::Vp9) return made(UniquePointer<NvTegraVp9Decoder>::make(*allocator_, *allocator_, link_, config));
  if (config.codec == VideoCodec::Hevc) return made(UniquePointer<NvTegraHevcDecoder>::make(*allocator_, *allocator_, link_, config));
  last_error_ = "codec not offered";
  return UniquePointer<IVideoDecoder>();
}

template <typename Decoder>
UniquePointer<IVideoDecoder> NvTegraVideoDevice::made(UniquePointer<Decoder> decoder) {
  if (!decoder) [[unlikely]] {
    last_error_ = "out of memory";
    return UniquePointer<IVideoDecoder>();
  }
  if (!decoder->prepare()) [[unlikely]] {
    last_error_ = nvdec_session_error_name(decoder->error());
    return UniquePointer<IVideoDecoder>();
  }
  last_error_ = "";
  return UniquePointer<IVideoDecoder>(util::move(decoder));
}

void NvTegraVideoDevice::set_encoder(IVideoCodecDevice* encoder) {
  encoder_ = encoder;
  info_.encode_codecs = encoder ? encoder->info().encode_codecs : 0;
  info_.accelerated_encode_codecs = encoder ? encoder->info().accelerated_encode_codecs : 0;
}

UniquePointer<IVideoEncoder> NvTegraVideoDevice::create_encoder(const EncoderConfig& config) {
  if (!running() || encoder_ == nullptr || !encoder_->can_encode(config.codec)) [[unlikely]] {
    last_error_ = !running() ? "not running" : "encoding not offered";
    return UniquePointer<IVideoEncoder>();
  }
  UniquePointer<IVideoEncoder> encoder = encoder_->create_encoder(config);
  last_error_ = encoder ? "" : "the encoding device refused";
  return encoder;
}

}  // namespace hardware::nv_tegra
