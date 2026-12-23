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
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Context.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

namespace {

// One step of a skeleton (10.3, 10.5): `skip` MI_NOOPs, then an MI_LOAD_REGISTER_IMM of `count` registers (offsets from the engine base).
struct SkeletonLoad {
  uint8_t skip;
  bool posted;
  uint8_t count;
  uint16_t regs[15];
};

// 10.3: the part every class shares (dwords 0x00 to 0x33).
constexpr SkeletonLoad kCommon[] = {
    {1, true, 15, {0x244, 0x034, 0x030, 0x038, 0x03C, 0x168, 0x140, 0x110, 0x1C0, 0x1C4, 0x1C8, 0x180, 0x2B4, 0x120, 0x124}},
    {1, true, 9, {0x3A8, 0x3AC, 0x108, 0x284, 0x280, 0x27C, 0x278, 0x274, 0x270}},
};
// Render: two no-ops, scheduling attributes and preemption status, six no-ops, R_PWR_CLK_STATE (not posted) at 0x41.
constexpr SkeletonLoad kRender[] = {
    {2, true, 2, {0x5A8, 0x5AC}},
    {6, false, 1, {0x0C8}},
};
// Copy: thirteen no-ops, BCS_SWCTRL and BLIT_CCTL at 0x41.
constexpr SkeletonLoad kCopy[] = {
    {13, true, 2, {0x200, 0x204}},
};
// 10.5: the indirect ring state page.
constexpr SkeletonLoad kIndirectRing[] = {
    {1, true, 5, {0x034, 0x030, 0x038, 0x048, 0x03C}},
    {5, true, 9, {0x168, 0x140, 0x110, 0x588, 0x588, 0x588, 0x588, 0x588, 0x588}},
};
constexpr uint32_t kIndirectRingTrailingNoops = 12;

constexpr uint32_t lri_header(uint32_t count, bool posted) {
  return kMiLoadRegisterImm | kMiLriEngineRelative | (posted ? kMiLriForcePosted : 0u) | (2 * count - 1);
}

constexpr uint32_t masked_enable(uint32_t bits) { return (bits << 16) | bits; }

// CS_CHICKEN1's preemption level (Registers companion: PREEMPT_GPGPU_LEVEL(hi, lo) = hi << 2 | lo << 1, a macro form the register
// generator skips): the mask is level (1, 1), thread group level (0, 1).
constexpr uint32_t preempt_gpgpu_level(uint32_t hi, uint32_t lo) { return (hi << 2) | (lo << 1); }
constexpr uint32_t kPreemptLevelMask = preempt_gpgpu_level(1, 1);
constexpr uint32_t kPreemptThreadGroup = preempt_gpgpu_level(0, 1);

// Writes the loads at `*at`, advancing it. False when they do not fit.
bool write_loads(ArrayView<uint32_t> out, uint32_t* at, ArrayView<const SkeletonLoad> loads, uint32_t base) {
  for (const SkeletonLoad& load : loads) {
    const uint64_t need = uint64_t{load.skip} + 1 + 2u * load.count;
    if (need > out.size() - *at) [[unlikely]] return false;
    for (uint32_t i = 0; i < load.skip; ++i) out[(*at)++] = kMiNoop;
    out[(*at)++] = lri_header(load.count, load.posted);
    for (uint32_t i = 0; i < load.count; ++i) {
      out[(*at)++] = base + load.regs[i];
      out[(*at)++] = 0;   // the value slot
    }
  }
  return true;
}

bool supports_multi_queue(const Xe2Identity& identity, EngineClass engine_class) {
  return identity.graphics != nullptr && identity.graphics->multi_queue &&
         (engine_class == EngineClass::Copy || engine_class == EngineClass::Compute);
}

bool power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

bool put_slot(ArrayView<uint32_t> view, uint64_t dword, uint32_t value) {
  uint32_t* slot = view.try_at(dword);
  if (slot == nullptr) [[unlikely]] return false;
  *slot = value;
  return true;
}

}  // namespace

