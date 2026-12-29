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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklVc1.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMocs.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

// The fixed part of a picture's job (MI_FLUSH_DW 4, pipe mode 5, surface 6, buffer addresses 61, BSP addresses 10, picture state 6,
// prediction pipe 6, direct mode 7, indirect object 26) with room to spare, and five dwords per unit.
constexpr uint64_t kFixedJobDwords = 160;
constexpr uint64_t kUnitDwords = 5;
constexpr uint8_t kGrey = 0x80;   // NV12 mid-grey (luma and both chroma)
// B_FRACTION's index (the BFRACTION table of the VC-1 standard, 7.1.1.14) as the engine's B Scale Factor: 256 x the fraction.
constexpr uint8_t kBScaleFactor[21] = {128, 85, 170, 64, 192, 51, 102, 153, 204, 43, 215, 37, 74, 111, 148, 185, 222, 32, 96, 160, 224};

bool starts_with_start_code(ConstByteView unit) { return unit.size() >= 4 && unit[0] == 0 && unit[1] == 0 && unit[2] == 1; }

}  // namespace

SklVc1BufferBytes vc1_buffer_bytes(uint32_t width_mbs, uint32_t height_mbs) {
  SklVc1BufferBytes b;
  const uint64_t w = width_mbs, h = height_mbs;
  b.intra_row_store = w * 64;
  b.deblocking_row_store = w * 64 * 7;
  b.bsd_mpc_row_store = w * 64 * 2;
  b.direct_mv = (w < 64 ? 64 : w) * h * 128;
  b.bitplane_pitch = (width_mbs + 1) / 2;
  b.bitplane = uint64_t{b.bitplane_pitch} * h;
  return b;
}

bool vc1_stored_bit_offset(ByteView unit, uint32_t unescaped_bits, uint32_t* stored_bits) {
  const uint64_t target = unescaped_bits / 8;   // the unescaped byte that holds the first macroblock bit
  uint64_t stored = 0, unescaped = 0;
  uint32_t zeros = 0;
  // Walk the stored bytes to the one that is unescaped byte `target`, dropping each 03 that follows two zeros and precedes a byte below 4.
  while (stored < unit.size()) {
    const uint8_t v = unit[stored];
    const bool prevention = zeros >= 2 && v == 3 && stored + 1 < unit.size() && unit[stored + 1] < 4;
    if (prevention) {
      zeros = 0;
      ++stored;
      continue;
    }
    if (unescaped == target) break;
    zeros = v == 0 ? zeros + 1 : 0;
    ++unescaped;
    ++stored;
  }
  if (stored >= unit.size()) [[unlikely]] return false;
  // The engine removes prevention bytes itself, counting zeros from where it starts. When the first macroblock byte is the second zero of
  // a prevention pattern, the engine would not see the first zero and keep the 03: start one byte later, on the 03 made a zero (the
  // value the unescaped stream has there).
  const bool split = zeros >= 1 && unit[stored] == 0 && stored + 2 < unit.size() && unit[stored + 1] == 3 && unit[stored + 2] < 4;
  if (split) {
    unit[stored + 1] = 0;
    ++stored;
  }
  if (stored > (UINT32_MAX >> 3)) [[unlikely]] return false;
  *stored_bits = static_cast<uint32_t>(stored * 8 + (unescaped_bits & 7));
  return true;
}

bool vc1_pack_bitplanes(const vc1::OffloadPicture& picture, uint32_t width_mbs, uint32_t height_mbs, uint32_t pitch, ByteView out) {
  if (!picture.pic || pitch < (width_mbs + 1) / 2 || out.size() < uint64_t{pitch} * height_mbs) [[unlikely]] return false;
  ArrayView<const uint8_t> planes[3];
  const int type = picture.pic->type;
  if (type == vc1::kPictureP) {
    planes[1] = picture.skip_plane;
    planes[2] = picture.mv_type_plane;
  } else if (type == vc1::kPictureB) {
    planes[0] = picture.direct_plane;
    planes[1] = picture.skip_plane;
  } else {
    planes[1] = picture.acpred_plane;
    planes[2] = picture.overflags_plane;
  }
  const uint64_t mbs = uint64_t{width_mbs} * height_mbs;
  for (const ArrayView<const uint8_t>& plane : planes)
    if (!plane.empty() && plane.size() < mbs) [[unlikely]] return false;
  out.first(uint64_t{pitch} * height_mbs).fill(0);
  for (uint32_t y = 0; y < height_mbs; ++y) {
    for (uint32_t x = 0; x < width_mbs; ++x) {
      const uint64_t mb = uint64_t{y} * width_mbs + x;
      uint32_t nibble = 0;
      for (uint32_t k = 0; k < 3; ++k)
        if (!planes[k].empty()) nibble |= uint32_t{planes[k][mb] & 1u} << k;
      const uint64_t at = uint64_t{y} * pitch + x / 2;
      out[at] = static_cast<uint8_t>(out[at] | (nibble << (4 * (x & 1))));
    }
  }
  return true;
}

