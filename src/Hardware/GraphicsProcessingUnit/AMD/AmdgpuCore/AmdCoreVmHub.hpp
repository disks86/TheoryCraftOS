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

// One VM hub (GFXHUB or MMHUB) of an amdgpu-generation device (docs/Hardware/AMD/AmdgpuCore.md 9.6 to 9.9): the hardware init and disable
// sequences, the CPU TLB flush through an invalidation engine with the MMHUB semaphore, the per-context page-table base, the protection
// fault status, and the assignment of invalidation engines to rings. The registers come from the generated HubLayout of the hub version
// (AmdCoreRegisterTables.hpp), so one piece of code programs every hub the document lists.
//
// Locking: a hub is programmed by one thread at a time (init and disable during bring-up; flush_cpu() is serialized by the caller per
// invalidation engine: engine 17 is the driver's own). The registers are reached through AmdCoreMmio, so nothing here may run in an
// interrupt routine (the indirect fallback takes a mutex).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"

namespace hardware::amd_core {

enum class HubKind : uint8_t { kGfx, kMm };

// The layout of a hub version the document lists, or nullptr: GFXHUB by GC version (9.x -> 1.0, 10.1 -> 2.0, 10.3 -> 2.1, 11.0 -> 3.0,
// 12.0 -> 12.0), MMHUB by its own IP version (1.0, 2.0, 3.0, 4.1, any revision).
const reg::HubLayout* gfxhub_layout(IpVersion gc);
const reg::HubLayout* mmhub_layout(IpVersion mmhub);

inline constexpr uint32_t kInvalidationEngines = 18;
inline constexpr uint32_t kDriverEngine = 17;                // GART flushes from the CPU
inline constexpr uint32_t kRingEngineMask = 0x1FFF3;         // engines handed to rings (2 and 3 are the firmware's)
enum class FlushType : uint8_t { kLegacy = 0, kLightweight = 1, kHeavyweight = 2 };

// Whether a CPU flush on this hub takes the invalidation semaphore (9.7 step 1): never on GFXHUB or a VF; on GC 9 both MMHUB instances
// except on GC 9.4.2, the multi-AID parts (9.4.3, 9.4.4, 9.5.0) and Picasso; on GC 10 to 12 MMHUB 0 only.
bool hub_uses_semaphore(HubKind kind, uint32_t instance, IpVersion gc, bool virtual_function, bool picasso);
// The errata of 9.7: an extra heavyweight flush after the requested one on GC 9.4.0 with XGMI and on GC 9.4.3, 9.4.4 and 9.5.0.
bool hub_needs_extra_heavyweight(IpVersion gc, bool xgmi);
// The VM_INVALIDATE_ENGn_REQ value for a VMID: PER_VMID_INVALIDATE_REQ = 1 << vmid, FLUSH_TYPE, and every INVALIDATE_* bit.
uint32_t invalidate_request(const reg::HubLayout& layout, uint32_t vmid, FlushType type);

// Invalidation engines for rings (9.7 "Engine assignment"). Each ring names its hub and a share group: rings of the same non-zero group
// and hub share one engine (the SDMA page ring with its SDMA ring, the JPEG decode rings). False when a hub runs out of engines.
struct RingEngineRequest {
  HubKind hub = HubKind::kGfx;
  uint8_t share_group = 0;   // 0: an engine of its own
};
struct EnginePolicy {
  bool mes = false;          // GFXHUB engine 5 is the MES's
  bool unified_mes = false;  // and engine 6
  bool umsch = false;        // MMHUB engine 3 is the UMSCH's (outside the ring mask anyway)
};
[[nodiscard]] bool assign_invalidation_engines(const EnginePolicy& policy, ArrayView<const RingEngineRequest> rings, ArrayView<uint8_t> engines);

// The decoded VM_L2_PROTECTION_FAULT_STATUS (9.9).
struct HubFaultStatus {
  uint32_t raw = 0;
  bool more_faults = false;
  uint8_t walker_error = 0;
  uint8_t permission_faults = 0;
  bool mapping_error = false;
  uint16_t cid = 0;
  bool write = false;         // RW
  bool atomic = false;
  uint8_t vmid = 0;
  bool vf = false;
  uint8_t vfid = 0;
  bool prt = false;
};
HubFaultStatus decode_fault_status(const reg::HubLayout& layout, uint32_t raw);
// The GFXHUB 3.0 client names of 9.9 ("CB/DB", "CPC", ...), or nullptr for an ID the document does not name.
const char* gfxhub3_client_name(uint16_t cid);

// What 9.6 programs.
struct HubInitConfig {
  bool virtual_function = false;
  uint64_t fb_start = 0, fb_end = 0;            // MC addresses of the VRAM window
  uint64_t gart_pde = 0;                        // the PDE of the GART table (its MC address with VALID set)
  uint64_t gart_start = 0, gart_end = 0;
  uint64_t agp_start = kAgpDisabledStart, agp_end = 0;
  uint64_t scratch_page_bus = 0;                // MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR
  uint64_t dummy_page_bus = 0;                  // VM_L2_PROTECTION_FAULT_DEFAULT_ADDR
  PageTableGeometry geometry;                   // depth, block size, max_pfn, VM_L2_CNTL3 values
  bool retry_faults = false;                    // RETRY_PERMISSION_OR_INVALID_PAGE_FAULT of contexts 1 to 15
  bool xgmi_cpu_attached = false;               // 9.11: page tables fetched by physical address (VM_L2_CNTL4)
  bool fault_enable_default = true;             // step 10: the value of every *_PROTECTION_FAULT_ENABLE_DEFAULT
};
enum class HubError : uint8_t { kNone, kBadConfig, kSemaphoreTimeout, kAckTimeout, kDeviceLost };

class AmdCoreVmHub {
 public:
  // `segment_bases` are the word bases of the hub's IP instance (GC for GFXHUB, MMHUB for MMHUB) from the discovery table.
  AmdCoreVmHub(AmdCoreMmio& mmio, const reg::HubLayout& layout, HubKind kind, ArrayView<const uint32_t> segment_bases)
      : mmio_(mmio), layout_(layout), kind_(kind), bases_(segment_bases) {}

