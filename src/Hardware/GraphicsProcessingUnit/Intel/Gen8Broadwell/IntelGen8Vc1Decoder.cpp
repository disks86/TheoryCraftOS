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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Vc1Decoder.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"

namespace hardware::intel_gen8 {

namespace {
// The picture's commands without the units (13.1 and 13.3: two flushes, pipe mode, surface, buffers, indirect, BSP, picture state,
// prediction pipe, direct mode), with room to spare.
constexpr uint64_t kPictureDwords = 4 + 5 + 6 + 61 + 26 + 10 + 6 + 6 + 7 + 16;
constexpr uint64_t kUnitDwords = 5;
constexpr uint32_t kMaxUnits = 256;   // a frame unit and a slice per macroblock row at most

bool valid_output(PixelFormat format) {
  return format == PixelFormat::Bgra8888 || format == PixelFormat::I420 || format == PixelFormat::Nv12 || format == PixelFormat::P010;
}
bool has_start_code(ConstByteView unit) { return unit.size() >= 4 && unit[0] == 0 && unit[1] == 0 && unit[2] == 1; }
bool intra_like(int type) { return type == vc1::kPictureI || type == vc1::kPictureBI; }
}  // namespace

// ---------------------------------------------------------------- the picture state

bool gen8_vc1_picture_from_headers(const vc1::SequenceHeader& seq, const vc1::PictureHeader& pic, Gen8Vc1Picture* out) {
  if (out == nullptr || pic.fcm != vc1::kFcmProgressive || pic.type < vc1::kPictureI || pic.type > vc1::kPictureBI) [[unlikely]] return false;
  if (pic.pq < 0 || pic.pq > 31 || pic.altpq < 0 || pic.altpq > 31 || pic.mvrange < 0 || pic.mvrange > 3 || pic.mv_table_index < 0 ||
      pic.mv_table_index > 7 || pic.cbptab < 0 || pic.cbptab > 7 || pic.dc_table_index < 0 || pic.dc_table_index > 1 ||
      pic.c_ac_table_index < 0 || pic.c_ac_table_index > 3 || pic.y_ac_table_index < 0 || pic.y_ac_table_index > 3) [[unlikely]]
    return false;
  const bool advanced = seq.profile == vc1::kAdvanced;
  const bool intra = intra_like(pic.type);
  const bool predicted = pic.type == vc1::kPictureP || pic.type == vc1::kPictureB;
  Gen8Vc1Picture p;
  p.implicit_quantizer = seq.quantizer_mode == vc1::kQuantFrameImplicit;
  p.interpolation_rounder = pic.rnd != 0;
  p.syncmarker = seq.resync_marker;
  p.loop_filter = seq.loop_filter;
  p.advanced_profile = advanced;
  p.picture_type = static_cast<uint8_t>(pic.type);   // the engine's numbers are the standard's: I 0, P 1, B 2, BI 3
  p.pquant = static_cast<uint8_t>(pic.pq);
  p.half_qp = pic.halfpq;
  p.pquant_uniform = pic.pquantizer;
  p.fast_uvmc = seq.fastuvmc;
  p.extended_mv_range = static_cast<uint8_t>(pic.mvrange);
  // BFRACTION as the scale factor of 8.4.5.4 (256 times the fraction, the standard's table): B pictures only.
  if (pic.type == vc1::kPictureB) {
    if (pic.bfraction < 0 || pic.bfraction > 255) [[unlikely]] return false;
    p.bscale_factor = static_cast<uint8_t>(pic.bfraction);
  }
  // Overlap smoothing (8.5): Simple and Main profile smooth every non-B picture with PQUANT of 9 or more; Advanced profile smooths P
  // pictures from PQUANT 9 and intra pictures from PQUANT 9 or as CONDOVER says.
  if (seq.overlap) {
    if (advanced) p.overlap_smoothing = (pic.type == vc1::kPictureP && pic.pq >= 9) ||
                                        (intra && (pic.pq >= 9 || pic.condover == vc1::kCondOverAll || pic.condover == vc1::kCondOverSelect));
    else p.overlap_smoothing = pic.pq >= 9 && pic.type != vc1::kPictureB;
  }
  p.condover = pic.condover == vc1::kCondOverAll ? 2 : pic.condover == vc1::kCondOverSelect ? 3 : 0;
  if (predicted) {
    // The motion-vector mode in force (the second one under intensity compensation): unified 1 one vector quarter sample, 2 half
    // sample, 3 half sample bilinear, 0 mixed; DW2's mode adds bit 3 for the bilinear filter and bit 0 for the fast chroma rounding.
    const int mode = pic.mv_mode == vc1::kMvIntensityComp ? pic.mv_mode2 : pic.mv_mode;
    p.unified_mv_mode = mode == vc1::kMv1Mv ? 1 : mode == vc1::kMv1MvHpel ? 2 : mode == vc1::kMv1MvHpelBilin ? 3 : 0;
    p.mv_mode = static_cast<uint8_t>((mode == vc1::kMv1MvHpelBilin ? 8u : 0u) | (seq.fastuvmc ? 1u : 0u));
  }
  // The quantiser variations (DQUANT, 7.1.1.31): 2 every edge macroblock at ALTPQUANT; 1 as DQPROFILE says.
  p.altpquant = static_cast<uint8_t>(pic.altpq);
  if (seq.dquant == 2) {
    p.altpquant_config = 1;
    p.altpquant_edge_mask = 0xf;
  } else if (seq.dquant == 1) {
    if (!pic.dquantfrm) {
      p.altpquant = 0;
    } else {
      p.altpquant_config = 1;
      switch (pic.dqprofile) {
        case vc1::kDqAllMbs: p.altpquant_config = pic.dqbilevel ? 3 : 2; break;
        case vc1::kDqFourEdges: p.altpquant_edge_mask = 0xf; break;
        case vc1::kDqDoubleEdges: p.altpquant_edge_mask = static_cast<uint8_t>(pic.dqsbedge == 3 ? 0x9u : (0x3u << (pic.dqsbedge & 3))); break;
        case vc1::kDqSingleEdge: p.altpquant_edge_mask = static_cast<uint8_t>(0x1u << (pic.dqsbedge & 3)); break;
        default: break;
      }
    }
  }
  // DW5 bits 30:24: forward (interlaced only), mvtype, skip, direct, overflags, acpred, fieldtx (interlaced only) coded raw.
  p.raw_coded = static_cast<uint8_t>((uint32_t{pic.mv_type_raw} << 5) | (uint32_t{pic.skip_raw} << 4) | (uint32_t{pic.direct_raw} << 3) |
                                     (uint32_t{pic.overflags_raw} << 2) | (uint32_t{pic.acpred_raw} << 1));
  p.mv_table = static_cast<uint8_t>(pic.mv_table_index);
  p.cbp_table = static_cast<uint8_t>(pic.cbptab);
  p.transform_dc_table = pic.dc_table_index != 0;
  p.transform_ac_uv = static_cast<uint8_t>(pic.c_ac_table_index);
  p.transform_ac_y = static_cast<uint8_t>(intra ? pic.y_ac_table_index : pic.c_ac_table_index);
  if (!intra) {
    // Without variable-sized transforms every block is 8x8, said as a picture-level type that the macroblocks do not change.
    p.transform_type_mb = seq.vstransform ? pic.ttmbf : true;
    const int tt = seq.vstransform ? pic.ttfrm : vc1::kTt8x8;
    p.transform_type = static_cast<uint8_t>(tt == vc1::kTt8x4 ? 1 : tt == vc1::kTt4x8 ? 2 : tt == vc1::kTt4x4 ? 3 : 0);
  }
  *out = p;
  return true;
}

bool gen8_vc1_pred_from_offload(const vc1::OffloadPicture& picture, Gen8Vc1PredPipe* out) {
  if (out == nullptr || picture.pic == nullptr) [[unlikely]] return false;
  Gen8Vc1PredPipe pred;
  const bool predicted = picture.pic->type == vc1::kPictureP || picture.pic->type == vc1::kPictureB;
  if (picture.ic_forward && predicted) {
    // A progressive reference: the single forward compensation with the header's LUMSCALE and LUMSHIFT (6 bits each).
    if (picture.ic_scale < 0 || picture.ic_scale > 63 || picture.ic_shift < 0 || picture.ic_shift > 63) [[unlikely]] return false;
    pred.single_forward = 1;
    pred.single_fwd.scale1 = static_cast<uint8_t>(picture.ic_scale);
    pred.single_fwd.shift1 = static_cast<uint8_t>(picture.ic_shift);
  }
  *out = pred;
  return true;
}

bool gen8_vc1_va_bitplane(const vc1::OffloadPicture& picture, uint32_t width_mbs, uint32_t height_mbs, ByteBuffer& out, bool* present) {
  if (picture.pic == nullptr || present == nullptr) [[unlikely]] return false;
  const vc1::PictureHeader& pic = *picture.pic;
  ArrayView<const uint8_t> planes[3];   // the planes behind bits 0, 1 and 2
  if (pic.type == vc1::kPictureP) {
    planes[1] = picture.skip_plane;
    planes[2] = picture.mv_type_plane;
  } else if (pic.type == vc1::kPictureB) {
    planes[0] = picture.direct_plane;
    planes[1] = picture.skip_plane;
  } else {
    planes[1] = picture.acpred_plane;
    planes[2] = picture.overflags_plane;
  }
  *present = !planes[0].empty() || !planes[1].empty() || !planes[2].empty();
  out.clear();
  if (!*present) return true;
  const uint64_t total = uint64_t{width_mbs} * height_mbs;
  for (const ArrayView<const uint8_t>& plane : planes)
    if (!plane.empty() && plane.size() < total) [[unlikely]] return false;
  if (!out.put_zeros((total + 1) / 2)) [[unlikely]] return false;
  ByteView bytes = out.writable_view();
  for (uint64_t i = 0; i < total; ++i) {
    uint32_t nibble = 0;
    for (uint32_t k = 0; k < 3; ++k)
      if (!planes[k].empty()) nibble |= uint32_t{planes[k][i] & 1u} << k;
    bytes[i / 2] = static_cast<uint8_t>(bytes[i / 2] | (nibble << ((i & 1) ? 0 : 4)));
  }
  return true;
}

// ---------------------------------------------------------------- the session

IntelGen8Vc1Decoder::IntelGen8Vc1Decoder(allocators::IAllocator& allocator, const SharedPointer<Gen8VideoShared>& shared, const DecoderConfig& config)
    : allocator_(allocator), shared_(shared), config_(config), core_(allocator, shared), cpu_(allocator), out_(allocator), slices_(allocator),
      pieces_(allocator), va_plane_(allocator) {
  for (int& t : picture_type_) t = -1;
}

IntelGen8Vc1Decoder::~IntelGen8Vc1Decoder() {
  core_.detach();   // the surfaces (release_engine) and the context go before the members do
}

bool IntelGen8Vc1Decoder::prepare() {
  if (config_.codec != VideoCodec::Vc1 || !valid_output(config_.output)) [[unlikely]] return false;
  if (!core_.attach(*this)) [[unlikely]] return false;
  cpu_.set_offload(this);
  if (!config_.codec_config.empty() && !cpu_.configure(config_.codec_config, config_.width, config_.height)) [[unlikely]] {
    cpu_.set_offload(nullptr);
    core_.detach();
    return false;
  }
  return true;
}

void IntelGen8Vc1Decoder::reset() {
  cpu_.reset();
  forget_pictures();
}

void IntelGen8Vc1Decoder::forget_pictures() {
  for (int& t : picture_type_) t = -1;
}

void IntelGen8Vc1Decoder::release_engine() { release_surfaces(); }

void IntelGen8Vc1Decoder::release_surfaces() {
  for (int i = 0; i < vc1::kPoolSize; ++i) {
    surfaces_[i].release();
    direct_mv_[i].release();
  }
  intra_row_.release();
  deblocking_row_.release();
  bsd_mpc_row_.release();
  bitplane_.release();
  forget_pictures();
  mb_width_ = mb_height_ = 0;
}

bool IntelGen8Vc1Decoder::accepts(const vc1::SequenceHeader& seq) {
  if (seq.interlace || seq.profile == vc1::kComplex) return false;   // (see the header: decoded on the CPU)
  if (seq.mb_width <= 0 || seq.mb_height <= 0 || static_cast<uint32_t>(seq.mb_width) > IntelGen8VideoDevice::kMaxWidthMbs ||
      static_cast<uint32_t>(seq.mb_height) > IntelGen8VideoDevice::kMaxHeightMbs)
    return false;
  Gen8VideoEngineLease lease(*shared_, core_);
  return lease.usable();
}

bool IntelGen8Vc1Decoder::decode_picture(const vc1::OffloadPicture& picture) {
  Gen8VideoEngineLease lease(*shared_, core_);
  if (!lease.usable()) [[unlikely]] {
    ++failed_;
    if (picture.slot >= 0 && picture.slot < vc1::kPoolSize) picture_type_[picture.slot] = -1;
    return false;
  }
  const bool skipped = picture.pic != nullptr && picture.pic->skipped;
  const MemStatus s = skipped ? copy_skipped(lease.gt(), picture) : decode_locked(lease.gt(), picture);
  if (s != MemStatus::Ok) [[unlikely]] {
    ++failed_;
    if (picture.slot >= 0 && picture.slot < vc1::kPoolSize) picture_type_[picture.slot] = -1;
    return false;
  }
  if (skipped) ++copied_;
  else ++decoded_;
  return true;
}

MemStatus IntelGen8Vc1Decoder::open_surfaces(IntelGen8Gt& gt, uint32_t mb_width, uint32_t mb_height) {
  if (mb_width == mb_width_ && mb_height == mb_height_) return MemStatus::Ok;
  release_surfaces();
  if (!intel_mfx::nv12_tiled_layout(mb_width * 16, mb_height * 16, &layout_)) [[unlikely]] return MemStatus::BadArgument;
  MemStatus s = gen8_mfx_scratch(Gen8MfxStandard::Vc1, mb_width, mb_height, false, &scratch_);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, intra_row_, scratch_.intra_row);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, deblocking_row_, scratch_.deblocking_row);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, bsd_mpc_row_, scratch_.bsd_mpc_row);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, bitplane_, scratch_.bitplane);
  if (s != MemStatus::Ok) [[unlikely]] {
    release_surfaces();
    return s;
  }
  mb_width_ = mb_width;
  mb_height_ = mb_height;
  return MemStatus::Ok;
}

