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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dControlLists.hpp"

namespace hardware::vc6_v3d {

namespace {

using cl::FieldValue;

constexpr uint32_t kMaxFramebuffer42 = 4096, kMaxFramebuffer71 = 7680;   // section 1 capability table
constexpr uint32_t kMaxLayers = 256;                                     // Number of Layers: 8 bits, minus one
constexpr uint32_t kTileListBytesPerTile = 128;                          // 11.4 step 6.1: one layer's lists
constexpr uint32_t kInitialBlockSize128 = 1, kBlockSize64 = 0;           // 11.3 step 2, 11.4 step 5
constexpr uint32_t kListTriangles = 2;                                   // Prim List Format: List Triangles
constexpr uint32_t kMaxTfSpecs = 31;                                     // the 5-bit spec count
constexpr uint32_t kGfxh1559Value = 8;
constexpr uint32_t kHundredthBits = 0x3C23D70Au;                         // 0.01f
constexpr int64_t kCoarseUnit256 = 64 * 256;                             // Viewport Offset coarse: 64 pixels, in 1/256 pixel
constexpr int64_t kFineLimit256 = int64_t(1) << 22;                      // u14.8: 22 bits

bool version_ok(uint32_t version) { return cl::version_mask(version) != 0; }

// Per-draw state of 11.3 step 6 that state() accepts, with the field whose value keys the cache (as a mask of what the packet writes).
enum class Key : uint8_t { None, StencilFaces, RenderTargetMask, BufferNumber };
struct StateLayout {
  uint16_t layout;
  Key key;
};
constexpr StateLayout kStateLayouts[] = {
    {cl::kCfgBitsV42, Key::None},          {cl::kCfgBitsV71, Key::None},
    {cl::kClipWindow, Key::None},          {cl::kClipperXyScalingV42, Key::None},
    {cl::kClipperXyScalingV71, Key::None}, {cl::kClipperZScaleAndOffset, Key::None},
    {cl::kClipperZScaleAndOffsetNoGuardbandV71, Key::None},
    {cl::kClipperZMinMaxClippingPlanes, Key::None},
    {cl::kViewportOffset, Key::None},      {cl::kPointSize, Key::None},
    {cl::kLineWidth, Key::None},           {cl::kDepthOffset, Key::None},
    {cl::kStencilCfg, Key::StencilFaces},  {cl::kBlendEnables, Key::None},
    {cl::kBlendCfgV42, Key::RenderTargetMask}, {cl::kBlendCfgV71, Key::RenderTargetMask},
    {cl::kBlendConstantColor, Key::None},  {cl::kColorWriteMasks, Key::None},
    {cl::kSampleState, Key::None},         {cl::kOcclusionQueryCounter, Key::None},
    {cl::kTransformFeedbackBuffer, Key::BufferNumber},
    {cl::kDepthBoundsTestLimitsV71, Key::None},
    // Emitted by draw(), cached the same way.
    {cl::kVcmCacheSize, Key::None},        {cl::kBaseVertexBaseInstance, Key::None},
    {cl::kIndexBufferSetup, Key::None},
};

const StateLayout* state_layout(uint16_t layout) {
  for (const StateLayout& s : kStateLayouts)
    if (s.layout == layout) return &s;
  return nullptr;
}

uint64_t value_of(ArrayView<const FieldValue> values, uint8_t field) {
  for (const FieldValue& v : values)
    if (v.field == field) return v.value;
  return 0;
}

// The mask of hardware state the packet writes: both faces, the render targets of the mask, one transform feedback buffer; 1 for unkeyed.
uint32_t key_mask(const StateLayout& s, ArrayView<const FieldValue> values) {
  switch (s.key) {
    case Key::None: return 1;
    case Key::StencilFaces:
      return uint32_t(value_of(values, cl::stencil_cfg::kFrontConfig) != 0) | uint32_t(value_of(values, cl::stencil_cfg::kBackConfig) != 0) << 1;
    case Key::RenderTargetMask: return uint32_t(value_of(values, cl::blend_cfg_v42::kRenderTargetMask));   // same id in v71
    case Key::BufferNumber: return 1u << (value_of(values, cl::transform_feedback_buffer::kBufferNumber) & 3);
  }
  return 1;
}
static_assert(uint32_t(cl::blend_cfg_v42::kRenderTargetMask) == uint32_t(cl::blend_cfg_v71::kRenderTargetMask));

uint32_t index_type(uint32_t bytes) { return bytes == 1 ? 0u : bytes == 2 ? 1u : 2u; }

ControlListError codec_failure(cl::Writer& w, cl::CodecError* out) {
  *out = w.error();
  return ControlListError::Encode;
}

}  // namespace

const char* control_list_error_name(ControlListError error) {
  switch (error) {
    case ControlListError::None: return "none";
    case ControlListError::UnsupportedVersion: return "no control lists for this version";
    case ControlListError::BadFrame: return "bad frame";
    case ControlListError::WrongOrder: return "call out of order";
    case ControlListError::NotStateLayout: return "not a per-draw state packet";
    case ControlListError::BadDraw: return "bad draw";
    case ControlListError::BadTransformFeedback: return "bad transform feedback specs";
    case ControlListError::Misaligned: return "misaligned address";
    case ControlListError::BadRenderTarget: return "bad render target";
    case ControlListError::BadLoadStore: return "bad load or store";
    case ControlListError::Encode: return "a packet value was refused";
  }
  return "?";
}

uint32_t float_bits_scaled(int64_t numerator, uint32_t shift) {
  if (numerator == 0) return 0;
  const uint32_t sign = numerator < 0 ? 0x80000000u : 0u;
  uint64_t m = numerator < 0 ? uint64_t(0) - uint64_t(numerator) : uint64_t(numerator);
  const int32_t msb = 63 - __builtin_clzll(m);
  int32_t exponent = msb - int32_t(shift);
  uint64_t mantissa;
  if (msb > 23) {
    const uint32_t drop = uint32_t(msb - 23);
    mantissa = m >> drop;
    const uint64_t rest = m & ((uint64_t(1) << drop) - 1);
    const uint64_t half = uint64_t(1) << (drop - 1);
    mantissa += (rest > half) | ((rest == half) & (mantissa & 1));
    if (mantissa == (uint64_t(1) << 24)) {
      mantissa >>= 1;
      ++exponent;
    }
  } else {
    mantissa = m << (23 - msb);
  }
  const int32_t biased = exponent + 127;
  if (biased >= 255) [[unlikely]] return sign | 0x7F800000u;   // infinity
  if (biased <= 0) [[unlikely]] return sign;                   // below the normal range: flushed to zero (never reached by the viewport)
  return sign | uint32_t(biased) << 23 | uint32_t(mantissa & 0x7FFFFFu);
}

bool float_magnitude_below_hundredth(uint32_t bits) { return (bits & 0x7FFFFFFFu) < kHundredthBits; }

// ---- BCL

ControlListError BinningListBuilder::ready() const {
  if (!begun_ || ended_) [[unlikely]] return ControlListError::WrongOrder;
  return ControlListError::None;
}

ControlListError BinningListBuilder::emit(uint16_t layout, ArrayView<const FieldValue> values) {
  if (!writer_.emit(layout, values)) [[unlikely]] return codec_failure(writer_, &codec_error_);
  return ControlListError::None;
}

ControlListError BinningListBuilder::emit_cached(uint16_t layout, ArrayView<const FieldValue> values, bool version_check) {
  const StateLayout* s = state_layout(layout);
  if (s == nullptr) [[unlikely]] return ControlListError::NotStateLayout;
  if (version_check && (cl::kLayouts[layout].versions & cl::version_mask(writer_.version())) == 0) [[unlikely]] {
    codec_error_ = cl::CodecError::WrongVersion;
    return ControlListError::Encode;
  }
  const uint32_t bytes = cl::layout_bytes(layout);
  uint8_t packet[sizeof(Cached::bytes)] = {};
  if (bytes > sizeof(packet)) [[unlikely]] return ControlListError::NotStateLayout;
  const cl::CodecError error = cl::encode(writer_.version(), layout, values, ByteView(packet, bytes));
  if (error != cl::CodecError::None) [[unlikely]] {
    codec_error_ = error;
    return ControlListError::Encode;
  }
  const uint32_t mask = key_mask(*s, values);
  // Drop what this packet overwrites in part (a both-faces stencil packet after a front-only one, a blend mask that overlaps another).
  Cached* same = nullptr;
  for (uint32_t i = 0; i < cache_used_;) {
    Cached& c = cache_[i];
    if (c.layout == layout && c.key == mask) {
      same = &c;
      ++i;
    } else if (c.layout == layout && (c.key & mask) != 0) {
      cache_[i] = cache_[--cache_used_];
    } else {
      ++i;
    }
  }
  if (same != nullptr) {
    bool equal = same->size == bytes;
    for (uint32_t b = 0; equal && b < bytes; ++b) equal = same->bytes[b] == packet[b];
    if (equal) return ControlListError::None;   // unchanged: not emitted again
  }
  if (!writer_.append(ConstByteView(packet, bytes))) [[unlikely]] return codec_failure(writer_, &codec_error_);
  if (same == nullptr) {
    if (cache_used_ == kCacheEntries) [[unlikely]] cache_used_ = 0;   // forget everything: later packets are emitted again (never wrong)
    same = &cache_[cache_used_++];
  }
  same->layout = layout;
  same->key = mask;
  same->size = uint8_t(bytes);
  for (uint32_t b = 0; b < bytes; ++b) same->bytes[b] = packet[b];
  return ControlListError::None;
}

ControlListError BinningListBuilder::begin(const BinningFrame& frame) {
  const uint32_t version = writer_.version();
  if (!version_ok(version)) [[unlikely]] return ControlListError::UnsupportedVersion;
  if (begun_) [[unlikely]] return ControlListError::WrongOrder;
  const uint32_t max_fb = version >= 71 ? kMaxFramebuffer71 : kMaxFramebuffer42;
  if (frame.layers == 0 || frame.layers > kMaxLayers) [[unlikely]] return ControlListError::BadFrame;
  if (!vc6_v3d::tile_size(version, frame.tiles, &tile_) || !vc6_v3d::frame_tiles(frame.width, frame.height, tile_, max_fb, &frame_)) [[unlikely]]
    return ControlListError::BadFrame;
  begun_ = true;
  ControlListError e = ControlListError::None;
  if (frame.layers > 1) {
    e = emit(cl::kNumberOfLayers, {{cl::number_of_layers::kNumberOfLayers, frame.layers}});
    if (e != ControlListError::None) [[unlikely]] return e;
  }
  if (version >= 71) {
    namespace b = cl::tile_binning_mode_cfg_v71;
    e = emit(cl::kTileBinningModeCfgV71, {{b::kWidthInPixels, frame.width},
                                          {b::kHeightInPixels, frame.height},
                                          {b::kLog2TileWidth, tile_.log2_width_code},
                                          {b::kLog2TileHeight, tile_.log2_height_code},
                                          {b::kTileAllocationInitialBlockSize, kInitialBlockSize128},
                                          {b::kTileAllocationBlockSize, kBlockSize64}});
  } else {
    namespace b = cl::tile_binning_mode_cfg_v42;
    const uint32_t targets = frame.tiles.render_targets == 0 ? 1 : frame.tiles.render_targets;
    uint32_t max_bpp = 0;
    for (uint32_t i = 0; i < targets; ++i) max_bpp = uint32_t(frame.tiles.bpp[i]) > max_bpp ? uint32_t(frame.tiles.bpp[i]) : max_bpp;
    e = emit(cl::kTileBinningModeCfgV42, {{b::kWidthInPixels, frame.width},
                                          {b::kHeightInPixels, frame.height},
                                          {b::kNumberOfRenderTargets, targets},
                                          {b::kMultisampleMode4x, frame.tiles.msaa},
                                          {b::kDoubleBufferInNonMsMode, frame.tiles.double_buffer},
                                          {b::kMaximumBppOfAllRenderTargets, max_bpp},
                                          {b::kTileAllocationInitialBlockSize, kInitialBlockSize128},
                                          {b::kTileAllocationBlockSize, kBlockSize64}});
  }
  if (e != ControlListError::None) [[unlikely]] return e;
  e = emit(cl::kFlushVcdCache, ArrayView<const FieldValue>());
  if (e != ControlListError::None) [[unlikely]] return e;
  const FieldValue no_query[] = {{cl::occlusion_query_counter::kAddress, 0}};
  e = emit_cached(cl::kOcclusionQueryCounter, ArrayView<const FieldValue>(no_query, 1), false);
  if (e != ControlListError::None) [[unlikely]] return e;
  return emit(cl::kStartTileBinning, ArrayView<const FieldValue>());
}

ControlListError BinningListBuilder::state(uint16_t layout, ArrayView<const FieldValue> values) {
  const ControlListError e = ready();
  if (e != ControlListError::None) [[unlikely]] return e;
  if (layout == cl::kVcmCacheSize || layout == cl::kBaseVertexBaseInstance || layout == cl::kIndexBufferSetup) [[unlikely]]
    return ControlListError::NotStateLayout;   // draw() emits these
  return emit_cached(layout, values, true);
}

ControlListError BinningListBuilder::viewport(const Viewport& v) {
  ControlListError e = ready();
  if (e != ControlListError::None) [[unlikely]] return e;
  const uint32_t version = writer_.version();
  const bool v71 = version >= 71;
  // Half extent in 1/256 (4.2) or 1/64 (7.1) pixel: width_256 / 256 / 2 * granularity.
  const uint32_t granularity = v71 ? 64 : 256;
  const uint32_t half_w = float_bits_scaled(v.width_256 * granularity, 9);
  const uint32_t half_h = float_bits_scaled(v.height_256 * granularity, 9);
  if (v71) {
    e = emit_cached(cl::kClipperXyScalingV71, {{cl::clipper_xy_scaling_v71::kViewportHalfWidthIn164thOfPixel, half_w},
                                               {cl::clipper_xy_scaling_v71::kViewportHalfHeightIn164thOfPixel, half_h}}, false);
  } else {
    e = emit_cached(cl::kClipperXyScalingV42, {{cl::clipper_xy_scaling_v42::kViewportHalfWidthIn1256thOfPixel, half_w},
                                               {cl::clipper_xy_scaling_v42::kViewportHalfHeightIn1256thOfPixel, half_h}}, false);
  }
  if (e != ControlListError::None) [[unlikely]] return e;

  // The centre in 1/256 pixel, split into a fine unsigned part and a signed coarse part in 64-pixel units (negative centres need the coarse part).
  int64_t fine[2], coarse[2];
  const int64_t centre[2] = {(2 * v.x_256 + v.width_256) >> 1, (2 * v.y_256 + v.height_256) >> 1};
  for (uint32_t axis = 0; axis < 2; ++axis) {
    const int64_t c = centre[axis];
    if (c >= 0 && c < kFineLimit256) {
      coarse[axis] = 0;
      fine[axis] = c;
    } else {
      const int64_t q = c >= 0 ? c / kCoarseUnit256 : -((-c + kCoarseUnit256 - 1) / kCoarseUnit256);   // floor
      coarse[axis] = q;
      fine[axis] = c - q * kCoarseUnit256;
    }
  }
  namespace vo = cl::viewport_offset;
  e = emit_cached(cl::kViewportOffset, {{vo::kFineX, uint64_t(fine[0])}, {vo::kFineY, uint64_t(fine[1])},
                                        {vo::kCoarseX, uint64_t(coarse[0])}, {vo::kCoarseY, uint64_t(coarse[1])}}, false);
  if (e != ControlListError::None) [[unlikely]] return e;

  // 7.1 no-guard-band variant for a tiny Z scale (the guard band clips wrongly then). The two packets set the same state: forget the other.
  const bool no_guard = v71 && float_magnitude_below_hundredth(v.z_scale);
  const uint16_t z_layout = no_guard ? cl::kClipperZScaleAndOffsetNoGuardbandV71 : cl::kClipperZScaleAndOffset;
  const uint16_t other = no_guard ? cl::kClipperZScaleAndOffset : cl::kClipperZScaleAndOffsetNoGuardbandV71;
  for (uint32_t i = 0; i < cache_used_;) {
    if (cache_[i].layout == other) cache_[i] = cache_[--cache_used_];
    else ++i;
  }
  static_assert(uint32_t(cl::clipper_z_scale_and_offset::kViewportZScaleZcToZs) ==
                uint32_t(cl::clipper_z_scale_and_offset_no_guardband_v71::kViewportZScaleZcToZs));
  e = emit_cached(z_layout, {{cl::clipper_z_scale_and_offset::kViewportZScaleZcToZs, v.z_scale},
                             {cl::clipper_z_scale_and_offset::kViewportZOffsetZcToZs, v.z_offset}}, false);
  if (e != ControlListError::None) [[unlikely]] return e;
  return emit_cached(cl::kClipperZMinMaxClippingPlanes, {{cl::clipper_z_min_max_clipping_planes::kMinimumZw, v.z_min},
                                                         {cl::clipper_z_min_max_clipping_planes::kMaximumZw, v.z_max}}, false);
}

ControlListError BinningListBuilder::varying_flags(VaryingFlags kind, ArrayView<const uint32_t> bits) {
  ControlListError e = ready();
  if (e != ControlListError::None) [[unlikely]] return e;
  // The words regrouped into 24-bit groups (the packets' unit): up to 16 groups (the 4-bit V0 offset).
  constexpr uint32_t kGroups = 16;
  if (bits.size() > kMaxVaryingWords) [[unlikely]] return ControlListError::BadDraw;
  uint32_t words[kMaxVaryingWords] = {};
  for (uint32_t i = 0; i < bits.size(); ++i) words[i] = bits[i];
  const uint32_t k = static_cast<uint32_t>(kind);
  bool same = varying_known_[k];
  for (uint32_t i = 0; same && i < kMaxVaryingWords; ++i) same = varying_cache_[k][i] == words[i];
  if (same) return ControlListError::None;

  static constexpr uint16_t kZeroAll[] = {cl::kZeroAllFlatShadeFlags, cl::kZeroAllNonPerspectiveFlags, cl::kZeroAllCentroidFlags};
  static constexpr uint16_t kFlags[] = {cl::kFlatShadeFlags, cl::kNonPerspectiveFlags, cl::kCentroidFlags};
  static_assert(uint32_t(cl::flat_shade_flags::kVaryingOffsetV0) == uint32_t(cl::centroid_flags::kVaryingOffsetV0) &&
                uint32_t(cl::flat_shade_flags::kVaryingOffsetV0) == uint32_t(cl::non_perspective_flags::kVaryingOffsetV0));
  bool first = true;
  for (uint32_t g = 0; g < kGroups; ++g) {
    // Bits 24g .. 24g+23 of the flat bit array.
    const uint32_t bit = g * 24, word = bit / 32, shift = bit % 32;
    uint64_t pair = words[word];
    if (word + 1 < kMaxVaryingWords) pair |= uint64_t(words[word + 1]) << 32;
    const uint32_t group = uint32_t(pair >> shift) & 0xFFFFFFu;
    if (group == 0) continue;
    namespace f = cl::flat_shade_flags;
    const uint32_t action = first ? cl::varying_flags_action::kZeroed : cl::varying_flags_action::kUnchanged;
    e = emit(kFlags[k], {{f::kFlatShadeFlagsForVaryingsV024, group},
                         {f::kActionForFlatShadeFlagsOfLowerNumberedVaryings, action},
                         {f::kActionForFlatShadeFlagsOfHigherNumberedVaryings, action},
                         {f::kVaryingOffsetV0, g}});
    if (e != ControlListError::None) [[unlikely]] return e;
    first = false;
  }
  if (first) {
    e = emit(kZeroAll[k], ArrayView<const FieldValue>());
    if (e != ControlListError::None) [[unlikely]] return e;
  }
  for (uint32_t i = 0; i < kMaxVaryingWords; ++i) varying_cache_[k][i] = words[i];
  varying_known_[k] = true;
  return ControlListError::None;
}

ControlListError BinningListBuilder::transform_feedback(ArrayView<const TransformFeedbackSpec> specs) {
  ControlListError e = ready();
  if (e != ControlListError::None) [[unlikely]] return e;
  const uint32_t version = writer_.version();
  if (specs.size() > kMaxTfSpecs) [[unlikely]] return ControlListError::BadTransformFeedback;
  if (version < 71 && specs.size() > 0 && specs[0].first_value == kGfxh1559Value) [[unlikely]] return ControlListError::BadTransformFeedback;
  // Encode the specs first so that a refused value leaves the list unchanged.
  constexpr uint32_t kSpecBytes = 2;
  uint8_t encoded[kMaxTfSpecs * kSpecBytes] = {};
  for (uint32_t i = 0; i < specs.size(); ++i) {
    namespace s = cl::transform_feedback_output_data_spec;
    const FieldValue values[] = {{s::kFirstShadedVertexValueToOutput, specs[i].first_value},
                                 {s::kNumberOfConsecutiveVertexValuesToOutputAs32BitValues, specs[i].count},
                                 {s::kOutputBufferToWriteTo, specs[i].buffer},
                                 {s::kStreamNumber, specs[i].stream}};
    const cl::CodecError error = cl::encode(version, cl::kTransformFeedbackOutputDataSpec, ArrayView<const FieldValue>(values, 4),
                                            ByteView(encoded + i * kSpecBytes, kSpecBytes));
    if (error != cl::CodecError::None) [[unlikely]] {
      codec_error_ = error;
      return ControlListError::Encode;
    }
  }
  const bool enable = specs.size() > 0;
  e = emit(cl::kTransformFeedbackSpecs, {{cl::transform_feedback_specs::kEnable, enable},
                                         {cl::transform_feedback_specs::kNumberOf16BitOutputDataSpecsFollowing, specs.size()}});
  if (e != ControlListError::None) [[unlikely]] return e;
  if (!writer_.append(ConstByteView(encoded, specs.size() * kSpecBytes))) [[unlikely]] return codec_failure(writer_, &codec_error_);
  tf_used_ |= enable;
  return ControlListError::None;
}

ControlListError BinningListBuilder::draw(const Draw& d) {
  ControlListError e = ready();
  if (e != ControlListError::None) [[unlikely]] return e;
  const bool indexed = d.kind == DrawKind::Indexed || d.kind == DrawKind::IndirectIndexed;
  const bool indirect = d.kind == DrawKind::IndirectArrays || d.kind == DrawKind::IndirectIndexed;
  if (indexed && d.index_bytes != 1 && d.index_bytes != 2 && d.index_bytes != 4) [[unlikely]] return ControlListError::BadDraw;
  if ((d.shader_state_address & 31) != 0) [[unlikely]] return ControlListError::Misaligned;
  if (d.kind == DrawKind::Indexed && d.first % d.index_bytes != 0) [[unlikely]] return ControlListError::Misaligned;
  if (indirect && ((d.indirect_address & 3) != 0 || (d.indirect_stride & 3) != 0 || d.indirect_stride / 4 > 0xFF)) [[unlikely]]
    return ControlListError::Misaligned;
  if (d.vcm_binning < 2 || d.vcm_binning > 4 || d.vcm_rendering < 2 || d.vcm_rendering > 4) [[unlikely]] return ControlListError::BadDraw;   // GFXH-1744
  if (indirect ? d.indirect_count == 0 : (d.count == 0 || d.instances == 0)) return ControlListError::None;   // nothing to draw

  e = emit_cached(cl::kVcmCacheSize, {{cl::vcm_cache_size::kNumberOf16VertexBatchesForBinning, d.vcm_binning},
                                      {cl::vcm_cache_size::kNumberOf16VertexBatchesForRendering, d.vcm_rendering}}, false);
  if (e != ControlListError::None) [[unlikely]] return e;
  const uint16_t shader_packet = d.shader_kind == ShaderStateKind::Geometry ? cl::kGlShaderStateIncludingGs : cl::kGlShaderState;
  static_assert(uint32_t(cl::gl_shader_state::kAddress) == uint32_t(cl::gl_shader_state_including_gs::kAddress));
  e = emit(shader_packet, {{cl::gl_shader_state::kAddress, d.shader_state_address},
                           {cl::gl_shader_state::kNumberOfAttributeArrays, d.attribute_count}});
  if (e != ControlListError::None) [[unlikely]] return e;
  e = emit_cached(cl::kBaseVertexBaseInstance, {{cl::base_vertex_base_instance::kBaseVertex, d.base_vertex},
                                                {cl::base_vertex_base_instance::kBaseInstance, d.base_instance}}, false);
  if (e != ControlListError::None) [[unlikely]] return e;
  if (indexed) {
    e = emit_cached(cl::kIndexBufferSetup, {{cl::index_buffer_setup::kAddress, d.index_buffer_address},
                                            {cl::index_buffer_setup::kSize, d.index_buffer_size}}, false);
    if (e != ControlListError::None) [[unlikely]] return e;
  }
  switch (d.kind) {
    case DrawKind::Arrays:
      if (d.instances == 1) {
        namespace p = cl::vertex_array_prims;
        return emit(cl::kVertexArrayPrims, {{p::kMode, d.mode}, {p::kLength, d.count}, {p::kIndexOfFirstVertex, d.first}});
      } else {
        namespace p = cl::vertex_array_instanced_prims;
        return emit(cl::kVertexArrayInstancedPrims,
                    {{p::kMode, d.mode}, {p::kInstanceLength, d.count}, {p::kNumberOfInstances, d.instances}, {p::kIndexOfFirstVertex, d.first}});
      }
    case DrawKind::Indexed:
      if (d.instances == 1) {
        namespace p = cl::indexed_prim_list;
        return emit(cl::kIndexedPrimList, {{p::kMode, d.mode}, {p::kIndexType, index_type(d.index_bytes)}, {p::kLength, d.count},
                                           {p::kEnablePrimitiveRestarts, d.primitive_restart}, {p::kIndexOffset, d.first}});
      } else {
        namespace p = cl::indexed_instanced_prim_list;
        return emit(cl::kIndexedInstancedPrimList,
                    {{p::kMode, d.mode}, {p::kIndexType, index_type(d.index_bytes)}, {p::kInstanceLength, d.count},
                     {p::kEnablePrimitiveRestarts, d.primitive_restart}, {p::kNumberOfInstances, d.instances}, {p::kIndexOffset, d.first}});
      }
    case DrawKind::IndirectArrays: {
      namespace p = cl::indirect_vertex_array_instanced_prims;
      return emit(cl::kIndirectVertexArrayInstancedPrims, {{p::kMode, d.mode}, {p::kNumberOfDrawIndirectArrayRecords, d.indirect_count},
                                                           {p::kAddress, d.indirect_address}, {p::kStrideInMultiplesOf4Bytes, d.indirect_stride / 4}});
    }
    case DrawKind::IndirectIndexed: {
      namespace p = cl::indirect_indexed_instanced_prim_list;
      return emit(cl::kIndirectIndexedInstancedPrimList,
                  {{p::kMode, d.mode}, {p::kIndexType, index_type(d.index_bytes)}, {p::kEnablePrimitiveRestarts, d.primitive_restart},
                   {p::kNumberOfDrawIndirectIndexedRecords, d.indirect_count}, {p::kAddress, d.indirect_address},
                   {p::kStrideInMultiplesOf4Bytes, d.indirect_stride / 4}});
    }
  }
  return ControlListError::BadDraw;
}

ControlListError BinningListBuilder::end(const BinningEpilogue& epilogue) {
  ControlListError e = ready();
  if (e != ControlListError::None) [[unlikely]] return e;
  if (epilogue.primitive_counts || tf_used_) {
    if ((epilogue.primitive_counts_address & 31) != 0 || epilogue.primitive_counts_address == 0) [[unlikely]] return ControlListError::Misaligned;
    namespace p = cl::primitive_counts_feedback;
    e = emit(cl::kPrimitiveCountsFeedback, {{p::kAddress, epilogue.primitive_counts_address},
                                            {p::kReadWrite64byte, epilogue.primitive_counts_64byte},
                                            {p::kOp, epilogue.primitive_counts_op}});
    if (e != ControlListError::None) [[unlikely]] return e;
  }
  // SWVC5-718: the TF block must finish before the next job's binning mode packet resets it.
  e = emit(cl::kTransformFeedbackSpecs, {{cl::transform_feedback_specs::kEnable, 0}, {cl::transform_feedback_specs::kNumberOf16BitOutputDataSpecsFollowing, 0}});
  if (e != ControlListError::None) [[unlikely]] return e;
  e = emit(cl::kFlush, ArrayView<const FieldValue>());
  if (e != ControlListError::None) [[unlikely]] return e;
  ended_ = true;
  return ControlListError::None;
}

// ---- RCL

namespace {

bool is_depth_buffer(TileBuffer b) { return b == TileBuffer::Z || b == TileBuffer::ZStencil; }
bool is_stencil_buffer(TileBuffer b) { return b == TileBuffer::Stencil || b == TileBuffer::ZStencil; }

struct RclState {
  uint32_t version = 0;
  bool v71 = false;
  uint32_t targets = 0;            // real colour targets (0 for a depth-only pass)
  bool early_clear = false;
  bool color_clear = false;
  bool double_buffer_many = false;
};

// GFXH-1689: Clear Tile Buffers with both bits, Z/S off when the early depth/stencil clear is used (4.2). 7.1: Clear Render Targets.
bool emit_clear(cl::Writer& w, const RclState& s) {
  if (s.v71) return w.emit(cl::kClearRenderTargetsV71);
  return w.emit(cl::kClearTileBuffersV42, {{cl::clear_tile_buffers_v42::kClearAllRenderTargets, 1},
                                           {cl::clear_tile_buffers_v42::kClearZStencilBuffer, !s.early_clear}});
}

bool emit_store_none(cl::Writer& w) {
  return w.emit(cl::kStoreTileBufferGeneral, {{cl::store_tile_buffer_general::kBufferToStore, static_cast<uint32_t>(TileBuffer::None)}});
}

bool layer_address(const TileLoadStore& t, uint32_t layer, uint32_t* out) {
  const uint64_t a = uint64_t(t.address) + uint64_t(layer) * t.layer_stride;
  if (a > 0xFFFFFFFFull) [[unlikely]] return false;
  *out = uint32_t(a);
  return true;
}

bool emit_load(cl::Writer& w, const TileLoadStore& t, uint32_t address) {
  namespace l = cl::load_tile_buffer_general;
  return w.emit(cl::kLoadTileBufferGeneral,
                {{l::kBufferToLoad, static_cast<uint32_t>(t.buffer)}, {l::kMemoryFormat, t.memory_format}, {l::kFlipY, t.flip_y},
                 {l::kDecimateMode, t.decimate}, {l::kInputImageFormat, t.image_format}, {l::kForceAlpha1, t.force_alpha_1},
                 {l::kChannelReverse, t.channel_reverse}, {l::kRBSwap, t.rb_swap}, {l::kHeightInUbOrStride, t.height_in_ub_or_stride},
                 {l::kHeight, t.height}, {l::kAddress, address}});
}

bool emit_store(cl::Writer& w, const TileLoadStore& t, uint32_t address) {
  namespace s = cl::store_tile_buffer_general;
  // GFXH-1689: the store's clear bit is never used (it does not work for depth/stencil on 4.2; colour clears use the clear packets).
  return w.emit(cl::kStoreTileBufferGeneral,
                {{s::kBufferToStore, static_cast<uint32_t>(t.buffer)}, {s::kMemoryFormat, t.memory_format}, {s::kFlipY, t.flip_y},
                 {s::kDitherMode, t.dither}, {s::kDecimateMode, t.decimate}, {s::kOutputImageFormat, t.image_format},
                 {s::kClearBufferBeingStored, 0}, {s::kChannelReverse, t.channel_reverse}, {s::kRBSwap, t.rb_swap},
                 {s::kHeightInUbOrStride, t.height_in_ub_or_stride}, {s::kHeight, t.height}, {s::kAddress, address}});
}

ControlListError check_load_store(const RenderingFrame& f, const TileLoadStore& t, uint32_t targets, bool load) {
  const uint32_t b = static_cast<uint32_t>(t.buffer);
  if (t.buffer == TileBuffer::None || b > static_cast<uint32_t>(TileBuffer::ZStencil)) [[unlikely]] return ControlListError::BadLoadStore;
  if (b < 8 && b >= targets) [[unlikely]] return ControlListError::BadLoadStore;
  if (load && b >= 4 && b < 8) [[unlikely]] return ControlListError::BadLoadStore;   // Buffer to Load names render targets 0-3 only
  if (is_depth_buffer(t.buffer) && !f.has_depth) [[unlikely]] return ControlListError::BadLoadStore;
  if (is_stencil_buffer(t.buffer) && !f.has_stencil) [[unlikely]] return ControlListError::BadLoadStore;
  if (load && t.decimate == cl::decimate_mode::k4x) [[unlikely]] return ControlListError::BadLoadStore;   // a resolve is a store
  if (load && ((is_depth_buffer(t.buffer) && f.clear_depth) || (is_stencil_buffer(t.buffer) && f.clear_stencil))) [[unlikely]]
    return ControlListError::BadLoadStore;   // a buffer is loaded or cleared, not both
  if (load && b < 8 && f.targets[b].clear) [[unlikely]] return ControlListError::BadLoadStore;
  return ControlListError::None;
}

ControlListError emit_render_targets_42(cl::Writer& w, const RenderingFrame& f, const RclState& s) {
  for (uint32_t i = 0; i < s.targets; ++i) {
    const RenderTarget& t = f.targets[i];
    const ClearColorParts42 p = split_clear_color_42(t.clear_color);
    const InternalBpp bpp = f.tiles.bpp[i];
    {
      namespace c = cl::tile_rendering_mode_cfg_clear_colors_part1_v42;
      if (!w.emit(cl::kTileRenderingModeCfgClearColorsPart1V42,
                  {{c::kRenderTargetNumber, i}, {c::kClearColorLow32Bits, p.part1_low}, {c::kClearColorNext24Bits, p.part1_next24}})) [[unlikely]]
        return ControlListError::Encode;
    }
    if (needs_part2(bpp)) {
      namespace c = cl::tile_rendering_mode_cfg_clear_colors_part2_v42;
      if (!w.emit(cl::kTileRenderingModeCfgClearColorsPart2V42,
                  {{c::kRenderTargetNumber, i}, {c::kClearColorMidLow32Bits, p.part2_mid_low}, {c::kClearColorMidHigh24Bits, p.part2_mid_high24}}))
          [[unlikely]]
        return ControlListError::Encode;
    }
    const bool pad = t.uif && t.uif_block_height != 0 && part3_carries_padded_height_42(t.padded_height_ub, f.height, t.uif_block_height);
    if (needs_part3(bpp) || pad) {
      namespace c = cl::tile_rendering_mode_cfg_clear_colors_part3_v42;
      if (!w.emit(cl::kTileRenderingModeCfgClearColorsPart3V42, {{c::kRenderTargetNumber, i},
                                                                 {c::kClearColorHigh16Bits, p.part3_high16},
                                                                 {c::kUifPaddedHeightInUifBlocks, pad ? t.padded_height_ub : 0}})) [[unlikely]]
        return ControlListError::Encode;
    }
  }
  namespace c = cl::tile_rendering_mode_cfg_color_v42;
  FieldValue values[12];
  uint32_t n = 0;
  static constexpr uint8_t kBpp[] = {c::kRenderTarget0InternalBpp, c::kRenderTarget1InternalBpp, c::kRenderTarget2InternalBpp, c::kRenderTarget3InternalBpp};
  static constexpr uint8_t kType[] = {c::kRenderTarget0InternalType, c::kRenderTarget1InternalType, c::kRenderTarget2InternalType,
                                      c::kRenderTarget3InternalType};
  static constexpr uint8_t kClamp[] = {c::kRenderTarget0Clamp, c::kRenderTarget1Clamp, c::kRenderTarget2Clamp, c::kRenderTarget3Clamp};
  for (uint32_t i = 0; i < s.targets && i < 4; ++i) {
    values[n++] = FieldValue{kBpp[i], static_cast<uint32_t>(f.tiles.bpp[i])};
    values[n++] = FieldValue{kType[i], f.targets[i].internal_type};
    values[n++] = FieldValue{kClamp[i], f.targets[i].clamp};
  }
  if (!w.emit(cl::kTileRenderingModeCfgColorV42, ArrayView<const FieldValue>(values, n))) [[unlikely]] return ControlListError::Encode;
  return ControlListError::None;
}

ControlListError emit_render_targets_71(cl::Writer& w, const RenderingFrame& f, const RclState& s, const TileSize& tile) {
  RenderTargetPlacement placement[kMaxRenderTargets71];
  namespace c1 = cl::tile_rendering_mode_cfg_render_target_part1_v71;
  if (s.targets == 0) {
    // A depth-only pass: render target 0 as an 8-bit 32 bpp target that nothing stores. The Render Target Type Clamp enumeration's "invalid" (32)
    // does not fit the 5-bit field of Part1, and the document does not say how a pass without colour targets is configured (Open gaps).
    if (!w.emit(cl::kTileRenderingModeCfgRenderTargetPart1V71, {{c1::kRenderTargetNumber, 0},
                                                                {c1::kInternalTypeAndClamping, cl::render_target_type_clamp::k8},
                                                                {c1::kInternalBpp, cl::internal_bpp::k32},
                                                                {c1::kStride, tile.width / 2},
                                                                {c1::kBaseAddress, 0}})) [[unlikely]]
      return ControlListError::Encode;
    return ControlListError::None;
  }
  if (!place_render_targets_71(tile, f.tiles, placement, kMaxRenderTargets71)) [[unlikely]] return ControlListError::BadRenderTarget;
  for (uint32_t i = 0; i < s.targets; ++i) {
    const RenderTarget& t = f.targets[i];
    const ClearColorParts71 p = split_clear_color_71(t.clear_color);
    const InternalBpp bpp = f.tiles.bpp[i];
    if (!w.emit(cl::kTileRenderingModeCfgRenderTargetPart1V71, {{c1::kRenderTargetNumber, i},
                                                                {c1::kClearColorLowBits, p.part1_low},
                                                                {c1::kInternalTypeAndClamping, t.type_clamp},
                                                                {c1::kInternalBpp, static_cast<uint32_t>(bpp)},
                                                                {c1::kStride, placement[i].stride},
                                                                {c1::kBaseAddress, placement[i].base}})) [[unlikely]]
      return ControlListError::Encode;
    if (needs_part2(bpp)) {
      namespace c = cl::tile_rendering_mode_cfg_render_target_part2_v71;
      if (!w.emit(cl::kTileRenderingModeCfgRenderTargetPart2V71, {{c::kRenderTargetNumber, i}, {c::kClearColorMidBits, p.part2_40}})) [[unlikely]]
        return ControlListError::Encode;
    }
    if (needs_part3(bpp)) {
      namespace c = cl::tile_rendering_mode_cfg_render_target_part3_v71;
      if (!w.emit(cl::kTileRenderingModeCfgRenderTargetPart3V71, {{c::kRenderTargetNumber, i}, {c::kClearColorTopBits, p.part3_56}})) [[unlikely]]
        return ControlListError::Encode;
    }
  }
  return ControlListError::None;
}

// One layer's generic tile list (11.4 step 6.5), run once per tile.
bool emit_generic_list(cl::Writer& w, const RenderingFrame& f, const RclState& s, uint32_t layer) {
  w.emit(cl::kTileCoordinatesImplicit);
  for (uint32_t i = 0; i < f.load_count; ++i) {
    uint32_t a = 0;
    if (!layer_address(f.loads[i], layer, &a)) [[unlikely]] return false;
    emit_load(w, f.loads[i], a);
  }
  w.emit(cl::kEndOfLoads);
  w.emit(cl::kPrimListFormat, {{cl::prim_list_format::kPrimitiveType, kListTriangles}, {cl::prim_list_format::kTriStripOrFan, 0}});
  w.emit(cl::kSetInstanceid, {{cl::set_instanceid::kInstanceId, 0}});
  w.emit(cl::kBranchToImplicitTileList, {{cl::branch_to_implicit_tile_list::kTileListSetNumber, 0}});
  for (uint32_t i = 0; i < f.store_count; ++i) {
    uint32_t a = 0;
    if (!layer_address(f.stores[i], layer, &a)) [[unlikely]] return false;
    emit_store(w, f.stores[i], a);
  }
  if (s.color_clear) emit_clear(w, s);
  w.emit(cl::kEndOfTileMarker);
  w.emit(cl::kReturnFromSubList);
  return w.ok();
}

// GFXH-1742: two dummy tiles, each with one store.
bool emit_dummy_tiles(cl::Writer& w, const RclState& s) {
  w.emit(cl::kTileCoordinates, {{cl::tile_coordinates::kTileColumnNumber, 0}, {cl::tile_coordinates::kTileRowNumber, 0}});
  w.emit(cl::kEndOfLoads);
  emit_store_none(w);
  emit_clear(w, s);
  w.emit(cl::kEndOfTileMarker);
  w.emit(cl::kEndOfLoads);
  emit_store_none(w);
  if (s.double_buffer_many) emit_clear(w, s);
  w.emit(cl::kEndOfTileMarker);
  return w.ok();
}

ControlListError fail(cl::Writer& w, RenderingResult* r, ControlListError otherwise = ControlListError::Encode) {
  if (w.error() != cl::CodecError::None) {
    r->codec_error = w.error();
    return ControlListError::Encode;
  }
  return otherwise;
}

}  // namespace

ControlListError build_rendering_list(uint32_t version, const RenderingFrame& f, ByteView rcl_out, ByteView sublist_out, uint32_t sublist_address,
                                      RenderingResult* result) {
  *result = RenderingResult{};
  if (!version_ok(version)) [[unlikely]] return ControlListError::UnsupportedVersion;
  RclState s;
  s.version = version;
  s.v71 = version >= 71;
  const uint32_t max_fb = s.v71 ? kMaxFramebuffer71 : kMaxFramebuffer42;
  if (f.layers == 0 || f.layers > kMaxLayers) [[unlikely]] return ControlListError::BadFrame;
  if (!tile_size(version, f.tiles, &result->tile) || !frame_tiles(f.width, f.height, result->tile, max_fb, &result->frame)) [[unlikely]]
    return ControlListError::BadFrame;
  if ((f.tile_allocation_address & 63) != 0) [[unlikely]] return ControlListError::Misaligned;
  if (f.load_count > kMaxTileLoadStores || f.store_count > kMaxTileLoadStores) [[unlikely]] return ControlListError::BadLoadStore;
  const TileSize& tile = result->tile;
  const FrameTiles& frame = result->frame;
  s.targets = f.tiles.render_targets;
  for (uint32_t i = 0; i < f.load_count; ++i) {
    const ControlListError e = check_load_store(f, f.loads[i], s.targets, true);
    if (e != ControlListError::None) [[unlikely]] return e;
  }
  for (uint32_t i = 0; i < f.store_count; ++i) {
    const ControlListError e = check_load_store(f, f.stores[i], s.targets, false);
    if (e != ControlListError::None) [[unlikely]] return e;
  }

  // Depth/stencil clears. The early depth/stencil clear of the rendering mode packet clears the tile's Z/S when nothing loads it. One aspect of a
  // combined buffer cleared while the other is loaded is not done in the tile buffer (GFXH-1461 on 4.2; the document gives no tile-buffer
  // sequence for it on later parts either): the caller clears it with a draw.
  bool zs_loaded = false;
  for (uint32_t i = 0; i < f.load_count; ++i) zs_loaded |= is_depth_buffer(f.loads[i].buffer) || is_stencil_buffer(f.loads[i].buffer);
  const bool depth_cleared = f.has_depth && f.clear_depth;
  const bool stencil_cleared = f.has_stencil && f.clear_stencil;
  const bool any_zs_clear = depth_cleared || stencil_cleared;
  result->depth_stencil_clear_dropped = any_zs_clear && zs_loaded;
  s.early_clear = any_zs_clear && !zs_loaded;
  result->early_depth_stencil_clear = s.early_clear;
  for (uint32_t i = 0; i < s.targets; ++i) s.color_clear |= f.targets[i].clear;
  s.double_buffer_many = f.tiles.double_buffer && uint64_t(frame.tiles_x) * frame.tiles_y > 1;

  // GFXH-1918 (4.2): no early Z with an odd frame size or a 16-bit depth load under MSAA.
  bool d16_load = false;
  for (uint32_t i = 0; i < f.load_count; ++i)
    d16_load |= is_depth_buffer(f.loads[i].buffer) &
                ((f.loads[i].image_format == cl::output_image_format::kD16) | (f.internal_depth_type == cl::internal_depth_type::kDepth16));
  const bool gfxh1918 = !s.v71 && (((f.width | f.height) & 1) != 0 || (f.tiles.msaa && d16_load));
  const bool early_z_disabled = !f.early_z || gfxh1918;
  result->early_z_disabled = early_z_disabled;

  cl::Writer w(version, rcl_out);
  cl::Writer sub(version, sublist_out);
  const uint32_t count_field = s.targets == 0 ? 1 : s.targets;

  // Step 1: Tile Rendering Mode Cfg (Common).
  if (s.v71) {
    namespace c = cl::tile_rendering_mode_cfg_common_v71;
    w.emit(cl::kTileRenderingModeCfgCommonV71, {{c::kNumberOfRenderTargets, count_field},
                                                {c::kImageWidthPixels, f.width},
                                                {c::kImageHeightPixels, f.height},
                                                {c::kMultisampleMode4x, f.tiles.msaa},
                                                {c::kDoubleBufferInNonMsMode, f.tiles.double_buffer},
                                                {c::kDepthBufferDisable, !f.has_depth && !f.has_stencil},
                                                {c::kEarlyZTestAndUpdateDirection, f.early_z_greater},
                                                {c::kEarlyZDisable, early_z_disabled},
                                                {c::kInternalDepthType, f.internal_depth_type},
                                                {c::kEarlyDepthStencilClear, s.early_clear},
                                                {c::kLog2TileWidth, tile.log2_width_code},
                                                {c::kLog2TileHeight, tile.log2_height_code}});
  } else {
    namespace c = cl::tile_rendering_mode_cfg_common_v42;
    uint32_t max_bpp = 0;
    for (uint32_t i = 0; i < s.targets; ++i) max_bpp = uint32_t(f.tiles.bpp[i]) > max_bpp ? uint32_t(f.tiles.bpp[i]) : max_bpp;
    w.emit(cl::kTileRenderingModeCfgCommonV42, {{c::kNumberOfRenderTargets, count_field},
                                                {c::kImageWidthPixels, f.width},
                                                {c::kImageHeightPixels, f.height},
                                                {c::kMaximumBppOfAllRenderTargets, max_bpp},
                                                {c::kMultisampleMode4x, f.tiles.msaa},
                                                {c::kDoubleBufferInNonMsMode, f.tiles.double_buffer},
                                                {c::kEarlyZTestAndUpdateDirection, f.early_z_greater},
                                                {c::kEarlyZDisable, early_z_disabled},
                                                {c::kInternalDepthType, f.internal_depth_type},
                                                {c::kEarlyDepthStencilClear, s.early_clear}});
  }
  if (!w.ok()) [[unlikely]] return fail(w, result);

  // Steps 2-3: the render targets, and on 4.2 the Color packet.
  ControlListError e = s.v71 ? emit_render_targets_71(w, f, s, tile) : emit_render_targets_42(w, f, s);
  if (e != ControlListError::None) [[unlikely]] return fail(w, result, e);

  // Step 4: Z/S clear values. Step 5: auto-chained tile lists with the binning mode's initial block size.
  if (s.v71) {
    namespace c = cl::tile_rendering_mode_cfg_zs_clear_values_v71;
    w.emit(cl::kTileRenderingModeCfgZsClearValuesV71, {{c::kZClearValue, f.depth_clear}, {c::kStencilClearValue, f.stencil_clear}});
  } else {
    namespace c = cl::tile_rendering_mode_cfg_zs_clear_values_v42;
    w.emit(cl::kTileRenderingModeCfgZsClearValuesV42, {{c::kZClearValue, f.depth_clear}, {c::kStencilClearValue, f.stencil_clear}});
  }
  w.emit(cl::kTileListInitialBlockSize, {{cl::tile_list_initial_block_size::kUseAutoChainedTileLists, 1},
                                         {cl::tile_list_initial_block_size::kSizeOfFirstBlockInChainedTileLists, kInitialBlockSize128}});
  if (!w.ok()) [[unlikely]] return fail(w, result);

  const uint64_t layer_bytes = uint64_t(frame.tiles_x) * frame.tiles_y * kTileListBytesPerTile;
  const uint32_t x1 = f.scissor_x1 == 0 ? f.width : f.scissor_x1;
  const uint32_t y1 = f.scissor_y1 == 0 ? f.height : f.scissor_y1;
  const uint32_t st_w_px = frame.supertile_width * tile.width, st_h_px = frame.supertile_height * tile.height;
  for (uint32_t layer = 0; layer < f.layers; ++layer) {
    const uint64_t base = uint64_t(f.tile_allocation_address) + layer * layer_bytes;
    if (base > 0xFFFFFFFFull) [[unlikely]] return ControlListError::BadFrame;
    w.emit(cl::kMulticoreRenderingTileListSetBase, {{cl::multicore_rendering_tile_list_set_base::kAddress, base},
                                                    {cl::multicore_rendering_tile_list_set_base::kTileListSetNumber, 0}});
    namespace m = cl::multicore_rendering_supertile_cfg;
    w.emit(cl::kMulticoreRenderingSupertileCfg, {{m::kNumberOfBinTileLists, 1},
                                                 {m::kTotalFrameWidthInTiles, frame.tiles_x},
                                                 {m::kTotalFrameHeightInTiles, frame.tiles_y},
                                                 {m::kSupertileWidthInTiles, frame.supertile_width},
                                                 {m::kSupertileHeightInTiles, frame.supertile_height},
                                                 {m::kTotalFrameWidthInSupertiles, frame.frame_width_supertiles},
                                                 {m::kTotalFrameHeightInSupertiles, frame.frame_height_supertiles}});
    if (!emit_dummy_tiles(w, s)) [[unlikely]] return fail(w, result);
    w.emit(cl::kFlushVcdCache);

    const uint64_t start = uint64_t(sublist_address) + sub.size();
    if (!emit_generic_list(sub, f, s, layer)) [[unlikely]] {
      if (sub.error() != cl::CodecError::None) {
        result->codec_error = sub.error();
        return ControlListError::Encode;
      }
      return ControlListError::BadLoadStore;   // a layer's address passes 4 GiB
    }
    const uint64_t end = uint64_t(sublist_address) + sub.size();
    if (end > 0xFFFFFFFFull) [[unlikely]] return ControlListError::Misaligned;
    w.emit(cl::kStartAddressOfGenericTileList, {{cl::start_address_of_generic_tile_list::kStart, start},
                                                {cl::start_address_of_generic_tile_list::kEnd, end}});

    uint32_t emitted = 0;
    const bool any = f.scissor_x0 < x1 && f.scissor_y0 < y1;   // an empty scissor draws nothing
    for (uint32_t row = 0; any && row < frame.frame_height_supertiles; ++row) {
      const uint32_t y_start = row * st_h_px, y_end = y_start + st_h_px;
      if (!(y_start < y1 && y_end > f.scissor_y0)) continue;
      for (uint32_t column = 0; column < frame.frame_width_supertiles; ++column) {
        const uint32_t x_start = column * st_w_px, x_end = x_start + st_w_px;
        if (!(x_start < x1 && x_end > f.scissor_x0)) continue;
        w.emit(cl::kSupertileCoordinates, {{cl::supertile_coordinates::kColumnNumberInSupertiles, column},
                                           {cl::supertile_coordinates::kRowNumberInSupertiles, row}});
        ++emitted;
      }
    }
    result->supertiles = emitted;
    if (!w.ok()) [[unlikely]] return fail(w, result);
  }
  w.emit(cl::kEndOfRendering);
  if (!w.ok()) [[unlikely]] return fail(w, result);
  result->rcl_bytes = w.size();
  result->sublist_bytes = sub.size();
  return ControlListError::None;
}

}  // namespace hardware::vc6_v3d
