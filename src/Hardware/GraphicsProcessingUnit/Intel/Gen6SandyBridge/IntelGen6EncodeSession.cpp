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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6EncodeSession.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoDecode.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::intel_gen6 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kMaxPixels = mfx::kMaxWidthMbs * 16u;   // 2048 (section 1)
constexpr uint64_t kPage = 4096;
constexpr uint64_t kMaxMbBytes = 400;                      // A.3.1: MaxMbBits 3200 (8-bit 4:2:0)
constexpr uint64_t kHeaderRoom = 64u * 1024u;
constexpr uint32_t kFrameNumModulo = 16;                   // log2_max_frame_num 4 (IntelGen6EncodeSyntax)

constexpr uint64_t page_round_up(uint64_t v) { return (v + kPage - 1u) & ~(kPage - 1u); }

uint32_t load32(ConstByteView v, uint64_t at) {
  return uint32_t{v[at]} | uint32_t{v[at + 1]} << 8 | uint32_t{v[at + 2]} << 16 | uint32_t{v[at + 3]} << 24;
}

}  // namespace

Gen6AvcEncoderOptions avc_encoder_options(const EncoderConfig& config) {
  Gen6AvcEncoderOptions o;
  const uint32_t q = config.quality < 1u ? 1u : config.quality > 100u ? 100u : config.quality;
  const uint32_t drop = (q * 45u + 50u) / 100u;
  const uint32_t qp = 51u - drop;
  o.rate.mode = AvcRateMode::Cqp;
  o.rate.qp = qp < 6u ? 6u : qp;
  o.rate.min_qp = 0;
  o.rate.max_qp = 51;
  o.keyframe_interval = config.keyframe_interval == 0 ? 1u : config.keyframe_interval;
  return o;
}

bool avc_encoder_options_valid(const Gen6AvcEncoderOptions& o) {
  const bool offsets = o.slice_alpha_c0_offset_div2 >= -6 && o.slice_alpha_c0_offset_div2 <= 6 && o.slice_beta_offset_div2 >= -6 &&
                       o.slice_beta_offset_div2 <= 6;
  return offsets && o.disable_deblocking_filter_idc <= 2u && o.rows_per_slice <= mfx::kMaxHeightMbs;
}

uint64_t avc_coded_buffer_bytes(uint32_t width_mbs, uint32_t height_mbs) {
  return page_round_up(kAvcCodedHeaderBytes + uint64_t{width_mbs} * height_mbs * kMaxMbBytes + kHeaderRoom);
}

IntelGen6AvcEncoder::IntelGen6AvcEncoder(allocators::IAllocator& allocator, IIntelGen6VideoEngine& engine, const EncoderConfig& config,
                                         const Gen6AvcEncoderOptions& options)
    : allocator_(allocator), engine_(engine), config_(config), options_(options), generation_(engine.generation()), sps_(allocator),
      pps_(allocator), scratch_(allocator), parameter_sets_(allocator), slice_headers_(allocator), header_offsets_(allocator),
      header_bits_(allocator), inserts_(allocator), slices_(allocator), luma_(allocator), chroma_row_(allocator), i420_(allocator),
      packet_(allocator) {}

IntelGen6AvcEncoder::~IntelGen6AvcEncoder() { release_buffers(); }

void IntelGen6AvcEncoder::release_buffers() {
  Gen6VideoBuffer* all[] = {&source_,    &reconstructed_, &intra_row_,  &deblocking_row_, &bsd_row_,   &mb_status_,
                            &stream_out_, &direct_mv_,    &vme_output_, &coded_buffer_,   &pak_batch_, &slice_batch_};
  for (Gen6VideoBuffer* b : all) engine_.release(b);
}

