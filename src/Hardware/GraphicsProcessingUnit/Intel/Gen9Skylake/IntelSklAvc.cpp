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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklAvc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMocs.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

// The builder's fixed part (MI_FLUSH_DW 4, pipe mode 5, surface 6, buffer addresses 61, BSP addresses 10, four matrices of 18, PICID 10,
// picture state 17, indirect object 26, a phantom slice 17, the batch end 2) with room to spare, and per slice the largest form: direct
// mode 71, two reference lists of 10, two weight tables of 98, slice state 11, bitstream object 6.
constexpr uint64_t kFixedJobDwords = 256;
constexpr uint64_t kSliceDwords = 71 + 2 * 10 + 2 * 98 + 11 + 6;
constexpr uint8_t kGrey = 0x80;   // NV12 mid-grey (luma and both chroma)

bool slice_has_refs(const h264::SliceHeader& h) { return h.type != h264::kSliceI; }
static_assert(h264::kMaxRefs >= static_cast<int>(intel_mfx::kMaxAvcRefIdx), "the weight tables of a slice cover the engine's entries");

}  // namespace

bool avc_engine_takes(const h264::Sps& sps) {
  // Media companion 1 (4096 x 4096); MFX_AVC_IMG_STATE's chroma formats 0 (monochrome) and 1 (4:2:0), the other two "not supported"
  // (Commands companion); progressive, field and MBAFF coding (its picture structure, field and MBAFF bits). The parser refuses other
  // depths. Lossless macroblocks (qpprime_y_zero_transform_bypass) have no field in the commands.
  return sps.valid && (sps.chroma_format_idc == 0 || sps.chroma_format_idc == 1) && !sps.qpprime_bypass && sps.mb_w >= 1 && sps.mb_h >= 1 &&
         static_cast<uint32_t>(sps.mb_w) <= kAvcMaxMbsPerSide && static_cast<uint32_t>(sps.mb_h) <= kAvcMaxMbsPerSide;
}

bool avc_picture_params(const h264::Sps& sps, const h264::Pps& pps, const h264::SliceHeader& first, intel_mfx::AvcPicture* out) {
  if (!avc_engine_takes(sps)) [[unlikely]] return false;
  // A field picture needs a sequence that allows them; the frame height is even in macroblocks then (7.4.2.1.1: PicHeightInMapUnits
  // counts pairs).
  if (first.field_pic && (sps.frame_mbs_only || (sps.mb_h & 1) != 0)) [[unlikely]] return false;
  if (sps.mbaff && (sps.mb_h & 1) != 0) [[unlikely]] return false;
  intel_mfx::AvcPicture p;
  p.width_in_mbs = static_cast<uint32_t>(sps.mb_w);
  p.height_in_mbs = static_cast<uint32_t>(sps.mb_h);   // the frame's height, also for a field picture
  p.chroma_qp_index_offset = pps.chroma_qp_offset[0];
  p.second_chroma_qp_index_offset = pps.chroma_qp_offset[1];
  p.weighted_pred = pps.weighted_pred;
  p.weighted_bipred_idc = static_cast<uint32_t>(pps.weighted_bipred_idc);
  p.chroma_format_idc = static_cast<uint32_t>(sps.chroma_format_idc);
  p.entropy_coding_cabac = pps.cabac;
  p.reference_picture = first.nal_ref_idc != 0;
  p.constrained_intra_pred = pps.constrained_intra_pred;
  p.direct_8x8_inference = sps.direct_8x8_inference;
  p.transform_8x8_mode = pps.transform_8x8;
  p.frame_mbs_only = sps.frame_mbs_only;
  p.field_pic = first.field_pic;
  p.bottom_field = first.field_pic && first.bottom_field;
  p.mbaff_frame = sps.mbaff && !first.field_pic;   // 7.4.3: MbaffFrameFlag
  *out = p;
  return true;
}

