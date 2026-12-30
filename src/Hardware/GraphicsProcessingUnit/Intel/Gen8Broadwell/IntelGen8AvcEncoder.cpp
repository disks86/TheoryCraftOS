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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8AvcEncoder.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"

namespace hardware::intel_gen8 {

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t round_page(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }
constexpr uint32_t kSkipStartAndNal = 5;   // start code and NAL header: the bytes the PAK's emulation insertion skips
// The slice's tail (intel-vaapi-driver's): zero bytes inserted as the last header with the end-of-slice flag; 40 bits behind the
// picture's last slice (2 dwords, 8 bits in the last), skipping 2 bytes of emulation.
constexpr uint8_t kTail[8] = {};
constexpr uint32_t kTailBits = 40, kTailSkip = 2;
// MFX_AVC_IMG_STATE's conformance limits and frame size reporting as intel-vaapi-driver sends them (status file).
constexpr uint16_t kInterMbMaxSize = 0xbb8, kIntraMbMaxSize = 0xee8;
constexpr uint16_t kFrameBitrateMaxDelta = 1;
// MFX_AVC_SLICE_STATE's rate control fields for a constant QP (intel-vaapi-driver's defaults; the counter is reset and not used).
constexpr uint8_t kRcStableTolerance = 4, kQpMaxModifier = 6, kGrowInit = 6, kGrowResistance = 4, kShrinkInit = 6, kShrinkResistance = 4;
constexpr uint8_t kCorrect[6] = {1, 1, 3, 3, 5, 5};
// A direct-MV buffer per reconstruction: 128 bytes per macroblock (as the decode side's).
constexpr uint64_t kDirectMvBytesPerMb = 128;

bool valid_input(PixelFormat format) { return format == PixelFormat::I420 || format == PixelFormat::Nv12 || format == PixelFormat::Bgra8888; }

}  // namespace

uint32_t gen8_avc_encode_qp(uint32_t quality) {
  const uint32_t q = quality < 1 ? 1u : quality > 100 ? 100u : quality;
  return 51 - ((q - 1) * 36 + 49) / 99;
}

uint32_t gen8_avc_encode_level(uint32_t width_mbs, uint32_t height_mbs) {
  struct Level {
    uint32_t idc;
    uint64_t max_fs;
  };
  constexpr Level kLevels[] = {{40, 8192}, {42, 8704}, {50, 22080}, {51, 36864}, {60, 139264}};
  const uint64_t mbs = uint64_t{width_mbs} * height_mbs;
  const uint64_t side = width_mbs > height_mbs ? width_mbs : height_mbs;
  for (const Level& l : kLevels)
    if (mbs <= l.max_fs && side * side <= 8 * l.max_fs) return l.idc;
  return 60;
}

IntelGen8AvcEncoder::IntelGen8AvcEncoder(allocators::IAllocator& allocator, const SharedPointer<Gen8VideoShared>& shared,
                                         const EncoderConfig& config)
    : allocator_(allocator),
      shared_(shared),
      config_(config),
      core_(allocator, shared),
      yuv_(allocator),
      source_(allocator),
      reference_(allocator),
      decisions_(allocator),
      motion_(allocator),
      macroblocks_(allocator),
      headers_(allocator),
      out_(allocator) {}

IntelGen8AvcEncoder::~IntelGen8AvcEncoder() {
  core_.detach();   // the surfaces (release_engine) and the context go before the members do
}

