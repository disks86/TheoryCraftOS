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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoDecode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Layout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Setup.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::intel_gen6 {

using intel_mem::MemStatus;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kDataMinimum = 1u << 20;     // the first slice-data buffer
constexpr uint64_t kDataPadding = 64;           // zeros behind the last piece (the engine reads ahead)
constexpr uint64_t kBatchMinimum = 64u * 1024u;
constexpr uint8_t kGrey = 128;

constexpr uint64_t page_round_up(uint64_t v) { return (v + kPage - 1u) & ~(kPage - 1u); }

// The AVC batch of 3.1: the head and picture state (flush 4, pipe mode 4, surface 6, buffers 24, BSP 4, image 13, QM 58, direct
// mode 69), the last phantom slice, the end; per slice its indirect base (11), two reference lists (20), two weight tables (196), the
// slice state (11), the BSD object (6) and possibly the first phantom slice (17).
constexpr uint32_t kAvcBatchFixed = 4 + 4 + 6 + 24 + 4 + 13 + 58 + 69 + 17 + 2 + 32;
constexpr uint32_t kAvcBatchPerSlice = 11 + 20 + 196 + 11 + 6 + 17;
// MPEG-2: the head (42), picture state 4, two matrices (36), one indirect base (11), the end; 5 per slice.
constexpr uint32_t kMpeg2BatchFixed = 42 + 4 + 36 + 11 + 2 + 32;
constexpr uint32_t kMpeg2BatchPerSlice = 5;

}  // namespace

// ---------------------------------------------------------------- Y tiling

uint64_t y_tiled_offset(uint32_t pitch, intel_mem::Swizzle swizzle, uint32_t x, uint32_t y) {
  // 9.7: tiles of 128 bytes x 32 rows in row-major order of the surface, the byte inside a tile from y_tile_offset().
  const uint64_t tiles_per_row = pitch / kMfxTileWidth;
  const uint64_t tile = (uint64_t{y} / kMfxTileRows) * tiles_per_row + x / kMfxTileWidth;
  const uint64_t offset = tile * kMfxTileBytes + y_tile_offset(x % kMfxTileWidth, y % kMfxTileRows);
  return swizzle_offset(swizzle, offset);
}

namespace {

// Walks the 16-byte runs of a row (inside one, a Y tile is linear and the swizzle bits 6 and 9 do not change) and calls
// `copy(offset in the surface, offset in the row buffer, bytes)`.
template <class F>
bool for_each_run(uint64_t surface_bytes, uint32_t pitch, intel_mem::Swizzle swizzle, uint32_t x, uint32_t y, uint64_t n, F&& copy) {
  if (pitch == 0 || (pitch % kMfxTileWidth) != 0 || x > pitch || n > pitch - x) [[unlikely]] return false;
  uint64_t done = 0;
  while (done < n) {
    const uint32_t u = x + static_cast<uint32_t>(done);
    const uint64_t run_left = 16u - (u & 15u);
    const uint64_t take = run_left < n - done ? run_left : n - done;
    const uint64_t offset = y_tiled_offset(pitch, swizzle, u, y);
    if (offset > surface_bytes || take > surface_bytes - offset) [[unlikely]] return false;
    if (!copy(offset, done, take)) [[unlikely]] return false;
    done += take;
  }
  return true;
}

}  // namespace

bool read_y_tiled(ConstByteView surface, uint32_t pitch, intel_mem::Swizzle swizzle, uint32_t x, uint32_t y, ByteView out) {
  return for_each_run(surface.size(), pitch, swizzle, x, y, out.size(), [&](uint64_t at, uint64_t to, uint64_t bytes) {
    return out.subview(to, bytes).copy_from(surface.subview(at, bytes));
  });
}

bool write_y_tiled(ByteView surface, uint32_t pitch, intel_mem::Swizzle swizzle, uint32_t x, uint32_t y, ConstByteView in) {
  return for_each_run(surface.size(), pitch, swizzle, x, y, in.size(), [&](uint64_t at, uint64_t from, uint64_t bytes) {
    return surface.subview(at, bytes).copy_from(in.subview(from, bytes));
  });
}

// ---------------------------------------------------------------- IntelGen6VideoBuffers

IntelGen6VideoBuffers::~IntelGen6VideoBuffers() {
  close();
  engine_.release(&data_);
  engine_.release(&batch_);
}

void IntelGen6VideoBuffers::close() {
  for (Slot& s : slots_) {
    engine_.release(&s.surface);
    engine_.release(&s.direct_mv);
  }
  engine_.release(&intra_row_);
  engine_.release(&deblocking_row_);
  engine_.release(&bsd_mpc_row_);
  engine_.release(&mpr_row_);
  engine_.release(&bitplane_);
  open_ = false;
  width_mbs_ = height_mbs_ = 0;
}

