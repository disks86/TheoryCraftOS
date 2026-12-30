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

// One VM hub of a GFX9 GPU (docs/Hardware/AMD/Vega.md 9.5-9.7, 9.10): GFXHUB 1.0/1.1 in the graphics core, MMHUB 1.0, and the two
// MMHUB 9.4.1 instances of Arcturus. It programs the hub as 9.5 lists it (context 0 for the GART or the XGMI PDB0, the system
// aperture with the Raven2/Renoir last-256-KiB rule, the L1 TLB, the L2, the identity aperture, contexts 1-15, the invalidation
// engines), disables it, sets the fault behaviour and the fault interrupts, flushes the TLB from the CPU through engine 17 with the
// MMHUB semaphore and the UTCL2 dummy read, describes the ring-side flush, reads and clears the protection-fault status, and sets
// the MMHUB clock gating of 9.10.
//
// AmdgpuCore's AmdCoreVmHub is not used (status file, decision D10). Against 9.5 it differs in: context 0 START under PDB0; the PDB0
// aperture-disable values; skipping the aperture on a VF (except Vega 10) and the L2 and identity aperture on any VF; the last-256-KiB
// bug; ENABLE_RETRY_FAULT_INTERRUPT on GFXHUB only; ATC_EN; ENABLE_L2_FRAGMENT_PROCESSING = 1 on GC 9; VM_L2_CNTL3 / CNTL4 written from
// their reset values; context-0 depth and block size under PDB0; Aldebaran's forced retry; the dummy read of the request register; the
// heavyweight flush before (not after) the requested one on a Vega 20 hive; and it has no MMHUB 9.4.1 layout.
//
// Locking: one kernel::Mutex per hub serializes its read-modify-writes and the CPU flush through engine 17 (the driver's own). The
// registers are reached through AmdCoreMmio: every method is for thread context (the fault status read belongs to the deferred part
// of the interrupt path).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Hubs.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_gfx9 {

// The hubs of a chip: GFXHUB, MMHUB (instance 0) and, on Arcturus only, MMHUB1 (9.3 table, 9.5).
enum class HubId : uint8_t { kGfx, kMm0, kMm1 };
inline constexpr uint32_t kHubIdCount = 3;

enum class HubStatus : uint8_t {
  kOk,
  kAbsent,            // the chip has no such hub, the companions do not describe it (MMHUB 1.7, gap G-MMHUB17), or no such step
  kBadConfig,         // an argument outside its field or range
  kSemaphoreTimeout,  // engine 17's semaphore was not granted within the usual timeout
  kAckTimeout,        // the invalidation was not acknowledged within the usual timeout
  kDeviceLost,        // the device reads all-ones
  kKiqFailed,         // the KIQ did not run the flush (busy, no room, its fence never came)
};

enum class FlushType : uint8_t { kLegacy = 0, kLightweight = 1, kHeavyweight = 2 };
inline constexpr uint32_t kInvalidationEngines = 18;
inline constexpr uint32_t kDriverEngine = 17;            // 9.6: the CPU flush

// The layout of a hub of a chip, or nullptr when the chip has no such hub or no companion describes it (Aldebaran's MMHUB 1.7).
const hub::Layout* hub_layout(Chip chip, HubId id);
// Whether the chip has the hub at all (Aldebaran has an MMHUB even though its layout is missing).
bool hub_exists(Chip chip, HubId id);
// 9.6 step 1: the CPU and ring flushes take the invalidation semaphore on MMHUB only; never on a VF, on the original Picasso, on
// GC 9.4.2 (Aldebaran) or on multi-die parts.
bool hub_uses_semaphore(Chip chip, HubId id, bool virtual_function);
// 9.6 step 3 / 9.7: the UTCL2 ordering workaround, a dummy read on GFXHUB below GC 9.4.2.
bool hub_needs_dummy_read(Chip chip, HubId id);
// 9.6: the VM_INVALIDATE_ENGn_REQ word (PER_VMID 1 << vmid, FLUSH_TYPE, every INVALIDATE_L2_* and INVALIDATE_L1_PTES,
// CLEAR_PROTECTION_FAULT_STATUS_ADDR 0).
uint32_t invalidate_request(const hub::Layout& layout, uint32_t vmid, FlushType type);

