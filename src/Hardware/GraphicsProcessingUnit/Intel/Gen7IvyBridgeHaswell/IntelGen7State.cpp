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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7State.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

namespace ps = layout::gen7::pipeline_select;
namespace sba = layout::gen7::state_base_address;
namespace prim = layout::gen7::gfx3dprimitive;
namespace sip = layout::gen7::state_sip;
namespace aa = layout::gen7::gfx3dstate_aa_line_parameters;
namespace stipple = layout::gen7::gfx3dstate_poly_stipple_offset;
namespace rect = layout::gen7::gfx3dstate_drawing_rectangle;

static_assert(ps::kDwords == 1 && ps::kBias == 1 && ps::kHeader == 0x69040000u);
static_assert(ps::kPipelineSelection_3d == 0 && ps::kPipelineSelection_Media == 1 && ps::kPipelineSelection_Gpgpu == 2);
static_assert(sba::kDwords == 10 && sba::kHeader == 0x61010000u);
static_assert(layout::gen75::state_base_address::kDwords == 10 &&
              layout::gen75::state_base_address::kInstructionAccessUpperBound.mask() == sba::kInstructionAccessUpperBound.mask());
static_assert(prim::kDwords == 7 && prim::kHeader == 0x7b000000u && layout::gen75::gfx3dprimitive::kDwords == 7);
static_assert(sip::kDwords == 2 && aa::kDwords == 3 && stipple::kDwords == 2 && rect::kDwords == 4);
static_assert(layout::gen7::instpm::kConstantBufferAddressOffsetDisable.mask() == (1u << 6));

constexpr uint32_t dw0(uint32_t header, uint32_t dwords, uint32_t bias) { return header | (dwords - bias); }

constexpr uint32_t kFlushBits = pc::kRenderTargetFlush | pc::kDepthCacheFlush | pc::kDcFlush;
constexpr uint32_t kInvalidateBits =
    pc::kTextureCacheInvalidate | pc::kConstantCacheInvalidate | pc::kStateCacheInvalidate | pc::kInstructionCacheInvalidate;

PipeControlRequest scratch_write(uint32_t flags, const ScratchTarget& scratch) {
  PipeControlRequest r;
  r.flags = flags;
  r.post = PostSync::WriteImmediate;
  r.address = scratch.address;
  r.ggtt = scratch.ggtt;
  return r;
}

bool aligned_4k(uint32_t address) { return (address & 0xfffu) == 0; }

bool base_ok(const StateBase& b) { return aligned_4k(b.address) && sba::kGeneralStateMocs.fits(b.mocs); }

uint32_t base_dword(const StateBase& b) {
  return (b.address & 0xfffff000u) | sba::kGeneralStateMocs.place(b.mocs) | (b.modify ? 1u : 0u);
}

uint32_t bound_dword(const StateBound& b) { return (b.bound & 0xfffff000u) | (b.modify ? 1u : 0u); }

