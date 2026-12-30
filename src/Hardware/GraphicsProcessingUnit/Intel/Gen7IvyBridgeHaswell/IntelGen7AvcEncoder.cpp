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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7AvcEncoder.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::intel_gen7 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1u) & ~(a - 1u); }

// Full range to limited range (BT.601): Y 0..255 -> 16..235, Cb / Cr 0..255 -> 16..240, rounded.
struct RangeTables {
  uint8_t luma[256], chroma[256];
};
constexpr RangeTables make_range_tables() {
  RangeTables t{};
  for (uint32_t i = 0; i < 256; ++i) {
    t.luma[i] = static_cast<uint8_t>(16u + (i * 219u + 127u) / 255u);
    t.chroma[i] = static_cast<uint8_t>(16u + (i * 224u + 127u) / 255u);
  }
  return t;
}
constexpr RangeTables kRange = make_range_tables();

// A plane `width` x `height` (stride `stride`) into `out` (`out_width` x `out_height`, tight), the last column and row repeated,
// through `table` (or copied when it is null).
void pad_plane(ConstByteView in, uint32_t stride, uint32_t width, uint32_t height, ByteView out, uint32_t out_width, uint32_t out_height,
               const uint8_t* table) {
  for (uint32_t y = 0; y < out_height; ++y) {
    const uint32_t sy = y < height ? y : height - 1u;
    const ConstByteView row = in.subview(uint64_t(sy) * stride, width);
    ByteView dst = out.subview(uint64_t(y) * out_width, out_width);
    if (table != nullptr) {
      for (uint32_t x = 0; x < width; ++x) dst[x] = table[row[x]];
    } else {
      dst.first(width).copy_from(row);
    }
    const uint8_t edge = dst[width - 1u];
    dst.subview(width, out_width - width).fill(edge);
  }
}

}  // namespace

IntelGen7AvcEncoder::IntelGen7AvcEncoder(allocators::IAllocator& allocator, const SharedPointer<IntelGen7VideoEngine>& engine,
                                         const EncoderConfig& config)
    : allocator_(allocator),
      owner_(engine),
      engine_(*engine),
      config_(config),
      kernels_(allocator),
      converted_(allocator),
      planes_(allocator),
      headers_(allocator),
      macroblocks_(allocator),
      packet_(allocator) {}

IntelGen7AvcEncoder::~IntelGen7AvcEncoder() { release_buffers(); }

bool IntelGen7AvcEncoder::prepare() {
  last_failure_ = Gen7VideoFailure::Refused;
  const EncoderConfig& c = config_;
  if (c.codec != VideoCodec::H264) [[unlikely]] return false;
  if (c.input != PixelFormat::Bgra8888 && c.input != PixelFormat::I420 && c.input != PixelFormat::Nv12 && c.input != PixelFormat::P010) [[unlikely]]
    return false;
  if (c.width < avc_encoder::kMinDimension || c.height < avc_encoder::kMinDimension || c.width > mfx::kMaxDimension || (c.width & 1u) != 0 ||
      (c.height & 1u) != 0) [[unlikely]]
    return false;
  width_mbs_ = (c.width + 15u) / 16u;
  height_mbs_ = (c.height + 15u) / 16u;
  if (height_mbs_ > avc_encoder::kMaxRows) [[unlikely]] return false;
  if (!engine_.usable()) [[unlikely]] {
    last_failure_ = Gen7VideoFailure::NotReady;
    return false;
  }
  qp_ = avc_encoder_qp(c.quality);

  AvcEncodeSequence& s = sequence_;
  s = AvcEncodeSequence{};
  s.width = c.width;
  s.height = c.height;
  s.profile_idc = avc_encoder::kProfileIdc;
  s.level_idc = avc_encoder_level(width_mbs_ * height_mbs_);
  s.log2_max_frame_num = avc_encoder::kLog2MaxFrameNum;
  s.log2_max_poc_lsb = avc_encoder::kLog2MaxPocLsb;
  s.max_num_ref_frames = 1;
  s.num_ref_idx_default_l0 = 1;
  s.num_ref_idx_default_l1 = 1;
  s.pic_init_qp = 26;
  s.deblocking_filter_control_present = true;
  if (!avc_sequence_ok(s) || !gen7_nv12_layout(width_mbs_ * 16u, height_mbs_ * 16u, &layout_)) [[unlikely]] return false;

  if (!kernels_.build(engine_.variant())) [[unlikely]] {
    last_failure_ = Gen7VideoFailure::OutOfMemory;
    return false;
  }
  const uint64_t mbs = uint64_t{width_mbs_} * height_mbs_;
  const uint64_t luma = mbs * 256u;
  if (!converted_.allocate({c.width, c.height, PixelFormat::I420}) || !planes_.put_zeros(luma + luma / 2u) ||
      !headers_.reserve_more(avc_encoder::kHeaderBytes) || !macroblocks_.reserve(mbs) || !packet_.reserve_more(64u << 10)) [[unlikely]] {
    last_failure_ = Gen7VideoFailure::OutOfMemory;
    return false;
  }
  if (!allocate_buffers()) [[unlikely]] {
    const Gen7VideoFailure f = last_failure_;
    release_buffers();
    last_failure_ = f;
    return false;
  }
  prepared_ = true;
  last_failure_ = Gen7VideoFailure::None;
  return true;
}