// 9.3 / 9.5: the context register values of a VM geometry.
struct ContextGeometry {
  uint32_t depth;              // PAGE_TABLE_DEPTH of contexts 1-15: levels - 1, one less with translate-further
  uint32_t block_size;         // PAGE_TABLE_BLOCK_SIZE: 9 with translate-further, else block bits - 9
  uint32_t bank_select;        // VM_L2_CNTL3.BANK_SELECT: 12 with translate-further, else 9
  uint32_t bigk_fragment_size; // VM_L2_CNTL3.L2_CACHE_BIGK_FRAGMENT_SIZE: 9 with translate-further, else 6
  uint64_t max_pfn;            // vm_bytes >> 12
};
[[nodiscard]] bool context_geometry(const VmGeometry& geometry, ContextGeometry* out);

inline constexpr uint32_t kL2Cntl3Reset = 0x80100007u;   // 9.5 step 4: VM_L2_CNTL3 starts from its reset value
inline constexpr uint32_t kL2Cntl4Reset = 0x000000C1u;   // VM_L2_CNTL4

// What 9.5 programs.
struct HubInitConfig {
  bool virtual_function = false;
  uint64_t fb_start = 0, fb_end = 0;                 // VRAM in the MC space (inclusive end)
  uint64_t gart_pde = 0;                             // context 0's page-table base (the GART table's PDE, or the PDB0's)
  uint64_t gart_start = 0, gart_end = 0;             // inclusive end
  uint64_t agp_start = amd_core::kAgpDisabledStart, agp_end = 0;
  uint64_t scratch_page = 0;                         // MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR
  uint64_t dummy_page = 0;                           // VM_L2_PROTECTION_FAULT_DEFAULT_ADDR
  bool pdb0 = false;                                 // context 0 through a PDB0 (GPU attached to the CPU over XGMI)
  bool xgmi_cpu_attached = false;                    // VM_L2_CNTL4 physical page-table fetches
  bool retry_faults = false;                         // RETRY_PERMISSION_OR_INVALID_PAGE_FAULT of contexts 1-15
  VmGeometry geometry{};
};

// The decoded VM_L2_PROTECTION_FAULT_STATUS (9.7).
struct HubFault {
  uint32_t raw = 0;
  bool more_faults = false;
  uint8_t walker_error = 0;
  uint8_t permission_faults = 0;
  bool mapping_error = false;
  uint16_t cid = 0;
  bool write = false;
  uint8_t vmid = 0;
  bool fed = false;            // RAS poison (FED; GFXHUB only, MMHUB 1.0 and 9.4.1 have no such field)
};
HubFault decode_hub_fault(const hub::Layout& layout, uint32_t raw);

// 9.6 ring-side flush: what a ring emits before switching VMIDs (byte offsets in the register BAR for the packets of 10.7).
struct RingFlush {
  bool semaphore = false;      // step 1 / 4: WAIT_REG_MEM on sem_byte == 1, then write 0
  uint32_t sem_byte = 0;
  uint32_t base_lo_byte = 0, base_hi_byte = 0;   // step 2
  uint32_t pde_lo = 0, pde_hi = 0;
  uint32_t req_byte = 0, ack_byte = 0;           // step 3: write-then-wait
  uint32_t request = 0, ack_mask = 0;
};

class AmdGfx9Hub {
 public:
  AmdGfx9Hub(amd_core::AmdCoreMmio& mmio, Chip chip, const Bases& bases, HubId id);
  AmdGfx9Hub(const AmdGfx9Hub&) = delete;
  AmdGfx9Hub& operator=(const AmdGfx9Hub&) = delete;

  HubId id() const { return id_; }
  Chip chip() const { return chip_; }
  // Whether this unit can program the hub (a layout exists).
  bool present() const { return layout_ != nullptr; }
  const hub::Layout* layout() const { return layout_; }
  // The register word of a hub register (block base + index, plus the instance stride on MMHUB1). False for a missing register.
  [[nodiscard]] bool word(reg::Reg r, uint32_t* out) const;

