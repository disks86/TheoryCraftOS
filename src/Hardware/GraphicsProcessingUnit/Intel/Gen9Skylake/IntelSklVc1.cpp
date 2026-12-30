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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacket.hpp"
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

constexpr uint8_t kCodeField = 0x0C, kCodeSlice = 0x0B, kCodeFrame = 0x0D;

bool starts_with_start_code(ConstByteView unit) { return unit.size() >= 4 && unit[0] == 0 && unit[1] == 0 && unit[2] == 1; }

// A packet built in place (the generated field tables of the Commands companion), then copied into the job.
template <typename Command>
class LocalPacket {
 public:
  LocalPacket() { words_[0] = Command::kHeader | (Command::kDwords - Command::kBias); }
  void set(packet::Field f, uint64_t value) { ok_ = packet_set(ArrayView<uint32_t>(words_, Command::kDwords), f, value) && ok_; }
  bool ok() const { return ok_; }
  void emit(intel_mfx::DwordWriter& w) const {
    for (uint32_t word : words_) w.emit(word);
  }

 private:
  uint32_t words_[Command::kDwords] = {};
  bool ok_ = true;
};

// Unified MV Mode of MFD_VC1_LONG_PIC_STATE (1 one MV, 2 one MV half sample, 3 one MV half sample bilinear, 0 mixed) and the MV Mode
// field (8: the bilinear half sample filter, plus the fast chroma bit) for the motion vector mode of a picture.
uint32_t unified_mv_mode(int mode) {
  return mode == vc1::kMv1Mv ? 1u : mode == vc1::kMv1MvHpel ? 2u : mode == vc1::kMv1MvHpelBilin ? 3u : 0u;
}

// Overlap smoothing where the standard applies it (8.5): Advanced profile P pictures at PQUANT 9 and above, intra pictures at 9 and above
// or by CONDOVER.
bool advanced_overlap(const vc1::SequenceHeader& seq, const vc1::PictureHeader& h) {
  if (!seq.overlap) return false;
  if (h.type == vc1::kPictureP) return h.pq >= 9;
  if (h.type == vc1::kPictureI || h.type == vc1::kPictureBI) return h.pq >= 9 || h.condover == vc1::kCondOverAll || h.condover == vc1::kCondOverSelect;
  return false;
}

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

