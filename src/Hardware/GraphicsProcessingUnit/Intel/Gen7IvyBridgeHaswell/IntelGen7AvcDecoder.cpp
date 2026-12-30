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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7AvcDecoder.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {
constexpr uint8_t kGrey = 128;

int16_t clamp16(int v) { return static_cast<int16_t>(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }
}  // namespace

IntelGen7AvcDecoder::IntelGen7AvcDecoder(const SharedPointer<IntelGen7VideoEngine>& engine, const DecoderConfig& config)
    : owner_(engine), engine_(*engine.get()), config_(config), parser_(engine->allocator()), slices_(engine->allocator()),
      job_slices_(engine->allocator()), coded_(engine->allocator()), out_(engine->allocator()) {
  h264::PictureInfo* slots[h264::kMaxPictures];
  for (int i = 0; i < h264::kMaxPictures; ++i) slots[i] = &infos_[i];
  dpb_.attach(slots, h264::kMaxPictures);
  for (int8_t& s : store_) s = kNoStore;
}

IntelGen7AvcDecoder::~IntelGen7AvcDecoder() { release_buffers(); }

bool IntelGen7AvcDecoder::prepare() {
  if (!engine_.usable()) [[unlikely]] return false;
  if (!config_.codec_config.empty() && !parser_.configure(config_.codec_config)) [[unlikely]] return false;
  prepared_ = true;
  return true;
}

void IntelGen7AvcDecoder::release_buffers() {
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    engine_.release(slots_[i].surface);
    engine_.release(slots_[i].mv_top);
    engine_.release(slots_[i].mv_bottom);
    infos_[i].has_memory = false;
    store_[i] = kNoStore;
  }
  stores_used_ = 0;
  engine_.release(intra_row_);
  engine_.release(deblocking_row_);
  engine_.release(bsd_mpc_);
  engine_.release(mpr_);
  engine_.release(bitstream_);
  engine_.release(batch_);
  configured_ = false;
}

void IntelGen7AvcDecoder::take_geometry(const h264::Sps& s) {
  geometry_.mb_w = static_cast<uint32_t>(s.mb_w);
  geometry_.mb_h = static_cast<uint32_t>(s.mb_h);
  geometry_.crop_l = static_cast<uint32_t>(s.crop_l);
  geometry_.crop_r = static_cast<uint32_t>(s.crop_r);
  geometry_.crop_t = static_cast<uint32_t>(s.crop_t);
  geometry_.crop_b = static_cast<uint32_t>(s.crop_b);
  geometry_.monochrome = s.chroma_format_idc == 0;
  geometry_.full_range = s.full_range;
  geometry_.video_signal_type = s.video_signal_type;
  geometry_.matrix_coefficients = s.matrix_coefficients;
}

// A new sequence size: the scratch buffers of section 2 for it; the surfaces come per slot as the DPB uses them.
bool IntelGen7AvcDecoder::open_stream(const h264::Sps& s) {
  release_buffers();
  last_failure_ = Gen7VideoFailure::Refused;
  if (s.mb_w < 1 || s.mb_h < 1 || s.chroma_format_idc > 1) [[unlikely]] return false;
  const uint32_t w = static_cast<uint32_t>(s.mb_w), h = static_cast<uint32_t>(s.mb_h);
  if (s.crop_l < 0 || s.crop_r < 0 || s.crop_t < 0 || s.crop_b < 0) [[unlikely]] return false;
  if (w > mfx::kMaxMbs || h > kMaxRows || uint64_t(s.crop_l) + uint64_t(s.crop_r) >= uint64_t{w} * 16u ||
      uint64_t(s.crop_t) + uint64_t(s.crop_b) >= uint64_t{h} * 16u) [[unlikely]]
    return false;
  if (!gen7_nv12_layout(w * 16u, h * 16u, &layout_) || !mfx_scratch_sizes(MfxCodec::Avc, engine_.variant(), w, h, false, &sizes_)) [[unlikely]]
    return false;
  Gen7VideoFailure f = Gen7VideoFailure::None;
  if (!engine_.allocate(intra_row_, sizes_.intra_row, &f) || !engine_.allocate(deblocking_row_, sizes_.deblocking_row, &f) ||
      !engine_.allocate(bsd_mpc_, sizes_.bsd_mpc_row, &f) || !engine_.allocate(mpr_, sizes_.mpr_row, &f)) [[unlikely]] {
    last_failure_ = f;
    release_buffers();
    return false;
  }
  // Section 2: a bottom-field buffer when a surface may be decoded as a field pair or the sequence has direct_8x8_inference off (only
  // where the chip has separate field buffers).
  bottom_buffers_ = sizes_.direct_mv_bottom != 0 && (!s.frame_mbs_only || !s.direct_8x8_inference);
  direct_8x8_ = s.direct_8x8_inference;
  take_geometry(s);
  last_failure_ = Gen7VideoFailure::None;
  configured_ = true;
  return true;
}