bool IntelGen8AvcEncoder::prepare() {
  if (prepared_) return true;
  if (config_.codec != VideoCodec::H264 || !valid_input(config_.input)) [[unlikely]] return false;
  if (config_.width < kMinSize || config_.height < kMinSize || config_.width > kGen8MfxMaxMbs * 16 || config_.height > kGen8MfxMaxMbs * 16)
    [[unlikely]]
    return false;
  width_mbs_ = (config_.width + 15) / 16;
  height_mbs_ = (config_.height + 15) / 16;
  if (!intel_mfx::nv12_tiled_layout(width_mbs_ * 16, height_mbs_ * 16, &layout_)) [[unlikely]] return false;
  const uint64_t mbs = uint64_t{width_mbs_} * height_mbs_;
  coded_bytes_ = round_page(mbs * 384 + kCodedSlack);
  qp_ = gen8_avc_encode_qp(config_.quality);
  stream_.width = config_.width;
  stream_.height = config_.height;
  stream_.level_idc = gen8_avc_encode_level(width_mbs_, height_mbs_);
  stream_.log2_max_frame_num = kLog2MaxFrameNum;
  stream_.chroma_qp_offset = 0;
  stream_.b_pictures = false;
  rate_ = RateControlConfig{};
  rate_.mode = RateControlMode::Cqp;
  rate_.flags = kRateControlMaxFrameSize;
  rate_.qp_intra = rate_.qp_p = rate_.qp_b = qp_;
  rate_.max_frame_bits = coded_bytes_ * 8;
  if (!rate_control_valid(rate_)) [[unlikely]] return false;
  const uint64_t samples = mbs * 256, coded_planes = samples + samples / 2;
  if (!yuv_.allocate({config_.width, config_.height, PixelFormat::I420}) || !source_.resize(coded_planes) || !reference_.resize(coded_planes) ||
      !decisions_.resize(mbs) || !motion_.resize(mbs) || !macroblocks_.resize(mbs)) [[unlikely]]
    return false;
  if (!core_.attach(*this)) [[unlikely]] return false;
  prepared_ = true;
  return true;
}

void IntelGen8AvcEncoder::release_engine() { release_buffers(); }

void IntelGen8AvcEncoder::release_buffers() {
  input_.release();
  for (Gen8GgttBuffer& b : recon_) b.release();
  for (Gen8GgttBuffer& b : direct_) b.release();
  mv_.release();
  coded_.release();
  slices_.release();
  intra_row_.release();
  deblocking_row_.release();
  bsd_mpc_row_.release();
  mpr_row_.release();
  mb_status_.release();
  buffers_open_ = false;
  need_idr_ = true;   // the reconstruction is gone
}

MemStatus IntelGen8AvcEncoder::open_buffers(IntelGen8Gt& gt) {
  if (buffers_open_) return MemStatus::Ok;
  const uint64_t mbs = uint64_t{width_mbs_} * height_mbs_;
  Gen8MfxScratch scratch;
  MemStatus s = gen8_mfx_scratch(Gen8MfxStandard::Avc, width_mbs_, height_mbs_, false, &scratch);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, input_, layout_.size);
  for (uint32_t i = 0; i < 2 && s == MemStatus::Ok; ++i) {
    s = core_.ensure_buffer(gt, recon_[i], layout_.size);
    if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, direct_[i], mbs * kDirectMvBytesPerMb);
  }
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, mv_, mbs * kMvBlockBytes);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, coded_, coded_bytes_);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, intra_row_, scratch.intra_row);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, deblocking_row_, scratch.deblocking_row);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, bsd_mpc_row_, scratch.bsd_mpc_row);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, mpr_row_, scratch.mpr_row);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, mb_status_, gen8_avc_mb_status_bytes(width_mbs_, height_mbs_));
  if (s != MemStatus::Ok) [[unlikely]] {
    release_buffers();
    return s;
  }
  buffers_open_ = true;
  return MemStatus::Ok;
}

Gen8AvcEncPlanes IntelGen8AvcEncoder::planes(List<uint8_t>& storage) const {
  const uint64_t samples = uint64_t{width_mbs_} * height_mbs_ * 256;
  const ConstByteView all = ArrayView<const uint8_t>(storage.view());
  Gen8AvcEncPlanes p;
  p.y = all.subview(0, samples);
  p.u = all.subview(samples, samples / 4);
  p.v = all.subview(samples + samples / 4, samples / 4);
  p.width_mbs = width_mbs_;
  p.height_mbs = height_mbs_;
  p.y_pitch = width_mbs_ * 16;
  p.c_pitch = width_mbs_ * 8;
  return p;
}

