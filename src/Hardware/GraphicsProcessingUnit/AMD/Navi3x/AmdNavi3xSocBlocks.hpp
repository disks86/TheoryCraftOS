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

// The first two blocks of the GC 11 bring-up (Navi3x.md 7.1 steps 1 and 2) as amd_core::IAmdBlock for AmdCore's sequencer:
//
// AmdNavi3xCommonBlock (kCommon, 7.2), over an AmdNavi3xNbio whose indirect pair the owner has configured (configure_indirect, B2):
//   - hw_init: steps 1 to 4 (ASPM on discrete parts when wanted, the NBIO register init, the HDP remap, the doorbell aperture), through
//     AmdNavi3xNbio::common_init; the HDP flush policy that results is kept for the device's HDP flushes;
//   - late_init: step 5, the self-ring doorbell aperture at the doorbell BAR's bus address (7.1 step 11);
//   - clock gating: the "common blocks" of 15.3, NBIO (BIF MGCG / LS) and HDP 6; no power gating belongs to COMMON;
//   - hw_fini and suspend: the self-ring aperture and the doorbell aperture off; resume: steps 1 to 5 again;
//   - a virtual function is refused at sw_init: its COMMON block registers the host mailbox interrupts, which this unit does not
//     implement (status file, Open gaps).
//
// AmdNavi3xGmcBlock (kGmc, 9.1 to 9.3):
//   - sw_init: VRAM location (9.2 steps 1 and 2: FB_BASE, FB_OFFSET, NBIO memsize), the MC windows (steps 1 to 3), the page-table geometry
//     (AmdCore, 9.1: 4 levels), the GART table, scratch page and dummy page (AmdNavi3xMemory);
//   - hw_init: the MMHUB enable of 9.3 with these windows, which ends with the HDP flush and the VMID 0 invalidation; from then on every
//     GART change is followed by a VMID 0 flush of the MMHUB (and of the GFXHUB once the GC step has enabled it, set_gfxhub());
//   - late_init: the MMHUB fault interrupts on (the paragraph after 9.4); hw_fini: off again, the GART flush hook removed, the MMHUB
//     disabled;
//   - suspend: hw_fini; resume: hw_init, the GART entries of every live buffer written again (VRAM may have been lost), the fault
//     interrupts back on;
//   - clock gating: MMHUB 3 and ATHUB 3 (15.1, 15.3); GMC has no power gating of its own on GC 11 (MMHUB PG is the SMU's).
//
// Not thread-safe: the device's bring-up thread runs the blocks. flush_gart_tlb() runs under AmdNavi3xMemory's lock, from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xHub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xNbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPower.hpp"

namespace hardware::amd_navi3x {

// Why a block's last call failed.
enum class BlockStatus : uint8_t {
  kOk,
  kVirtualFunction,   // COMMON on a VF (the host mailbox is not implemented)
  kNbio,              // an NBIO step failed (see nbio_status)
  kHub,               // a hub step failed (see hub_status)
  kMemory,            // the GART memory could not be placed or rewritten (see memory_status)
  kGeometry,          // AmdCore gave no page-table geometry for this GC
  kGating,            // a gating write failed (see power_status / nbio_status); the block keeps running
};
const char* block_status_name(BlockStatus status);

struct CommonBlockConfig {
  const ChipInfo* chip = nullptr;
  CommonInitConfig init;
  uint64_t doorbell_bus = 0;           // BAR 2's bus address (7.2 step 5)
  const GatingBlock* hdp = nullptr;    // the HDP 6 instance (null: the discovery table has none)
};

class AmdNavi3xCommonBlock final : public amd_core::IAmdBlock {
 public:
  AmdNavi3xCommonBlock(AmdNavi3xNbio& nbio, const CommonBlockConfig& config) : nbio_(nbio), config_(config) {}

  amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kCommon; }
  [[nodiscard]] bool sw_init() override;
  [[nodiscard]] bool hw_init() override;
  [[nodiscard]] bool late_init() override;
  void set_clock_gating(bool enable) override;
  void set_power_gating(bool) override {}   // COMMON has no power gating on soc21 (15.3)
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  void hw_fini() override;
  void sw_fini() override {}               // no software state

