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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Mpeg2Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8CommandTables.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"

namespace hardware::intel_gen8 {

namespace {
// The picture's commands without the slices (13.1 and 13.3: 2 flushes, pipe mode, surface, buffers, indirect, BSP, picture state, two
// matrices), with room to spare.
constexpr uint64_t kPictureDwords = 4 + 5 + 6 + 61 + 26 + 10 + 13 + 2 * 18 + 4 + 16;
constexpr uint32_t kMaxPictureSlices = 1u << 16;
bool valid_output(PixelFormat format) {
  return format == PixelFormat::Bgra8888 || format == PixelFormat::I420 || format == PixelFormat::Nv12 || format == PixelFormat::P010;
}
}  // namespace

IntelGen8Mpeg2Decoder::IntelGen8Mpeg2Decoder(allocators::IAllocator& allocator, const SharedPointer<Gen8VideoShared>& shared,
                                             const DecoderConfig& config)
    : allocator_(allocator), shared_(shared), config_(config), core_(allocator, shared), cpu_(allocator), out_(allocator), slices_(allocator) {}

IntelGen8Mpeg2Decoder::~IntelGen8Mpeg2Decoder() {
  core_.detach();   // the surfaces (release_engine) and the context go before the members do
}

bool IntelGen8Mpeg2Decoder::prepare() {
  if (config_.codec != VideoCodec::Mpeg2 || !config_.codec_config.empty() || !valid_output(config_.output)) [[unlikely]] return false;
  if (!core_.attach(*this)) [[unlikely]] return false;
  cpu_.set_offload(this);
  return true;
}

void IntelGen8Mpeg2Decoder::release_engine() { release_surfaces(); }

void IntelGen8Mpeg2Decoder::release_surfaces() {
  for (int i = 0; i < mpeg2::kPoolSize; ++i) {
    surfaces_[i].release();
    surface_decoded_[i] = false;
  }
  row_store_.release();
  mb_width_ = mb_height_ = 0;
}

bool IntelGen8Mpeg2Decoder::accepts(const mpeg2::SequenceHeader& seq) {
  // MFX decodes MPEG-2 (13.1); an ISO/IEC 11172-2 stream's slices may span rows, which the BSD object cannot express.
  if (seq.mpeg1 || seq.chroma_format != 1) return false;
  if (seq.mb_width <= 0 || seq.mb_height <= 0 || static_cast<uint32_t>(seq.mb_width) > IntelGen8VideoDevice::kMaxMpeg2WidthMbs ||
      static_cast<uint32_t>(seq.mb_height) > IntelGen8VideoDevice::kMaxHeightMbs)
    return false;
  Gen8VideoEngineLease lease(*shared_, core_);
  return lease.usable();
}

bool IntelGen8Mpeg2Decoder::decode_picture(const mpeg2::OffloadPicture& picture) {
  Gen8VideoEngineLease lease(*shared_, core_);
  if (!lease.usable()) [[unlikely]] {
    ++failed_;
    return false;
  }
  if (decode_locked(lease.gt(), picture) != MemStatus::Ok) [[unlikely]] {
    ++failed_;
    if (picture.slot >= 0 && picture.slot < mpeg2::kPoolSize) surface_decoded_[picture.slot] = false;
    return false;
  }
  ++decoded_;
  return true;
}

MemStatus IntelGen8Mpeg2Decoder::open_surfaces(IntelGen8Gt& gt, uint32_t mb_width, uint32_t mb_height) {
  if (mb_width == mb_width_ && mb_height == mb_height_) return MemStatus::Ok;
  release_surfaces();
  if (!intel_mfx::nv12_tiled_layout(mb_width * 16, mb_height * 16, &layout_)) [[unlikely]] return MemStatus::BadArgument;
  Gen8MfxScratch scratch;
  MemStatus s = gen8_mfx_scratch(Gen8MfxStandard::Mpeg2, mb_width, mb_height, false, &scratch);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, row_store_, scratch.bsd_mpc_row);
  if (s != MemStatus::Ok) [[unlikely]] {
    release_surfaces();
    return s;
  }
  mb_width_ = mb_width;
  mb_height_ = mb_height;
  return MemStatus::Ok;
}

