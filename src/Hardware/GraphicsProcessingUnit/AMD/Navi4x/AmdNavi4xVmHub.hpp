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

// The two virtual memory hubs of GC 12.0.x (docs/Hardware/AMD/Navi4x.md 9.3 to 9.5): GFXHUB 12.0 (GCVM_/GCMC_ registers, in the GC
// block) and MMHUB 4.1.0 (MMVM_/MMMC_). Both have the same layout and are programmed identically except where 9.3 and 9.4 say otherwise
// (the retry-fault interrupt and CP_DEBUG on GFXHUB; the invalidation semaphore and the private cache invalidation on MMHUB).
//
// The hub is programmed here from the Navi 4x register companion rather than through amd_core::AmdCoreVmHub, because 9.3 and 9.4
// differ from the common sequence of AmdgpuCore.md 9.6 / 9.7 in those points and in the disable sequence (ENABLE_ADVANCED_DRIVER_MODEL
// is cleared too). The pure address-space helpers of amd_core (geometry, windows, PTE encodings) are used by AmdNavi4xMemory.
//
// Registers of other contexts and invalidation engines are derived from the companion's first two instances (context 1 minus context
// 0 is the per-context stride, engine 1 minus engine 0 the per-engine stride); the companion lists the semaphore and the acknowledge of
// engine 0 only, and those take the request register's stride (see the status file).
//
// Locking: init() and disable() run during bring-up, from one thread. Every TLB flush of either hub goes through one AmdNavi4xTlb,
// whose lock 9.4 requires to be shared by both hubs.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMes.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGfxOff.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_navi4x {

enum class Hub : uint8_t { kGfx, kMm };
inline constexpr uint32_t kHubCount = 2;
inline constexpr uint32_t kHubVmids = 16;
inline constexpr uint32_t kInvalidationEngines = 18;
inline constexpr uint32_t kCpuFlushEngine = 17;   // 9.4: the direct flush uses engine 17

// The registers of one hub. Fields are taken from the GFXHUB names (the .cpp checks that the MMHUB fields are the same).
struct HubRegisters {
  reg::Reg fb_location_base, fb_offset;
  reg::Reg agp_base, agp_bot, agp_top, aperture_low, aperture_high, default_lsb, default_msb;
  reg::Reg l1_tlb_cntl, l2_cntl, l2_cntl2, l2_cntl3, l2_cntl4, l2_cntl5;
  reg::Reg fault_cntl, fault_cntl2, fault_status, fault_default_lo, fault_default_hi;
  reg::Reg identity_low_lo, identity_low_hi, identity_high_lo, identity_high_hi, identity_offset_lo, identity_offset_hi;
  reg::Reg context0_cntl, context1_cntl;
  reg::Reg context0_base_lo, context0_base_hi, context1_base_lo;
  reg::Reg context0_start_lo, context0_start_hi, context1_start_lo;
  reg::Reg context0_end_lo, context0_end_hi, context1_end_lo;
  reg::Reg inv_sem0, inv_req0, inv_req1, inv_ack0, inv_range_lo0, inv_range_hi0, inv_range_lo1;
  uint32_t l2_cntl3_default;     // 9.3 step 4
  bool has_cid2;                 // MMVM_L2_BANK_SELECT_RESERVED_CID2 (MMHUB only)
  reg::Reg cid2;
};
const HubRegisters& hub_registers(Hub hub);

// The registers of context `vmid` and invalidation engine `engine`, derived with the strides of the companion: `context0` is the
// register of context 0, and the stride is that of the context 0 / context 1 pair of the same kind (the LO32 pair for a HI32 register).
reg::Reg context_register(reg::Reg context0, reg::Reg context0_of_kind, reg::Reg context1_of_kind, uint32_t vmid);
reg::Reg engine_register(const HubRegisters& h, reg::Reg engine0, uint32_t engine);

inline constexpr uint32_t kL2Cntl4Default = 0xC1, kL2Cntl5Default = 0x3FE0;   // 9.3 step 4
inline constexpr uint32_t kL1TlbSystemAccessMode = 3;
inline constexpr uint32_t kMtypeUncached = 3;                                   // 9.2: 3 UC
inline constexpr uint32_t kRangeLoAll = 0xFFFFFFFFu, kRangeHiAll = 0x1F;        // 9.3 step 8
inline constexpr uint32_t kPrivateCacheInvalidation = 1u << 25;                 // 9.4 step 4

