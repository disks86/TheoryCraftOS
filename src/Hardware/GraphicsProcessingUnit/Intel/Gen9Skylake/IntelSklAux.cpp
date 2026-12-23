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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklAux.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacketBuilder.hpp"

namespace hardware::intel_skl {

using intel_mem::IntelMemCommands;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
namespace cmd = intel_mem::cmd;

namespace {

constexpr uint32_t kClearColorDword = 12;
constexpr uint32_t kSurfaceStateDwords = 16;
constexpr uint32_t kMaxRect = 16384;

uint32_t log2_u32(uint32_t v) { return v ? 31u - static_cast<uint32_t>(__builtin_clz(v)) : 0u; }
bool msaa_samples(uint32_t samples) { return samples == 2 || samples == 4 || samples == 8 || samples == 16; }
constexpr uint32_t align_down(uint32_t v, uint32_t a) { return v / a * a; }
constexpr uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }
bool rect_ok(const AuxRect& r) { return r.x0 < r.x1 && r.y0 < r.y1 && r.x1 <= kMaxRect && r.y1 <= kMaxRect; }

// Aligns outward to (ax, ay) and divides by (dx, dy).
void scale_outward(const AuxRect& in, uint32_t ax, uint32_t ay, uint32_t dx, uint32_t dy, AuxRect* out) {
  out->x0 = align_down(in.x0, ax) / dx;
  out->y0 = align_down(in.y0, ay) / dy;
  out->x1 = static_cast<uint32_t>(align_up(in.x1, ax) / dx);
  out->y1 = static_cast<uint32_t>(align_up(in.y1, ay) / dy);
}

constexpr uint32_t kStateInvalidate = cmd::kPipeControlFlushEnable | cmd::kPipeControlStateCacheInvalidate;

}  // namespace

uint32_t aux_mode_value(AuxKind kind) {
  switch (kind) {
    case AuxKind::HiZ: return kAuxHiz;
    case AuxKind::Mcs: return kAuxMcs;
    case AuxKind::CcsD: return kAuxCcsD;
    case AuxKind::CcsE: return kAuxCcsE;
    case AuxKind::None: break;
  }
  return kAuxNone;
}

bool ccs_block(uint32_t main_bits, uint32_t* width, uint32_t* height) {
  if (!width || !height) [[unlikely]] return false;
  switch (main_bits) {
    case 32: *width = 8, *height = 4; return true;
    case 64: *width = 4, *height = 4; return true;
    case 128: *width = 2, *height = 4; return true;
    default: return false;
  }
}

uint32_t mcs_element_bits(uint32_t samples) {
  switch (samples) {
    case 2:
    case 4: return 8;
    case 8: return 32;
    case 16: return 64;
    default: return 0;
  }
}

MemStatus aux_surface_desc(AuxKind kind, const SurfaceDesc& main, SurfaceDesc* out) {
  if (!out) [[unlikely]] return MemStatus::BadArgument;
  SurfaceDesc a;
  a.dim = main.dim;
  a.tiling = Tiling::Y;
  a.width = main.width;
  a.height = main.height;
  a.depth = main.depth;
  a.layers = main.layers;
  a.levels = main.levels;
  a.samples = 1;
  switch (kind) {
    case AuxKind::HiZ:
      if (main.usage != SurfaceUsage::Depth) [[unlikely]] return MemStatus::BadArgument;
      a.usage = SurfaceUsage::HiZ;
      a.element = ElementLayout{128, 8, 4};
      break;
    case AuxKind::Mcs:
      if (main.usage != SurfaceUsage::Color || !msaa_samples(main.samples)) [[unlikely]] return MemStatus::BadArgument;
      a.usage = SurfaceUsage::Mcs;
      a.element = ElementLayout{mcs_element_bits(main.samples), 1, 1};
      break;
    case AuxKind::CcsD:
    case AuxKind::CcsE: {
      uint32_t bw = 0, bh = 0;
      if (main.usage != SurfaceUsage::Color || main.samples != 1 || main.tiling != Tiling::Y ||
          main.element.block_width != 1 || main.element.block_height != 1 || !ccs_block(main.element.bits, &bw, &bh)) [[unlikely]]
        return MemStatus::BadArgument;
      a.usage = SurfaceUsage::Ccs;
      a.element = ElementLayout{2, bw, bh};
      break;
    }
    case AuxKind::None: return MemStatus::BadArgument;
  }
  *out = a;
  return MemStatus::Ok;
}

bool ccs_e_allowed(const format::FormatInfo& info, const SurfaceDesc& main, const SurfaceLayout& layout) {
  if ((info.caps & format::kCcsE) == 0 || main.samples != 1 || main.tiling != Tiling::Y || main.usage != SurfaceUsage::Color) return false;
  uint32_t bw = 0, bh = 0;
  if (!ccs_block(info.bpb, &bw, &bh)) return false;
  // A mip tail past slot 11 forbids lossless compression (11.2); the layout never uses one, the check keeps the rule explicit.
  return layout.mip_tail_start == kNoMipTail || layout.mip_tail_first_slot + (layout.levels - 1 - layout.mip_tail_start) <= 11;
}

