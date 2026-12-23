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

// The memory controller of Navi 1x (docs/Hardware/AMD/Navi1x.md section 9): the MC windows read from the chip (9.1), the per-process
// page-table geometry and the PTE flags (9.1, 9.2: amd_core's GC 10 forms, checked against the document by the unit's tests), the hub
// programming of 9.3 for the GFXHUB (GC 10.1) and the MMHUB (2.0), HDP flush and read-cache invalidation (9.4), TLB invalidation and the
// binding of a page table to a VMID (9.5: direct with the MMHUB semaphore and the GFXHUB read-back, through the KIQ once it is ready, from
// a ring, the SDMA route for GART flushes on the GFXHUB), the PASID tables, and the fault interrupt of 9.6.
//
// Why the unit programs the hubs itself instead of amd_core::AmdCoreVmHub::init: Navi1x.md 9.3 differs from the core's common sequence
// in what a virtual function skips (the AGP/system aperture and the L2 cache, not contexts 1-15), in L2_CNTL3 (from its reset default),
// in the disable sequence (ENABLE_ADVANCED_DRIVER_MODEL cleared too, the L2 part skipped on a VF), and the CPU flush needs the GFXHUB
// read-back of GC before 10.3, which the core's flush_cpu() lacks. The page tables themselves are amd_core's (AmdCoreVm, AmdCoreGart).
//
// Locking. Each hub has one kernel::Mutex for invalidation engine 17 (the kernel's), held from the semaphore (or the request) to the
// acknowledge. init()/disable() run during bring-up and suspend, by one thread. handle_fault() reads and writes registers directly and
// takes no lock: it may run in the interrupt routine.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xKiq.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_navi1x {

enum class Hub : uint8_t { kGfx, kMm };

// The registers of one hub (MMIO bytes). Both hubs have the same fields; the generated MMHUB fields are checked against the GFXHUB ones.
struct HubRegisters {
  uint32_t l2_cntl, l2_cntl2, l2_cntl3, l2_cntl4, l2_cntl5;
  uint32_t fault_cntl, fault_cntl2, fault_status, fault_default_lo, fault_default_hi;
  uint32_t identity_low_lo, identity_low_hi, identity_high_lo, identity_high_hi, identity_offset_lo, identity_offset_hi;
  uint32_t context0_cntl;                                          // + 4 n
  uint32_t eng0_sem, eng0_req, eng0_ack;                           // + 4 n
  uint32_t eng0_range_lo, eng0_range_hi;                           // + 8 n
  uint32_t context0_base_lo, context0_base_hi;                     // + 8 n
  uint32_t context0_start_lo, context0_start_hi, context0_end_lo, context0_end_hi;   // + 8 n
  uint32_t default_addr_lsb, default_addr_msb;
  uint32_t agp_top, agp_bot, agp_base, aperture_low, aperture_high, l1_tlb_cntl;
  uint32_t ih_vmid_lut;                                            // IH_VMID_0_LUT(_MM) + 4 n
};
const HubRegisters& hub_registers(Hub hub);

inline constexpr uint32_t kVmids = 16;
inline constexpr uint32_t kInvalidationEngines = 18;
inline constexpr uint32_t kKernelEngine = 17;   // 9.5: the kernel's own flushes; 0-16 go to rings
inline constexpr uint32_t kRingEngines = 17;
inline constexpr uint32_t kFlushTimeoutUs = 100'000;   // 9.5: 1 us steps, 100 ms
inline constexpr uint32_t kL2Cntl3BankSelect = 9, kL2Cntl3BigkFragment = 6;
inline constexpr uint32_t kL2Cntl3BankSelectTf = 12, kL2Cntl3BigkFragmentTf = 9;

// 9.5 request value: PER_VMID_INVALIDATE_REQ 1 << vmid, FLUSH_TYPE << 16, INVALIDATE_L2_PTES/PDE0/PDE1/PDE2 and INVALIDATE_L1_PTES.
constexpr uint32_t invalidate_request(uint32_t vmid, uint32_t flush_type) {
  return (1u << (vmid & 15)) | (flush_type & 7u) << 16 | 0x1Fu << 19;
}
static_assert(invalidate_request(0, 0) == 0x00F80001u && invalidate_request(15, 0) == 0x00F88000u);