// Section 7's encoder buffers (sizes of the Haswell driver: intra row W x 64, macroblock status W x H x 16, deblocking row W x 256,
// BSD/MPC row W x 128, direct MV 68 x W x H, the slice batch 64 x W x H + 4096 and each slice's headers and tail), the VME's, the
// batches and the coded buffer (the raw picture and kCodedSlackBytes: a picture the engine cannot fit is step 5's case).
bool IntelGen7AvcEncoder::allocate_buffers() {
  const uint64_t w = width_mbs_, mbs = uint64_t{width_mbs_} * height_mbs_;
  VmePicture p;
  p.width_mbs = width_mbs_;
  p.height_mbs = height_mbs_;
  p.inter = true;
  coded_bytes_ = align_up(mbs * 384u + avc_encoder::kCodedSlackBytes, 4096);
  const uint64_t slice_batch = 64u * mbs + 4096u + mfc::kAvcSliceBatchReserve;
  Gen7VideoFailure f = Gen7VideoFailure::None;
  const bool ok = engine_.allocate(source_, layout_.bytes, &f) && engine_.allocate(recon_[0], layout_.bytes, &f) &&
                  engine_.allocate(recon_[1], layout_.bytes, &f) && engine_.allocate(direct_mv_[0], 68u * mbs, &f) &&
                  engine_.allocate(direct_mv_[1], 68u * mbs, &f) && engine_.allocate(intra_row_, 64u * w, &f) &&
                  engine_.allocate(deblocking_row_, 256u * w, &f) && engine_.allocate(bsd_mpc_, 128u * w, &f) &&
                  engine_.allocate(mb_status_, 16u * mbs, &f) && engine_.allocate(vme_output_, vme_output_bytes(p), &f) &&
                  engine_.allocate(vme_state_, vme::kStateBytes, &f) && engine_.allocate(vme_kernels_, kernels_.binary().size(), &f) &&
                  engine_.allocate(vme_objects_, vme_object_bytes(p), &f) && engine_.allocate(vme_batch_, avc_encoder::kVmeBatchBytes, &f) &&
                  engine_.allocate(picture_batch_, avc_encoder::kPictureBatchBytes, &f) && engine_.allocate(slice_batch_, slice_batch, &f) &&
                  engine_.allocate(coded_, coded_bytes_, &f);
  if (!ok) [[unlikely]] {
    last_failure_ = f;
    return false;
  }
  vme_kernels_.view().first(kernels_.binary().size()).copy_from(kernels_.binary());
  vme_kernels_.memory.clean();
  if (!engine_.create_render_context(render_, &f)) [[unlikely]] {
    last_failure_ = f;
    return false;
  }
  return true;
}

void IntelGen7AvcEncoder::release_buffers() {
  Gen7VideoBuffer* all[] = {&source_,   &recon_[0],   &recon_[1],      &direct_mv_[0], &direct_mv_[1], &intra_row_,     &deblocking_row_,
                            &bsd_mpc_,  &mb_status_,  &vme_output_,    &vme_state_,    &vme_kernels_,  &vme_objects_,   &vme_batch_,
                            &picture_batch_, &slice_batch_, &coded_};
  for (Gen7VideoBuffer* b : all) engine_.release(*b);
  engine_.release_render_context(render_);
  prepared_ = false;
}