uint64_t mcs_clear_value(uint32_t samples) {
  const uint32_t bits = mcs_element_bits(samples);
  if (bits == 0) return 0;
  if (samples == 2) return 0x3;   // bits 1:0 used, 7:2 reserved
  return bits == 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1;
}

uint64_t mcs_identity_value(uint32_t samples) {
  if (!msaa_samples(samples)) return 0;
  const uint32_t width = log2_u32(samples);
  uint64_t v = 0;
  for (uint32_t i = 0; i < samples; ++i) v |= uint64_t{i} << (i * width);
  return v;
}

MemStatus mcs_decode(uint32_t samples, uint64_t value, uint32_t sample, McsSample* kind, uint32_t* plane) {
  if (!kind || !plane || !msaa_samples(samples) || sample >= samples) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t width = log2_u32(samples);
  const uint64_t field_mask = (uint64_t{1} << width) - 1;
  const uint64_t used = samples == 16 ? ~uint64_t{0} : (uint64_t{1} << (samples * width)) - 1;
  if (value == mcs_clear_value(samples)) {
    *kind = McsSample::Clear;
    *plane = 0;
    return MemStatus::Ok;
  }
  // Bits above the fields (2x: 7:2, 8x: 31:24) must be zero.
  if ((value & ~used) != 0) [[unlikely]] return MemStatus::Invalid;
  const uint64_t f0 = value & field_mask;
  const uint64_t f = (value >> (sample * width)) & field_mask;
  if (f0 != 0) {
    // Some planes clear: all-ones fields are clear, the others name plane value - 1.
    if (f == field_mask) {
      *kind = McsSample::Clear;
      *plane = 0;
      return MemStatus::Ok;
    }
    if (f == 0) [[unlikely]] return MemStatus::Invalid;   // would name plane -1
    *kind = McsSample::Plane;
    *plane = static_cast<uint32_t>(f - 1);
    return MemStatus::Ok;
  }
  *kind = McsSample::Plane;
  *plane = static_cast<uint32_t>(f);
  return MemStatus::Ok;
}

bool ccs_value_allowed(uint32_t value, bool lossless) {
  switch (value) {
    case kCcsResolved:
    case kCcsClear: return true;
    case kCcsCompressed: return lossless;
    default: return false;
  }
}

MemStatus ccs_fast_clear_rect(uint32_t main_bits, const AuxRect& pixels, AuxRect* out) {
  uint32_t bw = 0, bh = 0;
  if (!out || !ccs_block(main_bits, &bw, &bh) || !rect_ok(pixels)) [[unlikely]] return MemStatus::BadArgument;
  scale_outward(pixels, 16 * bw, 16 * bh, 8 * bw, 8 * bh, out);
  return MemStatus::Ok;
}

MemStatus ccs_resolve_rect(uint32_t main_bits, const AuxRect& pixels, AuxRect* out) {
  uint32_t bw = 0, bh = 0;
  if (!out || !ccs_block(main_bits, &bw, &bh) || !rect_ok(pixels)) [[unlikely]] return MemStatus::BadArgument;
  scale_outward(pixels, 8 * bw, 16 * bh, 8 * bw, 16 * bh, out);
  return MemStatus::Ok;
}

MemStatus mcs_fast_clear_rect(uint32_t samples, const AuxRect& pixels, AuxRect* out) {
  if (!out || !msaa_samples(samples) || !rect_ok(pixels)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t dx = samples <= 4 ? 8 : (samples == 8 ? 2 : 1);
  const uint32_t dy = 2;
  scale_outward(pixels, 2 * dx, 2 * dy, dx, dy, out);
  return MemStatus::Ok;
}

MemStatus write_clear_color(ArrayView<uint32_t> state, const uint32_t (&rgba)[4]) {
  if (state.size() < kSurfaceStateDwords) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t i = 0; i < 4; ++i) state[kClearColorDword + i] = rgba[i];
  return MemStatus::Ok;
}

MemStatus write_depth_clear_value(ArrayView<uint32_t> state, uint32_t depth_float_bits) {
  if (state.size() < kSurfaceStateDwords) [[unlikely]] return MemStatus::BadArgument;
  state[kClearColorDword] = depth_float_bits;
  return MemStatus::Ok;
}