uint32_t context_image_pages(EngineClass engine_class, uint16_t graphics_version) {
  const bool xe3p = graphics_version >= 3510;
  switch (engine_class) {
    case EngineClass::Render: return xe3p ? 7 : 3;
    case EngineClass::Compute: return xe3p ? 5 : 2;
    default: return 1;
  }
}

bool indirect_ring_state_usable(const Xe2Identity& identity, Gt gt, bool wa_14025515070, uint32_t guc_submission_major,
                                uint32_t guc_submission_minor) {
  if (gt != Gt::Primary || identity.graphics == nullptr || !identity.graphics->indirect_ring_state) return false;
  const bool old_interface = guc_submission_major < 1 || (guc_submission_major == 1 && guc_submission_minor < 26);
  return !(wa_14025515070 && old_interface);
}

bool context_layout(EngineClass engine_class, uint16_t graphics_version, uint32_t ring_bytes, bool indirect_ring_state,
                    bool indirect_context, Xe2ContextLayout* out) {
  if (!power_of_two(ring_bytes) || ring_bytes < kRingMinBytes || ring_bytes > kRingMaxBytes) [[unlikely]] return false;
  Xe2ContextLayout l;
  l.ring_bytes = ring_bytes;
  l.pphwsp_offset = ring_bytes;
  l.image_offset = l.pphwsp_offset + kContextPageBytes;
  l.image_bytes = context_image_pages(engine_class, graphics_version) * kContextPageBytes;
  uint32_t at = l.image_offset + l.image_bytes;
  if (indirect_ring_state) {
    l.has_indirect_ring = true;
    l.indirect_ring_offset = at;
    at += kContextPageBytes;
  }
  if (indirect_context) {
    l.has_indirect_context = true;
    l.indirect_context_offset = at;
    at += kContextPageBytes;
  }
  l.wa_batch_offset = at;
  l.total_bytes = at + kContextPageBytes;
  *out = l;
  return true;
}

bool write_image_skeleton(ArrayView<uint32_t> image, EngineId id, uint16_t graphics_version, bool memory_interrupts, bool msix) {
  if (static_cast<uint32_t>(id) >= kEngineCount) [[unlikely]] return false;
  const Xe2Engine& e = engine(id);
  const uint64_t dwords = uint64_t{context_image_pages(e.engine_class, graphics_version)} * (kContextPageBytes / 4);
  if (image.size() < dwords) [[unlikely]] return false;
  for (uint32_t& d : image.first(dwords)) d = kMiNoop;
  uint32_t at = 0;
  if (!write_loads(image, &at, ArrayView<const SkeletonLoad>(kCommon), e.base)) [[unlikely]] return false;
  if (e.engine_class == EngineClass::Render) {
    if (!write_loads(image, &at, ArrayView<const SkeletonLoad>(kRender), e.base)) [[unlikely]] return false;
  } else if (e.engine_class == EngineClass::Copy) {
    if (!write_loads(image, &at, ArrayView<const SkeletonLoad>(kCopy), e.base)) [[unlikely]] return false;
  }
  image[at] = kMiBatchBufferEnd | 1u;

  if (memory_interrupts) {
    // 10.3 "further fixed positions": RING_IMR loaded from the interrupt-enable page, then the report pointers (and CS_INT_VEC with
    // MSI-X). The register offsets are engine-relative here (the command's engine-relative bit adds the base).
    image[reg::kCtxLrmIntMaskEnable] = kMiLoadRegisterMem | kMiLriEngineRelative | kMiGgtt;
    image[reg::kCtxIntMaskEnableReg] = reg::engine::kRingImr;
    const uint32_t reports = msix ? 3 : 2;
    image[reg::kCtxLriIntReportPtr] = kMiLoadRegisterImm | kMiLriEngineRelative | kMiLriForcePosted | (2 * reports - 1);
    image[reg::kCtxIntStatusReportReg] = reg::engine::kRingIntStatusRptPtr;
    image[reg::kCtxIntSrcReportReg] = reg::engine::kRingIntSrcRptPtr;
    if (msix) image[reg::kCtxCsIntVecReg] = reg::engine::kCsIntVec;
  }
  return true;
}