bool IntelGen6VideoBuffers::open(MfxCodec codec, uint32_t width_mbs, uint32_t height_mbs) {
  close();
  MfxScratchSizes sizes;
  MfxSurfaceLayout layout;
  if (!mfx_decode_scratch_sizes(codec, width_mbs, height_mbs, &sizes) || !mfx_surface_layout(width_mbs * 16u, height_mbs * 16u, &layout))
      [[unlikely]] {
    return false;
  }
  auto make = [&](uint32_t bytes, Gen6VideoBuffer* buffer) { return bytes == 0 || engine_.allocate(bytes, buffer) == MemStatus::Ok; };
  if (!make(sizes.intra_row_store, &intra_row_) || !make(sizes.deblocking_row_store, &deblocking_row_) ||
      !make(sizes.bsd_mpc_row_store, &bsd_mpc_row_) || !make(sizes.mpr_row_store, &mpr_row_) || !make(sizes.bitplane, &bitplane_))
      [[unlikely]] {
    close();
    return false;
  }
  codec_ = codec;
  sizes_ = sizes;
  layout_ = layout;
  width_mbs_ = width_mbs;
  height_mbs_ = height_mbs;
  open_ = true;
  return true;
}

bool IntelGen6VideoBuffers::surface(uint32_t slot, MfxSurface* out) {
  if (!open_ || slot >= kSlots) [[unlikely]] return false;
  Slot& s = slots_[slot];
  if (!s.surface.valid()) {
    if (engine_.allocate(layout_.bytes, &s.surface) != MemStatus::Ok) [[unlikely]] return false;
    if (sizes_.direct_mv_per_picture != 0 && engine_.allocate(sizes_.direct_mv_per_picture, &s.direct_mv) != MemStatus::Ok) [[unlikely]] {
      engine_.release(&s.surface);
      return false;
    }
  }
  MfxSurface m;
  m.address = s.surface.gpu;
  m.width = width_mbs_ * 16u;
  m.height = height_mbs_ * 16u;
  m.pitch = layout_.pitch;
  m.chroma_row = layout_.luma_rows;
  *out = m;
  return true;
}

bool IntelGen6VideoBuffers::target(uint32_t slot, MfxDecodeTarget* out) {
  MfxDecodeTarget t;
  if (!surface(slot, &t.surface)) [[unlikely]] return false;
  t.intra_row_store = intra_row_.gpu;
  t.deblocking_row_store = deblocking_row_.gpu;
  t.bsd_mpc_row_store = bsd_mpc_row_.gpu;
  t.mpr_row_store = mpr_row_.gpu;
  *out = t;
  return true;
}

bool IntelGen6VideoBuffers::upload(ArrayView<const ConstByteView> pieces, bool page_each, ArrayView<uint64_t> addresses,
                                   ArrayView<uint32_t> offsets) {
  if (pieces.empty() || addresses.size() < pieces.size() || offsets.size() < pieces.size()) [[unlikely]] return false;
  // Where each piece goes; the sum stays below 4 GiB (each piece is a part of one packet).
  uint64_t total = 0;
  for (const ConstByteView& piece : pieces) {
    const uint64_t room = page_each ? page_round_up(piece.size()) : piece.size();
    if (piece.size() > 0xFFFFFFFFull || room > 0xFFFFFFFFull - total) [[unlikely]] return false;
    total += room;
  }
  if (total > 0xFFFFFFFFull - kDataPadding - kPage) [[unlikely]] return false;
  const uint64_t needed = total + kDataPadding;
  if (!data_.valid() || data_.size() < needed) {
    uint64_t want = data_.valid() ? data_.size() * 2u : kDataMinimum;
    if (want < needed) want = needed;
    if (engine_.allocate(want, &data_) != MemStatus::Ok) [[unlikely]] return false;
  }
  ByteView bytes = data_.view();
  uint64_t at = 0;
  for (uint64_t i = 0; i < pieces.size(); ++i) {
    const ConstByteView piece = pieces[i];
    if (!bytes.subview(at, piece.size()).copy_from(piece)) [[unlikely]] return false;
    addresses[i] = page_each ? data_.gpu + at : data_.gpu;
    offsets[i] = page_each ? 0u : static_cast<uint32_t>(at);
    const uint64_t room = page_each ? page_round_up(piece.size()) : piece.size();
    bytes.subview(at + piece.size(), room - piece.size()).fill(0);   // the rest of the page: no bytes of an earlier picture
    at += room;
  }
  bytes.subview(at, kDataPadding).fill(0);
  return true;
}

ArrayView<uint32_t> IntelGen6VideoBuffers::batch(uint32_t dwords) {
  const uint64_t bytes = uint64_t{dwords} * 4u;
  if (!batch_.valid() || batch_.size() < bytes) {
    const uint64_t want = bytes > kBatchMinimum ? bytes : kBatchMinimum;
    if (engine_.allocate(want, &batch_) != MemStatus::Ok) [[unlikely]] return ArrayView<uint32_t>();
  }
  return batch_.view().cast<uint32_t>();
}