// What 9.3 programs.
struct HubConfig {
  uint64_t vram_start = 0, vram_end = 0;        // MC addresses (inclusive end)
  uint64_t gart_table = 0;                      // physical address of the GART table (4 KiB aligned; the valid bit is added)
  uint64_t gart_start = 0, gart_end = 0;        // MC addresses (inclusive end)
  uint64_t agp_start = 0xFFFFFFFFFFFFull, agp_end = 0;   // disabled: start above end
  uint64_t scratch_page = 0;                    // bus address of the system aperture default page
  uint64_t dummy_page = 0;                      // bus address of the fault default page
  uint64_t max_pfn = 0;                         // pages in a process address space (2^36 for 48 bits)
  uint8_t page_table_depth = 3;                 // contexts 1..15 (four levels)
  uint8_t page_table_block_size = 0;
  uint8_t bank_select = 9, bigk_fragment_size = 6;
  bool retry_faults = false;                    // RETRY_PERMISSION_OR_INVALID_PAGE_FAULT of contexts 1..15
  bool stop_on_faults = true;                   // step 9: 1 stops on faults, 0 redirects them to the dummy page
};
enum class HubStatus : uint8_t {
  kOk,
  kBadConfig,
  kSemaphoreTimeout,
  kAckTimeout,
  kDeviceLost,
  kPoweredOff,
  kBadVmid,
  kFirmware,    // the MES refused or did not answer a flush request (6.7)
  kGfxOffBusy,  // the PMFW refused DisallowGfxOff: the graphics core may be off, its registers were not touched (15.2)
};
const char* hub_status_name(HubStatus status);

// 9.5: the fault status and its client.
struct HubFault {
  uint32_t raw = 0;
  bool more_faults = false;
  uint8_t walker_error = 0;
  uint8_t permission_faults = 0;
  bool mapping_error = false;
  uint16_t cid = 0;
  bool write = false;            // RW
  uint8_t vmid = 0;
  const char* client = nullptr;  // the 9.5 name of the client, or nullptr for an id the table does not name
};
// 9.5 client tables: GFXHUB (one list), MMHUB (read and write lists).
const char* hub_client_name(Hub hub, uint32_t cid, bool write);
HubFault decode_hub_fault(Hub hub, uint32_t raw);

class AmdNavi4xVmHub {
 public:
  AmdNavi4xVmHub(AmdNavi4xMmio& mmio, Hub hub) : mmio_(mmio), hub_(hub), r_(hub_registers(hub)) {}
  AmdNavi4xVmHub(const AmdNavi4xVmHub&) = delete;
  AmdNavi4xVmHub& operator=(const AmdNavi4xVmHub&) = delete;

  Hub hub() const { return hub_; }
  const HubRegisters& registers() const { return r_; }
  AmdNavi4xMmio& mmio() const { return mmio_; }

  // 9.3 steps 1 to 9. Step 10 (the VMID 0 flush) is AmdNavi4xTlb's. kBadConfig, with nothing written, for an inconsistent config or a
  // hub whose block is absent.
  [[nodiscard]] HubStatus init(const HubConfig& config);
  // 9.3 last paragraph: every CONTEXTn_CNTL = 0, ENABLE_L1_TLB and ENABLE_ADVANCED_DRIVER_MODEL cleared, ENABLE_L2_CACHE cleared,
  // VM_L2_CNTL3 = 0.
  void disable();
  // 9.4: CONTEXTn_PAGE_TABLE_BASE_ADDR_LO32/HI32 = address | 1 (the caller flushes afterwards). False for a VMID above 15 or a
  // misaligned address.
  [[nodiscard]] bool set_page_directory(uint32_t vmid, uint64_t address);
  // 9.5: reads VM_L2_PROTECTION_FAULT_STATUS_LO32 (twice on GFXHUB: the second read is the valid one), decodes it and clears it by
  // setting bit 0 of VM_L2_PROTECTION_FAULT_CNTL.
  HubFault read_and_clear_fault();

 private:
  AmdNavi4xMmio& mmio_;
  Hub hub_;
  const HubRegisters& r_;
};

// 9.4: the direct TLB flush through invalidation engine 17, for both hubs under one lock. The HDP is flushed first (6.5), a GFXHUB
// flush is skipped (kPoweredOff) while the graphics core is powered off, MMHUB takes the engine semaphore and, outside a virtual
// function, sets the private cache invalidation bit afterwards. Every poll is the device time-out in 1 us steps.
//
// 6.7: once the MES runs (set_firmware()), steps 2 and 3 go to the firmware as one MISC "write register, wait for register" request
// on the pipe amd_core routes MISC to (the KIQ pipe with the unified MES, else the scheduler pipe); the semaphore and the private cache
// invalidation stay direct. A direct GFXHUB flush (no firmware) holds GFXOFF off around its register accesses (15.2).
//
// 9.4 flush by PASID: with the unified MES at scheduler version 0x84 or later, INV_TLBS on the KIQ pipe for GFXHUB and, for all hubs,
// MMHUB; otherwise every VMID whose PASID (recorded by map_pasid(), which also writes the IH lookup table) matches is flushed.
enum class FlushType : uint8_t { kLegacy = 0, kHeavyweight = 2 };
uint32_t invalidate_request(uint32_t vmid, FlushType type);
class AmdNavi4xTlb {
 public:
  AmdNavi4xTlb(AmdNavi4xVmHub& gfx, AmdNavi4xVmHub& mm, const HdpRemap& hdp, bool virtual_function)
      : gfx_(gfx), mm_(mm), hdp_(hdp), virtual_function_(virtual_function) {}

