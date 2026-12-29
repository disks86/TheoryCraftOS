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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSocBlocks.hpp"

namespace hardware::amd_navi3x {

namespace {

// A gating call's outcome: kNotApplicable (nothing to gate on this chip) is an ordinary answer.
constexpr bool gating_ok(PowerStatus s) { return s == PowerStatus::kOk || s == PowerStatus::kNotApplicable; }
constexpr bool gating_ok(NbioStatus s) { return s == NbioStatus::kOk || s == NbioStatus::kNotApplicable; }

}  // namespace

const char* block_status_name(BlockStatus status) {
  switch (status) {
    case BlockStatus::kOk: return "ok";
    case BlockStatus::kVirtualFunction: return "virtual function not supported";
    case BlockStatus::kNbio: return "NBIO step failed";
    case BlockStatus::kHub: return "hub step failed";
    case BlockStatus::kMemory: return "GART memory failed";
    case BlockStatus::kGeometry: return "no page-table geometry";
    case BlockStatus::kGating: return "gating failed";
  }
  return "?";
}

// --- COMMON -----------------------------------------------------------------------------------------------------------------------------

bool AmdNavi3xCommonBlock::fail(BlockStatus status, NbioStatus nbio) {
  status_ = status;
  nbio_status_ = nbio;
  return false;
}

bool AmdNavi3xCommonBlock::sw_init() {
  status_ = BlockStatus::kOk;
  // A VF's COMMON block registers the host mailbox interrupts (SR-IOV): not implemented here, so the VF is refused before any write.
  if (config_.init.sriov || !config_.chip) [[unlikely]] return fail(BlockStatus::kVirtualFunction, NbioStatus::kOk);
  return true;
}

bool AmdNavi3xCommonBlock::hw_init() {
  HdpFlushPolicy policy;
  const NbioStatus s = nbio_.common_init(config_.init, &policy);
  if (s != NbioStatus::kOk) [[unlikely]] return fail(BlockStatus::kNbio, s);
  policy_.remapped = policy.remapped;
  status_ = BlockStatus::kOk;
  return true;
}

bool AmdNavi3xCommonBlock::late_init() {
  const NbioStatus s = nbio_.set_selfring_aperture(true, config_.doorbell_bus);
  if (s != NbioStatus::kOk) [[unlikely]] return fail(BlockStatus::kNbio, s);
  selfring_ = true;
  return true;
}

void AmdNavi3xCommonBlock::set_clock_gating(bool enable) {
  const NbioStatus n = nbio_.set_clock_gating(*config_.chip, enable);
  PowerStatus p = PowerStatus::kNotApplicable;
  if (config_.hdp) p = set_hdp_clock_gating(*config_.hdp, *config_.chip, enable);
  power_status_ = p;
  if (!gating_ok(n) || !gating_ok(p)) [[unlikely]] {
    status_ = BlockStatus::kGating;
    nbio_status_ = n;
  }
}

void AmdNavi3xCommonBlock::hw_fini() {
  // The reverse of steps 5 and 4 (the remap and the straps stay: a reset restores them).
  (void)nbio_.set_selfring_aperture(false, 0);
  (void)nbio_.enable_doorbell_aperture(false);
  selfring_ = false;
}

bool AmdNavi3xCommonBlock::suspend() {
  hw_fini();
  return true;
}

bool AmdNavi3xCommonBlock::resume() { return hw_init() && late_init(); }

// --- GMC --------------------------------------------------------------------------------------------------------------------------------

bool AmdNavi3xGmcBlock::fail_hub(HubStatus status) {
  status_ = BlockStatus::kHub;
  hub_status_ = status;
  return false;
}

bool AmdNavi3xGmcBlock::fail_memory(MemoryStatus status) {
  status_ = BlockStatus::kMemory;
  memory_status_ = status;
  return false;
}

bool AmdNavi3xGmcBlock::sw_init() {
  status_ = BlockStatus::kOk;
  const HubStatus v = mmhub_.read_vram_location(config_.vram_mib, &vram_);
  if (v != HubStatus::kOk) [[unlikely]] return fail_hub(v);
  amd_core::McLayout layout;
  const HubStatus p = place_mc(vram_, config_.plan, &layout);
  if (p != HubStatus::kOk) [[unlikely]] return fail_hub(p);
  if (!amd_core::page_table_geometry(amd_core::GmcGeneration::kGc11, config_.gc, config_.pci_revision, &geometry_)) [[unlikely]] {
    status_ = BlockStatus::kGeometry;
    return false;
  }
  KernelMemoryConfig memory;
  memory.layout = layout;
  memory.vram = vram_;
  memory.vram_cpu = config_.vram_cpu;
  memory.reserved_bytes = config_.reserved_bytes;
  const MemoryStatus m = memory_.init(memory);
  if (m != MemoryStatus::kOk) [[unlikely]] return fail_memory(m);
  if (!memory_.hub_config(geometry_, config_.plan.sriov, &hub_config_)) [[unlikely]] {
    memory_.fini();
    return fail_memory(MemoryStatus::kNotReady);
  }
  return true;
}

bool AmdNavi3xGmcBlock::hw_init() {
  const HubStatus s = mmhub_.enable(hub_config_, hdp_, time_, &vm_context_cntl_);
  if (s != HubStatus::kOk) [[unlikely]] {
    (void)mmhub_.disable();
    return fail_hub(s);
  }
  enabled_ = true;
  memory_.set_tlb(this);
  status_ = BlockStatus::kOk;
  return true;
}

bool AmdNavi3xGmcBlock::late_init() {
  const HubStatus s = mmhub_.set_fault_interrupts(true);
  if (s != HubStatus::kOk) [[unlikely]] return fail_hub(s);
  return true;
}

void AmdNavi3xGmcBlock::set_clock_gating(bool enable) {
  PowerStatus m = PowerStatus::kNotApplicable, a = PowerStatus::kNotApplicable;
  if (config_.mmhub) m = set_mmhub_clock_gating(*config_.mmhub, *config_.chip, enable);
  if (config_.athub) a = set_athub_clock_gating(*config_.athub, *config_.chip, enable);
  power_status_ = gating_ok(m) ? a : m;
  if (!gating_ok(m) || !gating_ok(a)) [[unlikely]] status_ = BlockStatus::kGating;
}

void AmdNavi3xGmcBlock::hw_fini() {
  memory_.set_tlb(nullptr);
  if (!enabled_) return;
  (void)mmhub_.set_fault_interrupts(false);
  (void)mmhub_.disable();
  enabled_ = false;
}

bool AmdNavi3xGmcBlock::suspend() {
  hw_fini();
  return true;
}

bool AmdNavi3xGmcBlock::resume() {
  if (!hw_init()) [[unlikely]] return false;
  // The table lives in VRAM, which a suspend or a reset may have lost: write every live entry again (and flush).
  const MemoryStatus m = memory_.rebind();
  if (m != MemoryStatus::kOk) [[unlikely]] {
    hw_fini();
    return fail_memory(m);
  }
  if (!late_init()) [[unlikely]] {
    hw_fini();
    return false;
  }
  return true;
}

void AmdNavi3xGmcBlock::sw_fini() {
  memory_.fini();
  hub_config_ = HubEnableConfig();
}

void AmdNavi3xGmcBlock::set_gfxhub(AmdNavi3xHub* gfxhub, IHubFirmwareFlush* firmware) {
  gfxhub_ = gfxhub;
  gfx_firmware_ = firmware;
}

bool AmdNavi3xGmcBlock::flush_gart_tlb() {
  // 9.5 from the CPU on each running hub: MMHUB 0 takes the invalidation semaphore (not under SR-IOV); the GFXHUB is skipped while GC is
  // powered down (kSkipped).
  AmdNavi3xHub::FlushOptions mm;
  mm.semaphore = !config_.plan.sriov;
  mm.sriov = config_.plan.sriov;
  const HubStatus m = mmhub_.flush_cpu(0, mm, hdp_, time_);
  if (m != HubStatus::kOk) [[unlikely]] return false;
  if (!gfxhub_) return true;
  AmdNavi3xHub::FlushOptions gfx;
  gfx.gc_powered = gc_powered_;
  gfx.sriov = config_.plan.sriov;
  gfx.firmware = gfx_firmware_;
  const HubStatus g = gfxhub_->flush_cpu(0, gfx, hdp_, time_);
  return g == HubStatus::kOk || g == HubStatus::kSkipped;
}

}  // namespace hardware::amd_navi3x