// Each slice's place in the bitstream buffer (the slices one after another) and in the picture; the macroblock count runs to the next
// slice's first macroblock (the picture end for the last one).
MemStatus IntelGen8Mpeg2Decoder::build_slices(const mpeg2::OffloadPicture& picture) {
  const uint64_t n = picture.slices.size();
  if (n == 0 || n > kMaxPictureSlices || picture.slice_info.size() != n) [[unlikely]] return MemStatus::BadArgument;
  const bool field = picture.pic->structure != mpeg2::kFramePicture;
  const uint32_t rows = field ? (mb_height_ + 1) / 2 : mb_height_;
  if (!slices_.resize(n)) [[unlikely]] return MemStatus::OutOfMemory;
  uint64_t base = 0;
  for (uint64_t k = 0; k < n; ++k) {
    const ConstByteView slice = picture.slices[k];
    const mpeg2::SliceInfo& info = picture.slice_info[k];
    const uint64_t skip = info.mb_bit_offset >> 3;
    if (info.mb_row < 0 || static_cast<uint32_t>(info.mb_row) >= rows || info.mb_col < 0 || static_cast<uint32_t>(info.mb_col) >= mb_width_ ||
        skip >= slice.size() || info.quantiser_scale_code <= 0 || info.quantiser_scale_code > 31 || slice.size() > UINT32_MAX - base) [[unlikely]]
      return MemStatus::BadArgument;
    Gen8Mpeg2Slice& s = slices_[k];
    s = Gen8Mpeg2Slice{};
    s.offset = static_cast<uint32_t>(base);
    s.size = static_cast<uint32_t>(slice.size());
    s.macroblock_byte = static_cast<uint32_t>(skip);
    s.macroblock_bit = static_cast<uint8_t>(info.mb_bit_offset & 7);
    s.column = static_cast<uint32_t>(info.mb_col);
    s.row = static_cast<uint32_t>(info.mb_row);
    s.quantiser_scale_code = static_cast<uint8_t>(info.quantiser_scale_code);
    base += slice.size();
  }
  for (uint64_t k = 0; k < n; ++k) {
    Gen8Mpeg2Slice& s = slices_[k];
    const uint64_t first = uint64_t{s.row} * mb_width_ + s.column;
    const uint64_t end = k + 1 == n ? uint64_t{rows} * mb_width_ : uint64_t{slices_[k + 1].row} * mb_width_ + slices_[k + 1].column;
    if (end <= first || end - first > 255) [[unlikely]] return MemStatus::BadArgument;   // out of order, or more than the field holds
    s.macroblocks = static_cast<uint32_t>(end - first);
  }
  return MemStatus::Ok;
}