bool IntelGen7AvcEncoder::load_picture(const VideoFrame& frame) {
  if (!convert_frame(frame, converted_)) [[unlikely]] return false;
  // A YUV input that is already limited range is copied; everything else (RGB, full-range YUV) is mapped.
  const bool yuv = frame.format.pixel_format != PixelFormat::Bgra8888;
  const bool map = !(yuv && frame.limited_range);
  const uint32_t pw = width_mbs_ * 16u, ph = height_mbs_ * 16u;
  const uint64_t luma = uint64_t{pw} * ph;
  ByteView all = planes_.writable_view();
  ByteView y = all.first(luma), u = all.subview(luma, luma / 4u), v = all.subview(luma + luma / 4u, luma / 4u);
  const VideoFormat& f = converted_.format();
  pad_plane(converted_.plane(0), f.plane_stride(0), f.width, f.height, y, pw, ph, map ? kRange.luma : nullptr);
  pad_plane(converted_.plane(1), f.plane_stride(1), f.chroma_width(), f.chroma_height(), u, pw / 2u, ph / 2u, map ? kRange.chroma : nullptr);
  pad_plane(converted_.plane(2), f.plane_stride(2), f.chroma_width(), f.chroma_height(), v, pw / 2u, ph / 2u, map ? kRange.chroma : nullptr);
  if (!gen7_tile_nv12(source_.view(), layout_, engine_.swizzle(), y, pw, u, pw / 2u, v, pw / 2u, 0, 1)) [[unlikely]] return false;
  source_.memory.clean();
  return true;
}

// Step 1 on the render ring, then the records into PAK objects (QP set by pack()).
Gen7VideoFailure IntelGen7AvcEncoder::motion_estimation(bool inter) {
  VmeJob job;
  job.picture.width_mbs = width_mbs_;
  job.picture.height_mbs = height_mbs_;
  job.picture.inter = inter;
  job.picture.qp = qp_;
  job.source_layout_pitch = layout_.pitch;
  job.chroma_row = layout_.chroma_row;
  job.surface_rows = layout_.chroma_row + layout_.chroma_rows;
  job.width = layout_.width;
  job.height = layout_.height;
  job.source = source_.address;
  job.reference = inter ? recon_[current_ ^ 1u].address : 0u;
  job.output = vme_output_.address;
  job.state = vme_state_.address;
  job.kernels = vme_kernels_.address;
  job.kernels_bytes = static_cast<uint32_t>(kernels_.binary().size());
  job.kernel_offset[0] = kernels_.offset(VmeKernel::Intra);
  job.kernel_offset[1] = kernels_.offset(VmeKernel::Inter);
  job.objects = vme_objects_.address;
  job.tlb_scratch_ggtt = render_.tlb_scratch_ggtt;
  ArrayView<uint32_t> objects, batch;
  if (!vme_objects_.view().first(vme_object_bytes(job.picture)).try_cast<uint32_t>(&objects) ||
      !vme_batch_.view().first(avc_encoder::kVmeBatchBytes).try_cast<uint32_t>(&batch)) [[unlikely]]
    return Gen7VideoFailure::Refused;
  IntelMemCommandWriter w{batch};
  const MemStatus s = build_vme_batch(engine_.variant(), job, vme_state_.view().first(vme::kStateBytes), objects, w);
  if (s != MemStatus::Ok) [[unlikely]] return Gen7VideoFailure::Refused;
  vme_state_.memory.clean();
  vme_objects_.memory.clean();
  ++render_jobs_;
  const Gen7VideoFailure f = engine_.run_render(vme_batch_, render_, render_hang_);
  if (f != Gen7VideoFailure::None) [[unlikely]] return f;
  vme_output_.memory.invalidate();
  const ConstByteView records = vme_output_.view().first(vme_output_bytes(job.picture));
  macroblocks_.clear();
  for (uint32_t y = 0; y < height_mbs_; ++y)
    for (uint32_t x = 0; x < width_mbs_; ++x) {
      const Optional<AvcPakMacroblock> mb = vme_macroblock(engine_.variant(), job.picture, records, x, y);
      if (!mb.has_value()) [[unlikely]] return Gen7VideoFailure::Refused;
      if (!macroblocks_.push_back(mb.value())) [[unlikely]] return Gen7VideoFailure::OutOfMemory;
    }
  return Gen7VideoFailure::None;
}

