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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mpeg2Decoder.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

IntelGen7Mpeg2Decoder::IntelGen7Mpeg2Decoder(const SharedPointer<IntelGen7VideoEngine>& engine, const DecoderConfig& config)
    : owner_(engine), engine_(*engine.get()), config_(config), cpu_(engine->allocator()), slices_(engine->allocator()), out_(engine->allocator()) {}

IntelGen7Mpeg2Decoder::~IntelGen7Mpeg2Decoder() {
  cpu_.set_offload(nullptr);
  release_buffers();
}

bool IntelGen7Mpeg2Decoder::prepare() {
  if (!config_.codec_config.empty() || !engine_.usable()) [[unlikely]] return false;
  cpu_.set_offload(this);
  prepared_ = true;
  return true;
}

uint32_t IntelGen7Mpeg2Decoder::max_mbs() const { return engine_.variant().hsw() ? 255u : 127u; }

void IntelGen7Mpeg2Decoder::release_buffers() {
  for (Gen7VideoBuffer& s : surfaces_) engine_.release(s);
  for (bool& e : engine_picture_) e = false;
  engine_.release(bsd_mpc_);
  engine_.release(bitstream_);
  engine_.release(batch_);
  width_mbs_ = height_mbs_ = 0;
}

// The slice objects' position and count fields: 7 bits on Ivy Bridge and Bay Trail, 8 on Haswell (MediaCommands companion,
// MFD_MPEG2_BSD_OBJECT); the last slice's next row is the picture height, which only Haswell writes (in a 9-bit field).
bool IntelGen7Mpeg2Decoder::accepts(const mpeg2::SequenceHeader& seq) {
  if (!prepared_ || !engine_.usable() || seq.mpeg1 || seq.chroma_format != 1 || seq.mb_width <= 0 || seq.mb_height <= 0) return false;
  const uint32_t w = static_cast<uint32_t>(seq.mb_width), h = static_cast<uint32_t>(seq.mb_height);
  return w <= max_mbs() && h <= max_mbs() + 1u && w <= mfx::kMaxMbs && h <= mfx::kMaxMbs;
}

bool IntelGen7Mpeg2Decoder::open_stream(uint32_t width_mbs, uint32_t height_mbs) {
  if (width_mbs == width_mbs_ && height_mbs == height_mbs_) return true;
  release_buffers();
  MfxScratchSizes sizes;
  if (!gen7_nv12_layout(width_mbs * 16u, height_mbs * 16u, &layout_) ||
      !mfx_scratch_sizes(MfxCodec::Mpeg2, engine_.variant(), width_mbs, height_mbs, false, &sizes)) [[unlikely]]
    return false;
  Gen7VideoFailure f = Gen7VideoFailure::None;
  if (!engine_.allocate(bsd_mpc_, sizes.bsd_mpc_row, &f)) [[unlikely]] {
    last_failure_ = f;
    return false;
  }
  width_mbs_ = width_mbs;
  height_mbs_ = height_mbs;
  return true;
}

bool IntelGen7Mpeg2Decoder::failed(Gen7VideoFailure failure, int slot) {
  last_failure_ = failure;
  ++failed_;
  if (slot >= 0 && slot < mpeg2::kPoolSize) engine_picture_[slot] = false;
  return false;
}

