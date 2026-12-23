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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoUvdEncSession.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDecodeBridge.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Software/H265.hpp"

namespace hardware::amd_video {

using namespace encode;

namespace encode {

bool uvd_enc_slice_header(const VcnEncSliceHeader& vcn, UvdEncSliceHeader* out) {
  UvdEncSliceHeader h;
  static_assert(sizeof(h.header_template) == sizeof(vcn.header_template) && sizeof(h.instruction) == sizeof(vcn.instruction));
  for (uint32_t i = 0; i < kRencUvdSliceHeaderTemplateMaxTemplateSizeInDwords; ++i) h.header_template[i] = vcn.header_template[i];
  bool ended = false;
  for (uint32_t i = 0; i < kRencUvdSliceHeaderTemplateMaxNumInstructions; ++i) {
    uint32_t id = 0;
    switch (vcn.instruction[i]) {
      case kRencodeHeaderInstructionEnd: id = kRencUvdHeaderInstructionEnd; break;
      case kRencodeHeaderInstructionCopy: id = kRencUvdHeaderInstructionCopy; break;
      case kRencodeHevcHeaderInstructionDependentSliceEnd: id = kRencUvdHeaderInstructionDependentSliceEnd; break;
      case kRencodeHevcHeaderInstructionFirstSlice: id = kRencUvdHeaderInstructionFirstSlice; break;
      case kRencodeHevcHeaderInstructionSliceSegment: id = kRencUvdHeaderInstructionSliceSegment; break;
      case kRencodeHevcHeaderInstructionSliceQpDelta: id = kRencUvdHeaderInstructionSliceQpDelta; break;
      default: return false;   // (SAO, loop filter across slices, explicit segment address / dependent flag: not in UVD-ENC)
    }
    // After END the entries are unused: they stay 0 (END) as the template writer leaves them.
    if (ended && (vcn.instruction[i] != kRencodeHeaderInstructionEnd || vcn.num_bits[i] != 0)) [[unlikely]] return false;
    ended = ended || vcn.instruction[i] == kRencodeHeaderInstructionEnd;
    h.instruction[i] = id;
    h.num_bits[i] = vcn.num_bits[i];
  }
  if (!ended) [[unlikely]] return false;
  *out = h;
  return true;
}

}  // namespace encode

namespace {

constexpr uint32_t kMaxQuantiser = 51;

// quality 1 .. 100 -> QP 51 .. 15 (as the VCE and VCN sessions).
uint32_t quantiser_for(uint32_t quality) {
  const uint32_t q = quality < 1 ? 1 : (quality > 100 ? 100 : quality);
  return 51 - q * 36 / 100;
}

}  // namespace

struct AmdVideoUvdEncEncoder::Scratch {
  UvdEncPicture picture;
  VcnEncSliceHeader vcn_header;
  UvdEncLayer layer[1];
  uint32_t ib[kIbDwords];
};

AmdVideoUvdEncEncoder::AmdVideoUvdEncEncoder(allocators::IAllocator& allocator, const AmdVideoUvdEncTarget& target, const EncoderConfig& config)
    : allocator_(allocator), target_(target), config_(config), yuv_(allocator), scratch_buffer_(allocator), out_(allocator) {}

AmdVideoUvdEncEncoder::~AmdVideoUvdEncEncoder() {
  close_session();
  if (leased_) {
    target_.memory->reset();
    target_.memory->release_lease();
  }
}

bool AmdVideoUvdEncEncoder::prepare() {
  if (leased_) [[unlikely]] return false;
  if (config_.codec != VideoCodec::Hevc || !target_.ring || !target_.time || !target_.memory || !target_.memory->configured()) return false;
  if (target_.ring->flavor() != RingFlavor::UvdEncode || target_.interface_version == 0) [[unlikely]] return false;
  if (config_.input != PixelFormat::I420 && config_.input != PixelFormat::Nv12 && config_.input != PixelFormat::Bgra8888) return false;
  if (config_.width < 16 || config_.height < 16 || ((config_.width | config_.height) & 1) != 0) return false;
  if (config_.fps_numerator == 0 || config_.fps_denominator == 0) return false;
  if (!encode_session_size(EncodeEngine::UvdEnc, EncodeCodec::Hevc, IpVersion{}, config_.width, config_.height, &size_)) return false;

  headers_.width = config_.width;
  headers_.height = config_.height;
  headers_.aligned_width = size_.width;
  headers_.aligned_height = size_.height;
  headers_.fps_numerator = config_.fps_numerator;
  headers_.fps_denominator = config_.fps_denominator;
  headers_.level_idc = hevc_level(size_.width, size_.height, config_.fps_numerator, config_.fps_denominator);
  if (!write_hevc_parameter_sets(headers_, ByteView(parameter_sets_), &parameter_set_bytes_)) return false;

  // The reconstructed pictures (9.3's VCN rule, see the header): HEVC's unit of 64, the pitch rounded to 256.
  pitch_ = static_cast<uint32_t>(align_up(align_up(size_.width, 64), kEncodeBufferAlignment));
  rec_height_ = static_cast<uint32_t>(align_up(size_.height, 64));
  luma_bytes_ = align_up(uint64_t{pitch_} * (rec_height_ > 256 ? rec_height_ : 256), kEncodeBufferAlignment);
  slot_bytes_ = luma_bytes_ + align_up(luma_bytes_ / 2, kEncodeBufferAlignment);
  const uint64_t dpb_bytes = slot_bytes_ * kReconstructedPictures;

  qp_i_ = quantiser_for(config_.quality);
  qp_p_ = qp_i_ + kPQuantiserStep < kMaxQuantiser ? qp_i_ + kPQuantiserStep : kMaxQuantiser;

  // 9.3: NV12 with the pitch aligned to 256 bytes and the aligned height; chroma after the luma plane.
  input_pitch_ = static_cast<uint32_t>(align_up(size_.width, kEncodeBufferAlignment));
  input_chroma_ = align_up(uint64_t{input_pitch_} * size_.height, kEncodeBufferAlignment);
  const uint64_t input_bytes = input_chroma_ + uint64_t{input_pitch_} * (size_.height / 2);
  const uint64_t bitstream = uint64_t{size_.width} * size_.height * 2;
  bitstream_bytes_ = static_cast<uint32_t>(align_up(bitstream > kMinBitstreamBytes ? bitstream : kMinBitstreamBytes, AmdVcnWorkMemory::kPage));

  scratch_ = UniquePointer<Scratch>::make(allocator_);
  if (!scratch_ || !yuv_.allocate({config_.width, config_.height, PixelFormat::I420})) [[unlikely]] return false;
  if (!target_.memory->try_lease()) return false;   // one session holds the engine's memory at a time
  leased_ = true;

  AmdVcnWorkMemory& memory = *target_.memory;
  memory.reset();
  const uint64_t page = AmdVcnWorkMemory::kPage;
  bool ok = memory.allocate(kSessionBytes, page, &session_) && memory.allocate(dpb_bytes, page, &dpb_piece_) &&
            memory.allocate(input_bytes, page, &input_) && memory.allocate(bitstream_bytes_, page, &bitstream_) &&
            memory.allocate(kFeedbackBytes, page, &feedback_) && memory.allocate(uint64_t{kIbDwords} * 4, page, &ib_);
  const AmdVcnWorkMemory::Piece* const pieces[] = {&session_, &dpb_piece_, &input_, &bitstream_, &feedback_, &ib_};
  for (const AmdVcnWorkMemory::Piece* piece : pieces) {
    ok = ok && piece->gpu_address < kMaxGpuAddress && piece->bytes <= kMaxGpuAddress - piece->gpu_address;
  }
  if (!ok) [[unlikely]] {
    memory.reset();
    memory.release_lease();
    leased_ = false;
    return false;
  }
  for (const AmdVcnWorkMemory::Piece* piece : pieces) mmio_fill(piece->cpu, 0, piece->bytes, 0);
  return true;
}

UvdEncTaskHeader AmdVideoUvdEncEncoder::task_header() {
  UvdEncTaskHeader header;
  header.session.interface_version = target_.interface_version;
  header.session.session_address = session_.gpu_address;
  header.task.task_id = ++task_id_;
  header.task.allowed_max_num_feedbacks = 0;
  return header;
}

void AmdVideoUvdEncEncoder::fill_layer(UvdEncLayer& layer, uint32_t qp) const {
  layer = UvdEncLayer();
  // Rate control NONE: the frame rate, no bit rates; the quantiser comes with the per-picture packet.
  layer.rc_layer_init.frame_rate_num = config_.fps_numerator;
  layer.rc_layer_init.frame_rate_den = config_.fps_denominator;
  layer.rc_per_pic.qp = qp;
  layer.rc_per_pic.min_qp_app = 0;
  layer.rc_per_pic.max_qp_app = kMaxQuantiser;
}

bool AmdVideoUvdEncEncoder::run_task(uint32_t dwords) {
  if (dwords == 0 || dwords > kIbDwords) [[unlikely]] return false;
  for (uint32_t i = 0; i < dwords; ++i) ib_.cpu.write32(uint64_t{i} * 4, scratch_->ib[i]);
  AmdVideoRingJob job;
  job.ib_address = ib_.gpu_address;
  job.ib_dwords = dwords;
  job.vmid = 0;
  RingStatus refused = RingStatus::Ok;
  switch (run_ring_job(*target_.ring, *target_.time, job, target_.job_timeout_us, &refused)) {
    case RingJobOutcome::Done: return true;
    case RingJobOutcome::Refused: return false;
    case RingJobOutcome::Timeout:
    case RingJobOutcome::Failed: break;
  }
  wedged_ = true;
  open_ = false;
  if (target_.wedged) __atomic_store_n(target_.wedged, true, __ATOMIC_RELEASE);
  return false;
}

bool AmdVideoUvdEncEncoder::open_session() {
  UvdEncBegin begin;
  begin.header = task_header();
  begin.session_init.aligned_picture_width = size_.width;
  begin.session_init.aligned_picture_height = size_.height;
  begin.session_init.padding_width = size_.width - config_.width;
  begin.session_init.padding_height = size_.height - config_.height;
  begin.session_init.pre_encode_mode = kRencUvdPreencodeModeNone;
  begin.session_init.pre_encode_chroma_enabled = 0;
  const uint32_t ctb = 1u << kHevcLog2CtbSize;
  const uint32_t ctbs = ((size_.width + ctb - 1) / ctb) * ((size_.height + ctb - 1) / ctb);
  begin.slice_control.slice_control_mode = kRencUvdSliceControlModeFixedCtbs;
  begin.slice_control.fixed_ctbs_per_slice_num_ctbs_per_slice = ctbs;           // one slice
  begin.slice_control.fixed_ctbs_per_slice_num_ctbs_per_slice_segment = ctbs;   // of one segment
  begin.spec_misc.log2_min_luma_coding_block_size_minus3 = kHevcLog2MinCbSize - 3;
  begin.spec_misc.amp_disabled = 1;
  begin.spec_misc.strong_intra_smoothing_enabled = 0;
  begin.spec_misc.constrained_intra_pred_flag = 0;
  begin.spec_misc.cabac_init_flag = 0;
  begin.spec_misc.half_pel_enabled = 1;
  begin.spec_misc.quarter_pel_enabled = 1;
  begin.deblocking.loop_filter_across_slices_enabled = 0;
  begin.deblocking.deblocking_filter_disabled = 0;
  begin.layer_control.max_num_temporal_layers = 1;
  begin.layer_control.num_temporal_layers = 1;
  begin.rc_session_init.rate_control_method = kRencUvdRateControlMethodNone;
  begin.quality = UvdEncQualityParams();
  fill_layer(scratch_->layer[0], qp_i_);   // the first picture is an IDR
  begin.layers = ArrayView<const UvdEncLayer>(scratch_->layer);
  DwordWriter w{ArrayView<uint32_t>(scratch_->ib)};
  if (uvd_enc_begin_task(w, begin) != EncodeStatus::Ok) [[unlikely]] return false;
  if (!run_task(static_cast<uint32_t>(w.position()))) [[unlikely]] return false;
  sent_qp_ = qp_i_;
  open_ = true;
  return true;
}

void AmdVideoUvdEncEncoder::close_session() {
  if (!open_ || wedged_) return;
  open_ = false;
  DwordWriter w{ArrayView<uint32_t>(scratch_->ib)};
  if (uvd_enc_destroy_task(w, task_header()) != EncodeStatus::Ok) [[unlikely]] return;
  (void)run_task(static_cast<uint32_t>(w.position()));
}

bool AmdVideoUvdEncEncoder::pack_input() {
  // Limited range; the padding repeats the last row and column (as the VCN sessions).
  const uint32_t width = config_.width, height = config_.height;
  const uint64_t bytes = input_chroma_ + uint64_t{input_pitch_} * (size_.height / 2);
  scratch_buffer_.clear();
  if (!scratch_buffer_.put_zeros(bytes)) [[unlikely]] return false;
  ByteView out = scratch_buffer_.writable_view();
  const ConstByteView y = yuv_.plane(0), u = yuv_.plane(1), v = yuv_.plane(2);
  for (uint32_t row = 0; row < size_.height; ++row) {
    const uint32_t src_row = row < height ? row : height - 1;
    for (uint32_t col = 0; col < size_.width; ++col) {
      const uint32_t src_col = col < width ? col : width - 1;
      const uint32_t value = y[uint64_t{src_row} * width + src_col];
      out[uint64_t{row} * input_pitch_ + col] = static_cast<uint8_t>(16 + (value * 219 + 127) / 255);
    }
  }
  const uint32_t cw = width / 2, ch = height / 2;
  for (uint32_t row = 0; row < size_.height / 2; ++row) {
    const uint32_t src_row = row < ch ? row : ch - 1;
    for (uint32_t col = 0; col < size_.width / 2; ++col) {
      const uint32_t src_col = col < cw ? col : cw - 1;
      const int32_t cu = u[uint64_t{src_row} * cw + src_col], cv = v[uint64_t{src_row} * cw + src_col];
      const uint64_t at = input_chroma_ + uint64_t{row} * input_pitch_ + uint64_t{col} * 2;
      out[at] = static_cast<uint8_t>(128 + ((cu - 128) * 224 + (cu >= 128 ? 127 : -127)) / 255);
      out[at + 1] = static_cast<uint8_t>(128 + ((cv - 128) * 224 + (cv >= 128 ? 127 : -127)) / 255);
    }
  }
  mmio_write_bytes(input_.cpu, 0, ConstByteView(out));
  return true;
}

bool AmdVideoUvdEncEncoder::fill_picture(bool idr, uint32_t slot, uint32_t qp, uint32_t since) {
  Scratch& s = *scratch_;
  UvdEncPicture& p = s.picture;
  p = UvdEncPicture();
  p.header = task_header();
  p.need_rate_control = false;
  p.need_rc_per_pic = qp != sent_qp_;
  fill_layer(s.layer[0], qp);
  p.layers = ArrayView<const UvdEncLayer>(s.layer);
  p.num_temporal_layers = 1;
  p.temporal_layer_index = 0;

  HevcSliceParams slice;
  slice.idr = idr;
  slice.pic_order_cnt = since;
  slice.reference_distance = 1;
  if (!hevc_slice_header(slice, &s.vcn_header) || !uvd_enc_slice_header(s.vcn_header, &p.slice_header)) [[unlikely]] return false;

  p.params.pic_type = idr ? kRencUvdPictureTypeI : kRencUvdPictureTypeP;
  p.params.allowed_max_bitstream_size = bitstream_bytes_;
  p.params.luma_address = input_.gpu_address;
  p.params.chroma_address = input_.gpu_address + input_chroma_;
  p.params.input_pic_luma_pitch = input_pitch_;
  p.params.input_pic_chroma_pitch = input_pitch_;
  p.params.input_pic_addr_mode = kRencUvdAddrModeLinear;
  p.params.input_pic_swizzle_mode = kRencUvdSwizzleModeLinear;
  p.params.reference_picture_index = idr ? kNoReference : reference_slot_;
  p.params.reconstructed_picture_index = slot;

  UvdEncCtx& c = p.context;
  c.context_address = dpb_piece_.gpu_address;
  c.swizzle_mode = kRencUvdSwizzleModeLinear;
  c.rec_luma_pitch = pitch_;
  c.rec_chroma_pitch = pitch_;
  c.num_reconstructed_pictures = kReconstructedPictures;
  for (uint32_t i = 0; i < kReconstructedPictures; ++i) {
    c.reconstructed_pictures_luma_offset[i] = static_cast<uint32_t>(uint64_t{i} * slot_bytes_);
    c.reconstructed_pictures_chroma_offset[i] = static_cast<uint32_t>(uint64_t{i} * slot_bytes_ + luma_bytes_);
  }

  p.bitstream.mode = kRencUvdVideoBitstreamBufferModeLinear;
  p.bitstream.bitstream_address = bitstream_.gpu_address;
  p.bitstream.video_bitstream_buffer_size = bitstream_bytes_;
  p.bitstream.video_bitstream_data_offset = 0;
  p.feedback.mode = kRencUvdFeedbackBufferModeLinear;
  p.feedback.feedback_address = feedback_.gpu_address;
  p.feedback.feedback_buffer_size = kFeedbackBufferSize;
  p.feedback.feedback_data_size = kFeedbackDataSize;
  p.intra_refresh.intra_refresh_mode = kRencUvdIntraRefreshModeNone;
  p.preset = kRencUvdIbOpSetBalanceEncodingMode;
  return true;
}

SubmitResult AmdVideoUvdEncEncoder::submit(const VideoFrame& frame) {
  if (!leased_ || wedged_) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (pending_) return SubmitResult::Full;
  if (frame.format.width != config_.width || frame.format.height != config_.height || frame.format.pixel_format != config_.input ||
      !convert_frame(frame, yuv_)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (!open_ && !open_session()) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }

  const uint32_t interval = config_.keyframe_interval < 1 ? 1 : config_.keyframe_interval;
  const bool idr = force_idr_ || !reference_valid_ || gop_position_ + 1 >= interval;
  const uint32_t since = idr ? 0 : since_idr_ + 1;
  const uint32_t slot = reference_valid_ ? 1 - reference_slot_ : 0;
  const uint32_t qp = idr ? qp_i_ : qp_p_;

  if (!pack_input()) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  mmio_fill(feedback_.cpu, 0, kFeedbackBytes, 0);
  DwordWriter w{ArrayView<uint32_t>(scratch_->ib)};
  const bool built = fill_picture(idr, slot, qp, since) && uvd_enc_encode_task(w, scratch_->picture) == EncodeStatus::Ok;
  const bool rc_change = scratch_->picture.need_rc_per_pic;
  if (!built || !run_task(static_cast<uint32_t>(w.position()))) [[unlikely]] {
    force_idr_ = true;
    sent_qp_ = kNoReference;   // what the firmware holds is no longer known: send the quantiser again
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (rc_change) {
    sent_qp_ = qp;
    ++rc_updates_;
  }

  uint8_t raw[kUvdEncFeedbackBytes];
  mmio_read_bytes(feedback_.cpu, 0, ByteView(raw));
  EncodeFeedback feedback;
  if (read_uvd_enc_feedback(ConstByteView(raw), bitstream_bytes_, &feedback) != FeedbackStatus::Ready || feedback.bitstream_bytes == 0)
      [[unlikely]] {
    force_idr_ = true;
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  out_.clear();
  const uint64_t headers = idr ? parameter_set_bytes_ : 0;
  if (!out_.append(ConstByteView(parameter_sets_).first(headers)) || !out_.put_zeros(feedback.bitstream_bytes)) [[unlikely]] {
    force_idr_ = true;
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  mmio_read_bytes(bitstream_.cpu, feedback.bitstream_offset, out_.writable_view().subview(headers, feedback.bitstream_bytes));

  reference_valid_ = true;
  reference_slot_ = slot;
  gop_position_ = idr ? 0 : gop_position_ + 1;
  since_idr_ = since;
  force_idr_ = false;
  ++encoded_;
  ++stats_.frames;
  pts_ = frame.pts_us;
  key_ = idr;
  pending_ = true;
  return SubmitResult::Accepted;
}

bool AmdVideoUvdEncEncoder::receive(VideoPacket* packet) {
  if (!pending_) return false;
  pending_ = false;
  packet->data = out_.view();
  packet->pts_us = pts_;
  packet->keyframe = key_;
  ++stats_.packets;
  stats_.bytes += packet->data.size();
  return true;
}

// --- the engine

class AmdVideoUvdEncEngine::Session final : public IVideoEncoder {
 public:
  Session(UniquePointer<AmdVideoUvdEncEncoder> inner, uint32_t* open) : inner_(util::move(inner)), open_(open) {
    __atomic_add_fetch(open_, 1, __ATOMIC_ACQ_REL);
  }
  ~Session() {
    inner_.reset();
    __atomic_sub_fetch(open_, 1, __ATOMIC_ACQ_REL);
  }
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  VideoCodec codec() const override { return inner_->codec(); }
  SubmitResult submit(const VideoFrame& frame) override { return inner_->submit(frame); }
  bool receive(VideoPacket* packet) override { return inner_->receive(packet); }
  void flush() override { inner_->flush(); }
  VideoCodecStatistics statistics() const override { return inner_->statistics(); }

 private:
  UniquePointer<AmdVideoUvdEncEncoder> inner_;
  uint32_t* open_;
};

AmdVideoUvdEncEngine::AmdVideoUvdEncEngine(allocators::IAllocator& allocator, driver::ITimeSource& time) : allocator_(allocator), time_(time) {}

AmdVideoUvdEncEngine::~AmdVideoUvdEncEngine() { disable(); }

void AmdVideoUvdEncEngine::tear_down() {
  __atomic_store_n(&ready_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&set_up_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&wedged_, false, __ATOMIC_RELEASE);
  work_ = AmdVcnWorkMemory();
  caps_ = CodecCap();
  config_ = AmdVideoUvdEncConfig();
}

void AmdVideoUvdEncEngine::disable() {
  kernel::ScopedMutex guard(mutex_);
  const bool was_set_up = __atomic_load_n(&set_up_, __ATOMIC_ACQUIRE);
  tear_down();
  if (was_set_up) set_status("UVD-ENC engine given up");
}

AmdVideoUvdEncTarget AmdVideoUvdEncEngine::target() {
  AmdVideoUvdEncTarget t;
  t.ring = config_.ring;
  t.time = &time_;
  t.memory = &work_;
  t.interface_version = kUvdEncFwInterfaceVersion;
  t.job_timeout_us = config_.job_timeout_us;
  t.wedged = &wedged_;
  return t;
}

AmdVideoUvdEncEngine::TestOutcome AmdVideoUvdEncEngine::self_test() {
  bool passed = false;
  {
    // (The session is closed, its destroy task sent, before the outcome is read.)
    EncoderConfig config;
    config.codec = VideoCodec::Hevc;
    config.width = kSelfTestWidth;
    config.height = kSelfTestHeight;
    config.input = PixelFormat::I420;
    config.quality = 75;
    config.keyframe_interval = kSelfTestPictures;
    AmdVideoUvdEncEncoder session(allocator_, target(), config);
    H265Decoder decoder(allocator_);
    VideoFrameBuffer source(allocator_);
    if (session.prepare() && source.allocate({kSelfTestWidth, kSelfTestHeight, PixelFormat::I420})) {
      passed = true;
      for (uint32_t i = 0; passed && i < kSelfTestPictures; ++i) {
        paint_encode_test_picture(source, kSelfTestWidth, kSelfTestHeight, i);
        VideoPacket packet;
        VideoFrame out;
        passed = session.submit(source.frame(int64_t{i} * 1000, i == 0)) == SubmitResult::Accepted && session.receive(&packet) &&
                 packet.data.size() != 0 && packet.keyframe == (i == 0) && decoder.decode(packet.data, packet.pts_us);
        if (passed && !decoder.receive(&out)) {
          decoder.flush();
          passed = decoder.receive(&out);
        }
        passed = passed && out.format.width == kSelfTestWidth && out.format.height == kSelfTestHeight &&
                 encode_luma_error(source.frame(0, true), out, kSelfTestWidth, kSelfTestHeight) <= kMaxSelfTestError;
      }
    }
  }
  if (__atomic_load_n(&wedged_, __ATOMIC_ACQUIRE)) [[unlikely]] return TestOutcome::Wedged;
  return passed ? TestOutcome::Passed : TestOutcome::Failed;
}

EncodeEnable AmdVideoUvdEncEngine::enable(const AmdVideoUvdEncConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  tear_down();
  __atomic_store_n(&configured_, true, __ATOMIC_RELEASE);
  if (static_cast<uint32_t>(config.chip) >= static_cast<uint32_t>(Chip::Count) || !config.ring ||
      config.ring->flavor() != RingFlavor::UvdEncode) [[unlikely]] {
    set_status("no chip or no UVD-ENC ring");
    return EncodeEnable::BadConfig;
  }
  // 8.3: UVD-ENC exists on Polaris 10/11/12 and VegaM with firmware 1.130.16 or newer, and on the UVD 7 Vegas.
  if (!uvd_features(config.chip, config.firmware).encode) {
    set_status("no UVD-ENC on this chip or with this firmware (Polaris needs 1.130.16 or newer)");
    return EncodeEnable::NoEncode;
  }
  const CodecCap hevc = video_caps(config.chip).encode[CapsCodec::Hevc];
  if (!hevc.valid) {
    set_status("the engine encodes nothing a session here runs");
    return EncodeEnable::NoEncode;
  }
  if (!work_.configure(config.mapper, config.work_gpu, config.work_physical, config.work_bytes)) [[unlikely]] {
    tear_down();
    set_status("no work memory for encoding");
    return EncodeEnable::BadConfig;
  }
  config_ = config;
  caps_ = hevc;
  __atomic_store_n(&set_up_, true, __ATOMIC_RELEASE);
  switch (self_test()) {
    case TestOutcome::Passed: break;
    case TestOutcome::Wedged:
      tear_down();
      set_status("an encode self-test job never finished; H.265 is not encoded on the engine");
      return EncodeEnable::EngineFailed;
    case TestOutcome::Failed:
      tear_down();
      set_status("the H.265 encode self-test failed; H.265 is not encoded on the engine");
      return EncodeEnable::TestFailed;
  }
  __atomic_store_n(&ready_, true, __ATOMIC_RELEASE);
  set_status("H.265 encode on the engine (self-test passed)");
  return EncodeEnable::Enabled;
}

UniquePointer<IVideoEncoder> AmdVideoUvdEncEngine::create_encoder(const EncoderConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  if (!ready() || !running() || config.codec != VideoCodec::Hevc) return UniquePointer<IVideoEncoder>();
  // 1.3: the table's largest picture.
  if (config.width > caps_.max_width || config.height > caps_.max_height) return UniquePointer<IVideoEncoder>();
  if (caps_.max_pixels_per_frame != 0 && uint64_t{config.width} * config.height > caps_.max_pixels_per_frame) return UniquePointer<IVideoEncoder>();
  UniquePointer<AmdVideoUvdEncEncoder> session = UniquePointer<AmdVideoUvdEncEncoder>::make(allocator_, allocator_, target(), config);
  if (!session || !session->prepare()) return UniquePointer<IVideoEncoder>();
  UniquePointer<Session> counted = UniquePointer<Session>::make(allocator_, util::move(session), &open_sessions_);
  if (!counted) [[unlikely]] return UniquePointer<IVideoEncoder>();
  return UniquePointer<IVideoEncoder>(util::move(counted));
}

}  // namespace hardware::amd_video
