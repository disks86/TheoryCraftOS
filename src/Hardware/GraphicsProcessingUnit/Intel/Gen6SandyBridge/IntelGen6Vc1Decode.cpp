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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Vc1Decode.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::intel_gen6 {

using intel_mem::MemStatus;

namespace {

// The batch of 3.1 for VC-1: the head (flush 4, pipe mode 4, surface 6, buffers 24, BSP 4), the picture, prediction and direct-mode
// states (6 + 7 + 3), one indirect base (11), the end (2) and room to spare; 4 per slice.
constexpr uint32_t kVc1BatchFixed = 42 + 16 + 11 + 2 + 32;
constexpr uint32_t kVc1BatchPerSlice = 4;

// CONDOVER as the CPU decoder keeps it (none, all, select) to the engine's field (3.6: 0 none, 2 all, 3 per macroblock), which is
// the syntax element's code.
constexpr uint8_t kCondover[3] = {0, 2, 3};
// The motion-vector mode as the CPU decoder keeps it (1MV half-pel bilinear, 1MV, 1MV half-pel, mixed) to the unified mode of 3.6
// (0 mixed, 1 one MV, 2 half-pel, 3 half-pel bilinear) and to the interpolation of MFX_VC1_PRED_PIPE_STATE (0 half-pel bicubic,
// 1 quarter-pel bicubic, 2 half-pel bilinear: 1MV and mixed MV are quarter-pel bicubic).
constexpr uint8_t kUnifiedMvMode[4] = {3, 1, 2, 0};
constexpr uint8_t kInterpolation[4] = {2, 1, 0, 1};

// The frame-level transform type (the CPU decoder's TransformType) as TTFRM codes it: 8x8, 8x4, 4x8, 4x4.
bool ttfrm_code(int ttfrm, uint32_t* out) {
  switch (ttfrm) {
    case vc1::kTt8x8: *out = 0; return true;
    case vc1::kTt8x4: *out = 1; return true;
    case vc1::kTt4x8: *out = 2; return true;
    case vc1::kTt4x4: *out = 3; return true;
    default: return false;
  }
}

bool in(int v, int lo, int hi) { return v >= lo && v <= hi; }

// The alternate PQUANT configuration and edge mask of dword 2 (3.6) from DQUANT, DQUANTFRM, DQPROFILE, DQSBEDGE/DQDBEDGE and
// DQBILEVEL. Configuration: 0 none, 1 the edges of the mask, 2 per macroblock (MQDIFF), 3 per macroblock between PQUANT and ALTPQUANT
// (DQBILEVEL). Edge bits as 8.1.1.7 numbers them: 0 left, 1 top, 2 right, 3 bottom; a double edge starts at DQDBEDGE and takes the
// next one clockwise (bottom and left for 3). DQUANT = 2 quantizes all four edges with ALTPQUANT.
void alternate_pquant(const vc1::SequenceHeader& seq, const vc1::PictureHeader& pic, uint32_t* config, uint32_t* mask) {
  *config = 0;
  *mask = 0;
  if (seq.dquant == 2) {
    *config = 1;
    *mask = 0xF;
    return;
  }
  if (seq.dquant != 1 || !pic.dquantfrm) return;
  const uint32_t edge = static_cast<uint32_t>(pic.dqsbedge) & 3u;
  switch (pic.dqprofile) {
    case vc1::kDqFourEdges: *config = 1; *mask = 0xF; break;
    case vc1::kDqDoubleEdges: *config = 1; *mask = (3u << edge) % 15u; break;
    case vc1::kDqSingleEdge: *config = 1; *mask = 1u << edge; break;
    default: *config = pic.dqbilevel ? 3u : 2u; break;
  }
}

// The planes a progressive picture codes (whether raw or not), by the picture layer of 7.1: P pictures SKIPMB, and MVTYPEMB with mixed
// motion vectors; B pictures DIRECTMB and SKIPMB; Advanced profile I and BI pictures ACPRED, and OVERFLAGS with OVERLAP, PQUANT up to
// 8 and CONDOVER "select".
struct CodedPlanes {
  bool skip = false, mv_type = false, direct = false, acpred = false, overflags = false;
};
CodedPlanes coded_planes(const vc1::SequenceHeader& seq, const vc1::PictureHeader& pic) {
  CodedPlanes c;
  const int mv_mode = pic.mv_mode == vc1::kMvIntensityComp ? pic.mv_mode2 : pic.mv_mode;
  if (pic.type == vc1::kPictureP) {
    c.skip = true;
    c.mv_type = mv_mode == vc1::kMvMixed;
  } else if (pic.type == vc1::kPictureB) {
    c.skip = true;
    c.direct = true;
  } else if (seq.profile == vc1::kAdvanced) {
    c.acpred = true;
    c.overflags = seq.overlap && pic.pq <= 8 && pic.condover == vc1::kCondOverSelect;
  }
  return c;
}

}  // namespace

bool vc1_engine_accepts(const vc1::SequenceHeader& seq) {
  return seq.valid && in(seq.profile, vc1::kSimple, vc1::kAdvanced) && seq.profile != vc1::kComplex && !seq.interlace && !seq.multires &&
         !seq.res_x8 && in(seq.mb_width, 1, static_cast<int>(mfx::kMaxWidthMbs)) && in(seq.mb_height, 1, static_cast<int>(mfx::kMaxHeightMbs));
}

bool vc1_engine_picture(const vc1::OffloadPicture& picture, bool backward_reference_is_p, Vc1Picture* out) {
  if (picture.seq == nullptr || picture.pic == nullptr) [[unlikely]] return false;
  const vc1::SequenceHeader& seq = *picture.seq;
  const vc1::PictureHeader& pic = *picture.pic;
  if (!vc1_engine_accepts(seq) || pic.fcm != vc1::kFcmProgressive || !in(pic.type, vc1::kPictureI, vc1::kPictureBI)) [[unlikely]] {
    return false;
  }
  Vc1Picture p;
  p.width_mbs = static_cast<uint32_t>(seq.mb_width);
  p.height_mbs = static_cast<uint32_t>(seq.mb_height);
  p.profile = seq.profile == vc1::kAdvanced ? Vc1Profile::Advanced : seq.profile == vc1::kMain ? Vc1Profile::Main : Vc1Profile::Simple;
  p.frame_coding_mode = 0;
  p.implicit_quantizer = seq.quantizer_mode == vc1::kQuantFrameImplicit;
  p.overlap_flag = seq.overlap;
  p.loop_filter = seq.loop_filter;
  p.sync_marker = seq.resync_marker;
  p.fast_uvmc = seq.fastuvmc;
  p.rounding_control = pic.rnd != 0;
  if (pic.skipped) {
    // A P picture that repeats the one before: no quantizer, motion vectors or bit planes are coded; every macroblock is skipped
    // through the bit plane (3.6), with one zero motion vector each.
    if (picture.forward_slot < 0) [[unlikely]] return false;
    p.type = Vc1PictureType::Skipped;
    p.pquant = in(pic.pq, 1, 31) ? static_cast<uint32_t>(pic.pq) : 1u;
    p.mv_mode = kUnifiedMvMode[vc1::kMv1Mv];
    p.interpolation = kInterpolation[vc1::kMv1Mv];
    p.bitplane_present = true;
    *out = p;
    return true;
  }
  // The Advanced profile's I pictures are given to the engine as BI pictures, as the production driver does (see the open gap).
  static constexpr Vc1PictureType kTypes[4] = {Vc1PictureType::I, Vc1PictureType::P, Vc1PictureType::B, Vc1PictureType::BI};
  p.type = kTypes[pic.type];
  if (p.type == Vc1PictureType::I && seq.profile == vc1::kAdvanced) p.type = Vc1PictureType::BI;
  const bool intra = pic.type == vc1::kPictureI || pic.type == vc1::kPictureBI;
  if ((pic.type == vc1::kPictureP && picture.forward_slot < 0) ||
      (pic.type == vc1::kPictureB && (picture.forward_slot < 0 || picture.backward_slot < 0))) [[unlikely]] {
    return false;
  }

  if (!in(pic.condover, vc1::kCondOverNone, vc1::kCondOverSelect) || !in(pic.pq, 1, 31) || !in(pic.altpq, 0, 31) || !in(pic.refdist, 0, 31) ||
      !in(pic.mvrange, 0, 3) || !in(pic.cbptab, 0, 7) || !in(pic.dc_table_index, 0, 1) || !in(pic.c_ac_table_index, 0, 3) ||
      !in(pic.y_ac_table_index, 0, 3) || !in(pic.mv_table_index, 0, 7)) [[unlikely]] {
    return false;
  }
  p.conditional_overlap = kCondover[pic.condover];
  p.pic_quantizer_type = pic.pquantizer;
  p.half_qp = pic.halfpq;
  alternate_pquant(seq, pic, &p.dq_profile, &p.dq_edge_mask);
  p.pquant = static_cast<uint32_t>(pic.pq);
  p.alt_pquant = p.dq_profile != 0 ? static_cast<uint32_t>(pic.altpq) : 0u;
  p.reference_distance = static_cast<uint32_t>(pic.refdist);

  const int mv_mode = pic.mv_mode == vc1::kMvIntensityComp ? pic.mv_mode2 : pic.mv_mode;
  if (!in(mv_mode, vc1::kMv1MvHpelBilin, vc1::kMvMixed)) [[unlikely]] return false;
  p.mv_mode = kUnifiedMvMode[mv_mode];
  p.interpolation = kInterpolation[mv_mode];
  p.four_mv_switch = false;   // 4MVSWITCH is a syntax element of interlaced frame pictures
  p.extended_mv_range = seq.extended_mv ? static_cast<uint32_t>(pic.mvrange) : 0u;
  p.extended_dmv_range = 0;   // DMVRANGE: interlaced pictures

  // The bit planes: raw (coded per macroblock, the engine reads them from the macroblock layer) or in the buffer.
  const CodedPlanes coded = coded_planes(seq, pic);
  uint32_t raw = 0;
  raw |= coded.acpred && pic.acpred_raw ? 1u << 1 : 0u;
  raw |= coded.overflags && pic.overflags_raw ? 1u << 2 : 0u;
  raw |= coded.direct && pic.direct_raw ? 1u << 3 : 0u;
  raw |= coded.skip && pic.skip_raw ? 1u << 4 : 0u;
  raw |= coded.mv_type && pic.mv_type_raw ? 1u << 5 : 0u;
  p.raw_bitplanes = raw;
  p.bitplane_present = (coded.acpred && !pic.acpred_raw) || (coded.overflags && !pic.overflags_raw) || (coded.direct && !pic.direct_raw) ||
                       (coded.skip && !pic.skip_raw) || (coded.mv_type && !pic.mv_type_raw);

  p.cbp_table = static_cast<uint32_t>(pic.cbptab);
  p.intra_transform_dc_table = static_cast<uint32_t>(pic.dc_table_index);
  p.ac_coding_set_idx1 = static_cast<uint32_t>(pic.c_ac_table_index);
  p.ac_coding_set_idx2 = static_cast<uint32_t>(pic.y_ac_table_index);
  p.mb_mode_table = 0;   // MBMODETAB, 2MVBPTAB and 4MVBPTAB: interlaced pictures
  p.two_mv_block_pattern_table = 0;
  p.four_mv_block_pattern_table = 0;
  p.mv_table = static_cast<uint32_t>(pic.mv_table_index);
  // 8.3.6.2.1: without VSTRANSFORM every inter block uses the 8x8 transform (signalled to the engine as a macroblock-level type
  // of 8x8); intra pictures have no transform type.
  if (!intra && !seq.vstransform) {
    p.mb_level_transform_type = true;
    p.frame_level_transform_type = 0;
  } else {
    p.mb_level_transform_type = pic.ttmbf;
    if (!ttfrm_code(pic.ttfrm, &p.frame_level_transform_type)) [[unlikely]] return false;
  }
  if (pic.type == vc1::kPictureB) {
    if (!in(pic.bfraction_index, 0, 20)) [[unlikely]] return false;
    p.bfraction = static_cast<uint32_t>(pic.bfraction_index);
    p.backward_reference_is_p = backward_reference_is_p;
  }
  // Intensity compensation of the forward reference (P pictures that code it, and the B pictures before the next anchor).
  if (picture.ic_forward && !intra) {
    if (!in(picture.ic_scale, 0, 63) || !in(picture.ic_shift, 0, 63)) [[unlikely]] return false;
    p.intensity_compensation = true;
    p.luma_scale = static_cast<uint32_t>(picture.ic_scale);
    p.luma_shift = static_cast<uint32_t>(picture.ic_shift);
  }
  p.range_reduction_frame = pic.rangeredfrm;
  *out = p;
  return true;
}

bool vc1_bitplane_values(const vc1::OffloadPicture& picture, uint32_t w, uint32_t h, ArrayView<uint8_t> values) {
  const uint64_t n = uint64_t{w} * h;
  if (picture.seq == nullptr || picture.pic == nullptr || values.size() < n) [[unlikely]] return false;
  const vc1::PictureHeader& pic = *picture.pic;
  ArrayView<uint8_t> v = values.first(n);
  if (pic.skipped) {
    v.fill(2);
    return true;
  }
  v.fill(0);
  const CodedPlanes coded = coded_planes(*picture.seq, pic);
  // Each plane the picture codes in the header (not raw) is there with a byte per macroblock, and goes into its bit.
  auto add = [&](bool wanted, bool raw, ArrayView<const uint8_t> plane, uint8_t bit) {
    if (!wanted || raw) return true;
    if (plane.size() < n) [[unlikely]] return false;
    for (uint64_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(v[i] | ((plane[i] & 1u) << bit));
    return true;
  };
  return add(coded.direct, pic.direct_raw, picture.direct_plane, 0) && add(coded.skip, pic.skip_raw, picture.skip_plane, 1) &&
         add(coded.mv_type, pic.mv_type_raw, picture.mv_type_plane, 2) && add(coded.acpred, pic.acpred_raw, picture.acpred_plane, 1) &&
         add(coded.overflags, pic.overflags_raw, picture.overflags_plane, 2);
}

bool vc1_escaped_bit_offset(ConstByteView unit, uint32_t unescaped_bits, uint32_t* out) {
  const uint64_t target = unescaped_bits >> 3;
  const uint64_t size = unit.size();
  if (size > 0x1FFFFFFFu) [[unlikely]] return false;
  uint64_t produced = 0;   // unescaped bytes before byte i
  for (uint64_t i = 0; i < size; ++i) {
    const bool escape = size >= 4 && unit[i] == 3 && i >= 2 && unit[i - 1] == 0 && unit[i - 2] == 0 && i + 1 < size && unit[i + 1] < 4;
    if (escape) continue;
    if (produced == target) {
      *out = static_cast<uint32_t>(i * 8u + (unescaped_bits & 7u));
      return true;
    }
    ++produced;
  }
  // The position just after the last byte (a unit whose macroblock data is empty).
  if (produced == target && (unescaped_bits & 7u) == 0) {
    *out = static_cast<uint32_t>(size * 8u);
    return true;
  }
  return false;
}

// ---------------------------------------------------------------- the session

IntelGen6Vc1Decoder::IntelGen6Vc1Decoder(allocators::IAllocator& allocator, IIntelGen6VideoEngine& engine, const DecoderConfig& config)
    : engine_(engine), config_(config), buffers_(engine, allocator), cpu_(allocator), pieces_(allocator), slices_(allocator),
      addresses_(allocator), offsets_(allocator), values_(allocator), out_(allocator) {}

bool IntelGen6Vc1Decoder::prepare() {
  // The offload first: a Simple or Main profile configuration is the sequence header, which asks accepts() at once.
  cpu_.set_offload(this);
  return config_.codec_config.empty() || cpu_.configure(config_.codec_config, config_.width, config_.height);
}

bool IntelGen6Vc1Decoder::accepts(const vc1::SequenceHeader& seq) {
  engine_stream_ = buffers_.usable() && vc1_engine_accepts(seq);
  // The buffers of the sequence now, so that a sequence the engine has no memory for stays on the CPU decoder from its first picture.
  if (engine_stream_) {
    const uint32_t w = static_cast<uint32_t>(seq.mb_width), h = static_cast<uint32_t>(seq.mb_height);
    if (!buffers_.is_open() || buffers_.width_mbs() != w || buffers_.height_mbs() != h) {
      engine_stream_ = buffers_.open(MfxCodec::Vc1, w, h);
      for (bool& p : p_picture_) p = false;
    }
  }
  return engine_stream_;
}

bool IntelGen6Vc1Decoder::decode_picture(const vc1::OffloadPicture& picture) {
  const bool in_pool = picture.slot >= 0 && picture.slot < vc1::kPoolSize;
  if (run_picture(picture)) {
    ++decoded_;
    p_picture_[picture.slot] = picture.pic->type == vc1::kPictureP;   // (a skipped picture is a P picture)
    return true;
  }
  ++failed_;
  if (in_pool) {
    p_picture_[picture.slot] = false;
    buffers_.grey(static_cast<uint32_t>(picture.slot));   // the reference the next pictures read
  }
  return false;
}

bool vc1_unit_payloads(const vc1::OffloadPicture& picture, List<ConstByteView>* pieces) {
  pieces->clear();
  if (picture.seq == nullptr || picture.pic == nullptr) [[unlikely]] return false;
  const bool skipped = picture.pic->skipped;
  const bool advanced = picture.seq->profile == vc1::kAdvanced;
  const uint64_t units = skipped ? 1u : picture.units.size();
  if (units == 0 || units > IntelGen6Vc1Decoder::kMaxUnits || (!skipped && picture.unit_info.size() != units) || picture.units.size() < units)
      [[unlikely]] {
    return false;
  }
  for (uint64_t k = 0; k < units; ++k) {
    ConstByteView unit = picture.units[k];
    if (advanced) {
      if (unit.size() < 4 || unit[0] != 0 || unit[1] != 0 || unit[2] != 1) [[unlikely]] return false;
      unit = unit.subview(4);
    }
    if (unit.size() > 0x1FFFFFFFu || !pieces->push_back(unit)) [[unlikely]] return false;
  }
  return true;
}

bool vc1_unit_slices(const vc1::OffloadPicture& picture, ArrayView<const ConstByteView> pieces, ArrayView<const uint32_t> offsets,
                     List<Vc1Slice>* slices) {
  slices->clear();
  if (picture.seq == nullptr || picture.pic == nullptr || pieces.empty() || offsets.size() < pieces.size()) [[unlikely]] return false;
  const bool skipped = picture.pic->skipped;
  const bool advanced = picture.seq->profile == vc1::kAdvanced;
  if ((skipped && pieces.size() != 1) || (!skipped && picture.unit_info.size() != pieces.size())) [[unlikely]] return false;
  uint32_t previous_row = 0;
  for (uint64_t k = 0; k < pieces.size(); ++k) {
    const ConstByteView piece = pieces[k];
    if (piece.size() > 0x1FFFFFFFu) [[unlikely]] return false;
    Vc1Slice s;
    s.data_offset = offsets[k];
    s.data_size = static_cast<uint32_t>(piece.size());
    if (skipped) {
      // No macroblock layer: the engine is pointed at the end of the frame (the CPU decoder does not report where the header ends).
      s.mb_bit_offset = s.data_size * 8u;
      s.vertical_position = 0;
    } else {
      const vc1::UnitInfo& info = picture.unit_info[k];
      // The frame unit starts at row 0, every slice below the one before it.
      const bool row_ok = k == 0 ? info.start_row == 0 : info.start_row > 0 && static_cast<uint32_t>(info.start_row) > previous_row;
      if (!row_ok) [[unlikely]] return false;
      s.vertical_position = static_cast<uint32_t>(info.start_row);
      previous_row = s.vertical_position;
      if (advanced) {
        if (!vc1_escaped_bit_offset(piece, info.mb_bit_offset, &s.mb_bit_offset)) [[unlikely]] return false;
      } else {
        if (info.mb_bit_offset > s.data_size * 8u) [[unlikely]] return false;
        s.mb_bit_offset = info.mb_bit_offset;
      }
    }
    if (!slices->push_back(s)) [[unlikely]] return false;
  }
  return true;
}

// The frame unit and its slices into the slice-data buffer, one after the other.
bool IntelGen6Vc1Decoder::add_slices(const vc1::OffloadPicture& picture) {
  if (!vc1_unit_payloads(picture, &pieces_)) [[unlikely]] return false;
  const uint64_t units = pieces_.count();
  if (!addresses_.resize(units) || !offsets_.resize(units)) [[unlikely]] return false;
  if (!buffers_.upload(pieces_.view(), false, addresses_.view(), offsets_.view())) [[unlikely]] return false;
  return vc1_unit_slices(picture, pieces_.view(), offsets_.view(), &slices_);
}

bool IntelGen6Vc1Decoder::run_picture(const vc1::OffloadPicture& picture) {
  if (picture.seq == nullptr || picture.pic == nullptr || picture.slot < 0 || picture.slot >= vc1::kPoolSize || !buffers_.usable()) [[unlikely]] {
    return false;
  }
  const vc1::SequenceHeader& seq = *picture.seq;
  const vc1::PictureHeader& pic = *picture.pic;
  const uint32_t w = static_cast<uint32_t>(seq.mb_width), h = static_cast<uint32_t>(seq.mb_height);
  if (!buffers_.is_open() || buffers_.width_mbs() != w || buffers_.height_mbs() != h) [[unlikely]] return false;
  const bool backward_is_p = picture.backward_slot >= 0 && picture.backward_slot < vc1::kPoolSize && p_picture_[picture.backward_slot];

  Vc1DecodeJob job;
  if (!vc1_engine_picture(picture, backward_is_p, &job.picture)) [[unlikely]] return false;
  const uint32_t slot = static_cast<uint32_t>(picture.slot);
  if (!buffers_.target(slot, &job.target)) [[unlikely]] return false;
  job.target.intra_row_store = 0;
  job.target.mpr_row_store = 0;

  // References: the forward picture in the even frame stores, the backward one in the odd ones; a P picture has no backward one.
  uint64_t forward = 0, backward = 0;
  if (picture.forward_slot >= 0) forward = buffers_.surface_address(static_cast<uint32_t>(picture.forward_slot));
  if (picture.backward_slot >= 0) backward = buffers_.surface_address(static_cast<uint32_t>(picture.backward_slot));
  const bool predicted = pic.skipped || pic.type == vc1::kPictureP || pic.type == vc1::kPictureB;
  if (predicted && (forward == 0 || (pic.type == vc1::kPictureB && backward == 0))) [[unlikely]] return false;
  if (predicted) {
    for (uint32_t i = 0; i < mfx::kFrameStores; ++i) job.target.references[i] = (i & 1u) == 0 ? forward : (pic.type == vc1::kPictureB ? backward : 0u);
  }

  // The bit plane (3.6): the planes of the header, or every macroblock skipped.
  if (job.picture.bitplane_present || job.picture.type == Vc1PictureType::Skipped) {
    if (!values_.resize(uint64_t{w} * h)) [[unlikely]] return false;
    if (!vc1_bitplane_values(picture, w, h, values_.view()) || !vc1_pack_bitplane(w, h, values_.view(), buffers_.bitplane_view())) [[unlikely]] {
      return false;
    }
    job.bitplane = buffers_.bitplane_address();
  }
  const bool writes_mv = job.picture.type == Vc1PictureType::P || job.picture.type == Vc1PictureType::Skipped;
  if (writes_mv) job.direct_mv_write = buffers_.direct_mv(slot);
  if (job.picture.type == Vc1PictureType::B && backward_is_p) job.direct_mv_read = buffers_.direct_mv(static_cast<uint32_t>(picture.backward_slot));

  if (!add_slices(picture)) [[unlikely]] return false;
  Vc1SliceBuffer buffer;
  buffer.address = addresses_[0];
  buffer.slices = slices_.view();
  job.buffers = ArrayView<const Vc1SliceBuffer>(&buffer, 1);

  ArrayView<uint32_t> space = buffers_.batch(kVc1BatchFixed + static_cast<uint32_t>(slices_.count()) * kVc1BatchPerSlice);
  uint32_t dwords = 0;
  if (space.empty() || build_vc1_decode_batch(job, space, &dwords) != MemStatus::Ok || buffers_.run(dwords) != MemStatus::Ok) [[unlikely]] {
    return false;
  }
  // The picture into the CPU decoder's frame (whole macroblocks, from the origin).
  Gen6PlanarTarget t;
  for (uint32_t i = 0; i < 3; ++i) {
    if (picture.stride[i] <= 0) [[unlikely]] return false;
    t.plane[i] = picture.plane[i];
    t.stride[i] = static_cast<uint32_t>(picture.stride[i]);
  }
  t.width = w * 16u;
  t.height = h * 16u;
  return buffers_.read_back(slot, t);
}

SubmitResult IntelGen6Vc1Decoder::submit(const VideoPacket& packet) {
  // A stream the engine took cannot go on without it (the CPU decoder lacks its reference pictures).
  if (engine_stream_ && !buffers_.usable()) [[unlikely]] {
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

bool IntelGen6Vc1Decoder::receive(VideoFrame* frame) {
  VideoFrame in;
  if (!cpu_.receive(&in)) return false;
  if (config_.output == PixelFormat::I420) {
    *frame = in;
  } else {
    if (!out_.allocate({in.format.width, in.format.height, config_.output}) || !convert_frame(in, out_)) [[unlikely]] {
      ++stats_.errors;
      return false;
    }
    *frame = out_.frame(in.pts_us, in.keyframe);
    frame->limited_range = in.limited_range && config_.output != PixelFormat::Bgra8888;
  }
  ++stats_.frames;
  return true;
}

VideoFormat IntelGen6Vc1Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics IntelGen6Vc1Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_;
  return s;
}

}  // namespace hardware::intel_gen6
