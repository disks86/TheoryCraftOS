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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMpeg2.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklMocs.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

// The fixed part of a picture's job (MI_FLUSH_DW 4, pipe mode 5, surface 6, buffer addresses 61, BSP addresses 10, picture state 13, two
// matrices of 18, indirect object 26) with room to spare, and five dwords per slice.
constexpr uint64_t kFixedJobDwords = 192;
constexpr uint64_t kSliceDwords = 5;
constexpr uint8_t kGrey = 0x80;   // NV12 mid-grey (luma and both chroma)

}  // namespace

IntelSklMpeg2Decoder::IntelSklMpeg2Decoder(allocators::IAllocator& allocator, const SharedPointer<SklVideoShared>& shared,
                                           const DecoderConfig& config)
    : allocator_(allocator), shared_(shared), config_(config), session_(allocator, shared), cpu_(allocator), jobs_(allocator),
      out_(allocator) {}

// The session first: it drains the context and frees the surfaces (release_engine) before they would go by themselves.
IntelSklMpeg2Decoder::~IntelSklMpeg2Decoder() { session_.detach(); }

bool IntelSklMpeg2Decoder::prepare() {
  if (prepared_) return true;
  if (!config_.codec_config.empty()) [[unlikely]] return false;   // (MPEG-2 has no configuration record: the headers are in the stream)
  if (!jobs_.reserve(64)) [[unlikely]] return false;
  if (!session_.attach(*this)) [[unlikely]] return false;
  cpu_.set_offload(this);
  prepared_ = true;
  return true;
}

void IntelSklMpeg2Decoder::release_engine() {
  for (Surface& s : surfaces_) s.buffer.release();
  bsd_mpc_.release();
  width_ = height_ = 0;
}

