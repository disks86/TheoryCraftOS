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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringNvdecH264.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::nv_turing {

using F = NvTuringFifoStatus;

namespace {

constexpr uint8_t kStartCode[3] = {0, 0, 1};
constexpr uint64_t kBufferAlignment = 256;   // 13.2: the 0x4xx methods carry address >> 8
constexpr uint64_t kSemaphoreBytes = 16;
constexpr uint64_t kSetupBytes = kNvTuringH264PictureWords * 4;
constexpr uint64_t kStatusReadBytes = 56;    // nvdec_status_s

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// The one place the session sees engine memory as 32-bit words (the picture structure, the slice table, the status and the semaphore,
// which the engine reads and writes as words): a DmaBuffer is page aligned and its size a multiple of the page, so the words are
// aligned and whole; the view lives as long as the block.
ArrayView<uint32_t> words_of(const NvTuringVideoMemory& memory) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(memory.view().data()), memory.size() / 4);
}

}  // namespace

NvTuringNvdecH264Decoder::NvTuringNvdecH264Decoder(allocators::IAllocator& allocator, INvTuringVideoEngine& engine,
                                                   const nv_memfifo::NvMemFifoChip& push_chip, const DecoderConfig& config)
    : allocator_(allocator), engine_(engine), push_chip_(push_chip), config_(config), parser_(allocator), slices_(allocator), starts_(allocator),
      out_(allocator) {
  h264::PictureInfo* slots[h264::kMaxPictures];
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    slots[i] = &infos_[i];
    surface_of_[i] = -1;
  }
  for (int8_t& owner : owner_) owner = -1;
  dpb_.attach(slots, h264::kMaxPictures);
}

NvTuringNvdecH264Decoder::~NvTuringNvdecH264Decoder() { release_buffers(); }

void NvTuringNvdecH264Decoder::release_buffers() {
  NvTuringVideoMemory* const blocks[] = {&setup_, &slice_table_, &bitstream_, &coloc_, &history_, &mbhist_, &status_buffer_, &semaphore_};
  for (NvTuringVideoMemory* block : blocks) engine_.release(*block);
  for (NvTuringVideoMemory& surface : surfaces_) engine_.release(surface);
  for (int8_t& owner : owner_) owner = -1;
  for (int8_t& surface : surface_of_) surface = -1;
  configured_ = false;
}

bool NvTuringNvdecH264Decoder::prepare() {
  video_class_ = engine_.video_class();
  if (config_.codec != VideoCodec::H264 || video_class_ == 0) [[unlikely]] return false;
  NvTuringVideoClass cls;
  if (!nv_turing_video_class(static_cast<uint16_t>(video_class_), &cls) || cls.engine != NvTuringVideoEngine::Nvdec) [[unlikely]] return false;
  if (config_.width > kNvTuringNvdecMaxDimension || config_.height > kNvTuringNvdecMaxDimension) [[unlikely]] return false;
  if (config_.codec_config.empty()) return true;
  if (!parser_.configure(config_.codec_config)) [[unlikely]] return false;
  const h264::ParameterSets* sets = parser_.parameter_sets();
  if (sets == nullptr) return true;
  for (const h264::Sps& sps : sets->sps) {
    if (!sps.valid) continue;
    dpb_.set_sps(&sps);
    return configure_stream(sps);   // the first sequence parameter set: a stream with another size reconfigures at its first picture
  }
  return true;
}