intel_mfx::AvcBatchError avc_build_batch(const SklAvcJob& job, ArrayView<uint32_t> out, uint64_t* dwords) {
  using intel_mfx::AvcBatchError;
  *dwords = 0;
  if (!job.sets || !job.sps || !job.pps || job.slices.empty() || job.bitstream_address == 0 || job.buffers.current_picture == 0 ||
      job.buffers.direct_mv_current == 0) [[unlikely]] {
    return AvcBatchError::BadInput;
  }
  const uint64_t au_size = job.access_unit.size();
  for (const H264Slice& s : job.slices) {
    if (s.nal_offset > au_size || s.nal_size > au_size - s.nal_offset || s.nal_size > UINT32_MAX || s.nal_offset > UINT32_MAX) [[unlikely]] {
      return AvcBatchError::BadInput;
    }
  }
  intel_mfx::AvcPicture picture;
  if (!avc_picture_params(*job.sps, *job.pps, job.slices[0].header, &picture)) [[unlikely]] return AvcBatchError::Unsupported;
  intel_mfx::Nv12TiledLayout layout;
  if (!intel_mfx::nv12_tiled_layout(picture.width_in_mbs * 16, picture.height_in_mbs * 16, &layout)) [[unlikely]] return AvcBatchError::BadInput;
  // The macroblocks (pairs in an MBAFF frame) one slice can start at: a field has half the frame's.
  const uint32_t frame_mbs = picture.width_in_mbs * picture.height_in_mbs;
  const uint32_t picture_units = picture.field_pic || picture.mbaff_frame ? frame_mbs / 2 : frame_mbs;

  intel_mfx::AvcBuffers buffers = job.buffers;
  for (uint32_t i = 0; i < intel_mfx::kMaxAvcReferenceFrames; ++i) {
    const intel_mfx::AvcFrameStore& f = job.frames[i];
    buffers.reference_pictures[i] = 0;
    buffers.direct_mv_references[i] = 0;
    buffers.reference_poc[i][0] = buffers.reference_poc[i][1] = 0;
    if (!f.used) continue;
    if (f.picture == 0 || f.direct_mv == 0) [[unlikely]] return AvcBatchError::BadInput;   // a reference the engine cannot read would hang it
    buffers.reference_pictures[i] = f.picture;
    buffers.direct_mv_references[i] = f.direct_mv;
    buffers.reference_poc[i][0] = f.poc[0];
    buffers.reference_poc[i][1] = f.poc[1];
  }
  buffers.current_poc[0] = job.current_poc[0];
  buffers.current_poc[1] = job.current_poc[1];
  buffers.bitstream = job.bitstream_address;
  buffers.gen11 = false;
  buffers.deblocking_enabled = false;
  for (const H264Slice& s : job.slices) buffers.deblocking_enabled = buffers.deblocking_enabled || s.header.disable_deblocking != 1;

  uint8_t w4[6][16], w8[2][64];
  job.sets->effective_scaling(*job.sps, *job.pps, w4, w8);

  intel_mfx::DwordWriter w(out);
  intel_mfx::emit_mi_flush(w);
  intel_mfx::emit_pipe_mode_select(w, buffers.deblocking_enabled, !buffers.deblocking_enabled);
  intel_mfx::emit_surface_state(w, picture.width_in_mbs * 16, picture.height_in_mbs * 16, layout);
  intel_mfx::emit_pipe_buf_addr_state(w, buffers);
  intel_mfx::emit_bsp_buf_base_addr_state(w, buffers);
  uint8_t matrix[48];
  for (uint32_t list = 0; list < 2; ++list) {
    for (uint32_t k = 0; k < 3; ++k)
      for (uint32_t i = 0; i < 16; ++i) matrix[k * 16 + i] = w4[list * 3 + k][i];
    intel_mfx::emit_qm_state(w, list == 0 ? intel_mfx::kQmAvc4x4Intra : intel_mfx::kQmAvc4x4Inter, ConstByteView(matrix, sizeof matrix));
  }
  if (picture.transform_8x8_mode) {
    intel_mfx::emit_qm_state(w, intel_mfx::kQmAvc8x8Intra, ConstByteView(w8[0], 64));
    intel_mfx::emit_qm_state(w, intel_mfx::kQmAvc8x8Inter, ConstByteView(w8[1], 64));
  }
  intel_mfx::emit_avc_picid_state(w);
  intel_mfx::emit_avc_img_state(w, picture);
  intel_mfx::emit_ind_obj_base_addr_state(w, buffers.bitstream, buffers.mocs);

  const uint64_t count = job.slices.size();
  const uint32_t first_mb = static_cast<uint32_t>(job.slices[0].header.first_mb);
  if (first_mb >= picture_units) [[unlikely]] return AvcBatchError::BadInput;
  if (first_mb != 0) intel_mfx::emit_avc_phantom_slice(w, picture, true, first_mb);
  for (uint64_t i = 0; i < count; ++i) {
    const H264Slice& slice = job.slices[i];
    const H264Slice* next = i + 1 < count ? &job.slices[i + 1] : nullptr;
    const h264::SliceHeader& h = slice.header;
    if (static_cast<uint32_t>(h.first_mb) >= picture_units || (next && static_cast<uint32_t>(next->header.first_mb) >= picture_units)) [[unlikely]] {
      return AvcBatchError::BadInput;
    }
    intel_mfx::AvcSlice s;
    if (!intel_mfx::make_avc_slice(picture, *job.pps, slice, next, &s)) [[unlikely]] return AvcBatchError::BadInput;
    intel_mfx::emit_avc_directmode_state(w, buffers);
    if (slice_has_refs(h)) {
      const uint32_t lists = h.type == h264::kSliceB ? 2u : 1u;
      for (uint32_t list = 0; list < lists; ++list) {
        const uint8_t(*rows)[intel_mfx::kMaxAvcRefIdx] = list == 0 ? job.entries0 : job.entries1;
        if (!rows) [[unlikely]] return AvcBatchError::BadInput;
        const uint32_t n = list == 0 ? s.num_ref_idx_l0 : s.num_ref_idx_l1;
        uint8_t entries[intel_mfx::kMaxAvcRefIdx];
        for (uint32_t k = 0; k < intel_mfx::kMaxAvcRefIdx; ++k) {
          const uint8_t e = k < n ? rows[i][k] : uint8_t{0xFF};
          // An entry names a frame store the job has (bits 4:1).
          if (e != 0xFF && !job.frames[(e >> 1) & 15u].used) [[unlikely]] return AvcBatchError::BadInput;
          entries[k] = e;
        }
        intel_mfx::emit_avc_ref_idx_state(w, list, entries);
      }
    }
    uint32_t tables = 0;
    if (h.type == h264::kSliceP && picture.weighted_pred) tables = 1;
    if (h.type == h264::kSliceB && picture.weighted_bipred_idc == 1) tables = 2;
    for (uint32_t t = 0; t < tables; ++t) {
      int16_t table[intel_mfx::kMaxAvcRefIdx * 6];
      for (uint32_t k = 0; k < intel_mfx::kMaxAvcRefIdx; ++k) {
        table[k * 6 + 0] = static_cast<int16_t>(h.luma_weight[t][k]);
        table[k * 6 + 1] = static_cast<int16_t>(h.luma_offset[t][k]);
        table[k * 6 + 2] = static_cast<int16_t>(h.chroma_weight[t][k][0]);
        table[k * 6 + 3] = static_cast<int16_t>(h.chroma_offset[t][k][0]);
        table[k * 6 + 4] = static_cast<int16_t>(h.chroma_weight[t][k][1]);
        table[k * 6 + 5] = static_cast<int16_t>(h.chroma_offset[t][k][1]);
      }
      intel_mfx::emit_avc_weightoffset_state(w, t, table);
    }
    intel_mfx::emit_avc_slice_state(w, picture, s);
    intel_mfx::emit_avc_bsd_object(w, s, false);
  }
  if (!w.ok()) [[unlikely]] return AvcBatchError::NoRoom;
  *dwords = w.count();
  return AvcBatchError::None;
}