IntelSklVc1Decoder::IntelSklVc1Decoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared,
                                       const DecoderConfig& config)
    : allocator_(allocator), shared_(shared), config_(config), session_(allocator, shared), cpu_(allocator), bits_(allocator),
      jobs_(allocator), out_(allocator) {}

// The session first: it drains the context and frees the surfaces (release_engine) before they would go by themselves.
IntelSklVc1Decoder::~IntelSklVc1Decoder() { session_.detach(); }

bool IntelSklVc1Decoder::prepare() {
  if (prepared_) return true;
  if (!jobs_.reserve(kMaxUnits)) [[unlikely]] return false;
  if (!session_.attach(*this)) [[unlikely]] return false;
  cpu_.set_offload(this);
  // Simple and Main profile need STRUCT_C and the coded size; an Advanced profile stream may bring its headers here or in the stream.
  // (Prepared first: the configuration's sequence header asks accepts().)
  prepared_ = true;
  if (!config_.codec_config.empty() && !cpu_.configure(config_.codec_config, config_.width, config_.height)) [[unlikely]] {
    prepared_ = false;
    engine_stream_ = false;
    cpu_.set_offload(nullptr);
    session_.detach();
    return false;
  }
  return true;
}

void IntelSklVc1Decoder::release_engine() {
  for (Surface& s : surfaces_) {
    s.buffer.release();
    s.direct_mv.release();
    s.type = kTypeNone;
  }
  intra_row_.release();
  deblocking_row_.release();
  bsd_mpc_.release();
  bitplane_.release();
  width_mbs_ = height_mbs_ = 0;
}

void IntelSklVc1Decoder::reset() {
  cpu_.reset();
  // After a reset the stream restarts at an intra picture: no B picture may read a direct motion vector buffer from before it.
  for (Surface& s : surfaces_) s.type = kTypeNone;
}

bool IntelSklVc1Decoder::accepts(const vc1::SequenceHeader& seq) {
  const bool fits = !seq.interlace && seq.mb_width > 0 && seq.mb_height > 0 &&
                    static_cast<uint32_t>(seq.mb_width) <= IntelSklVideoDevice::kMaxWidthMbs &&
                    static_cast<uint32_t>(seq.mb_height) <= IntelSklVideoDevice::kMaxHeightMbs;
  if (!prepared_ || !fits) {
    engine_stream_ = false;
    return false;
  }
  // A stream already on the engine stays there (its references are the engine's); a new one starts there only while the device is open.
  if (!engine_stream_ && !shared_->open()) return false;
  engine_stream_ = true;
  return true;
}

bool IntelSklVc1Decoder::decode_picture(const vc1::OffloadPicture& picture) {
  SklVideoLease lease(*shared_, session_);
  const bool skipped = picture.pic && picture.pic->skipped;
  const bool ok = lease.usable() && (skipped ? skipped_picture(lease.gt(), picture) : engine_picture(lease.gt(), picture));
  if (!ok) [[unlikely]] {
    ++failed_;
    return false;
  }
  ++decoded_;
  skipped_ += skipped;
  return true;
}

bool IntelSklVc1Decoder::open_surfaces(uint32_t width_mbs, uint32_t height_mbs) {
  if (width_mbs_ == width_mbs && height_mbs_ == height_mbs) return true;
  release_engine();
  intel_mfx::Nv12TiledLayout layout;
  if (!intel_mfx::nv12_tiled_layout(width_mbs * 16, height_mbs * 16, &layout)) [[unlikely]] return false;
  layout_ = layout;
  sizes_ = vc1_buffer_bytes(width_mbs, height_mbs);
  width_mbs_ = width_mbs;
  height_mbs_ = height_mbs;
  return true;
}

