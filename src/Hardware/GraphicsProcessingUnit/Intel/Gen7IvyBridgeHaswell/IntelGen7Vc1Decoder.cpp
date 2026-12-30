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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Vc1Decoder.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

// The picture state's MV mode numbering (the field's enumeration) of the CPU decoder's motion vector modes.
uint32_t unified_mv_mode(int mode) {
  switch (mode) {
    case vc1::kMv1Mv: return 1;
    case vc1::kMv1MvHpel: return 2;
    case vc1::kMv1MvHpelBilin: return 3;
    default: return 0;   // mixed
  }
}

// TTFRM as the CPU decoder keeps it (a transform type) back to the field's 2-bit code; -1 for a type that is not a frame-level one.
int frame_transform(int tt) {
  switch (tt) {
    case vc1::kTt8x8: return 0;
    case vc1::kTt8x4: return 1;
    case vc1::kTt4x8: return 2;
    case vc1::kTt4x4: return 3;
    default: return -1;
  }
}

bool is_start_code(ConstByteView unit) { return unit.size() >= 4 && unit[0] == 0 && unit[1] == 0 && unit[2] == 1; }

}  // namespace

bool gen7_vc1_picture(const vc1::SequenceHeader& seq, const vc1::PictureHeader& pic, bool planes_present, Vc1Picture* out) {
  if (pic.fcm != vc1::kFcmProgressive || seq.rangered || pic.rangeredfrm) [[unlikely]] return false;
  if (seq.mb_width <= 0 || seq.mb_height <= 0 || seq.mb_width > int(mfx::kMaxMbs) || seq.mb_height > int(mfx::kMaxMbs)) [[unlikely]] return false;
  if (pic.type < vc1::kPictureI || pic.type > vc1::kPictureBI) [[unlikely]] return false;
  Vc1Picture p;
  p.width_mbs = uint32_t(seq.mb_width);
  p.height_mbs = uint32_t(seq.mb_height);
  p.advanced = seq.profile == vc1::kAdvanced;
  p.fcm = Vc1Fcm::Progressive;
  p.sync_marker = seq.resync_marker;
  p.implicit_quantizer = seq.quantizer_mode == vc1::kQuantFrameImplicit;
  p.fast_uvmc = seq.fastuvmc;
  p.rounding = (pic.rnd & 1) != 0;
  if (pic.skipped) {
    // A skipped picture: a P picture whose macroblocks the bit plane marks skipped; the pre-deblocking output and nothing coded.
    p.type = Vc1PictureType::Skipped;
    p.bitplane_present = true;
    p.mb_transform_type = true;
    *out = p;
    return true;
  }
  p.type = Vc1PictureType(pic.type);
  const bool intra = pic.type == vc1::kPictureI || pic.type == vc1::kPictureBI;
  const bool inter = pic.type == vc1::kPictureP || pic.type == vc1::kPictureB;
  p.loop_filter = seq.loop_filter;
  p.pq = uint32_t(pic.pq);
  p.pq_uniform = pic.pquantizer;
  p.half_qp = pic.halfpq;
  p.condover = pic.condover == vc1::kCondOverAll ? 2u : pic.condover == vc1::kCondOverSelect ? 3u : 0u;
  p.extended_mv_range = uint32_t(pic.mvrange);
  p.extended_dmv_range = uint32_t(pic.dmvrange);
  // The B fraction as a scale of 256 (the CPU decoder's BFRACTION table gives it so).
  if (pic.type == vc1::kPictureB && pic.bfraction > 0 && pic.bfraction < 256) p.b_scale_factor = uint32_t(pic.bfraction);
  // Overlap smoothing (8.5): the Advanced profile smooths P pictures at PQUANT 9 and above, and I and BI pictures then or when CONDOVER
  // selects it; Simple and Main every picture but B at PQUANT 9 and above.
  if (seq.overlap) {
    if (p.advanced) {
      p.overlap = (pic.type == vc1::kPictureP && pic.pq >= 9) ||
                  (intra && (pic.pq >= 9 || pic.condover == vc1::kCondOverAll || pic.condover == vc1::kCondOverSelect));
    } else {
      p.overlap = pic.pq >= 9 && pic.type != vc1::kPictureB;
    }
  }
  if (inter) {
    const int mode = pic.mv_mode == vc1::kMvIntensityComp ? pic.mv_mode2 : pic.mv_mode;
    p.unified_mv_mode = unified_mv_mode(mode);
    p.interpolation = (mode == vc1::kMv1MvHpelBilin ? 8u : 0u) | (seq.fastuvmc ? 1u : 0u);
  }
  // The quantizer within the picture (VOPDQUANT): DQUANT 2 changes it on every edge; DQUANT 1 as DQUANTFRM and DQPROFILE say.
  p.alt_pq = uint32_t(pic.altpq);
  if (seq.dquant == 2) {
    p.alt_pq_config = 1;
    p.alt_pq_edge_mask = 0xF;
  } else if (seq.dquant == 1) {
    if (!pic.dquantfrm) {
      p.alt_pq = 0;
    } else {
      p.alt_pq_config = 1;
      switch (pic.dqprofile) {
        case vc1::kDqAllMbs: p.alt_pq_config = pic.dqbilevel ? 3u : 2u; break;
        case vc1::kDqFourEdges: p.alt_pq_edge_mask = 0xF; break;
        case vc1::kDqDoubleEdges: p.alt_pq_edge_mask = pic.dqsbedge == 3 ? 0x9u : (0x3u << pic.dqsbedge); break;
        case vc1::kDqSingleEdge: p.alt_pq_edge_mask = 0x1u << pic.dqsbedge; break;
        default: break;
      }
    }
  } else {
    p.alt_pq = 0;
  }
  p.cbp_table = uint32_t(pic.cbptab);
  p.intra_dc_table = uint32_t(pic.dc_table_index);
  p.chroma_ac_set = uint32_t(pic.c_ac_table_index);
  p.luma_ac_set = uint32_t(intra ? pic.y_ac_table_index : pic.c_ac_table_index);
  p.mv_table = uint32_t(pic.mv_table_index);
  // Intra blocks, and every block without variable-sized transforms, are 8x8: the state says so with one transform type for the
  // picture (TTMBF set, TTFRM 8x8).
  const bool vst = seq.vstransform && !intra;
  const int tt = frame_transform(vst ? pic.ttfrm : vc1::kTt8x8);
  if (tt < 0) [[unlikely]] return false;
  p.mb_transform_type = vst ? pic.ttmbf : true;
  p.picture_transform_type = uint32_t(tt);
  p.raw_fieldtx = pic.fieldtx_raw;
  p.raw_acpred = pic.acpred_raw;
  p.raw_overflags = pic.overflags_raw;
  p.raw_direct = pic.direct_raw;
  p.raw_skip = pic.skip_raw;
  p.raw_mvtype = pic.mv_type_raw;
  p.raw_forward = pic.forward_raw;
  p.bitplane_present = planes_present;
  *out = p;
  return true;
}