bool vc1_pack_planes(const ArrayView<const uint8_t> (&planes)[3], uint32_t width_mbs, uint32_t rows, uint32_t pitch, ByteView out) {
  if (pitch < (width_mbs + 1) / 2 || out.size() < uint64_t{pitch} * rows) [[unlikely]] return false;
  const uint64_t mbs = uint64_t{width_mbs} * rows;
  for (const ArrayView<const uint8_t>& plane : planes)
    if (!plane.empty() && plane.size() < mbs) [[unlikely]] return false;
  out.first(uint64_t{pitch} * rows).fill(0);
  for (uint32_t y = 0; y < rows; ++y) {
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

bool vc1_pack_bitplanes(const vc1::OffloadPicture& picture, uint32_t width_mbs, uint32_t height_mbs, uint32_t pitch, ByteView out) {
  if (!picture.pic) [[unlikely]] return false;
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
  return vc1_pack_planes(planes, width_mbs, height_mbs, pitch, out);
}

SklVc1RefFields vc1_reference_fields(int current, int forward, int backward, bool second_field, bool tff) {
  int top = forward, bottom = forward;
  if (second_field) {
    // The field of the first field's parity is this frame's own first field (the top one when the top field is first).
    if (tff) top = current;
    else bottom = current;
    if (forward < 0) top = bottom = current;
  }
  SklVc1RefFields r;
  r.slot[0] = top;
  r.slot[2] = bottom;
  r.slot[1] = backward >= 0 ? backward : top;
  r.slot[3] = backward >= 0 ? backward : bottom;
  return r;
}

IntelSklVc1Decoder::IntelSklVc1Decoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared,
                                       const DecoderConfig& config)
    : allocator_(allocator), shared_(shared), config_(config), session_(allocator, shared), cpu_(allocator), bits_(allocator),
      reader_(allocator), planes_{SklVc1Planes(allocator), SklVc1Planes(allocator)}, slice_planes_(allocator), units_(allocator),
      jobs_(allocator), out_(allocator) {}

// The session first: it drains the context and frees the surfaces (release_engine) before they would go by themselves.
IntelSklVc1Decoder::~IntelSklVc1Decoder() { session_.detach(); }

bool IntelSklVc1Decoder::prepare() {
  if (prepared_) return true;
  if (!jobs_.reserve(kMaxUnits) || !units_.reserve(kMaxUnits) || !reader_.init()) [[unlikely]] return false;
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
    s.direct_mv_bottom.release();
    s.forget();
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
  for (Surface& s : surfaces_) s.forget();
  last_refdist_ = 0;
}

bool IntelSklVc1Decoder::accepts(const vc1::SequenceHeader& seq) {
  const bool fits = seq.mb_width > 0 && seq.mb_height > 0 &&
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
  s.forget();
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
  // Not a P picture for the B pictures after it (no direct motion vectors), and no reference compensation of its own yet.
  Surface& here = surfaces_[picture.slot];
  const bool interlaced = surfaces_[source].interlaced;
  here.forget();
  here.type = here.field[0].type = here.field[1].type = kTypeSkipped;
  here.interlaced = interlaced;
  return true;
}

// The frame unit and the slice units one after the other in bits_ (each without its start code), with each unit's bitstream object:
// where its first macroblock is (Advanced profile: in the stored bytes, emulation prevention bytes included) and the rows it covers.
bool IntelSklVc1Decoder::build_units(const vc1::OffloadPicture& picture, uint64_t* count) {
  const uint64_t n = picture.units.size();
  if (n == 0 || n > kMaxUnits || picture.unit_info.size() != n) [[unlikely]] return false;
  units_.clear();
  for (uint64_t k = 0; k < n; ++k) {
    ConstByteView unit = picture.units[k];
    if (starts_with_start_code(unit)) unit = unit.subview(4);
    UnitRef u;
    u.stored = unit;
    u.start_row = picture.unit_info[k].start_row;
    u.mb_bits = picture.unit_info[k].mb_bit_offset;
    if (!units_.push_back(u)) [[unlikely]] return false;
  }
  return build_jobs(units_.view(), 0, height_mbs_, picture.seq->profile == vc1::kAdvanced, count);
}

bool IntelSklVc1Decoder::build_jobs(ArrayView<const UnitRef> units, uint32_t part, uint32_t rows, bool advanced, uint64_t* count) {
  bits_.clear();
  jobs_.clear();
  uint64_t base = 0;
  for (const UnitRef& u : units) {
    if (u.part != part) continue;
    const ConstByteView unit = u.stored;
    if (unit.empty() || unit.size() > SklVideoSession::kMaxBitstreamBytes - base || jobs_.count() >= kMaxUnits) [[unlikely]] return false;
    if (!bits_.append(unit)) [[unlikely]] return false;
    uint32_t bits = u.mb_bits;
    if (advanced && !vc1_stored_bit_offset(bits_.writable_view().subview(base, unit.size()), u.mb_bits, &bits)) [[unlikely]] return false;
    const uint64_t skip = bits >> 3;
    const uint32_t row = static_cast<uint32_t>(u.start_row);
    const bool rising = jobs_.empty() || row > jobs_[jobs_.count() - 1].first_row;
    if (skip >= unit.size() || u.start_row < 0 || row >= rows || !rising) [[unlikely]] return false;
    intel_mfx::Vc1BsdJob j;
    j.data_offset = static_cast<uint32_t>(base + skip);
    j.data_size = static_cast<uint32_t>(unit.size() - skip);
    j.bit_offset = bits & 7;
    j.first_row = row;
    if (!jobs_.push_back(j)) [[unlikely]] return false;
    base += unit.size();
  }
  const uint64_t n = jobs_.count();
  if (n == 0) [[unlikely]] return false;
  for (uint64_t k = 0; k < n; ++k) jobs_[k].next_row = k + 1 < n ? jobs_[k + 1].first_row : rows;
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

// ---- interlaced sequences ----------------------------------------------------------------------------------------------------------

// The units of an interlaced frame (or field pair) as this class reads them: the frame unit with the frame's (or first field's) header,
// each slice with its address and, when it repeats it, the picture header, and the field unit with the second field's header. A field
// pair's slices belong to the second field when their address is past the first field's rows (SLICE_ADDR counts on from them); they
// must follow its field unit. False for a damaged header, units out of order, a frame whose header disagrees with what the CPU decoder
// read up to UVSAMP, and a field pair without its second field (the CPU decoder decodes no first field alone).
bool IntelSklVc1Decoder::read_interlaced_units(const vc1::OffloadPicture& picture, uint32_t* parts) {
  const vc1::SequenceHeader& seq = *picture.seq;
  const vc1::PictureHeader& pic = *picture.pic;
  const uint64_t n = picture.units.size();
  if (n == 0 || n > kMaxUnits) [[unlikely]] return false;
  units_.clear();
  ConstByteView frame = picture.units[0];
  if (starts_with_start_code(frame)) {
    if (frame[3] != kCodeFrame) [[unlikely]] return false;
    frame = frame.subview(4);
  }
  uint32_t mb_bits = 0;
  if (!reader_.read_frame(seq, frame, last_refdist_, &headers_[0], &planes_[0], &mb_bits)) [[unlikely]] return false;
  const vc1::PictureHeader& h = headers_[0];
  const bool field = h.fcm == vc1::kFcmFieldInterlace;
  const bool agrees = h.fcm == pic.fcm && !h.skipped && h.tff == pic.tff && h.rnd == pic.rnd && h.uvsamp == pic.uvsamp &&
                      (field ? h.fptype == pic.fptype : h.type == pic.type);
  if (!agrees) [[unlikely]] return false;
  const uint32_t rows = field ? (height_mbs_ + 1) / 2 : height_mbs_;
  UnitRef first;
  first.stored = frame;
  if (!units_.push_back(first)) [[unlikely]] return false;
  units_[0].mb_bits = mb_bits;
  bool second = false;
  for (uint64_t k = 1; k < n; ++k) {
    const ConstByteView unit = picture.units[k];
    if (!starts_with_start_code(unit)) [[unlikely]] return false;
    const uint8_t code = unit[3];
    UnitRef u;
    u.stored = unit.subview(4);
    if (code == kCodeSlice) {
      vc1::PictureHeader repeated;
      uint32_t address = 0;
      if (!reader_.read_slice(seq, u.stored, last_refdist_, &repeated, &slice_planes_, &address, &u.mb_bits)) [[unlikely]] return false;
      const bool in_second = field && address >= rows;
      if (in_second != second || address >= (field ? 2 * rows : rows)) [[unlikely]] return false;
      u.part = second ? 1 : 0;
      u.start_row = static_cast<int>(second ? address - rows : address);
    } else if (code == kCodeField) {
      if (!field || second) [[unlikely]] return false;
      if (!reader_.read_second_field(seq, headers_[0], u.stored, &headers_[1], &planes_[1], &u.mb_bits)) [[unlikely]] return false;
      second = true;
      u.part = 1;
      u.start_row = 0;
    } else [[unlikely]] {
      return false;
    }
    if (!units_.push_back(u)) [[unlikely]] return false;
  }
  if (field && !second) [[unlikely]] return false;
  // REFDIST of a pair of I and P fields is what later B field pairs use (and 0 without REFDIST_FLAG).
  if (field) last_refdist_ = h.refdist;
  *parts = second ? 2 : 1;
  return true;
}

// Intensity compensation of the reference fields (8.3.8 and its interlaced forms: LUMSCALE and LUMSHIFT), kept with the surfaces the way the reference
// driver does: a progressive or interlaced frame P picture replaces what both fields of its forward reference had with one compensation;
// a P field adds one to each reference field INTCOMPFIELD names and the field refers to (both with NUMREF, else the one of REFFIELD),
// the top field's scale and shift first. A field can be compensated twice (by both fields of the next frame): the double form.
void IntelSklVc1Decoder::apply_intensity_compensation(const Part& part, const SklVc1RefFields& refs, uint32_t parity) {
  const vc1::PictureHeader& h = *part.h;
  auto add = [&](int slot, uint32_t p, int scale, int shift) {
    if (slot < 0 || static_cast<uint32_t>(slot) >= kSurfaces) return;
    FieldState& f = surfaces_[slot].field[p];
    const uint8_t s = static_cast<uint8_t>(scale & 63), t = static_cast<uint8_t>(shift & 63);
    if (!part.field) {
      f.ic_count = 1;
      f.ic_scale[0] = s;
      f.ic_shift[0] = t;
      return;
    }
    if (f.ic_count >= 2) return;
    f.ic_scale[f.ic_count] = s;
    f.ic_shift[f.ic_count] = t;
    ++f.ic_count;
  };
  if (!part.field) {
    add(refs.slot[0], 0, h.lumscale, h.lumshift);
    add(refs.slot[2], 1, h.lumscale, h.lumshift);
    return;
  }
  const uint32_t polarity = h.reffield ? parity : parity ^ 1u;
  for (uint32_t p = 0; p < 2; ++p) {
    if (!((h.intcompfield >> p) & 1) || (!h.numref && polarity != p)) continue;
    add(refs.slot[p == 0 ? 0 : 2], p, p ? h.lumscale2 : h.lumscale, p ? h.lumshift2 : h.lumshift);
  }
}

// One job of an interlaced sequence (a frame, or field `index` of a field pair), as Media 2.2 frames it.
IntelSklVc1Decoder::PartResult IntelSklVc1Decoder::run_part(IntelSklGt& gt, const vc1::OffloadPicture& picture, const Part& part, uint32_t index) {
  using namespace intel_mfx;
  using LongPic = packet::MfdVc1LongPicState;
  using Pred = packet::MfxVc1PredPipeState;
  const vc1::SequenceHeader& seq = *picture.seq;
  const vc1::PictureHeader& h = *part.h;
  const int slot = picture.slot;
  const int type = h.type;
  const bool intra = type == vc1::kPictureI || type == vc1::kPictureBI;
  const bool interlaced_frame = h.fcm == vc1::kFcmFrameInterlace;
  // The field's parity: the first field is the top one when TFF is set.
  const uint32_t parity = part.field ? ((h.tff ? 0u : 1u) ^ (part.second ? 1u : 0u)) : 0u;
  Surface& here = surfaces_[slot];
  if (!part.second) {
    // A new picture in the surface: what earlier pictures left with it (types, compensations, direct motion vectors) goes.
    here.forget();
    here.interlaced = h.fcm != vc1::kFcmProgressive;
  }
  if (part.field) {
    here.field[parity].type = type;
  } else {
    here.field[0].type = here.field[1].type = type;
  }

  // The references: a P frame or first field its forward anchor; the second P field of an I/P frame the anchor before its frame (the
  // CPU decoder names none for an intra frame); a B picture both anchors.
  int forward = picture.forward_slot;
  const bool second_p = part.second && type == vc1::kPictureP;
  if (second_p && forward < 0) forward = picture.anchor_slot[1];
  const int backward = type == vc1::kPictureB ? picture.backward_slot : -1;
  if ((type == vc1::kPictureP && forward < 0 && !second_p) || (type == vc1::kPictureB && (forward < 0 || backward < 0))) [[unlikely]] {
    return PartResult::Failed;
  }
  const SklVc1RefFields refs = vc1_reference_fields(slot, forward, backward, part.second, h.tff);
  uint64_t current = 0, ref_address[4] = {0, 0, 0, 0};
  if (!surface(gt, slot, &current)) [[unlikely]] return PartResult::Failed;
  if (!intra) {
    for (uint32_t i = 0; i < 4; ++i)
      if (refs.slot[i] < 0 || !surface(gt, refs.slot[i], &ref_address[i])) [[unlikely]] return PartResult::Failed;
  }
  if (type == vc1::kPictureP && h.use_ic) apply_intensity_compensation(part, refs, parity);

  // Direct motion vectors: a P picture (or field) writes its parity's buffer; a B picture reads the backward anchor's of its parity when a
  // P picture of that parity wrote it.
  uint64_t dmv_write = 0, dmv_read = 0;
  bool dmv_valid = false;
  if (type == vc1::kPictureP) {
    IntelSklClientBuffer& buffer = parity ? here.direct_mv_bottom : here.direct_mv;
    if (session_.ensure_buffer(gt, buffer, sizes_.direct_mv) != MemStatus::Ok) [[unlikely]] return PartResult::Failed;
    dmv_write = buffer.address();
    here.field[parity].dmv_written = true;
  } else if (type == vc1::kPictureB) {
    const Surface& back = surfaces_[backward];
    const IntelSklClientBuffer& buffer = parity ? back.direct_mv_bottom : back.direct_mv;
    dmv_valid = back.field[parity].type == vc1::kPictureP && back.field[parity].dmv_written && buffer.valid();
    dmv_read = dmv_valid ? buffer.address() : 0;
  }

  AvcBuffers b;
  b.mocs = mocs_field(kMocsIndexPageTable);   // 9.4/9.5: the page table's caching
  b.deblocking_enabled = seq.loop_filter;
  for (uint32_t i = 0; i < kMaxAvcReferenceFrames; ++i) b.reference_pictures[i] = intra ? 0 : ref_address[i % 4];
  if (session_.ensure_buffer(gt, intra_row_, sizes_.intra_row_store) != MemStatus::Ok ||
      session_.ensure_buffer(gt, deblocking_row_, sizes_.deblocking_row_store) != MemStatus::Ok ||
      session_.ensure_buffer(gt, bsd_mpc_, sizes_.bsd_mpc_row_store) != MemStatus::Ok) [[unlikely]] {
    return PartResult::Failed;
  }
  b.current_picture = current;
  b.intra_row_store = intra_row_.address();
  b.deblocking_row_store = deblocking_row_.address();
  b.bsd_mpc_row_store = bsd_mpc_.address();
  const bool bitplanes = !part.planes[0].empty() || !part.planes[1].empty() || !part.planes[2].empty();
  if (bitplanes) {
    if (session_.ensure_buffer(gt, bitplane_, sizes_.bitplane) != MemStatus::Ok) [[unlikely]] return PartResult::Failed;
    if (!vc1_pack_planes(part.planes, width_mbs_, part.rows, sizes_.bitplane_pitch, bitplane_.view())) [[unlikely]] return PartResult::Failed;
    bitplane_.clean();
    b.bitplane_read = bitplane_.address();
  }

  uint64_t unit_count = 0;
  if (!build_jobs(units_.view(), index, part.rows, true, &unit_count)) [[unlikely]] return PartResult::Failed;
  const ConstByteView whole = bits_.view();
  uint64_t bytes = 0;
  if (session_.upload_bitstream(gt, ArrayView<const ConstByteView>(&whole, 1), &bytes) != MemStatus::Ok) [[unlikely]] return PartResult::Failed;
  b.bitstream = session_.bitstream_address();

  // MFD_VC1_LONG_PIC_STATE: everything the header says.
  const int mode = h.mv_mode == vc1::kMvIntensityComp ? h.mv_mode2 : h.mv_mode;
  const bool inter = type == vc1::kPictureP || type == vc1::kPictureB;
  const bool unified = inter && !interlaced_frame;   // (an interlaced frame's vectors have no picture-level mode)
  LocalPacket<LongPic> lp;
  lp.set(LongPic::kPictureWidthInMbs, width_mbs_ - 1);
  lp.set(LongPic::kPictureHeightInMbs, part.rows - 1);
  lp.set(LongPic::kVc1Profile, LongPic::kVc1ProfileAdvancedProfile);
  lp.set(LongPic::kSecondField, part.second);
  lp.set(LongPic::kOverlapSmoothingEnable, advanced_overlap(seq, h));
  lp.set(LongPic::kLoopFilterEnable, seq.loop_filter);
  lp.set(LongPic::kMvMode, unified ? (mode == vc1::kMv1MvHpelBilin ? 8u : 0u) | (seq.fastuvmc ? 1u : 0u) : 0u);
  lp.set(LongPic::kSyncMarker, seq.resync_marker);
  lp.set(LongPic::kInterpolationRounderControl, static_cast<uint32_t>(h.rnd & 1));
  lp.set(LongPic::kImplicitQuantizer, seq.quantizer_mode == vc1::kQuantFrameImplicit);
  lp.set(LongPic::kDmvSurfaceValid, dmv_valid);
  lp.set(LongPic::kBitplaneBufferPitch, sizes_.bitplane_pitch - 1);
  if (type == vc1::kPictureB && h.bfraction_index >= 0 && h.bfraction_index < 21) lp.set(LongPic::kBScaleFactor, kBScaleFactor[h.bfraction_index]);
  lp.set(LongPic::kPqValue, static_cast<uint32_t>(h.pq));
  const uint32_t fcm = h.fcm == vc1::kFcmProgressive ? 0u : interlaced_frame ? 1u : (h.tff ? 2u : 3u);
  lp.set(LongPic::kFrameCodingMode, fcm);
  // A field's picture type is FPTYPE (the engine takes the field's own from it and the second field bit), a frame's its type.
  lp.set(LongPic::kPictureType, part.field ? static_cast<uint32_t>(h.fptype & 7) : static_cast<uint32_t>(type));
  lp.set(LongPic::kCondover, h.condover == vc1::kCondOverAll ? 2u : h.condover == vc1::kCondOverSelect ? 3u : 0u);
  lp.set(LongPic::kPqUniform, h.pquantizer);
  lp.set(LongPic::kHalfQp, h.halfpq);
  uint32_t alt_pq = static_cast<uint32_t>(h.altpq), alt_config = 0, alt_mask = 0;
  if (seq.dquant == 2) {
    alt_config = 1;
    alt_mask = 0xF;
  } else if (seq.dquant == 1) {
    if (!h.dquantfrm) {
      alt_pq = 0;
    } else if (h.dqprofile == vc1::kDqAllMbs) {
      alt_config = h.dqbilevel ? 3 : 2;
    } else {
      alt_config = 1;
      if (h.dqprofile == vc1::kDqFourEdges) alt_mask = 0xF;
      else if (h.dqprofile == vc1::kDqDoubleEdges) alt_mask = h.dqsbedge == 3 ? 0x9u : (0x3u << h.dqsbedge);
      else alt_mask = 0x1u << h.dqsbedge;
    }
  } else {
    alt_pq = 0;
  }
  lp.set(LongPic::kAlternativePqValue, alt_pq & 31);
  lp.set(LongPic::kAlternativePqConfiguration, alt_config);
  lp.set(LongPic::kAlternativePqEdgeMask, alt_mask & 0xF);
  lp.set(LongPic::kExtendedMvRange, static_cast<uint32_t>(h.mvrange & 3));
  lp.set(LongPic::kExtendedDmvRange, static_cast<uint32_t>(h.dmvrange & 3));
  if (part.field) {
    // The reference distances of a field pair: REFDIST for I and P fields, FRFD and BRFD (from REFDIST and BFRACTION) for B fields.
    const bool b_field = type == vc1::kPictureB || type == vc1::kPictureBI;
    lp.set(LongPic::kForwardReferenceDistance, static_cast<uint32_t>((b_field ? h.frfd : h.refdist) & 15));
    lp.set(LongPic::kBackwardReferenceDistance, b_field ? static_cast<uint32_t>(h.brfd & 15) : 0u);
    lp.set(LongPic::kNumberOfReferences, type == vc1::kPictureB ? 1u : static_cast<uint32_t>(type == vc1::kPictureP && h.numref));
    // One reference field: REFFIELD 0 is the field of the other parity (the temporally closest), 1 the one of the same parity.
    if (type == vc1::kPictureP && !h.numref) lp.set(LongPic::kReferenceFieldPicturePolarity, h.reffield ? parity : parity ^ 1u);
  }
  lp.set(LongPic::kFastUvMotionCompensation, seq.fastuvmc);
  lp.set(LongPic::kFourMvSwitch, interlaced_frame && type == vc1::kPictureP && h.fourmvswitch);
  if (unified) lp.set(LongPic::kUnifiedMvMode, unified_mv_mode(mode));
  const bool progressive = h.fcm == vc1::kFcmProgressive;
  lp.set(LongPic::kCodedBlockPatternTable, static_cast<uint32_t>((progressive ? h.cbptab : h.icbptab) & 7));
  lp.set(LongPic::kIntraTransformDcTable, static_cast<uint32_t>(h.dc_table_index & 1));
  lp.set(LongPic::kPictureLevelTransformChromaAcCodingSetIndex, static_cast<uint32_t>(h.c_ac_table_index & 3));
  lp.set(LongPic::kPictureLevelTransformLumaAcCodingSetIndex, static_cast<uint32_t>((intra ? h.y_ac_table_index : h.c_ac_table_index) & 3));
  if (!progressive) {
    lp.set(LongPic::kMbModeTable, static_cast<uint32_t>(h.mbmodetab & 7));
    lp.set(LongPic::kN2MvBlockPatternTable, static_cast<uint32_t>(h.twomvbptab & 3));
    lp.set(LongPic::kN4MvBlockPatternTable, static_cast<uint32_t>(h.fourmvbptab & 3));
  }
  lp.set(LongPic::kMvTable, static_cast<uint32_t>((progressive ? h.mv_table_index : h.imvtab) & 7));
  if (!intra) {
    // Without variable-sized transform coding every block uses the 8x8 transform; the engine is told so.
    lp.set(LongPic::kMbTransformType, seq.vstransform ? h.ttmbf : true);
    const int tt = seq.vstransform ? h.ttfrm : vc1::kTt8x8;
    lp.set(LongPic::kPictureLevelTransformType, tt == vc1::kTt8x4 ? 1u : tt == vc1::kTt4x8 ? 2u : tt == vc1::kTt4x4 ? 3u : 0u);
  }
  lp.set(LongPic::kFieldtxRaw, h.fieldtx_raw);
  lp.set(LongPic::kAcpredRaw, h.acpred_raw);
  lp.set(LongPic::kOverflagsRaw, h.overflags_raw);
  lp.set(LongPic::kDirectmbRaw, h.direct_raw);
  lp.set(LongPic::kSkipmbRaw, h.skip_raw);
  lp.set(LongPic::kMvtypembRaw, h.mv_type_raw);
  lp.set(LongPic::kForwardmbRaw, h.forward_raw);
  lp.set(LongPic::kBitplaneBufferPresent, bitplanes);

  // MFX_VC1_PRED_PIPE_STATE: the compensations of the forward reference fields (single, and double for a field compensated twice) and
  // of the backward ones (single), and which references are interlaced (their boundaries are replicated by field). The top fields are
  // the first of each pair of fields, the bottom ones (interlaced pictures only) the second.
  LocalPacket<Pred> pp;
  if (inter) {
    const bool both = h.fcm != vc1::kFcmProgressive;
    uint32_t single_fwd = 0, double_fwd = 0, single_bwd = 0, replication = 0;
    const FieldState& ft = surfaces_[refs.slot[0]].field[0];
    single_fwd |= ft.ic_count > 0 ? 1u : 0u;
    double_fwd |= ft.ic_count > 1 ? 1u : 0u;
    pp.set(Pred::kLumscale1SingleFwd, ft.ic_scale[0]);
    pp.set(Pred::kLumshift1SingleFwd, ft.ic_shift[0]);
    pp.set(Pred::kLumscale1DoubleFwd, ft.ic_scale[1]);
    pp.set(Pred::kLumshift1DoubleFwd, ft.ic_shift[1]);
    replication |= surfaces_[refs.slot[0]].interlaced ? 1u : 0u;
    if (both) {
      const FieldState& fb = surfaces_[refs.slot[2]].field[1];
      single_fwd |= fb.ic_count > 0 ? 2u : 0u;
      double_fwd |= fb.ic_count > 1 ? 2u : 0u;
      pp.set(Pred::kLumscale2SingleFwd, fb.ic_scale[0]);
      pp.set(Pred::kLumshift2SingleFwd, fb.ic_shift[0]);
      pp.set(Pred::kLumscale2DoubleFwd, fb.ic_scale[1]);
      pp.set(Pred::kLumshift2DoubleFwd, fb.ic_shift[1]);
      replication |= surfaces_[refs.slot[2]].interlaced ? 4u : 0u;
    }
    if (type == vc1::kPictureB) {
      const FieldState& bt = surfaces_[refs.slot[1]].field[0];
      single_bwd |= bt.ic_count > 0 ? 1u : 0u;
      pp.set(Pred::kLumscale1SingleBwd, bt.ic_scale[0]);
      pp.set(Pred::kLumshift1SingleBwd, bt.ic_shift[0]);
      replication |= surfaces_[refs.slot[1]].interlaced ? 2u : 0u;
      if (both) {
        const FieldState& bb = surfaces_[refs.slot[3]].field[1];
        single_bwd |= bb.ic_count > 0 ? 2u : 0u;
        pp.set(Pred::kLumscale2SingleBwd, bb.ic_scale[0]);
        pp.set(Pred::kLumshift2SingleBwd, bb.ic_shift[0]);
        replication |= surfaces_[refs.slot[3]].interlaced ? 8u : 0u;
      }
    }
    pp.set(Pred::kVinIntensitycompSingleFwden, single_fwd);
    pp.set(Pred::kVinIntensitycompDoubleFwden, double_fwd);
    pp.set(Pred::kVinIntensitycompSingleBwden, single_bwd);
    pp.set(Pred::kReferenceFrameBoundaryReplicationMode, replication);
  }
  if (!lp.ok() || !pp.ok()) [[unlikely]] return PartResult::Failed;

  ArrayView<uint32_t> space;
  if (session_.begin_batch(gt, kFixedJobDwords + unit_count * kUnitDwords, &space) != MemStatus::Ok) [[unlikely]] return PartResult::Failed;
  DwordWriter w(space);
  emit_mi_flush(w);
  emit_pipe_mode_select(w, kFormatVc1, /*post_deblocking_output=*/seq.loop_filter, /*pre_deblocking_output=*/!seq.loop_filter);
  emit_surface_state(w, width_mbs_ * 16, height_mbs_ * 16, layout_);
  emit_pipe_buf_addr_state(w, b);
  emit_bsp_buf_base_addr_state(w, b);
  lp.emit(w);
  pp.emit(w);
  emit_vc1_directmode_state(w, dmv_write, dmv_read, b.mocs);
  emit_ind_obj_base_addr_state(w, b.bitstream, b.mocs);
  for (uint64_t k = 0; k < unit_count; ++k) emit_vc1_bsd_object(w, jobs_[k]);
  if (!w.ok()) [[unlikely]] return PartResult::Failed;

  SklDecodeStatus status;
  const MemStatus st = session_.run(gt, w.count(), &status);
  if (st == MemStatus::Timeout) [[unlikely]] return PartResult::Timeout;   // the engine may still write the surfaces: left alone
  if (st != MemStatus::Ok) [[unlikely]] return PartResult::Failed;
  last_status_ = status;
  if (status.error_flags != 0) ++flagged_;   // the engine concealed what it could not decode; the picture is kept
  return PartResult::Ok;
}

bool IntelSklVc1Decoder::interlaced_picture(IntelSklGt& gt, const vc1::OffloadPicture& picture) {
  // An earlier picture that timed out still owns the memory: nothing of it is touched (not even greyed) until the GT ended it.
  if (session_.quiescent() != MemStatus::Ok) [[unlikely]] return false;
  const vc1::SequenceHeader& seq = *picture.seq;
  const vc1::PictureHeader& pic = *picture.pic;
  if (!open_surfaces(static_cast<uint32_t>(seq.mb_width), static_cast<uint32_t>(seq.mb_height))) [[unlikely]] return false;
  const int slot = picture.slot;
  Part parts[2];
  uint32_t count = 1;
  if (pic.fcm == vc1::kFcmProgressive) {
    // A progressive picture of an interlaced sequence: the CPU decoder read all of it, the bit planes included.
    uint64_t n = 0;
    if (!build_units(picture, &n)) [[unlikely]] {
      grey(slot);
      return false;
    }
    parts[0].h = &pic;
    parts[0].rows = height_mbs_;
    if (pic.type == vc1::kPictureP) {
      parts[0].planes[1] = picture.skip_plane;
      parts[0].planes[2] = picture.mv_type_plane;
    } else if (pic.type == vc1::kPictureB) {
      parts[0].planes[0] = picture.direct_plane;
      parts[0].planes[1] = picture.skip_plane;
    } else {
      parts[0].planes[1] = picture.acpred_plane;
      parts[0].planes[2] = picture.overflags_plane;
    }
  } else {
    if (!read_interlaced_units(picture, &count)) [[unlikely]] {
      grey(slot);
      return false;
    }
    const bool field = headers_[0].fcm == vc1::kFcmFieldInterlace;
    for (uint32_t i = 0; i < count; ++i) {
      parts[i].h = &headers_[i];
      parts[i].field = field;
      parts[i].second = i == 1;
      parts[i].rows = field ? (height_mbs_ + 1) / 2 : height_mbs_;
      for (uint32_t k = 0; k < 3; ++k) parts[i].planes[k] = planes_[i].view(k);
    }
  }
  for (uint32_t i = 0; i < count; ++i) {
    const PartResult r = run_part(gt, picture, parts[i], i);
    if (r == PartResult::Timeout) [[unlikely]] return false;
    if (r != PartResult::Ok) [[unlikely]] {
      grey(slot);
      return false;
    }
  }
  surfaces_[slot].type = pic.type;
  if (!read_back(slot, picture)) [[unlikely]] {
    grey(slot);
    return false;
  }
  return true;
}

bool IntelSklVc1Decoder::engine_picture(IntelSklGt& gt, const vc1::OffloadPicture& picture) {
  using namespace intel_mfx;
  if (!picture.seq || !picture.pic || picture.slot < 0 || static_cast<uint32_t>(picture.slot) >= kSurfaces) [[unlikely]] return false;
  if (picture.seq->interlace) return interlaced_picture(gt, picture);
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