uint64_t avc_job_dwords(uint64_t slices) { return kFixedJobDwords + slices * kSliceDwords; }

bool avc_parameter_set_units(ConstByteView access_unit, int nal_length_size, ByteBuffer& out) {
  static constexpr uint8_t kStartCode[] = {0, 0, 0, 1};
  bool ok = true;
  h264::for_each_nal(access_unit, nal_length_size, [&](const uint8_t* nal, uint64_t size) {
    if (!ok || size < 1) return;
    const uint32_t type = nal[0] & 31u;
    if (type != 7 && type != 8) return;
    if (nal_length_size == 0) {
      ok = out.append(ConstByteView(kStartCode, sizeof kStartCode));
    } else {
      if (size >> (8 * static_cast<uint32_t>(nal_length_size)) != 0 && nal_length_size < 8) [[unlikely]] {
        ok = false;
        return;
      }
      for (int i = nal_length_size - 1; ok && i >= 0; --i) ok = out.put8(static_cast<uint8_t>(size >> (8 * i)));
    }
    if (ok) ok = out.append(ConstByteView(nal, size));
  });
  return ok;
}

IntelSklAvcDecoder::IntelSklAvcDecoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared, const DecoderConfig& config)
    : allocator_(allocator), shared_(shared), config_(config), session_(allocator, shared), parser_(allocator), cpu_(allocator), slices_(allocator),
      rows0_(allocator), rows1_(allocator), parameter_sets_(allocator), i420_(allocator), out_(allocator) {
  h264::PictureInfo* slots[h264::kMaxPictures];
  for (int i = 0; i < h264::kMaxPictures; ++i) slots[i] = &infos_[i];
  dpb_.attach(slots, h264::kMaxPictures);
}

