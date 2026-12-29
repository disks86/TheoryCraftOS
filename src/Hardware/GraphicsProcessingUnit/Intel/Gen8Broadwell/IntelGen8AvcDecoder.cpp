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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8AvcDecoder.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"

namespace hardware::intel_gen8 {

namespace {
constexpr uint8_t kGrey = 128;
constexpr uint32_t kMaxPictureSlices = 1u << 16;

bool valid_output(PixelFormat format) {
  return format == PixelFormat::Bgra8888 || format == PixelFormat::I420 || format == PixelFormat::Nv12 || format == PixelFormat::P010;
}

// 13.2: the bit offset of the first macroblock fits DW4's 16-bit byte field and lies inside the NAL unit.
bool slice_fits(const H264Slice& s, uint64_t access_unit_bytes) {
  return s.nal_size != 0 && s.nal_offset < access_unit_bytes && s.nal_size <= access_unit_bytes - s.nal_offset &&
         s.header_bits <= s.nal_size * 8 && s.nal_offset <= UINT32_MAX && s.nal_size <= UINT32_MAX;
}

// One list's weight table (7.4.3.2): the coded weights and offsets, and for entries without them the defaults (2^denominator, 0).
void weight_table(const h264::SliceHeader& h, int list, int count, Gen8AvcWeightTable* t) {
  *t = Gen8AvcWeightTable{};
  const int luma_default = 1 << h.luma_log2_denom, chroma_default = 1 << h.chroma_log2_denom;
  for (int i = 0; i < count && i < 32; ++i) {
    int16_t* e = t->entries[i];
    const bool luma = h.luma_weight_flag[list][i], chroma = h.chroma_weight_flag[list][i];
    e[0] = static_cast<int16_t>(luma ? h.luma_weight[list][i] : luma_default);
    e[1] = static_cast<int16_t>(luma ? h.luma_offset[list][i] : 0);
    for (int c = 0; c < 2; ++c) {
      e[2 + 2 * c] = static_cast<int16_t>(chroma ? h.chroma_weight[list][i][c] : chroma_default);
      e[3 + 2 * c] = static_cast<int16_t>(chroma ? h.chroma_offset[list][i][c] : 0);
    }
  }
}
// The CPU copy of one buffer into another of the same session (the same picture size: the same length).
bool copy_buffer(const Gen8GgttBuffer& to, const Gen8GgttBuffer& from) {
  if (to.bytes() != from.bytes()) [[unlikely]] return false;
  from.invalidate();
  if (!to.view().copy_from(from.view())) [[unlikely]] return false;
  to.clean();
  return true;
}
}  // namespace

IntelGen8AvcDecoder::IntelGen8AvcDecoder(allocators::IAllocator& allocator, const SharedPointer<Gen8VideoShared>& shared,
                                         const DecoderConfig& config)
    : allocator_(allocator),
      shared_(shared),
      config_(config),
      core_(allocator, shared),
      parser_(allocator),
      slices_(allocator),
      engine_slices_(allocator),
      weights_(allocator),
      i420_(allocator),
      out_(allocator) {
  h264::PictureInfo* slots[h264::kMaxPictures];
  for (int i = 0; i < h264::kMaxPictures; ++i) slots[i] = &infos_[i];
  dpb_.attach(slots, h264::kMaxPictures);
}

IntelGen8AvcDecoder::~IntelGen8AvcDecoder() {
  core_.detach();   // the buffers (release_engine) and the context go before the members do
}

bool IntelGen8AvcDecoder::prepare() {
  if (config_.codec != VideoCodec::H264 || !valid_output(config_.output)) [[unlikely]] return false;
  if (!config_.codec_config.empty() && !parser_.configure(config_.codec_config)) [[unlikely]] return false;
  return core_.attach(*this);
}

void IntelGen8AvcDecoder::release_engine() { release_buffers(); }

void IntelGen8AvcDecoder::release_buffers() {
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    slots_[i].surface.release();
    slots_[i].direct_mv.release();
    slots_[i].holds_picture = false;
    infos_[i].has_memory = false;
  }
  intra_row_.release();
  deblocking_row_.release();
  bsd_mpc_row_.release();
  mpr_row_.release();
  buffers_open_ = false;
}