bool NvTuringNvdecH264Decoder::configure_stream(const h264::Sps& sps) {
  release_buffers();
  if (broken_) [[unlikely]] return false;
  if (sps.mb_w < 1 || sps.mb_h < 1 || (sps.chroma_format_idc != 0 && sps.chroma_format_idc != 1)) [[unlikely]] return false;
  const uint32_t width = static_cast<uint32_t>(sps.mb_w) * 16, height = static_cast<uint32_t>(sps.mb_h) * 16;
  if (width > kNvTuringNvdecMaxDimension || height > kNvTuringNvdecMaxDimension) [[unlikely]] return false;
  if (!sps.frame_mbs_only && (sps.mb_h & 1) != 0) [[unlikely]] return false;   // FrameHeightInMbs = 2 * PicHeightInMapUnits
  if (sps.max_num_ref_frames < 0 || sps.max_num_ref_frames > static_cast<int>(kNvTuringH264DpbEntries)) [[unlikely]] return false;
  if (sps.crop_l < 0 || sps.crop_r < 0 || sps.crop_t < 0 || sps.crop_b < 0 || uint64_t(sps.crop_l) + uint64_t(sps.crop_r) >= width ||
      uint64_t(sps.crop_t) + uint64_t(sps.crop_b) >= height || ((sps.crop_l | sps.crop_t) & 1) != 0) [[unlikely]] {
    return false;
  }
  mb_w_ = sps.mb_w;
  mb_h_ = sps.mb_h;
  frame_mbs_only_ = sps.frame_mbs_only;
  map_units_ = static_cast<uint32_t>(sps.frame_mbs_only ? sps.mb_h : sps.mb_h / 2);
  max_refs_ = static_cast<uint32_t>(sps.max_num_ref_frames);
  monochrome_ = sps.chroma_format_idc == 0;
  crop_x_ = static_cast<uint32_t>(sps.crop_l);
  crop_y_ = static_cast<uint32_t>(sps.crop_t);
  shown_w_ = width - crop_x_ - static_cast<uint32_t>(sps.crop_r);
  shown_h_ = height - crop_y_ - static_cast<uint32_t>(sps.crop_b);
  if (!nv_turing_h264_session_sizes(static_cast<uint32_t>(mb_w_), map_units_, max_refs_, &sizes_)) [[unlikely]] return false;

  // The surfaces (9.8 with step 4): luma one byte per sample, chroma one two-byte element per pair of samples, both block linear.
  NvTuringImageDesc desc;
  desc.video = true;
  desc.element_bytes = 1;
  desc.width = width;
  desc.height = height;
  NvTuringImageLayout luma, chroma;
  if (nv_turing_image_layout(desc, &luma) != NvTuringLayoutError::None) [[unlikely]] return false;
  desc.element_bytes = 2;
  desc.width = width / 2;
  desc.height = height / 2;
  if (nv_turing_image_layout(desc, &chroma) != NvTuringLayoutError::None) [[unlikely]] return false;
  const NvTuringTiling& lt = luma.levels[0].tiling;
  const NvTuringTiling& ct = chroma.levels[0].tiling;
  // One gob_height in the picture structure covers both planes: a chroma plane too small for the luma block height is refused.
  if (!lt.block_linear || !ct.block_linear || lt.y_log2 != ct.y_log2 || lt.x_log2 != 0 || lt.y_log2 < 1) [[unlikely]] return false;
  gob_height_log2_ = lt.y_log2;
  luma_ = {0, luma.levels[0].row_pitch, luma.levels[0].padded_rows, luma.size};
  chroma_ = {align_up(luma.size, kBufferAlignment), chroma.levels[0].row_pitch, chroma.levels[0].padded_rows, chroma.size};
  surface_bytes_ = chroma_.offset + chroma_.bytes;

  // The session buffers (13.3 step 4), the picture structure, the slice table (at most one slice per macroblock, plus the end), the
  // bitstream (room for every macroblock as PCM, 384 bytes, and the headers; it grows if a picture needs more), the status buffer.
  const uint64_t mbs = uint64_t{static_cast<uint32_t>(mb_w_)} * static_cast<uint32_t>(mb_h_);
  const bool made = engine_.allocate(kSetupBytes, &setup_) && engine_.allocate((mbs + 1) * 4, &slice_table_) &&
                    engine_.allocate(mbs * 400 + 4096, &bitstream_) && engine_.allocate(sizes_.coloc, &coloc_) &&
                    engine_.allocate(sizes_.history, &history_) && engine_.allocate(sizes_.mbhist, &mbhist_) &&
                    engine_.allocate(kNvTuringNvdecStatusBytes, &status_buffer_) && engine_.allocate(kSemaphoreBytes, &semaphore_);
  if (!made) [[unlikely]] {
    release_buffers();
    return false;
  }
  for (int i = 0; i < h264::kMaxPictures; ++i) {
    infos_[i].has_memory = false;
    frames_[i].reset();
  }
  sps_ = &sps;
  configured_ = true;
  return true;
}