// The session first: it drains the context and frees the surfaces (release_engine) before they would go by themselves.
IntelSklAvcDecoder::~IntelSklAvcDecoder() { session_.detach(); }

bool IntelSklAvcDecoder::prepare() {
  if (prepared_) return true;
  const ConstByteView record = config_.codec_config;
  if (!record.empty()) {
    // ISO 14496-15: lengthSizeMinusOne in the low two bits of byte 4.
    if (record.size() < 7 || !parser_.configure(record) || !cpu_.configure(record)) [[unlikely]] return false;
    nal_length_size_ = (record[4] & 3) + 1;
  }
  if (!slices_.reserve(16) || !rows0_.reserve(16) || !rows1_.reserve(16)) [[unlikely]] return false;
  if (!session_.attach(*this)) [[unlikely]] return false;
  prepared_ = true;
  return true;
}

void IntelSklAvcDecoder::release_engine() {
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    slots_[i].surface.release();
    slots_[i].direct_mv.release();
    slots_[i].grey = true;
    infos_[i].has_memory = false;
  }
  intra_row_.release();
  deblock_row_.release();
  bsd_mpc_.release();
  mpr_.release();
  configured_ = false;
}

IntelSklAvcDecoder::Path IntelSklAvcDecoder::wanted_path(const h264::Sps& sps) const {
  if (!avc_engine_takes(sps)) return Path::Cpu;
  // A sequence already on the engine stays there; a new one starts there only while the device is open.
  if (path_ == Path::Engine || shared_->open()) return Path::Engine;
  return Path::Cpu;
}

bool IntelSklAvcDecoder::drained_for_switch() {
  if (path_ == Path::Engine) {
    dpb_.bump_output(true);
    return !dpb_.output_ready();
  }
  if (path_ == Path::Cpu) {
    cpu_.flush();
    return !cpu_.ready();
  }
  return true;
}

bool IntelSklAvcDecoder::forward_parameter_sets(ConstByteView access_unit) {
  parameter_sets_.clear();
  if (!avc_parameter_set_units(access_unit, nal_length_size_, parameter_sets_)) [[unlikely]] return false;
  if (parameter_sets_.size() != 0) (void)cpu_.decode(parameter_sets_.view(), 0);   // (parameter sets only: stored, no picture)
  return true;
}