bool IntelGen6AvcEncoder::prepare() {
  prepared_ = false;
  if (config_.codec != VideoCodec::H264 || config_.width > kMaxPixels || config_.height > kMaxPixels || config_.fps_numerator == 0 ||
      config_.fps_denominator == 0 || !avc_encoder_options_valid(options_) || !engine_.usable()) [[unlikely]] {
    return false;
  }
  stream_.width = config_.width;
  stream_.height = config_.height;
  stream_.fps_numerator = config_.fps_numerator;
  stream_.fps_denominator = config_.fps_denominator;
  stream_.cabac = options_.cabac;
  stream_.bitrate = options_.rate.mode == AvcRateMode::Cqp ? 0u : options_.rate.bitrate;
  if (!avc_stream_config_valid(stream_) || !avc_level_for(stream_)) [[unlikely]] return false;
  AvcRateConfig rate = options_.rate;
  rate.fps_numerator = config_.fps_numerator;
  rate.fps_denominator = config_.fps_denominator;
  if (!avc_rate_start(rate, &rate_)) [[unlikely]] return false;
  if (options_.keyframe_interval == 0) options_.keyframe_interval = 1;

  picture_ = AvcEncodePicture();
  picture_.width_mbs = stream_.width_mbs();
  picture_.height_mbs = stream_.height_mbs();
  picture_.cabac = options_.cabac;
  if (!avc_encode_picture_valid(picture_) || !mfx_encode_sizes(picture_.width_mbs, picture_.height_mbs, &sizes_) ||
      !mfx_surface_layout(picture_.width_mbs * 16u, picture_.height_mbs * 16u, &layout_)) [[unlikely]] {
    return false;
  }
  // The parameter sets: raw for the insert objects, escaped for parameter_sets().
  parameter_sets_.clear();
  if (!avc_write_sps(stream_, &sps_) || !avc_write_pps(stream_, &pps_)) [[unlikely]] return false;
  const AvcHeaderNal* const sets[] = {&sps_, &pps_};
  for (const AvcHeaderNal* nal : sets) {
    const ConstByteView bytes = nal->bytes.view().first((nal->bits + 7u) / 8u);
    if (!parameter_sets_.append(bytes.first(4)) || !avc_escape(bytes.subview(4), &parameter_sets_)) [[unlikely]] return false;
  }
  if (!allocate_buffers()) [[unlikely]] {
    release_buffers();
    return false;
  }
  frame_num_ = idr_pic_id_ = since_idr_ = 0;
  force_idr_ = true;
  prepared_ = true;
  return true;
}

bool IntelGen6AvcEncoder::allocate_buffers() {
  const uint32_t w = picture_.width_mbs, h = picture_.height_mbs;
  auto make = [&](uint64_t bytes, Gen6VideoBuffer* buffer) { return engine_.allocate(bytes, buffer) == MemStatus::Ok; };
  // The stream-out buffer's size is not given by the document; it gets one record of the macroblock status size per macroblock.
  if (!make(layout_.bytes, &source_) || !make(layout_.bytes, &reconstructed_) || !make(sizes_.intra_row_store, &intra_row_) ||
      !make(sizes_.deblocking_row_store, &deblocking_row_) || !make(sizes_.bsd_row_store, &bsd_row_) ||
      !make(sizes_.mb_status, &mb_status_) || !make(sizes_.mb_status, &stream_out_) ||
      !make(2u * direct_field_bytes(), &direct_mv_) || !make(sizes_.vme_output_intra, &vme_output_) ||
      !make(avc_coded_buffer_bytes(w, h), &coded_buffer_)) [[unlikely]] {
    return false;
  }
  if (!avc_coded_layout(coded_buffer_.gpu, coded_buffer_.size(), &coded_)) [[unlikely]] return false;
  const uint64_t luma = uint64_t{w} * 16u * h * 16u;
  luma_.clear();
  chroma_row_.clear();
  return luma_.put_zeros(luma) && chroma_row_.put_zeros(uint64_t{w} * 16u) &&
         i420_.allocate({config_.width, config_.height, PixelFormat::I420});
}

uint64_t IntelGen6AvcEncoder::direct_field_bytes() const {
  // The bottom field's half starts 64-byte aligned (5.2: the direct-mode buffers are 64-byte aligned).
  return (uint64_t{sizes_.direct_mv_per_field} + 63u) & ~uint64_t{63};
}