// A new picture size: the geometry and the surface layout.
bool IntelGen8AvcDecoder::configure(const h264::Sps& sps) {
  if (sps.mb_w < 1 || sps.mb_h < 1 || static_cast<uint32_t>(sps.mb_w) > kGen8MfxMaxMbs || static_cast<uint32_t>(sps.mb_h) > kGen8MfxMaxMbs ||
      (sps.chroma_format_idc != 0 && sps.chroma_format_idc != 1)) [[unlikely]]
    return false;
  Geometry g;
  g.mb_width = static_cast<uint32_t>(sps.mb_w);
  g.mb_height = static_cast<uint32_t>(sps.mb_h);
  const uint32_t coded_w = g.mb_width * 16, coded_h = g.mb_height * 16;
  const uint64_t crop_w = static_cast<uint64_t>(sps.crop_l) + static_cast<uint64_t>(sps.crop_r);
  const uint64_t crop_h = static_cast<uint64_t>(sps.crop_t) + static_cast<uint64_t>(sps.crop_b);
  if (sps.crop_l < 0 || sps.crop_r < 0 || sps.crop_t < 0 || sps.crop_b < 0 || crop_w >= coded_w || crop_h >= coded_h) [[unlikely]] return false;
  g.width = coded_w - static_cast<uint32_t>(crop_w);
  g.height = coded_h - static_cast<uint32_t>(crop_h);
  g.crop_left = static_cast<uint32_t>(sps.crop_l);
  g.crop_top = static_cast<uint32_t>(sps.crop_t);
  g.monochrome = sps.chroma_format_idc == 0;
  g.full_range = sps.full_range;
  intel_mfx::Nv12TiledLayout layout;
  if (!intel_mfx::nv12_tiled_layout(coded_w, coded_h, &layout)) [[unlikely]] return false;
  // The memory of the old size goes under the engine lock that shutdown's release_engine() takes too: now when the device is open,
  // else (suspended: the GGTT is not written) at the next picture's open_buffers. Nothing of the old size is read again.
  {
    Gen8VideoEngineLease lease(*shared_, core_);
    if (lease.usable()) {
      release_buffers();
    } else {
      for (Slot& s : slots_) s.holds_picture = false;
      buffers_open_ = false;
    }
  }
  geometry_ = g;
  layout_ = layout;
  configured_ = true;
  return true;
}

MemStatus IntelGen8AvcDecoder::open_buffers(IntelGen8Gt& gt) {
  if (buffers_open_) return MemStatus::Ok;
  release_buffers();
  Gen8MfxScratch scratch;
  MemStatus s = gen8_mfx_scratch(Gen8MfxStandard::Avc, geometry_.mb_width, geometry_.mb_height, false, &scratch);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, intra_row_, scratch.intra_row);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, deblocking_row_, scratch.deblocking_row);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, bsd_mpc_row_, scratch.bsd_mpc_row);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, mpr_row_, scratch.mpr_row);
  if (s != MemStatus::Ok) [[unlikely]] {
    release_buffers();
    return s;
  }
  direct_mv_bytes_ = scratch.direct_mv;
  buffers_open_ = true;
  return MemStatus::Ok;
}

void IntelGen8AvcDecoder::fill_grey(Slot& slot) {
  if (slot.surface.valid()) {
    slot.surface.view().fill(kGrey);
    slot.surface.clean();
  }
  if (slot.direct_mv.valid()) {
    slot.direct_mv.view().fill(0);
    slot.direct_mv.clean();
  }
}

MemStatus IntelGen8AvcDecoder::ensure_slot(IntelGen8Gt& gt, int slot) {
  if (slot < 0 || slot >= h264::kMaxPictures) [[unlikely]] return MemStatus::BadArgument;
  Slot& s = slots_[slot];
  const bool had = s.surface.valid() && s.surface.bytes() >= layout_.size;
  MemStatus status = core_.ensure_buffer(gt, s.surface, layout_.size);
  if (status == MemStatus::Ok) status = core_.ensure_buffer(gt, s.direct_mv, direct_mv_bytes_);
  if (status != MemStatus::Ok) [[unlikely]] {
    s.surface.release();
    s.direct_mv.release();
    s.holds_picture = false;
    infos_[slot].has_memory = false;
    return status;
  }
  // A monochrome stream's engine writes no chroma (MFX_SURFACE_STATE format 12): those lines stay mid-grey.
  if (!had && geometry_.monochrome) {
    const uint64_t chroma = uint64_t{layout_.pitch} * layout_.chroma_offset_rows;
    if (chroma < s.surface.bytes()) {
      s.surface.view().subview(chroma).fill(kGrey);
      s.surface.clean();
    }
  }
  infos_[slot].has_memory = true;
  return MemStatus::Ok;
}

