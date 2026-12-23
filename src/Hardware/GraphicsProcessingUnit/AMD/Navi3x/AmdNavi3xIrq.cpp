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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareLoad.hpp"

namespace hardware::amd_navi3x {
namespace {

namespace gc = reg::gc;
using amd_core::CpRingId;
using amd_core::IvEntry;

// 14.4 client names, indexed by id (null: not listed).
constexpr const char* kClientNames[32] = {
    "IH",  nullptr, "ATHUB", "BIF", "DCN", "ISP",  "MP3",  "RLC",   nullptr, nullptr, "GFX",  "IMU",  nullptr, nullptr, "VCN1", "THM",
    "VCN", "VPE1",  "VMC",   nullptr, "GRBM_CP", nullptr, "ROM_SMUIO", "DF", "VPE", "PWR", "LSDMA", "UTCL2", nullptr, nullptr, "MP0", "MP1",
};

constexpr uint32_t mask_of(driver::RegisterField f) { return f.mask(); }

}  // namespace

const char* irq_client_name(uint8_t client) { return client < 32 ? kClientNames[client] : nullptr; }

bool AmdNavi3xIrqRouter::bind_kernel_ring(uint8_t me, uint8_t pipe, uint8_t queue, amd_core::AmdCoreFences& fences) {
  if (__atomic_load_n(&sealed_, __ATOMIC_ACQUIRE) || me >= amd_core::kCpMeMes || pipe > 3 || queue > 7 || ring_count_ >= kMaxKernelRings)
      [[unlikely]] {
    return false;
  }
  for (uint32_t i = 0; i < ring_count_; ++i) {
    const KernelRing& r = rings_[i];
    if (r.me == me && r.pipe == pipe && r.queue == queue) [[unlikely]] return false;
  }
  rings_[ring_count_++] = KernelRing{me, pipe, queue, &fences};
  return true;
}

bool AmdNavi3xIrqRouter::bind_sdma_ring(uint8_t instance, amd_core::AmdCoreFences& fences) {
  if (__atomic_load_n(&sealed_, __ATOMIC_ACQUIRE) || instance >= kMaxSdmaInstances || sdma_[instance] != nullptr) [[unlikely]] return false;
  sdma_[instance] = &fences;
  return true;
}

bool AmdNavi3xIrqRouter::register_handlers(amd_core::AmdCoreIrqTable& table) {
  if (table.sealed()) [[unlikely]] return false;
  namespace c = irq_client;
  namespace s = irq_source;
  struct Entry {
    uint8_t client, source;
    amd_core::AmdCoreIrqTable::Handler handler;
  };
  const Entry entries[] = {
      {c::kVmc, s::kVmcFault, &on_vm_fault},
      {c::kGfx, s::kUtcl2PageFault, &on_vm_fault},
      {c::kIh, s::kSelf, &on_self},
      {c::kGrbmCp, s::kCpEndOfPipe, &on_eop},
      {c::kGrbmCp, s::kCpBadOpcode, &on_queue_fault},
      {c::kGrbmCp, s::kCpPrivilegedRegister, &on_queue_fault},
      {c::kGrbmCp, s::kCpPrivilegedInstruction, &on_queue_fault},
      {c::kGfx, s::kSdmaTrap, &on_sdma_trap},
      {c::kGfx, s::kSdmaFence, &on_sdma_fence},
      {c::kGfx, s::kRlcFatal, &on_fatal},
      {c::kDf, s::kDfEcc, &on_fatal},
  };
  for (const Entry& e : entries) {
    if (!table.add(e.client, e.source, e.handler, this)) [[unlikely]] return false;
  }
  return true;
}

amd_core::AmdCoreFences* AmdNavi3xIrqRouter::kernel_ring(const CpRingId& id) const {
  const uint32_t n = __atomic_load_n(&sealed_, __ATOMIC_ACQUIRE) ? ring_count_ : 0;
  for (uint32_t i = 0; i < n; ++i) {
    const KernelRing& r = rings_[i];
    if (r.me == id.me && r.pipe == id.pipe && r.queue == id.queue) return r.fences;
  }
  return nullptr;
}

void AmdNavi3xIrqRouter::on_eop(void* context, const IvEntry& iv) {
  auto* self = static_cast<AmdNavi3xIrqRouter*>(context);
  const CpRingId id = amd_core::cp_ring_id(iv.ring_id);
  if (id.me == amd_core::kCpMeMes) {
    self->sink_.mes_message(amd_core::mes_context_type(iv.data[0]), iv);
    return;
  }
  if (amd_core::AmdCoreFences* fences = self->kernel_ring(id)) {
    (void)fences->process();
    __atomic_add_fetch(&self->kernel_fences_, 1, __ATOMIC_RELAXED);
    return;
  }
  // RELEASE_MEM with INT_SEL and the queue's doorbell offset as the context id.
  self->sink_.user_queue_fence(id, iv.data[0]);
}

void AmdNavi3xIrqRouter::on_queue_fault(void* context, const IvEntry& iv) {
  auto* self = static_cast<AmdNavi3xIrqRouter*>(context);
  const QueueFault fault = iv.source == irq_source::kCpBadOpcode            ? QueueFault::kBadOpcode
                           : iv.source == irq_source::kCpPrivilegedRegister ? QueueFault::kPrivilegedRegister
                                                                            : QueueFault::kPrivilegedInstruction;
  self->sink_.queue_fault(fault, amd_core::cp_ring_id(iv.ring_id), iv);
}

void AmdNavi3xIrqRouter::on_sdma_trap(void* context, const IvEntry& iv) {
  auto* self = static_cast<AmdNavi3xIrqRouter*>(context);
  const SdmaRingId id = sdma_ring_id(iv.ring_id);
  const bool sealed = __atomic_load_n(&self->sealed_, __ATOMIC_ACQUIRE);
  if (id.queue == 0 && id.instance < kMaxSdmaInstances && sealed && self->sdma_[id.instance] != nullptr) {
    (void)self->sdma_[id.instance]->process();
    __atomic_add_fetch(&self->kernel_fences_, 1, __ATOMIC_RELAXED);
    return;
  }
  self->sink_.user_sdma_fence(id, false, 0);
}

void AmdNavi3xIrqRouter::on_sdma_fence(void* context, const IvEntry& iv) {
  auto* self = static_cast<AmdNavi3xIrqRouter*>(context);
  self->sink_.user_sdma_fence(sdma_ring_id(iv.ring_id), true, sdma_fence_doorbell(iv.data[0]));
}

void AmdNavi3xIrqRouter::on_vm_fault(void* context, const IvEntry& iv) {
  auto* self = static_cast<AmdNavi3xIrqRouter*>(context);
  const FaultHub hub = iv.client == irq_client::kVmc ? FaultHub::kMm : FaultHub::kGfx;
  self->sink_.vm_fault(hub, amd_core::decode_vm_fault(iv, false, self->retry_cam_), iv);
}

void AmdNavi3xIrqRouter::on_fatal(void* context, const IvEntry& iv) { static_cast<AmdNavi3xIrqRouter*>(context)->sink_.fatal_error(iv); }

void AmdNavi3xIrqRouter::on_self(void* context, const IvEntry& iv) { static_cast<AmdNavi3xIrqRouter*>(context)->sink_.self_interrupt(iv); }

bool set_cp_interrupts(AmdNavi3xGc& g, const CpInterruptSet& set, bool enable) {
  if (set.gfx_pipes < 1 || set.gfx_pipes > 2 || set.sdma_instances > 2 || set.kiq_pipe > 3) [[unlikely]] return false;
  const uint32_t on = enable ? ~0u : 0u;
  // Gfx pipes.
  uint32_t gfx = 0;
  gfx |= set.end_of_pipe ? mask_of(gc::CpIntCntlRing0::kTimeStampIntEnable) | mask_of(gc::CpIntCntlRing0::kGeneric0IntEnable) : 0;
  gfx |= set.faults ? mask_of(gc::CpIntCntlRing0::kPrivRegIntEnable) | mask_of(gc::CpIntCntlRing0::kOpcodeErrorIntEnable) |
                          mask_of(gc::CpIntCntlRing0::kPrivInstrIntEnable)
                    : 0;
  static_assert(gc::CpIntCntlRing0::kPrivInstrIntEnable.shift == gc::CpIntCntlRing1::kPrivInstrIntEnable.shift &&
                gc::CpIntCntlRing0::kTimeStampIntEnable.shift == gc::CpIntCntlRing1::kTimeStampIntEnable.shift &&
                gc::CpIntCntlRing0::kGeneric0IntEnable.shift == gc::CpIntCntlRing1::kGeneric0IntEnable.shift &&
                gc::CpIntCntlRing0::kPrivRegIntEnable.shift == gc::CpIntCntlRing1::kPrivRegIntEnable.shift &&
                gc::CpIntCntlRing0::kOpcodeErrorIntEnable.shift == gc::CpIntCntlRing1::kOpcodeErrorIntEnable.shift);
  const uint32_t idle = set.gui_idle ? mask_of(gc::CpIntCntlRing0::kCntxBusyIntEnable) | mask_of(gc::CpIntCntlRing0::kCntxEmptyIntEnable) |
                                           mask_of(gc::CpIntCntlRing0::kCmpBusyIntEnable) | mask_of(gc::CpIntCntlRing0::kGfxIdleIntEnable)
                                     : 0;
  if ((gfx | idle) != 0) (void)g.update<gc::CpIntCntlRing0>(gfx | idle, (gfx | idle) & on);
  if (set.gfx_pipes == 2 && gfx != 0) (void)g.update<gc::CpIntCntlRing1>(gfx, gfx & on);
  // Compute ME 1 pipes 0 to 3.
  using P0 = gc::CpMe1Pipe0IntCntl;
  static_assert(P0::kGeneric2IntEnable.shift == gc::CpMe1Pipe3IntCntl::kGeneric2IntEnable.shift);
  uint32_t compute = 0;
  compute |= set.end_of_pipe ? mask_of(P0::kTimeStampIntEnable) | mask_of(P0::kGeneric0IntEnable) : 0;
  compute |= set.faults ? mask_of(P0::kPrivRegIntEnable) | mask_of(P0::kOpcodeErrorIntEnable) : 0;
  const reg::Reg pipes[4] = {g.at<gc::CpMe1Pipe0IntCntl>(), g.at<gc::CpMe1Pipe1IntCntl>(), g.at<gc::CpMe1Pipe2IntCntl>(),
                             g.at<gc::CpMe1Pipe3IntCntl>()};
  for (uint32_t p = 0; p < 4; ++p) {
    const uint32_t bits = compute | ((set.legacy_kiq && p == set.kiq_pipe) ? mask_of(P0::kGeneric2IntEnable) : 0u);
    if (bits != 0) (void)g.update(pipes[p], bits, bits & on);
  }
  // SDMA traps.
  for (uint32_t i = 0; i < set.sdma_instances; ++i) {
    const uint32_t trap = mask_of(gc::Sdma0Cntl::kTrapEnable);
    (void)g.update(sdma_register(g.at<gc::Sdma0Cntl>(), i), trap, trap & on);
  }
  // CPC_INT_CNTL: MES debug messages with ME 3 pipe 0 selected; the legacy KIQ's driver-0 interrupt.
  if (set.mes_debug) {
    g.select_queue(3, 0, 0, 0);
    const uint32_t ts = mask_of(gc::CpcIntCntl::kTimeStampIntEnable);
    (void)g.update<gc::CpcIntCntl>(ts, ts & on);
    g.select_none();
  }
  if (set.legacy_kiq) {
    const uint32_t g2 = mask_of(gc::CpcIntCntl::kGeneric2IntEnable);
    (void)g.update<gc::CpcIntCntl>(g2, g2 & on);
  }
  return true;
}

Optional<uint32_t> user_gfx_queue_doorbell(AmdNavi3xGc& g, const CpRingId& ring) {
  if (ring.me != 0) [[unlikely]] return {};
  g.select_queue(0, ring.pipe, ring.queue, 0);
  const uint32_t value = g.read<gc::CpRbDoorbellControl>();
  g.select_none();
  return gc::CpRbDoorbellControl::kDoorbellOffset.take(value);
}

}  // namespace hardware::amd_navi3x