// The skipped picture repeats the newer anchor: its surface becomes a byte copy of the anchor's (the same tiled layout).
MemStatus IntelGen8Vc1Decoder::copy_skipped(IntelGen8Gt& gt, const vc1::OffloadPicture& picture) {
  const int slot = picture.slot, source = picture.anchor_slot[1];
  if (slot < 0 || slot >= vc1::kPoolSize || source < 0 || source >= vc1::kPoolSize || source == slot) [[unlikely]] return MemStatus::BadArgument;
  if (picture_type_[source] < 0 || !surfaces_[source].valid()) [[unlikely]] return MemStatus::NotReady;
  const MemStatus s = core_.ensure_buffer(gt, surfaces_[slot], layout_.size);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  surfaces_[source].invalidate();
  ByteView to = surfaces_[slot].view();
  const ConstByteView from = surfaces_[source].view();
  if (to.size() < layout_.size || from.size() < layout_.size) [[unlikely]] return MemStatus::BadArgument;
  to.first(layout_.size).copy_from(from.first(layout_.size));
  surfaces_[slot].clean();
  picture_type_[slot] = kSkippedType;
  return MemStatus::Ok;
}

// The units without their start codes, one after another; each one's first macroblock as the engine counts it (the emulation-prevention
// bytes of an Advanced profile header included, 13.3 rule 4). A unit whose first row is not past the previous unit's covers no rows: the
// later one replaces it.
MemStatus IntelGen8Vc1Decoder::build_units(const vc1::OffloadPicture& picture, bool advanced) {
  const uint64_t n = picture.units.size();
  if (n == 0 || n > kMaxUnits || picture.unit_info.size() != n) [[unlikely]] return MemStatus::BadArgument;
  slices_.clear();
  pieces_.clear();
  uint64_t base = 0;
  for (uint64_t k = 0; k < n; ++k) {
    ConstByteView unit = picture.units[k];
    if (advanced && has_start_code(unit)) unit = unit.subview(4);
    const vc1::UnitInfo& info = picture.unit_info[k];
    uint32_t bits = 0;
    if (unit.empty() || info.start_row < 0 || static_cast<uint32_t>(info.start_row) >= mb_height_ || unit.size() > UINT32_MAX - base ||
        !gen8_vc1_macroblock_bit_offset(unit, info.mb_bit_offset, advanced, &bits) || (bits >> 3) >= unit.size()) [[unlikely]]
      return MemStatus::BadArgument;
    Gen8Vc1Slice s;
    s.offset = static_cast<uint32_t>(base);
    s.size = static_cast<uint32_t>(unit.size());
    s.macroblock_bits = bits;
    s.start_row = static_cast<uint32_t>(info.start_row);
    if (!slices_.empty() && s.start_row <= slices_[slices_.count() - 1].start_row) {
      if (s.start_row < slices_[slices_.count() - 1].start_row) [[unlikely]] return MemStatus::BadArgument;   // out of order
      slices_[slices_.count() - 1] = s;
    } else if (!slices_.push_back(s)) [[unlikely]] {
      return MemStatus::OutOfMemory;
    }
    if (!pieces_.push_back(unit)) [[unlikely]] return MemStatus::OutOfMemory;
    base += unit.size();
  }
  return MemStatus::Ok;
}