MemStatus IntelGen6VideoBuffers::run(uint32_t dwords) { return engine_.run(batch_, dwords); }

bool IntelGen6VideoBuffers::read_back(uint32_t slot, const Gen6PlanarTarget& t) const {
  if (!has_surface(slot)) [[unlikely]] return false;
  const uint32_t frame_w = width_mbs_ * 16u, frame_h = height_mbs_ * 16u;
  if (t.width == 0 || t.height == 0 || t.row_step == 0 || t.row_step > 2 || t.first_row >= t.row_step || (t.crop_x & 1u) != 0 ||
      (t.crop_y & 1u) != 0 || t.crop_x > frame_w || t.width > frame_w - t.crop_x || t.crop_y > frame_h || t.height > frame_h - t.crop_y)
      [[unlikely]] {
    return false;
  }
  const ConstByteView surface = slots_[slot].surface.view();
  const intel_mem::Swizzle swizzle = engine_.y_swizzle();
  const uint32_t pitch = layout_.pitch;
  for (uint32_t r = t.first_row; r < t.height; r += t.row_step) {
    ByteView row;
    if (!t.plane[0].try_subview(uint64_t{r} * t.stride[0], t.width, &row) ||
        !read_y_tiled(surface, pitch, swizzle, t.crop_x, t.crop_y + r, row)) [[unlikely]] {
      return false;
    }
  }
  const uint32_t cw = (t.width + 1u) / 2u, ch = (t.height + 1u) / 2u;
  uint8_t interleaved[2u * mfx::kMaxWidthMbs * 8u];   // one chroma row of the widest picture (2048 / 2 pairs)
  for (uint32_t r = t.first_row; r < ch; r += t.row_step) {
    ByteView u, v;
    if (!t.plane[1].try_subview(uint64_t{r} * t.stride[1], cw, &u) || !t.plane[2].try_subview(uint64_t{r} * t.stride[2], cw, &v))
        [[unlikely]] {
      return false;
    }
    if (t.grey_chroma) {
      u.fill(kGrey);
      v.fill(kGrey);
      continue;
    }
    const ByteView pairs = ByteView(interleaved, sizeof interleaved).first(uint64_t{cw} * 2u);
    if (!read_y_tiled(surface, pitch, swizzle, t.crop_x, layout_.luma_rows + t.crop_y / 2u + r, pairs)) [[unlikely]] return false;
    for (uint32_t i = 0; i < cw; ++i) {
      u[i] = pairs[2u * i];
      v[i] = pairs[2u * i + 1u];
    }
  }
  return true;
}

void IntelGen6VideoBuffers::grey(uint32_t slot) {
  if (has_surface(slot)) slots_[slot].surface.view().fill(kGrey);
}

// ---------------------------------------------------------------- H.264

IntelGen6AvcDecoder::IntelGen6AvcDecoder(allocators::IAllocator& allocator, IIntelGen6VideoEngine& engine, const DecoderConfig& config)
    : allocator_(allocator), engine_(engine), config_(config), buffers_(engine, allocator), parser_(allocator), slices_(allocator),
      avc_slices_(allocator), slice_buffers_(allocator), pieces_(allocator), addresses_(allocator), offsets_(allocator), i420_(allocator),
      out_(allocator) {
  h264::PictureInfo* slots[h264::kMaxPictures];
  for (int i = 0; i < h264::kMaxPictures; ++i) slots[i] = &infos_[i];
  dpb_.attach(slots, h264::kMaxPictures);
}

bool IntelGen6AvcDecoder::prepare() { return config_.codec_config.empty() || parser_.configure(config_.codec_config); }

bool IntelGen6AvcDecoder::configure_stream(const h264::Sps& sps) {
  configured_ = false;
  stores_.clear();
  for (h264::PictureInfo& info : infos_) info.has_memory = false;
  // Section 1: 4:2:0 or monochrome, at most 2048 x 2048, 8 bits (the parser refuses other depths).
  if (sps.mb_w < 1 || sps.mb_h < 1 || static_cast<uint32_t>(sps.mb_w) > mfx::kMaxWidthMbs ||
      static_cast<uint32_t>(sps.mb_h) > mfx::kMaxHeightMbs || (sps.chroma_format_idc != 0 && sps.chroma_format_idc != 1)) [[unlikely]] {
    buffers_.close();
    return false;
  }
  const uint32_t w = static_cast<uint32_t>(sps.mb_w), h = static_cast<uint32_t>(sps.mb_h);
  const uint32_t crop_w = static_cast<uint32_t>(sps.crop_l + sps.crop_r), crop_h = static_cast<uint32_t>(sps.crop_t + sps.crop_b);
  if (crop_w >= w * 16u || crop_h >= h * 16u || (sps.crop_l & 1) != 0 || (sps.crop_t & 1) != 0) [[unlikely]] {
    buffers_.close();
    return false;
  }
  if (!buffers_.open(MfxCodec::Avc, w, h)) [[unlikely]] return false;
  mb_w_ = w;
  mb_h_ = h;
  width_ = w * 16u - crop_w;
  height_ = h * 16u - crop_h;
  crop_x_ = static_cast<uint32_t>(sps.crop_l);
  crop_y_ = static_cast<uint32_t>(sps.crop_t);
  monochrome_ = sps.chroma_format_idc == 0;
  full_range_ = sps.full_range;
  configured_ = true;
  return true;
}