bool IntelGen7AvcDecoder::ensure_slot(int slot) {
  Slot& s = slots_[slot];
  Gen7VideoFailure f = Gen7VideoFailure::None;
  if ((!s.surface.valid() && !engine_.allocate(s.surface, layout_.bytes, &f)) ||
      (!s.mv_top.valid() && !engine_.allocate(s.mv_top, sizes_.direct_mv, &f)) ||
      (bottom_buffers_ && !s.mv_bottom.valid() && !engine_.allocate(s.mv_bottom, sizes_.direct_mv_bottom, &f))) [[unlikely]] {
    engine_.release(s.surface);
    engine_.release(s.mv_top);
    engine_.release(s.mv_bottom);
    infos_[slot].has_memory = false;
    last_failure_ = f;
    return false;
  }
  return true;
}

void IntelGen7AvcDecoder::grey(int slot) {
  const Slot& s = slots_[slot];
  if (!s.surface.valid()) return;
  s.surface.view().first(layout_.bytes).fill(kGrey);
  s.surface.memory.clean();
}

// Section 3 step 2: a reference keeps its frame-store slot while it stays in the DPB. Slots whose picture is no longer a reference (or
// that start a new picture) give theirs back; the references without one take the lowest free slot.
bool IntelGen7AvcDecoder::assign_stores(const h264::PictureInfo* cur, bool second_field) {
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    const h264::PictureInfo& p = infos_[i];
    const bool keeps = p.in_use && p.is_ref && (&p != cur || second_field);
    if (store_[i] != kNoStore && !keeps) {
      stores_used_ = static_cast<uint16_t>(stores_used_ & ~(1u << store_[i]));
      store_[i] = kNoStore;
    }
  }
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    const h264::PictureInfo& p = infos_[i];
    if (store_[i] != kNoStore || !p.in_use || !p.is_ref || (&p == cur && !second_field)) continue;
    const uint32_t free = ~uint32_t{stores_used_} & 0xFFFFu;
    if (free == 0 || !slots_[i].surface.valid() || !slots_[i].mv_top.valid()) [[unlikely]] return false;
    const int store = __builtin_ctz(free);
    store_[i] = static_cast<int8_t>(store);
    stores_used_ = static_cast<uint16_t>(stores_used_ | (1u << store));
  }
  return true;
}

// The Dpb's hook for a "non-existing" frame of a gap in frame_num (8.2.5.2): the slot's buffers, holding the samples of the reference
// decoded before it (mid-grey when there is none), as the CPU decoder does; its direct MV buffers are zero (no motion).
bool IntelGen7AvcDecoder::prepare_non_existing(void* context, h264::PictureInfo* frame, const h264::PictureInfo* previous) {
  IntelGen7AvcDecoder& d = *static_cast<IntelGen7AvcDecoder*>(context);
  const int slot = frame->slot;
  if (slot < 0 || slot >= h264::kMaxPictures || !d.ensure_slot(slot)) [[unlikely]] return false;
  frame->has_memory = true;
  ++d.non_existing_;
  const Slot& s = d.slots_[slot];
  s.mv_top.view().fill(0);
  s.mv_top.memory.clean();
  if (s.mv_bottom.valid()) {
    s.mv_bottom.view().fill(0);
    s.mv_bottom.memory.clean();
  }
  if (previous == frame) return true;   // the sliding window freed this very slot: its samples are the previous reference's
  if (previous != nullptr && previous->slot >= 0 && previous->slot < h264::kMaxPictures && d.slots_[previous->slot].surface.valid()) {
    const Gen7VideoBuffer& from = d.slots_[previous->slot].surface;
    if (s.surface.view().first(d.layout_.bytes).copy_from(from.view().first(d.layout_.bytes))) {
      s.surface.memory.clean();
      return true;
    }
  }
  d.grey(slot);
  return true;
}