MemStatus IntelGen8Vc1Decoder::decode_locked(IntelGen8Gt& gt, const vc1::OffloadPicture& picture) {
  if (!picture.seq || !picture.pic || picture.slot < 0 || picture.slot >= vc1::kPoolSize) [[unlikely]] return MemStatus::BadArgument;
  const vc1::SequenceHeader& seq = *picture.seq;
  const vc1::PictureHeader& pic = *picture.pic;
  if (seq.mb_width <= 0 || seq.mb_height <= 0) [[unlikely]] return MemStatus::BadArgument;
  MemStatus s = open_surfaces(gt, static_cast<uint32_t>(seq.mb_width), static_cast<uint32_t>(seq.mb_height));
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint32_t width = mb_width_ * 16, height = mb_height_ * 16;
  const int slot = picture.slot;
  picture_type_[slot] = -1;

  // The references, decoded here: P from the forward one; B from both (BI predicts from none, 7.1.1.4).
  const auto reference = [&](int index, uint64_t* out) {
    if (index < 0) return true;
    if (index >= vc1::kPoolSize || picture_type_[index] < 0 || !surfaces_[index].valid()) return false;
    *out = surfaces_[index].ggtt();
    return true;
  };
  uint64_t forward = 0, backward = 0;
  if (!intra_like(pic.type) && (!reference(picture.forward_slot, &forward) || !reference(picture.backward_slot, &backward))) [[unlikely]]
    return MemStatus::NotReady;
  if ((pic.type == vc1::kPictureP && forward == 0) || (pic.type == vc1::kPictureB && (forward == 0 || backward == 0))) [[unlikely]]
    return MemStatus::NotReady;
  if ((s = core_.ensure_buffer(gt, surfaces_[slot], layout_.size)) != MemStatus::Ok) [[unlikely]] return s;

  Gen8Vc1Decode d;
  if (!gen8_vc1_picture_from_headers(seq, pic, &d.picture) || !gen8_vc1_pred_from_offload(picture, &d.pred)) [[unlikely]] return MemStatus::BadArgument;
  d.picture.width_mbs = mb_width_;
  d.picture.height_mbs = mb_height_;

  // Direct mode (13.3 rule 3): a P picture writes its vectors into its slot's buffer; a B picture reads its backward reference's when
  // that one is a P picture decoded here (an I picture or a skipped one has no vectors: the buffer is marked not valid).
  if (pic.type == vc1::kPictureP) {
    if ((s = core_.ensure_buffer(gt, direct_mv_[slot], scratch_.direct_mv)) != MemStatus::Ok) [[unlikely]] return s;
    d.direct_mv_write.address = direct_mv_[slot].ggtt();
  }
  if (pic.type == vc1::kPictureB && picture_type_[picture.backward_slot] == vc1::kPictureP && direct_mv_[picture.backward_slot].valid()) {
    d.direct_mv_read.address = direct_mv_[picture.backward_slot].ggtt();
    d.picture.dmv_surface_valid = true;
  }

  // The bit planes in the engine's layout (13.3 rule 2).
  bool planes = false;
  if (!gen8_vc1_va_bitplane(picture, mb_width_, mb_height_, va_plane_, &planes)) [[unlikely]] return MemStatus::BadArgument;
  if (planes) {
    if (!gen8_vc1_pack_bitplane(va_plane_.view(), mb_width_, mb_height_, false, bitplane_.view())) [[unlikely]] return MemStatus::BadArgument;
    bitplane_.clean();
    d.bitplane = bitplane_.ggtt();
  }
  d.picture.bitplane_present = planes;

  const bool advanced = seq.profile == vc1::kAdvanced;
  if ((s = build_units(picture, advanced)) != MemStatus::Ok) [[unlikely]] return s;
  uint64_t bytes = 0;
  if ((s = core_.upload_bitstream(gt, pieces_.view(), &bytes)) != MemStatus::Ok) [[unlikely]] return s;

  d.output = Gen8MfxSurface{0, width, height, layout_.pitch, Gen8MfxSurfaceFormat::Planar420, true, layout_.chroma_offset_rows, 0};
  d.output_address = surfaces_[slot].ggtt();
  d.references[0] = forward;
  d.references[1] = backward;
  d.bitstream = Gen8MfxAddress{core_.bitstream_ggtt(), 0};
  d.bitstream_end = core_.bitstream_ggtt() + core_.bitstream_buffer_bytes();
  d.intra_row = intra_row_.ggtt();
  d.deblocking_row = deblocking_row_.ggtt();
  d.bsd_mpc_row = bsd_mpc_row_.ggtt();
  d.slices = slices_.view();

  intel_mem::IntelMemCommandWriter w;
  if ((s = core_.begin_batch(gt, kPictureDwords + kUnitDwords * slices_.count(), &w)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = gen8_mfx_vc1_picture(w, d)) != MemStatus::Ok) [[unlikely]] return s;
  Gen8VideoStatusBlock status;
  if ((s = core_.run(gt, w, Gen8VideoStatusSet::Decode, &status)) != MemStatus::Ok) [[unlikely]] return s;
  uint32_t error_status = 0;
  if (status.value(Gen8VideoStatusRegister::MfdErrorStatus, &error_status) && error_status != 0) [[unlikely]] {
    ++error_reports_;
    last_error_status_ = error_status;
  }

  surfaces_[slot].invalidate();
  if (picture.stride[0] <= 0 || picture.stride[1] <= 0 || picture.stride[2] <= 0) [[unlikely]] return MemStatus::BadArgument;
  if (!intel_mfx::detile_nv12_to_planes(surfaces_[slot].view(), layout_, width, height, picture.plane[0], static_cast<uint32_t>(picture.stride[0]),
                                        picture.plane[1], static_cast<uint32_t>(picture.stride[1]), picture.plane[2],
                                        static_cast<uint32_t>(picture.stride[2]), 0, 1)) [[unlikely]]
    return MemStatus::BadArgument;
  picture_type_[slot] = pic.type;
  return MemStatus::Ok;
}

SubmitResult IntelGen8Vc1Decoder::submit(const VideoPacket& packet) {
  if (!core_.attached()) [[unlikely]] {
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

bool IntelGen8Vc1Decoder::receive(VideoFrame* frame) {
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

VideoFormat IntelGen8Vc1Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics IntelGen8Vc1Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_ + error_reports_;
  return s;
}

}  // namespace hardware::intel_gen8