// Whether `sps` describes the sequence the buffers were made for (the parser keeps parameter sets by id, so the values are compared, not
// the object).
bool NvTuringNvdecH264Decoder::same_sequence(const h264::Sps& sps) const {
  const uint32_t width = static_cast<uint32_t>(sps.mb_w) * 16, height = static_cast<uint32_t>(sps.mb_h) * 16;
  return sps.mb_w == mb_w_ && sps.mb_h == mb_h_ && sps.frame_mbs_only == frame_mbs_only_ && static_cast<uint32_t>(sps.max_num_ref_frames) == max_refs_ &&
         (sps.chroma_format_idc == 0) == monochrome_ && static_cast<uint32_t>(sps.crop_l) == crop_x_ && static_cast<uint32_t>(sps.crop_t) == crop_y_ &&
         width - static_cast<uint32_t>(sps.crop_l) - static_cast<uint32_t>(sps.crop_r) == shown_w_ &&
         height - static_cast<uint32_t>(sps.crop_t) - static_cast<uint32_t>(sps.crop_b) == shown_h_;
}

bool NvTuringNvdecH264Decoder::ensure_frame(int slot) {
  if (!frames_[slot]) {
    frames_[slot] = UniquePointer<VideoFrameBuffer>::make(allocator_, allocator_);
    if (!frames_[slot]) [[unlikely]] return false;
  }
  return frames_[slot]->allocate({shown_w_, shown_h_, PixelFormat::Nv12});
}

int NvTuringNvdecH264Decoder::surface_for(const h264::PictureInfo& picture) {
  const int slot = picture.slot;
  if (surface_of_[slot] >= 0) return surface_of_[slot];
  int chosen = -1;
  // A free surface with memory first, then a free one without, then the surface of a picture that is neither a reference nor this one
  // (its samples were read back when it was decoded).
  for (uint32_t h = 0; h < kNvTuringH264Slots && chosen < 0; ++h) chosen = owner_[h] < 0 && surfaces_[h].va != 0 ? static_cast<int>(h) : -1;
  for (uint32_t h = 0; h < kNvTuringH264Slots && chosen < 0; ++h) chosen = owner_[h] < 0 ? static_cast<int>(h) : -1;
  for (uint32_t h = 0; h < kNvTuringH264Slots && chosen < 0; ++h) {
    const int owner = owner_[h];
    if (owner < 0 || owner == slot || infos_[owner].is_ref || &infos_[owner] == dpb_.cur()) continue;
    surface_of_[owner] = -1;
    owner_[h] = -1;
    chosen = static_cast<int>(h);
  }
  if (chosen < 0) [[unlikely]] return -1;
  if (surfaces_[chosen].va == 0 && !engine_.allocate(surface_bytes_, &surfaces_[chosen])) [[unlikely]] return -1;
  owner_[chosen] = static_cast<int8_t>(slot);
  surface_of_[slot] = static_cast<int8_t>(chosen);
  return chosen;
}

