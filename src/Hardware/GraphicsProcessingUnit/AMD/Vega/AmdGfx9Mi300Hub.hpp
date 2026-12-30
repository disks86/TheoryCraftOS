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

// The VM hubs of the MI300 family (docs/Hardware/AMD/Vega.Mi300.md 2.2, 4, 5, 9.5): one GFXHUB 1.2 per XCC (hub n = logical XCC n)
// and one MMHUB 1.8 per AID (hub 8 + i = AID i). Each hub is a full copy, so every step runs on each copy:
//
//  - GFXHUB 1.2 GART enable (4 steps 1-8) on the XCCs of a logical mask (a partition's, 2.3, or all), fault defaults, disable, and the
//    XGMI information of XCC 0 with the PTE VRAM base offset (4, last paragraph);
//  - MMHUB 1.8 GART enable (5 steps 1-9) on every present AID with the five DAGB SDMA snoop overrides, its fault defaults (bare metal,
//    CRASH bits kept when redirecting), disable, the L1 TLB written through the PSP when the VF is told so (register ID 25), and the
//    framebuffer location of MMHUB instance 0;
//  - the MMIO flush of 9.5: engine 17, never the semaphore, the same flush first with FLUSH_TYPE 2, and the legacy VMID 0 flush of
//    every hub at GMC init. The KIQ flush belongs to the KIQ of the XCC (8.4) and is not here.
//
// The register layouts are hub::Layout values generated from Vega.Mi300Registers.md (AmdGfx9Mi300Registers.hpp), so the request word
// and the fault decode of AmdGfx9Hub apply unchanged.
//
// Threads: one kernel::Mutex serializes every sequence (they are read-modify-writes on shared hub registers) and the engine-17 flush.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Hub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mi300Mmio.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_gfx9 {

// What a VF needs from outside the hub: the RLC register path for the GC copies of MC_VM_AGP_* (4 step 2) and the PSP "program
// register without ring" call (5 step 3; FirmwarePspSmu.md).
class IAmdGfx9Mi300HubPlatform {
 public:
  [[nodiscard]] virtual bool rlc_write(uint32_t physical_xcc, uint32_t word, uint32_t value) = 0;
  [[nodiscard]] virtual bool psp_program_register(uint32_t id, uint32_t value) = 0;

 protected:
  IAmdGfx9Mi300HubPlatform() = default;
  ~IAmdGfx9Mi300HubPlatform() = default;
};

inline constexpr uint32_t kMi300PspRegMmhubL1TlbCntl = 25;   // PSP_REG_MMHUB_L1_TLB_CNTL (5 step 3)
inline constexpr uint32_t kMi300HubCount = kMi300MaxXcc + kMi300MaxAid;
inline constexpr uint32_t kMi300DagbCount = 5;
inline constexpr uint32_t kMi300DagbStride = 0x80;           // dwords between DAGBs
inline constexpr uint32_t kMi300DagbSdmaClientBit = 1u << 15;

// 9.1: VM 256 TiB, 4 levels, 9-bit blocks, translate-further on.
inline constexpr VmGeometry kMi300VmGeometry{uint64_t{1} << 48, 4, 9, true};

struct Mi300HubConfig {
  bool virtual_function = false;
  bool pdb0 = false;                  // context 0 through the PDB0 table (GPU attached to the CPU over XGMI, or VF page migration)
  bool cpu_attached = false;          // attached to the CPU over XGMI
  bool app_apu = false;               // APU in native mode (9.1)
  bool vf_xgmi_migration = false;     // the VF supports XGMI page migration: context 0 starts at vram_start
  bool mmhub_l1_indirect = false;     // the VF is told MC_VM_MX_L1_TLB_CNTL of the MMHUB is written through the PSP
  uint64_t fb_start = 0, fb_end = 0;  // MC addresses, inclusive end
  uint64_t vram_start = 0;
  uint64_t gart_pde = 0;              // context 0's page-table base (the PDB0 table's or the GART table's PDE)
  uint64_t gart_start = 0, gart_end = 0;
  uint64_t agp_start = amd_core::kAgpDisabledStart, agp_end = 0;
  uint64_t scratch_page = 0;          // MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR
  uint64_t dummy_page = 0;            // VM_L2_PROTECTION_FAULT_DEFAULT_ADDR
  VmGeometry geometry = kMi300VmGeometry;
};

