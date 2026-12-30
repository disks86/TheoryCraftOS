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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVp9.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"

namespace hardware::nv_tegra {

namespace {

namespace M = nvdec_method;
namespace F = nvdec_field;
namespace L = nvdec_layout::nvdec_vp9_pic_s;
namespace V1 = nvdec_layout::nvdec_vp9_pic_v1_s;

constexpr uint32_t kMaxSize = kNvdecMaxMbWidth * 16;   // 4096: the frame and its references
constexpr uint64_t kTileBytes = uint64_t{kNvVp9MaxTiles} * 8;

void put_le32(ByteView bytes, uint64_t index, uint32_t value) {
  const ByteView at = bytes.subview(index * 4, 4);
  for (uint32_t i = 0; i < 4; ++i) at[i] = static_cast<uint8_t>(value >> (8 * i));
}

// Two 16-bit values (a luma and a chroma stride) into a field of two unsigned shorts.
bool put_pair(ByteView s, const NvTegraVideoField& field, uint32_t first, uint32_t second) {
  if (first > 0xFFFF || second > 0xFFFF) [[unlikely]] return false;
  const uint8_t bytes[4] = {static_cast<uint8_t>(first), static_cast<uint8_t>(first >> 8), static_cast<uint8_t>(second), static_cast<uint8_t>(second >> 8)};
  return video_put_bytes(s, field, ConstByteView(bytes, 4));
}

// A signed value into a char field (two's complement).
bool put_signed8(ByteView s, const NvTegraVideoField& field, int value) {
  if (value < -128 || value > 127) [[unlikely]] return false;
  return video_put(s, field, static_cast<uint8_t>(static_cast<int8_t>(value)));
}

Optional<NvTegraNvdecSurface> vp9_surface(uint32_t width, uint32_t height) {
  if (width == 0 || height == 0 || width > kMaxSize || height > kMaxSize) [[unlikely]] return {};
  // Rows and columns rounded to whole superblocks (64 x 64): what the engine writes of a frame.
  return nvdec_surface((width + 63) / 64 * 4, (height + 63) / 64 * 4);
}

}  // namespace

NvTegraVp9BufferSizes nvdec_vp9_buffer_sizes(uint32_t width, uint32_t height) {
  const uint64_t sb_cols = (uint64_t{width} + 63) / 64, sb_rows = (uint64_t{height} + 63) / 64;
  const uint64_t blocks = sb_cols * 8 * sb_rows * 8;
  NvTegraVp9BufferSizes s;
  s.segment_map = (blocks + kNvdecAlignment - 1) / kNvdecAlignment * kNvdecAlignment;
  s.motion = blocks * 16;
  s.filter_above = sb_cols * 16 * 1024;
  s.filter = s.filter_above * 2;
  return s;
}

bool nvdec_vp9_picture_setup(const NvTegraVp9Picture& p, ByteView out) {
  if (out.size() < L::kSize || p.frame == nullptr) [[unlikely]] return false;
  const ByteView s = out.first(L::kSize);
  s.fill(0);   // clear content (no encryption), no histogram, pitch linear output, no header for the engine to skip, no BSD control
  const vp9::OffloadFrame& o = *p.frame;
  const auto u = [](int v) { return static_cast<uint32_t>(v); };
  const auto b = [](bool v) { return static_cast<uint32_t>(v); };
  bool ok = true;
  ok &= video_put(s, L::stream_len, p.stream_bytes);
  const NvTegraVideoField* const ref_width[3] = {&L::ref0_width, &L::ref1_width, &L::ref2_width};
  const NvTegraVideoField* const ref_height[3] = {&L::ref0_height, &L::ref1_height, &L::ref2_height};
  const NvTegraVideoField* const ref_stride[3] = {&L::ref0_stride, &L::ref1_stride, &L::ref2_stride};
  for (uint32_t i = 0; i < 3; ++i) {
    ok &= video_put(s, *ref_width[i], p.ref[i].width);
    ok &= video_put(s, *ref_height[i], p.ref[i].height);
    ok &= put_pair(s, *ref_stride[i], p.ref[i].layout.pitch, p.ref[i].layout.pitch);
  }
  ok &= video_put(s, L::width, p.current.width);
  ok &= video_put(s, L::height, p.current.height);
  ok &= put_pair(s, L::framestride, p.current.layout.pitch, p.current.layout.pitch);
  ok &= video_put(s, L::keyFrame, b(o.info.key_frame));
  ok &= video_put(s, L::prevIsKeyFrame, b(p.prev_key));
  ok &= video_put(s, L::resolutionChange, b(p.resolution_change));
  ok &= video_put(s, L::errorResilient, b(o.error_resilient));
  ok &= video_put(s, L::prevShowFrame, b(p.prev_show));
  ok &= video_put(s, L::intraOnly, b(!o.info.key_frame && o.info.intra_only));
  const uint8_t sign_bias[4] = {0, static_cast<uint8_t>(o.sign_bias[0] != 0), static_cast<uint8_t>(o.sign_bias[1] != 0),
                                static_cast<uint8_t>(o.sign_bias[2] != 0)};
  ok &= video_put_bytes(s, L::refFrameSignBias, ConstByteView(sign_bias, 4));
  ok &= video_put(s, L::loopFilterLevel, u(o.filter_level));
  ok &= video_put(s, L::loopFilterSharpness, u(o.sharpness_level));
  const bool lossless = o.base_qindex == 0 && o.y_dc_delta_q == 0 && o.uv_dc_delta_q == 0 && o.uv_ac_delta_q == 0;
  ok &= video_put(s, L::qpYAc, u(o.base_qindex));
  ok &= put_signed8(s, L::qpYDc, o.y_dc_delta_q);
  ok &= put_signed8(s, L::qpChAc, o.uv_ac_delta_q);
  ok &= put_signed8(s, L::qpChDc, o.uv_dc_delta_q);
  ok &= video_put(s, L::lossless, b(lossless));
  ok &= video_put(s, L::transform_mode, u(p.compressed.tx_mode));
  ok &= video_put(s, L::allow_high_precision_mv, b(o.hp_mv));
  ok &= video_put(s, L::mcomp_filter_type, u(o.interp_filter));
  ok &= video_put(s, L::comp_pred_mode, u(p.compressed.reference_mode));
  ok &= video_put(s, L::comp_fixed_ref, u(p.compressed.comp_fixed_ref));
  const uint8_t var_ref[2] = {static_cast<uint8_t>(p.compressed.comp_var_ref[0]), static_cast<uint8_t>(p.compressed.comp_var_ref[1])};
  ok &= video_put_bytes(s, L::comp_var_ref, ConstByteView(var_ref, 2));
  ok &= video_put(s, L::log2_tile_columns, u(o.log2_tile_cols));
  ok &= video_put(s, L::log2_tile_rows, u(o.log2_tile_rows));
  const vp9::Segmentation& seg = o.seg;
  ok &= video_put(s, L::segmentEnabled, b(seg.enabled));
  if (seg.enabled) {
    ok &= video_put(s, L::segmentMapUpdate, b(seg.update_map));
    ok &= video_put(s, L::segmentMapTemporalUpdate, b(seg.temporal_update));
    ok &= video_put(s, L::segmentFeatureMode, b(seg.abs_delta));
    uint8_t enable[vp9::MAX_SEGMENTS * vp9::SEG_LVL_MAX];
    uint8_t data[vp9::MAX_SEGMENTS * vp9::SEG_LVL_MAX * 2];
    for (uint32_t i = 0; i < vp9::MAX_SEGMENTS; ++i)
      for (uint32_t f = 0; f < vp9::SEG_LVL_MAX; ++f) {
        const uint32_t at = i * vp9::SEG_LVL_MAX + f;
        enable[at] = static_cast<uint8_t>((seg.feature_mask[i] >> f) & 1);
        const uint16_t v = static_cast<uint16_t>(seg.feature_data[i][f]);
        data[2 * at] = static_cast<uint8_t>(v);
        data[2 * at + 1] = static_cast<uint8_t>(v >> 8);
      }
    ok &= video_put_bytes(s, L::segmentFeatureEnable, ConstByteView(enable, sizeof(enable)));
    ok &= video_put_bytes(s, L::segmentFeatureData, ConstByteView(data, sizeof(data)));
  }
  ok &= video_put(s, L::modeRefLfEnabled, b(o.mode_ref_delta_enabled));
  const uint8_t ref_deltas[4] = {static_cast<uint8_t>(p.deltas.ref[0]), static_cast<uint8_t>(p.deltas.ref[1]), static_cast<uint8_t>(p.deltas.ref[2]),
                                 static_cast<uint8_t>(p.deltas.ref[3])};
  const uint8_t mode_deltas[2] = {static_cast<uint8_t>(p.deltas.mode[0]), static_cast<uint8_t>(p.deltas.mode[1])};
  ok &= video_put_bytes(s, L::mbRefLfDelta, ConstByteView(ref_deltas, 4));
  ok &= video_put_bytes(s, L::mbModeLfDelta, ConstByteView(mode_deltas, 2));
  ByteView v1;
  ok &= s.try_subview(L::v1.offset, V1::kSize, &v1);
  if (ok) {
    ok &= video_put(v1, V1::Vp9FltAboveOffset, p.filter_above_offset);
    ok &= video_put(v1, V1::bit_depth, 8);
  }
  return ok;
}

// --- the decoder

NvTegraVp9Decoder::NvTegraVp9Decoder(allocators::IAllocator& allocator, SharedPointer<NvTegraNvdecLink> link, const DecoderConfig& config)
    : config_(config), cpu_(allocator), session_(util::move(link)), out_(allocator) {}

bool NvTegraVp9Decoder::prepare() {
  if (config_.codec != VideoCodec::Vp9) [[unlikely]] {
    error_ = NvTegraNvdecSession::Error::Closed;
    return false;
  }
  error_ = session_.open();
  if (error_ != NvTegraNvdecSession::Error::None) [[unlikely]] return false;
  cpu_.set_offload(this);
  prepared_ = true;
  return true;
}

void NvTegraVp9Decoder::forget_stream() {
  for (int& s : ref_surface_) s = -1;
  for (vp9::FrameContext& c : contexts_) c.initialized = false;
  deltas_.reset();
}

void NvTegraVp9Decoder::reset() {
  cpu_.reset();
  forget_stream();
  have_last_ = false;   // (after a seek there is no frame before)
}

bool NvTegraVp9Decoder::accepts(const vp9::FrameHeaderInfo& info, int ss_x, int ss_y) {
  // A key frame (or the intra-only frame that starts a stream) needs no reference or context from before; the frame before it is still the frame
  // before (the engine's prevIsKeyFrame and prevShowFrame).
  forget_stream();
  const bool fits = info.profile == 0 && info.bit_depth == 8 && ss_x == 1 && ss_y == 1 &&
                    vp9_surface(static_cast<uint32_t>(info.width), static_cast<uint32_t>(info.height)).has_value();
  if (prepared_ && fits) return true;
  have_last_ = false;   // (the CPU decodes the stream: no frame before for the engine)
  ++engine_stats_.cpu_sequences;
  return false;
}

bool NvTegraVp9Decoder::buffer(NvTegraBuffer*& buffer, uint32_t index, uint64_t bytes) {
  buffer = session_.buffer(index, bytes);
  return buffer != nullptr;
}

int NvTegraVp9Decoder::pick_surface(const NvTegraNvdecSurface& layout) {
  for (uint32_t i = 0; i < kSurfaces; ++i) {
    bool held = false;
    for (int s : ref_surface_) held |= s == static_cast<int>(i);
    if (held) continue;
    if (surfaces_[i] == nullptr || !(surface_info_[i].layout == layout)) {
      surface_info_[i] = NvTegraVp9SurfaceInfo();
      if (!buffer(surfaces_[i], i, layout.bytes)) [[unlikely]] return -1;
      surface_info_[i].layout = layout;
    }
    return static_cast<int>(i);
  }
  return -1;   // (cannot happen: eight slots hold at most eight surfaces)
}

void NvTegraVp9Decoder::read_back(const vp9::OffloadFrame& o, const NvTegraBuffer& surface, const NvTegraNvdecSurface& layout) {
  const ConstByteView source = surface.view();
  const uint64_t luma_width = static_cast<uint64_t>(o.plane_width[0] > 0 ? o.plane_width[0] : 0);
  for (int y = 0; y < o.plane_height[0]; ++y) {
    ConstByteView from;
    ArrayView<uint16_t> to;
    if (!source.try_subview(static_cast<uint64_t>(y) * layout.pitch, luma_width, &from) ||
        !o.plane[0].try_subview(static_cast<uint64_t>(y) * o.stride[0], luma_width, &to)) [[unlikely]] {
      return;
    }
    for (uint64_t x = 0; x < luma_width; ++x) to[x] = from[x];
  }
  const uint64_t chroma_width = static_cast<uint64_t>(o.plane_width[1] > 0 ? o.plane_width[1] : 0);
  for (int y = 0; y < o.plane_height[1]; ++y) {
    ConstByteView from;
    ArrayView<uint16_t> u, v;
    if (!source.try_subview(layout.chroma_offset + static_cast<uint64_t>(y) * layout.pitch, chroma_width * 2, &from) ||
        !o.plane[1].try_subview(static_cast<uint64_t>(y) * o.stride[1], chroma_width, &u) ||
        !o.plane[2].try_subview(static_cast<uint64_t>(y) * o.stride[2], chroma_width, &v)) [[unlikely]] {
      return;
    }
    for (uint64_t x = 0; x < chroma_width; ++x) {
      u[x] = from[2 * x];
      v[x] = from[2 * x + 1];
    }
  }
}

void NvTegraVp9Decoder::finish_frame(const vp9::OffloadFrame& o, int surface) {
  for (uint32_t i = 0; i < vp9::REF_FRAMES; ++i) {
    if ((o.refresh_frame_flags >> i) & 1) ref_surface_[i] = surface;
  }
  if (o.seg.enabled) segment_write_ ^= 1;
  motion_write_ ^= 1;
  have_last_ = true;
  last_key_ = o.info.key_frame;
  last_show_ = o.info.show_frame;
  last_width_ = static_cast<uint32_t>(o.info.width);
  last_height_ = static_cast<uint32_t>(o.info.height);
}

bool NvTegraVp9Decoder::decode_frame(const vp9::OffloadFrame& o) {
  NvTegraNvdecSession::Use use(session_);
  NvTegraVp9Header h;
  const bool intra = o.info.key_frame || o.info.intra_only;
  // The header must say what the CPU decoder read of it (anything else is a frame this class does not understand).
  const bool header_ok = use.ok() && nv_vp9_parse_header(o.data, &h) && !h.show_existing_frame && h.intra == intra &&
                         h.error_resilient == o.error_resilient && h.filter_level == o.filter_level && h.sharpness_level == o.sharpness_level &&
                         h.mode_ref_delta_enabled == o.mode_ref_delta_enabled && h.mode_ref_delta_update == o.mode_ref_delta_update &&
                         o.frame_context_idx >= 0 && o.frame_context_idx < vp9::FRAME_CONTEXTS;
  if (!header_ok) [[unlikely]] {
    ++engine_stats_.failed;
    finish_frame(o, -1);
    return false;
  }
  // VP9 8.4.1 (setup_past_independence): an intra or error-resilient frame starts from the defaults; which saved contexts it resets depends on the frame
  // type and reset_frame_context, the context index as coded (the frame itself then uses context 0).
  if (intra || o.error_resilient) {
    vp9::FrameContext defaults;
    nv_vp9_default_context(&defaults);
    if (o.info.key_frame || o.error_resilient || h.reset_frame_context == 3) {
      for (vp9::FrameContext& c : contexts_) c = defaults;
    } else if (h.reset_frame_context == 2) {
      contexts_[h.frame_context_idx] = defaults;
    }
    deltas_.reset();
    for (NvTegraBuffer* map : segment_) {
      if (map != nullptr) map->view().fill(0);
    }
  }
  deltas_.apply(h);
  if (!run_frame(o)) [[unlikely]] {
    ++engine_stats_.failed;
    finish_frame(o, -1);
    return false;
  }
  return true;
}

bool NvTegraVp9Decoder::run_frame(const vp9::OffloadFrame& o) {
  const uint32_t idx = static_cast<uint32_t>(o.frame_context_idx);
  if (!contexts_[idx].initialized) [[unlikely]] return false;   // no key frame set the probabilities up
  const uint32_t width = static_cast<uint32_t>(o.info.width), height = static_cast<uint32_t>(o.info.height);
  const Optional<NvTegraNvdecSurface> layout = vp9_surface(width, height);
  if (!layout) [[unlikely]] return false;
  // The compressed header, then the tiles behind it.
  const uint64_t headers = uint64_t{o.uncompressed_header_bytes} + o.compressed_header_bytes;
  ConstByteView compressed;
  if (headers >= o.data.size() || !o.data.try_subview(o.uncompressed_header_bytes, o.compressed_header_bytes, &compressed)) [[unlikely]] return false;
  const ConstByteView tile_data = o.data.subview(headers, o.data.size() - headers);
  if (tile_data.size() > 0xFFFFFFFFull - kNvdecAlignment) [[unlikely]] return false;   // (the stream length is 32-bit)
  fc_ = contexts_[idx];
  NvTegraVp9Compressed comp;
  if (!nv_vp9_read_compressed_header(compressed, o, &fc_, &comp)) [[unlikely]] return false;
  uint32_t tile_count = 0;
  if (!nv_vp9_tiles(tile_data, o.log2_tile_cols, o.log2_tile_rows, ArrayView<NvTegraVp9Tile>(tiles_found_, kNvVp9MaxTiles), &tile_count)) [[unlikely]] {
    return false;
  }

  // The surfaces: the frame's, and the references by VP9_FRAME_SFC_ID.
  const int current = pick_surface(*layout);
  if (current < 0) [[unlikely]] return false;
  NvTegraBuffer* target = surfaces_[current];
  surface_info_[current].width = width;
  surface_info_[current].height = height;
  NvTegraBuffer* refs[3] = {target, target, target};
  NvTegraVp9SurfaceInfo ref_info[3] = {surface_info_[current], surface_info_[current], surface_info_[current]};
  if (!o.info.key_frame && !o.info.intra_only) {
    for (uint32_t i = 0; i < 3; ++i) {
      const int slot = o.ref_slot[i];
      const int s = slot >= 0 && slot < vp9::REF_FRAMES ? ref_surface_[slot] : -1;
      if (s < 0) {
        ++engine_stats_.missing_references;   // (decoded on the CPU, or a job that failed): the frame predicts from itself
        continue;
      }
      refs[i] = surfaces_[s];
      ref_info[i] = surface_info_[s];
    }
  }

  // The buffers.
  const NvTegraVp9BufferSizes sizes = nvdec_vp9_buffer_sizes(width, height);
  namespace P = nvdec_layout::nvdec_vp9EntropyProbs_t;
  namespace C = nvdec_layout::nvdec_vp9EntropyCounts_t;
  if (!buffer(probabilities_, kBufferProbabilities, P::kSize) || !buffer(counts_, kBufferCounts, C::kSize) || !buffer(tiles_, kBufferTiles, kTileBytes) ||
      !buffer(segment_[0], kBufferSegment, sizes.segment_map) || !buffer(segment_[1], kBufferSegment + 1, sizes.segment_map) ||
      !buffer(motion_[0], kBufferMotion, sizes.motion) || !buffer(motion_[1], kBufferMotion + 1, sizes.motion) || !buffer(filter_, kBufferFilter, sizes.filter)) [[unlikely]] {
    buffer_width_ = buffer_height_ = 0;
    return false;
  }
  if (width != buffer_width_ || height != buffer_height_) {
    // A new size: the maps and motion vectors of the old one mean nothing.
    for (NvTegraBuffer* map : segment_) map->view().fill(0);
    for (NvTegraBuffer* mv : motion_) mv->view().fill(0);
    filter_->view().fill(0);
    buffer_width_ = width;
    buffer_height_ = height;
  }
  if (!nv_vp9_write_probabilities(fc_, o.seg, probabilities_->view())) [[unlikely]] return false;
  counts_->view().fill(0);
  const ByteView tile_table = tiles_->view();
  tile_table.fill(0);
  for (uint32_t t = 0; t < tile_count; ++t) {
    put_le32(tile_table, uint64_t{t} * 2, tiles_found_[t].offset);
    put_le32(tile_table, uint64_t{t} * 2 + 1, tiles_found_[t].bytes);
  }
  if (session_.reserve(tile_data.size(), 2) != NvTegraNvdecSession::Error::None) [[unlikely]] return false;
  if (!session_.slice_data().subview(0, tile_data.size()).copy_from(tile_data)) [[unlikely]] return false;
  put_le32(session_.slice_offsets(), 0, 0);
  put_le32(session_.slice_offsets(), 1, static_cast<uint32_t>(tile_data.size()));

  NvTegraVp9Picture p;
  p.frame = &o;
  p.compressed = comp;
  p.deltas = deltas_;
  p.prev_key = have_last_ && last_key_;
  p.prev_show = have_last_ && last_show_;
  p.resolution_change = have_last_ && (width != last_width_ || height != last_height_);
  p.current = surface_info_[current];
  for (uint32_t i = 0; i < 3; ++i) p.ref[i] = ref_info[i];
  p.stream_bytes = static_cast<uint32_t>(tile_data.size());
  p.filter_above_offset = static_cast<uint32_t>(sizes.filter_above);
  if (!nvdec_vp9_picture_setup(p, session_.picture_setup())) [[unlikely]] return false;

  NvTegraBuffer* const segment_read = segment_[segment_write_ ^ 1];
  NvTegraBuffer* const segment_write = segment_[segment_write_];
  NvTegraBuffer* const motion_read = motion_[motion_write_ ^ 1];
  NvTegraBuffer* const motion_write = motion_[motion_write_];
  const auto at = [this](const NvTegraBuffer* b) { return nvdec_address(session_.address(*b)); };
  const Optional<uint32_t> setup = at(session_.setup_buffer()), slices = at(session_.slice_buffer()), offsets = at(session_.offset_buffer());
  const Optional<uint32_t> probs = at(probabilities_), counts = at(counts_), tile_sizes = at(tiles_), filter = at(filter_);
  const Optional<uint32_t> seg_read = at(segment_read), seg_write = at(segment_write), mv_read = at(motion_read), mv_write = at(motion_write);
  NvTegraBuffer* const surfaces[4] = {refs[0], refs[1], refs[2], target};
  Optional<uint32_t> luma[4], chroma[4];
  bool addressed = setup && slices && offsets && probs && counts && tile_sizes && filter && seg_read && seg_write && mv_read && mv_write;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint64_t base = session_.address(*surfaces[i]);
    const NvTegraNvdecSurface& l = i == 3 ? p.current.layout : ref_info[i].layout;
    luma[i] = nvdec_address(base);
    chroma[i] = nvdec_address(base + l.chroma_offset);
    addressed &= luma[i].has_value() && chroma[i].has_value();
  }
  if (!addressed) [[unlikely]] return false;
  const NvTegraNvdecMethod methods[] = {
      {M::kSetApplicationId, F::kSetApplicationIdIdVp9},
      {M::kSetControlParams, nvdec_control_params(F::kSetControlParamsCodecTypeVp9)},
      {M::kSetDrvPicSetupOffset, *setup},
      {M::kSetInBufBaseOffset, *slices},
      {M::kSetSliceOffsetsBufOffset, *offsets},
      {M::kSetPictureLumaOffset0, *luma[0]},
      {M::kSetPictureChromaOffset0, *chroma[0]},
      {M::kSetPictureLumaOffset1, *luma[1]},
      {M::kSetPictureChromaOffset1, *chroma[1]},
      {M::kSetPictureLumaOffset2, *luma[2]},
      {M::kSetPictureChromaOffset2, *chroma[2]},
      {M::kSetPictureLumaOffset3, *luma[3]},
      {M::kSetPictureChromaOffset3, *chroma[3]},
      {M::kVp9SetProbTabBufOffset, *probs},
      {M::kVp9SetCtxCounterBufOffset, *counts},
      {M::kVp9SetSegmentReadBufOffset, *seg_read},
      {M::kVp9SetSegmentWriteBufOffset, *seg_write},
      {M::kVp9SetTileSizeBufOffset, *tile_sizes},
      {M::kVp9SetColMvwriteBufOffset, *mv_write},
      {M::kVp9SetColMvreadBufOffset, *mv_read},
      {M::kVp9SetFilterBufferOffset, *filter},
      {M::kSetPictureIndex, picture_index_++},
  };
  probabilities_->clean();
  tiles_->clean();
  segment_read->clean();
  motion_read->clean();
  NvTegraBuffer* const written[] = {target, counts_, segment_write, motion_write, filter_};
  NvTegraNvdecStatus status;
  if (session_.run(ArrayView<const NvTegraNvdecMethod>(methods, sizeof(methods) / sizeof(methods[0])),
                   ArrayView<NvTegraBuffer* const>(written, sizeof(written) / sizeof(written[0])), &status) != NvTegraNvdecSession::Error::None) [[unlikely]] {
    // No counts: the context is saved as the frame's header left it.
    if (o.refresh_frame_context) contexts_[idx] = fc_;
    return false;
  }
  last_status_ = status;
  if (!status.clean()) [[unlikely]] ++engine_stats_.damaged;
  // The backward adaptation (from the saved context, not the forward-updated one) and the context the frame saves.
  if (!o.error_resilient && !o.frame_parallel) {
    if (!nv_vp9_read_counts(counts_->view(), &frame_counts_)) [[unlikely]] return false;
    nv_vp9_adapt(contexts_[idx], frame_counts_, o, comp.tx_mode, have_last_ && last_key_, &fc_);
  }
  if (o.refresh_frame_context) contexts_[idx] = fc_;
  read_back(o, *target, p.current.layout);
  finish_frame(o, current);
  ++engine_stats_.pictures;
  return true;
}

SubmitResult NvTegraVp9Decoder::submit(const VideoPacket& packet) {
  if (!prepared_ || !session_.is_open()) [[unlikely]] {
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

bool NvTegraVp9Decoder::receive(VideoFrame* frame) {
  if (!prepared_ || !session_.is_open()) [[unlikely]] return false;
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

VideoFormat NvTegraVp9Decoder::output_format() const {
  VideoFormat f = cpu_.output_format();
  f.pixel_format = config_.output;
  return f;
}

VideoCodecStatistics NvTegraVp9Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += engine_stats_.failed + engine_stats_.damaged;
  return s;
}

}  // namespace hardware::nv_tegra