// --- 9.1 MC windows ------------------------------------------------------------------------------------------------------------------
struct McLocation {
  uint64_t fb_base = 0;        // GCMC_VM_FB_LOCATION_BASE.FB_BASE << 24
  uint64_t fb_offset = 0;      // GCMC_VM_FB_OFFSET << 24 (where VRAM lies in the physical space; the APU case)
  uint64_t vram_bytes = 0;     // RCC_CONFIG_MEMSIZE MiB
};
enum class McStatus : uint8_t { kOk, kNotReady, kDeviceLost };
// Reads the three registers. kNotReady while CONFIG_MEMSIZE reads 0xFFFFFFFF (the chip has not come out of reset, 4) or 0.
[[nodiscard]] McStatus read_mc_location(AmdNavi1xGc& gc, McLocation* out);
// Places VRAM, the GART (512 MiB by default, 9.1) and the AGP window with amd_core::place_mc_windows for GC 10.1.
[[nodiscard]] amd_core::McLayoutError place_mc(const McLocation& location, bool virtual_function, uint64_t gart_bytes,
                                               amd_core::McLayout* out);
inline constexpr uint64_t kDefaultGartBytes = 512ull << 20;

// --- 9.1, 9.2 page tables ------------------------------------------------------------------------------------------------------------
inline constexpr amd_core::IpVersion kGc10_1{10, 1, 0};
// The per-process geometry: 4 levels of 512 entries, depth 3, block size 0, 48 bits, no translate-further (amd_core's GC 10 values).
[[nodiscard]] bool page_geometry(amd_core::PageTableGeometry* out);
[[nodiscard]] bool addressing(amd_core::AddressingProfile* out);
// 9.2: a GART entry: MTYPE UC, EXECUTABLE, READABLE, WRITEABLE, VALID, plus SYSTEM and SNOOPED for system memory.
[[nodiscard]] bool gart_pte_flags(bool system_memory, bool snooped, uint64_t* flags);
// 9.2: the sparse (PRT) page: PRT | SNOOPED | LOG | SYSTEM, VALID clear.
inline constexpr uint64_t kPrtEntry = (1ull << 51) | (1ull << 2) | (1ull << 55) | (1ull << 1);

// --- 9.3 hub programming -------------------------------------------------------------------------------------------------------------
struct HubSetup {
  bool virtual_function = false;
  uint64_t fb_start = 0, fb_end = 0;                       // MC addresses of VRAM (end inclusive)
  uint64_t agp_start = amd_core::kAgpDisabledStart, agp_end = 0;
  uint64_t gart_table = 0;                                 // physical address of the GART table (4 KiB aligned)
  uint64_t gart_start = 0, gart_end = 0;                   // the GART window (end inclusive)
  uint64_t scratch_page = 0, dummy_page = 0;               // physical, 4 KiB aligned
  uint64_t max_pfn = 0;                                    // pages of a per-process VM (contexts 1-15 end at max_pfn - 1)
  bool translate_further = false;                          // never on Navi 1x; kept for L2_CNTL3's two value pairs
  bool retry_faults = false;                               // RETRY_PERMISSION_OR_INVALID_PAGE_FAULT of contexts 1-15
};
enum class GmcStatus : uint8_t {
  kOk,
  kBadArgument,
  kSemaphoreTimeout,   // MMHUB INVALIDATE_ENG17_SEM never read 1
  kAckTimeout,         // the ACK bit never came (the semaphore was released)
  kDeviceLost,         // a register read all-ones
  kKiqFailed,          // the KIQ path did not complete
  kSdmaFailed,         // the SDMA GART flush job failed
};

// The SDMA route of the GC 10.1 workaround (9.5): an empty job on the kernel's SDMA ring whose VM-flush preamble binds the GART root and
// does the write-then-wait invalidation, waited for by its fence. Installed once that ring runs; implemented by the SDMA layer.
class IAmdNavi1xGartFlush {
 public:
  // Whether the SDMA ring runs; while it does not (before its start, after a failed ring test or reset), flushes take the direct path.
  virtual bool gart_flush_ready() const = 0;
  [[nodiscard]] virtual bool flush_gart() = 0;

 protected:
  ~IAmdNavi1xGartFlush() = default;
};