// 8.2.5.2: a "non-existing" frame gets a surface and a frame holding the samples of the reference decoded before it (or mid-grey), as
// the CPU decoder conceals a lost picture.
bool NvTuringNvdecH264Decoder::prepare_non_existing(void* context, h264::PictureInfo* frame, const h264::PictureInfo* previous) {
  NvTuringNvdecH264Decoder& self = *static_cast<NvTuringNvdecH264Decoder*>(context);
  const int surface = self.surface_for(*frame);
  if (surface < 0 || !self.ensure_frame(frame->slot)) [[unlikely]] return false;
  frame->has_memory = true;
  const ByteView into = self.surfaces_[surface].view();
  const int from = previous != nullptr && previous != frame ? self.surface_of_[previous->slot] : -1;
  if (from >= 0 && self.frames_[previous->slot] && self.frames_[previous->slot]->valid()) {
    const ByteView source = self.surfaces_[from].view();
    driver::dma_invalidate(source);
    if (!into.copy_from(source.first(self.surface_bytes_))) [[unlikely]] return false;
    for (uint32_t p = 0; p < 2; ++p) {
      if (!self.frames_[frame->slot]->plane(p).copy_from(ConstByteView(self.frames_[previous->slot]->plane(p)))) [[unlikely]] return false;
    }
    frame->keyframe = previous->keyframe;
  } else if (previous != frame) {
    into.first(self.surface_bytes_).fill(128);
    self.paint_grey(frame->slot);
  }
  driver::dma_clean(into);
  return true;
}

void NvTuringNvdecH264Decoder::paint_grey(int slot) {
  if (!frames_[slot] || !frames_[slot]->valid()) return;
  for (uint32_t p = 0; p < 2; ++p) frames_[slot]->plane(p).fill(128);
}

bool NvTuringNvdecH264Decoder::all_mapped() const {
  const NvTuringVideoMemory* const blocks[] = {&setup_, &slice_table_, &bitstream_, &coloc_, &history_, &mbhist_, &status_buffer_, &semaphore_};
  for (const NvTuringVideoMemory* block : blocks) {
    if (!engine_.mapped(*block)) return false;
  }
  for (uint32_t h = 0; h < kNvTuringH264Slots; ++h) {
    if (owner_[h] >= 0 && !engine_.mapped(surfaces_[h])) return false;
  }
  return true;
}