  HubKind kind() const { return kind_; }
  const reg::HubLayout& layout() const { return layout_; }
  // The absolute register word of a hub register (base[segment] + offset); 0 when the segment is not in the table (never accessed).
  [[nodiscard]] bool word(reg::Reg r, uint32_t* out) const;

  // 9.6 steps 1 to 10 on this hub. Step 11 (HDP flush, then a VMID 0 flush on every hub) is the caller's once both hubs are set up.
  [[nodiscard]] HubError init(const HubInitConfig& config);
  // 9.6 last paragraph: every CONTEXTn_CNTL = 0, ENABLE_L1_TLB and ENABLE_L2_CACHE cleared, VM_L2_CNTL3 = 0.
  void disable();

  // 9.7 CPU flush of one VMID through engine `engine`: semaphore (when `semaphore`), REQ, wait for the ACK bit, release; then the extra
  // heavyweight flush when `extra_heavyweight`; then the MMHUB private invalidation (bit 25 of VM_L2_BANK_SELECT_RESERVED_CID2) when asked.
  // The semaphore is released whatever happens after it was taken.
  [[nodiscard]] HubError flush_cpu(uint32_t engine, uint32_t vmid, FlushType type, bool semaphore, bool extra_heavyweight = false,
                                   bool private_invalidation = false);
  // CONTEXTn_PAGE_TABLE_BASE_ADDR_LO32/HI32 of a VMID (the CPU form of the ring flush's step 2).
  [[nodiscard]] bool set_context_base(uint32_t vmid, uint64_t pde);
  // 9.9: reads VM_L2_PROTECTION_FAULT_STATUS (after a dummy read on GFXHUB), decodes it, and sets CLEAR_PROTECTION_FAULT_STATUS_ADDR.
  [[nodiscard]] bool read_and_clear_fault(HubFaultStatus* status);

 private:
  [[nodiscard]] bool write(reg::Reg r, uint32_t value, uint32_t index_stride = 0, uint32_t index = 0);
  [[nodiscard]] bool update(reg::Reg r, uint32_t mask, uint32_t value);
  [[nodiscard]] bool read(reg::Reg r, uint32_t* value, uint32_t index_stride = 0, uint32_t index = 0);

  AmdCoreMmio& mmio_;
  const reg::HubLayout& layout_;
  HubKind kind_;
  ArrayView<const uint32_t> bases_;
};

}  // namespace hardware::amd_core