bool write_indirect_ring_skeleton(ArrayView<uint32_t> page, EngineId id) {
  if (static_cast<uint32_t>(id) >= kEngineCount || page.size() < kContextPageBytes / 4) [[unlikely]] return false;
  for (uint32_t& d : page.first(kContextPageBytes / 4)) d = kMiNoop;
  uint32_t at = 0;
  if (!write_loads(page, &at, ArrayView<const SkeletonLoad>(kIndirectRing), engine(id).base)) [[unlikely]] return false;
  at += kIndirectRingTrailingNoops;   // already MI_NOOP
  page[at] = kMiBatchBufferEnd | 1u;
  return true;
}

bool write_context_values(ArrayView<uint32_t> image, ArrayView<uint32_t> indirect_ring, EngineId id, uint16_t graphics_version,
                          const Xe2Identity& identity, const Xe2ContextSetup& s, bool from_golden) {
  if (static_cast<uint32_t>(id) >= kEngineCount) [[unlikely]] return false;
  const Xe2ContextLayout& l = s.layout;
  const EngineClass cls = engine(id).engine_class;
  const uint64_t dwords = uint64_t{context_image_pages(cls, graphics_version)} * (kContextPageBytes / 4);
  if (image.size() < dwords || l.image_bytes != dwords * 4) [[unlikely]] return false;
  if ((s.ggtt_address & (kContextPageBytes - 1)) != 0 || l.total_bytes == 0) [[unlikely]] return false;
  if (uint64_t{s.ggtt_address} + l.total_bytes > 0x1'0000'0000ull) [[unlikely]] return false;
  if (s.ring_tail >= l.ring_bytes || (s.ring_tail & 7u) != 0) [[unlikely]] return false;
  if (l.has_indirect_ring && indirect_ring.size() < kContextPageBytes / 4) [[unlikely]] return false;
  if (l.has_indirect_context && (s.indirect_context_dwords == 0 || (s.indirect_context_dwords & 15u) != 0 ||
                                 s.indirect_context_dwords > kContextPageBytes / 4)) [[unlikely]] {
    return false;
  }

  // RING_CONTEXT_CONTROL (masked): inhibit synchronous switches, restore inhibit on a fresh image, cleared on a golden one.
  uint32_t control = reg::kCtxCtrlInhibitSynCtxSwitch;
  if (l.has_indirect_ring) control |= reg::kCtxCtrlIndirectRingStateEnable;
  if (s.run_alone) control |= reg::kCtxCtrlRunAlone;
  if (s.protected_content) control |= reg::kCtxCtrlPxpEnable;
  image[reg::kCtxContextControl] = from_golden ? (((control | reg::kCtxCtrlEngineCtxRestoreInhibit) << 16) | control)
                                               : masked_enable(control | reg::kCtxCtrlEngineCtxRestoreInhibit);

  const uint32_t ring_address = s.ggtt_address;   // the ring starts the buffer
  if (l.has_indirect_ring) {
    image[reg::kCtxIndirectRingState] = s.ggtt_address + l.indirect_ring_offset;
    indirect_ring[reg::kIndirectCtxRingStart] = ring_address;
    indirect_ring[reg::kIndirectCtxRingStartUdw] = 0;
    indirect_ring[reg::kIndirectCtxRingHead] = s.ring_tail;
    indirect_ring[reg::kIndirectCtxRingTail] = s.ring_tail;
    indirect_ring[reg::kIndirectCtxRingCtl] = ring_ctl_value(l.ring_bytes);
  } else {
    image[reg::kCtxRingStart] = ring_address;
    image[reg::kCtxRingHead] = s.ring_tail;
    image[reg::kCtxRingTail] = s.ring_tail;
    image[reg::kCtxRingCtl] = ring_ctl_value(l.ring_bytes);
  }

  if (s.has_vm) {
    image[reg::kCtxPdp0Udw] = static_cast<uint32_t>(s.root_table_entry >> 32);
    image[reg::kCtxPdp0Ldw] = static_cast<uint32_t>(s.root_table_entry);
  }
  if (s.asid_valid) image[reg::kCtxAsid] = s.asid;
  if (s.access_counters) image[reg::kCtxAccCtrThold] = s.access_counter_threshold;
  image[reg::kCtxTimestamp] = 0;
  image[reg::kCtxTimestampUdw] = 0;
  if (supports_multi_queue(identity, cls)) {
    if (!put_slot(image, reg::kCtxQueueTimestamp, 0) || !put_slot(image, reg::kCtxQueueTimestampUdw, 0)) [[unlikely]] return false;
  }
  image[reg::kCtxBbPerCtxPtr] = (s.ggtt_address + l.wa_batch_offset) | 1u;
  if (l.has_indirect_context) {
    image[reg::kCtxCsIndirectCtx] = (s.ggtt_address + l.indirect_context_offset) | (s.indirect_context_dwords / 16);
  }
  // INDIRECT_CTX_OFFSET is not written on version 20 and later (10.3).

  if ((cls == EngineClass::Render || cls == EngineClass::Compute) && s.thread_group_preemption) {
    uint32_t* chicken = image.try_at(reg::kCtxCsChicken1);
    if (chicken == nullptr) [[unlikely]] return false;
    const uint32_t mask = kPreemptLevelMask, level = kPreemptThreadGroup;
    *chicken = (*chicken & ~mask) | (mask << 16) | level;
  }

  if (s.memory_interrupts) {
    image[reg::kCtxIntMaskEnablePtr] = s.interrupt_enable_ggtt;
    image[reg::kCtxIntStatusReportPtr] = s.interrupt_status_ggtt;
    image[reg::kCtxIntSrcReportPtr] = s.interrupt_source_ggtt;
    if (s.msix) image[reg::kCtxCsIntVecData] = (uint32_t{s.msix_vector} << 16) | s.msix_vector;
  }
  return true;
}