SubmitResult IntelSklAvcDecoder::submit_cpu(const VideoPacket& packet) {
  if (!cpu_.decode(packet.data, packet.pts_us)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

SubmitResult IntelSklAvcDecoder::submit(const VideoPacket& packet) {
  if (!prepared_) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (dpb_.output_ready() || cpu_.ready()) return SubmitResult::Full;
  if (!parser_.parse(packet.data, &slices_)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  const ArrayView<const H264Slice> all = slices_.view();
  if (all.empty()) {
    // Parameter sets only: the parser has them; the CPU decoder takes them too (it decodes the next sequence, or this one).
    if (!forward_parameter_sets(packet.data)) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    ++stats_.packets;
    stats_.bytes += packet.data.size();
    return SubmitResult::Accepted;
  }
  const H264Slice& first = all[0];
  const h264::Sps* sps = parser_.sps_for(first.header);
  if (!sps) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  // The path is chosen at the first picture a decoder starts with (an IDR picture, or an I picture) and again at every IDR picture.
  const bool starts_sequence = first.header.idr() || (path_ == Path::None && first.header.type == h264::kSliceI);
  if (starts_sequence) {
    const Path wanted = wanted_path(*sps);
    if (wanted != path_) {
      if (!drained_for_switch()) {
        parser_.reset();   // the packet comes again
        return SubmitResult::Full;
      }
      if (path_ == Path::Cpu) cpu_.reset();
      if (path_ == Path::Engine) {
        dpb_.reset();
        waiting_for_idr_ = true;
      }
      path_ = wanted;
    }
  }
  if (path_ == Path::Cpu) return submit_cpu(packet);
  if (path_ == Path::None) {
    // Nothing decodes before the first IDR (or I) picture, as on the CPU.
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  // The engine path. The CPU decoder keeps the parameter sets, for a later sequence it may take.
  if (!forward_parameter_sets(packet.data)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (configured_ && (mb_width_ != static_cast<uint32_t>(sps->mb_w) || mb_height_ != static_cast<uint32_t>(sps->mb_h))) {
    // A new size: first everything of the old size out, then new buffers (configure_engine).
    dpb_.bump_output(true);
    if (dpb_.output_ready()) {
      parser_.reset();
      return SubmitResult::Full;
    }
    dpb_.clear_pictures();
    configured_ = false;   // (configure_engine() replaces the buffers under the lease)
  }
  uint64_t i = 0;
  const uint64_t n = all.size();
  while (i < n) {
    uint64_t j = i + 1;
    while (j < n && !all[j].starts_picture) ++j;
    picture(packet.data, all.subview(i, j - i), packet.pts_us);
    i = j;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

bool IntelSklAvcDecoder::configure_engine(IntelSklGt& gt, const h264::Sps& sps) {
  const uint32_t mb_w = static_cast<uint32_t>(sps.mb_w), mb_h = static_cast<uint32_t>(sps.mb_h);
  if (configured_ && mb_width_ == mb_w && mb_height_ == mb_h) return true;
  release_engine();
  intel_mfx::Nv12TiledLayout layout;
  if (!intel_mfx::nv12_tiled_layout(mb_w * 16, mb_h * 16, &layout)) [[unlikely]] return false;
  // Media 2.1: the row stores (wmb = width in macroblocks).
  const uint64_t w = mb_w;
  if (session_.ensure_buffer(gt, intra_row_, w * 64) != MemStatus::Ok || session_.ensure_buffer(gt, deblock_row_, w * 64 * 4) != MemStatus::Ok ||
      session_.ensure_buffer(gt, bsd_mpc_, w * 64 * 2) != MemStatus::Ok || session_.ensure_buffer(gt, mpr_, w * 64 * 2) != MemStatus::Ok) [[unlikely]] {
    release_engine();
    return false;
  }
  layout_ = layout;
  mb_width_ = mb_w;
  mb_height_ = mb_h;
  configured_ = true;
  return true;
}

bool IntelSklAvcDecoder::ensure_slot(IntelSklGt& gt, int slot) {
  if (slot < 0 || slot >= h264::kMaxPictures) [[unlikely]] return false;
  Slot& s = slots_[slot];
  if (s.surface.valid() && s.direct_mv.valid()) return true;
  // Media 2.1: the direct motion vectors of a whole frame, kept with the surface for later use as a reference.
  const uint64_t dmv_bytes = uint64_t{mb_width_} * mb_height_ * 128;
  if (session_.ensure_buffer(gt, s.surface, layout_.size) != MemStatus::Ok || session_.ensure_buffer(gt, s.direct_mv, dmv_bytes) != MemStatus::Ok)
      [[unlikely]] {
    s.surface.release();
    s.direct_mv.release();
    return false;
  }
  s.surface.view().fill(kGrey);
  s.surface.clean();
  s.grey = true;
  return true;
}

void IntelSklAvcDecoder::grey_slot(int slot) {
  if (slot < 0 || slot >= h264::kMaxPictures) return;
  Slot& s = slots_[slot];
  s.grey = true;
  if (!s.surface.valid()) return;
  s.surface.view().fill(kGrey);
  s.surface.clean();
  if (s.direct_mv.valid()) {
    s.direct_mv.view().fill(0);
    s.direct_mv.clean();
  }
}

// A field that failed: its own lines mid-grey, the other field's kept (the CPU decoder leaves the lines of a field it cannot decode grey in
// the frame). The direct motion vectors stay: the engine owns them only while it runs, and a later picture predicting from this field
// reads what it left.
void IntelSklAvcDecoder::grey_field(int slot, bool bottom) {
  if (slot < 0 || slot >= h264::kMaxPictures) return;
  Slot& s = slots_[slot];
  if (!s.surface.valid()) {
    s.grey = true;
    return;
  }
  const ByteView surface = s.surface.view();
  // Y tiles: a row of a tile is 16 contiguous bytes (intel_mfx::y_tile_offset), so each line goes in 16-byte spans.
  // Every line of the surface: the luma's, then from chroma_offset_rows (a multiple of 32, so the parity is the field's) the chroma's.
  if (layout_.pitch == 0) [[unlikely]] return;
  const uint64_t rows = layout_.size / layout_.pitch;
  for (uint64_t row = bottom ? 1u : 0u; row < rows; row += 2) {
    // The chroma plane's lines alternate between the fields as the luma's do (4:2:0 field sampling, 6.2).
    for (uint32_t x = 0; x < layout_.pitch; x += 16) {
      const uint64_t at = intel_mfx::y_tile_offset(layout_.pitch, x, static_cast<uint32_t>(row));
      if (at > surface.size() || surface.size() - at < 16) [[unlikely]] break;
      surface.subview(at, 16).fill(kGrey);
    }
  }
  s.surface.clean();
}

void IntelSklAvcDecoder::record_shape(int slot, const h264::Sps& sps) {
  Slot& s = slots_[slot];
  s.monochrome = sps.chroma_format_idc == 0;
  s.width = static_cast<uint32_t>(sps.mb_w * 16 - sps.crop_l - sps.crop_r);
  s.height = static_cast<uint32_t>(sps.mb_h * 16 - sps.crop_t - sps.crop_b);
  s.crop_left = static_cast<uint32_t>(sps.crop_l);
  s.crop_top = static_cast<uint32_t>(sps.crop_t);
  s.full_range = sps.full_range;
  s.video_signal_type = sps.video_signal_type;
  s.matrix_coefficients = sps.matrix_coefficients;
  format_.width = s.width;
  format_.height = s.height;
}

// 8.2.5.2 as the CPU decoder does it: the "non-existing" frame has the samples (and here the direct motion vectors) of the short-term
// reference before it, mid-grey when there is none.
bool IntelSklAvcDecoder::prepare_non_existing(void* context, h264::PictureInfo* frame, const h264::PictureInfo* previous) {
  IntelSklAvcDecoder& self = *static_cast<IntelSklAvcDecoder*>(context);
  if (!self.hook_gt_ || !self.ensure_slot(*self.hook_gt_, frame->slot)) [[unlikely]] {
    return false;
  }
  frame->has_memory = true;
  ++self.non_existing_;
  Slot& to = self.slots_[frame->slot];
  if (previous && previous != frame && previous->has_memory) {
    const Slot& from = self.slots_[previous->slot];
    if (from.surface.valid() && from.direct_mv.valid()) {
      from.surface.invalidate();
      from.direct_mv.invalidate();
      to.surface.view().copy_from(from.surface.view());
      to.direct_mv.view().copy_from(from.direct_mv.view());
      to.surface.clean();
      to.direct_mv.clean();
      to.grey = from.grey;
      to.width = from.width;
      to.height = from.height;
      to.crop_left = from.crop_left;
      to.crop_top = from.crop_top;
      return true;
    }
  }
  if (previous != frame) self.grey_slot(frame->slot);
  return true;
}

void IntelSklAvcDecoder::picture(ConstByteView packet, ArrayView<const H264Slice> group, int64_t pts) {
  const H264Slice& first = group[0];
  const h264::Sps* sps = parser_.sps_for(first.header);
  const h264::Pps* pps = parser_.pps_for(first.header);
  if (!sps || !pps) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  // Like the CPU decoder: nothing decodes before an IDR picture (an I picture will do to start with).
  if (waiting_for_idr_ && !first.header.idr() && first.header.type != h264::kSliceI) return;
  if (!avc_engine_takes(*sps) || (configured_ && (mb_width_ != static_cast<uint32_t>(sps->mb_w) || mb_height_ != static_cast<uint32_t>(sps->mb_h))))
      [[unlikely]] {
    ++stats_.errors;   // a sequence change inside a packet, or one the engine path does not take without an IDR picture
    return;
  }
  dpb_.set_sps(sps);
  SklVideoLease lease(*shared_, session_);
  const bool usable = lease.usable() && session_.quiescent() == MemStatus::Ok && configure_engine(lease.gt(), *sps);
  // 8.2.5.2: frames for a gap in frame_num, each with a slot.
  hook_gt_ = usable ? &lease.gt() : nullptr;
  const bool gap_ok = dpb_.fill_frame_num_gap(first.header, &IntelSklAvcDecoder::prepare_non_existing, this);
  hook_gt_ = nullptr;
  if (!gap_ok) [[unlikely]] {
    // No slot or no memory for the gap's frames: the picture is lost, as on the CPU (which does not start it either).
    ++failed_;
    return;
  }
  h264::PictureInfo* cur = dpb_.begin_picture(first.header, pts);
  if (!cur) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  waiting_for_idr_ = false;
  record_shape(cur->slot, *sps);
  bool decoded = false;
  if (usable && ensure_slot(lease.gt(), cur->slot)) {
    cur->has_memory = true;
    decoded = engine_picture(lease.gt(), packet, group, *cur);
  }
  if (decoded) {
    ++decoded_;
    slots_[cur->slot].grey = false;
  } else {
    // A picture the engine could not decode: mid-grey (the memory, when the engine no longer owns it), in its place in the order. A
    // second field leaves the first field's lines as they were decoded; a first field greys the whole frame (the other field's lines
    // hold nothing of this frame yet).
    ++failed_;
    if (!usable) slots_[cur->slot].grey = true;
    else if (first.header.field_pic && dpb_.second_field()) grey_field(cur->slot, first.header.bottom_field);
    else grey_slot(cur->slot);
  }
  dpb_.finish_picture(group[group.size() - 1].header);
}

bool IntelSklAvcDecoder::engine_picture(IntelSklGt& gt, ConstByteView packet, ArrayView<const H264Slice> group, h264::PictureInfo& cur) {
  const H264Slice& first = group[0];
  const h264::Sps* sps = parser_.sps_for(first.header);
  const h264::Pps* pps = parser_.pps_for(first.header);
  if (!sps || !pps || group.size() > kAvcMaxSlices) [[unlikely]] return false;

  // The frame stores: the pictures marked for reference now, in slot order. The second field of a pair can predict from the first: its
  // frame is then one of them (the surface and direct motion vectors the field is decoded into).
  SklAvcJob job;
  int frame_store[h264::kMaxPictures];
  for (int& f : frame_store) f = -1;
  uint32_t used = 0;
  const bool field = first.header.field_pic;
  const bool own_frame = field && dpb_.second_field() && cur.field_ref[first.header.bottom_field ? 0 : 1] != 0;
  for (int slot = 0; slot < h264::kMaxPictures; ++slot) {
    const h264::PictureInfo& p = infos_[slot];
    const bool wanted = &p == &cur ? own_frame : (p.is_ref && p.in_use);
    if (!wanted) continue;
    if (used >= intel_mfx::kMaxAvcReferenceFrames) [[unlikely]] return false;
    // A reference that never got memory (it failed while the engine could not be used) predicts as mid-grey, as on the CPU.
    if (!ensure_slot(gt, slot)) [[unlikely]] return false;
    const Slot& s = slots_[slot];
    intel_mfx::AvcFrameStore& f = job.frames[used];
    f.used = true;
    f.picture = s.surface.address();
    f.direct_mv = s.direct_mv.address();
    f.poc[0] = p.top_poc;
    f.poc[1] = p.bottom_poc;
    f.long_term = p.is_long;
    frame_store[slot] = static_cast<int>(used++);
  }
  // The reference lists of every slice (the CPU decoder's construction) as the engine's entries: a frame store and, in a field picture,
  // the field (8.2.4.2.5: a field list names fields, ref_parity() which one) with its own long-term marking.
  rows0_.clear();
  rows1_.clear();
  for (const H264Slice& slice : group) {
    RefRow r0, r1;
    for (uint8_t& e : r0.entry) e = 0xFF;
    for (uint8_t& e : r1.entry) e = 0xFF;
    dpb_.build_ref_lists(slice.header);
    for (int l = 0; l < 2; ++l) {
      const int max = static_cast<int>(intel_mfx::kMaxAvcRefIdx);
      const int count = dpb_.ref_count(l) < max ? dpb_.ref_count(l) : max;
      for (int k = 0; k < count; ++k) {
        const h264::PictureInfo* r = dpb_.ref(l, k);
        const int idx = r ? frame_store[r->slot] : -1;
        uint8_t e = 0xFF;
        if (idx >= 0) {
          const int parity = dpb_.ref_parity(l, k);
          if (field && (parity == 1 || parity == 2)) e = avc_field_ref_entry(static_cast<uint32_t>(idx), r->field_ref[parity - 1] == 2, parity == 2);
          else if (!field) e = intel_mfx::avc_ref_idx_entry(static_cast<uint32_t>(idx), r->is_long);
          else [[unlikely]] return false;   // a field picture's list names fields only
        }
        (l == 0 ? r0 : r1).entry[k] = e;
      }
    }
    if (!rows0_.push_back(r0) || !rows1_.push_back(r1)) [[unlikely]] return false;
  }

  uint64_t bitstream_bytes = 0;
  const ConstByteView pieces[] = {packet};
  if (session_.upload_bitstream(gt, ArrayView<const ConstByteView>(pieces, 1), &bitstream_bytes) != MemStatus::Ok) [[unlikely]] return false;

  job.sets = parser_.parameter_sets();
  job.sps = sps;
  job.pps = pps;
  job.slices = group;
  job.access_unit = packet;
  job.bitstream_address = session_.bitstream_address();
  job.entries0 = &rows0_[0].entry;
  job.entries1 = &rows1_[0].entry;
  job.current_poc[0] = cur.top_poc;
  job.current_poc[1] = cur.bottom_poc;
  intel_mfx::AvcBuffers& b = job.buffers;
  b.mocs = mocs_field(kMocsIndexPageTable);   // 9.4/9.5: the page table's caching
  b.current_picture = slots_[cur.slot].surface.address();
  b.direct_mv_current = slots_[cur.slot].direct_mv.address();
  b.intra_row_store = intra_row_.address();
  b.deblocking_row_store = deblock_row_.address();
  b.bsd_mpc_row_store = bsd_mpc_.address();
  b.mpr_row_store = mpr_.address();

  ArrayView<uint32_t> space;
  if (session_.begin_batch(gt, avc_job_dwords(group.size()), &space) != MemStatus::Ok) [[unlikely]] return false;
  uint64_t words = 0;
  if (avc_build_batch(job, space, &words) != intel_mfx::AvcBatchError::None) [[unlikely]] return false;

  SklDecodeStatus status;
  const MemStatus st = session_.run(gt, words, &status);
  if (st == MemStatus::Timeout) [[unlikely]] return false;   // the engine may still write the surfaces: left alone (see quiescent())
  if (st != MemStatus::Ok) [[unlikely]] return false;
  last_status_ = status;
  if (status.error_flags != 0) ++flagged_;   // the engine concealed what it could not decode; the picture is kept
  return true;
}

bool IntelSklAvcDecoder::receive(VideoFrame* frame) {
  VideoFrame in;
  if (h264::PictureInfo* p = dpb_.take_output()) {
    const Slot& s = slots_[p->slot];
    if (s.width == 0 || s.height == 0 || !i420_.allocate({s.width, s.height, PixelFormat::I420})) [[unlikely]] {
      ++stats_.errors;
      return false;
    }
    bool ok = false;
    if (!s.grey && s.surface.valid()) {
      s.surface.invalidate();
      ok = intel_mfx::detile_nv12_to_i420(s.surface.view(), layout_, s.width, s.height, i420_, s.crop_left, s.crop_top);
      // Monochrome: the engine writes no chroma (chroma format 0); the picture's chroma is mid-grey.
      if (ok && s.monochrome) {
        i420_.plane(1).fill(kGrey);
        i420_.plane(2).fill(kGrey);
      }
    }
    if (!ok) {
      // No samples (the picture failed, or its memory went with the device): mid-grey, as the CPU decoder shows what it cannot decode.
      for (uint32_t k = 0; k < 3; ++k) i420_.plane(k).fill(kGrey);
    }
    in = i420_.frame(p->pts, p->keyframe);
    in.limited_range = !s.full_range;
    in.video_signal_type = s.video_signal_type;
    in.matrix_coefficients = s.matrix_coefficients;
  } else if (!cpu_.receive(&in)) {
    return false;
  }
  if (!out_.allocate({in.format.width, in.format.height, config_.output}) || !convert_frame(in, out_)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  *frame = out_.frame(in.pts_us, in.keyframe);
  frame->limited_range = in.limited_range && config_.output != PixelFormat::Bgra8888;
  frame->video_signal_type = in.video_signal_type;
  frame->matrix_coefficients = in.matrix_coefficients;
  ++stats_.frames;
  return true;
}

void IntelSklAvcDecoder::flush() {
  dpb_.bump_output(true);
  cpu_.flush();
}

void IntelSklAvcDecoder::reset() {
  dpb_.reset();
  parser_.reset();
  cpu_.reset();
  waiting_for_idr_ = true;
  path_ = Path::None;
}

VideoFormat IntelSklAvcDecoder::output_format() const {
  VideoFormat f = path_ == Path::Cpu ? cpu_.output_format() : format_;
  if (f.width != 0) f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics IntelSklAvcDecoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_ + flagged_;
  return s;
}

}  // namespace hardware::intel_skl