IntelGen7Vc1Decoder::IntelGen7Vc1Decoder(const SharedPointer<IntelGen7VideoEngine>& engine, const DecoderConfig& config)
    : owner_(engine), engine_(*engine.get()), config_(config), cpu_(engine->allocator()), slices_(engine->allocator()), out_(engine->allocator()) {}

IntelGen7Vc1Decoder::~IntelGen7Vc1Decoder() {
  cpu_.set_offload(nullptr);
  release_buffers();
}

bool IntelGen7Vc1Decoder::prepare() {
  if (!engine_.usable()) [[unlikely]] return false;
  cpu_.set_offload(this);
  prepared_ = true;
  // (the CPU decoder asks accepts() while it takes the sequence header, so the session must be prepared by then)
  if (!config_.codec_config.empty() && !cpu_.configure(config_.codec_config, config_.width, config_.height)) [[unlikely]] {
    prepared_ = false;
    cpu_.set_offload(nullptr);
    return false;
  }
  return true;
}

void IntelGen7Vc1Decoder::release_buffers() {
  for (int i = 0; i < vc1::kPoolSize; ++i) {
    engine_.release(surfaces_[i]);
    engine_.release(direct_mv_[i]);
    engine_picture_[i] = false;
    state_[i] = Vc1SurfaceState{};
  }
  engine_.release(intra_row_);
  engine_.release(deblocking_row_);
  engine_.release(bsd_mpc_);
  engine_.release(bitplane_);
  engine_.release(bitstream_);
  engine_.release(batch_);
  width_mbs_ = height_mbs_ = 0;
}