  // The graphics core's power state (true once its bring-up has started, false when it is powered off on suspend).
  void set_gfx_powered(bool powered) { __atomic_store_n(&gfx_powered_, powered, __ATOMIC_RELEASE); }
  bool gfx_powered() const { return __atomic_load_n(&gfx_powered_, __ATOMIC_ACQUIRE); }

  // One hub, one VMID. MMHUB always flushes with FLUSH_TYPE 0. The semaphore is released whatever happens after it was taken.
  [[nodiscard]] HubStatus flush(Hub hub, uint32_t vmid, FlushType type = FlushType::kLegacy);
  // Both hubs (GFXHUB first). A powered-off GFXHUB is not an error here. The first failure is returned; MMHUB is flushed anyway.
  [[nodiscard]] HubStatus flush_all(uint32_t vmid, FlushType type = FlushType::kLegacy);
  // 9.4: bind a page directory to VMID n on a hub, then flush it.
  [[nodiscard]] HubStatus bind(Hub hub, uint32_t vmid, uint64_t page_directory);

  // 6.7 / 9.4: the firmware route. `misc`: the MES pipe that takes MISC requests (null: flush directly). `pasid`: the pipe that takes
  // INV_TLBS (only with the unified MES at scheduler version 0x84 or later; null otherwise). Both pipes must stay alive until cleared
  // (set_firmware(nullptr, nullptr) before the MES stops).
  void set_firmware(amd_core::AmdCoreMes* misc, amd_core::AmdCoreMes* pasid);
  bool firmware_route() const;
  // 15.2: GFXOFF held off around a direct GFXHUB flush (null: GFXOFF is not used).
  void set_gfxoff(AmdNavi4xGfxOff* gfxoff) { __atomic_store_n(&gfxoff_, gfxoff, __ATOMIC_RELEASE); }

  // 9.4: the PASID of `vmid` on `hub` (0: none) into the IH lookup table, and remembered for flush_pasid(). False for a VMID above 15
  // or a part without the table.
  [[nodiscard]] bool map_pasid(Hub hub, uint32_t vmid, uint16_t pasid);
  uint16_t pasid_of(Hub hub, uint32_t vmid) const;
  // The same record without the register write, for a lookup-table write a ring emits itself (10.2 frame).
  void record_pasid(Hub hub, uint32_t vmid, uint16_t pasid);
  // 9.4 flush by PASID (`all_hubs`: MMHUB as well). INV_TLBS through the MES when it offers it, else the VMIDs that hold the PASID now
  // (none holding it: nothing is cached, kOk). kBadVmid for PASID 0.
  [[nodiscard]] HubStatus flush_pasid(uint16_t pasid, bool all_hubs, FlushType type = FlushType::kLegacy);
  // Requests sent to the firmware (6.7, INV_TLBS) since construction.
  uint64_t firmware_flushes() const { return __atomic_load_n(&firmware_flushes_, __ATOMIC_RELAXED); }

 private:
  [[nodiscard]] HubStatus flush_locked(Hub hub, uint32_t vmid, FlushType type);
  [[nodiscard]] HubStatus request_locked(AmdNavi4xMmio& m, const HubRegisters& h, Hub hub, uint32_t vmid, FlushType type);

  AmdNavi4xVmHub& gfx_;
  AmdNavi4xVmHub& mm_;
  HdpRemap hdp_;
  bool virtual_function_;
  bool gfx_powered_ = false;
  AmdNavi4xGfxOff* gfxoff_ = nullptr;
  amd_core::AmdCoreMes* misc_ = nullptr;    // under lock_
  amd_core::AmdCoreMes* pasid_ = nullptr;   // under lock_
  uint16_t pasids_[kHubCount][kHubVmids] = {};   // under lock_
  uint64_t firmware_flushes_ = 0;
  mutable kernel::Mutex lock_;
};

// 9.3: MMHUB clock gating (DISABLE_RDRET/WRRET_TAP_CHAIN_FGCG of DAGB0/DAGB1_CNTL_MISC2 cleared to gate, set to stop gating) and
// ATHUB (ATHUB_MISC_CNTL.CG_ENABLE, CG_MEM_LS_ENABLE). Both skip the write when nothing changes.
void set_mmhub_clock_gating(AmdNavi4xMmio& mmio, bool gate);
void set_athub_clock_gating(AmdNavi4xMmio& mmio, bool gate, bool light_sleep);

// 9.4: the PASID of each VMID goes to IH_VMID_0_LUT + n (GFXHUB) and IH_VMID_0_LUT_MM + n (MMHUB). The two registers are not in the
// Navi 4x companion: they are taken from the OSSSYS layout of Navi4x.Gc121Registers.md (segment 0, indices 0x0000 and 0x0010; the
// status file records it).
inline constexpr reg::Reg kIhVmid0Lut{reg::Block::kOsssys, 0, 0x0000};
inline constexpr reg::Reg kIhVmid0LutMm{reg::Block::kOsssys, 0, 0x0010};
[[nodiscard]] bool set_vmid_pasid(AmdNavi4xMmio& mmio, Hub hub, uint32_t vmid, uint16_t pasid);

}  // namespace hardware::amd_navi4x
