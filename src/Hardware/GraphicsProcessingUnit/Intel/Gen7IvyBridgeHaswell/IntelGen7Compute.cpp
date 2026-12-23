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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Compute.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"

namespace hardware::intel_gen7 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

namespace idd7 = layout::gen7::interface_descriptor_data;
namespace idd75 = layout::gen75::interface_descriptor_data;
namespace vfe7 = layout::gen7::media_vfe_state;
namespace vfe75 = layout::gen75::media_vfe_state;
namespace walker7 = layout::gen7::gpgpu_walker;
namespace curbe = layout::gen7::media_curbe_load;
namespace idload = layout::gen7::media_interface_descriptor_load;
namespace lrm = layout::gen7::mi_load_register_mem;
namespace lri = layout::gen7::mi_load_register_imm;
namespace pred = layout::gen7::mi_predicate;

// The fields that both generations place alike (checked so that one encoder serves both).
static_assert(vfe7::kGpgpuMode.dword == vfe75::kGpgpuMode.dword && vfe7::kGpgpuMode.shift == vfe75::kGpgpuMode.shift);
static_assert(vfe7::kMaximumNumberOfThreads.shift == vfe75::kMaximumNumberOfThreads.shift);
static_assert(vfe7::kCurbeAllocationSize.dword == vfe75::kCurbeAllocationSize.dword);
static_assert(vfe7::kPerThreadScratchSpace.bits == vfe75::kPerThreadScratchSpace.bits);
static_assert(idd7::kSharedLocalMemorySize.shift == idd75::kSharedLocalMemorySize.shift);
static_assert(walker7::kDwords == layout::gen75::gpgpu_walker::kDwords && walker7::kHeader == layout::gen75::gpgpu_walker::kHeader);
static_assert(vfe7::kDwords == 8 && idd7::kDwords == kInterfaceDescriptorDwords && idd75::kDwords == kInterfaceDescriptorDwords);

constexpr uint32_t kMaxSlmBytes = 64 * 1024;
constexpr uint32_t kSlmGranule = 4 * 1024;     // Gen7: a power of two of at least 4 KiB, encoded in 4 KiB units
constexpr uint32_t kMaxSamplers = 16;
constexpr uint32_t kMaxPrefetchEntries = 31;   // BindingTableEntryCount is 5 bits
constexpr uint32_t kScratchAlign = 1024;       // ScratchSpaceBasePointer is bits 31:10

constexpr uint32_t round_up_pow2(uint32_t v) {
  // v >= 1 and at most 1 << 31.
  return v <= 1 ? 1u : 1u << (32 - __builtin_clz(v - 1));
}

uint32_t header(uint32_t base, uint32_t dwords, uint32_t bias) { return base | (dwords - bias); }

// Dwords of the indirect part: three MI_LOAD_REGISTER_MEMs of the dispatch registers, SRC0 high and SRC1 cleared by one
// MI_LOAD_REGISTER_IMM of three registers, then for each dimension an MI_LOAD_REGISTER_MEM into SRC0 and an MI_PREDICATE.
constexpr uint32_t kIndirectDwords = 3 * lrm::kDwords + (1 + 2 * 3) + 3 * (lrm::kDwords + pred::kDwords);

}  // namespace