bool IntelGen7Vc1Decoder::accepts(const vc1::SequenceHeader& seq) {
  if (!prepared_ || !engine_.usable() || seq.interlace || seq.rangered) return false;
  return seq.mb_width > 0 && seq.mb_height > 0 && seq.mb_width <= int(mfx::kMaxMbs) && seq.mb_height <= int(mfx::kMaxMbs);
}

bool IntelGen7Vc1Decoder::open_stream(uint32_t width_mbs, uint32_t height_mbs) {
  if (width_mbs == width_mbs_ && height_mbs == height_mbs_) return true;
  release_buffers();
  if (!gen7_nv12_layout(width_mbs * 16u, height_mbs * 16u, &layout_) ||
      !mfx_scratch_sizes(MfxCodec::Vc1, engine_.variant(), width_mbs, height_mbs, false, &sizes_)) [[unlikely]]
    return false;
  Gen7VideoFailure f = Gen7VideoFailure::None;
  if (!engine_.allocate(intra_row_, sizes_.intra_row, &f) || !engine_.allocate(deblocking_row_, sizes_.deblocking_row, &f) ||
      !engine_.allocate(bsd_mpc_, sizes_.bsd_mpc_row, &f) || !engine_.allocate(bitplane_, sizes_.bitplane, &f)) [[unlikely]] {
    last_failure_ = f;
    release_buffers();
    return false;
  }
  width_mbs_ = width_mbs;
  height_mbs_ = height_mbs;
  return true;
}

bool IntelGen7Vc1Decoder::failed(Gen7VideoFailure failure, int slot) {
  last_failure_ = failure;
  ++failed_;
  if (slot >= 0 && slot < vc1::kPoolSize) {
    engine_picture_[slot] = false;
    state_[slot] = Vc1SurfaceState{};
  }
  return false;
}

// The frame and its slices one after the other in the bitstream buffer, each from its first macroblock's byte on as the engine is to
// read it (vc1_engine_unit(), step 5; the macroblock positions count from the first bit after the start code); 64 zero bytes behind.
bool IntelGen7Vc1Decoder::fill_bitstream(const vc1::OffloadPicture& o, bool advanced) {
  uint64_t total = kBitstreamPadding;
  for (const ConstByteView& u : o.units) {
    const uint64_t bound = vc1_engine_unit_bound(u.size());
    if (bound > (1u << 24) - total) [[unlikely]] {
      last_failure_ = Gen7VideoFailure::TooLarge;
      return false;
    }
    total += bound;
  }
  Gen7VideoFailure f = Gen7VideoFailure::None;
  if (!engine_.ensure(bitstream_, total, &f)) [[unlikely]] {
    last_failure_ = f;
    return false;
  }
  slices_.clear();
  if (!slices_.reserve(o.units.size())) [[unlikely]] {
    last_failure_ = Gen7VideoFailure::OutOfMemory;
    return false;
  }
  const ByteView bits = bitstream_.view();
  uint64_t at = 0;
  for (uint64_t k = 0; k < o.units.size(); ++k) {
    ConstByteView unit = o.units[k];
    if (advanced && is_start_code(unit)) unit = unit.subview(4);
    const vc1::UnitInfo& info = o.unit_info[k];
    Vc1Slice s;
    uint32_t written = 0;
    if (unit.empty() || info.start_row < 0 ||
        !vc1_engine_unit(unit, info.mb_bit_offset, advanced, bits.subview(at, vc1_engine_unit_bound(unit.size())), &written, &s.mb_bit_offset))
        [[unlikely]] {
      last_failure_ = Gen7VideoFailure::Refused;
      return false;
    }
    s.data_offset = uint32_t(at);
    s.data_size = written;
    s.start_row = uint32_t(info.start_row);
    if (!slices_.push_back(s)) [[unlikely]] {
      last_failure_ = Gen7VideoFailure::OutOfMemory;
      return false;
    }
    at += written;
  }
  bits.subview(at, kBitstreamPadding).fill(0);
  return true;
}