// Writes `local` to `writer` if it fits.
[[nodiscard]] MemStatus commit(intel_mem::IntelMemCommandWriter& writer, const intel_mem::IntelMemCommandWriter& local) {
  if (!local.ok() || !writer.room(local.count())) [[unlikely]] return MemStatus::NoSpace;
  if (!writer.emit(ArrayView<const uint32_t>(local.written()))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

}  // namespace

MemStatus IntelGen7StateEmitter::select_into(intel_mem::IntelMemCommandWriter& w, IntelGen7PipeControl& counter, Pipeline pipeline) const {
  MemStatus s = counter.emit(w, PipeControlRequest{kFlushBits | pc::kCsStall});
  if (s != MemStatus::Ok) [[unlikely]] return s;
  s = counter.emit(w, PipeControlRequest{kInvalidateBits});
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (!w.emit(dw0(ps::kHeader, ps::kDwords, ps::kBias) | ps::kPipelineSelection.place(static_cast<uint32_t>(pipeline)))) [[unlikely]]
    return MemStatus::NoSpace;
  if (pipeline == Pipeline::ThreeD && !variant_.hsw()) {
    // One primitive must pass after selecting 3D before the state is reliable (Ivy Bridge, Bay Trail).
    s = counter.emit(w, scratch_write(pc::kCsStall, scratch_));
    if (s != MemStatus::Ok) [[unlikely]] return s;
    const uint32_t primitive[prim::kDwords] = {
        dw0(prim::kHeader, prim::kDwords, prim::kBias),
        prim::kPrimitiveTopologyType.place(layout::gen7::gfx3d_prim_topo_type::kPointlist) |
            prim::kVertexAccessType.place(prim::kVertexAccessType_Sequential),
        0,   // vertex count per instance
        0,   // start vertex
        1,   // instance count
        0,   // start instance
        0};  // base vertex
    if (!w.emit(ArrayView<const uint32_t>(primitive))) [[unlikely]] return MemStatus::NoSpace;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen7StateEmitter::pipeline_select(intel_mem::IntelMemCommandWriter& writer, Pipeline pipeline) {
  if (pipeline == Pipeline::Unknown) [[unlikely]] return MemStatus::BadArgument;
  if (pipeline == pipeline_) return MemStatus::Ok;
  uint32_t staging[64];
  intel_mem::IntelMemCommandWriter local{ArrayView<uint32_t>(staging)};
  IntelGen7PipeControl counter = pipe_control_;
  const MemStatus s = select_into(local, counter, pipeline);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const MemStatus c = commit(writer, local);
  if (c != MemStatus::Ok) [[unlikely]] return c;
  pipe_control_ = counter;
  pipeline_ = pipeline;
  return MemStatus::Ok;
}

MemStatus IntelGen7StateEmitter::base_address_into(intel_mem::IntelMemCommandWriter& w, IntelGen7PipeControl& counter,
                                                   const BaseAddresses& b) const {
  const StateBase* const bases[] = {&b.general, &b.surface, &b.dynamic, &b.indirect, &b.instruction};
  for (const StateBase* base : bases)
    if (!base_ok(*base)) [[unlikely]] return MemStatus::BadArgument;
  const StateBound* const bounds[] = {&b.general_bound, &b.dynamic_bound, &b.indirect_bound, &b.instruction_bound};
  for (const StateBound* bound : bounds)
    if (!aligned_4k(bound->bound)) [[unlikely]] return MemStatus::BadArgument;
  if (!sba::kStatelessDataPortAccessMocs.fits(b.stateless_mocs)) [[unlikely]] return MemStatus::BadArgument;

  // Before: flushes as an end-of-pipe sync (CS stall with a post-sync write).
  MemStatus s = counter.emit(w, scratch_write(kFlushBits | pc::kCsStall, scratch_));
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint32_t command[sba::kDwords] = {dw0(sba::kHeader, sba::kDwords, sba::kBias),
                                          base_dword(b.general) | sba::kStatelessDataPortAccessMocs.place(b.stateless_mocs),
                                          base_dword(b.surface),
                                          base_dword(b.dynamic),
                                          base_dword(b.indirect),
                                          base_dword(b.instruction),
                                          bound_dword(b.general_bound),
                                          bound_dword(b.dynamic_bound),
                                          bound_dword(b.indirect_bound),
                                          bound_dword(b.instruction_bound)};
  if (!w.emit(ArrayView<const uint32_t>(command))) [[unlikely]] return MemStatus::NoSpace;
  // After: the invalidates, also as an end-of-pipe sync.
  return counter.emit(w, scratch_write(kInvalidateBits | pc::kCsStall, scratch_));
}

MemStatus IntelGen7StateEmitter::state_base_address(intel_mem::IntelMemCommandWriter& writer, const BaseAddresses& bases) {
  uint32_t staging[64];
  intel_mem::IntelMemCommandWriter local{ArrayView<uint32_t>(staging)};
  IntelGen7PipeControl counter = pipe_control_;
  const MemStatus s = base_address_into(local, counter, bases);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const MemStatus c = commit(writer, local);
  if (c != MemStatus::Ok) [[unlikely]] return c;
  pipe_control_ = counter;
  if (bases.surface.modify) dirty_ |= dirty::kBindingTables;
  if (bases.dynamic.modify) dirty_ |= dirty::kDynamicPointers;
  return MemStatus::Ok;
}

MemStatus IntelGen7StateEmitter::l3_config(intel_mem::IntelMemCommandWriter& writer, uint32_t index) {
  const ArrayView<const doc::L3Config> configs = l3_configs(variant_);
  if (index >= configs.size()) [[unlikely]] return MemStatus::BadArgument;
  return emit_l3_config(writer, pipe_control_, variant_, configs[index]);
}

MemStatus IntelGen7StateEmitter::push_constants(intel_mem::IntelMemCommandWriter& writer, const PushConstantAllocation& allocation) {
  const MemStatus s = emit_push_constants(writer, pipe_control_, variant_, allocation, scratch_);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  dirty_ |= dirty::kConstants;
  return MemStatus::Ok;
}

MemStatus IntelGen7StateEmitter::context_startup(intel_mem::IntelMemCommandWriter& writer, const StartupOptions& options) {
  const ArrayView<const doc::L3Config> configs = l3_configs(variant_);
  if (options.l3_config >= configs.size()) [[unlikely]] return MemStatus::BadArgument;
  if (!options.compute_only) {
    const MemStatus checked = check_push_constants(variant_, options.push);
    if (checked != MemStatus::Ok) [[unlikely]] return checked;
  }

  uint32_t staging[kStartupMaxDwords];
  intel_mem::IntelMemCommandWriter local{ArrayView<uint32_t>(staging)};
  IntelGen7PipeControl counter = pipe_control_;
  const Pipeline pipeline = options.compute_only ? Pipeline::Gpgpu : Pipeline::ThreeD;
  // 1. PIPELINE_SELECT (always: a new context's selection is unknown).
  MemStatus s = select_into(local, counter, pipeline);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (options.compute_only) {
    s = emit_l3_config(local, counter, variant_, configs[options.l3_config]);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  } else {
    // 2. STATE_SIP 0: no system routine.
    bool ok = local.emit(dw0(sip::kHeader, sip::kDwords, sip::kBias)) && local.emit(sip::kSystemInstructionPointer.place(0));
    if (!ok) [[unlikely]] return MemStatus::NoSpace;
    // 3. The L3 configuration.
    s = emit_l3_config(local, counter, variant_, configs[options.l3_config]);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    // 4. Ivy Bridge, Bay Trail: 3DSTATE_CONSTANT buffer addresses absolute (INSTPM masked-enable bit 6).
    if (!variant_.hsw()) {
      ok = local.emit(mi::kLoadRegisterImm | 1) && local.emit(reg::kInstpm) &&
           local.emit(masked_bit_enable(layout::gen7::instpm::kConstantBufferAddressOffsetDisable.mask()));
      if (!ok) [[unlikely]] return MemStatus::NoSpace;
    }
    // 5. Anti-aliased line parameters and the polygon stipple offset, zero.
    ok = local.emit(dw0(aa::kHeader, aa::kDwords, aa::kBias)) && local.emit(0) && local.emit(0) &&
         local.emit(dw0(stipple::kHeader, stipple::kDwords, stipple::kBias)) && local.emit(0);
    if (!ok) [[unlikely]] return MemStatus::NoSpace;
    // 6. The push-constant allocation.
    s = emit_push_constants(local, counter, variant_, options.push, scratch_);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    // 7. The drawing rectangle, when asked for.
    if (options.drawing_rectangle) {
      ok = local.emit(dw0(rect::kHeader, rect::kDwords, rect::kBias)) &&
           local.emit(rect::kClippedDrawingRectangleXMin.place(0) | rect::kClippedDrawingRectangleYMin.place(0)) &&
           local.emit(rect::kClippedDrawingRectangleXMax.place(0xffff) | rect::kClippedDrawingRectangleYMax.place(0xffff)) &&
           local.emit(rect::kDrawingRectangleOriginX.place(0) | rect::kDrawingRectangleOriginY.place(0));
      if (!ok) [[unlikely]] return MemStatus::NoSpace;
    }
  }
  const MemStatus c = commit(writer, local);
  if (c != MemStatus::Ok) [[unlikely]] return c;
  pipe_control_ = counter;
  pipeline_ = pipeline;
  if (!options.compute_only) dirty_ |= dirty::kConstants;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