bool context_descriptor(uint32_t ggtt_address, bool has_vm, bool multi_queue, uint8_t priority, uint64_t* out) {
  if ((ggtt_address & (kContextPageBytes - 1)) != 0 || priority > 2) [[unlikely]] return false;
  uint64_t d = uint64_t{ggtt_address} | 1u | (uint64_t{3} << 3);
  if (has_vm) d |= uint64_t{1} << 8;
  if (multi_queue) d |= uint64_t{priority} << 9;
  *out = d;
  return true;
}

bool write_ring_prologue(Xe2CommandWriter& w, bool disable_state_cache_perf_fix) {
  if (!mi_arb_on_off(w, true)) [[unlikely]] return false;
  if (!disable_state_cache_perf_fix) return true;
  const uint32_t pairs[2] = {reg::kCommonSliceChicken3, masked_enable(reg::kDisableStateCachePerfFix)};
  return mi_load_register_imm(w, ArrayView<const uint32_t>(pairs));
}

bool init_seqno_buffer(ArrayView<uint32_t> buffer, uint32_t next_seqno) {
  if (buffer.size() < kSeqnoBufferBytes / 4) [[unlikely]] return false;
  for (uint32_t& d : buffer.first(kSeqnoBufferBytes / 4)) d = 0;
  buffer[kSeqnoCompleted / 4] = next_seqno - 1;
  buffer[kSeqnoStarted / 4] = next_seqno - 1;
  return true;
}

bool write_wa_batch(Xe2CommandWriter& w, uint32_t ggtt_address, const Xe2ContextLayout& l, bool virtual_function) {
  if (l.total_bytes == 0) [[unlikely]] return w.refuse();
  if (!virtual_function) {
    if (!mi_store_register_mem(w, reg::engine::kEngineId, pphwsp_ggtt(ggtt_address, l) + kPphwspEngineId, true, true)) [[unlikely]] {
      return false;
    }
    const uint32_t one[1] = {1}, zero[1] = {0};
    if (!mi_store_data_imm(w, image_slot_ggtt(ggtt_address, l, reg::kCtxTimestamp), ArrayView<const uint32_t>(one), true)) [[unlikely]] {
      return false;
    }
    if (!mi_store_data_imm(w, image_slot_ggtt(ggtt_address, l, reg::kCtxTimestampUdw), ArrayView<const uint32_t>(zero), true))
        [[unlikely]] {
      return false;
    }
  }
  return mi_batch_buffer_end(w);
}

}  // namespace hardware::intel_xe2