// 4, last paragraph.
struct Mi300XgmiInfo {
  bool enabled = false;               // PF_MAX_REGION != 0 or attached to the CPU
  uint32_t nodes = 1;                 // PF_MAX_REGION + 1
  uint32_t node_id = 0;               // PF_LFB_REGION
  uint64_t node_segment_size = 0;     // PF_LFB_SIZE << 24
  uint64_t vram_base_offset = 0;      // MC_VM_FB_OFFSET << 24 + node_id * node_segment_size
};

// Hub numbers of 2.2.
[[nodiscard]] constexpr uint32_t mi300_gfxhub(uint32_t logical_xcc) { return kMi300GfxHubBase + logical_xcc; }
[[nodiscard]] constexpr uint32_t mi300_mmhub(uint32_t aid) { return kMi300MmHubBase + aid; }

class AmdGfx9Mi300Hubs {
 public:
  AmdGfx9Mi300Hubs(AmdGfx9Mi300Mmio& mmio, IAmdGfx9Mi300HubPlatform& platform) : mmio_(mmio), platform_(platform) {}
  AmdGfx9Mi300Hubs(const AmdGfx9Mi300Hubs&) = delete;
  AmdGfx9Mi300Hubs& operator=(const AmdGfx9Mi300Hubs&) = delete;

  // Whether hub h exists on this device (GFXHUB n for each XCC, MMHUB 8 + i for each AID).
  bool hub_present(uint32_t hub) const;

  // 4 steps 1-8 on the XCCs of `logical_xcc_mask` (a subset of the device's logical XCCs).
  [[nodiscard]] Mi300Status gfxhub_enable(uint32_t logical_xcc_mask, const Mi300HubConfig& config);
  // 4 "Disable" (the L2 part skipped on a VF).
  [[nodiscard]] Mi300Status gfxhub_disable(uint32_t logical_xcc_mask, bool virtual_function);
  // 4 "Fault defaults": every *_ENABLE_DEFAULT = redirect, CRASH_ON_NO_RETRY_FAULT and CRASH_ON_RETRY_FAULT = !redirect.
  [[nodiscard]] Mi300Status gfxhub_set_fault_default(uint32_t logical_xcc_mask, bool redirect);

  // 5 steps 1-9 on every present AID.
  [[nodiscard]] Mi300Status mmhub_enable(const Mi300HubConfig& config);
  // 5 "Disable".
  [[nodiscard]] Mi300Status mmhub_disable(bool virtual_function, bool l1_indirect);
  // 5 "Fault defaults" (bare metal only: kNotSupported on a VF, nothing written).
  [[nodiscard]] Mi300Status mmhub_set_fault_default(bool redirect, bool virtual_function);

  // 9.5: the MMIO flush of `vmid` on hub `hub` through engine 17, preceded by the same flush with FLUSH_TYPE 2.
  [[nodiscard]] Mi300Status flush(uint32_t hub, uint32_t vmid, FlushType type);
  // 9.5 last bullet: one legacy flush of VMID 0 on every hub (every GFXHUB, then every MMHUB). Stops at the first failure.
  [[nodiscard]] Mi300Status flush_all_legacy();
  // 9.7 through the hub: VM_L2_PROTECTION_FAULT_STATUS decoded, then cleared (bit 0 of VM_L2_PROTECTION_FAULT_CNTL).
  [[nodiscard]] Mi300Status read_and_clear_fault(uint32_t hub, HubFault* fault);

  // 4, last paragraph, from XCC 0. kDeviceLost when a register reads all-ones; kBadConfig for more than 8 nodes or a node ID above 7.
  [[nodiscard]] Mi300Status read_xgmi(bool cpu_attached, Mi300XgmiInfo* out);
  // 5: MC_VM_FB_LOCATION_BASE / TOP of MMHUB instance 0, each << 24 (TOP is the last 16 MiB unit's start).
  [[nodiscard]] Mi300Status read_fb_location(uint64_t* base, uint64_t* top);

 private:
  struct HubRef {
    const hub::Layout* layout;
    Mi300Block block;
    uint32_t instance;   // physical XCC or AID
  };
  [[nodiscard]] bool resolve(uint32_t hub, HubRef* out) const;
  void common_contexts(const HubRef& h, bool pdb0);
  void invalidation_ranges(const HubRef& h);
  void identity_off(const HubRef& h);
  void l2_setup(const HubRef& h, const ContextGeometry& g, bool tap_physical);
  void context0_base(const HubRef& h, const Mi300HubConfig& c);
  [[nodiscard]] Mi300Status flush_once(const HubRef& h, uint32_t vmid, FlushType type);

  AmdGfx9Mi300Mmio& mmio_;
  IAmdGfx9Mi300HubPlatform& platform_;
  kernel::Mutex mutex_;
};

}  // namespace hardware::amd_gfx9