// 8.2.5.2: a non-existing frame gets memory and the previous reference's samples and motion (or grey ones), as the CPU decoder does.
bool IntelGen8AvcDecoder::prepare_non_existing(void* context, h264::PictureInfo* frame, const h264::PictureInfo* previous) {
  IntelGen8AvcDecoder& self = *static_cast<IntelGen8AvcDecoder*>(context);
  if (self.gap_gt_ == nullptr || frame == nullptr) [[unlikely]] return false;
  if (self.ensure_slot(*self.gap_gt_, frame->slot) != MemStatus::Ok) [[unlikely]] {
    self.gap_failed_ = true;
    return false;
  }
  Slot& to = self.slots_[frame->slot];
  const Slot* from = previous != nullptr && previous != frame ? &self.slots_[previous->slot] : nullptr;
  if (from != nullptr && from->holds_picture && from->surface.valid() && from->direct_mv.valid()) {
    if (!copy_buffer(to.surface, from->surface) || !copy_buffer(to.direct_mv, from->direct_mv)) [[unlikely]] return false;
    frame->keyframe = previous->keyframe;
  } else if (previous != frame) {
    self.fill_grey(to);
  }
  to.holds_picture = true;
  return true;
}

SubmitResult IntelGen8AvcDecoder::submit(const VideoPacket& packet) {
  if (!core_.attached()) [[unlikely]] {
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
    if (sps == nullptr) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    if (!configured_ || geometry_.mb_width != static_cast<uint32_t>(sps->mb_w) || geometry_.mb_height != static_cast<uint32_t>(sps->mb_h) ||
        geometry_.monochrome != (sps->chroma_format_idc == 0)) {
      // Nothing decodes before the first IDR picture (an I picture will do), and a new picture size needs new buffers: everything of
      // the old size goes out first.
      if (!configured_ && !first.header.idr() && first.header.type != h264::kSliceI) [[unlikely]] {
        ++stats_.errors;
        return SubmitResult::Invalid;
      }
      dpb_.bump_output(true);
      if (dpb_.output_ready()) {
        parser_.reset();   // the packet comes again
        return SubmitResult::Full;
      }
      dpb_.set_sps(sps);
      dpb_.clear_pictures();
      if (!configure(*sps)) [[unlikely]] {
        configured_ = false;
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

void IntelGen8AvcDecoder::decode_picture(ConstByteView access_unit, ArrayView<const H264Slice> group, int64_t pts) {
  const H264Slice& first = group[0];
  const h264::Sps* sps = parser_.sps_for(first.header);
  const h264::Pps* pps = parser_.pps_for(first.header);
  if (sps == nullptr || pps == nullptr) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  // As the CPU decoder: nothing decodes before an IDR picture (an I picture will do to start with).
  if (waiting_for_idr_ && !first.header.idr() && first.header.type != h264::kSliceI) return;
  if (!configured_ || geometry_.mb_width != static_cast<uint32_t>(sps->mb_w) || geometry_.mb_height != static_cast<uint32_t>(sps->mb_h))
      [[unlikely]] {
    ++stats_.errors;   // a size change inside one packet
    return;
  }
  dpb_.set_sps(sps);

  Gen8VideoEngineLease lease(*shared_, core_);
  MemStatus status = lease.usable() ? open_buffers(lease.gt()) : MemStatus::NotReady;
  if (status == MemStatus::Ok) {
    gap_gt_ = &lease.gt();
    gap_failed_ = false;
    const bool filled = dpb_.fill_frame_num_gap(first.header, &IntelGen8AvcDecoder::prepare_non_existing, this);
    gap_gt_ = nullptr;
    if (!filled || gap_failed_) [[unlikely]] ++stats_.errors;   // the gap's frames that got no slot are left out, as in the CPU decoder
  }
  h264::PictureInfo* cur = dpb_.begin_picture(first.header, pts);
  if (cur == nullptr) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  if (status == MemStatus::Ok) status = ensure_slot(lease.gt(), cur->slot);
  // A picture the engine does not decode still takes its place in the buffer (and comes out grey), as in the CPU decoder.
  waiting_for_idr_ = false;
  if (status == MemStatus::Ok) status = decode_locked(lease.gt(), access_unit, group, *sps, *pps, *cur);
  Slot& slot = slots_[cur->slot];
  if (status == MemStatus::Ok) {
    // A frame, or a field of a frame whose other field (if decoded first) holds an engine picture too.
    slot.holds_picture = !dpb_.second_field() || slot.holds_picture;
    ++decoded_;
  } else {
    ++failed_;
    slot.holds_picture = false;
  }
  dpb_.finish_picture(group[group.size() - 1].header);
}

MemStatus IntelGen8AvcDecoder::build_slices(ArrayView<const H264Slice> group, const h264::Pps& pps, const Gen8AvcPicture& picture,
                                            const int (&frame_store)[h264::kMaxPictures], uint64_t access_unit_bytes) {
  const uint64_t n = group.size();
  if (n == 0 || n > kMaxPictureSlices) [[unlikely]] return MemStatus::BadArgument;
  if (!engine_slices_.resize(n) || !weights_.resize(2 * n)) [[unlikely]] return MemStatus::OutOfMemory;
  const bool field = picture.structure != Gen8AvcStructure::Frame;
  for (uint64_t k = 0; k < n; ++k) {
    const H264Slice& slice = group[k];
    const h264::SliceHeader& h = slice.header;
    if (!slice_fits(slice, access_unit_bytes) || h.first_mb < 0 || h.slice_qp < 0 || h.slice_qp > 51 || h.disable_deblocking < 0 ||
        h.disable_deblocking > 2) [[unlikely]]
      return MemStatus::BadArgument;
    Gen8AvcSlice& s = engine_slices_[k];
    s = Gen8AvcSlice{};
    if (h.type < 0 || !gen8_avc_slice_type(static_cast<uint32_t>(h.type), &s.type)) [[unlikely]] return MemStatus::BadArgument;
    const bool uses_l0 = s.type != Gen8AvcSliceType::I, uses_l1 = s.type == Gen8AvcSliceType::B;
    if ((uses_l0 && (h.num_ref_idx[0] < 1 || h.num_ref_idx[0] > 32)) || (uses_l1 && (h.num_ref_idx[1] < 1 || h.num_ref_idx[1] > 32))) [[unlikely]]
      return MemStatus::BadArgument;
    s.num_ref_idx_l0 = uses_l0 ? static_cast<uint8_t>(h.num_ref_idx[0]) : 0;
    s.num_ref_idx_l1 = uses_l1 ? static_cast<uint8_t>(h.num_ref_idx[1]) : 0;
    s.luma_log2_weight_denom = static_cast<uint8_t>(h.luma_log2_denom & 7);
    s.chroma_log2_weight_denom = static_cast<uint8_t>(h.chroma_log2_denom & 7);
    s.direct_spatial_mv_pred = h.direct_spatial_mv_pred;
    s.disable_deblocking_filter_idc = static_cast<uint8_t>(h.disable_deblocking);
    s.cabac_init_idc = static_cast<uint8_t>(h.cabac_init_idc);
    s.qp = static_cast<uint8_t>(h.slice_qp);
    s.alpha_c0_offset_div2 = static_cast<int8_t>(h.alpha_off / 2);
    s.beta_offset_div2 = static_cast<int8_t>(h.beta_off / 2);
    s.first_mb_in_slice = static_cast<uint32_t>(h.first_mb);
    s.offset = static_cast<uint32_t>(slice.nal_offset);
    s.size = static_cast<uint32_t>(slice.nal_size);
    s.header_bits = static_cast<uint32_t>(slice.header_bits);

    // RefPicList0/1 as the DPB builds them for this slice (8.2.4), each entry through the frame stores.
    for (auto& list : s.ref_list)
      for (uint8_t& e : list) e = kGen8AvcRefUnused;
    dpb_.build_ref_lists(h);
    for (int l = 0; l < 2; ++l) {
      if ((l == 0 && !uses_l0) || (l == 1 && !uses_l1)) continue;
      const int count = h.num_ref_idx[l];
      for (int i = 0; i < count; ++i) {
        const h264::PictureInfo* r = i < dpb_.ref_count(l) ? dpb_.ref(l, i) : nullptr;
        if (r == nullptr) continue;   // no picture at all for the entry (a damaged stream): the engine conceals it
        const int store = frame_store[r->slot];
        if (store < 0) [[unlikely]] return MemStatus::NotReady;   // a reference without an engine picture
        const int parity = field ? dpb_.ref_parity(l, i) : 0;
        const bool long_term = parity != 0 ? r->field_ref[parity - 1] == 2 : r->is_long;
        s.ref_list[l][i] = gen8_avc_ref_entry(static_cast<uint32_t>(store), long_term, parity == 0, parity == 2);
      }
    }
    const bool explicit_l0 = (s.type == Gen8AvcSliceType::P && pps.weighted_pred) || (s.type == Gen8AvcSliceType::B && pps.weighted_bipred_idc == 1);
    const bool explicit_l1 = s.type == Gen8AvcSliceType::B && pps.weighted_bipred_idc == 1;
    if (explicit_l0) {
      weight_table(h, 0, s.num_ref_idx_l0, &weights_[2 * k]);
      s.weights[0] = &weights_[2 * k];
    }
    if (explicit_l1) {
      weight_table(h, 1, s.num_ref_idx_l1, &weights_[2 * k + 1]);
      s.weights[1] = &weights_[2 * k + 1];
    }
  }
  return MemStatus::Ok;
}

MemStatus IntelGen8AvcDecoder::decode_locked(IntelGen8Gt& gt, ConstByteView access_unit, ArrayView<const H264Slice> group,
                                             const h264::Sps& sps, const h264::Pps& pps, h264::PictureInfo& cur) {
  const h264::SliceHeader& first = group[0].header;
  Gen8AvcDecode d;
  Gen8AvcPicture& p = d.picture;
  p.width_mbs = geometry_.mb_width;
  p.height_mbs = geometry_.mb_height;
  p.structure = !first.field_pic ? Gen8AvcStructure::Frame : first.bottom_field ? Gen8AvcStructure::BottomField : Gen8AvcStructure::TopField;
  p.chroma_qp_offset = static_cast<int8_t>(pps.chroma_qp_offset[0]);
  p.second_chroma_qp_offset = static_cast<int8_t>(pps.chroma_qp_offset[1]);
  p.weighted_pred = pps.weighted_pred;
  p.weighted_bipred_idc = static_cast<uint8_t>(pps.weighted_bipred_idc);
  p.chroma_format_idc = static_cast<uint8_t>(sps.chroma_format_idc);
  p.cabac = pps.cabac;
  p.reference = first.nal_ref_idc != 0;
  p.constrained_intra_pred = pps.constrained_intra_pred;
  p.direct_8x8_inference = sps.direct_8x8_inference;
  p.transform_8x8 = pps.transform_8x8;
  p.frame_mbs_only = sps.frame_mbs_only;
  p.mb_adaptive_frame_field = sps.mbaff;
  if (pps.num_slice_groups != 1) [[unlikely]] return MemStatus::Unsupported;   // FMO: 13.2's commands have no slice group map

  // The frame stores: every picture marked for reference, and for a second field its own frame (whose first field it may refer to).
  int frame_store[h264::kMaxPictures];
  for (int& f : frame_store) f = -1;
  uint32_t used = 0;
  for (int slot = 0; slot < h264::kMaxPictures; ++slot) {
    const h264::PictureInfo& r = infos_[slot];
    const bool own_frame = &r == &cur;
    if (own_frame ? !(dpb_.second_field() && (r.field_ref[0] != 0 || r.field_ref[1] != 0)) : !r.is_ref) continue;
    const Slot& s = slots_[slot];
    if (!s.holds_picture || !s.surface.valid() || !s.direct_mv.valid()) continue;   // a slice that names it fails in build_slices
    if (used >= 16) [[unlikely]] return MemStatus::BadArgument;
    d.references[used] = s.surface.ggtt();
    d.direct.references[used] = s.direct_mv.ggtt();
    d.direct.poc[used][0] = r.top_poc;
    d.direct.poc[used][1] = r.bottom_poc;
    d.picture_ids[used] = static_cast<uint16_t>(slot);
    frame_store[slot] = static_cast<int>(used++);
  }
  MemStatus s = build_slices(group, pps, p, frame_store, access_unit.size());
  if (s != MemStatus::Ok) [[unlikely]] return s;

  // The access unit in the bitstream buffer: the slices' offsets are their places in it.
  const ConstByteView pieces[1] = {access_unit};
  uint64_t bytes = 0;
  if ((s = core_.upload_bitstream(gt, ArrayView<const ConstByteView>(pieces, 1), &bytes)) != MemStatus::Ok) [[unlikely]] return s;

  Slot& out = slots_[cur.slot];
  d.output = Gen8MfxSurface{0,
                            geometry_.mb_width * 16,
                            geometry_.mb_height * 16,
                            layout_.pitch,
                            geometry_.monochrome ? Gen8MfxSurfaceFormat::Monochrome : Gen8MfxSurfaceFormat::Planar420,
                            true,
                            layout_.chroma_offset_rows,
                            0};
  d.output_address = out.surface.ggtt();
  d.bitstream = Gen8MfxAddress{core_.bitstream_ggtt(), 0};
  d.bitstream_end = core_.bitstream_ggtt() + core_.bitstream_buffer_bytes();
  d.intra_row = intra_row_.ggtt();
  d.deblocking_row = deblocking_row_.ggtt();
  d.bsd_mpc_row = bsd_mpc_row_.ggtt();
  d.mpr_row = mpr_row_.ggtt();
  // The scaling lists as the picture uses them (7.4.2.1.1 and 7.4.2.2 fall-backs applied), in raster order.
  Gen8AvcScalingLists lists;
  parser_.parameter_sets()->effective_scaling(sps, pps, lists.list4x4, lists.list8x8);
  d.scaling = &lists;
  d.picture_id_remapping = true;
  d.direct.current = out.direct_mv.ggtt();
  d.direct.current_poc[0] = cur.top_poc;
  d.direct.current_poc[1] = cur.bottom_poc;
  d.slices = engine_slices_.view();

  const uint64_t dwords = gen8_mfx_avc_picture_dwords(d);
  if (dwords == 0) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::IntelMemCommandWriter w;
  if ((s = core_.begin_batch(gt, dwords, &w)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = gen8_mfx_avc_picture(w, d)) != MemStatus::Ok) [[unlikely]] return s;
  Gen8VideoStatusBlock status;
  if ((s = core_.run(gt, w, Gen8VideoStatusSet::Decode, &status)) != MemStatus::Ok) [[unlikely]] return s;
  uint32_t error_status = 0;
  if (status.value(Gen8VideoStatusRegister::MfdErrorStatus, &error_status) && error_status != 0) [[unlikely]] {
    ++error_reports_;
    last_error_status_ = error_status;
  }
  return MemStatus::Ok;
}

bool IntelGen8AvcDecoder::receive(VideoFrame* frame) {
  h264::PictureInfo* p = dpb_.take_output();
  if (p == nullptr || !configured_) return false;
  const Geometry& g = geometry_;
  if (!i420_.allocate({g.width, g.height, PixelFormat::I420})) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  bool read = false;
  {
    Gen8VideoEngineLease lease(*shared_, core_);
    const Slot& slot = slots_[p->slot];
    if (lease.usable() && slot.holds_picture && slot.surface.valid()) {
      slot.surface.invalidate();
      read = intel_mfx::detile_nv12_to_i420(slot.surface.view(), layout_, g.width, g.height, i420_, g.crop_left, g.crop_top);
    }
  }
  if (!read) {
    // A picture without an engine picture behind it (counted when it failed): mid-grey.
    for (uint32_t plane = 0; plane < 3; ++plane) i420_.plane(plane).fill(kGrey);
  }
  VideoFrame in = i420_.frame(p->pts, p->keyframe);
  in.limited_range = !g.full_range;
  if (!out_.allocate({g.width, g.height, config_.output}) || !convert_frame(in, out_)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  *frame = out_.frame(p->pts, p->keyframe);
  frame->limited_range = in.limited_range && config_.output != PixelFormat::Bgra8888;
  ++stats_.frames;
  return true;
}

void IntelGen8AvcDecoder::reset() {
  dpb_.reset();
  waiting_for_idr_ = true;
  parser_.reset();
}

VideoFormat IntelGen8AvcDecoder::output_format() const {
  VideoFormat f;
  if (configured_) {
    f.width = geometry_.width;
    f.height = geometry_.height;
    f.pixel_format = config_.output;
  }
  return f;
}

VideoCodecStatistics IntelGen8AvcDecoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_ + error_reports_;
  return s;
}

}  // namespace hardware::intel_gen8