bool IntelSklVc1Decoder::surface(IntelSklGt& gt, int slot, uint64_t* address) {
  if (slot < 0 || static_cast<uint32_t>(slot) >= kSurfaces) [[unlikely]] return false;
  IntelSklClientBuffer& buffer = surfaces_[slot].buffer;
  if (!buffer.valid()) {
    if (buffer.allocate(gt, layout_.size) != MemStatus::Ok) [[unlikely]] return false;
    // A picture the stream never decoded (a broken link) predicts from grey, as the CPU decoder's does.
    buffer.view().fill(kGrey);
    buffer.clean();
  }
  *address = buffer.address();
  return true;
}

void IntelSklVc1Decoder::grey(int slot) {
  if (slot < 0 || static_cast<uint32_t>(slot) >= kSurfaces) return;
  Surface& s = surfaces_[slot];
  s.type = kTypeNone;
  if (!s.buffer.valid()) return;
  s.buffer.view().fill(kGrey);
  s.buffer.clean();
}

// A skipped picture repeats the newer anchor: its surface becomes a copy of that one's (the CPU decoder has already made the planes).
// It is not a P picture for the B pictures after it (no direct motion vectors).
bool IntelSklVc1Decoder::skipped_picture(IntelSklGt& gt, const vc1::OffloadPicture& picture) {
  if (!picture.seq || picture.slot < 0 || static_cast<uint32_t>(picture.slot) >= kSurfaces) [[unlikely]] return false;
  if (session_.quiescent() != MemStatus::Ok) [[unlikely]] return false;
  if (!open_surfaces(static_cast<uint32_t>(picture.seq->mb_width), static_cast<uint32_t>(picture.seq->mb_height))) [[unlikely]] return false;
  const int source = picture.anchor_slot[1];
  uint64_t from = 0, to = 0;
  if (source < 0 || source == picture.slot || !surface(gt, source, &from) || !surface(gt, picture.slot, &to)) [[unlikely]] {
    grey(picture.slot);
    return false;
  }
  const IntelSklClientBuffer& src = surfaces_[source].buffer;
  IntelSklClientBuffer& dst = surfaces_[picture.slot].buffer;
  src.invalidate();
  if (!dst.view().copy_from(ConstByteView(src.view()))) [[unlikely]] {
    grey(picture.slot);
    return false;
  }
  dst.clean();
  surfaces_[picture.slot].type = kTypeSkipped;
  return true;
}

// The frame unit and the slice units one after the other in bits_ (each without its start code), with each unit's bitstream object:
// where its first macroblock is (Advanced profile: in the stored bytes, emulation prevention bytes included) and the rows it covers.
bool IntelSklVc1Decoder::build_units(const vc1::OffloadPicture& picture, uint64_t* count) {
  const uint64_t n = picture.units.size();
  if (n == 0 || n > kMaxUnits || picture.unit_info.size() != n) [[unlikely]] return false;
  const bool advanced = picture.seq->profile == vc1::kAdvanced;
  bits_.clear();
  jobs_.clear();
  uint64_t base = 0;
  for (uint64_t k = 0; k < n; ++k) {
    ConstByteView unit = picture.units[k];
    if (starts_with_start_code(unit)) unit = unit.subview(4);
    if (unit.empty() || unit.size() > SklVideoSession::kMaxBitstreamBytes - base) [[unlikely]] return false;
    if (!bits_.append(unit)) [[unlikely]] return false;
    const vc1::UnitInfo& info = picture.unit_info[k];
    uint32_t bits = info.mb_bit_offset;
    if (advanced && !vc1_stored_bit_offset(bits_.writable_view().subview(base, unit.size()), info.mb_bit_offset, &bits)) [[unlikely]] {
      return false;
    }
    const uint64_t skip = bits >> 3;
    const uint32_t row = static_cast<uint32_t>(info.start_row);
    const bool rising = jobs_.empty() || row > jobs_[jobs_.count() - 1].first_row;
    if (skip >= unit.size() || info.start_row < 0 || row >= height_mbs_ || !rising) [[unlikely]] return false;
    intel_mfx::Vc1BsdJob j;
    j.data_offset = static_cast<uint32_t>(base + skip);
    j.data_size = static_cast<uint32_t>(unit.size() - skip);
    j.bit_offset = bits & 7;
    j.first_row = row;
    if (!jobs_.push_back(j)) [[unlikely]] return false;
    base += unit.size();
  }
  for (uint64_t k = 0; k < n; ++k) jobs_[k].next_row = k + 1 < n ? jobs_[k + 1].first_row : height_mbs_;
  *count = n;
  return true;
}