MemStatus plan_compute(const Gen7Variant& variant, const ComputeKernel& k, ComputePlan* plan) {
  ComputePlan p;
  if (k.simd != 8 && k.simd != 16 && k.simd != 32) [[unlikely]] return MemStatus::BadArgument;
  p.simd_field = k.simd == 8 ? walker7::kSimdSize_Simd8 : k.simd == 16 ? walker7::kSimdSize_Simd16 : walker7::kSimdSize_Simd32;
  if (k.local_x == 0 || k.local_y == 0 || k.local_z == 0) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t invocations = uint64_t(k.local_x) * k.local_y * k.local_z;
  const uint64_t threads = (invocations + k.simd - 1) / k.simd;
  // A group runs on one subslice: at most that subslice's compute threads (section 3).
  const uint32_t per_subslice = resources(variant).max_compute_threads;
  // The walker's thread width counter (6 bits, threads - 1) limits a group to 64 threads.
  if (threads > per_subslice || !walker7::kThreadWidthCounterMaximum.fits(uint32_t(threads) - 1u)) [[unlikely]] return MemStatus::BadArgument;
  p.threads = uint32_t(threads);
  const uint32_t tail = uint32_t(invocations % k.simd);
  p.right_mask = tail != 0 ? (1u << tail) - 1u : (k.simd == 32 ? 0xffffffffu : (1u << k.simd) - 1u);

  // Constants: Haswell's cross-thread block first, then one block per thread.
  if (k.cross_thread_constant_regs != 0 && !variant.hsw()) [[unlikely]] return MemStatus::Unsupported;
  if (!idd75::kCrossThreadConstantDataReadLength.fits(k.cross_thread_constant_regs)) [[unlikely]] return MemStatus::BadArgument;
  if (!idd7::kConstantUrbEntryReadLength.fits(k.per_thread_constant_regs)) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t curbe_regs = uint64_t(k.per_thread_constant_regs) * p.threads + k.cross_thread_constant_regs;
  const uint64_t vfe_regs = (curbe_regs + 1) & ~uint64_t(1);
  if (!vfe7::kCurbeAllocationSize.fits(uint32_t(vfe_regs > 0xffffffffull ? 0xffffffffull : vfe_regs))) [[unlikely]] return MemStatus::BadArgument;
  p.curbe_regs = uint32_t(curbe_regs);
  p.vfe_curbe_regs = uint32_t(vfe_regs);
  const uint64_t curbe_bytes = (curbe_regs * kGrfBytes + kComputeStateAlign - 1) & ~uint64_t(kComputeStateAlign - 1);
  if (!curbe::kCurbeTotalDataLength.fits(uint32_t(curbe_bytes))) [[unlikely]] return MemStatus::BadArgument;
  p.curbe_bytes = uint32_t(curbe_bytes);

  // Scratch (section 11).
  if (k.scratch_bytes != 0) {
    if ((k.scratch_base & (kScratchAlign - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
    if (variant.hsw()) {
      if (k.scratch_bytes > 2u * 1024 * 1024) [[unlikely]] return MemStatus::BadArgument;
      const uint32_t bytes = round_up_pow2(k.scratch_bytes < 2048 ? 2048 : k.scratch_bytes);
      p.scratch_field = uint32_t(__builtin_ctz(bytes)) - 11u;   // 0 = 2 KiB .. 10 = 2 MiB
    } else {
      if (k.scratch_bytes > 12u * 1024) [[unlikely]] return MemStatus::BadArgument;
      p.scratch_field = (k.scratch_bytes + 1023) / 1024 - 1;    // 0 = 1 KiB .. 11 = 12 KiB
    }
  }

  // Shared local memory: a power of two of at least 4 KiB, in 4 KiB units (0 = none).
  if (k.slm_bytes > kMaxSlmBytes) [[unlikely]] return MemStatus::BadArgument;
  if (k.slm_bytes != 0) {
    const uint32_t bytes = round_up_pow2(k.slm_bytes < kSlmGranule ? kSlmGranule : k.slm_bytes);
    p.slm_field = bytes / kSlmGranule;
  }
  *plan = p;
  return MemStatus::Ok;
}

MemStatus encode_interface_descriptor(const Gen7Variant& variant, const ComputeKernel& k, const ComputePlan& plan, ArrayView<uint32_t> out) {
  if (out.size() < kInterfaceDescriptorDwords) [[unlikely]] return MemStatus::NoSpace;
  if ((k.kernel_offset & 63u) != 0 || (k.sampler_state_offset & 31u) != 0 || (k.binding_table_offset & 31u) != 0) [[unlikely]]
    return MemStatus::BadArgument;
  if (k.sampler_count > kMaxSamplers) [[unlikely]] return MemStatus::BadArgument;
  if (!idd7::kBindingTablePointer.fits(k.binding_table_offset >> 5)) [[unlikely]] return MemStatus::BadArgument;
  if (plan.threads == 0) [[unlikely]] return MemStatus::BadArgument;
  uint32_t d[kInterfaceDescriptorDwords] = {};
  d[0] = idd7::kKernelStartPointer.place(k.kernel_offset >> 6);
  // IEEE floating point, normal priority, no exceptions, not single program flow (the defaults: zero).
  const uint32_t sampler_groups = (k.sampler_count + 3) / 4;   // 0 none, 1 = 1..4, ..., 4 = 13..16
  d[2] = idd7::kSamplerCount.place(sampler_groups) | idd7::kSamplerStatePointer.place(k.sampler_state_offset >> 5);
  const uint32_t prefetch = k.binding_table_entries < kMaxPrefetchEntries ? k.binding_table_entries : kMaxPrefetchEntries;
  d[3] = idd7::kBindingTableEntryCount.place(prefetch) | idd7::kBindingTablePointer.place(k.binding_table_offset >> 5);
  d[4] = idd7::kConstantUrbEntryReadLength.place(k.per_thread_constant_regs);   // Ivy Bridge read offset 0
  d[5] = idd7::kNumberOfThreadsInGpgpuThreadGroup.place(plan.threads) | idd7::kSharedLocalMemorySize.place(plan.slm_field) |
         idd7::kBarrierEnable.place(k.barrier ? 1u : 0u) | idd7::kRoundingMode.place(idd7::kRoundingMode_Rtne);
  if (variant.hsw()) d[6] = idd75::kCrossThreadConstantDataReadLength.place(k.cross_thread_constant_regs);
  for (uint32_t i = 0; i < kInterfaceDescriptorDwords; ++i) out[i] = d[i];
  return MemStatus::Ok;
}

uint32_t compute_dwords(const ComputePlan& plan, const ComputeDispatch& dispatch, uint32_t pipe_control_dwords) {
  return pipe_control_dwords + vfe7::kDwords + (plan.curbe_regs != 0 ? curbe::kDwords : 0u) + idload::kDwords +
         (dispatch.indirect ? kIndirectDwords : 0u) + walker7::kDwords;
}

MemStatus emit_compute(IntelMemCommandWriter& w, IntelGen7PipeControl& stream, const Gen7Variant& variant, const ComputeKernel& k,
                       const ComputePlan& plan, const ComputeDispatch& dispatch) {
  if (plan.threads == 0) [[unlikely]] return MemStatus::BadArgument;
  if ((dispatch.interface_descriptor_offset & (kComputeStateAlign - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (plan.curbe_regs != 0 && (dispatch.curbe_offset & (kComputeStateAlign - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (k.scratch_bytes != 0 && (k.scratch_base & (kScratchAlign - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (dispatch.indirect) {
    if ((dispatch.indirect_address & 3u) != 0 || dispatch.indirect_address > 0xfffffff4u) [[unlikely]] return MemStatus::BadArgument;
  } else if (dispatch.groups_x == 0 || dispatch.groups_y == 0 || dispatch.groups_z == 0) {
    return MemStatus::Ok;   // nothing to run: a direct dispatch of no groups writes nothing
  }

  // The CS stall before MEDIA_VFE_STATE, planned by the section 11 rules (Ivy Bridge may need more than one command).
  PipeControlRequest stall;
  stall.flags = pc::kCsStall;
  PipeControlCommand cmds[IntelGen7PipeControl::kMaxCommands];
  uint32_t ncmds = 0;
  const MemStatus pst = stream.plan(stall, cmds, &ncmds);
  if (pst != MemStatus::Ok) [[unlikely]] return pst;
  if (!w.room(compute_dwords(plan, dispatch, ncmds * pc::kDwords))) [[unlikely]] return MemStatus::NoSpace;
  if (stream.emit(w, stall) != MemStatus::Ok) [[unlikely]] return MemStatus::NoSpace;

  // MEDIA_VFE_STATE (section 11).
  uint32_t vfe[vfe7::kDwords] = {};
  vfe[0] = header(vfe7::kHeader, vfe7::kDwords, vfe7::kBias);
  if (k.scratch_bytes != 0)
    vfe[1] = vfe7::kPerThreadScratchSpace.place(plan.scratch_field) | vfe7::kScratchSpaceBasePointer.place(k.scratch_base >> 10);
  vfe[2] = vfe7::kMaximumNumberOfThreads.place(compute_threads(variant) - 1) | vfe7::kNumberOfUrbEntries.place(0) |
           vfe7::kResetGatewayTimer.place(vfe7::kResetGatewayTimer_ResettingRelativeTimerAndLatchingTheGlobalTimestamp) |
           vfe7::kBypassGatewayControl.place(vfe7::kBypassGatewayControl_BypassingOpengatewayClosegatewayProtocol) |
           vfe7::kGpgpuMode.place(1);
  vfe[4] = vfe7::kCurbeAllocationSize.place(plan.vfe_curbe_regs) | vfe7::kUrbEntryAllocationSize.place(0);
  bool ok = w.emit(ArrayView<const uint32_t>(vfe, vfe7::kDwords));

  if (plan.curbe_regs != 0) {
    const uint32_t c[curbe::kDwords] = {header(curbe::kHeader, curbe::kDwords, curbe::kBias), 0, curbe::kCurbeTotalDataLength.place(plan.curbe_bytes),
                                        dispatch.curbe_offset};
    ok &= w.emit(ArrayView<const uint32_t>(c, curbe::kDwords));
  }
  const uint32_t l[idload::kDwords] = {header(idload::kHeader, idload::kDwords, idload::kBias), 0,
                                       idload::kInterfaceDescriptorTotalLength.place(kInterfaceDescriptorDwords * 4),
                                       dispatch.interface_descriptor_offset};
  ok &= w.emit(ArrayView<const uint32_t>(l, idload::kDwords));

  const uint32_t lrm_dw0 = header(lrm::kHeader, lrm::kDwords, lrm::kBias) | (dispatch.indirect_ggtt ? lrm::kUseGlobalGtt.place(1) : 0u);
  if (dispatch.indirect) {
    // The group counts into the dispatch registers (section 11).
    const uint32_t dims[3] = {kGpgpuDispatchDimX, kGpgpuDispatchDimY, kGpgpuDispatchDimZ};
    for (uint32_t i = 0; i < 3; ++i) {
      const uint32_t m[lrm::kDwords] = {lrm_dw0, dims[i], dispatch.indirect_address + 4 * i};
      ok &= w.emit(ArrayView<const uint32_t>(m, lrm::kDwords));
    }
    // predicate = (x != 0) & (y != 0) & (z != 0): SRC1 = 0 and SRC0's high half 0, then for each count SRC0 = count and the
    // inverted "SRC0 == SRC1" set into (first) or combined with AND into the predicate.
    const uint32_t clear[1 + 2 * 3] = {lri::kHeader | (2 * 3 - 1), kMiPredicateSrc0 + 4, 0, kMiPredicateSrc1, 0, kMiPredicateSrc1 + 4, 0};
    ok &= w.emit(ArrayView<const uint32_t>(clear, 1 + 2 * 3));
    for (uint32_t i = 0; i < 3; ++i) {
      const uint32_t m[lrm::kDwords] = {lrm_dw0, kMiPredicateSrc0, dispatch.indirect_address + 4 * i};
      ok &= w.emit(ArrayView<const uint32_t>(m, lrm::kDwords));
      const uint32_t p = pred::kHeader | pred::kLoadOperation.place(pred::kLoadOperation_Loadinv) |
                         pred::kCombineOperation.place(i == 0 ? pred::kCombineOperation_Set : pred::kCombineOperation_And) |
                         pred::kCompareOperation.place(pred::kCompareOperation_SrcsEqual);
      ok &= w.emit(p);
    }
  }

  uint32_t g[walker7::kDwords] = {};
  g[0] = header(walker7::kHeader, walker7::kDwords, walker7::kBias) |
         (dispatch.indirect ? walker7::kIndirectParameterEnable.place(1) | walker7::kPredicateEnable.place(1) : 0u);
  g[1] = 0;   // interface descriptor 0 of the loaded set
  g[2] = walker7::kSimdSize.place(plan.simd_field) | walker7::kThreadWidthCounterMaximum.place(plan.threads - 1);
  g[4] = dispatch.indirect ? 0u : dispatch.groups_x;
  g[6] = dispatch.indirect ? 0u : dispatch.groups_y;
  g[8] = dispatch.indirect ? 0u : dispatch.groups_z;
  g[9] = plan.right_mask;
  g[10] = 0xffffffffu;
  ok &= w.emit(ArrayView<const uint32_t>(g, walker7::kDwords));
  return ok ? MemStatus::Ok : MemStatus::NoSpace;
}

}  // namespace hardware::intel_gen7
