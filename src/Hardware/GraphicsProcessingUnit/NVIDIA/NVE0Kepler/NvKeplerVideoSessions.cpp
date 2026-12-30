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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVideoSessions.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::nv_kepler {

namespace mf = nv_memfifo;
using S = NvKeplerStatus;

namespace {

// VC-1 Advanced profile: the frame start code a frame given without any start code gets (as the stream would have it).
constexpr uint8_t kVc1FrameStartCode[4] = {0x00, 0x00, 0x01, 0x0d};

bool starts_with_start_code(ConstByteView unit) { return unit.size() >= 4 && unit[0] == 0 && unit[1] == 0 && unit[2] == 1; }

}  // namespace

bool nvk_vd_output_supported(PixelFormat format) {
  return format == PixelFormat::Bgra8888 || format == PixelFormat::I420 || format == PixelFormat::Nv12;
}

// ---- The engine side ----

NvKeplerVdAnchorPictures::NvKeplerVdAnchorPictures(allocators::IAllocator& allocator, NvKeplerVdCore& core) : core_(core), row_(allocator) {
  for (int8_t& e : engine_of_) e = -1;
}

bool NvKeplerVdAnchorPictures::fits(NvKeplerVpCodec codec, uint32_t width, uint32_t height) {
  NvKeplerVpLayout layout;
  return nvk_vp_layout(codec, width, height, kReferences, &layout) == S::Ok;
}

int NvKeplerVdAnchorPictures::engine_of(int pool) const {
  if (pool < 0 || static_cast<uint32_t>(pool) >= kPool) return -1;
  return engine_of_[pool];
}

void NvKeplerVdAnchorPictures::unmap_slot(uint32_t slot) {
  for (int8_t& e : engine_of_) e = e == static_cast<int8_t>(slot) ? int8_t{-1} : e;
  slot_ready_[slot] = false;
}

void NvKeplerVdAnchorPictures::drop_pictures() {
  for (int8_t& e : engine_of_) e = -1;
  for (bool& r : slot_ready_) r = false;
}

bool NvKeplerVdAnchorPictures::configure(NvKeplerVpCodec codec, uint32_t width, uint32_t height) {
  if (configured_ && layout_.codec == codec && layout_.width == width && layout_.height == height) return true;
  NvKeplerVpLayout layout;
  NvKeplerVpOutput output;
  if (nvk_vp_layout(codec, width, height, kReferences, &layout) != S::Ok) [[unlikely]] return false;
  if (nvk_vp_output(layout.mb_width * 16, layout.mb_height * 16, &output) != S::Ok) [[unlikely]] return false;
  release();
  layout_ = layout;
  output_ = output;
  configured_ = true;
  return true;
}

void NvKeplerVdAnchorPictures::release() {
  // Every picture waited for its MSPPP job, and a job that failed half-way for the stage it had reached: the engines use none of these.
  NvKeplerVdArea* const areas[] = {&bitstream_[0], &bitstream_[1], &intermediate_[0], &intermediate_[1], &reference_, &bitplane_, &luma_, &chroma_};
  const bool ours = buffers_ && generation_ == core_.generation();
  for (NvKeplerVdArea* a : areas) {
    if (ours) core_.release(*a);
    *a = NvKeplerVdArea{};
  }
  buffers_ = false;
  drop_pictures();
}

void NvKeplerVdAnchorPictures::forget() {
  NvKeplerVdArea* const areas[] = {&bitstream_[0], &bitstream_[1], &intermediate_[0], &intermediate_[1], &reference_, &bitplane_, &luma_, &chroma_};
  for (NvKeplerVdArea* a : areas) *a = NvKeplerVdArea{};
  buffers_ = false;
  drop_pictures();
}

NvKeplerStatus NvKeplerVdAnchorPictures::ensure_buffers(uint64_t stream_bytes) {
  if (buffers_ && generation_ != core_.generation()) [[unlikely]] forget();   // the core was opened again: the old buffers went with it
  bool grown = false;
  NvKeplerVpLayout fitted = layout_;
  const S fit = nvk_vp_fit_stream(fitted, stream_bytes, &grown);
  if (fit != S::Ok) [[unlikely]] return fit;
  if (buffers_ && !grown) return S::Ok;
  if (buffers_) {
    // A bigger picture: new bitstream and intermediate buffers (nothing runs on the old ones); the picture slots stay.
    for (uint32_t i = 0; i < 2; ++i) {
      core_.release(bitstream_[i]);
      core_.release(intermediate_[i]);
    }
    layout_ = fitted;
    for (uint32_t i = 0; i < 2; ++i) {
      if (!core_.allocate(layout_.bitstream_bytes, true, bitstream_[i]) || !core_.allocate(layout_.intermediate_bytes, false, intermediate_[i]))
          [[unlikely]] {
        release();
        return S::OutOfMemory;
      }
    }
    return S::Ok;
  }
  layout_ = fitted;
  generation_ = core_.generation();
  buffers_ = true;   // (release() gives back what was made)
  bool ok = true;
  for (uint32_t i = 0; i < 2 && ok; ++i)
    ok = core_.allocate(layout_.bitstream_bytes, true, bitstream_[i]) && core_.allocate(layout_.intermediate_bytes, false, intermediate_[i]);
  ok = ok && core_.allocate(layout_.reference_bytes, false, reference_) && core_.allocate(kNvKeplerVpBitplaneBytes, false, bitplane_) &&
       core_.allocate(output_.luma.bytes(), true, luma_) && core_.allocate(output_.chroma.bytes(), true, chroma_);
  if (!ok) [[unlikely]] {
    release();
    return S::OutOfMemory;
  }
  sequence_ = 0;
  return S::Ok;
}

// Video.md 6.3: a picture keeps its slot while it is a reference. A second field goes where its first field is; anything else takes a slot
// that no picture the CPU decoder still holds (its anchors, this picture's references) is in.
bool NvKeplerVdAnchorPictures::engine_slot(const Request& r, uint32_t* slot) {
  if (r.second_field) {
    const int e = engine_of(r.target);
    if (e < 0 || !slot_ready_[e]) [[unlikely]] return false;
    *slot = static_cast<uint32_t>(e);
    return true;
  }
  bool used[kSlots] = {};
  const int held[4] = {r.keep[0], r.keep[1], r.forward, r.backward};
  for (const int pool : held) {
    const int e = pool == r.target ? -1 : engine_of(pool);
    if (e >= 0) used[e] = true;
  }
  for (uint32_t e = 0; e < kSlots; ++e) {
    if (used[e]) continue;
    unmap_slot(e);
    engine_of_[r.target] = static_cast<int8_t>(e);
    *slot = e;
    return true;
  }
  return false;   // (three slots, at most two held: not reached)
}

NvKeplerStatus NvKeplerVdAnchorPictures::decode(const Request& r) {
  const bool mpeg = r.codec == NvKeplerVpCodec::Mpeg1 || r.codec == NvKeplerVpCodec::Mpeg2;
  if (!configured_ || layout_.codec != r.codec || (mpeg ? r.mpeg == nullptr : r.vc1 == nullptr) || r.target < 0 ||
      static_cast<uint32_t>(r.target) >= kPool || r.rows < 1 || r.rows > 3) [[unlikely]]
    return S::BadArgument;
  if (r.skipped) {
    // The CPU decoder has copied the picture this one repeats; the engines' picture is the same one, so the slot is shared.
    const int e = engine_of(r.forward);
    engine_of_[r.target] = static_cast<int8_t>(e >= 0 && slot_ready_[e] ? e : -1);
    return e >= 0 && slot_ready_[e] ? S::Ok : S::BadState;
  }
  if (r.units.empty() || r.units.size() > 0xfff) [[unlikely]] return S::BadArgument;
  if (!core_.is_open()) [[unlikely]] {
    engine_of_[r.target] = -1;
    return S::BadState;
  }
  uint64_t stream = kNvKeplerVpEndBytes;
  for (const ConstByteView& unit : r.units) {
    if (unit.empty() || unit.size() > 0xffffff) [[unlikely]] return S::BadArgument;
    stream += unit.size();
  }
  S s = ensure_buffers(stream);
  if (s != S::Ok) [[unlikely]] {
    engine_of_[r.target] = r.second_field ? engine_of_[r.target] : int8_t{-1};
    return s;
  }
  // A reference the CPU decoder names that the engines do not have (decoded while the core was closed, or its picture failed): the
  // engines would predict from another picture, so the picture is left to the CPU decoder's failure path.
  auto missing = [this](int pool) {
    const int e = engine_of(pool);
    return pool >= 0 && (e < 0 || !slot_ready_[e]);
  };
  if (missing(r.forward) || missing(r.backward)) [[unlikely]] {
    if (!r.second_field) engine_of_[r.target] = -1;
    return S::BadState;
  }
  uint32_t slot = 0;
  if (!engine_slot(r, &slot)) [[unlikely]] return S::BadState;
  const uint32_t pair = sequence_ & 1;
  s = run(r, slot, pair, stream);
  if (s != S::Ok) [[unlikely]] {
    unmap_slot(slot);   // whatever the slot held is no longer a picture
    return s;
  }
  slot_ready_[slot] = true;
  s = read_back(r);
  if (s != S::Ok) [[unlikely]] return s;
  ++decoded_;
  return S::Ok;
}

NvKeplerStatus NvKeplerVdAnchorPictures::run(const Request& r, uint32_t slot, uint32_t pair, uint64_t stream_bytes) {
  const ByteView bs = bitstream_[pair].cpu;
  // 4 and 5.1: the units back to back at +0x700, then the end sequence.
  uint64_t at = kNvKeplerVpStream;
  for (const ConstByteView& unit : r.units) {
    ByteView to;
    if (!bs.try_subview(at, unit.size(), &to) || !to.copy_from(unit)) [[unlikely]] return S::BadArgument;
    at += unit.size();
  }
  ByteView end;
  if (!bs.try_subview(at, kNvKeplerVpEndBytes, &end)) [[unlikely]] return S::BadArgument;
  NvKeplerVpInterSizes sizes;
  const uint32_t units = static_cast<uint32_t>(r.units.size());
  S s = nvk_vp_end_sequence(end, r.codec);
  if (s == S::Ok) s = nvk_vp_inter_sizes(layout_, units, &sizes);
  if (s == S::Ok) s = nvk_vp_stream_parameters(bs.subview(kNvKeplerVpStreamParameters, 0x100), static_cast<uint32_t>(stream_bytes));
  if (s == S::Ok) {
    const ByteView bsp_picture = bs.first(0x100);
    const ByteView vp_picture = bs.subview(kNvKeplerVpVpPicture, kNvKeplerVpVpPictureBytes);
    if (r.codec == NvKeplerVpCodec::Vc1) {
      s = nvk_vp_bsp_vc1(bsp_picture, layout_, *r.vc1);
      if (s == S::Ok) s = nvk_vp_vp_vc1(vp_picture, layout_, sizes, *r.vc1);
    } else {
      s = nvk_vp_bsp_mpeg12(bsp_picture, layout_, *r.mpeg);
      if (s == S::Ok) s = nvk_vp_vp_mpeg12(vp_picture, r.codec, layout_, sizes, *r.mpeg);
    }
  }
  if (s != S::Ok) [[unlikely]] return s;
  bs.subview(kNvKeplerVpStatus, kNvKeplerVpStatusBytes).fill(0);

  // 6.3: the forward reference in entry 0 and the backward one in entry 1; without a forward reference the backward one moves up (the
  // builder repeats the last valid entry, or names the null slot).
  const int forward = engine_of(r.forward), backward = engine_of(r.backward);
  const bool f_ok = forward >= 0 && slot_ready_[forward], b_ok = backward >= 0 && slot_ready_[backward];
  uint8_t refs[kReferences] = {static_cast<uint8_t>(layout_.null_slot()), static_cast<uint8_t>(layout_.null_slot())};
  if (f_ok) refs[0] = static_cast<uint8_t>(forward);
  if (b_ok) refs[f_ok ? 1 : 0] = static_cast<uint8_t>(backward);

  const uint32_t sequence = sequence_;
  NvKeplerVpBspJob bsp;
  bsp.codec = r.codec;
  bsp.layout = &layout_;
  bsp.bitstream = bitstream_[pair].va();
  bsp.intermediate = intermediate_[pair].va();
  bsp.bitplane = bitplane_.va();
  bsp.slices = units;
  bsp.sequence = sequence;
  uint32_t bsp_done = 0, vp_done = 0, ppp_done = 0;
  s = core_.run(NvKeplerVpStage::Bsp, r.codec, NvKeplerVpStage::Bsp, 0,
                [&](mf::NvMemFifoPushWriter& push, const NvKeplerVpSemaphore& sem) {
                  bsp.semaphore = sem;
                  return nvk_vp_bsp_submit(push, bsp);
                },
                &bsp_done);
  if (s != S::Ok) [[unlikely]] return s;
  NvKeplerVpVpJob vp;
  vp.codec = r.codec;
  vp.vc1_profile = r.vc1 != nullptr ? r.vc1->profile : 1;
  vp.layout = &layout_;
  vp.bitstream = bitstream_[pair].va();
  vp.intermediate = intermediate_[pair].va();
  vp.references = reference_.va();
  vp.slices = units;
  vp.sequence = sequence;
  vp.target_slot = slot;
  vp.reference_slots = ArrayView<const uint8_t>(refs, kReferences);
  s = core_.run(NvKeplerVpStage::Vp, r.codec, NvKeplerVpStage::Bsp, bsp_done,
                [&](mf::NvMemFifoPushWriter& push, const NvKeplerVpSemaphore& sem) {
                  vp.semaphore = sem;
                  return nvk_vp_vp_submit(push, vp);
                },
                &vp_done);
  if (s != S::Ok) [[unlikely]] {
    (void)core_.wait(NvKeplerVpStage::Bsp, bsp_done);   // the buffers stay in use until BSP is done with them
    return s;
  }
  NvKeplerVpPppJob ppp;
  ppp.codec = r.codec;
  ppp.layout = &layout_;
  ppp.output = &output_;
  ppp.references = reference_.va();
  ppp.slot = slot;
  ppp.luma = luma_.va();
  ppp.chroma = chroma_.va();
  ppp.pquant = r.pquant;
  ppp.sequence = sequence;
  s = core_.run(NvKeplerVpStage::Ppp, r.codec, NvKeplerVpStage::Vp, vp_done,
                [&](mf::NvMemFifoPushWriter& push, const NvKeplerVpSemaphore& sem) {
                  ppp.semaphore = sem;
                  return nvk_vp_ppp_submit(push, ppp);
                },
                &ppp_done);
  if (s != S::Ok) [[unlikely]] {
    (void)core_.wait(NvKeplerVpStage::Vp, vp_done);
    return s;
  }
  if (!core_.wait(NvKeplerVpStage::Ppp, ppp_done)) [[unlikely]] return S::DeviceLost;
  ++sequence_;
  // 7: the firmware's word on this frame (a damaged stream is concealed, and counted).
  NvKeplerVpFrameStatus status;
  if (nvk_vp_read_status(bs.subview(kNvKeplerVpStatus, kNvKeplerVpStatusBytes), sequence, &status) != S::Ok || !status.bsp_ok() || !status.vp_ok())
      [[unlikely]]
    ++error_reports_;
  return S::Ok;
}

// The rows of the field(s) the picture decoded, from MSPPP's field-split output surfaces into the CPU decoder's frame: luma as it is, the
// interleaved chroma split into Cb and Cr.
NvKeplerStatus NvKeplerVdAnchorPictures::read_back(const Request& r) {
  const uint32_t width = layout_.mb_width * 16, height = layout_.mb_height * 16;
  const uint32_t first = r.rows == 2 ? 1 : 0, step = r.rows == 3 ? 1 : 2;
  for (uint32_t y = first; y < height; y += step) {
    ByteView row;
    if (!r.plane[0].try_subview(uint64_t{y} * r.stride[0], width, &row) ||
        nvk_vp_read_fields(luma_.cpu, output_.luma, 0, y, width, 1, row, width) != S::Ok) [[unlikely]]
      return S::BadArgument;
  }
  const uint32_t half_w = width / 2, half_h = height / 2;
  if (row_.count() != width && !row_.resize(width)) [[unlikely]] return S::OutOfMemory;
  const ByteView pairs = row_.view();
  for (uint32_t y = first; y < half_h; y += step) {
    ByteView u, v;
    if (!r.plane[1].try_subview(uint64_t{y} * r.stride[1], half_w, &u) || !r.plane[2].try_subview(uint64_t{y} * r.stride[2], half_w, &v) ||
        nvk_vp_read_fields(chroma_.cpu, output_.chroma, 0, y, width, 1, pairs, width) != S::Ok) [[unlikely]]
      return S::BadArgument;
    for (uint32_t x = 0; x < half_w; ++x) {
      u[x] = pairs[uint64_t{x} * 2];
      v[x] = pairs[uint64_t{x} * 2 + 1];
    }
  }
  return S::Ok;
}

// ---- MPEG-1/2 ----

NvKeplerMpeg12Decoder::NvKeplerMpeg12Decoder(allocators::IAllocator& allocator, const SharedPointer<NvKeplerVdCore>& core,
                                             const DecoderConfig& config)
    : core_(core), config_(config), cpu_(allocator), engine_(allocator, *core), out_(allocator) {}

NvKeplerMpeg12Decoder::~NvKeplerMpeg12Decoder() {
  if (!attached_) return;
  NvKeplerVdCore::Lease lease(*core_);
  engine_.release();
  core_->detach(this);
}

bool NvKeplerMpeg12Decoder::prepare() {
  if (config_.codec != VideoCodec::Mpeg2 || !config_.codec_config.empty() || !nvk_vd_output_supported(config_.output)) [[unlikely]]
    return false;
  NvKeplerVdCore::Lease lease(*core_);
  if (!lease.usable()) [[unlikely]] return false;
  core_->attach(this);
  attached_ = true;
  cpu_.set_offload(this);
  return true;
}

// Asked at every sequence header. A stream the engines cannot take is decoded on the CPU; while the core is closed the engines still
// own the stream (its pictures are grey and counted, as the H.264 session's are).
bool NvKeplerMpeg12Decoder::accepts(const mpeg2::SequenceHeader& seq) {
  if (seq.chroma_format != 1 || seq.mb_width <= 0 || seq.mb_height <= 0 ||
      !NvKeplerVdAnchorPictures::fits(seq.mpeg1 ? NvKeplerVpCodec::Mpeg1 : NvKeplerVpCodec::Mpeg2, static_cast<uint32_t>(seq.mb_width) * 16,
                                      static_cast<uint32_t>(seq.mb_height) * 16)) {
    ++cpu_sequences_;
    return false;
  }
  return true;
}

bool NvKeplerMpeg12Decoder::decode_picture(const mpeg2::OffloadPicture& o) {
  if (o.seq == nullptr || o.pic == nullptr) [[unlikely]] {
    ++failed_;
    return false;
  }
  const mpeg2::SequenceHeader& seq = *o.seq;
  const mpeg2::PictureHeader& pic = *o.pic;
  const NvKeplerVpCodec codec = seq.mpeg1 ? NvKeplerVpCodec::Mpeg1 : NvKeplerVpCodec::Mpeg2;
  if (!engine_.configure(codec, static_cast<uint32_t>(seq.mb_width) * 16, static_cast<uint32_t>(seq.mb_height) * 16) || pic.type < 1 ||
      pic.type > 3 || pic.structure < 1 || pic.structure > 3 || pic.intra_dc_precision < 0 || pic.intra_dc_precision > 3) [[unlikely]] {
    ++failed_;
    return false;
  }
  NvKeplerVpMpeg12Picture p;
  p.picture_structure = static_cast<uint8_t>(seq.mpeg1 ? mpeg2::kFramePicture : pic.structure);
  p.picture_coding_type = static_cast<uint8_t>(pic.type);
  p.intra_dc_precision = static_cast<uint8_t>(pic.intra_dc_precision);
  p.frame_pred_frame_dct = seq.mpeg1 || pic.frame_pred_frame_dct;   // MPEG-1: frame prediction and frame DCT only
  p.concealment_motion_vectors = pic.concealment_motion_vectors;
  p.intra_vlc_format = pic.intra_vlc_format;
  p.alternate_scan = pic.alternate_scan;
  p.q_scale_type = pic.q_scale_type;
  p.top_field_first = pic.top_field_first;
  p.full_pel_forward_vector = pic.full_pel[0];
  p.full_pel_backward_vector = pic.full_pel[1];
  for (uint32_t d = 0; d < 2; ++d) {
    for (uint32_t c = 0; c < 2; ++c) {
      const int f = pic.f_code[d][c];
      p.f_code[d][c] = static_cast<uint8_t>(f >= 0 && f <= 15 ? f : 15);
    }
  }
  // By position (row * 8 + column): the order the firmware reads is not documented (status file).
  for (uint32_t i = 0; i < 64; ++i) {
    p.intra_matrix[i] = o.intra_matrix[i];
    p.non_intra_matrix[i] = o.non_intra_matrix[i];
  }
  NvKeplerVdAnchorPictures::Request r;
  r.codec = codec;
  r.mpeg = &p;
  r.units = o.slices;
  r.target = o.slot;
  r.forward = o.forward_slot;
  r.backward = o.backward_slot;
  r.keep[0] = o.anchor_slot[0];
  r.keep[1] = o.anchor_slot[1];
  r.second_field = o.second_field;
  r.rows = static_cast<uint8_t>(p.picture_structure);
  for (uint32_t c = 0; c < 3; ++c) {
    r.plane[c] = o.plane[c];
    r.stride[c] = o.stride[c] > 0 ? static_cast<uint32_t>(o.stride[c]) : 0;
  }
  if (engine_.decode(r) != S::Ok) [[unlikely]] {
    ++failed_;
    return false;
  }
  return true;
}

// The core closes (with its lock held): the buffers go and the CPU decoder starts again at the next sequence header and intra picture.
void NvKeplerMpeg12Decoder::engine_closed() {
  engine_.forget();
  cpu_.reset();
}

SubmitResult NvKeplerMpeg12Decoder::submit(const VideoPacket& packet) {
  NvKeplerVdCore::Lease lease(*core_);
  if (!attached_) [[unlikely]] {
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

bool NvKeplerMpeg12Decoder::receive(VideoFrame* frame) {
  NvKeplerVdCore::Lease lease(*core_);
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

void NvKeplerMpeg12Decoder::flush() {
  NvKeplerVdCore::Lease lease(*core_);
  cpu_.flush();
}

void NvKeplerMpeg12Decoder::reset() {
  NvKeplerVdCore::Lease lease(*core_);
  cpu_.reset();
  engine_.drop_pictures();
}

VideoFormat NvKeplerMpeg12Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  if (f.width != 0) f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics NvKeplerMpeg12Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_ + engine_.error_reports();
  return s;
}

// ---- VC-1 ----

NvKeplerVc1Decoder::NvKeplerVc1Decoder(allocators::IAllocator& allocator, const SharedPointer<NvKeplerVdCore>& core, const DecoderConfig& config)
    : core_(core), config_(config), cpu_(allocator), engine_(allocator, *core), units_(allocator), out_(allocator) {}

NvKeplerVc1Decoder::~NvKeplerVc1Decoder() {
  if (!attached_) return;
  NvKeplerVdCore::Lease lease(*core_);
  engine_.release();
  core_->detach(this);
}

bool NvKeplerVc1Decoder::prepare() {
  if (config_.codec != VideoCodec::Vc1 || !nvk_vd_output_supported(config_.output)) [[unlikely]] return false;
  NvKeplerVdCore::Lease lease(*core_);
  if (!lease.usable()) [[unlikely]] return false;
  core_->attach(this);
  attached_ = true;
  cpu_.set_offload(this);
  // Simple and Main profile: the sequence header is the codec configuration (read with the offload in place: it is asked about the
  // stream then). Advanced profile has it in the stream.
  if (!config_.codec_config.empty() && !cpu_.configure(config_.codec_config, config_.width, config_.height)) [[unlikely]] {
    cpu_.set_offload(nullptr);
    core_->detach(this);
    attached_ = false;
    return false;
  }
  return true;
}

bool NvKeplerVc1Decoder::accepts(const vc1::SequenceHeader& seq) {
  // Simple profile: the firmware's VP command refuses it (Video.md 6.1); the Complex profile is not in the protocol.
  if ((seq.profile != vc1::kMain && seq.profile != vc1::kAdvanced) || seq.width <= 0 || seq.height <= 0 ||
      !NvKeplerVdAnchorPictures::fits(NvKeplerVpCodec::Vc1, static_cast<uint32_t>(seq.width), static_cast<uint32_t>(seq.height))) {
    ++cpu_sequences_;
    return false;
  }
  return true;
}

bool NvKeplerVc1Decoder::decode_picture(const vc1::OffloadPicture& o) {
  if (o.seq == nullptr || o.pic == nullptr) [[unlikely]] {
    ++failed_;
    return false;
  }
  const vc1::SequenceHeader& seq = *o.seq;
  const vc1::PictureHeader& pic = *o.pic;
  if (!engine_.configure(NvKeplerVpCodec::Vc1, static_cast<uint32_t>(seq.width), static_cast<uint32_t>(seq.height)) || pic.pq < 0 ||
      pic.pq > 31) [[unlikely]] {
    ++failed_;
    return false;
  }
  NvKeplerVpVc1Picture p;
  p.profile = seq.profile == vc1::kAdvanced ? 2 : 1;
  p.postprocflag = seq.postprocflag;
  p.pulldown = seq.broadcast;   // the Advanced profile's PULLDOWN flag
  p.interlace = seq.interlace;
  p.tfcntrflag = seq.tfcntrflag;
  p.finterpflag = seq.finterpflag;
  p.psf = seq.psf;
  p.multires = seq.multires;
  p.syncmarker = seq.resync_marker;
  p.rangered = seq.rangered;
  p.maxbframes = static_cast<uint8_t>(seq.max_b_frames & 7);
  p.dquant = static_cast<uint8_t>(seq.dquant & 3);
  p.panscan_flag = seq.panscanflag;
  p.refdist_flag = seq.refdist_flag;
  p.quantizer = static_cast<uint8_t>(seq.quantizer_mode & 3);
  p.extended_mv = seq.extended_mv;
  p.extended_dmv = seq.extended_dmv;
  p.overlap = seq.overlap;
  p.vstransform = seq.vstransform;
  p.loopfilter = seq.loop_filter;
  p.fastuvmc = seq.fastuvmc;
  // The frame as the firmware reads it: Advanced profile units with their start codes (a frame given without one gets the frame start
  // code), a Main profile frame as stored.
  units_.clear();
  bool first = true;
  for (const ConstByteView& unit : o.units) {
    if (first && seq.profile == vc1::kAdvanced && !starts_with_start_code(unit) &&
        !units_.push_back(ConstByteView(kVc1FrameStartCode, sizeof(kVc1FrameStartCode)))) [[unlikely]] {
      ++failed_;
      return false;
    }
    if (!units_.push_back(unit)) [[unlikely]] {
      ++failed_;
      return false;
    }
    first = false;
  }
  NvKeplerVdAnchorPictures::Request r;
  r.codec = NvKeplerVpCodec::Vc1;
  r.vc1 = &p;
  r.pquant = static_cast<uint32_t>(pic.pq);
  r.units = units_.view();
  r.target = o.slot;
  r.forward = o.forward_slot;
  r.backward = o.backward_slot;
  r.keep[0] = o.anchor_slot[0];
  r.keep[1] = o.anchor_slot[1];
  r.skipped = pic.skipped;
  r.rows = 3;   // a frame, or both fields of a field interlace frame
  for (uint32_t c = 0; c < 3; ++c) {
    r.plane[c] = o.plane[c];
    r.stride[c] = o.stride[c] > 0 ? static_cast<uint32_t>(o.stride[c]) : 0;
  }
  if (engine_.decode(r) != S::Ok) [[unlikely]] {
    ++failed_;
    return false;
  }
  return true;
}

void NvKeplerVc1Decoder::engine_closed() {
  engine_.forget();
  cpu_.reset();
}

SubmitResult NvKeplerVc1Decoder::submit(const VideoPacket& packet) {
  NvKeplerVdCore::Lease lease(*core_);
  if (!attached_) [[unlikely]] {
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

bool NvKeplerVc1Decoder::receive(VideoFrame* frame) {
  NvKeplerVdCore::Lease lease(*core_);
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

void NvKeplerVc1Decoder::flush() {
  NvKeplerVdCore::Lease lease(*core_);
  cpu_.flush();
}

void NvKeplerVc1Decoder::reset() {
  NvKeplerVdCore::Lease lease(*core_);
  cpu_.reset();
  engine_.drop_pictures();
}

VideoFormat NvKeplerVc1Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  if (f.width != 0) f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics NvKeplerVc1Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_ + engine_.error_reports();
  return s;
}

}  // namespace hardware::nv_kepler