// 8.2.5.2: a frame inferred for a gap in frame_num gets a surface; its samples are left open by the standard (mid-grey here).
bool IntelGen6AvcDecoder::fill_gap_frame(void* context, h264::PictureInfo* frame, const h264::PictureInfo* previous) {
  (void)previous;
  IntelGen6AvcDecoder& self = *static_cast<IntelGen6AvcDecoder*>(context);
  MfxSurface surface;
  if (frame->slot < 0 || !self.buffers_.surface(static_cast<uint32_t>(frame->slot), &surface)) [[unlikely]] return false;
  self.buffers_.grey(static_cast<uint32_t>(frame->slot));
  frame->has_memory = true;
  return true;
}

SubmitResult IntelGen6AvcDecoder::submit(const VideoPacket& packet) {
  if (!buffers_.usable()) [[unlikely]] {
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
    if (!configured_ || mb_w_ != static_cast<uint32_t>(sps->mb_w) || mb_h_ != static_cast<uint32_t>(sps->mb_h)) {
      // Nothing decodes before the first IDR (or I) picture, and a new size needs new buffers: everything of the old size goes out first.
      if (!configured_ && !first.header.idr() && first.header.type != h264::kSliceI) [[unlikely]] {
        ++stats_.errors;
        return SubmitResult::Invalid;
      }
      dpb_.bump_output(true);
      if (dpb_.output_ready()) {
        parser_.reset();   // the packet comes again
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
    decode_picture(packet.data, all.subview(i, j - i), packet.pts_us);
    i = j;
  }
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  return SubmitResult::Accepted;
}

void IntelGen6AvcDecoder::decode_picture(ConstByteView packet, ArrayView<const H264Slice> group, int64_t pts) {
  const H264Slice& first = group[0];
  const h264::Sps* sps = parser_.sps_for(first.header);
  const h264::Pps* pps = parser_.pps_for(first.header);
  if (sps == nullptr || pps == nullptr) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  if (waiting_for_idr_ && !first.header.idr() && first.header.type != h264::kSliceI) return;   // as the CPU decoder
  if (!configured_ || mb_w_ != static_cast<uint32_t>(sps->mb_w) || mb_h_ != static_cast<uint32_t>(sps->mb_h)) [[unlikely]] {
    ++stats_.errors;   // a size change inside one packet
    return;
  }
  dpb_.set_sps(sps);
  if (dpb_.has_frame_num_gap(first.header) && !dpb_.fill_frame_num_gap(first.header, &fill_gap_frame, this)) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  h264::PictureInfo* cur = dpb_.begin_picture(first.header, pts);
  if (cur == nullptr) [[unlikely]] {
    ++stats_.errors;
    return;
  }
  MfxSurface surface;
  if (!buffers_.surface(static_cast<uint32_t>(cur->slot), &surface)) [[unlikely]] {
    dpb_.abort_picture();
    ++stats_.errors;
    return;
  }
  cur->has_memory = true;
  waiting_for_idr_ = false;
  if (build_and_run(packet, group, *sps, *pps, *cur)) {
    ++decoded_;
  } else {
    ++stats_.errors;
    buffers_.grey(static_cast<uint32_t>(cur->slot));
  }
  dpb_.finish_picture(group[group.size() - 1].header);
}

bool IntelGen6AvcDecoder::fill_slice(const H264Slice& slice, const h264::Pps& pps, const AvcPicture& picture, AvcSlice* out) {
  const h264::SliceHeader& h = slice.header;
  AvcSlice s;
  // 3.4: P = 0, B = 1, I = 2; SP decodes as P and SI as I.
  s.type = h.type == h264::kSliceB ? AvcSliceType::B : (h.type == h264::kSliceI || h.type == 4) ? AvcSliceType::I : AvcSliceType::P;
  s.first_mb_in_slice = static_cast<uint32_t>(h.first_mb);
  s.luma_log2_weight_denom = static_cast<uint32_t>(h.luma_log2_denom);
  s.chroma_log2_weight_denom = static_cast<uint32_t>(h.chroma_log2_denom);
  s.num_ref_idx_l0 = s.type != AvcSliceType::I ? static_cast<uint32_t>(h.num_ref_idx[0]) : 0u;
  s.num_ref_idx_l1 = s.type == AvcSliceType::B ? static_cast<uint32_t>(h.num_ref_idx[1]) : 0u;
  s.slice_alpha_c0_offset_div2 = h.alpha_off / 2;
  s.slice_beta_offset_div2 = h.beta_off / 2;
  s.slice_qp = static_cast<uint32_t>(h.slice_qp);
  s.cabac_init_idc = static_cast<uint32_t>(h.cabac_init_idc);
  s.disable_deblocking_filter_idc = static_cast<uint32_t>(h.disable_deblocking);
  s.direct_spatial_mv_pred = h.direct_spatial_mv_pred;
  s.weighted_pred_flag = pps.weighted_pred;
  s.weighted_bipred_idc = static_cast<uint32_t>(pps.weighted_bipred_idc);
  // The slice sits alone at the start of its page of the slice-data buffer (upload, page_each), header byte first. The first
  // macroblock's bit offset counts from there without the emulation-prevention bytes (3.4), rounded up to a byte with CABAC.
  if (slice.nal_size == 0 || slice.nal_size > 0x3FFFFFu || slice.header_bits > slice.nal_size * 8u) [[unlikely]] return false;
  s.data_size = static_cast<uint32_t>(slice.nal_size);
  s.data_offset = 0;
  uint64_t bits = slice.header_bits;
  if (picture.cabac) bits = (bits + 7u) & ~uint64_t{7};
  if ((bits >> 3) > 0xFFFFu) [[unlikely]] return false;
  s.first_mb_bit_offset = static_cast<uint32_t>(bits);

  if (s.type != AvcSliceType::I) {
    dpb_.build_ref_lists(h);
    const uint32_t lists = s.type == AvcSliceType::B ? 2u : 1u;
    for (uint32_t l = 0; l < lists; ++l) {
      const uint32_t wanted = l == 0 ? s.num_ref_idx_l0 : s.num_ref_idx_l1;
      const int built = dpb_.ref_count(static_cast<int>(l));
      const uint32_t count = static_cast<uint32_t>(built) < wanted ? static_cast<uint32_t>(built) : wanted;
      for (uint32_t k = 0; k < count && k < mfx::kRefListEntries; ++k) {
        const h264::PictureInfo* r = dpb_.ref(static_cast<int>(l), static_cast<int>(k));
        const int parity = dpb_.ref_parity(static_cast<int>(l), static_cast<int>(k));
        AvcRefEntry& e = s.ref_list[l][k];
        e.present = true;
        e.frame = parity == 0;
        e.bottom = parity == 2;
        if (r != nullptr && r->slot >= 0) {
          const uint64_t key = buffers_.surface_address(static_cast<uint32_t>(r->slot));
          if (key != 0) e.slot = stores_.slot_of(key);
          e.long_term = parity == 0 ? r->is_long : r->field_ref[parity - 1] == 2;
        }
      }
      // Explicit weights (weighted_pred_flag for P, weighted_bipred_idc 1 for B): the parser holds the defaults where none were sent.
      for (uint32_t k = 0; k < mfx::kRefListEntries && k < static_cast<uint32_t>(h264::kMaxRefs); ++k) {
        int16_t(&w)[6] = s.weights[l].entries[k];
        w[0] = static_cast<int16_t>(h.luma_weight[l][k]);
        w[1] = static_cast<int16_t>(h.luma_offset[l][k]);
        w[2] = static_cast<int16_t>(h.chroma_weight[l][k][0]);
        w[3] = static_cast<int16_t>(h.chroma_offset[l][k][0]);
        w[4] = static_cast<int16_t>(h.chroma_weight[l][k][1]);
        w[5] = static_cast<int16_t>(h.chroma_offset[l][k][1]);
      }
    }
  }
  *out = s;
  return true;
}

bool IntelGen6AvcDecoder::build_and_run(ConstByteView packet, ArrayView<const H264Slice> group, const h264::Sps& sps, const h264::Pps& pps,
                                        h264::PictureInfo& cur) {
  const h264::SliceHeader& first = group[0].header;
  AvcPicture picture;
  picture.width_mbs = mb_w_;
  picture.height_mbs = mb_h_;
  picture.structure = !first.field_pic ? AvcStructure::Frame : first.bottom_field ? AvcStructure::BottomField : AvcStructure::TopField;
  picture.scaling_matrices = sps.scaling_matrix_present || pps.scaling_matrix_present;
  picture.chroma_qp_index_offset = pps.chroma_qp_offset[0];
  picture.second_chroma_qp_index_offset = pps.chroma_qp_offset[1];
  picture.mbaff = sps.mbaff;
  picture.frame_mbs_only = sps.frame_mbs_only;
  picture.transform_8x8 = pps.transform_8x8;
  picture.direct_8x8_inference = sps.direct_8x8_inference;
  picture.constrained_intra_pred = pps.constrained_intra_pred;
  picture.reference = first.nal_ref_idc != 0;
  picture.cabac = pps.cabac;
  picture.chroma_format_idc = static_cast<uint32_t>(sps.chroma_format_idc);
  if (!avc_picture_valid(picture)) [[unlikely]] return false;

  // 3.3: the frame stores hold every surface marked for reference (the current one too while its second field is decoded: that field
  // may predict from the first).
  uint64_t keys[h264::kMaxPictures];
  uint32_t used = 0;
  for (const h264::PictureInfo& p : infos_) {
    if (!p.in_use || !p.is_ref || p.slot < 0) continue;
    if (&p == &cur && !dpb_.second_field()) continue;
    const uint64_t key = buffers_.surface_address(static_cast<uint32_t>(p.slot));
    if (key != 0) keys[used++] = key;
  }
  if (!stores_.update(ArrayView<const uint64_t>(keys, used))) [[unlikely]] return false;

  AvcDecodeJob job;
  job.picture = picture;
  if (!buffers_.target(static_cast<uint32_t>(cur.slot), &job.target)) [[unlikely]] return false;
  const uint64_t per_field = buffers_.sizes().direct_mv_per_field;
  for (uint32_t i = 0; i < mfx::kFrameStores; ++i) {
    const uint64_t key = stores_.key(i);
    job.target.references[i] = key;
    if (key == 0) continue;
    for (const h264::PictureInfo& p : infos_) {
      if (p.slot < 0 || buffers_.surface_address(static_cast<uint32_t>(p.slot)) != key) continue;
      const uint64_t mv = buffers_.direct_mv(static_cast<uint32_t>(p.slot));
      job.direct.mv_top[i] = mv;
      job.direct.mv_bottom[i] = mv + per_field;
      job.direct.poc_top[i] = p.top_poc;
      job.direct.poc_bottom[i] = p.bottom_poc;
      break;
    }
  }
  const uint64_t current_mv = buffers_.direct_mv(static_cast<uint32_t>(cur.slot));
  job.direct.current_mv_top = current_mv;
  job.direct.current_mv_bottom = current_mv + per_field;
  job.direct.current_poc_top = cur.top_poc;
  job.direct.current_poc_bottom = cur.bottom_poc;

  AvcScalingLists scaling;
  if (picture.scaling_matrices) {
    // The lists the picture is decoded with (the fall-back rules of 7.4.2.1.1 and 7.4.2.2 applied), in raster order as VA-API's
    // matrix buffer carries them (3.4: copied unchanged).
    const h264::ParameterSets* sets = parser_.parameter_sets();
    if (sets == nullptr) [[unlikely]] return false;
    sets->effective_scaling(sps, pps, scaling.list4x4, scaling.list8x8);
    job.scaling = &scaling;
  }

  avc_slices_.clear();
  pieces_.clear();
  for (const H264Slice& slice : group) {
    AvcSlice s;
    ConstByteView piece;
    if (!fill_slice(slice, pps, picture, &s) || !packet.try_subview(slice.nal_offset, slice.nal_size, &piece) || !avc_slices_.push_back(s) ||
        !pieces_.push_back(piece)) [[unlikely]] {
      return false;
    }
  }
  const uint64_t n = avc_slices_.count();
  if (n == 0 || n > (0xFFFFFFFFu - kAvcBatchFixed) / kAvcBatchPerSlice || !addresses_.resize(n) || !offsets_.resize(n)) [[unlikely]] return false;
  if (!buffers_.upload(pieces_.view(), true, addresses_.view(), offsets_.view())) [[unlikely]] return false;
  slice_buffers_.clear();
  ArrayView<const AvcSlice> all = avc_slices_.view();
  for (uint64_t i = 0; i < n; ++i) {
    AvcSliceBuffer b;
    b.address = addresses_[i];
    b.slices = all.subview(i, 1);
    if (!slice_buffers_.push_back(b)) [[unlikely]] return false;
  }
  job.buffers = slice_buffers_.view();

  const uint32_t room = kAvcBatchFixed + static_cast<uint32_t>(n) * kAvcBatchPerSlice;
  ArrayView<uint32_t> space = buffers_.batch(room);
  uint32_t dwords = 0;
  if (space.empty() || build_avc_decode_batch(job, space, &dwords) != MemStatus::Ok) [[unlikely]] return false;
  return buffers_.run(dwords) == MemStatus::Ok;
}

bool IntelGen6AvcDecoder::receive(VideoFrame* frame) {
  h264::PictureInfo* p = dpb_.take_output();
  if (p == nullptr) return false;
  if (!configured_ || p->slot < 0 || !i420_.allocate({width_, height_, PixelFormat::I420})) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  Gen6PlanarTarget t;
  for (uint32_t i = 0; i < 3; ++i) {
    t.plane[i] = i420_.plane(i);
    t.stride[i] = i420_.format().plane_stride(i);
  }
  t.width = width_;
  t.height = height_;
  t.crop_x = crop_x_;
  t.crop_y = crop_y_;
  t.grey_chroma = monochrome_;
  if (!buffers_.read_back(static_cast<uint32_t>(p->slot), t)) [[unlikely]] {
    ++stats_.errors;
    return false;
  }
  VideoFrame in = i420_.frame(p->pts, p->keyframe);
  in.limited_range = !full_range_;
  if (config_.output == PixelFormat::I420) {
    *frame = in;
  } else {
    if (!out_.allocate({width_, height_, config_.output}) || !convert_frame(in, out_)) [[unlikely]] {
      ++stats_.errors;
      return false;
    }
    *frame = out_.frame(p->pts, p->keyframe);
    frame->limited_range = in.limited_range && config_.output != PixelFormat::Bgra8888;
  }
  ++stats_.frames;
  return true;
}

void IntelGen6AvcDecoder::reset() {
  dpb_.reset();
  waiting_for_idr_ = true;
  parser_.reset();
}

VideoFormat IntelGen6AvcDecoder::output_format() const {
  VideoFormat f;
  if (configured_) {
    f.width = width_;
    f.height = height_;
    f.pixel_format = config_.output;
  }
  return f;
}

// ---------------------------------------------------------------- MPEG-2

IntelGen6Mpeg2Decoder::IntelGen6Mpeg2Decoder(allocators::IAllocator& allocator, IIntelGen6VideoEngine& engine, const DecoderConfig& config)
    : allocator_(allocator), engine_(engine), config_(config), buffers_(engine, allocator), cpu_(allocator), slices_(allocator),
      addresses_(allocator), offsets_(allocator), out_(allocator) {}

bool IntelGen6Mpeg2Decoder::prepare() {
  if (!config_.codec_config.empty()) [[unlikely]] return false;
  cpu_.set_offload(this);
  return true;
}

// Section 1 and 3.5: MPEG-2 (not MPEG-1, which the document does not give the engine), 4:2:0, at most 2048 x 2048.
bool IntelGen6Mpeg2Decoder::accepts(const mpeg2::SequenceHeader& seq) {
  engine_stream_ = buffers_.usable() && !seq.mpeg1 && seq.chroma_format == 1 && seq.mb_width >= 1 && seq.mb_height >= 1 &&
                   static_cast<uint32_t>(seq.mb_width) <= mfx::kMaxWidthMbs && static_cast<uint32_t>(seq.mb_height) <= mfx::kMaxHeightMbs;
  // The buffers of the sequence now, so that a sequence the engine has no memory for stays on the CPU decoder from its first picture
  // (once a sequence went to the engine, its references are there and the CPU decoder cannot take over).
  if (engine_stream_) {
    const uint32_t w = static_cast<uint32_t>(seq.mb_width), h = static_cast<uint32_t>(seq.mb_height);
    if (!buffers_.is_open() || buffers_.width_mbs() != w || buffers_.height_mbs() != h) engine_stream_ = buffers_.open(MfxCodec::Mpeg2, w, h);
  }
  return engine_stream_;
}

bool IntelGen6Mpeg2Decoder::decode_picture(const mpeg2::OffloadPicture& picture) {
  if (run_picture(picture)) {
    ++decoded_;
    return true;
  }
  ++failed_;
  if (picture.slot >= 0) buffers_.grey(static_cast<uint32_t>(picture.slot));   // the reference the next pictures read
  return false;
}

bool IntelGen6Mpeg2Decoder::run_picture(const mpeg2::OffloadPicture& picture) {
  if (picture.seq == nullptr || picture.pic == nullptr || picture.slot < 0 || !buffers_.usable()) [[unlikely]] return false;
  const mpeg2::SequenceHeader& seq = *picture.seq;
  const mpeg2::PictureHeader& pic = *picture.pic;
  const uint32_t w = static_cast<uint32_t>(seq.mb_width), h = static_cast<uint32_t>(seq.mb_height);
  if (!buffers_.is_open() || buffers_.width_mbs() != w || buffers_.height_mbs() != h) {
    if (!buffers_.open(MfxCodec::Mpeg2, w, h)) [[unlikely]] return false;
  }
  const uint32_t slot = static_cast<uint32_t>(picture.slot);
  Mpeg2DecodeJob job;
  if (!buffers_.target(slot, &job.target)) [[unlikely]] return false;

  // The reference pictures: entries 0 and 1 for frame (and top-field) prediction, 2 and 3 for the bottom field when the picture may
  // predict by field; an absent entry repeats the first of its pair. A P field that is the second of its frame may predict from the
  // first field, which is in its own surface.
  uint64_t forward = 0, backward = 0;
  if (picture.forward_slot >= 0) forward = buffers_.surface_address(static_cast<uint32_t>(picture.forward_slot));
  if (picture.backward_slot >= 0) backward = buffers_.surface_address(static_cast<uint32_t>(picture.backward_slot));
  if ((picture.forward_slot >= 0 && forward == 0) || (picture.backward_slot >= 0 && backward == 0)) [[unlikely]] return false;
  const bool field = pic.structure != mpeg2::kFramePicture;
  const bool second_field = picture.second_field && field;
  const uint64_t current = job.target.surface.address;
  uint64_t refs[4] = {0, 0, 0, 0};
  auto fill = [&](uint32_t base, bool for_bottom) {
    uint32_t n = 0;
    if (pic.type == mpeg2::kPictureP) {
      if (second_field && (pic.structure == mpeg2::kBottomField) == for_bottom) refs[base + n++] = current;
      if (forward != 0) refs[base + n++] = forward;
    } else if (pic.type == mpeg2::kPictureB) {
      if (forward != 0) refs[base + n++] = forward;
      if (backward != 0) refs[base + n++] = backward;
    }
    for (; n < 2; ++n) refs[base + n] = refs[base];
  };
  fill(0, true);
  if (!pic.frame_pred_frame_dct) fill(2, false);
  for (uint32_t i = 0; i < 4; ++i) job.target.references[i] = refs[i];

  Mpeg2Picture& p = job.picture;
  p.width_mbs = w;
  p.height_mbs = h;
  p.picture_coding_type = static_cast<uint32_t>(pic.type);
  for (uint32_t d = 0; d < 2; ++d)
    for (uint32_t c = 0; c < 2; ++c) p.f_code[d][c] = static_cast<uint32_t>(pic.f_code[d][c]);
  p.intra_dc_precision = static_cast<uint32_t>(pic.intra_dc_precision);
  p.picture_structure = static_cast<uint32_t>(pic.structure);
  p.top_field_first = pic.top_field_first;
  p.first_field = !second_field;
  p.frame_pred_frame_dct = pic.frame_pred_frame_dct;
  p.concealment_motion_vectors = pic.concealment_motion_vectors;
  p.q_scale_type = pic.q_scale_type;
  p.intra_vlc_format = pic.intra_vlc_format;
  p.alternate_scan = pic.alternate_scan;

  // The matrices in force (loaded or the defaults), in the zig-zag order MFX_MPEG2_QM_STATE takes them in (it writes raster order).
  uint8_t intra[64], non_intra[64];
  for (uint32_t i = 0; i < 64; ++i) {
    intra[i] = picture.intra_matrix[kMpeg2ZigZag[i]];
    non_intra[i] = picture.non_intra_matrix[kMpeg2ZigZag[i]];
  }
  job.intra_matrix = &intra;
  job.non_intra_matrix = &non_intra;

  const uint64_t n = picture.slices.size();
  if (n == 0 || n > kMaxSlices || picture.slice_info.size() != n || !addresses_.resize(n) || !offsets_.resize(n)) [[unlikely]] return false;
  if (!buffers_.upload(picture.slices, false, addresses_.view(), offsets_.view())) [[unlikely]] return false;
  slices_.clear();
  for (uint64_t k = 0; k < n; ++k) {
    const mpeg2::SliceInfo& info = picture.slice_info[k];
    if (info.mb_row < 0 || info.mb_col < 0 || info.quantiser_scale_code <= 0 || picture.slices[k].size() > 0xFFFFFFFFull) [[unlikely]] return false;
    Mpeg2Slice s;
    s.data_offset = offsets_[k];
    s.data_size = static_cast<uint32_t>(picture.slices[k].size());
    s.mb_bit_offset = info.mb_bit_offset;
    s.vertical_position = static_cast<uint32_t>(info.mb_row);
    s.horizontal_position = static_cast<uint32_t>(info.mb_col);
    s.quantiser_scale_code = static_cast<uint32_t>(info.quantiser_scale_code);
    if (!slices_.push_back(s)) [[unlikely]] return false;
  }
  Mpeg2SliceBuffer buffer;
  buffer.address = addresses_[0];
  buffer.slices = slices_.view();
  job.buffers = ArrayView<const Mpeg2SliceBuffer>(&buffer, 1);

  ArrayView<uint32_t> space = buffers_.batch(kMpeg2BatchFixed + static_cast<uint32_t>(n) * kMpeg2BatchPerSlice);
  uint32_t dwords = 0;
  if (space.empty() || build_mpeg2_decode_batch(job, space, &dwords) != MemStatus::Ok || buffers_.run(dwords) != MemStatus::Ok) [[unlikely]] {
    return false;
  }
  // The picture into the CPU decoder's frame (its planes cover whole macroblocks; a field writes its own rows).
  Gen6PlanarTarget t;
  for (uint32_t i = 0; i < 3; ++i) {
    if (picture.stride[i] <= 0) [[unlikely]] return false;
    t.plane[i] = picture.plane[i];
    t.stride[i] = static_cast<uint32_t>(picture.stride[i]);
  }
  t.width = w * 16u;
  t.height = h * 16u;
  t.first_row = field && pic.structure == mpeg2::kBottomField ? 1u : 0u;
  t.row_step = field ? 2u : 1u;
  return buffers_.read_back(slot, t);
}

SubmitResult IntelGen6Mpeg2Decoder::submit(const VideoPacket& packet) {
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

bool IntelGen6Mpeg2Decoder::receive(VideoFrame* frame) {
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

VideoFormat IntelGen6Mpeg2Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics IntelGen6Mpeg2Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_;
  return s;
}

}  // namespace hardware::intel_gen6