// Steps 2 to 4 with `qp` (step 5: `non_first_pass`).
Gen7VideoFailure IntelGen7AvcEncoder::pack(bool idr, uint32_t qp, bool non_first_pass, MfcCodedStatus* coded, uint32_t* size) {
  for (AvcPakMacroblock& mb : macroblocks_) mb.qp = qp;
  // The packed headers: SPS and PPS before a keyframe, then the slice header.
  AvcEncodeSliceHeader h;
  h.idr = idr;
  h.reference = true;
  h.type = idr ? AvcEncodeSliceType::I : AvcEncodeSliceType::P;
  h.frame_num = frame_num_ & ((1u << avc_encoder::kLog2MaxFrameNum) - 1u);
  h.idr_pic_id = idr_id_ & 0xFFFFu;
  h.poc_lsb = (2u * group_position_) & ((1u << avc_encoder::kLog2MaxPocLsb) - 1u);
  h.num_ref_idx_l0 = 1;
  h.num_ref_idx_l1 = 1;
  h.slice_qp = static_cast<int32_t>(qp);
  headers_.clear();
  if (!headers_.put_zeros(avc_encoder::kHeaderBytes)) [[unlikely]] return Gen7VideoFailure::OutOfMemory;
  ByteView room = headers_.writable_view();
  AvcPackedHeader sps, pps, slice;
  const uint32_t kMax = kAvcPackedHeaderMaxBytes;
  if ((idr && (!avc_write_sps(sequence_, room.first(kMax), &sps) || !avc_write_pps(sequence_, room.subview(kMax, kMax), &pps))) ||
      !avc_write_slice_header(sequence_, h, room.subview(2u * kMax, kMax), &slice)) [[unlikely]]
    return Gen7VideoFailure::Refused;
  MfcInsert inserts[3];
  uint32_t count = 0;
  if (idr) {
    inserts[count++] = MfcInsert{room.first(sps.bytes), sps.bits, kAvcNalPrefixBytes, true, false, false};
    inserts[count++] = MfcInsert{room.subview(kMax, pps.bytes), pps.bits, kAvcNalPrefixBytes, true, false, false};
  }
  inserts[count++] = MfcInsert{room.subview(2u * kMax, slice.bytes), slice.bits, kAvcNalPrefixBytes, true, true, false};

  AvcEncodeSlice s;
  s.type = idr ? 2u : 0u;
  s.first_mb = 0;
  s.mb_count = width_mbs_ * height_mbs_;
  s.num_ref_idx_l0 = idr ? 0u : 1u;
  s.qp = qp;
  s.headers = ArrayView<const MfcInsert>(inserts, count);
  s.macroblocks = macroblocks_.view();

  AvcEncodeJob job;
  job.form = engine_.form();
  job.picture.width_mbs = width_mbs_;
  job.picture.height_mbs = height_mbs_;
  job.picture.non_first_pass = non_first_pass;
  job.source = gen7_nv12_surface(layout_, source_.address);
  job.buffers.reconstructed = recon_[current_].address;
  job.buffers.source = source_.address;
  job.buffers.intra_row = intra_row_.address;
  job.buffers.deblocking_row = deblocking_row_.address;
  job.buffers.mb_status = mb_status_.address;
  job.bsd_mpc_row = bsd_mpc_.address;
  job.pak_start = coded_.address;
  job.pak_end = static_cast<uint32_t>(coded_.address + coded_bytes_);
  job.direct.current_top = direct_mv_[current_].address;
  job.direct.current_poc_top = job.direct.current_poc_bottom = static_cast<int32_t>(h.poc_lsb);
  for (uint32_t l = 0; l < 2; ++l)
    for (uint8_t& e : job.ref_list[l]) e = mfx::kRefIdxUnused;
  if (!idr) {
    const uint32_t ref = current_ ^ 1u;
    job.buffers.reference[0] = recon_[ref].address;
    job.mv_object = vme_output_.address;
    AvcFrameStore& fs = job.direct.slots[0];
    fs.used = true;
    fs.direct_mv_top = direct_mv_[ref].address;
    fs.poc_top = fs.poc_bottom = static_cast<int32_t>((2u * (group_position_ - 1u)) & ((1u << avc_encoder::kLog2MaxPocLsb) - 1u));
    AvcRefPicture r;
    r.slot = 0;
    if (!avc_ref_idx_entry(r, &job.ref_list[0][0])) [[unlikely]] return Gen7VideoFailure::Refused;
  }
  job.slice_batch = slice_batch_.address;
  job.slices = ArrayView<const AvcEncodeSlice>(&s, 1);

  ArrayView<uint32_t> picture_words, slice_words;
  if (!picture_batch_.view().first(avc_encoder::kPictureBatchBytes).try_cast<uint32_t>(&picture_words) ||
      !slice_batch_.view().first(slice_batch_.view().size() & ~uint64_t{3}).try_cast<uint32_t>(&slice_words)) [[unlikely]]
    return Gen7VideoFailure::Refused;
  IntelMemCommandWriter pw{picture_words}, sw{slice_words};
  const MemStatus st = build_avc_encode(pw, sw, job);
  if (st != MemStatus::Ok) [[unlikely]] return Gen7VideoFailure::Refused;
  slice_batch_.memory.clean();
  const Gen7VideoFailure f = engine_.run(picture_batch_, video_hang_);
  if (f != Gen7VideoFailure::None) [[unlikely]] return f;
  coded_.memory.invalidate();
  *coded = mfc_coded_size(MfxCodec::Avc, coded_.view().first(coded_bytes_), size);
  return Gen7VideoFailure::None;
}