SubmitResult NvTuringNvdecH264Decoder::submit(const VideoPacket& packet) {
  if (broken_ || video_class_ == 0) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (dpb_.output_ready()) return SubmitResult::Full;
  if (!parser_.parse(packet.data, &slices_)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  ArrayView<const H264Slice> all = slices_.view();
  if (!all.empty()) {
    const H264Slice& first = all[0];
    const h264::Sps* sps = parser_.sps_for(first.header);
    if (sps == nullptr) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    if (!configured_ || !same_sequence(*sps)) {
      // Nothing is decoded before the first IDR picture (an I picture will do), and another sequence needs new buffers: first let every
      // picture of the old one out.
      if (!configured_ && !first.header.idr() && first.header.type != h264::kSliceI) [[unlikely]] {
        ++stats_.errors;
        return SubmitResult::Invalid;
      }
      dpb_.bump_output(true);
      if (dpb_.output_ready()) {
        parser_.reset();   // the packet will come again
        return SubmitResult::Full;
      }
      dpb_.set_sps(sps);
      dpb_.clear_pictures();
      if (!configure_stream(*sps)) [[unlikely]] {
        ++stats_.errors;
        return SubmitResult::Invalid;
      }
    }
  }
  uint64_t i = 0;
  const uint64_t n = all.size();
  while (i < n) {
    uint64_t j = i + 1;
    while (j < n && !all[j].starts_picture) ++j;
    (void)decode_picture(packet.data, all.subview(i, j - i), packet.pts_us);
    i = j;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

// The slices of one picture, each behind a start code, and the offset of each from the start of the bitstream buffer (13.3 step 3).
bool NvTuringNvdecH264Decoder::gather_bitstream(ConstByteView packet, ArrayView<const H264Slice> slices, uint32_t* slice_count) {
  uint64_t total = 0;
  for (const H264Slice& slice : slices) {
    ConstByteView nal;
    if (!packet.try_subview(slice.nal_offset, slice.nal_size, &nal) || nal.empty()) [[unlikely]] return false;
    if (nal.size() > UINT32_MAX - total - sizeof(kStartCode)) [[unlikely]] return false;
    total += sizeof(kStartCode) + nal.size();
  }
  if (slices.size() + 1 > slice_table_.size() / 4) [[unlikely]] return false;
  if (total > bitstream_.size() && !engine_.allocate(align_up(total, 4096), &bitstream_)) [[unlikely]] return false;
  const ByteView out = bitstream_.view();
  starts_.clear();
  uint64_t at = 0;
  for (const H264Slice& slice : slices) {
    const ConstByteView nal = packet.subview(slice.nal_offset, slice.nal_size);
    if (!starts_.push_back(static_cast<uint32_t>(at))) [[unlikely]] return false;
    if (!out.subview(at).copy_from(ConstByteView(kStartCode)) || !out.subview(at + sizeof(kStartCode)).copy_from(nal)) [[unlikely]] return false;
    at += sizeof(kStartCode) + nal.size();
  }
  ArrayView<uint32_t> table = words_of(slice_table_).first(slices.size() + 1);
  if (!nv_turing_h264_slice_offsets(table, starts_.view(), static_cast<uint32_t>(at))) [[unlikely]] return false;
  driver::dma_clean(out.first(at));
  driver::dma_clean(slice_table_.view().first(table.size() * 4));   // the table starts the block
  *slice_count = static_cast<uint32_t>(slices.size());
  return true;
}

bool NvTuringNvdecH264Decoder::fill_picture(const h264::Sps& sps, const h264::Pps& pps, const h264::SliceHeader& header, const h264::PictureInfo& cur,
                                            int current_surface, uint32_t slice_count) {
  NvTuringH264Picture p;
  p.bitstream_bytes = words_of(slice_table_)[slice_count];   // the end of the last slice (13.3 step 3)
  p.slice_count = slice_count;
  p.log2_max_pic_order_cnt_lsb_minus4 = static_cast<uint32_t>(sps.log2_max_poc_lsb - 4);
  p.delta_pic_order_always_zero_flag = sps.delta_pic_order_always_zero;
  p.frame_mbs_only_flag = sps.frame_mbs_only;
  p.width_in_mbs = static_cast<uint32_t>(sps.mb_w);
  p.height_in_map_units = map_units_;
  p.mb_adaptive_frame_field_flag = sps.mbaff;
  p.direct_8x8_inference_flag = sps.direct_8x8_inference;
  p.log2_max_frame_num_minus4 = static_cast<uint32_t>(sps.log2_max_frame_num - 4);
  p.chroma_format_idc = static_cast<uint32_t>(sps.chroma_format_idc);
  p.pic_order_cnt_type = static_cast<uint32_t>(sps.poc_type);
  p.qpprime_y_zero_transform_bypass_flag = sps.qpprime_bypass;
  p.max_num_ref_frames = max_refs_;

  p.entropy_coding_mode_flag = pps.cabac;
  p.bottom_field_pic_order_in_frame_present_flag = pps.bottom_field_pic_order;
  p.num_ref_idx_l0_default_active_minus1 = static_cast<uint32_t>(pps.num_ref_idx_default[0] - 1);
  p.num_ref_idx_l1_default_active_minus1 = static_cast<uint32_t>(pps.num_ref_idx_default[1] - 1);
  p.weighted_pred_flag = pps.weighted_pred;
  p.weighted_bipred_idc = static_cast<uint32_t>(pps.weighted_bipred_idc);
  p.pic_init_qp_minus26 = pps.pic_init_qp - 26;
  p.chroma_qp_index_offset = pps.chroma_qp_offset[0];
  p.second_chroma_qp_index_offset = pps.chroma_qp_offset[1];
  p.deblocking_filter_control_present_flag = pps.deblocking_control;
  p.constrained_intra_pred_flag = pps.constrained_intra_pred;
  p.redundant_pic_cnt_present_flag = pps.redundant_pic_cnt_present;
  p.transform_8x8_mode_flag = pps.transform_8x8;
  if (sps.scaling_matrix_present || pps.scaling_matrix_present) {
    p.has_scaling_lists = true;
    parser_.parameter_sets()->effective_scaling(sps, pps, p.weight_scale_4x4, p.weight_scale_8x8);
  }

  const int structure = dpb_.structure();
  const bool second = dpb_.second_field();
  p.field_pic_flag = header.field_pic;
  p.bottom_field_flag = header.bottom_field;
  p.second_field = second;
  p.ref_pic_flag = header.nal_ref_idc != 0;
  p.frame_num = static_cast<uint32_t>(header.frame_num);
  // A field picture's own count, and the other field's where it was decoded already (its first field); otherwise the present one twice.
  const int own = dpb_.pic_poc();
  p.field_order_count[0] = structure == 3 ? dpb_.top_poc() : structure == 1 ? own : second ? cur.top_poc : own;
  p.field_order_count[1] = structure == 3 ? dpb_.bottom_poc() : structure == 2 ? own : second ? cur.bottom_poc : own;
  p.current_slot = static_cast<uint32_t>(current_surface);
  p.luma_pitch = static_cast<uint32_t>(luma_.pitch);
  p.chroma_pitch = static_cast<uint32_t>(chroma_.pitch);
  p.gob_height_log2 = gob_height_log2_;

  // 13.3 step 2: every picture marked for reference, the current frame's first field among them when this is its second field.
  uint32_t count = 0;
  for (const h264::PictureInfo& q : infos_) {
    if (!q.in_use || !q.is_ref) continue;
    const bool top = q.field_ref[0] != 0, bottom = q.field_ref[1] != 0;
    if (!top && !bottom) continue;
    const int surface = surface_of_[q.slot];
    if (surface < 0 || count >= kNvTuringH264DpbEntries) [[unlikely]] return false;
    NvTuringH264Reference& r = references_[count++];
    r = NvTuringH264Reference{};
    r.slot = static_cast<uint32_t>(surface);
    r.top_field = top;
    r.bottom_field = bottom;
    r.long_term = q.is_long;
    r.non_existing = q.non_existing;
    r.is_field = q.field_coded;
    r.field_order_count[0] = static_cast<uint32_t>(q.top_poc);
    r.field_order_count[1] = static_cast<uint32_t>(q.bottom_poc);
    r.frame_index = q.is_long ? q.long_term_idx : q.frame_num;
  }
  p.references = ArrayView<const NvTuringH264Reference>(references_, count);
  const ArrayView<uint32_t> words = words_of(setup_).first(kNvTuringH264PictureWords);
  if (!nv_turing_h264_picture(words, p)) [[unlikely]] return false;
  driver::dma_clean(setup_.view().first(words.size() * 4));   // the structure starts the block
  return true;
}

bool NvTuringNvdecH264Decoder::run_picture() {
  if (!all_mapped()) [[unlikely]] return false;   // the engine was stopped or started again since the session mapped its memory
  NvTuringH264Decode d;
  d.picture_setup = setup_.va;
  d.bitstream = bitstream_.va;
  d.slice_offsets = slice_table_.va;
  d.coloc = coloc_.va;
  d.history = history_.va;
  d.status = status_buffer_.va;
  d.mbhist = mbhist_.va;
  for (uint32_t h = 0; h < kNvTuringH264Slots; ++h) {
    if (owner_[h] < 0) continue;
    d.luma[h] = surfaces_[h].va + luma_.offset;
    d.chroma[h] = surfaces_[h].va + chroma_.offset;
  }
  d.frame_counter = frame_counter_;
  d.max_num_ref_frames = max_refs_;
  d.completion.address = semaphore_.va;
  d.completion.payload = ++payload_;

  // What the engine writes is cleared first, so that nothing of an earlier picture is taken for this one's.
  const ArrayView<uint32_t> semaphore = words_of(semaphore_);
  __atomic_store_n(&semaphore[0], 0u, __ATOMIC_RELEASE);
  status_buffer_.view().first(kStatusReadBytes).fill(0);
  driver::dma_clean(semaphore_.view());
  driver::dma_clean(status_buffer_.view().first(kStatusReadBytes));

  nv_memfifo::NvMemFifoPushWriter push(push_chip_, ArrayView<uint32_t>(words_));
  if (!nv_turing_nvdec_h264_decode(push, static_cast<uint16_t>(video_class_), d)) [[unlikely]] return false;
  const F ran = engine_.run(push.words(), kNvTuringNvdecTimeoutUs);
  if (ran != F::Ok) [[unlikely]] return false;
  driver::dma_invalidate(semaphore_.view());
  if (__atomic_load_n(&semaphore[0], __ATOMIC_ACQUIRE) != payload_) [[unlikely]] return false;   // the fence passed, the engine's release did not
  driver::dma_invalidate(status_buffer_.view().first(kStatusReadBytes));
  if (!nv_turing_nvdec_read_status(ArrayView<const uint32_t>(words_of(status_buffer_)).first(kStatusReadBytes / 4), &status_)) [[unlikely]] return false;
  ++frame_counter_;
  return true;
}

void NvTuringNvdecH264Decoder::read_back(const h264::PictureInfo& picture, int surface) {
  VideoFrameBuffer& frame = *frames_[picture.slot];
  const ConstByteView tiled = surfaces_[surface].view();
  driver::dma_invalidate(tiled.first(surface_bytes_));
  NvTuringTiledSurface plane;
  plane.tiling.block_linear = true;
  plane.tiling.y_log2 = static_cast<uint8_t>(gob_height_log2_);
  plane.gob = NvTuringGobType::TuringColor2D;   // 9.8: colour images of Turing to Ada (Hopper and Blackwell have no GSP-RM channels here)
  plane.pitch_bytes = luma_.pitch;
  plane.height_rows = luma_.rows;
  const bool luma = nv_turing_untile(plane, tiled.subview(luma_.offset, luma_.bytes), frame.plane(0), frame.format().plane_stride(0), crop_x_,
                                     crop_y_, 0, shown_w_, shown_h_);
  bool chroma = true;
  if (monochrome_) {
    frame.plane(1).fill(128);   // as the CPU decoder shows a monochrome picture
  } else {
    plane.pitch_bytes = chroma_.pitch;
    plane.height_rows = chroma_.rows;
    chroma = nv_turing_untile(plane, tiled.subview(chroma_.offset, chroma_.bytes), frame.plane(1), frame.format().plane_stride(1), crop_x_,
                              crop_y_ / 2, 0, 2 * uint64_t{frame.format().chroma_width()}, frame.format().chroma_height());
  }
  if (!luma || !chroma) [[unlikely]] {
    ++stats_.errors;
    paint_grey(picture.slot);
    return;
  }
  // A first field: the other field's lines are mid-grey until its pair comes (as the CPU decoder shows a field without its pair).
  const int structure = dpb_.structure();
  if (structure != 3 && !dpb_.second_field()) {
    const uint32_t other = structure == 1 ? 1u : 0u;
    const VideoFormat& f = frame.format();
    for (uint32_t y = 0; y < f.height; ++y) {
      if (((crop_y_ + y) & 1) == other) frame.plane(0).subview(uint64_t{y} * f.plane_stride(0), f.width).fill(128);
    }
    for (uint32_t y = 0; y < f.chroma_height(); ++y) {
      if (((crop_y_ / 2 + y) & 1) == other) frame.plane(1).subview(uint64_t{y} * f.plane_stride(1), 2 * uint64_t{f.chroma_width()}).fill(128);
    }
  }
}

bool NvTuringNvdecH264Decoder::decode_picture(ConstByteView packet, ArrayView<const H264Slice> group, int64_t pts) {
  const H264Slice& first = group[0];
  const h264::Sps* sps = parser_.sps_for(first.header);
  const h264::Pps* pps = parser_.pps_for(first.header);
  if (sps == nullptr || pps == nullptr) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  // Like the CPU decoder: nothing decodes before an IDR picture (an I picture will do to start with).
  if (waiting_for_idr_ && !first.header.idr() && first.header.type != h264::kSliceI) return false;
  if (!configured_ || broken_ || !same_sequence(*sps)) [[unlikely]] {   // a new sequence in the middle of a packet
    ++stats_.errors;
    return false;
  }
  if (first.header.field_pic && sps->frame_mbs_only) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  if (engine_.video_class() == 0 || !all_mapped()) [[unlikely]] {
    // The engine was stopped or started again since the session mapped its memory: its references are gone.
    broken_ = true;
    ++stats_.errors;
    return false;
  }
  sps_ = sps;
  dpb_.set_sps(sps);
  if (!dpb_.fill_frame_num_gap(first.header, &NvTuringNvdecH264Decoder::prepare_non_existing, this)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  h264::PictureInfo* cur = dpb_.begin_picture(first.header, pts);
  if (cur == nullptr) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  const int surface = surface_for(*cur);
  if (surface < 0 || !ensure_frame(cur->slot)) [[unlikely]] {
    dpb_.abort_picture();
    ++stats_.errors;
    return false;
  }
  cur->has_memory = true;
  waiting_for_idr_ = false;

  uint32_t slice_count = 0;
  bool decoded = false;
  if (gather_bitstream(packet, group, &slice_count) && fill_picture(*sps, *pps, first.header, *cur, surface, slice_count)) {
    if (run_picture()) {
      decoded = true;
      if (!status_.ok()) ++stats_.errors;   // concealed by the engine: shown as written
      read_back(*cur, surface);
    } else {
      broken_ = true;   // the engine's state (and the references it holds) can no longer be trusted
    }
  }
  if (!decoded) {
    ++stats_.errors;
    paint_grey(cur->slot);
  }
  dpb_.finish_picture(group[group.size() - 1].header);
  return decoded;
}

bool NvTuringNvdecH264Decoder::receive(VideoFrame* frame) {
  h264::PictureInfo* p = dpb_.take_output();
  if (p == nullptr || sps_ == nullptr) return false;
  if (!frames_[p->slot] || !frames_[p->slot]->valid()) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  VideoFrame in = frames_[p->slot]->frame(p->pts, p->keyframe);
  in.limited_range = !sps_->full_range;
  in.video_signal_type = sps_->video_signal_type;
  in.matrix_coefficients = sps_->matrix_coefficients;
  if (config_.output == PixelFormat::Nv12) {
    *frame = in;
  } else {
    if (!out_.allocate({shown_w_, shown_h_, config_.output}) || !convert_frame(in, out_)) [[unlikely]] {
      ++stats_.errors;
      return false;
    }
    *frame = out_.frame(p->pts, p->keyframe);
    frame->limited_range = in.limited_range && config_.output != PixelFormat::Bgra8888;
    frame->video_signal_type = in.video_signal_type;
    frame->matrix_coefficients = in.matrix_coefficients;
  }
  ++stats_.frames;
  return true;
}

void NvTuringNvdecH264Decoder::reset() {
  dpb_.reset();
  waiting_for_idr_ = true;
  parser_.reset();
}

VideoFormat NvTuringNvdecH264Decoder::output_format() const {
  VideoFormat f;
  if (sps_ != nullptr && configured_) {
    f.width = shown_w_;
    f.height = shown_h_;
    f.pixel_format = config_.output;
  }
  return f;
}

}  // namespace hardware::nv_turing