// The samples of a surface in `storage` (I420 at the coded size).
namespace {
bool read_surface(const Gen8GgttBuffer& surface, const intel_mfx::Nv12TiledLayout& layout, uint32_t width, uint32_t height, List<uint8_t>& storage) {
  const uint64_t samples = uint64_t{width} * height;
  const ByteView all = storage.view();
  if (all.size() < samples + samples / 2) [[unlikely]] return false;
  return intel_mfx::detile_nv12_to_planes(surface.view(), layout, width, height, all.subview(0, samples), width, all.subview(samples, samples / 4),
                                          width / 2, all.subview(samples + samples / 4, samples / 4), width / 2);
}
}  // namespace

MemStatus IntelGen8AvcEncoder::build_slice_batch(IntelGen8Gt& gt, const Picture& picture, const Gen8AvcPicture& p, uint32_t qp) {
  // The macroblocks' records and vectors at this QP.
  const ArrayView<uint32_t> mv = mv_.dwords();
  for (uint32_t row = 0; row < height_mbs_; ++row)
    for (uint32_t column = 0; column < width_mbs_; ++column) {
      const uint64_t index = uint64_t{row} * width_mbs_ + column;
      const uint64_t offset = index * kMvBlockBytes;
      if (!gen8_avc_pak_from_decision(decisions_[index], column, row, qp, static_cast<uint32_t>(offset),
                                      mv.subview(index * kGen8AvcMvBlockDwords, kGen8AvcMvBlockDwords), &macroblocks_[index])) [[unlikely]]
        return MemStatus::BadArgument;
    }
  mv_.clean();

  // The headers: the parameter sets of an IDR picture (with their emulation prevention bytes), then the slice header (without).
  headers_.clear();
  uint32_t sps_bits = 0, pps_bits = 0, slice_bits = 0;
  if (picture.idr && (!intel_enc::write_avc_sps(stream_, &headers_, &sps_bits) || !intel_enc::write_avc_pps(stream_, &headers_, &pps_bits)))
    [[unlikely]]
    return MemStatus::OutOfMemory;
  const uint64_t slice_at = headers_.size();
  intel_enc::AvcSliceHeader h;
  h.idr = picture.idr;
  h.p_slice = !picture.idr;
  h.frame_num = picture.frame_num;
  h.idr_pic_id = picture.idr_pic_id;
  h.qp = static_cast<int32_t>(qp);
  h.deblocking = true;
  if (!intel_enc::write_avc_slice_header(stream_, h, &headers_, &slice_bits)) [[unlikely]] return MemStatus::OutOfMemory;
  const ConstByteView bytes = headers_.view();
  Gen8PakInsert inserts[3];
  uint32_t count = 0;
  if (picture.idr) {
    const uint64_t sps_bytes = sps_bits / 8;
    inserts[count++] = Gen8PakInsert{bytes.subview(0, sps_bytes), sps_bits, 0, false, false, kSkipStartAndNal, false, false, false, false};
    inserts[count++] = Gen8PakInsert{bytes.subview(sps_bytes, pps_bits / 8), pps_bits, 0, false, false, kSkipStartAndNal, false, false, false, false};
  }
  inserts[count++] = Gen8PakInsert{bytes.subview(slice_at), slice_bits, 0, false, false, kSkipStartAndNal, true, true, false, false};

  Gen8AvcPakSlice slice;
  slice.slice.type = picture.idr ? Gen8AvcSliceType::I : Gen8AvcSliceType::P;
  slice.slice.num_ref_idx_l0 = picture.idr ? 0 : 1;
  slice.slice.qp = static_cast<uint8_t>(qp);
  slice.slice.disable_deblocking_filter_idc = 0;
  slice.slice.first_mb_in_slice = 0;
  for (auto& list : slice.slice.ref_list)
    for (uint8_t& entry : list) entry = kGen8AvcRefUnused;
  if (!picture.idr) slice.slice.ref_list[0][0] = gen8_avc_ref_entry(0, false, true, false);
  Gen8AvcSliceEncode& e = slice.encode;
  e.reset_rate_control_counter = true;
  e.rc_stable_tolerance = kRcStableTolerance;
  e.header_insertion = true;
  e.slice_data_insertion = true;
  e.tail_insertion = true;
  e.emulation_byte_insert = true;
  e.qp_max_negative = e.qp_max_positive = kQpMaxModifier;
  e.grow_init = kGrowInit;
  e.grow_resistance = kGrowResistance;
  e.shrink_init = kShrinkInit;
  e.shrink_resistance = kShrinkResistance;
  for (uint32_t i = 0; i < 6; ++i) e.correct[i] = kCorrect[i];
  slice.headers = ArrayView<const Gen8PakInsert>(inserts, count);
  slice.macroblocks = ArrayView<const Gen8AvcPakMacroblock>(macroblocks_.view());
  slice.tail = Gen8PakInsert{ConstByteView(kTail, sizeof(kTail)), kTailBits, 0, false, false, kTailSkip, false, true, true, false};

  const ArrayView<const Gen8AvcPakSlice> slices(&slice, 1);
  const uint64_t dwords = gen8_mfc_avc_slices_dwords(p, slices);
  if (dwords == 0) [[unlikely]] return MemStatus::BadArgument;
  MemStatus s = core_.ensure_buffer(gt, slices_, dwords * 4);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  intel_mem::IntelMemCommandWriter w(slices_.dwords());
  if ((s = gen8_mfc_avc_slices(w, p, slices)) != MemStatus::Ok) [[unlikely]] return s;
  slices_.clean();
  return MemStatus::Ok;
}

