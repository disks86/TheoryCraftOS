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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Depth.hpp"

namespace hardware::intel_gen6 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint32_t minify(uint32_t x, uint32_t level) { return (x >> level) > 1u ? (x >> level) : 1u; }

bool same_size(const SurfaceLayout& a, const SurfaceLayout& b) {
  return a.desc.width == b.desc.width && a.desc.height == b.desc.height && a.desc.depth == b.desc.depth && a.layers == b.layers &&
         a.levels == b.levels && a.desc.dim == b.desc.dim && a.desc.samples == b.desc.samples;
}

// The address of level `level` inside a stencil or HiZ buffer (11.7: these commands have no LOD field; the layout makes the level start
// tile aligned, and the layer is chosen by the depth buffer's minimum array element).
bool level_address(const SurfaceLayout& l, uint64_t address, uint32_t level, uint64_t* out) {
  ImageAddress where;
  if (!image_address(l, level, 0, &where) || where.x_elements != 0 || where.y_rows != 0) [[unlikely]] return false;
  if (where.offset >= k4G || address > k4G - where.offset - 1u) [[unlikely]] return false;
  *out = address + where.offset;
  return (*out & 0xFFFu) == 0;
}

}  // namespace

uint32_t depth_clear_bits(DepthFormat format, float value) {
  if (format == DepthFormat::D32Float) return float_bits(value);
  const float scale = format == DepthFormat::D24UnormX8 ? 16777215.0f : 65535.0f;
  const float v = value != value ? 0.0f : (value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value));
  return static_cast<uint32_t>(round_clamped(v * scale, 0.0f, scale));
}

MemStatus emit_depth_buffers(IntelMemCommandWriter& w, const DepthBinding& b, uint64_t scratch) {
  namespace db = cmd::x3dstate_depth_buffer;
  namespace sb = cmd::x3dstate_stencil_buffer;
  namespace hb = cmd::x3dstate_hier_depth_buffer;
  namespace cp = cmd::x3dstate_clear_params;
  if ((scratch & 7u) != 0 || scratch >= k4G) [[unlikely]] return MemStatus::BadArgument;
  const SurfaceLayout* d = b.depth;
  const SurfaceLayout* s = b.stencil;
  const SurfaceLayout* h = b.hiz;
  // Usage and tiling of each buffer, the pairing rules, and matching sizes.
  const bool depth_ok = d == nullptr || (d->desc.usage == SurfaceUsage::Depth && d->desc.tiling == TileMode::Y);
  const bool stencil_ok = s == nullptr || (s->desc.usage == SurfaceUsage::Stencil && s->desc.tiling == TileMode::W);
  const bool hiz_ok = (d == nullptr) ? h == nullptr : (h != nullptr && h->desc.usage == SurfaceUsage::HiZ && same_size(*d, *h));
  const bool pair_ok = d == nullptr || s == nullptr || same_size(*d, *s);
  if (!depth_ok || !stencil_ok || !hiz_ok || !pair_ok) [[unlikely]] return MemStatus::BadArgument;
  const SurfaceLayout* primary = d != nullptr ? d : s;
  if (primary != nullptr) {
    const uint32_t extent = primary->desc.dim == SurfaceDim::D3 ? minify(primary->desc.depth, b.level) : primary->layers;
    const bool range_ok = b.level < primary->levels && b.layers >= 1 && b.base_layer < extent && b.layers <= extent - b.base_layer;
    const bool clear_ok = b.clear_value == b.clear_value && b.clear_value >= 0.0f && b.clear_value <= 1.0f;
    if (!range_ok || !clear_ok) [[unlikely]] return MemStatus::BadArgument;
  }
  Packet depth = Packet::command(db::kHeader, db::kDwords);
  Packet stencil = Packet::command(sb::kHeader, sb::kDwords);
  Packet hiz = Packet::command(hb::kHeader, hb::kDwords);
  Packet clear = Packet::command(cp::kHeader, cp::kDwords, 2);
  if (primary == nullptr) {
    depth.set(db::kSurfaceType, db::kSurfaceType_SurftypeNull);
    depth.set(db::kSurfaceFormat, db::kSurfaceFormat_D32Float);
  } else {
    // Cube depth buffers are bound as 2D arrays of their faces.
    constexpr uint32_t kTypes[4] = {db::kSurfaceType_Surftype1d, db::kSurfaceType_Surftype2d, db::kSurfaceType_Surftype3d,
                                    db::kSurfaceType_Surftype2d};
    depth.set(db::kSurfaceType, kTypes[static_cast<uint32_t>(primary->desc.dim) & 3u]);
    depth.set(db::kSurfaceFormat, d != nullptr ? static_cast<uint32_t>(d->desc.depth_format) : db::kSurfaceFormat_D32Float);
    if (d != nullptr) {
      depth.set(db::kSurfacePitch, d->row_pitch - 1u);
      depth.set_offset(db::kSurfaceBaseAddress, b.depth_address);
      if ((b.depth_address & 0xFFFu) != 0 || b.depth_address >= k4G || d->size > k4G - b.depth_address) [[unlikely]] depth.spoil();
    }
    depth.set(db::kTiledSurface, 1);
    depth.set(db::kTileWalk, db::kTileWalk_TilewalkYmajor);
    depth.set(db::kHierarchicalDepthBufferEnable, 1);
    depth.set(db::kSeparateStencilBufferEnable, 1);
    depth.set(db::kWidth, primary->desc.width - 1u);
    depth.set(db::kHeight, primary->desc.height - 1u);
    depth.set(db::kLod, b.level);
    depth.set(db::kDepth, primary->desc.dim == SurfaceDim::D3 ? primary->desc.depth - 1u : b.layers - 1u);
    depth.set(db::kMinimumArrayElement, b.base_layer);
    depth.set(db::kRenderTargetViewExtent, b.layers - 1u);
    depth.set(db::kMipMapLayoutMode, db::kMipMapLayoutMode_MiplayoutBelow);
  }
  if (s != nullptr) {
    uint64_t at = 0;
    if (!level_address(*s, b.stencil_address, b.level, &at)) [[unlikely]] return MemStatus::BadArgument;
    stencil.set(sb::kSurfacePitch, s->row_pitch - 1u);
    stencil.set_offset(sb::kSurfaceBaseAddress, at);
  }
  if (h != nullptr) {
    uint64_t at = 0;
    if (!level_address(*h, b.hiz_address, b.level, &at)) [[unlikely]] return MemStatus::BadArgument;
    hiz.set(hb::kSurfacePitch, h->row_pitch - 1u);
    hiz.set_offset(hb::kSurfaceBaseAddress, at);
    clear.set(cp::kDepthClearValueValid, 1);
    clear.set(cp::kDepthClearValue, depth_clear_bits(d->desc.depth_format, b.clear_value));
  }
  if (!depth.ok() || !stencil.ok() || !hiz.ok() || !clear.ok()) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(kDepthBuffersDwords)) [[unlikely]] return MemStatus::NoSpace;
  PipeControl stall;
  stall.flags = pc::kDepthStall;
  PipeControl flush;
  flush.flags = pc::kDepthCacheFlush;
  MemStatus st = emit_preamble(w, scratch);
  if (st == MemStatus::Ok) st = emit_pipe_control(w, stall);
  if (st == MemStatus::Ok) st = emit_pipe_control(w, flush);
  if (st == MemStatus::Ok) st = emit_pipe_control(w, stall);
  if (st == MemStatus::Ok) st = depth.emit(w);
  if (st == MemStatus::Ok) st = stencil.emit(w);
  if (st == MemStatus::Ok) st = hiz.emit(w);
  if (st == MemStatus::Ok) st = clear.emit(w);
  return st;
}