bool IntelGen7Mpeg2Decoder::decode_picture(const mpeg2::OffloadPicture& o) {
  if (o.seq == nullptr || o.pic == nullptr || o.slot < 0 || o.slot >= mpeg2::kPoolSize) [[unlikely]] return failed(Gen7VideoFailure::Refused, -1);
  if (!engine_.usable()) [[unlikely]] return failed(Gen7VideoFailure::NotReady, o.slot);
  const mpeg2::SequenceHeader& seq = *o.seq;
  const mpeg2::PictureHeader& pic = *o.pic;
  if (!open_stream(static_cast<uint32_t>(seq.mb_width), static_cast<uint32_t>(seq.mb_height))) [[unlikely]]
    return failed(last_failure_ == Gen7VideoFailure::None ? Gen7VideoFailure::Refused : last_failure_, o.slot);
  const bool field = pic.structure != mpeg2::kFramePicture;
  const bool second_field = field && o.second_field;

  // The surfaces: this picture's (a second field goes into the frame its first field started) and its references, which must hold
  // what the engine decoded for them.
  Gen7VideoFailure f = Gen7VideoFailure::None;
  Gen7VideoBuffer& current = surfaces_[o.slot];
  if (!engine_.ensure(current, layout_.bytes, &f)) [[unlikely]] return failed(f, o.slot);
  if (second_field && !engine_picture_[o.slot]) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);
  uint32_t forward = 0, backward = 0;
  if (o.forward_slot >= 0) {
    if (o.forward_slot >= mpeg2::kPoolSize || !engine_picture_[o.forward_slot]) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);
    forward = surfaces_[o.forward_slot].address;
  }
  if (o.backward_slot >= 0) {
    if (o.backward_slot >= mpeg2::kPoolSize || !engine_picture_[o.backward_slot]) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);
    backward = surfaces_[o.backward_slot].address;
  }
  // A P field that predicts from the first field of its own frame names the current surface (section 4 step 2), which the engine
  // has already written.
  if (pic.type == mpeg2::kPictureP && forward == 0 && second_field) forward = current.address;

  // The slices, each with its start code, one after the other in the bitstream buffer.
  if (o.slices.size() == 0 || o.slice_info.size() != o.slices.size()) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);
  uint64_t total = kBitstreamPadding;
  for (const ConstByteView& s : o.slices) {
    if (s.size() > (1u << 28) - total) [[unlikely]] return failed(Gen7VideoFailure::TooLarge, o.slot);
    total += s.size();
  }
  if (!engine_.ensure(bitstream_, total, &f)) [[unlikely]] return failed(f, o.slot);
  slices_.clear();
  if (!slices_.reserve(o.slices.size())) [[unlikely]] return failed(Gen7VideoFailure::OutOfMemory, o.slot);
  const ByteView bits = bitstream_.view();
  uint64_t at = 0;
  for (uint64_t k = 0; k < o.slices.size(); ++k) {
    const ConstByteView s = o.slices[k];
    const mpeg2::SliceInfo& info = o.slice_info[k];
    if (info.mb_row < 0 || info.mb_col < 0 || info.quantiser_scale_code <= 0) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);
    (void)bits.subview(at, s.size()).copy_from(s);
    Mpeg2Slice j;
    j.data_offset = static_cast<uint32_t>(at);
    j.data_size = static_cast<uint32_t>(s.size());
    j.mb_bit_offset = info.mb_bit_offset;
    j.vertical_position = static_cast<uint32_t>(info.mb_row);
    j.horizontal_position = static_cast<uint32_t>(info.mb_col);
    j.quantiser_scale_code = static_cast<uint32_t>(info.quantiser_scale_code);
    if (!slices_.push_back(j)) [[unlikely]] return failed(Gen7VideoFailure::OutOfMemory, o.slot);
    at += s.size();
  }
  bits.subview(at, kBitstreamPadding).fill(0);

  // The quantiser matrices in force, sent every picture (the engine keeps nothing between batches); the builder takes them in the
  // order the stream loads them (zigzag) and writes them in raster order.
  uint8_t intra[64], non_intra[64];
  for (uint32_t i = 0; i < 64; ++i) {
    intra[i] = o.intra_matrix[kZigzag8x8[i]];
    non_intra[i] = o.non_intra_matrix[kZigzag8x8[i]];
  }

  Mpeg2DecodeJob job;
  job.variant = &engine_.variant();
  Mpeg2Picture& p = job.picture;
  p.width_mbs = width_mbs_;
  p.height_mbs = height_mbs_;
  p.picture_coding_type = static_cast<uint32_t>(pic.type);
  for (uint32_t d = 0; d < 2; ++d)
    for (uint32_t c = 0; c < 2; ++c) p.f_code[d][c] = static_cast<uint32_t>(pic.f_code[d][c]);
  p.intra_dc_precision = static_cast<uint32_t>(pic.intra_dc_precision);
  p.picture_structure = static_cast<uint32_t>(pic.structure);
  p.top_field_first = pic.top_field_first;
  p.frame_pred_frame_dct = pic.frame_pred_frame_dct;
  p.concealment_motion_vectors = pic.concealment_motion_vectors;
  p.q_scale_type = pic.q_scale_type;
  p.intra_vlc_format = pic.intra_vlc_format;
  p.alternate_scan = pic.alternate_scan;
  p.second_field = second_field;
  job.output = gen7_nv12_surface(layout_, current.address);
  job.bitstream = bitstream_.address;
  job.bitstream_bytes = ConstByteView(bits.data(), at + kBitstreamPadding);
  job.bsd_mpc_row = bsd_mpc_.address;
  job.forward = forward;
  job.backward = pic.type == mpeg2::kPictureB ? backward : 0u;
  job.intra_matrix = intra;
  job.non_intra_matrix = non_intra;
  job.slices = ArrayView<const Mpeg2Slice>(slices_.view());
  const uint64_t dwords = mpeg2_decode_dwords(job);
  if (dwords == 0) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);
  if (!engine_.ensure(batch_, (dwords + mfx::kBatchEndDwords) * 4u, &f)) [[unlikely]] return failed(f, o.slot);
  ArrayView<uint32_t> words;
  if (!batch_.view().try_cast<uint32_t>(&words)) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);
  intel_mem::IntelMemCommandWriter w{words};
  if (build_mpeg2_decode(w, job) != MemStatus::Ok) [[unlikely]] return failed(Gen7VideoFailure::Refused, o.slot);

  // A first field (or a frame) replaces what the surface held; a second field adds its lines.
  if (!second_field) engine_picture_[o.slot] = false;
  bitstream_.memory.clean();
  const Gen7VideoFailure run = engine_.run(batch_, hang_);
  if (run != Gen7VideoFailure::None) [[unlikely]] return failed(run, o.slot);
  current.memory.invalidate();
  const uint32_t first = field && pic.structure == mpeg2::kBottomField ? 1u : 0u, step = field ? 2u : 1u;
  const Gen7Plane y{o.plane[0], static_cast<uint32_t>(o.stride[0])};
  const Gen7Plane u{o.plane[1], static_cast<uint32_t>(o.stride[1])};
  const Gen7Plane v{o.plane[2], static_cast<uint32_t>(o.stride[2])};
  if (o.stride[0] <= 0 || o.stride[1] <= 0 || o.stride[2] <= 0 ||
      !gen7_detile_nv12(current.view(), layout_, engine_.swizzle(), y, u, v, first, step)) [[unlikely]]
    return failed(Gen7VideoFailure::Refused, o.slot);
  // A field picture's frame is the engine's once its first field is (the second field completes it).
  engine_picture_[o.slot] = true;
  last_failure_ = Gen7VideoFailure::None;
  ++decoded_;
  return true;
}

SubmitResult IntelGen7Mpeg2Decoder::submit(const VideoPacket& packet) {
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

bool IntelGen7Mpeg2Decoder::receive(VideoFrame* frame) {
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

void IntelGen7Mpeg2Decoder::reset() {
  cpu_.reset();
  for (bool& e : engine_picture_) e = false;
}

VideoFormat IntelGen7Mpeg2Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics IntelGen7Mpeg2Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_;
  return s;
}

}  // namespace hardware::intel_gen7