MemStatus IntelGen8AvcEncoder::run_pass(IntelGen8Gt& gt, const Picture& picture, uint32_t qp, bool first_pass, uint64_t* bytes) {
  Gen8AvcEncode e;
  Gen8AvcPicture& p = e.picture;
  p.width_mbs = width_mbs_;
  p.height_mbs = height_mbs_;
  p.structure = Gen8AvcStructure::Frame;
  p.chroma_format_idc = 1;
  p.cabac = false;
  p.reference = true;
  p.constrained_intra_pred = false;
  p.direct_8x8_inference = true;   // the SPS's direct_8x8_inference_flag
  p.transform_8x8 = false;
  p.frame_mbs_only = true;
  MemStatus s = build_slice_batch(gt, picture, p, qp);
  if (s != MemStatus::Ok) [[unlikely]] return s;

  Gen8AvcImgEncode& img = e.img;
  img.mv_unpacked = true;
  img.non_first_pass = !first_pass;
  img.inter_mb_max_size = kInterMbMaxSize;
  img.intra_mb_max_size = kIntraMbMaxSize;
  const uint64_t coded_kilobytes = coded_bytes_ / 1024;
  img.frame_bitrate_max = static_cast<uint16_t>(coded_kilobytes < (1u << 14) ? coded_kilobytes : (1u << 14) - 1);
  img.frame_bitrate_max_kilobytes = true;
  img.frame_bitrate_max_delta = kFrameBitrateMaxDelta;
  img.num_ref_frames = 1;
  img.active_refs_l0 = picture.idr ? 0 : 1;
  img.initial_qp = 26;   // pic_init_qp_minus26 = 0
  img.log2_max_frame_num_minus4 = static_cast<uint8_t>(kLog2MaxFrameNum - 4);
  img.pic_order_cnt_type = 2;
  img.deblocking_filter_control_present = true;
  img.frame_num = static_cast<uint16_t>(picture.frame_num);

  const uint32_t current = picture.idr ? 0u : reference_slot_ ^ 1u;
  e.input = Gen8MfxSurface{4, width_mbs_ * 16, height_mbs_ * 16, layout_.pitch, Gen8MfxSurfaceFormat::Planar420, true, layout_.chroma_offset_rows, 0};
  e.input_address = input_.ggtt();
  e.reconstructed_address = recon_[current].ggtt();
  e.deblocking = true;
  if (!picture.idr) e.references[0] = recon_[reference_slot_].ggtt();
  e.vme_output = Gen8MfxAddress{mv_.ggtt(), 0};
  e.vme_output_end = mv_.ggtt() + mv_.bytes();
  e.coded = Gen8MfxAddress{coded_.ggtt(), 0};
  e.coded_end = coded_.ggtt() + coded_bytes_;
  e.intra_row = intra_row_.ggtt();
  e.deblocking_row = deblocking_row_.ggtt();
  e.bsd_mpc_row = bsd_mpc_row_.ggtt();
  e.mpr_row = mpr_row_.ggtt();
  e.mb_status = mb_status_.ggtt();
  // Direct mode is not used (no B pictures); every slot names a buffer that exists, the current picture's or its reference's.
  const uint64_t reference_mvs = picture.idr ? direct_[current].ggtt() : direct_[reference_slot_].ggtt();
  for (uint64_t& r : e.direct.references) r = reference_mvs;
  e.direct.current = direct_[current].ggtt();
  const int32_t poc = static_cast<int32_t>(picture.poc);
  e.direct.current_poc[0] = e.direct.current_poc[1] = poc;
  if (!picture.idr) e.direct.poc[0][0] = e.direct.poc[0][1] = poc - 2;
  e.lists = picture.idr ? 0 : 1;
  for (auto& list : e.ref_list)
    for (uint8_t& entry : list) entry = kGen8AvcRefUnused;
  if (!picture.idr) e.ref_list[0][0] = gen8_avc_ref_entry(0, false, true, false);
  e.slice_batch = slices_.ggtt();
  e.slice_batch_ppgtt = false;   // the session's batches run in the GGTT (9.1)
  e.engine = core_.engine();
  e.status_address = 0;          // run() stores the status set

  const uint64_t dwords = gen8_mfc_avc_picture_dwords(e);
  if (dwords == 0) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::IntelMemCommandWriter w;
  if ((s = core_.begin_batch(gt, dwords, &w)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = gen8_mfc_avc_picture(w, e)) != MemStatus::Ok) [[unlikely]] return s;
  Gen8VideoStatusBlock status;
  if ((s = core_.run(gt, w, Gen8VideoStatusSet::AvcEncode, &status)) != MemStatus::Ok) [[unlikely]] return s;
  uint32_t count = 0;
  if (!status.value(Gen8VideoStatusRegister::MfcBitstreamBytecountFrame, &count)) [[unlikely]] return MemStatus::Invalid;
  *bytes = count;
  return MemStatus::Ok;
}