void IntelSklVc1Decoder::fill_picture_state(const vc1::OffloadPicture& picture, bool direct_mv_valid, bool bitplanes,
                                            intel_mfx::Vc1Picture* out) const {
  const vc1::SequenceHeader& seq = *picture.seq;
  const vc1::PictureHeader& pic = *picture.pic;
  const bool advanced = seq.profile == vc1::kAdvanced;
  const bool intra = pic.type == vc1::kPictureI || pic.type == vc1::kPictureBI;
  intel_mfx::Vc1Picture p;
  p.width_in_mbs = width_mbs_;
  p.height_in_mbs = height_mbs_;
  p.direct_mv_valid = direct_mv_valid;
  p.implicit_quantizer = seq.quantizer_mode == vc1::kQuantFrameImplicit;
  p.rounding_control = static_cast<uint32_t>(pic.rnd);
  p.sync_marker = seq.resync_marker;
  p.advanced = advanced;
  p.loop_filter = seq.loop_filter;
  p.picture_type = static_cast<uint32_t>(pic.type);   // I 0, P 1, B 2, BI 3
  p.pic_quantizer_scale = static_cast<uint32_t>(pic.pq);
  p.half_qp = pic.halfpq;
  p.pic_quantizer_type = pic.pquantizer;
  p.fast_uvmc = seq.fastuvmc;
  p.extended_mv_range = static_cast<uint32_t>(pic.mvrange);
  if (pic.type == vc1::kPictureB && pic.bfraction_index >= 0 && pic.bfraction_index < 21) p.scale_factor = kBScaleFactor[pic.bfraction_index];
  // Overlap smoothing where the standard applies it (8.5): Advanced profile P pictures at PQUANT 9 and above, intra pictures at 9 and
  // above or by CONDOVER; Simple and Main profile I and P pictures at 9 and above.
  if (seq.overlap) {
    if (advanced) {
      if (pic.type == vc1::kPictureP) p.overlap = pic.pq >= 9;
      if (intra) p.overlap = pic.pq >= 9 || pic.condover == vc1::kCondOverAll || pic.condover == vc1::kCondOverSelect;
    } else {
      p.overlap = pic.pq >= 9 && pic.type != vc1::kPictureB;
    }
  }
  p.conditional_overlap = pic.condover == vc1::kCondOverAll ? 2u : pic.condover == vc1::kCondOverSelect ? 3u : 0u;
  if (pic.type == vc1::kPictureP || pic.type == vc1::kPictureB) {
    const int mode = pic.mv_mode == vc1::kMvIntensityComp ? pic.mv_mode2 : pic.mv_mode;
    // Unified MV Mode: 1 one MV, 2 one MV half sample, 3 one MV half sample bilinear, 0 mixed.
    p.unified_mv_mode = mode == vc1::kMv1Mv ? 1u : mode == vc1::kMv1MvHpel ? 2u : mode == vc1::kMv1MvHpelBilin ? 3u : 0u;
    p.interpolation_mode = (mode == vc1::kMv1MvHpelBilin ? 8u : 0u) | (seq.fastuvmc ? 1u : 0u);
  }
  // The quantizer changes within the picture (DQUANT, 7.1.1.31 and VOPDQUANT): the configuration and the edges they apply to.
  p.alt_pq = static_cast<uint32_t>(pic.altpq);
  if (seq.dquant == 2) {
    p.alt_pquant_config = 1;
    p.alt_pquant_edge_mask = 0xF;
  } else if (seq.dquant == 1) {
    if (!pic.dquantfrm) {
      p.alt_pq = 0;
    } else if (pic.dqprofile == vc1::kDqAllMbs) {
      p.alt_pquant_config = pic.dqbilevel ? 3 : 2;
    } else {
      p.alt_pquant_config = 1;
      if (pic.dqprofile == vc1::kDqFourEdges) p.alt_pquant_edge_mask = 0xF;
      else if (pic.dqprofile == vc1::kDqDoubleEdges) p.alt_pquant_edge_mask = pic.dqsbedge == 3 ? 0x9u : (0x3u << pic.dqsbedge);
      else if (pic.dqprofile == vc1::kDqSingleEdge) p.alt_pquant_edge_mask = 0x1u << pic.dqsbedge;
    }
  }
  p.bitplane_present = bitplanes;
  p.raw_mv_type = pic.mv_type_raw;
  p.raw_skip = pic.skip_raw;
  p.raw_direct = pic.direct_raw;
  p.raw_overflags = pic.overflags_raw;
  p.raw_ac_pred = pic.acpred_raw;
  p.mv_table = static_cast<uint32_t>(pic.mv_table_index);
  p.cbp_table = static_cast<uint32_t>(pic.cbptab);
  p.intra_transform_dc_table = static_cast<uint32_t>(pic.dc_table_index);
  p.transform_ac_codingset_idx1 = static_cast<uint32_t>(pic.c_ac_table_index);
  p.trans_ac_y = static_cast<uint32_t>(intra ? pic.y_ac_table_index : pic.c_ac_table_index);
  if (!intra) {
    // Without variable-sized transform coding every block uses the 8x8 transform; the engine is told so.
    p.mb_level_transform_type = seq.vstransform ? pic.ttmbf : true;
    const int tt = seq.vstransform ? pic.ttfrm : vc1::kTt8x8;
    p.frame_level_transform_type = tt == vc1::kTt8x4 ? 1u : tt == vc1::kTt4x8 ? 2u : tt == vc1::kTt4x4 ? 3u : 0u;
  }
  *out = p;
}