Gen7VideoFailure IntelGen7AvcEncoder::encode(bool idr, int64_t pts) {
  const Gen7VideoFailure me = motion_estimation(!idr);
  if (me != Gen7VideoFailure::None) [[unlikely]] return me;
  // Step 5: the same frame again with a higher QP while the coded picture does not fit.
  uint32_t qp = qp_;
  for (uint32_t pass = 0;; ++pass) {
    MfcCodedStatus coded = MfcCodedStatus::BadArgument;
    uint32_t size = 0;
    const Gen7VideoFailure f = pack(idr, qp, pass != 0, &coded, &size);
    if (f != Gen7VideoFailure::None) [[unlikely]] return f;
    if (coded == MfcCodedStatus::Ok) {
      packet_.clear();
      if (!packet_.append(coded_.view().first(size))) [[unlikely]] return Gen7VideoFailure::OutOfMemory;
      last_qp_ = qp;
      last_passes_ = pass + 1u;
      break;
    }
    if (coded != MfcCodedStatus::Overflow || qp >= avc_encoder::kMaxQp) [[unlikely]] return Gen7VideoFailure::JobFailed;
    qp = qp + avc_encoder::kQpStep > avc_encoder::kMaxQp ? avc_encoder::kMaxQp : qp + avc_encoder::kQpStep;
  }
  has_packet_ = true;
  packet_key_ = idr;
  packet_pts_ = pts;
  return Gen7VideoFailure::None;
}

SubmitResult IntelGen7AvcEncoder::submit(const VideoFrame& frame) {
  if (has_packet_) return SubmitResult::Full;
  const VideoFormat want{config_.width, config_.height, config_.input};
  if (!prepared_ || frame.format != want || !engine_.usable()) [[unlikely]] {
    ++stats_.errors;
    last_failure_ = prepared_ && frame.format == want ? Gen7VideoFailure::NotReady : Gen7VideoFailure::Refused;
    return SubmitResult::Invalid;
  }
  if (!load_picture(frame)) [[unlikely]] {
    ++stats_.errors;
    last_failure_ = Gen7VideoFailure::Refused;
    return SubmitResult::Invalid;
  }
  const uint32_t interval = config_.keyframe_interval == 0 ? 1u : config_.keyframe_interval;
  const bool idr = !have_reference_ || group_position_ >= interval || interval == 1u;
  if (idr) {
    group_position_ = 0;
    frame_num_ = 0;
  }
  const Gen7VideoFailure f = encode(idr, frame.pts_us);
  ++stats_.frames;
  if (f != Gen7VideoFailure::None) [[unlikely]] {
    ++stats_.errors;
    last_failure_ = f;
    have_reference_ = false;   // the next picture starts a new group
    return SubmitResult::Invalid;
  }
  if (idr) ++idr_id_;
  ++group_position_;
  ++frame_num_;
  ++encoded_;
  current_ ^= 1u;   // this picture's reconstruction is the next one's reference
  have_reference_ = true;
  last_failure_ = Gen7VideoFailure::None;
  return SubmitResult::Accepted;
}

bool IntelGen7AvcEncoder::receive(VideoPacket* packet) {
  if (!has_packet_) return false;
  packet->data = packet_.view();
  packet->pts_us = packet_pts_;
  packet->keyframe = packet_key_;
  has_packet_ = false;
  ++stats_.packets;
  stats_.bytes += packet_.size();
  return true;
}

}  // namespace hardware::intel_gen7