MemStatus IntelGen8AvcEncoder::encode_locked(IntelGen8Gt& gt, const Picture& picture) {
  MemStatus s = open_buffers(gt);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint32_t width = width_mbs_ * 16, height = height_mbs_ * 16;
  // The source surface, and the samples the PAK will code read back from it for the decisions.
  if (!intel_mfx::tile_i420_to_nv12(yuv_, width, height, layout_, input_.view()) || !read_surface(input_, layout_, width, height, source_))
    [[unlikely]]
    return MemStatus::BadArgument;
  input_.clean();
  const Gen8AvcEncPlanes source = planes(source_);
  Gen8AvcEncPlanes reference;
  if (!picture.idr) {
    recon_[reference_slot_].invalidate();
    if (!read_surface(recon_[reference_slot_], layout_, width, height, reference_)) [[unlikely]] return MemStatus::BadArgument;
    reference = planes(reference_);
  }
  const RateControlPicture kind = picture.idr ? RateControlPicture::Intra : RateControlPicture::P;
  uint32_t qp = rate_control_qp(rate_, rate_state_, kind, uint64_t{width} * height);
  if ((s = gen8_avc_decide_picture(source, picture.idr ? nullptr : &reference, qp, motion_.view(), decisions_.view())) != MemStatus::Ok)
    [[unlikely]]
    return s;

  // The PAK, again at a higher QP while the picture does not fit (13.4's rate control loop).
  uint64_t bytes = 0;
  for (uint32_t pass = 0;; ++pass) {
    if ((s = run_pass(gt, picture, qp, pass == 0, &bytes)) != MemStatus::Ok) [[unlikely]] return s;
    uint32_t retry = qp;
    const bool fits = bytes <= coded_bytes_;
    if (rate_control_accept(rate_, rate_state_, kind, qp, bytes * 8, &retry) && fits) break;
    if (!fits && (qp >= 51 || pass >= kRateControlMaxRetries)) [[unlikely]] return MemStatus::NoSpace;
    if (pass >= kRateControlMaxRetries) break;   // (it fits: the limit is the buffer)
    qp = retry > qp ? retry : qp + 1;
    ++repaks_;
  }
  rate_control_update(rate_, rate_state_, kind, qp, bytes * 8);
  last_qp_ = qp;

  coded_.invalidate();
  out_.clear();
  if (bytes == 0 || !out_.append(coded_.view().subview(0, bytes))) [[unlikely]] return bytes == 0 ? MemStatus::Invalid : MemStatus::OutOfMemory;
  return MemStatus::Ok;
}

