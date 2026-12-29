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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Depth.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

namespace db = layout::gen7::gfx3dstate_depth_buffer;
namespace hz = layout::gen7::gfx3dstate_hier_depth_buffer;
namespace sb = layout::gen7::gfx3dstate_stencil_buffer;
namespace sbh = layout::gen75::gfx3dstate_stencil_buffer;
namespace cp = layout::gen7::gfx3dstate_clear_params;
namespace dss = layout::gen7::depth_stencil_state;
namespace cc = layout::gen7::color_calc_state;
namespace cmp = layout::gen7::gfx3d_compare_function;
namespace sop = layout::gen7::gfx3d_stencil_operation;

static_assert(db::kDwords == 7 && db::kHeader == 0x78050000u && layout::gen75::gfx3dstate_depth_buffer::kDwords == 7);
static_assert(hz::kDwords == 3 && hz::kHeader == 0x78070000u && sb::kDwords == 3 && sb::kHeader == 0x78060000u && cp::kDwords == 3);
static_assert(sbh::kStencilBufferEnable.mask() == (1u << 31) && sbh::kSurfacePitch.mask() == sb::kSurfacePitch.mask());
static_assert(db::kSurfaceFormat_D32Float == static_cast<uint32_t>(DepthFormat::D32Float) &&
              db::kSurfaceFormat_D24UnormX8Uint == static_cast<uint32_t>(DepthFormat::D24UnormX8) &&
              db::kSurfaceFormat_D16Unorm == static_cast<uint32_t>(DepthFormat::D16Unorm));
static_assert(dss::kDwords == 3 && cc::kDwords == 6 && cmp::kAlways == 0 && cmp::kNever == 1 && sop::kReplace == 2);

constexpr uint32_t dw0(uint32_t header, uint32_t dwords, uint32_t bias) { return header | (dwords - bias); }
constexpr uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }
bool aligned_4k(uint32_t a) { return (a & 0xfffu) == 0; }

// A float in [0, 1] as an n-bit unsigned normalized value, from its bit pattern (round to nearest; clamped; NaN and negatives 0).
uint32_t unorm_of_float_bits(uint32_t bits, uint32_t n) {
  const uint32_t max = (1u << n) - 1u;
  if ((bits & 0x80000000u) != 0) return 0;                       // negative (and -0, and negative NaN)
  if ((bits & 0x7f800000u) == 0x7f800000u) return (bits & 0x7fffffu) != 0 ? 0 : max;   // NaN 0, +inf max
  if (bits >= 0x3f800000u) return max;                           // >= 1.0
  const uint32_t exponent = bits >> 23;
  const uint64_t mantissa = exponent == 0 ? (bits & 0x7fffffu) : ((bits & 0x7fffffu) | 0x800000u);
  // value = mantissa x 2^(e - 150) (denormals: e = 1); result = round(value x max).
  const uint32_t shift = 150u - (exponent == 0 ? 1u : exponent);   // >= 24 since value < 1
  if (shift >= 64) return 0;
  const uint64_t product = mantissa * max;
  return static_cast<uint32_t>((product + (uint64_t{1} << (shift - 1))) >> shift);
}

uint32_t surface_type(SurfaceDim dim) {
  switch (dim) {
    case SurfaceDim::D1: return db::kSurfaceType_Surftype1d;
    case SurfaceDim::D3: return db::kSurfaceType_Surftype3d;
    case SurfaceDim::D2:
    case SurfaceDim::Cube: return db::kSurfaceType_Surftype2d;   // a cube is bound as a 2D array of its faces
  }
  return db::kSurfaceType_Surftype2d;
}