bool IntelSklVc1Decoder::read_back(int slot, const vc1::OffloadPicture& picture) {
  const IntelSklClientBuffer& buffer = surfaces_[slot].buffer;
  buffer.invalidate();
  if (picture.stride[0] <= 0 || picture.stride[1] <= 0 || picture.stride[2] <= 0) [[unlikely]] return false;
  return intel_mfx::detile_nv12_to_planes(buffer.view(), layout_, width_mbs_ * 16, height_mbs_ * 16, picture.plane[0],
                                          static_cast<uint32_t>(picture.stride[0]), picture.plane[1], static_cast<uint32_t>(picture.stride[1]),
                                          picture.plane[2], static_cast<uint32_t>(picture.stride[2]), 0, 1);
}

bool IntelSklVc1Decoder::engine_picture(IntelSklGt& gt, const vc1::OffloadPicture& picture) {
  using namespace intel_mfx;
  if (!picture.seq || !picture.pic || picture.slot < 0 || static_cast<uint32_t>(picture.slot) >= kSurfaces) [[unlikely]] return false;
  // An earlier picture that timed out still owns the memory: nothing of it is touched (not even greyed) until the GT ended it.
  if (session_.quiescent() != MemStatus::Ok) [[unlikely]] return false;
  const vc1::SequenceHeader& seq = *picture.seq;
  const vc1::PictureHeader& pic = *picture.pic;
  if (!open_surfaces(static_cast<uint32_t>(seq.mb_width), static_cast<uint32_t>(seq.mb_height))) [[unlikely]] return false;
  const int slot = picture.slot;
  auto fail = [&]() {
    grey(slot);
    return false;
  };
  const bool intra = pic.type == vc1::kPictureI || pic.type == vc1::kPictureBI;

  // This picture and the ones it predicts from. A P picture needs its forward reference, a B picture both.
  uint64_t current = 0, forward = 0, backward = 0;
  if (!surface(gt, slot, &current)) [[unlikely]] return fail();
  const bool have_forward = picture.forward_slot >= 0 && surface(gt, picture.forward_slot, &forward);
  const bool have_backward = picture.backward_slot >= 0 && surface(gt, picture.backward_slot, &backward);
  if ((picture.forward_slot >= 0 && !have_forward) || (picture.backward_slot >= 0 && !have_backward)) [[unlikely]] return fail();
  if ((pic.type == vc1::kPictureP && !have_forward) || (pic.type == vc1::kPictureB && (!have_forward || !have_backward))) [[unlikely]] {
    return fail();
  }
  // The picture's direct motion vectors (P) go into its surface's buffer; a B picture reads its backward reference's when that was a
  // P picture (otherwise the engine takes them as zero: DMV Surface Valid off).
  Surface& here = surfaces_[slot];
  uint64_t dmv_write = 0, dmv_read = 0;
  if (pic.type == vc1::kPictureP) {
    if (session_.ensure_buffer(gt, here.direct_mv, sizes_.direct_mv) != MemStatus::Ok) [[unlikely]] return fail();
    dmv_write = here.direct_mv.address();
  }
  bool dmv_valid = false;
  if (pic.type == vc1::kPictureB) {
    const Surface& back = surfaces_[picture.backward_slot];
    dmv_valid = back.type == vc1::kPictureP && back.direct_mv.valid();
    dmv_read = dmv_valid ? back.direct_mv.address() : 0;
  }

  // The reference array repeats forward, backward, forward, backward...; an intra picture names none.
  AvcBuffers b;
  b.mocs = mocs_field(kMocsIndexPageTable);   // 9.4/9.5: the page table's caching
  b.deblocking_enabled = seq.loop_filter;      // the loop filter's output is the post-deblocking one
  const uint64_t refs[2] = {have_forward ? forward : 0, have_backward ? backward : (have_forward ? forward : 0)};
  for (uint32_t i = 0; i < kMaxAvcReferenceFrames; ++i) b.reference_pictures[i] = intra ? 0 : refs[i & 1];
  if (session_.ensure_buffer(gt, intra_row_, sizes_.intra_row_store) != MemStatus::Ok ||
      session_.ensure_buffer(gt, deblocking_row_, sizes_.deblocking_row_store) != MemStatus::Ok ||
      session_.ensure_buffer(gt, bsd_mpc_, sizes_.bsd_mpc_row_store) != MemStatus::Ok) [[unlikely]] {
    return fail();
  }
  b.current_picture = current;
  b.intra_row_store = intra_row_.address();
  b.deblocking_row_store = deblocking_row_.address();
  b.bsd_mpc_row_store = bsd_mpc_.address();
  const bool bitplanes = !picture.skip_plane.empty() || !picture.mv_type_plane.empty() || !picture.direct_plane.empty() ||
                         !picture.acpred_plane.empty() || !picture.overflags_plane.empty();
  if (bitplanes) {
    if (session_.ensure_buffer(gt, bitplane_, sizes_.bitplane) != MemStatus::Ok) [[unlikely]] return fail();
    if (!vc1_pack_bitplanes(picture, width_mbs_, height_mbs_, sizes_.bitplane_pitch, bitplane_.view())) [[unlikely]] return fail();
    bitplane_.clean();
    b.bitplane_read = bitplane_.address();
  }

  uint64_t unit_count = 0;
  if (!build_units(picture, &unit_count)) [[unlikely]] return fail();
  const ConstByteView whole = bits_.view();
  uint64_t bytes = 0;
  if (session_.upload_bitstream(gt, ArrayView<const ConstByteView>(&whole, 1), &bytes) != MemStatus::Ok) [[unlikely]] return fail();
  b.bitstream = session_.bitstream_address();

  Vc1Picture p;
  fill_picture_state(picture, dmv_valid, bitplanes, &p);
  const bool compensate = picture.ic_forward && (pic.type == vc1::kPictureP || pic.type == vc1::kPictureB);

  ArrayView<uint32_t> space;
  if (session_.begin_batch(gt, kFixedJobDwords + unit_count * kUnitDwords, &space) != MemStatus::Ok) [[unlikely]] return fail();
  // Media 2 and 2.2: the job's commands in their fixed order.
  DwordWriter w(space);
  emit_mi_flush(w);
  emit_pipe_mode_select(w, kFormatVc1, /*post_deblocking_output=*/seq.loop_filter, /*pre_deblocking_output=*/!seq.loop_filter);
  emit_surface_state(w, width_mbs_ * 16, height_mbs_ * 16, layout_);
  emit_pipe_buf_addr_state(w, b);
  emit_bsp_buf_base_addr_state(w, b);
  emit_vc1_pic_state(w, p);
  emit_vc1_pred_pipe_state(w, compensate, static_cast<uint32_t>(picture.ic_scale), static_cast<uint32_t>(picture.ic_shift));
  emit_vc1_directmode_state(w, dmv_write, dmv_read, b.mocs);
  emit_ind_obj_base_addr_state(w, b.bitstream, b.mocs);
  for (uint64_t k = 0; k < unit_count; ++k) emit_vc1_bsd_object(w, jobs_[k]);
  if (!w.ok()) [[unlikely]] return fail();

  SklDecodeStatus status;
  const MemStatus st = session_.run(gt, w.count(), &status);
  if (st == MemStatus::Timeout) [[unlikely]] return false;   // the engine may still write the surfaces: left alone (see quiescent())
  if (st != MemStatus::Ok) [[unlikely]] return fail();
  last_status_ = status;
  if (status.error_flags != 0) ++flagged_;   // the engine concealed what it could not decode; the picture is kept
  here.type = pic.type;
  if (!read_back(slot, picture)) [[unlikely]] return fail();
  return true;
}

SubmitResult IntelSklVc1Decoder::submit(const VideoPacket& packet) {
  if (!prepared_) [[unlikely]] {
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

bool IntelSklVc1Decoder::receive(VideoFrame* frame) {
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

VideoFormat IntelSklVc1Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics IntelSklVc1Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_ + flagged_;
  return s;
}

}  // namespace hardware::intel_skl