MemStatus IntelGen8Mpeg2Decoder::decode_locked(IntelGen8Gt& gt, const mpeg2::OffloadPicture& picture) {
  if (!picture.seq || !picture.pic || picture.slot < 0 || picture.slot >= mpeg2::kPoolSize) [[unlikely]] return MemStatus::BadArgument;
  const mpeg2::SequenceHeader& seq = *picture.seq;
  const mpeg2::PictureHeader& pic = *picture.pic;
  if (seq.mb_width <= 0 || seq.mb_height <= 0) [[unlikely]] return MemStatus::BadArgument;
  MemStatus s = open_surfaces(gt, static_cast<uint32_t>(seq.mb_width), static_cast<uint32_t>(seq.mb_height));
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint32_t width = mb_width_ * 16, height = mb_height_ * 16;

  // The surfaces: this picture's (a second field keeps its frame's first field) and those it predicts from, decoded here.
  const int slot = picture.slot;
  if ((s = core_.ensure_buffer(gt, surfaces_[slot], layout_.size)) != MemStatus::Ok) [[unlikely]] return s;
  const bool field = pic.structure != mpeg2::kFramePicture;
  const bool second_field = picture.second_field && field;
  if (!second_field) surface_decoded_[slot] = false;
  uint64_t forward = 0, backward = 0;
  const auto reference = [&](int index, uint64_t* out) {
    if (index < 0) return true;
    if (index >= mpeg2::kPoolSize || !surface_decoded_[index] || !surfaces_[index].valid()) return false;
    *out = surfaces_[index].ggtt();
    return true;
  };
  if (!reference(picture.forward_slot, &forward) || !reference(picture.backward_slot, &backward)) [[unlikely]] return MemStatus::NotReady;
  if ((pic.type == mpeg2::kPictureP && forward == 0 && !second_field) || (pic.type == mpeg2::kPictureB && (forward == 0 || backward == 0)))
    [[unlikely]]
    return MemStatus::NotReady;
  const uint64_t current = surfaces_[slot].ggtt();

  // The reference slots (status file): 0 and 1 for the frame (top-field) selects, 2 and 3 for the bottom-field selects when the
  // picture may predict by field. A P second field refers to its own frame's first field for the field of that parity.
  uint64_t refs[4] = {0, 0, 0, 0};
  const auto fill = [&](uint32_t base, bool for_bottom) {
    uint32_t n = 0;
    if (pic.type == mpeg2::kPictureP) {
      if (second_field && (pic.structure == mpeg2::kBottomField) == for_bottom) refs[base + n++] = current;
      if (forward != 0) refs[base + n++] = forward;
    } else if (pic.type == mpeg2::kPictureB) {
      refs[base + n++] = forward;
      refs[base + n++] = backward;
    }
    for (; n < 2; ++n) refs[base + n] = refs[base];
  };
  fill(0, true);
  if (!pic.frame_pred_frame_dct) fill(2, false);

  if ((s = build_slices(picture)) != MemStatus::Ok) [[unlikely]] return s;
  uint64_t bytes = 0;   // (the BSD objects carry each slice's own size)
  if ((s = core_.upload_bitstream(gt, picture.slices, &bytes)) != MemStatus::Ok) [[unlikely]] return s;

  Gen8Mpeg2Decode d;
  Gen8Mpeg2Picture& p = d.picture;
  for (uint32_t direction = 0; direction < 2; ++direction)
    for (uint32_t component = 0; component < 2; ++component) p.f_code[direction][component] = static_cast<uint8_t>(pic.f_code[direction][component]);
  p.intra_dc_precision = static_cast<uint8_t>(pic.intra_dc_precision);
  p.picture_structure = static_cast<uint8_t>(pic.structure);
  p.top_field_first = pic.top_field_first;
  p.frame_pred_frame_dct = pic.frame_pred_frame_dct;
  p.concealment_motion_vectors = pic.concealment_motion_vectors;
  p.q_scale_type = pic.q_scale_type;
  p.intra_vlc_format = pic.intra_vlc_format;
  p.alternate_scan = pic.alternate_scan;
  p.picture_coding_type = static_cast<uint8_t>(pic.type);
  p.width_mbs = mb_width_;
  p.height_mbs = mb_height_;
  d.output = Gen8MfxSurface{0, width, height, layout_.pitch, Gen8MfxSurfaceFormat::Planar420, true, layout_.chroma_offset_rows, 0};
  d.output_address = current;
  for (uint32_t r = 0; r < 4; ++r) d.references[r] = refs[r];
  d.bitstream = Gen8MfxAddress{core_.bitstream_ggtt(), 0};
  d.bitstream_end = core_.bitstream_ggtt() + core_.bitstream_buffer_bytes();
  d.bsd_row_store = row_store_.ggtt();
  d.intra_matrix = ConstByteView(picture.intra_matrix, 64);
  d.non_intra_matrix = ConstByteView(picture.non_intra_matrix, 64);
  d.slices = slices_.view();

  intel_mem::IntelMemCommandWriter w;
  if ((s = core_.begin_batch(gt, kPictureDwords + 5 * slices_.count(), &w)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = gen8_mfx_mpeg2_picture(w, d)) != MemStatus::Ok) [[unlikely]] return s;
  Gen8VideoStatusBlock status;
  if ((s = core_.run(gt, w, Gen8VideoStatusSet::Decode, &status)) != MemStatus::Ok) [[unlikely]] return s;
  uint32_t error_status = 0;
  if (status.value(Gen8VideoStatusRegister::MfdErrorStatus, &error_status) && error_status != 0) [[unlikely]] {
    ++error_reports_;
    last_error_status_ = error_status;
  }

  // The engine's picture into the CPU decoder's frame: a field picture brings back its own field's lines.
  surfaces_[slot].invalidate();
  const uint32_t first = field && pic.structure == mpeg2::kBottomField ? 1u : 0u, step = field ? 2u : 1u;
  if (picture.stride[0] <= 0 || picture.stride[1] <= 0 || picture.stride[2] <= 0) [[unlikely]] return MemStatus::BadArgument;
  if (!intel_mfx::detile_nv12_to_planes(surfaces_[slot].view(), layout_, width, height, picture.plane[0], static_cast<uint32_t>(picture.stride[0]),
                                        picture.plane[1], static_cast<uint32_t>(picture.stride[1]), picture.plane[2],
                                        static_cast<uint32_t>(picture.stride[2]), first, step)) [[unlikely]]
    return MemStatus::BadArgument;
  surface_decoded_[slot] = true;
  return MemStatus::Ok;
}

SubmitResult IntelGen8Mpeg2Decoder::submit(const VideoPacket& packet) {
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

bool IntelGen8Mpeg2Decoder::receive(VideoFrame* frame) {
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

VideoFormat IntelGen8Mpeg2Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics IntelGen8Mpeg2Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_ + error_reports_;
  return s;
}

}  // namespace hardware::intel_gen8