// Commits `local` to `writer` when it all fits.
[[nodiscard]] MemStatus commit(intel_mem::IntelMemCommandWriter& writer, const intel_mem::IntelMemCommandWriter& local) {
  if (!local.ok() || !writer.room(local.count())) [[unlikely]] return MemStatus::NoSpace;
  if (!writer.emit(ArrayView<const uint32_t>(local.written()))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

}  // namespace

MemStatus plan_hiz(const SurfaceLayout& depth, HizLayout* out) {
  if (depth.tiling != SurfaceTiling::Y || depth.width_px == 0 || depth.height_px == 0) [[unlikely]] return MemStatus::BadArgument;
  if (depth.width_px > UINT32_MAX - 128) [[unlikely]] return MemStatus::BadArgument;
  // A block of 8 x 4 pixels is 8 bytes across and 2 rows down of the 128-byte x 32-row tile (16 x 16 blocks per tile).
  out->pitch = align_up(align_up(depth.width_px, 8), 128);
  out->rows = align_up((depth.height_px + 3) / 4 * 2, 32);
  out->size = uint64_t{out->pitch} * out->rows;
  return MemStatus::Ok;
}

uint32_t depth_clear_value(DepthFormat format, uint32_t float_bits) {
  switch (format) {
    case DepthFormat::D32Float: return float_bits;
    case DepthFormat::D24UnormX8: return unorm_of_float_bits(float_bits, 24);
    case DepthFormat::D16Unorm: return unorm_of_float_bits(float_bits, 16);
  }
  return 0;
}

MemStatus emit_depth_binding(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control, const Gen7Variant& variant,
                             const DepthView& view, const DepthBuffer& depth, const StencilBuffer& stencil, const DepthClearValue& clear) {
  // Checks.
  if (view.width == 0 || view.height == 0 || view.depth == 0 || view.layer_count == 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t slices = view.dim == SurfaceDim::Cube ? (view.depth > kMaxSurfaceDepth / 6 ? 0u : view.depth * 6) : view.depth;
  if (slices == 0 || view.first_layer >= slices || view.layer_count > slices - view.first_layer) [[unlikely]] return MemStatus::BadArgument;
  if (!db::kWidth.fits(view.width - 1) || !db::kHeight.fits(view.height - 1) || !db::kDepth.fits(slices - 1) || !db::kLod.fits(view.lod) ||
      !db::kMinimumArrayElement.fits(view.first_layer) || !db::kRenderTargetViewExtent.fits(view.layer_count - 1)) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (depth.present) {
    if (depth.layout == nullptr || depth.layout->tiling != SurfaceTiling::Y || !aligned_4k(depth.address) || !db::kMocs.fits(depth.mocs) ||
        depth.layout->hw_pitch == 0 || !db::kSurfacePitch.fits(depth.layout->hw_pitch - 1)) [[unlikely]] {
      return MemStatus::BadArgument;
    }
    if (depth.hiz && (!aligned_4k(depth.hiz_address) || depth.hiz_layout.pitch == 0 || !hz::kSurfacePitch.fits(depth.hiz_layout.pitch - 1) ||
                      !hz::kMocs.fits(depth.hiz_mocs))) [[unlikely]] {
      return MemStatus::BadArgument;
    }
  } else if (depth.hiz) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (stencil.present && (stencil.layout == nullptr || stencil.layout->tiling != SurfaceTiling::W || !aligned_4k(stencil.address) ||
                          stencil.layout->hw_pitch == 0 || !sb::kSurfacePitch.fits(stencil.layout->hw_pitch - 1) || !sb::kMocs.fits(stencil.mocs)))
      [[unlikely]] {
    return MemStatus::BadArgument;
  }

  uint32_t staging[kDepthBindingDwords];
  intel_mem::IntelMemCommandWriter w{ArrayView<uint32_t>(staging)};
  IntelGen7PipeControl counter = pipe_control;
  // Three PIPE_CONTROLs: depth stall; depth cache flush; depth stall.
  static constexpr uint32_t kSyncs[] = {pc::kDepthStall, pc::kDepthCacheFlush, pc::kDepthStall};
  for (const uint32_t flags : kSyncs) {
    const MemStatus s = counter.emit(w, PipeControlRequest{flags});
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }

  const uint32_t type = depth.present ? surface_type(view.dim) : static_cast<uint32_t>(db::kSurfaceType_SurftypeNull);
  const uint32_t format = static_cast<uint32_t>(depth.present ? depth.format : DepthFormat::D16Unorm);
  const uint32_t depth_cmd[db::kDwords] = {
      dw0(db::kHeader, db::kDwords, db::kBias),
      db::kSurfacePitch.place(depth.present ? depth.layout->hw_pitch - 1 : 0) | db::kSurfaceFormat.place(format) |
          db::kHierarchicalDepthBufferEnable.place(depth.present && depth.hiz ? 1 : 0) |
          db::kStencilWriteEnable.place(stencil.present && stencil.write ? 1 : 0) |
          db::kDepthWriteEnable.place(depth.present && depth.write ? 1 : 0) | db::kSurfaceType.place(type),
      depth.present ? depth.address : 0,
      db::kLod.place(view.lod) | db::kWidth.place(view.width - 1) | db::kHeight.place(view.height - 1),
      db::kMocs.place(depth.present ? depth.mocs : 0) | db::kMinimumArrayElement.place(view.first_layer) | db::kDepth.place(slices - 1),
      0,
      db::kRenderTargetViewExtent.place(view.layer_count - 1)};
  const bool hiz = depth.present && depth.hiz;
  const uint32_t hiz_cmd[hz::kDwords] = {
      dw0(hz::kHeader, hz::kDwords, hz::kBias),
      hiz ? (hz::kSurfacePitch.place(depth.hiz_layout.pitch - 1) | hz::kMocs.place(depth.hiz_mocs)) : 0u,
      hiz ? depth.hiz_address : 0u};
  uint32_t stencil_dw1 = 0;
  if (stencil.present) {
    stencil_dw1 = sb::kSurfacePitch.place(stencil.layout->hw_pitch - 1) | sb::kMocs.place(stencil.mocs);
    if (variant.hsw()) stencil_dw1 |= sbh::kStencilBufferEnable.place(1);
  }
  const uint32_t stencil_cmd[sb::kDwords] = {dw0(sb::kHeader, sb::kDwords, sb::kBias), stencil_dw1, stencil.present ? stencil.address : 0};
  const uint32_t clear_cmd[cp::kDwords] = {dw0(cp::kHeader, cp::kDwords, cp::kBias), clear.value,
                                           cp::kDepthClearValueValid.place(clear.valid ? 1 : 0)};
  if (!w.emit(ArrayView<const uint32_t>(depth_cmd)) || !w.emit(ArrayView<const uint32_t>(hiz_cmd)) ||
      !w.emit(ArrayView<const uint32_t>(stencil_cmd)) || !w.emit(ArrayView<const uint32_t>(clear_cmd))) [[unlikely]] {
    return MemStatus::NoSpace;
  }
  const MemStatus c = commit(writer, w);
  if (c != MemStatus::Ok) [[unlikely]] return c;
  pipe_control = counter;
  return MemStatus::Ok;
}

MemStatus plan_hiz_op(HizOp op, uint32_t level_width, uint32_t level_height, uint8_t stencil_mask, uint8_t stencil_value,
                      HizOpState* out) {
  if (level_width == 0 || level_height == 0 || level_width > kMaxSurfaceDimension || level_height > kMaxSurfaceDimension) [[unlikely]]
    return MemStatus::BadArgument;
  if (stencil_mask != 0 && op != HizOp::DepthClear) [[unlikely]] return MemStatus::BadArgument;
  *out = HizOpState{};
  out->x1 = align_up(level_width, 8);
  out->y1 = align_up(level_height, 4);
  uint32_t* s = out->depth_stencil;
  s[2] = dss::kDepthBufferWriteEnable.place(1);
  switch (op) {
    case HizOp::DepthClear:
      out->wm_bits = kWmDepthBufferClear;
      if (stencil_mask != 0) {
        s[0] = dss::kStencilTestEnable.place(1) | dss::kStencilTestFunction.place(cmp::kAlways) |
               dss::kStencilPassDepthPassOp.place(sop::kReplace) | dss::kStencilBufferWriteEnable.place(1);
        s[1] = dss::kStencilWriteMask.place(stencil_mask) | dss::kStencilTestMask.place(0xff);
        out->color_calc[0] = cc::kStencilReferenceValue.place(stencil_value);
      }
      break;
    case HizOp::DepthResolve:
      out->wm_bits = kWmDepthBufferResolve;
      s[2] |= dss::kDepthTestEnable.place(1) | dss::kDepthTestFunction.place(cmp::kNever);
      break;
    case HizOp::HizResolve:
      out->wm_bits = kWmHizResolve;
      break;
  }
  return MemStatus::Ok;
}

MemStatus emit_hiz_op(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control, const Gen7Variant& variant,
                      const ScratchTarget& scratch, uint32_t samples, const DepthView& view, const DepthBuffer& depth,
                      const StencilBuffer& stencil, const DepthClearValue& clear, const HizOpState& state, const HizOpPlacement& placement) {
  if (!depth.present || !depth.hiz || state.wm_bits == 0) [[unlikely]] return MemStatus::BadArgument;
  // Stencil is written only by a depth clear that clears it too.
  const bool stencil_clear = state.wm_bits == kWmDepthBufferClear && (state.depth_stencil[0] & dss::kStencilTestEnable.mask()) != 0;
  if (stencil_clear && !stencil.present) [[unlikely]] return MemStatus::BadArgument;

  DepthView one = view;
  one.layer_count = 1;
  DepthBuffer d = depth;
  d.write = true;
  StencilBuffer st = stencil;
  st.write = stencil_clear;

  uint32_t staging[kHizOpMaxDwords];
  intel_mem::IntelMemCommandWriter w{ArrayView<uint32_t>(staging)};
  IntelGen7PipeControl counter = pipe_control;
  MemStatus s = emit_depth_binding(w, counter, variant, one, d, st, clear);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  RectDraw r;
  r.x0 = 0;
  r.y0 = 0;
  r.x1 = state.x1;
  r.y1 = state.y1;
  r.samples = samples;
  r.vertex_address = placement.vertex_address;
  r.vertex_mocs = placement.vertex_mocs;
  r.depth_stencil_state = placement.depth_stencil_state;
  r.color_calc_state = placement.color_calc_state;
  r.blend_state = placement.blend_state;
  r.sf_depth_format = depth.format;
  r.wm_bits = state.wm_bits;
  r.gs_was_enabled = placement.gs_was_enabled;
  s = emit_rect_draw(w, counter, variant, scratch, r);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  // The result reaches memory before anything reads it.
  s = counter.emit(w, PipeControlRequest{pc::kDepthCacheFlush | pc::kDepthStall | pc::kCsStall});
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const MemStatus c = commit(writer, w);
  if (c != MemStatus::Ok) [[unlikely]] return c;
  pipe_control = counter;
  return MemStatus::Ok;
}

MemStatus IntelGen7HizState::reset(uint32_t levels, uint32_t slices) {
  if (levels == 0 || levels > kMaxSurfaceLevels || slices == 0 || slices > kMaxSlices) [[unlikely]] return MemStatus::BadArgument;
  levels_ = levels;
  slices_ = slices;
  for (uint64_t& word : needs_depth_resolve_) word = 0;
  // A new surface's HiZ holds nothing meaningful: stale until a HiZ resolve or a depth clear.
  for (uint64_t& word : hiz_stale_) word = ~uint64_t{0};
  return MemStatus::Ok;
}

bool IntelGen7HizState::index(uint32_t level, uint32_t slice, uint32_t* bit) const {
  if (level >= levels_ || slice >= slices_) [[unlikely]] return false;
  *bit = level * slices_ + slice;
  return true;
}

void IntelGen7HizState::rendered_with_hiz(uint32_t level, uint32_t slice) {
  uint32_t b = 0;
  if (!index(level, slice, &b)) [[unlikely]] return;
  needs_depth_resolve_[b / 64] |= uint64_t{1} << (b % 64);
  hiz_stale_[b / 64] &= ~(uint64_t{1} << (b % 64));
}

void IntelGen7HizState::written_without_hiz(uint32_t level, uint32_t slice) {
  uint32_t b = 0;
  if (!index(level, slice, &b)) [[unlikely]] return;
  needs_depth_resolve_[b / 64] &= ~(uint64_t{1} << (b % 64));
  hiz_stale_[b / 64] |= uint64_t{1} << (b % 64);
}

void IntelGen7HizState::resolved_depth(uint32_t level, uint32_t slice) {
  uint32_t b = 0;
  if (!index(level, slice, &b)) [[unlikely]] return;
  needs_depth_resolve_[b / 64] &= ~(uint64_t{1} << (b % 64));
}

void IntelGen7HizState::resolved_hiz(uint32_t level, uint32_t slice) {
  uint32_t b = 0;
  if (!index(level, slice, &b)) [[unlikely]] return;
  hiz_stale_[b / 64] &= ~(uint64_t{1} << (b % 64));
}

bool IntelGen7HizState::needs(uint32_t level, uint32_t slice, Use use, HizOp* op) const {
  uint32_t b = 0;
  if (!index(level, slice, &b)) [[unlikely]] return false;
  const uint64_t bit = uint64_t{1} << (b % 64);
  if (use == Use::RenderWithHiz) {
    if ((hiz_stale_[b / 64] & bit) == 0) return false;
    *op = HizOp::HizResolve;
    return true;
  }
  if ((needs_depth_resolve_[b / 64] & bit) == 0) return false;
  *op = HizOp::DepthResolve;
  return true;
}

}  // namespace hardware::intel_gen7