bool fast_depth_clear_allowed(const SurfaceLayout& depth, uint32_t level, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
  if (depth.desc.usage != SurfaceUsage::Depth || level >= depth.levels) return false;
  const uint32_t w = minify(depth.desc.width, level), h = minify(depth.desc.height, level);
  const bool whole = x0 == 0 && y0 == 0 && x1 == w && y1 == h;
  const bool d16_ok = depth.desc.depth_format != DepthFormat::D16Unorm || (w & 15u) == 0;
  return whole && d16_ok;
}

// ---------------------------------------------------------------- HizTracker

bool HizTracker::init(uint32_t levels, uint32_t layers) {
  if (levels == 0 || levels > kMaxLevels || layers == 0 || layers > kMaxLayers) [[unlikely]] return false;
  levels_ = levels;
  layers_ = layers;
  for (uint32_t l = 0; l < kMaxLevels; ++l)
    for (uint32_t k = 0; k < kWords; ++k) {
      depth_valid_[l][k] = ~uint64_t{0};
      hiz_valid_[l][k] = ~uint64_t{0};
    }
  return true;
}

bool HizTracker::bit(const uint64_t (&set)[kMaxLevels][kWords], uint32_t level, uint32_t layer) const {
  if (level >= levels_ || layer >= layers_) [[unlikely]] return false;
  return ((set[level][layer / 64u] >> (layer % 64u)) & 1u) != 0;
}

void HizTracker::mark(uint32_t level, uint32_t layer, uint32_t count, bool depth, bool hiz) {
  if (level >= levels_ || layer >= layers_ || count > layers_ - layer) [[unlikely]] return;
  for (uint32_t i = layer; i < layer + count; ++i) {
    const uint64_t m = uint64_t{1} << (i % 64u);
    uint64_t& dw = depth_valid_[level][i / 64u];
    uint64_t& hw = hiz_valid_[level][i / 64u];
    dw = depth ? (dw | m) : (dw & ~m);
    hw = hiz ? (hw | m) : (hw & ~m);
  }
}

HizTracker::Need HizTracker::for_sampling(uint32_t level, uint32_t layer) const {
  return depth_valid(level, layer) ? Need::None : Need::DepthResolve;
}

HizTracker::Need HizTracker::for_hiz_rendering(uint32_t level, uint32_t layer) const {
  return hiz_valid(level, layer) ? Need::None : Need::HizResolve;
}

}  // namespace hardware::intel_gen6
