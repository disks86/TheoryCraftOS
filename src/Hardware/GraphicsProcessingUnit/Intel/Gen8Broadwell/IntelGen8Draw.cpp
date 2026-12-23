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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Draw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

namespace hardware::intel_gen8 {
namespace {

constexpr uint64_t kAddressLimit = 1ull << 48;
constexpr uint32_t kFloatOne = 0x3f800000u, kFloatMinusZero = 0x80000000u;

constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr bool is_pow2(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

MemStatus put(IntelMemCommandWriter& w, ArrayView<const uint32_t> d) { return w.emit(d) ? MemStatus::Ok : MemStatus::NoSpace; }

// log2 of a sample count of 1, 2, 4 or 8; false otherwise.
bool sample_log2(uint32_t samples, uint32_t* out) {
  if (samples == 0 || samples > 8 || !is_pow2(samples)) [[unlikely]] return false;
  *out = static_cast<uint32_t>(__builtin_ctz(samples));
  return true;
}

bool depth_stencil_ok(const Gen8DepthStencil& s) {
  if (s.mocs == 0 || s.mocs > 0x7f) [[unlikely]] return false;
  const Gen8DepthBuffer& d = s.depth;
  if (d.type != Gen8SurfaceType::Null) {
    const bool format_ok = d.format == Gen8DepthFormat::D32Float || d.format == Gen8DepthFormat::D24UnormX8 || d.format == Gen8DepthFormat::D16Unorm;
    const bool type_ok = d.type == Gen8SurfaceType::Surface1D || d.type == Gen8SurfaceType::Surface2D ||
                         d.type == Gen8SurfaceType::Surface3D || d.type == Gen8SurfaceType::Cube;
    if (!format_ok || !type_ok) [[unlikely]] return false;
    if (d.width == 0 || d.width > (1u << 14) || d.height == 0 || d.height > (1u << 14)) [[unlikely]] return false;
    if (d.depth == 0 || d.depth > (1u << 11) || d.minimum_array_element >= (1u << 11) || d.lod > 15) [[unlikely]] return false;
    if (d.pitch == 0 || d.pitch > (1u << 18) || d.address >= kAddressLimit || d.qpitch >= (1u << 15)) [[unlikely]] return false;
    if (d.hiz && (d.hiz_pitch == 0 || d.hiz_pitch > (1u << 17) || d.hiz_address >= kAddressLimit || d.hiz_qpitch >= (1u << 15))) [[unlikely]]
      return false;
  } else if (d.hiz || d.depth_write) [[unlikely]] {
    return false;
  }
  const Gen8StencilBuffer& st = s.stencil;
  if (st.enabled && (st.pitch == 0 || st.pitch > (1u << 16) || st.address >= kAddressLimit || st.qpitch >= (1u << 15))) [[unlikely]] return false;
  if (!st.enabled && st.write) [[unlikely]] return false;
  return true;
}

void depth_stencil_dwords(const Gen8DepthStencil& s, uint32_t (&o)[kDepthStencilDwords]) {
  for (uint32_t& x : o) x = 0;
  const Gen8DepthBuffer& d = s.depth;
  uint32_t* db = &o[0];
  db[0] = cmd::k3dstateDepthBuffer;
  if (d.type == Gen8SurfaceType::Null) {
    db[1] = (uint32_t{7} << 29) | (uint32_t{static_cast<uint8_t>(Gen8DepthFormat::D32Float)} << 18) | (s.stencil.write ? 1u << 27 : 0u);
    db[5] = s.mocs;
  } else {
    db[1] = (uint32_t{static_cast<uint8_t>(d.type)} << 29) | (d.depth_write ? 1u << 28 : 0u) | (s.stencil.write ? 1u << 27 : 0u) |
            (d.hiz ? 1u << 22 : 0u) | (uint32_t{static_cast<uint8_t>(d.format)} << 18) | (d.pitch - 1);
    db[2] = lo(d.address);
    db[3] = hi(d.address);
    db[4] = ((d.height - 1) << 18) | ((d.width - 1) << 4) | d.lod;
    db[5] = ((d.depth - 1) << 21) | (d.minimum_array_element << 10) | s.mocs;
    db[7] = ((d.depth - 1) << 21) | d.qpitch;
  }
  uint32_t* hz = &o[8];
  hz[0] = cmd::k3dstateHierDepthBuffer;
  if (d.type != Gen8SurfaceType::Null && d.hiz) {
    hz[1] = (s.mocs << 25) | (d.hiz_pitch - 1);
    hz[2] = lo(d.hiz_address);
    hz[3] = hi(d.hiz_address);
    hz[4] = d.hiz_qpitch;
  }
  uint32_t* sb = &o[13];
  sb[0] = cmd::k3dstateStencilBuffer;
  if (s.stencil.enabled) {
    // W-tiled: two rows interleaved, so the field is twice the pitch from the width, minus one.
    sb[1] = (1u << 31) | (s.mocs << 22) | (2 * s.stencil.pitch - 1);
    sb[2] = lo(s.stencil.address);
    sb[3] = hi(s.stencil.address);
    sb[4] = s.stencil.qpitch;
  }
  uint32_t* cp = &o[18];
  cp[0] = cmd::k3dstateClearParams;
  cp[1] = s.clear_value_bits;
  cp[2] = s.clear_value_valid ? 1u : 0u;
}

}  // namespace

// ---------------------------------------------------------------- scratch
bool gen8_scratch_field(uint32_t bytes, uint32_t* field) {
  if (bytes < kScratchMinBytes || bytes > kScratchMaxBytes || !is_pow2(bytes)) [[unlikely]] return false;
  *field = static_cast<uint32_t>(__builtin_ctz(bytes)) - 10;
  return true;
}

bool gen8_scratch_buffer_bytes(uint32_t bytes_per_thread, uint32_t threads, uint64_t* total) {
  uint32_t field = 0;
  if (threads == 0 || !gen8_scratch_field(bytes_per_thread, &field)) [[unlikely]] return false;
  *total = uint64_t{bytes_per_thread} * threads;   // at most 2 MiB x 2^32: fits in 64 bits
  return true;
}

// ---------------------------------------------------------------- vertex and index buffers
bool gen8_vertex_buffer_state(const Gen8VertexBuffer& b, uint32_t (&d)[4]) {
  if (b.index >= kMaxVertexBuffers || b.pitch > kMaxVertexPitch || b.mocs == 0 || b.mocs > 0x7f || b.address >= kAddressLimit) [[unlikely]]
    return false;
  d[0] = (b.index << 26) | (b.mocs << 16) | (1u << 14) | (b.null ? 1u << 13 : 0u) | b.pitch;
  d[1] = lo(b.address);
  d[2] = hi(b.address);
  d[3] = b.size;
  return true;
}

MemStatus emit_vertex_buffers(IntelMemCommandWriter& w, ArrayView<const Gen8VertexBuffer> buffers) {
  if (buffers.size() == 0 || buffers.size() > kMaxVertexBuffers) [[unlikely]] return MemStatus::BadArgument;
  uint64_t seen = 0;
  for (const Gen8VertexBuffer& b : buffers) {
    uint32_t d[4];
    if (!gen8_vertex_buffer_state(b, d)) [[unlikely]] return MemStatus::BadArgument;
    if ((seen >> b.index) & 1u) [[unlikely]] return MemStatus::BadArgument;
    seen |= 1ull << b.index;
  }
  const uint64_t total = 1 + 4 * buffers.size();
  if (!w.room(total)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  // DW0 with the length of n buffers: total - 2.
  if (!w.emit((cmd::k3dstateVertexBuffers & ~0xffu) | static_cast<uint32_t>(total - 2))) [[unlikely]] return MemStatus::NoSpace;
  for (const Gen8VertexBuffer& b : buffers) {
    uint32_t d[4];
    (void)gen8_vertex_buffer_state(b, d);   // checked above
    if (MemStatus s = put(w, ArrayView<const uint32_t>(d)); s != MemStatus::Ok) [[unlikely]] return s;
  }
  return MemStatus::Ok;
}

MemStatus emit_index_buffer(IntelMemCommandWriter& w, Gen8IndexFormat format, uint32_t mocs, uint64_t address, uint32_t size) {
  const uint32_t f = static_cast<uint8_t>(format);
  if (f > 2 || mocs == 0 || mocs > 0x7f || address >= kAddressLimit) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t d[5] = {cmd::k3dstateIndexBuffer, (f << 8) | mocs, lo(address), hi(address), size};
  return put(w, ArrayView<const uint32_t>(d));
}

bool Gen8VfCacheTracker::bind(uint32_t slot, uint64_t address) {
  if (slot > kIndexSlot) [[unlikely]] return false;
  const uint16_t high = static_cast<uint16_t>((address >> 32) & 0xffffu);
  const uint64_t bit = 1ull << slot;
  const bool changed = (known_ & bit) == 0 || high_[slot] != high;
  high_[slot] = high;
  known_ |= bit;
  pending_ |= changed;
  return changed;
}

MemStatus Gen8VfCacheTracker::emit_if_needed(IntelMemCommandWriter& w, uint64_t scratch) {
  if (!pending_) return MemStatus::Ok;
  const MemStatus s = IntelGen8PipeControl::emit_checked(w, {pc::kVfCacheInvalidate | pc::kCsStall, 0, 0}, Gen8Pipeline::Render3D, scratch);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  pending_ = false;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- 3DPRIMITIVE
MemStatus emit_primitive(IntelMemCommandWriter& w, const Gen8Draw& d) {
  if (d.topology > 0x3f) [[unlikely]] return MemStatus::BadArgument;
  uint32_t o[7] = {};
  o[0] = cmd::k3dprimitive | (d.predicated ? 1u << 8 : 0u) | (d.indirect ? 1u << 10 : 0u);
  o[1] = d.topology | (d.indexed ? 1u << 8 : 0u) | (d.end_offset ? 1u << 9 : 0u);
  if (!d.indirect) {
    o[2] = d.vertex_count;
    o[3] = d.start_vertex;
    o[4] = d.instance_count;
    o[5] = d.start_instance;
    o[6] = static_cast<uint32_t>(d.base_vertex);
  }
  return put(w, ArrayView<const uint32_t>(o));
}

MemStatus emit_indirect_draw_parameters(IntelMemCommandWriter& w, uint64_t address, bool indexed) {
  if ((address & 3) != 0 || address > kAddressLimit - 20) [[unlikely]] return MemStatus::BadArgument;
  const intel_mem::IntelMemCommands c(800);
  const intel_mem::RegisterCommandFlags ppgtt{false, false};
  if (!w.room(indexed ? 5 * 4 : 4 * 4 + 3)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  MemStatus s = c.load_register_mem(w, reg::kGen73dprimVertexCount, address, ppgtt);
  if (s == MemStatus::Ok) s = c.load_register_mem(w, reg::kGen73dprimInstanceCount, address + 4, ppgtt);
  if (s == MemStatus::Ok) s = c.load_register_mem(w, reg::kGen73dprimStartVertex, address + 8, ppgtt);
  if (indexed) {
    if (s == MemStatus::Ok) s = c.load_register_mem(w, reg::kGen73dprimBaseVertex, address + 12, ppgtt);
    if (s == MemStatus::Ok) s = c.load_register_mem(w, reg::kGen73dprimStartInstance, address + 16, ppgtt);
  } else {
    if (s == MemStatus::Ok) s = c.load_register_mem(w, reg::kGen73dprimStartInstance, address + 12, ppgtt);
    if (s == MemStatus::Ok) s = c.load_register_imm(w, reg::kGen73dprimBaseVertex, 0);
  }
  return s;
}

// ---------------------------------------------------------------- depth, HiZ, stencil
MemStatus emit_depth_stencil(IntelMemCommandWriter& w, const Gen8DepthStencil& state) {
  if (!depth_stencil_ok(state)) [[unlikely]] return MemStatus::BadArgument;
  uint32_t d[kDepthStencilDwords];
  depth_stencil_dwords(state, d);
  return put(w, ArrayView<const uint32_t>(d));
}

void gen8_hiz_op_dwords(const Gen8HizOp& op, uint32_t (&d)[5]) {
  uint32_t log2 = 0;
  (void)sample_log2(op.samples, &log2);
  const bool clear = op.kind == Gen8HizOpKind::Clear;
  d[0] = cmd::k3dstateWmHzOp;
  d[1] = (clear && op.clear_stencil ? 1u << 31 : 0u) | (clear && op.clear_depth ? 1u << 30 : 0u) |
         (op.kind == Gen8HizOpKind::DepthResolve ? 1u << 28 : 0u) | (op.kind == Gen8HizOpKind::HizResolve ? 1u << 27 : 0u) |
         (clear && op.full_surface ? 1u << 25 : 0u) | (clear && op.clear_stencil ? uint32_t{op.stencil_value} << 16 : 0u) | (log2 << 13);
  d[2] = (op.y0 << 16) | op.x0;
  d[3] = (op.y1 << 16) | op.x1;
  d[4] = 0xffff;
}

MemStatus emit_hiz_op(IntelMemCommandWriter& w, const Gen8HizOp& op) {
  uint32_t log2 = 0;
  if (!sample_log2(op.samples, &log2) || (op.scratch & 7) != 0 || !depth_stencil_ok(op.buffers)) [[unlikely]] return MemStatus::BadArgument;
  const Gen8DepthBuffer& depth = op.buffers.depth;
  const bool clear = op.kind == Gen8HizOpKind::Clear;
  const bool depth_clear = clear && op.clear_depth;
  if (op.x0 >= op.x1 || op.y0 >= op.y1 || op.x1 > 0xffff || op.y1 > 0xffff) [[unlikely]] return MemStatus::BadArgument;
  if (clear && !op.clear_depth && !op.clear_stencil) [[unlikely]] return MemStatus::BadArgument;
  // Depth work needs the HiZ buffer; a stencil clear needs the stencil buffer.
  if ((depth_clear || !clear) && (depth.type == Gen8SurfaceType::Null || !depth.hiz)) [[unlikely]] return MemStatus::BadArgument;
  if (clear && op.clear_stencil && !op.buffers.stencil.enabled) [[unlikely]] return MemStatus::BadArgument;
  if (depth_clear) {
    // The clear value lies in [0, 1]: as float bits, +0 to 1.0 (positive floats order like integers) or -0.
    const uint32_t v = op.buffers.clear_value_bits;
    if (!op.buffers.clear_value_valid || (v > kFloatOne && v != kFloatMinusZero)) [[unlikely]] return MemStatus::BadArgument;
    if ((op.cc_viewport & 31) != 0) [[unlikely]] return MemStatus::BadArgument;
    // D16 partial clears at one sample cover whole 8x4 blocks from the buffer's top-left corner.
    if (depth.format == Gen8DepthFormat::D16Unorm && !op.full_surface && op.samples == 1 &&
        (((op.x0 | op.x1) & 7u) | ((op.y0 | op.y1) & 3u)) != 0) [[unlikely]]
      return MemStatus::BadArgument;
  }
  const uint64_t total = 2 + (depth_clear ? 2 : 0) + 2 + kDepthStencilDwords + 5 + 6 + 5;
  if (!w.room(total)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint32_t multisample[2] = {cmd::k3dstateMultisample, log2 << 1};
  MemStatus s = put(w, ArrayView<const uint32_t>(multisample));
  if (s == MemStatus::Ok && depth_clear) {
    const uint32_t viewport[2] = {cmd::k3dstateViewportStatePointersCc, op.cc_viewport};
    s = put(w, ArrayView<const uint32_t>(viewport));
  }
  if (s == MemStatus::Ok) {
    const uint32_t wm[2] = {cmd::k3dstateWm, 0};
    s = put(w, ArrayView<const uint32_t>(wm));
  }
  if (s == MemStatus::Ok) s = emit_depth_stencil(w, op.buffers);
  uint32_t hz[5];
  gen8_hiz_op_dwords(op, hz);
  if (s == MemStatus::Ok) s = put(w, ArrayView<const uint32_t>(hz));
  if (s == MemStatus::Ok) s = IntelGen8PipeControl::emit_checked(w, {pc::kWriteImmediate, op.scratch, 0}, Gen8Pipeline::Render3D, op.scratch);
  if (s == MemStatus::Ok) {
    const uint32_t zero[5] = {cmd::k3dstateWmHzOp, 0, 0, 0, 0};
    s = put(w, ArrayView<const uint32_t>(zero));
  }
  return s;
}

// ---------------------------------------------------------------- 16.3 PMA fix
bool gen8_pma_fix_wanted(const Gen8PmaState& s) {
  const bool kills = s.ps_kills | s.ps_omask | s.alpha_to_coverage | s.alpha_test;
  const bool writes = s.depth_write | s.stencil_write;
  return s.depth_buffer & s.hiz & s.depth_test & s.ps_valid & !s.ps_early_tests & !s.hiz_op & !s.force_thread_dispatch &
         (s.ps_computes_depth | (kills & writes));
}

MemStatus Gen8PmaFixTracker::update(IntelMemCommandWriter& w, bool wanted) {
  if (wanted == enabled_) return MemStatus::Ok;
  if (!w.room(6 + 3 + 6)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  MemStatus s = IntelGen8PipeControl::emit_checked(w, {pc::kCsStall | pc::kDepthCacheFlush | pc::kRenderTargetFlush, 0, 0}, Gen8Pipeline::Render3D, 0);
  if (s == MemStatus::Ok) {
    const uint32_t lri[3] = {hw::mi_lri_header(1, false), reg::kCacheMode1, wanted ? kSetValue : kClearValue};
    s = put(w, ArrayView<const uint32_t>(lri));
  }
  if (s == MemStatus::Ok)
    s = IntelGen8PipeControl::emit_checked(w, {pc::kDepthStall | pc::kDepthCacheFlush | pc::kRenderTargetFlush, 0, 0}, Gen8Pipeline::Render3D, 0);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  enabled_ = wanted;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen8