bool IntelGen7Vc1Decoder::decode_picture(const vc1::OffloadPicture& o) {
  if (o.seq == nullptr || o.pic == nullptr || o.slot < 0 || o.slot >= vc1::kPoolSize) [[unlikely]] return failed(Gen7VideoFailure::Refused, -1);
  if (!engine_.usable()) [[unlikely]] return failed(Gen7VideoFailure::NotReady, o.slot);
  const vc1::SequenceHeader& seq = *o.seq;
  const vc1::PictureHeader& pic = *o.pic;
  if (seq.mb_width <= 0 || seq.mb_height <= 0) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);
  if (!open_stream(uint32_t(seq.mb_width), uint32_t(seq.mb_height))) [[unlikely]]
    return failed(last_failure_ == Gen7VideoFailure::None ? Gen7VideoFailure::Refused : last_failure_, o.slot);
  const bool advanced = seq.profile == vc1::kAdvanced;

  // The bit planes (one byte per macroblock) in the order of step 2's nibble for the picture's kind.
  ArrayView<const uint8_t> planes[3];
  if (pic.type == vc1::kPictureP) {
    planes[1] = o.skip_plane;
    planes[2] = o.mv_type_plane;
  } else if (pic.type == vc1::kPictureB) {
    planes[0] = o.direct_plane;
    planes[1] = o.skip_plane;
  } else {
    planes[1] = o.acpred_plane;
    planes[2] = o.overflags_plane;
  }
  const bool planes_present = !pic.skipped && (!planes[0].empty() || !planes[1].empty() || !planes[2].empty());
  Vc1DecodeJob job;
  job.form = engine_.form();
  if (!gen7_vc1_picture(seq, pic, planes_present, &job.picture)) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);
  Vc1Picture& p = job.picture;
  const Vc1PictureType type = p.type;

  // The surfaces: this picture's and its references, which must hold what the engine decoded for them.
  Gen7VideoFailure f = Gen7VideoFailure::None;
  Gen7VideoBuffer& current = surfaces_[o.slot];
  if (!engine_.ensure(current, layout_.bytes, &f)) [[unlikely]] return failed(f, o.slot);
  const auto reference = [&](int slot, uint32_t* address) {
    if (slot < 0) return true;
    if (slot >= vc1::kPoolSize || slot == o.slot || !engine_picture_[slot]) [[unlikely]] return false;
    *address = surfaces_[slot].address;
    return true;
  };
  // An intra picture predicts from nothing (a BI picture is described with the anchors around it); a P picture from the newer anchor,
  // a B picture from both.
  const bool needs_forward = type == Vc1PictureType::P || type == Vc1PictureType::Skipped || type == Vc1PictureType::B;
  if ((needs_forward && (o.forward_slot < 0 || !reference(o.forward_slot, &job.forward))) ||
      (type == Vc1PictureType::B && (o.backward_slot < 0 || !reference(o.backward_slot, &job.backward)))) [[unlikely]]
    return failed(Gen7VideoFailure::Refused, o.slot);

  if (type == Vc1PictureType::Skipped) {
    // A skipped picture repeats its reference, and the CPU decoder has copied that already into the frame; the offload interface gives
    // no position of a skipped picture's (empty) macroblock layer for the units of step 5, so the surface takes a copy of the
    // reference's (the same layout) instead of a batch of skipped macroblocks. Its macroblocks have no motion: B pictures that follow
    // read no direct vectors from it (the record says Skipped, not P).
    (void)current.view().first(layout_.bytes).copy_from(surfaces_[o.forward_slot].view().first(layout_.bytes));
    current.memory.clean();
    vc1_begin_surface(state_[o.slot], type, Vc1Fcm::Progressive, false);
    engine_picture_[o.slot] = true;
    ++skipped_;
    return true;
  }

  // Direct motion vectors (step 4 and section 2): a P picture writes them into its surface's buffer; a B picture reads its
  // backward reference's, valid when that one was a (coded) P picture.
  if (type == Vc1PictureType::P) {
    if (!engine_.ensure(direct_mv_[o.slot], sizes_.direct_mv, &f)) [[unlikely]] return failed(f, o.slot);
    job.dmv_write = direct_mv_[o.slot].address;
  }
  if (type == Vc1PictureType::B) {
    const int b = o.backward_slot;
    if (state_[b].valid && state_[b].type_top == Vc1PictureType::P && direct_mv_[b].valid()) {
      job.dmv_read = direct_mv_[b].address;
      p.dmv_valid = true;
    }
  }

  // Step 4: the surface's record, then the intensity compensation a P picture applies to its forward reference, then the prediction
  // state from the references' records.
  vc1_begin_surface(state_[o.slot], type, Vc1Fcm::Progressive, false);
  if (type == Vc1PictureType::P && o.ic_forward) {
    if (o.ic_scale < 0 || o.ic_scale > 63 || o.ic_shift < 0 || o.ic_shift > 63) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);
    Vc1IntensityCompensation ic;
    ic.scale[0] = ic.scale[1] = uint32_t(o.ic_scale);
    ic.shift[0] = ic.shift[1] = uint32_t(o.ic_shift);
    vc1_record_compensation(Vc1Fcm::Progressive, false, Vc1FieldReference{}, ic, &state_[o.forward_slot], &state_[o.slot]);
  }
  job.pred = vc1_pred_pipe(type, false, o.forward_slot >= 0 ? &state_[o.forward_slot] : nullptr,
                           o.backward_slot >= 0 ? &state_[o.backward_slot] : nullptr);

  // Step 2: the bit plane buffer.
  if (p.bitplane_present) {
    bitplane_.view().fill(0);
    if (!vc1_pack_bitplane(type, p.width_mbs, p.rows(), planes, bitplane_.view())) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);
    bitplane_.memory.clean();
    job.bitplane = bitplane_.address;
  }

  // The units.
  if (o.units.size() == 0 || o.unit_info.size() != o.units.size()) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);
  if (!fill_bitstream(o, advanced)) [[unlikely]] return failed(last_failure_, o.slot);

  job.output = gen7_nv12_surface(layout_, current.address);
  job.bitstream = bitstream_.address;
  job.intra_row = intra_row_.address;
  job.deblocking_row = deblocking_row_.address;
  job.bsd_mpc_row = bsd_mpc_.address;
  job.slices = ArrayView<const Vc1Slice>(slices_.view());
  const uint64_t dwords = vc1_decode_dwords(job);
  if (dwords == 0) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);
  if (!engine_.ensure(batch_, (dwords + mfx::kBatchEndDwords) * 4u, &f)) [[unlikely]] return failed(f, o.slot);
  ArrayView<uint32_t> words;
  if (!batch_.view().try_cast<uint32_t>(&words)) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);
  intel_mem::IntelMemCommandWriter w{words};
  if (build_vc1_decode(w, job) != MemStatus::Ok) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);

  engine_picture_[o.slot] = false;
  bitstream_.memory.clean();
  const Gen7VideoFailure run = engine_.run(batch_, hang_);
  if (run != Gen7VideoFailure::None) [[unlikely]] return failed(run, o.slot);
  current.memory.invalidate();
  const Gen7Plane y{o.plane[0], uint32_t(o.stride[0])};
  const Gen7Plane u{o.plane[1], uint32_t(o.stride[1])};
  const Gen7Plane v{o.plane[2], uint32_t(o.stride[2])};
  if (o.stride[0] <= 0 || o.stride[1] <= 0 || o.stride[2] <= 0 || !gen7_detile_nv12(current.view(), layout_, engine_.swizzle(), y, u, v, 0, 1))
      [[unlikely]]
    return failed(Gen7VideoFailure::Refused, o.slot);
  engine_picture_[o.slot] = true;
  last_failure_ = Gen7VideoFailure::None;
  ++decoded_;
  return true;
}

SubmitResult IntelGen7Vc1Decoder::submit(const VideoPacket& packet) {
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

bool IntelGen7Vc1Decoder::receive(VideoFrame* frame) {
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

void IntelGen7Vc1Decoder::reset() {
  cpu_.reset();
  for (int i = 0; i < vc1::kPoolSize; ++i) {
    engine_picture_[i] = false;
    state_[i] = Vc1SurfaceState{};
  }
}

VideoFormat IntelGen7Vc1Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics IntelGen7Vc1Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_;
  return s;
}

}  // namespace hardware::intel_gen7