  // 9.5 steps 1-8. Every register is resolved before the first write, so a hub is never left half-programmed.
  [[nodiscard]] HubStatus init(const HubInitConfig& config);
  // 9.5 "Disable".
  [[nodiscard]] HubStatus disable();
  // 9.5 last paragraph / 7.2 step 5.5: every *_PROTECTION_FAULT_ENABLE_DEFAULT = redirect, CRASH_ON_NO_RETRY_FAULT and
  // CRASH_ON_RETRY_FAULT = !redirect.
  [[nodiscard]] HubStatus set_fault_default(bool redirect);
  // 9.7: the RANGE, DUMMY_PAGE, PDE0, VALID, READ, WRITE, EXECUTE fault interrupts of contexts 0-15.
  [[nodiscard]] HubStatus set_fault_interrupts(bool enable);
  // 9.6 MMIO flush of one VMID through engine 17. `heavyweight_first` issues the FLUSH_TYPE 2 flush before the requested one (Vega 20
  // in an XGMI hive). The semaphore is released whatever happens after it was taken.
  [[nodiscard]] HubStatus flush(uint32_t vmid, FlushType type, bool virtual_function, bool heavyweight_first = false);
  // 9.6 flush of one VMID through the KIQ (once its ring is ready): one write-then-wait packet on engine 17's REQ / ACK pair with the
  // same request word and ACK bit as the MMIO flush, which also works while GFXOFF is active. No semaphore is taken (the KIQ path is a
  // single packet). `write_wait` is the 8.3 MEC gate: without it the request is a KIQ register write followed by KIQ reads of the ACK
  // register until the bit is set (the usual timeout). `heavyweight_first` as for flush().
  [[nodiscard]] HubStatus kiq_flush(amd_core::AmdCoreKiq& kiq, uint32_t vmid, FlushType type, bool write_wait, bool heavyweight_first,
                                    bool can_sleep = true);
  // CONTEXTn_PAGE_TABLE_BASE_ADDR_LO32/HI32 of a VMID.
  [[nodiscard]] HubStatus set_context_base(uint32_t vmid, uint64_t pde);
  // 9.6 ring-side flush on engine `engine` (0-17) of this hub.
  [[nodiscard]] HubStatus ring_flush(uint32_t engine, uint32_t vmid, uint64_t pde, bool virtual_function, RingFlush* out) const;
  // 9.7: VM_L2_PROTECTION_FAULT_STATUS (after the dummy read on GFXHUB below 9.4.2), decoded, then cleared by setting bit 0 of
  // VM_L2_PROTECTION_FAULT_CNTL.
  [[nodiscard]] HubStatus read_and_clear_fault(HubFault* fault);
  // 9.10 MMHUB clock gating (MMHUB 1.0 of Vega 10, 12, 20, Raven family, Renoir family): medium grain (ATC_L2_MISC_CG.ENABLE and the
  // DAGB CG-disable bits) and light sleep (MEM_LS_ENABLE). Each register is written only when it changes. kAbsent on GFXHUB, on
  // MMHUB 9.4.1 / 1.7 (9.10 does not list them) and for medium grain on the Raven family, whose DAGB0_CNTL_MISC2_RV is in no companion
  // (gap G-DAGBRV). Nothing is done (kOk) when the chip's clock-gating flags lack MC MGCG / MC LS.
  [[nodiscard]] HubStatus set_medium_grain_clock_gating(bool enable);
  [[nodiscard]] HubStatus set_light_sleep(bool enable);
  // MC_VM_FB_LOCATION_BASE / TOP (16 MiB units) and MC_VM_FB_OFFSET (GFXHUB only).
  [[nodiscard]] HubStatus read_fb_location(uint32_t* base, uint32_t* top);
  [[nodiscard]] HubStatus read_fb_offset(uint32_t* offset);

 private:
  void rmw(uint32_t word, uint32_t mask, uint32_t value) { (void)mmio_.update(word, mask, value); }
  [[nodiscard]] HubStatus flush_once(uint32_t vmid, FlushType type, bool semaphore, uint32_t sem, uint32_t req, uint32_t ack);
  [[nodiscard]] HubStatus kiq_flush_once(amd_core::AmdCoreKiq& kiq, uint32_t vmid, FlushType type, bool write_wait, uint32_t req,
                                         uint32_t ack, bool can_sleep);
  [[nodiscard]] bool clock_gating_registers(uint32_t* cg, uint32_t* dagb0, uint32_t* dagb1) const;

  amd_core::AmdCoreMmio& mmio_;
  Chip chip_;
  HubId id_;
  const hub::Layout* layout_;
  uint32_t bases_[3] = {};
  uint32_t base_count_ = 0;
  uint32_t instance_offset_ = 0;
  kernel::Mutex mutex_;
};

}  // namespace hardware::amd_gfx9