bool IntelSklMpeg2Decoder::accepts(const mpeg2::SequenceHeader& seq) {
  const bool fits = seq.chroma_format == 1 && seq.mb_width > 0 && seq.mb_height > 0 &&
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

bool IntelSklMpeg2Decoder::decode_picture(const mpeg2::OffloadPicture& picture) {
  SklVideoLease lease(*shared_, session_);
  if (!lease.usable() || !engine_picture(lease.gt(), picture)) [[unlikely]] {
    ++failed_;
    return false;
  }
  ++decoded_;
  return true;
}

bool IntelSklMpeg2Decoder::open_surfaces(uint32_t width, uint32_t height) {
  if (width_ == width && height_ == height) return true;
  release_engine();
  intel_mfx::Nv12TiledLayout layout;
  if (!intel_mfx::nv12_tiled_layout(width, height, &layout)) [[unlikely]] return false;
  layout_ = layout;
  width_ = width;
  height_ = height;
  return true;
}

bool IntelSklMpeg2Decoder::surface(IntelSklGt& gt, int slot, uint64_t* address) {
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

void IntelSklMpeg2Decoder::grey(int slot) {
  if (slot < 0 || static_cast<uint32_t>(slot) >= kSurfaces) return;
  IntelSklClientBuffer& buffer = surfaces_[slot].buffer;
  if (!buffer.valid()) return;
  buffer.view().fill(kGrey);
  buffer.clean();
}

// The slices as bitstream objects: where each one's macroblocks are in the bitstream buffer, where it starts in the picture and where
// the next one does (an MPEG-2 slice stays in its macroblock row; MFD_MPEG2_BSD_OBJECT counts at most 255 macroblocks).
bool IntelSklMpeg2Decoder::build_slices(const mpeg2::OffloadPicture& picture, uint64_t* count) {
  const uint64_t n = picture.slices.size();
  if (n == 0 || n > kMaxSlices || picture.slice_info.size() != n) [[unlikely]] return false;
  const uint32_t width = static_cast<uint32_t>(picture.seq->mb_width), frame_rows = static_cast<uint32_t>(picture.seq->mb_height);
  const bool field = picture.pic->structure != mpeg2::kFramePicture;
  const uint32_t rows = field ? frame_rows / 2 : frame_rows;
  jobs_.clear();
  if (!jobs_.reserve(n)) [[unlikely]] return false;
  uint64_t base = 0;
  for (uint64_t k = 0; k < n; ++k) {
    const ConstByteView slice = picture.slices[k];
    const mpeg2::SliceInfo& info = picture.slice_info[k];
    const uint64_t skip = info.mb_bit_offset >> 3;
    if (info.mb_row < 0 || static_cast<uint32_t>(info.mb_row) >= rows || info.mb_col < 0 || static_cast<uint32_t>(info.mb_col) >= width ||
        skip >= slice.size() || info.quantiser_scale_code <= 0 || info.quantiser_scale_code > 31 ||
        slice.size() > SklVideoSession::kMaxBitstreamBytes - base) [[unlikely]] {
      return false;
    }
    intel_mfx::Mpeg2SliceJob j;
    j.data_offset = static_cast<uint32_t>(base + skip);
    j.data_size = static_cast<uint32_t>(slice.size() - skip);
    j.bit_offset = info.mb_bit_offset & 7;
    j.hpos = static_cast<uint32_t>(info.mb_col);
    j.vpos = static_cast<uint32_t>(info.mb_row);
    j.quantiser_scale_code = static_cast<uint32_t>(info.quantiser_scale_code);
    if (!jobs_.push_back(j)) [[unlikely]] return false;
    base += slice.size();
  }
  for (uint64_t k = 0; k < n; ++k) {
    intel_mfx::Mpeg2SliceJob& j = jobs_[k];
    j.last = k + 1 == n;
    j.next_vpos = j.last ? rows : jobs_[k + 1].vpos;
    j.next_hpos = j.last ? 0 : jobs_[k + 1].hpos;
    const int64_t first = int64_t{j.vpos} * width + j.hpos, end = int64_t{j.next_vpos} * width + j.next_hpos;
    if (end <= first || end - first > 255) [[unlikely]] return false;
    j.mb_count = static_cast<uint32_t>(end - first);
  }
  *count = n;
  return true;
}

bool IntelSklMpeg2Decoder::read_back(int slot, const mpeg2::OffloadPicture& picture) {
  const IntelSklClientBuffer& buffer = surfaces_[slot].buffer;
  buffer.invalidate();
  const bool field = picture.pic->structure != mpeg2::kFramePicture;
  const uint32_t first = field && picture.pic->structure == mpeg2::kBottomField ? 1 : 0, step = field ? 2 : 1;
  if (picture.stride[0] <= 0 || picture.stride[1] <= 0 || picture.stride[2] <= 0) [[unlikely]] return false;
  return intel_mfx::detile_nv12_to_planes(buffer.view(), layout_, width_, height_, picture.plane[0], static_cast<uint32_t>(picture.stride[0]),
                                          picture.plane[1], static_cast<uint32_t>(picture.stride[1]), picture.plane[2],
                                          static_cast<uint32_t>(picture.stride[2]), first, step);
}

bool IntelSklMpeg2Decoder::engine_picture(IntelSklGt& gt, const mpeg2::OffloadPicture& picture) {
  using namespace intel_mfx;
  if (!picture.seq || !picture.pic || picture.slot < 0 || static_cast<uint32_t>(picture.slot) >= kSurfaces) [[unlikely]] return false;
  // An earlier picture that timed out still owns the memory: nothing of it is touched (not even greyed) until the GT ended it.
  if (session_.quiescent() != MemStatus::Ok) [[unlikely]] return false;
  const mpeg2::SequenceHeader& seq = *picture.seq;
  const mpeg2::PictureHeader& pic = *picture.pic;
  const uint32_t mb_width = static_cast<uint32_t>(seq.mb_width), mb_height = static_cast<uint32_t>(seq.mb_height);
  if (!open_surfaces(mb_width * 16, mb_height * 16)) [[unlikely]] return false;
  const int slot = picture.slot;
  auto fail = [&]() {
    grey(slot);
    return false;
  };

  // This picture and the ones it predicts from.
  uint64_t current = 0, forward = 0, backward = 0;
  if (!surface(gt, slot, &current)) [[unlikely]] return fail();
  const bool have_forward = picture.forward_slot >= 0 && surface(gt, picture.forward_slot, &forward);
  const bool have_backward = picture.backward_slot >= 0 && surface(gt, picture.backward_slot, &backward);
  if ((picture.forward_slot >= 0 && !have_forward) || (picture.backward_slot >= 0 && !have_backward)) [[unlikely]] return fail();
  // The reference array: two entries for the frame (or top field) references, two more for the bottom field references when the
  // picture may predict by field; the second field of a P frame may predict from the first field of its own frame. An absent
  // reference repeats the first.
  AvcBuffers b;
  b.mocs = mocs_field(kMocsIndexPageTable);   // 9.4/9.5: the page table's caching
  b.deblocking_enabled = false;                // MPEG-2 has no in-loop filter: the pre-deblocking output
  const bool second_field = picture.second_field && pic.structure != mpeg2::kFramePicture;
  uint64_t refs[4] = {0, 0, 0, 0};
  auto fill = [&](uint32_t base, bool current_for_bottom) {
    uint32_t n = 0;
    if (pic.type == mpeg2::kPictureP) {
      if (second_field && (pic.structure == mpeg2::kBottomField) == current_for_bottom) refs[base + n++] = current;
      if (have_forward) refs[base + n++] = forward;
    } else if (pic.type == mpeg2::kPictureB) {
      if (have_forward) refs[base + n++] = forward;
      if (have_backward) refs[base + n++] = backward;
    }
    for (; n < 2; ++n) refs[base + n] = refs[base];
  };
  fill(0, true);
  if (!pic.frame_pred_frame_dct) fill(2, false);
  for (uint32_t i = 0; i < 4; ++i) b.reference_pictures[i] = refs[i];
  // Media 2.1's BSD/MPC row store size (width in macroblocks x 128 bytes), which the MPEG-2 decoder uses as well.
  if (session_.ensure_buffer(gt, bsd_mpc_, uint64_t{mb_width} * 64 * 2) != MemStatus::Ok) [[unlikely]] return fail();
  b.current_picture = current;
  b.bsd_mpc_row_store = bsd_mpc_.address();

  uint64_t slice_count = 0;
  if (!build_slices(picture, &slice_count)) [[unlikely]] return fail();
  uint64_t bits = 0;
  if (session_.upload_bitstream(gt, picture.slices, &bits) != MemStatus::Ok) [[unlikely]] return fail();
  b.bitstream = session_.bitstream_address();

  Mpeg2Picture p;
  p.width_in_mbs = mb_width;
  p.height_in_mbs = mb_height;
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

  ArrayView<uint32_t> space;
  if (session_.begin_batch(gt, kFixedJobDwords + slice_count * kSliceDwords, &space) != MemStatus::Ok) [[unlikely]] return fail();
  // Media 2 and 2.2: the job's commands in their fixed order.
  DwordWriter w(space);
  emit_mi_flush(w);
  emit_pipe_mode_select(w, kFormatMpeg2, /*post_deblocking_output=*/false, /*pre_deblocking_output=*/true);
  emit_surface_state(w, width_, height_, layout_);
  emit_pipe_buf_addr_state(w, b);
  emit_bsp_buf_base_addr_state(w, b);
  emit_mpeg2_pic_state(w, p);
  emit_qm_state(w, kQmMpegIntra, ConstByteView(picture.intra_matrix, 64));
  emit_qm_state(w, kQmMpegNonIntra, ConstByteView(picture.non_intra_matrix, 64));
  emit_ind_obj_base_addr_state(w, b.bitstream, b.mocs);
  for (uint64_t k = 0; k < slice_count; ++k) emit_mpeg2_bsd_object(w, jobs_[k]);
  if (!w.ok()) [[unlikely]] return fail();

  SklDecodeStatus status;
  const MemStatus st = session_.run(gt, w.count(), &status);
  if (st == MemStatus::Timeout) [[unlikely]] return false;   // the engine may still write the surfaces: left alone (see quiescent())
  if (st != MemStatus::Ok) [[unlikely]] return fail();
  last_status_ = status;
  if (status.error_flags != 0) ++flagged_;   // the engine concealed what it could not decode; the picture is kept
  if (!read_back(slot, picture)) [[unlikely]] return fail();
  return true;
}

SubmitResult IntelSklMpeg2Decoder::submit(const VideoPacket& packet) {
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

bool IntelSklMpeg2Decoder::receive(VideoFrame* frame) {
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

VideoFormat IntelSklMpeg2Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics IntelSklMpeg2Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_ + flagged_;
  return s;
}

}  // namespace hardware::intel_skl