bool IntelGen6AvcEncoder::upload(const VideoFrame& in) {
  const uint32_t width = config_.width, height = config_.height;
  const uint32_t pw = picture_.width_mbs * 16u, ph = picture_.height_mbs * 16u;
  const intel_mem::Swizzle swizzle = engine_.y_swizzle();
  ByteView surface = source_.view();
  ByteView luma = luma_.writable_view();
  const uint32_t cw = (width + 1u) / 2u, ch = (height + 1u) / 2u;
  ConstByteView planes[3];
  for (uint32_t p = 0; p < 3; ++p) {
    const uint32_t rows = p == 0 ? height : ch;
    const uint32_t cols = p == 0 ? width : cw;
    if (in.plane[p] == nullptr || in.stride[p] < cols) [[unlikely]] return false;
    planes[p] = ConstByteView(in.plane[p], uint64_t{in.stride[p]} * (rows - 1u) + cols);
  }
  // Luma: each padded row from the source row (the last one repeated), its last sample repeated to the macroblock edge.
  for (uint32_t y = 0; y < ph; ++y) {
    const uint32_t sy = y < height ? y : height - 1u;
    ByteView row = luma.subview(uint64_t{y} * pw, pw);
    if (!row.first(width).copy_from(planes[0].subview(uint64_t{sy} * in.stride[0], width))) [[unlikely]] return false;
    row.subview(width).fill(row[width - 1u]);
    if (!write_y_tiled(surface, layout_.pitch, swizzle, 0, y, row)) [[unlikely]] return false;
  }
  // Chroma: U and V interleaved (NV12), padded the same way.
  ByteView pairs = chroma_row_.writable_view();
  for (uint32_t y = 0; y < ph / 2u; ++y) {
    const uint32_t sy = y < ch ? y : ch - 1u;
    const ConstByteView u = planes[1].subview(uint64_t{sy} * in.stride[1], cw);
    const ConstByteView v = planes[2].subview(uint64_t{sy} * in.stride[2], cw);
    for (uint32_t x = 0; x < pw / 2u; ++x) {
      const uint32_t sx = x < cw ? x : cw - 1u;
      pairs[2u * x] = u[sx];
      pairs[2u * x + 1u] = v[sx];
    }
    if (!write_y_tiled(surface, layout_.pitch, swizzle, 0, layout_.luma_rows + y, pairs)) [[unlikely]] return false;
  }
  // The macroblock records (5.1) into the VME output buffer.
  AvcLumaPlane plane;
  plane.samples = luma_.view();
  plane.pitch = pw;
  plane.width_mbs = picture_.width_mbs;
  plane.height_mbs = picture_.height_mbs;
  const uint32_t rows = options_.rows_per_slice == 0 ? picture_.height_mbs : options_.rows_per_slice;
  return avc_intra_records(plane, rows, vme_output_.view());
}

bool IntelGen6AvcEncoder::build_slices(bool idr, uint32_t qp) {
  const uint32_t w = picture_.width_mbs, h = picture_.height_mbs;
  const uint32_t rows = options_.rows_per_slice == 0 || options_.rows_per_slice > h ? h : options_.rows_per_slice;
  const uint32_t count = (h + rows - 1u) / rows;
  slice_headers_.clear();
  header_offsets_.clear();
  header_bits_.clear();
  inserts_.clear();
  slices_.clear();
  if (!inserts_.reserve(uint64_t{count} + 2u) || !slices_.reserve(count)) [[unlikely]] return false;
  // The slice headers first (their bytes all in one buffer, which no longer moves once the inserts point into it).
  for (uint32_t s = 0; s < count; ++s) {
    AvcSliceHeaderInfo info;
    info.idr = idr;
    info.idr_pic_id = idr_pic_id_;
    info.frame_num = frame_num_;
    info.first_mb = s * rows * w;
    info.qp = qp;
    info.disable_deblocking_filter_idc = options_.disable_deblocking_filter_idc;
    info.slice_alpha_c0_offset_div2 = options_.slice_alpha_c0_offset_div2;
    info.slice_beta_offset_div2 = options_.slice_beta_offset_div2;
    if (!avc_write_slice_header(stream_, info, &scratch_)) [[unlikely]] return false;
    if (!header_offsets_.push_back(slice_headers_.size()) || !header_bits_.push_back(scratch_.bits) ||
        !slice_headers_.append(scratch_.bytes.view())) [[unlikely]] {
      return false;
    }
  }
  for (uint32_t s = 0; s < count; ++s) {
    const uint64_t first_insert = inserts_.count();
    if (s == 0 && idr) {
      if (!inserts_.push_back(sps_.insert(false)) || !inserts_.push_back(pps_.insert(false))) [[unlikely]] return false;
    }
    const uint64_t start = header_offsets_[s];
    const uint64_t end = s + 1u < count ? header_offsets_[s + 1u] : slice_headers_.size();
    AvcInsert header = scratch_.insert(true);
    header.data = slice_headers_.view().subview(start, end - start);
    header.bits = header_bits_[s];
    if (!inserts_.push_back(header)) [[unlikely]] return false;
    AvcPakSlice slice;
    slice.state.type = AvcSliceType::I;
    slice.state.first_mb = s * rows * w;
    const uint32_t slice_rows = (s + 1u) * rows <= h ? rows : h - s * rows;
    slice.state.mb_count = slice_rows * w;
    slice.state.qp = qp;
    slice.state.disable_deblocking_filter_idc = options_.disable_deblocking_filter_idc;
    slice.state.slice_alpha_c0_offset_div2 = options_.slice_alpha_c0_offset_div2;
    slice.state.slice_beta_offset_div2 = options_.slice_beta_offset_div2;
    // Every slice names the start of the PAK-BSE buffer: the PAK appends the slices of a picture one after the other (status file).
    slice.state.bitstream_offset = 0;
    slice.headers = ArrayView<const AvcInsert>(inserts_.view()).subview(first_insert, inserts_.count() - first_insert);
    if (!slices_.push_back(slice)) [[unlikely]] return false;
  }
  slice_count_ = count;
  return true;
}