// The decoded fault of 9.6.
struct VmFault {
  Hub hub = Hub::kGfx;
  uint64_t address = 0;          // src_data[0] << 12 | (src_data[1] & 0xF) << 44
  bool retry = false, read = false, write_access = false, execute = false;   // src_data[1] bits 7, 6, 5, 4
  uint8_t vmid = 0;              // from the IV (the status VMID is in `status_vmid`)
  uint16_t pasid = 0;
  uint32_t status = 0;           // L2_PROTECTION_FAULT_STATUS (second read on the GFXHUB)
  bool more_faults = false;
  uint8_t walker_error = 0, permission_faults = 0;
  bool mapping_error = false;
  uint16_t cid = 0;
  bool rw = false, atomic = false;
  uint8_t status_vmid = 0;
};
// Decodes the IV of a fault (client VMC 0x12: MMHUB, UTCL2 0x1B: GFXHUB); false for another client.
[[nodiscard]] bool decode_fault_iv(const amd_core::IvEntry& iv, VmFault* fault);
// Decodes L2_PROTECTION_FAULT_STATUS into `fault`.
void decode_fault_status(uint32_t status, VmFault* fault);

class AmdNavi1xHub {
 public:
  AmdNavi1xHub(AmdNavi1xGc& gc, Hub hub) : gc_(gc), hub_(hub), r_(hub_registers(hub)) {}
  AmdNavi1xHub(const AmdNavi1xHub&) = delete;
  AmdNavi1xHub& operator=(const AmdNavi1xHub&) = delete;

  Hub hub() const { return hub_; }
  const HubRegisters& registers() const { return r_; }

  // 9.3 steps 1-8. kBadArgument (nothing written) for misaligned or inverted windows or max_pfn 0.
  [[nodiscard]] GmcStatus init(const HubSetup& setup);
  // 9.3 "To disable a hub".
  void disable(bool virtual_function);
  // 9.3 "Fault defaults": redirect to the dummy page (true) or stop the engine (false).
  void set_fault_defaults(bool redirect);
  // 9.3: the seven *_PROTECTION_FAULT_ENABLE_INTERRUPT bits of CONTEXT0..15_CNTL.
  void set_fault_interrupts(bool enable);
  // 9.5 direct flush through engine 17.
  [[nodiscard]] GmcStatus flush_direct(uint32_t vmid, uint32_t flush_type = 0);
  // CONTEXTn_PAGE_TABLE_BASE_ADDR of a VMID (`pde` already carries VALID).
  [[nodiscard]] bool set_context_base(uint32_t vmid, uint64_t pde);
  // 9.5 PASID mapping: IH_VMID_n_LUT(_MM) = pasid.
  [[nodiscard]] bool set_ih_pasid(uint32_t vmid, uint16_t pasid);
  // 9.6 steps 1-3: the status (twice on the GFXHUB of GC 10.1), acknowledged; filled into `fault`.
  void read_and_ack_fault(VmFault* fault);

 private:
  uint32_t l2_cntl3_default_ = 0;
  bool l2_cntl3_captured_ = false;
  AmdNavi1xGc& gc_;
  Hub hub_;
  const HubRegisters& r_;
  kernel::Mutex engine_lock_;
};

// 9.5 "Flush from a ring": the VM-flush preamble of a PM4 ring (graphics, compute or KIQ) whose invalidation engine is `engine` (0-16):
// MMHUB semaphore wait, the context base, the write-then-wait invalidation, the semaphore release, and PFP_SYNC_ME on a graphics ring.
// The writer is refused for a bad engine or VMID.
void emit_vm_flush(amd_core::AmdCorePm4Writer& writer, RingKind kind, Hub hub, const CpFirmware& firmware, uint32_t engine, uint32_t vmid,
                   uint64_t pde, uint32_t flush_type = 0);
// The words emit_vm_flush() takes.
uint32_t vm_flush_words(RingKind kind, Hub hub, const CpFirmware& firmware);
inline constexpr uint32_t kSemaphoreWaitInterval = 0x20;   // not given by 9.5; the write-then-wait interval of 6.6