SubmitResult IntelGen8AvcEncoder::submit(const VideoFrame& frame) {
  if (!prepared_ || !core_.attached()) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (queued_) return SubmitResult::Full;
  if (frame.format.width != config_.width || frame.format.height != config_.height || frame.format.pixel_format != config_.input ||
      !convert_frame(frame, yuv_)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  const uint32_t interval = config_.keyframe_interval < 1 ? 1u : config_.keyframe_interval;
  Picture picture;
  picture.idr = need_idr_ || gop_position_ + 1 >= interval;
  picture.frame_num = picture.idr ? 0u : frame_num_;
  picture.idr_pic_id = idr_pic_id_;
  picture.poc = picture.idr ? 0u : poc_;

  MemStatus s = MemStatus::NotReady;
  {
    Gen8VideoEngineLease lease(*shared_, core_);
    if (lease.usable()) s = encode_locked(lease.gt(), picture);
  }
  ++pictures_;
  if (s != MemStatus::Ok) [[unlikely]] {
    ++failed_;
    ++stats_.errors;
    need_idr_ = true;
    return SubmitResult::Invalid;
  }
  // The picture is the reference of the next one; frame_num counts reference pictures (7.4.3), POC (type 2) twice that.
  reference_slot_ = picture.idr ? 0u : reference_slot_ ^ 1u;
  gop_position_ = picture.idr ? 0u : gop_position_ + 1;
  frame_num_ = (picture.frame_num + 1) & ((1u << kLog2MaxFrameNum) - 1);
  poc_ = picture.poc + 2;
  if (picture.idr) idr_pic_id_ = (idr_pic_id_ + 1) & 0xffffu;
  need_idr_ = false;
  ++encoded_;
  ++stats_.frames;
  queued_ = true;
  key_ = picture.idr;
  pts_ = frame.pts_us;
  return SubmitResult::Accepted;
}

bool IntelGen8AvcEncoder::receive(VideoPacket* packet) {
  if (!queued_ || packet == nullptr) return false;
  queued_ = false;
  packet->data = out_.view();
  packet->pts_us = pts_;
  packet->keyframe = key_;
  ++stats_.packets;
  stats_.bytes += packet->data.size();
  return true;
}

}  // namespace hardware::intel_gen8