bool IntelGen6AvcEncoder::run_once(bool idr, uint32_t qp, AvcEncodeStatus* status) {
  failure_ = Gen6AvcEncodeFailure::Slices;
  if (!build_slices(idr, qp)) [[unlikely]] return false;
  failure_ = Gen6AvcEncodeFailure::SliceBatch;
  // The second-level batch (5.3), grown as needed.
  const uint64_t slice_dwords = avc_slice_batch_dwords(picture_, slices_.view());
  if (slice_dwords > 0x3FFFFFFFull) [[unlikely]] return false;
  if (!slice_batch_.valid() || slice_batch_.size() < slice_dwords * 4u) {
    if (engine_.allocate(slice_dwords * 4u, &slice_batch_) != MemStatus::Ok) [[unlikely]] return false;
  }
  uint32_t slice_used = 0;
  if (build_avc_slice_batch(picture_, slices_.view(), vme_output_.view(), coded_.status, slice_batch_.view().cast<uint32_t>(),
                            &slice_used) != MemStatus::Ok) [[unlikely]] {
    return false;
  }
  // The first-level batch (5.2).
  failure_ = Gen6AvcEncodeFailure::PakBatch;
  AvcPakJob job;
  job.picture = picture_;
  AvcPakTarget& t = job.target;
  const uint32_t pw = picture_.width_mbs * 16u, ph = picture_.height_mbs * 16u;
  t.reconstructed = MfxSurface{reconstructed_.gpu, pw, ph, layout_.pitch, layout_.luma_rows};
  t.source = MfxSurface{source_.gpu, pw, ph, layout_.pitch, layout_.luma_rows};
  t.stream_out = stream_out_.gpu;
  t.intra_row_store = intra_row_.gpu;
  t.deblocking_row_store = deblocking_row_.gpu;
  t.bsd_row_store = bsd_row_.gpu;
  t.mb_status = mb_status_.gpu;
  t.vme_output = vme_output_.gpu;
  t.coded = coded_;
  // Only the current picture's direct-mode buffer (the last two entries): an intra picture has no references.
  t.direct.mv[2u * mfx::kFrameStores] = direct_mv_.gpu;
  t.direct.mv[2u * mfx::kFrameStores + 1u] = direct_mv_.gpu + direct_field_bytes();
  job.slice_batch = slice_batch_.gpu;
  if (!pak_batch_.valid() && engine_.allocate(kPage, &pak_batch_) != MemStatus::Ok) [[unlikely]] return false;
  uint32_t dwords = 0;
  if (build_avc_pak_batch(job, pak_batch_.view().cast<uint32_t>(), &dwords) != MemStatus::Ok) [[unlikely]] return false;
  // The status block starts out zero, so a batch that never reached the reads is seen as an empty frame.
  ByteView header = coded_buffer_.view().first(kAvcCodedHeaderBytes);
  header.fill(0);
  ++encodes_;
  failure_ = Gen6AvcEncodeFailure::Run;
  if (engine_.run(pak_batch_, dwords) != MemStatus::Ok) [[unlikely]] return false;
  failure_ = Gen6AvcEncodeFailure::Status;
  if (!avc_parse_status(coded_buffer_.view().first(kAvcStatusBytes), status)) [[unlikely]] return false;
  // A frame of no bytes, one beyond the buffer, or one smaller than its last slice: the engine did not encode it.
  if (status->frame_bytes == 0 || status->frame_bytes > coded_.capacity || status->slice_bytes > status->frame_bytes) [[unlikely]] {
    return false;
  }
  failure_ = Gen6AvcEncodeFailure::None;
  return true;
}

