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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVc1.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::nv_tegra {

namespace {

namespace M = nvdec_method;
namespace F = nvdec_field;

void put_le32(ByteView bytes, uint64_t index, uint32_t value) {
  const ByteView at = bytes.subview(index * 4, 4);
  for (uint32_t i = 0; i < 4; ++i) at[i] = static_cast<uint8_t>(value >> (8 * i));
}

// The engine's vc1_mvmode_e by the CPU decoder's MvMode (1MV half-pel bilinear, 1MV, 1MV half-pel, mixed, intensity compensation).
constexpr uint8_t kMvModeToEngine[5] = {3, 1, 2, 0, 4};
// TTFRM codes by the transform type they select (the CPU decoder's TransformType: 8x8 0, 8x4 3, 4x8 6, 4x4 7).
constexpr uint8_t kTransformToTtfrm[8] = {0, 0xFF, 0xFF, 1, 0xFF, 0xFF, 2, 3};

bool starts_with_code(ConstByteView unit) { return unit.size() >= 4 && unit[0] == 0 && unit[1] == 0 && unit[2] == 1; }

}  // namespace

uint32_t nvdec_vc1_mvmode(int mv_mode) {
  const uint32_t index = static_cast<uint32_t>(mv_mode);
  return index < sizeof(kMvModeToEngine) ? kMvModeToEngine[index] : 1u;
}

uint32_t nvdec_vc1_ptype(const vc1::PictureHeader& pic) {
  if (pic.skipped) return 4;   // PTYPE_SKIPPED
  return static_cast<uint32_t>(pic.type) & 3;   // I 0, P 1, B 2, BI 3 in both numberings
}

uint32_t nvdec_vc1_ttfrm_code(int transform_type) {
  const uint32_t index = static_cast<uint32_t>(transform_type);
  const uint32_t code = index < sizeof(kTransformToTtfrm) ? kTransformToTtfrm[index] : 0xFFu;
  return code == 0xFFu ? 0u : code;
}

NvTegraVc1Pqdiff nvdec_vc1_pqdiff(int pq, int altpq) {
  NvTegraVc1Pqdiff d;
  const int diff = altpq - pq - 1;
  if (diff >= 0 && diff < 7) {
    d.pqdiff = static_cast<uint32_t>(diff);
  } else {
    d.pqdiff = 7;
    d.abspq = altpq > 0 ? static_cast<uint32_t>(altpq) : 0u;
  }
  return d;
}

NvTegraVc1BufferSizes nvdec_vc1_buffer_sizes(uint32_t mb_width, uint32_t mb_height) {
  NvTegraVc1BufferSizes s;
  if (mb_width == 0 || mb_height == 0 || mb_width > kNvdecMaxMbWidth || mb_height > kNvdecMaxMbHeight) [[unlikely]] return s;
  const uint32_t mbs = mb_width * mb_height;   // at most 65536: no overflow below
  s.history = mbs * 256;
  s.scratch = mbs * 64;
  return s;
}

bool nvdec_vc1_picture_setup(const vc1::OffloadPicture& picture, const NvTegraVc1Setup& setup, ByteView out) {
  namespace L = nvdec_layout::nvdec_vc1_pic_s;
  if (out.size() < L::kSize || picture.seq == nullptr || picture.pic == nullptr) [[unlikely]] return false;
  const vc1::SequenceHeader& seq = *picture.seq;
  const vc1::PictureHeader& pic = *picture.pic;
  if (pic.fcm != vc1::kFcmProgressive || pic.skipped || seq.mb_width <= 0 || seq.mb_height <= 0) [[unlikely]] return false;
  const ByteView s = out.first(L::kSize);
  s.fill(0);   // the encryption parameters, the display parameters and the SSM block stay zero: clear content, no display output
  const auto u = [](int v) { return static_cast<uint32_t>(v); };
  const auto b = [](bool v) { return static_cast<uint32_t>(v); };
  bool ok = true;
  // The data
  if (setup.terminated) {
    ok &= video_put_bytes(s, L::eos, ConstByteView(kVc1Termination, sizeof(kVc1Termination)));
    ok &= video_put(s, L::explicitEOSPresentFlag, 1);
  }
  ok &= video_put(s, L::bitstream_offset, 0);
  ok &= video_put(s, L::stream_len, setup.stream_bytes);
  ok &= video_put(s, L::slice_count, setup.slice_count);
  ok &= video_put(s, L::scratch_pic_buffer_size, setup.buffers.scratch);
  ok &= video_put(s, L::HistBufferSize, setup.buffers.history);
  // The sequence (and entry point) layer
  ok &= video_put(s, L::FrameWidth, u(seq.width));
  ok &= video_put(s, L::FrameHeight, u(seq.height));
  ok &= video_put(s, L::CodedWidth, u(seq.mb_width) * 16);
  ok &= video_put(s, L::CodedHeight, u(seq.mb_height) * 16);
  ok &= video_put(s, L::profile, u(seq.profile));
  ok &= video_put(s, L::postprocflag, b(seq.postprocflag));
  ok &= video_put(s, L::pulldown, b(seq.broadcast));
  ok &= video_put(s, L::interlace, b(seq.interlace));
  ok &= video_put(s, L::tfcntrflag, b(seq.tfcntrflag));
  ok &= video_put(s, L::finterpflag, b(seq.finterpflag));
  ok &= video_put(s, L::psf, b(seq.psf));
  ok &= video_put(s, L::tileFormat, 0);   // pitch linear
  ok &= video_put(s, L::gob_height, 0);
  ok &= video_put(s, L::multires, b(seq.multires));
  ok &= video_put(s, L::syncmarker, b(seq.resync_marker));
  ok &= video_put(s, L::rangered, b(seq.rangered));
  ok &= video_put(s, L::maxbframes, u(seq.max_b_frames));
  ok &= video_put(s, L::dquant, u(seq.dquant));
  ok &= video_put(s, L::panscan_flag, b(seq.panscanflag));
  ok &= video_put(s, L::refdist_flag, b(seq.refdist_flag));
  ok &= video_put(s, L::quantizer, u(seq.quantizer_mode));
  ok &= video_put(s, L::extended_mv, b(seq.extended_mv));
  ok &= video_put(s, L::extended_dmv, b(seq.extended_dmv));
  ok &= video_put(s, L::overlap, b(seq.overlap));
  ok &= video_put(s, L::vstransform, b(seq.vstransform));
  ok &= video_put(s, L::loopfilter, b(seq.loop_filter));
  ok &= video_put(s, L::fastuvmc, b(seq.fastuvmc));
  // The picture layer (refdist and every interlaced field stay 0: a progressive picture has none of them).
  ok &= video_put(s, L::fcm, 0);   // FCM_PROGRESSIVE
  ok &= video_put(s, L::ptype, nvdec_vc1_ptype(pic));
  ok &= video_put(s, L::rptfrm, u(pic.rptfrm));
  ok &= video_put(s, L::tff, b(pic.tff));
  ok &= video_put(s, L::rndctrl, u(pic.rnd));
  ok &= video_put(s, L::pqindex, u(pic.pqindex));
  ok &= video_put(s, L::halfqp, b(pic.halfpq));
  ok &= video_put(s, L::pquantizer, b(pic.pquantizer));
  ok &= video_put(s, L::postproc, u(pic.postproc));
  ok &= video_put(s, L::condover, u(pic.condover));
  ok &= video_put(s, L::transacfrm, u(pic.c_ac_table_index));
  ok &= video_put(s, L::transacfrm2, u(pic.y_ac_table_index));
  ok &= video_put(s, L::transdctab, u(pic.dc_table_index));
  // VOPDQUANT: PQDIFF and ABSPQ wherever the picture has an alternative quantizer (DQUANT 2 always does, without DQUANTFRM).
  const bool alternative = seq.dquant == 2 || pic.dquantfrm;
  if (alternative) {
    const NvTegraVc1Pqdiff d = nvdec_vc1_pqdiff(pic.pq, pic.altpq);
    ok &= video_put(s, L::pqdiff, d.pqdiff);
    ok &= video_put(s, L::abspq, d.abspq);
  }
  ok &= video_put(s, L::dquantfrm, b(pic.dquantfrm));
  if (pic.dquantfrm) {
    ok &= video_put(s, L::dqprofile, u(pic.dqprofile));   // vc1_dqprofile_e has the syntax's numbering
    // The CPU decoder keeps DQSBEDGE and DQDBEDGE in one field: the profile says which it is.
    ok &= video_put(s, L::dqsbedge, pic.dqprofile == vc1::kDqSingleEdge ? u(pic.dqsbedge) : 0u);
    ok &= video_put(s, L::dqdbedge, pic.dqprofile == vc1::kDqDoubleEdges ? u(pic.dqsbedge) : 0u);
    ok &= video_put(s, L::dqbilevel, b(pic.dqprofile == vc1::kDqAllMbs && pic.dqbilevel));
  }
  ok &= video_put(s, L::mvrange, u(pic.mvrange));
  // MVMODE, and MVMODE2 the mode in force: the coded MVMODE2 behind intensity compensation, else MVMODE itself.
  const bool ic_mode = pic.mv_mode == vc1::kMvIntensityComp;
  ok &= video_put(s, L::mvmode, nvdec_vc1_mvmode(pic.mv_mode));
  ok &= video_put(s, L::mvmode2, nvdec_vc1_mvmode(ic_mode ? pic.mv_mode2 : pic.mv_mode));
  // Intensity compensation of the forward reference (a P picture's own, and that of the anchor after the B pictures between).
  if (picture.ic_forward) {
    ok &= video_put(s, L::intcomp, 1);
    ok &= video_put(s, L::lumscale, u(picture.ic_scale));
    ok &= video_put(s, L::lumshift, u(picture.ic_shift));
  }
  ok &= video_put(s, L::mvtab, u(pic.mv_table_index));
  ok &= video_put(s, L::cbptab, u(pic.cbptab));
  ok &= video_put(s, L::ttmbf, b(pic.ttmbf));
  ok &= video_put(s, L::ttfrm, pic.ttmbf ? nvdec_vc1_ttfrm_code(pic.ttfrm) : 0u);
  ok &= video_put(s, L::bfraction, pic.type == vc1::kPictureB || pic.type == vc1::kPictureBI ? u(pic.bfraction_index) : 0u);
  ok &= video_put(s, L::rangeredfrm, b(pic.rangeredfrm));
  // The surfaces: one pitch for both planes; the field and frame offsets stay 0 (each surface address is sent by its method).
  uint8_t stride[8];
  for (uint32_t i = 0; i < 8; ++i) stride[i] = static_cast<uint8_t>(setup.surface.pitch >> (8 * (i & 3)));
  ok &= video_put_bytes(s, L::FrameStride, ConstByteView(stride, sizeof(stride)));
  ok &= video_put(s, L::output_memory_layout, 0);
  return ok;
}

// --- the decoder

NvTegraVc1Decoder::NvTegraVc1Decoder(allocators::IAllocator& allocator, SharedPointer<NvTegraNvdecLink> link, const DecoderConfig& config)
    : config_(config), cpu_(allocator), session_(util::move(link)), out_(allocator) {}

bool NvTegraVc1Decoder::prepare() {
  if (config_.codec != VideoCodec::Vc1) [[unlikely]] {
    error_ = NvTegraNvdecSession::Error::Closed;
    return false;
  }
  error_ = session_.open();
  if (error_ != NvTegraNvdecSession::Error::None) [[unlikely]] return false;
  prepared_ = true;   // (accepts() is asked while the configuration is read)
  cpu_.set_offload(this);
  // Simple and Main profile: STRUCT_C and the container's size; Advanced profile: nothing, or its sequence header and entry point.
  if (!config_.codec_config.empty() && !cpu_.configure(config_.codec_config, config_.width, config_.height)) [[unlikely]] {
    prepared_ = false;
    session_.close();
    error_ = NvTegraNvdecSession::Error::Closed;
    return false;
  }
  return true;
}

void NvTegraVc1Decoder::forget_surfaces() {
  for (bool& h : holds_) h = false;
}

void NvTegraVc1Decoder::reset() {
  cpu_.reset();
  forget_surfaces();
}

bool NvTegraVc1Decoder::accepts(const vc1::SequenceHeader& seq) {
  const bool fits = !seq.interlace && seq.profile != vc1::kComplex && seq.mb_width > 0 && seq.mb_height > 0 &&
                    nvdec_surface(static_cast<uint32_t>(seq.mb_width), static_cast<uint32_t>(seq.mb_height)).has_value();
  if (prepared_ && fits) return true;
  forget_surfaces();   // decoded on the CPU: no surface holds its pictures
  ++engine_stats_.cpu_sequences;
  return false;
}

NvTegraBuffer* NvTegraVc1Decoder::reference(int slot) {
  if (slot < 0) return nullptr;
  const uint32_t s = static_cast<uint32_t>(slot);
  if (s >= NvTegraNvdecSession::kMaxSlots || !holds_[s]) {
    ++engine_stats_.missing_references;
    return nullptr;
  }
  return session_.surface(s);
}

bool NvTegraVc1Decoder::gather_units(const vc1::OffloadPicture& picture, uint32_t* stream_bytes, uint32_t* count, bool* terminated) {
  const bool advanced = picture.seq->profile == vc1::kAdvanced;
  const uint64_t units = picture.units.size();
  if (units == 0 || units >= 0xFFFFFFFFu) [[unlikely]] return false;
  // The size first, with the overflow checks: the length and the offsets are 32-bit.
  uint64_t total = advanced ? sizeof(kVc1Termination) : 0;
  bool first = true;
  for (const ConstByteView& unit : picture.units) {
    if (unit.empty()) [[unlikely]] return false;
    const uint64_t prefix = first && advanced && !starts_with_code(unit) ? sizeof(kVc1FrameStartCode) : 0;
    if (unit.size() + prefix > 0xFFFFFFFFull - total) [[unlikely]] return false;
    total += unit.size() + prefix;
    first = false;
  }
  if (session_.reserve(total, static_cast<uint32_t>(units + 1)) != NvTegraNvdecSession::Error::None) [[unlikely]] return false;
  const ByteView data = session_.slice_data();
  const ByteView offsets = session_.slice_offsets();
  uint64_t at = 0, index = 0;
  first = true;
  for (const ConstByteView& unit : picture.units) {
    put_le32(offsets, index++, static_cast<uint32_t>(at));
    if (first && advanced && !starts_with_code(unit)) {
      if (!data.subview(at, sizeof(kVc1FrameStartCode)).copy_from(ConstByteView(kVc1FrameStartCode, sizeof(kVc1FrameStartCode)))) [[unlikely]] return false;
      at += sizeof(kVc1FrameStartCode);
    }
    if (!data.subview(at, unit.size()).copy_from(unit)) [[unlikely]] return false;
    at += unit.size();
    first = false;
  }
  // The end: the last offset (not a unit), then the termination of an Advanced profile stream.
  put_le32(offsets, index, static_cast<uint32_t>(at));
  if (advanced && !data.subview(at, sizeof(kVc1Termination)).copy_from(ConstByteView(kVc1Termination, sizeof(kVc1Termination)))) [[unlikely]] return false;
  *stream_bytes = static_cast<uint32_t>(total);
  *count = static_cast<uint32_t>(units);
  *terminated = advanced;
  return true;
}

// A skipped picture repeats the newer anchor: its surface becomes a copy of that one's (the CPU decoder copies its planes the same way).
bool NvTegraVc1Decoder::repeat_picture(const vc1::OffloadPicture& picture, NvTegraBuffer& target) {
  NvTegraBuffer* repeated = reference(picture.anchor_slot[1]);
  if (repeated == nullptr || repeated == &target) [[unlikely]] return repeated == &target;
  const uint64_t bytes = session_.layout().bytes;
  ConstByteView from;
  ByteView to;
  if (!ConstByteView(repeated->view()).try_subview(0, bytes, &from) || !target.view().try_subview(0, bytes, &to)) [[unlikely]] return false;
  repeated->invalidate();
  (void)to.copy_from(from);
  target.clean();
  return true;
}

void NvTegraVc1Decoder::read_back(const vc1::OffloadPicture& picture, const NvTegraBuffer& surface) {
  const NvTegraNvdecSurface& layout = session_.layout();
  const uint32_t width = static_cast<uint32_t>(picture.seq->mb_width) * 16;
  if (picture.stride[0] <= 0 || picture.stride[1] <= 0 || picture.stride[2] <= 0) [[unlikely]] return;
  const uint64_t stride_y = static_cast<uint64_t>(picture.stride[0]), stride_u = static_cast<uint64_t>(picture.stride[1]),
                 stride_v = static_cast<uint64_t>(picture.stride[2]);
  const ConstByteView source = surface.view();
  for (uint32_t y = 0; y < layout.rows; ++y) {
    ConstByteView from;
    ByteView to;
    if (!source.try_subview(uint64_t{y} * layout.pitch, width, &from) || !picture.plane[0].try_subview(y * stride_y, width, &to)) [[unlikely]] return;
    (void)to.copy_from(from);
  }
  const uint32_t chroma_width = width / 2;
  for (uint32_t y = 0; y < layout.rows / 2; ++y) {
    ConstByteView from;
    ByteView cb, cr;
    if (!source.try_subview(layout.chroma_offset + uint64_t{y} * layout.pitch, uint64_t{chroma_width} * 2, &from) ||
        !picture.plane[1].try_subview(y * stride_u, chroma_width, &cb) || !picture.plane[2].try_subview(y * stride_v, chroma_width, &cr)) [[unlikely]] {
      return;
    }
    for (uint32_t x = 0; x < chroma_width; ++x) {
      cb[x] = from[2 * x];
      cr[x] = from[2 * x + 1];
    }
  }
}

bool NvTegraVc1Decoder::decode_picture(const vc1::OffloadPicture& picture) {
  NvTegraNvdecSession::Use use(session_);
  const auto fail = [this]() {
    ++engine_stats_.failed;
    return false;
  };
  if (!use.ok() || picture.seq == nullptr || picture.pic == nullptr || picture.slot < 0 ||
      picture.slot >= static_cast<int>(NvTegraNvdecSession::kMaxSlots)) [[unlikely]] {
    return fail();
  }
  const vc1::SequenceHeader& seq = *picture.seq;
  const uint32_t mb_width = static_cast<uint32_t>(seq.mb_width), mb_height = static_cast<uint32_t>(seq.mb_height);
  const Optional<NvTegraNvdecSurface> layout = nvdec_surface(mb_width, mb_height);
  if (!layout || picture.pic->fcm != vc1::kFcmProgressive) [[unlikely]] return fail();
  if (!(session_.layout() == *layout)) {
    forget_surfaces();
    if (session_.set_layout(*layout) != NvTegraNvdecSession::Error::None) [[unlikely]] return fail();
  }
  const uint32_t slot = static_cast<uint32_t>(picture.slot);
  NvTegraBuffer* target = session_.surface(slot);
  if (target == nullptr) [[unlikely]] return fail();
  if (picture.pic->skipped) {
    const bool repeated = repeat_picture(picture, *target);
    holds_[slot] = repeated;
    ++skipped_;
    return repeated ? true : fail();
  }
  holds_[slot] = false;   // the slot's picture is new
  // An intra picture (I, or a BI picture between its anchors) predicts from nothing: it names its own surface throughout.
  const bool intra = picture.pic->type == vc1::kPictureI || picture.pic->type == vc1::kPictureBI;
  NvTegraBuffer* forward = intra ? nullptr : reference(picture.forward_slot);
  NvTegraBuffer* backward = intra ? nullptr : reference(picture.backward_slot);
  NvTegraBuffer* surface1 = forward != nullptr ? forward : backward != nullptr ? backward : target;
  NvTegraBuffer* surface2 = backward != nullptr ? backward : target;

  NvTegraVc1Setup setup;
  setup.surface = *layout;
  setup.buffers = nvdec_vc1_buffer_sizes(mb_width, mb_height);
  NvTegraBuffer* history = session_.buffer(kBufferHistory, setup.buffers.history);
  NvTegraBuffer* scratch = session_.buffer(kBufferScratch, setup.buffers.scratch);
  if (history == nullptr || scratch == nullptr) [[unlikely]] return fail();
  if (!gather_units(picture, &setup.stream_bytes, &setup.slice_count, &setup.terminated)) [[unlikely]] return fail();
  if (!nvdec_vc1_picture_setup(picture, setup, session_.picture_setup())) [[unlikely]] return fail();
  const Optional<uint32_t> setup_address = nvdec_address(session_.address(*session_.setup_buffer()));
  const Optional<uint32_t> slices = nvdec_address(session_.address(*session_.slice_buffer()));
  const Optional<uint32_t> offsets = nvdec_address(session_.address(*session_.offset_buffer()));
  const Optional<uint32_t> history_address = nvdec_address(session_.address(*history));
  const Optional<uint32_t> scratch_address = nvdec_address(session_.address(*scratch));
  NvTegraBuffer* const surfaces[3] = {target, surface1, surface2};
  Optional<uint32_t> luma[3], chroma[3];
  bool addressed = setup_address && slices && offsets && history_address && scratch_address;
  for (uint32_t i = 0; i < 3; ++i) {
    const uint64_t base = session_.address(*surfaces[i]);
    luma[i] = nvdec_address(base);
    chroma[i] = nvdec_address(base + layout->chroma_offset);
    addressed &= luma[i].has_value() && chroma[i].has_value();
  }
  if (!addressed) [[unlikely]] return fail();
  const NvTegraNvdecMethod methods[] = {
      {M::kSetApplicationId, F::kSetApplicationIdIdVc1},
      {M::kSetControlParams, nvdec_control_params(F::kSetControlParamsCodecTypeVc1)},
      {M::kSetDrvPicSetupOffset, *setup_address},
      {M::kSetInBufBaseOffset, *slices},
      {M::kSetSliceOffsetsBufOffset, *offsets},
      {M::kSetHistoryOffset, *history_address},
      {M::kSetPicScratchBufOffset, *scratch_address},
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

SubmitResult NvTegraVc1Decoder::submit(const VideoPacket& packet) {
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

bool NvTegraVc1Decoder::receive(VideoFrame* frame) {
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

VideoFormat NvTegraVc1Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics NvTegraVc1Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += engine_stats_.failed + engine_stats_.damaged;
  return s;
}

}  // namespace hardware::nv_tegra