  const HdpFlushPolicy& hdp_policy() const { return policy_; }
  bool selfring_on() const { return selfring_; }
  BlockStatus status() const { return status_; }
  NbioStatus nbio_status() const { return nbio_status_; }
  PowerStatus power_status() const { return power_status_; }

 private:
  [[nodiscard]] bool fail(BlockStatus status, NbioStatus nbio);

  AmdNavi3xNbio& nbio_;
  const CommonBlockConfig& config_;
  HdpFlushPolicy policy_;
  bool selfring_ = false;
  BlockStatus status_ = BlockStatus::kOk;
  NbioStatus nbio_status_ = NbioStatus::kOk;
  PowerStatus power_status_ = PowerStatus::kOk;
};

struct GmcBlockConfig {
  const ChipInfo* chip = nullptr;
  IpVersion gc;
  uint8_t pci_revision = 0;
  uint32_t vram_mib = 0;                 // NBIO memsize (4)
  McPlan plan;                           // GART size, AGP, APU, SR-IOV (9.2 step 3)
  ByteView vram_cpu;                     // the CPU's view of VRAM from offset 0
  uint64_t reserved_bytes = 0;           // VRAM the firmware still scans out of (9.2 step 4)
  const GatingBlock* mmhub = nullptr;    // MMHUB 3 for its clock gating (null: none)
  const GatingBlock* athub = nullptr;    // ATHUB 3 (null: none)
};

class AmdNavi3xGmcBlock final : public amd_core::IAmdBlock, private IGartTlbFlush {
 public:
  AmdNavi3xGmcBlock(AmdNavi3xHub& mmhub, AmdNavi3xMemory& memory, IHdpFlush& hdp, driver::ITimeSource& time, const GmcBlockConfig& config)
      : mmhub_(mmhub), memory_(memory), hdp_(hdp), time_(time), config_(config) {}

  amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kGmc; }
  [[nodiscard]] bool sw_init() override;
  [[nodiscard]] bool hw_init() override;
  [[nodiscard]] bool late_init() override;
  void set_clock_gating(bool enable) override;
  void set_power_gating(bool) override {}   // GC 11 GMC has none of its own (15.3; MMHUB PG is the SMU's)
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  void hw_fini() override;
  void sw_fini() override;

  // The GC step's GFXHUB joins the GART flushes once it is enabled (null: leaves them). `gc_powered` tells whether GC is up (9.5 step 1).
  void set_gfxhub(AmdNavi3xHub* gfxhub, IHubFirmwareFlush* firmware = nullptr);
  void set_gc_powered(bool powered) { gc_powered_ = powered; }

  const VramLocation& vram() const { return vram_; }
  const amd_core::PageTableGeometry& geometry() const { return geometry_; }
  // The windows for the GFXHUB enable of the GC step (9.4), valid after sw_init().
  const HubEnableConfig& hub_config() const { return hub_config_; }
  uint32_t vm_context_cntl() const { return vm_context_cntl_; }
  bool enabled() const { return enabled_; }
  BlockStatus status() const { return status_; }
  HubStatus hub_status() const { return hub_status_; }
  MemoryStatus memory_status() const { return memory_status_; }
  PowerStatus power_status() const { return power_status_; }

 private:
  [[nodiscard]] bool flush_gart_tlb() override;
  [[nodiscard]] bool fail_hub(HubStatus status);
  [[nodiscard]] bool fail_memory(MemoryStatus status);

  AmdNavi3xHub& mmhub_;
  AmdNavi3xMemory& memory_;
  IHdpFlush& hdp_;
  driver::ITimeSource& time_;
  const GmcBlockConfig& config_;
  AmdNavi3xHub* gfxhub_ = nullptr;
  IHubFirmwareFlush* gfx_firmware_ = nullptr;
  bool gc_powered_ = false;
  VramLocation vram_;
  amd_core::PageTableGeometry geometry_;
  HubEnableConfig hub_config_;
  uint32_t vm_context_cntl_ = 0;
  bool enabled_ = false;
  BlockStatus status_ = BlockStatus::kOk;
  HubStatus hub_status_ = HubStatus::kOk;
  MemoryStatus memory_status_ = MemoryStatus::kOk;
  PowerStatus power_status_ = PowerStatus::kOk;
};

}  // namespace hardware::amd_navi3x