bool IntelGen6AvcEncoder::encode_picture(const VideoFrame& i420, int64_t pts_us) {
  if (!upload(i420)) [[unlikely]] {
    failure_ = Gen6AvcEncodeFailure::Upload;
    return false;
  }
  const bool idr = force_idr_ || since_idr_ % options_.keyframe_interval == 0;
  if (idr) {
    frame_num_ = 0;
    since_idr_ = 0;
  }
  AvcEncodeStatus status;
  for (;;) {
    const uint32_t qp = rate_.qp;
    if (!run_once(idr, qp, &status)) [[unlikely]] return false;
    last_qp_ = qp;
    const AvcRateVerdict verdict = avc_rate_update(&rate_, uint64_t{status.frame_bytes} * 8u, status.suggested_qp_change());
    if (verdict != AvcRateVerdict::Reencode) break;
    ++reencodes_;
  }
  // The access unit: the bytes the PAK wrote from the start of the PAK-BSE buffer, which begin with a start code.
  failure_ = Gen6AvcEncodeFailure::Bitstream;
  const ConstByteView coded = coded_buffer_.view().subview(kAvcCodedHeaderBytes, status.frame_bytes);
  if (coded.size() < 5 || load32(coded, 0) != 0x01000000u) [[unlikely]] return false;
  packet_.clear();
  if (!packet_.append(coded)) [[unlikely]] return false;
  failure_ = Gen6AvcEncodeFailure::None;
  packet_ready_ = true;
  packet_pts_ = pts_us;
  packet_key_ = idr;
  if (idr) idr_pic_id_ = (idr_pic_id_ + 1u) & 0xFFFFu;
  frame_num_ = (frame_num_ + 1u) % kFrameNumModulo;   // every picture is a reference picture (nal_ref_idc 3)
  ++since_idr_;
  force_idr_ = false;
  return true;
}

SubmitResult IntelGen6AvcEncoder::submit(const VideoFrame& frame) {
  if (packet_ready_) return SubmitResult::Full;
  auto refuse = [&](Gen6AvcEncodeFailure why) {
    failure_ = why;
    ++stats_.errors;
    return SubmitResult::Invalid;
  };
  if (!prepared_) [[unlikely]] return refuse(Gen6AvcEncodeFailure::NotPrepared);
  if (frame.format.width != config_.width || frame.format.height != config_.height) [[unlikely]] {
    return refuse(Gen6AvcEncodeFailure::BadFrame);
  }
  if (engine_.generation() != generation_ || !engine_.usable()) [[unlikely]] return refuse(Gen6AvcEncodeFailure::EngineGone);
  if (!convert_frame(frame, i420_)) [[unlikely]] return refuse(Gen6AvcEncodeFailure::BadFrame);
  ++stats_.frames;
  if (!encode_picture(i420_.frame(frame.pts_us), frame.pts_us)) [[unlikely]] {
    // The picture is lost; the next one starts the stream again (an IDR picture), and the rate control forgets the attempt.
    ++stats_.errors;
    force_idr_ = true;
    rate_.attempt = 0;
    return SubmitResult::Invalid;
  }
  ++stats_.packets;
  stats_.bytes += packet_.size();
  return SubmitResult::Accepted;
}

bool IntelGen6AvcEncoder::receive(VideoPacket* packet) {
  if (!packet_ready_) return false;
  packet->data = packet_.view();
  packet->pts_us = packet_pts_;
  packet->keyframe = packet_key_;
  packet_ready_ = false;
  return true;
}

}  // namespace hardware::intel_gen6