MemStatus emit_clear_color_update(const IntelMemCommands& commands, IntelMemCommandWriter& w, uint64_t state_address, const uint32_t (&rgba)[4],
                                  bool ggtt) {
  if ((state_address & 63) != 0) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t base = state_address + kClearColorDword * 4;
  const uint64_t rg = uint64_t{rgba[0]} | uint64_t{rgba[1]} << 32;
  const uint64_t ba = uint64_t{rgba[2]} | uint64_t{rgba[3]} << 32;
  PacketBuilder b(w);
  b.raw(commands.pipe_control(w, cmd::kPipeControlQwWrite, base, rg, ggtt));
  b.raw(commands.pipe_control(w, cmd::kPipeControlQwWrite, base + 8, ba, ggtt));
  b.raw(commands.pipe_control(w, kStateInvalidate));
  return b.status();
}

MemStatus emit_depth_clear_update(const IntelMemCommands& commands, IntelMemCommandWriter& w, uint64_t state_address, uint32_t depth_float_bits,
                                  bool ggtt) {
  if ((state_address & 63) != 0) [[unlikely]] return MemStatus::BadArgument;
  PacketBuilder b(w);
  b.raw(commands.store_dword(w, state_address + kClearColorDword * 4, depth_float_bits, ggtt));
  b.raw(commands.pipe_control(w, kStateInvalidate));
  return b.status();
}

MemStatus emit_aux_op_begin(const IntelMemCommands& commands, IntelMemCommandWriter& w) {
  return commands.pipe_control(w, cmd::kPipeControlRenderTargetCacheFlush | cmd::kPipeControlCsStall);
}

MemStatus emit_aux_op_end(const IntelMemCommands& commands, IntelMemCommandWriter& w) {
  return commands.pipe_control(w, cmd::kPipeControlRenderTargetCacheFlush | cmd::kPipeControlCsStall | cmd::kPipeControlTextureCacheInvalidate);
}

MemStatus emit_redescribe_flush(const IntelMemCommands& commands, IntelMemCommandWriter& w) {
  return commands.pipe_control(w, cmd::kPipeControlRenderTargetCacheFlush | cmd::kPipeControlTextureCacheInvalidate | cmd::kPipeControlCsStall);
}

MemStatus emit_hiz_op(const IntelMemCommands& commands, IntelMemCommandWriter& w, HizOp op, const AuxRect& rect, uint32_t samples,
                      uint64_t scratch_address, bool ggtt) {
  if (!rect_ok(rect) || (samples != 1 && !msaa_samples(samples)) || (scratch_address & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  using H = packet::State3dWmHzOp;
  PacketBuilder b(w);
  if (b.begin<H>()) {
    switch (op) {
      case HizOp::DepthClear: b.set(H::kDepthBufferClearEnable, 1); break;
      case HizOp::DepthResolve: b.set(H::kDepthBufferResolveEnable, 1); break;
      case HizOp::HizResolve: b.set(H::kHierarchicalDepthBufferResolveEnable, 1); break;
    }
    b.set(H::kNumberOfMultisamples, log2_u32(samples));
    b.set(H::kClearRectangleXMin, rect.x0);
    b.set(H::kClearRectangleYMin, rect.y0);
    b.set(H::kClearRectangleXMax, rect.x1);
    b.set(H::kClearRectangleYMax, rect.y1);
    b.set(H::kSampleMask, samples == 16 ? 0xFFFFu : (1u << samples) - 1);
  }
  b.raw(commands.pipe_control(w, cmd::kPipeControlQwWrite, scratch_address, 0, ggtt));
  b.zero<H>();
  return b.status();
}

bool hiz_sampling_allowed(uint32_t samples, bool hiz_covers_surface) { return samples == 1 && hiz_covers_surface; }
bool hiz_allowed(uint32_t levels) { return levels == 1; }

uint32_t astc_fix_void_extent_denormals(ArrayView<uint8_t> blocks, bool big_core) {
  if (!big_core) return 0;
  uint32_t changed = 0;
  const uint64_t count = blocks.size() / 16;
  for (uint64_t i = 0; i < count; ++i) {
    ArrayView<uint8_t> blk = blocks.subview(i * 16, 16);
    const uint32_t mode = uint32_t{blk[0]} | uint32_t{blk[1]} << 8;
    // A void-extent block has block-mode bits 8:0 = 0x1FC; bit 9 set is the HDR form, which the fix does not touch.
    if ((mode & 0x1FF) != 0x1FC || (mode & 0x200) != 0) continue;
    bool any = false;
    for (uint32_t c = 0; c < 4; ++c) {
      const uint32_t at = 8 + 2 * c;
      const uint32_t v = uint32_t{blk[at]} | uint32_t{blk[at + 1]} << 8;
      const bool denormal = (v & 0x7C00) == 0 && (v & 0x03FF) != 0;
      if (!denormal) continue;
      const uint32_t flushed = v & 0x8000;
      blk[at] = static_cast<uint8_t>(flushed);
      blk[at + 1] = static_cast<uint8_t>(flushed >> 8);
      any = true;
    }
    changed += any;
  }
  return changed;
}

}  // namespace hardware::intel_skl