// 10.4 "HDP flush" from a PM4 ring: WAIT_REG_MEM OPERATION 1 between BIF_BX_PF_GPU_HDP_FLUSH_REQ and _DONE with the ring's bit
// (graphics pipe p: CP0 << p, compute pipe p: CP2 << p, KIQ: CP9). The writer is refused for a pipe outside its range.
void emit_hdp_flush(amd_core::AmdCorePm4Writer& writer, RingKind kind, uint32_t pipe);
uint32_t hdp_flush_ring_bit(RingKind kind, uint32_t pipe);   // 0 for a bad pipe

// Assigns invalidation engines 0-16 of each hub to rings, first free first; false when a hub runs out.
class AmdNavi1xEngineMap {
 public:
  [[nodiscard]] bool take(Hub hub, uint32_t* engine);
  void give_back(Hub hub, uint32_t engine);
  uint32_t used(Hub hub) const { return __builtin_popcount(used_[hub == Hub::kGfx ? 0 : 1]); }

 private:
  uint32_t used_[2] = {0, 0};
};

struct GmcSetup {
  HubSetup gfx;        // GFXHUB
  HubSetup mm;         // MMHUB
  bool fault_redirect = true;
};

// The whole memory controller: both hubs, the HDP and the routing of flushes.
class AmdNavi1xGmc {
 public:
  explicit AmdNavi1xGmc(AmdNavi1xGc& gc) : gc_(gc), gfx_(gc, Hub::kGfx), mm_(gc, Hub::kMm) {}
  AmdNavi1xGmc(const AmdNavi1xGmc&) = delete;
  AmdNavi1xGmc& operator=(const AmdNavi1xGmc&) = delete;

  AmdNavi1xHub& hub(Hub h) { return h == Hub::kGfx ? gfx_ : mm_; }

  // 9.3 enable order: GFXHUB, MMHUB, HDP init (HDP_MISC_CNTL.FLUSH_INVALIDATE_CACHE), HDP flush, fault defaults, VMID 0 flush on both
  // hubs. On a failure both hubs are disabled again.
  [[nodiscard]] GmcStatus enable(const GmcSetup& setup);
  void disable();
  bool enabled() const { return enabled_; }

  // 9.4: a write to the remapped flush register (0x7F000; a VF, which has no remap, writes HDP_MEM_COHERENCY_FLUSH_CNTL).
  void hdp_flush();
  // 9.4: HDP_READ_CACHE_INVALIDATE = 1, read back.
  void hdp_invalidate();

  // Routes the flushes of 9.5: through the KIQ when `kiq` is set and its ring is ready, else direct. Pass null to fall back to MMIO
  // (before the KIQ is up, or after a reset took it down).
  void set_kiq(AmdNavi1xKiq* kiq, amd_core::AmdCoreRing* kiq_ring) {
    kiq_ = kiq;
    kiq_ring_ = kiq_ring;
  }
  void set_gart_flush(IAmdNavi1xGartFlush* sdma) { sdma_ = sdma; }
  // 9.5: the TLB flush of one VMID on one hub. A GFXHUB VMID 0 flush goes through the SDMA route when it is installed.
  [[nodiscard]] GmcStatus flush_tlb(Hub hub, uint32_t vmid, uint32_t flush_type = 0, bool can_sleep = true);
  // 9.5 PASID mapping: both IH LUTs and the ATHUB entry (VALID, PASID) of a VMID 1-15; `pasid` 0 clears the ATHUB entry.
  [[nodiscard]] bool map_pasid(uint32_t vmid, uint16_t pasid);
  // 9.5: flushes every VMID 1-15 whose ATHUB entry is valid and holds `pasid`, on the GFXHUB or on both hubs. kOk when none matches.
  [[nodiscard]] GmcStatus flush_pasid(uint16_t pasid, bool all_hubs, uint32_t flush_type = 0);
  // 9.6: decodes the IV and the hub's status and acknowledges it; false for an IV that is not a fault. Safe in the interrupt routine.
  [[nodiscard]] bool handle_fault(const amd_core::IvEntry& iv, VmFault* fault);

 private:
  AmdNavi1xGc& gc_;
  AmdNavi1xHub gfx_, mm_;
  AmdNavi1xKiq* kiq_ = nullptr;
  amd_core::AmdCoreRing* kiq_ring_ = nullptr;
  IAmdNavi1xGartFlush* sdma_ = nullptr;
  bool virtual_function_ = false;
  bool enabled_ = false;
};

}  // namespace hardware::amd_navi1x