SubmitResult IntelGen7AvcDecoder::submit(const VideoPacket& packet) {
  if (!prepared_) [[unlikely]] {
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
    if (!configured_ || geometry_.mb_w != static_cast<uint32_t>(sps->mb_w) || geometry_.mb_h != static_cast<uint32_t>(sps->mb_h)) {
      // Nothing decodes before the first IDR picture (an I picture will do), and a new size needs new buffers: everything of the old
      // size goes out first (the packet comes again).
      if (!configured_ && !first.header.idr() && first.header.type != h264::kSliceI) [[unlikely]] {
        ++stats_.errors;
        return SubmitResult::Invalid;
      }
      dpb_.bump_output(true);
      if (dpb_.output_ready()) {
        parser_.reset();
        return SubmitResult::Full;
      }
      dpb_.set_sps(sps);
      dpb_.clear_pictures();
      if (!open_stream(*sps)) [[unlikely]] {
        ++stats_.errors;
        return SubmitResult::Invalid;
      }
    }
    // The packet as it is into the bitstream buffer: the slice objects point at their NAL units in it.
    Gen7VideoFailure f = Gen7VideoFailure::None;
    if (packet.data.size() > (1u << 29) - kBitstreamPadding) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    if (!engine_.ensure(bitstream_, packet.data.size() + kBitstreamPadding, &f)) [[unlikely]] {
      last_failure_ = f;
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    const ByteView bits = bitstream_.view();
    (void)bits.first(packet.data.size()).copy_from(packet.data);
    bits.subview(packet.data.size(), kBitstreamPadding).fill(0);
    bitstream_.memory.clean();
  }
  uint64_t i = 0;
  const uint64_t n = all.size();
  while (i < n) {
    uint64_t j = i + 1;
    while (j < n && !all[j].starts_picture) ++j;
    if (all[i].starts_picture) {
      decode_picture(packet.data, all.subview(i, j - i), packet.pts_us);
    } else {
      ++stats_.errors;   // slices of a picture an earlier packet held (a packet is one access unit)
    }
    i = j;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

void IntelGen7AvcDecoder::decode_picture(ConstByteView packet, ArrayView<const H264Slice> group, int64_t pts) {
  const H264Slice& first = group[0];
  const h264::Sps* sps = parser_.sps_for(first.header);
  const h264::Pps* pps = parser_.pps_for(first.header);
  if (sps == nullptr || pps == nullptr) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  // As the CPU decoder: nothing decodes before an IDR picture (an I picture will do to start with).
  if (waiting_for_idr_ && !first.header.idr() && first.header.type != h264::kSliceI) return;
  if (!configured_ || geometry_.mb_w != static_cast<uint32_t>(sps->mb_w) || geometry_.mb_h != static_cast<uint32_t>(sps->mb_h) ||
      sps->chroma_format_idc > 1) [[unlikely]] {
    ++stats_.errors;   // a size change in the middle of a packet
    return;
  }
  if (first.header.field_pic && (sps->mb_h & 1) != 0) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  take_geometry(*sps);
  dpb_.set_sps(sps);
  if (!dpb_.fill_frame_num_gap(first.header, &IntelGen7AvcDecoder::prepare_non_existing, this)) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  h264::PictureInfo* cur = dpb_.begin_picture(first.header, pts);
  if (cur == nullptr) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  if (!ensure_slot(cur->slot)) [[unlikely]] {
    dpb_.abort_picture();
    ++failed_;
    return;
  }
  cur->has_memory = true;
  waiting_for_idr_ = false;
  // A first field leaves the other field's lines mid-grey until its pair comes (a field without a pair goes out that way).
  if (dpb_.structure() != 3 && !dpb_.second_field()) grey(cur->slot);

  const Gen7VideoFailure result = run_picture(packet, group, *sps, *pps, *cur);
  last_failure_ = result;
  if (result == Gen7VideoFailure::None) {
    ++decoded_;
  } else {
    ++failed_;
    grey(cur->slot);
  }
  dpb_.finish_picture(group[group.size() - 1].header);
}

Gen7VideoFailure IntelGen7AvcDecoder::run_picture(ConstByteView packet, ArrayView<const H264Slice> group, const h264::Sps& sps,
                                                  const h264::Pps& pps, const h264::PictureInfo& cur) {
  if (!engine_.usable()) [[unlikely]] return Gen7VideoFailure::NotReady;
  const bool second_field = dpb_.second_field();
  if (!assign_stores(&cur, second_field)) [[unlikely]] return Gen7VideoFailure::Refused;
  const h264::SliceHeader& head = group[0].header;
  const int structure = dpb_.structure();
  const bool field = structure != 3;

  AvcDecodeJob job;
  job.form = engine_.form();
  AvcPicture& p = job.picture;
  p.width_mbs = geometry_.mb_w;
  p.height_mbs = geometry_.mb_h;
  p.structure = structure == 1 ? AvcStructure::TopField : structure == 2 ? AvcStructure::BottomField : AvcStructure::Frame;
  p.mbaff = sps.mbaff && !head.field_pic;
  p.frame_mbs_only = sps.frame_mbs_only;
  p.chroma_qp_index_offset = pps.chroma_qp_offset[0];
  p.second_chroma_qp_index_offset = pps.chroma_qp_offset[1];
  p.weighted_pred = pps.weighted_pred;
  p.weighted_bipred_idc = static_cast<uint32_t>(pps.weighted_bipred_idc);
  p.chroma_format_idc = static_cast<uint32_t>(sps.chroma_format_idc);
  p.cabac = pps.cabac;
  p.reference = head.nal_ref_idc != 0;
  p.constrained_intra_pred = pps.constrained_intra_pred;
  p.direct_8x8_inference = sps.direct_8x8_inference;
  p.transform_8x8_mode = pps.transform_8x8;

  const Slot& own = slots_[cur.slot];
  job.output = gen7_nv12_surface(layout_, own.surface.address);
  job.bitstream = bitstream_.address;
  job.intra_row = intra_row_.address;
  job.deblocking_row = deblocking_row_.address;
  job.bsd_mpc_row = bsd_mpc_.address;
  job.mpr_row = mpr_.address;
  // Section 2: the bottom-field direct MV buffer of a surface decoded as fields or without direct_8x8_inference; otherwise the top one
  // serves both (0 here).
  const auto bottom_of = [&](const Slot& s, bool fields) -> uint32_t {
    return bottom_buffers_ && s.mv_bottom.valid() && (fields || !direct_8x8_) ? s.mv_bottom.address : 0u;
  };
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    if (store_[i] == kNoStore) continue;
    const h264::PictureInfo& r = infos_[i];
    const uint32_t store = static_cast<uint32_t>(store_[i]);
    job.reference[store] = slots_[i].surface.address;
    AvcFrameStore& fs = job.direct.slots[store];
    fs.used = true;
    fs.direct_mv_top = slots_[i].mv_top.address;
    fs.direct_mv_bottom = bottom_of(slots_[i], r.field_coded || (&r == &cur && field));
    fs.poc_top = r.top_poc;
    fs.poc_bottom = r.bottom_poc;
  }
  job.direct.current_top = own.mv_top.address;
  job.direct.current_bottom = bottom_of(own, field);
  job.direct.current_poc_top = dpb_.top_poc();
  job.direct.current_poc_bottom = dpb_.bottom_poc();

  // The scaling lists in force (8.5.6 fall-back rules applied), in raster order (section 3 step 4).
  AvcMatrices matrices;
  const h264::ParameterSets* sets = parser_.parameter_sets();
  if (sets == nullptr) [[unlikely]] return Gen7VideoFailure::Refused;
  sets->effective_scaling(sps, pps, matrices.list4x4, matrices.list8x8);
  job.matrices = &matrices;

  // The slices with their reference lists (the DPB's, 8.2.4, as the CPU decoder builds them) and explicit weights.
  job_slices_.clear();
  if (!job_slices_.reserve(group.size())) [[unlikely]] return Gen7VideoFailure::OutOfMemory;
  for (const H264Slice& slice : group) {
    const h264::SliceHeader& h = slice.header;
    if (slice.nal_offset > packet.size() || slice.nal_size > packet.size() - slice.nal_offset || slice.data_bit_offset > 0xFFFFFFFFu)
        [[unlikely]]
      return Gen7VideoFailure::Refused;
    AvcSlice s;
    s.slice_type = static_cast<uint32_t>(h.type);
    s.first_mb = static_cast<uint32_t>(h.first_mb);
    s.num_ref_idx_l0 = h.type == h264::kSliceI ? 0u : static_cast<uint32_t>(h.num_ref_idx[0]);
    s.num_ref_idx_l1 = h.type == h264::kSliceB ? static_cast<uint32_t>(h.num_ref_idx[1]) : 0u;
    s.luma_log2_weight_denom = static_cast<uint32_t>(h.luma_log2_denom);
    s.chroma_log2_weight_denom = static_cast<uint32_t>(h.chroma_log2_denom);
    s.direct_spatial_mv_pred = h.type == h264::kSliceB && h.direct_spatial_mv_pred;
    s.disable_deblocking_filter_idc = static_cast<uint32_t>(h.disable_deblocking);
    s.cabac_init_idc = pps.cabac ? static_cast<uint32_t>(h.cabac_init_idc) : 0u;
    s.pic_init_qp = pps.pic_init_qp;
    s.slice_qp_delta = h.slice_qp - pps.pic_init_qp;
    s.slice_alpha_c0_offset_div2 = h.alpha_off / 2;   // the parser keeps FilterOffsetA (twice the syntax element)
    s.slice_beta_offset_div2 = h.beta_off / 2;
    s.data_offset = static_cast<uint32_t>(slice.nal_offset);
    s.data_size = static_cast<uint32_t>(slice.nal_size);
    s.header_bit_offset = static_cast<uint32_t>(slice.data_bit_offset);
    for (auto& list : s.ref_list)
      for (uint8_t& e : list) e = mfx::kRefIdxUnused;
    dpb_.build_ref_lists(h);
    const uint32_t counts[2] = {s.num_ref_idx_l0, s.num_ref_idx_l1};
    for (int l = 0; l < 2; ++l) {
      const uint32_t count = counts[l] < uint32_t(dpb_.ref_count(l)) ? counts[l] : uint32_t(dpb_.ref_count(l));
      for (uint32_t k = 0; k < count && k < mfx::kRefIdxEntries; ++k) {
        const h264::PictureInfo* r = dpb_.ref(l, static_cast<int>(k));
        const int store = r != nullptr && r->slot >= 0 && r->slot < h264::kMaxPictures ? store_[r->slot] : kNoStore;
        if (store == kNoStore) {
          s.ref_list[l][k] = avc_ref_idx_missing();
          continue;
        }
        const int parity = dpb_.ref_parity(l, static_cast<int>(k));   // 0 the frame, 1 its top field, 2 its bottom field
        AvcRefPicture ref;
        ref.slot = static_cast<uint8_t>(store);
        ref.frame = parity == 0;
        ref.bottom_field = parity == 2;
        ref.long_term = parity == 0 ? r->is_long : r->field_ref[parity - 1] == 2;
        if (!avc_ref_idx_entry(ref, &s.ref_list[l][k])) [[unlikely]] return Gen7VideoFailure::Refused;
      }
      // Explicit weights (the parser fills the inferred ones of entries without their own).
      for (uint32_t k = 0; k < counts[l] && k < uint32_t(h264::kMaxRefs); ++k) {
        int16_t* e = s.weights[l].entry[k];
        e[0] = clamp16(h.luma_weight[l][k]);
        e[1] = clamp16(h.luma_offset[l][k]);
        e[2] = clamp16(h.chroma_weight[l][k][0]);
        e[3] = clamp16(h.chroma_offset[l][k][0]);
        e[4] = clamp16(h.chroma_weight[l][k][1]);
        e[5] = clamp16(h.chroma_offset[l][k][1]);
      }
    }
    if (!job_slices_.push_back(s)) [[unlikely]] return Gen7VideoFailure::OutOfMemory;
  }
  job.slices = ArrayView<const AvcSlice>(job_slices_.view());

  const uint64_t dwords = avc_decode_dwords(job);
  if (dwords == 0) [[unlikely]] return Gen7VideoFailure::Refused;
  Gen7VideoFailure f = Gen7VideoFailure::None;
  if (!engine_.ensure(batch_, (dwords + mfx::kBatchEndDwords) * 4u, &f)) [[unlikely]] return f;
  ArrayView<uint32_t> words;
  if (!batch_.view().try_cast<uint32_t>(&words)) [[unlikely]] return Gen7VideoFailure::Refused;
  intel_mem::IntelMemCommandWriter w{words};
  if (build_avc_decode(w, job) != MemStatus::Ok) [[unlikely]] return Gen7VideoFailure::Refused;
  const Gen7VideoFailure run = engine_.run(batch_, hang_);
  if (run != Gen7VideoFailure::None) [[unlikely]] return run;
  own.surface.memory.invalidate();
  return Gen7VideoFailure::None;
}

bool IntelGen7AvcDecoder::receive(VideoFrame* frame) {
  h264::PictureInfo* p = dpb_.take_output();
  if (p == nullptr || !configured_) return false;
  const Geometry& g = geometry_;
  const Slot& s = slots_[p->slot];
  const uint32_t cw = g.mb_w * 16u, ch = g.mb_h * 16u;
  if (!s.surface.valid() || !coded_.allocate({cw, ch, PixelFormat::I420})) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  const VideoFrame coded = coded_.frame();
  const Gen7Plane y{coded_.plane(0), coded.stride[0]}, u{coded_.plane(1), coded.stride[1]}, v{coded_.plane(2), coded.stride[2]};
  if (!gen7_detile_nv12(s.surface.view(), layout_, engine_.swizzle(), y, u, v, 0, 1)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  if (g.monochrome) {   // the CPU decoder's chroma of a monochrome picture is mid-grey, whatever the engine left there
    coded_.plane(1).fill(kGrey);
    coded_.plane(2).fill(kGrey);
  }
  // The cropped picture inside the coded one (the crop is in luma samples; 4:2:0 crops are even).
  VideoFrame in = coded;
  in.format.width = cw - g.crop_l - g.crop_r;
  in.format.height = ch - g.crop_t - g.crop_b;
  in.plane[0] = coded.plane[0] + uint64_t{g.crop_t} * coded.stride[0] + g.crop_l;
  in.plane[1] = coded.plane[1] + uint64_t{g.crop_t / 2u} * coded.stride[1] + g.crop_l / 2u;
  in.plane[2] = coded.plane[2] + uint64_t{g.crop_t / 2u} * coded.stride[2] + g.crop_l / 2u;
  in.pts_us = p->pts;
  in.keyframe = p->keyframe;
  in.limited_range = !g.full_range;
  in.video_signal_type = g.video_signal_type;
  in.matrix_coefficients = g.matrix_coefficients;
  if (!out_.allocate({in.format.width, in.format.height, config_.output}) || !convert_frame(in, out_)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  *frame = out_.frame(p->pts, p->keyframe);
  frame->limited_range = in.limited_range && config_.output != PixelFormat::Bgra8888;
  frame->video_signal_type = g.video_signal_type;
  frame->matrix_coefficients = g.matrix_coefficients;
  ++stats_.frames;
  return true;
}

void IntelGen7AvcDecoder::reset() {
  dpb_.reset();
  waiting_for_idr_ = true;
  parser_.reset();
  for (int8_t& s : store_) s = kNoStore;
  stores_used_ = 0;
}

VideoFormat IntelGen7AvcDecoder::output_format() const {
  VideoFormat f;
  if (configured_) {
    f.width = geometry_.mb_w * 16u - geometry_.crop_l - geometry_.crop_r;
    f.height = geometry_.mb_h * 16u - geometry_.crop_t - geometry_.crop_b;
    f.pixel_format = config_.output;
  }
  return f;
}

VideoCodecStatistics IntelGen7AvcDecoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_;
  return s;
}

}  // namespace hardware::intel_gen7
