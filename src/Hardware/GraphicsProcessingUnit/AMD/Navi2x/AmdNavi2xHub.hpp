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

// The three VM hubs of GFX10.3 (docs/Hardware/AMD/Navi2x.md 9.1 to 9.6, after Navi1x.md 9.3, 9.5 and 9.6): GFXHUB 2.1 (every chip),
// MMHUB 2.1 (the discrete chips) and MMHUB 2.3 (the APUs; 2.4.0 and 2.4.1 are programmed as 2.3). One class programs all three from a
// table of the hub's registers (HubRegs, built from the generated AmdNavi2xRegisters.hpp) whose per-context and per-engine distances are
// taken from the companion: the GFXHUB and MMHUB 2.1 page-table pairs repeat every 2 dwords and the engines every dword, MMHUB 2.3
// repeats both every 8 dwords. That is why the unit does not use AmdgpuCore's AmdCoreVmHub, whose loops use the GFXHUB distances.
//
// What a hub does: the hardware init of 9.3 (GART in context 0, system aperture, L1 TLB, L2, identity aperture off, contexts 1-15,
// engine ranges, with the GFX10.3 retry-fault interrupt and the virtual-function rules), the fault defaults, disable, the CPU TLB flush
// through invalidation engine 17 (with the MMHUB semaphore; no read-back of the request on GC 10.3), the page-table base of a VMID, the
// fault status read and acknowledge; on the GFXHUB also the UTCL2 harvest of Van Gogh and Rembrandt, the halt before a mode-2 reset or
// shutdown, and the mode-2 save and restore; on the MMHUB its clock gating.
//
// Locking: init, disable, halt and the save / restore run during bring-up and reset, one thread at a time (the caller's order). flush()
// and set_context_base() may be called by any thread: they take the hub's lock (engine 17 is the driver's own engine, one request at a
// time). Registers are reached through amd_core::AmdCoreMmio, so nothing here runs in an interrupt routine.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRegisters.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_navi2x {

enum class HubKind : uint8_t { kGfx, kMm };
enum class HubStatus : uint8_t {
  kOk,
  kBadArgument,       // a configuration the registers cannot hold, a VMID or engine out of range
  kNotSupported,      // the hub has no such register or step (MMHUB 2.1 light sleep, a GFXHUB-only step on an MMHUB)
  kSemaphoreTimeout,  // the engine semaphore was not granted within 100 ms
  kAckTimeout,        // the invalidation was not acknowledged within 100 ms
  kBusyTimeout,       // GRBM_STATUS2 kept EA_BUSY or EA_LINK_BUSY for 1000 x 100 us (halt)
  kDeviceLost,        // a register read all-ones where that cannot be a value
};
const char* hub_status_name(HubStatus status);

// A register of a hub: segment and dword index inside the block (the bases come from the discovery table). `present` false: the hub
// version has no such register.
struct HubReg {
  uint8_t segment = 0;
  uint32_t index = 0;
  bool present = false;
};

// The registers one hub sequence touches, and the distances of the repeated ones.
struct HubRegs {
  const char* name;
  HubKind kind;
  HubReg fb_location_base, fb_location_top, fb_offset;
  HubReg agp_base, agp_bot, agp_top, system_aperture_low, system_aperture_high, default_addr_lsb, default_addr_msb;
  HubReg l1_tlb_cntl, l2_cntl, l2_cntl2, l2_cntl3, l2_cntl4, l2_cntl5;
  HubReg fault_cntl, fault_cntl2, fault_status, fault_default_lo, fault_default_hi;
  HubReg identity_low_lo, identity_low_hi, identity_high_lo, identity_high_hi, identity_offset_lo, identity_offset_hi;
  HubReg context0_cntl, context0_base_lo, context0_base_hi, context0_start_lo, context0_start_hi, context0_end_lo, context0_end_hi;
  HubReg eng0_sem, eng0_req, eng0_ack, eng0_range_lo, eng0_range_hi;
  uint32_t context_cntl_distance;   // CONTEXT1_CNTL - CONTEXT0_CNTL
  uint32_t context_pair_distance;   // CONTEXT1_PAGE_TABLE_BASE_ADDR_LO32 - CONTEXT0_... (the same for start and end)
  uint32_t engine_distance;         // INVALIDATE_ENG1_REQ - ENG0_REQ (also used for SEM and ACK)
  uint32_t engine_range_distance;   // INVALIDATE_ENG1_ADDR_RANGE_LO32 - ENG0_...
};
const HubRegs& gfxhub21_regs();
const HubRegs& mmhub21_regs();
const HubRegs& mmhub23_regs();
// The MMHUB table of a sequence selection (A5); nullptr for kUnknown.
const HubRegs* mmhub_regs(MmhubSequences sequences);

inline constexpr uint32_t kHubVmids = 16;
inline constexpr uint32_t kHubEngines = 18;
inline constexpr uint32_t kKernelEngine = 17;          // 9.5: the kernel's own flushes
inline constexpr uint32_t kHubPollIterations = 100'000;   // 1 us steps, 100 ms (9.5)
inline constexpr uint32_t kHaltPolls = 1000;           // 9.3: 1000 tries, 100 us apart
inline constexpr uint32_t kHaltPollIntervalUs = 100;

// The legacy flush request of 9.5: PER_VMID_INVALIDATE_REQ = 1 << vmid, FLUSH_TYPE 0, INVALIDATE_L2_PTES, _PDE0, _PDE1, _PDE2, _L1_PTES.
constexpr uint32_t hub_flush_request(uint32_t vmid) { return 0x00F80000u | (1u << (vmid & 15)); }

// What 9.3 programs (MC addresses in bytes).
struct HubConfig {
  bool virtual_function = false;
  uint64_t fb_start = 0, fb_end = 0;        // the video-memory window (end inclusive)
  uint64_t agp_start = 0xFFFFFFFFFFFFull;   // no AGP aperture: bottom above top
  uint64_t agp_end = 0;
  uint64_t gart_pde = 0;                    // the GART table's physical address | VALID (Navi1x.md 9.3 step 1)
  uint64_t gart_start = 0, gart_end = 0;    // the GART window (end inclusive, 4 KiB aligned start)
  uint64_t scratch_page = 0;                // SYSTEM_APERTURE_DEFAULT_ADDR
  uint64_t dummy_page = 0;                  // PROTECTION_FAULT_DEFAULT_ADDR
  uint64_t vm_pages = uint64_t{1} << 36;    // pages of a process space (48-bit addresses): contexts 1-15 end at vm_pages - 1
  bool translate_further = false;           // L2_CNTL3 BANK_SELECT 12 / BIGK 9 instead of 9 / 6
  bool retry_faults = true;                 // RETRY_PERMISSION_OR_INVALID_PAGE_FAULT of contexts 1-15
};

// The decoded L2_PROTECTION_FAULT_STATUS (9.6).
struct HubFault {
  uint32_t raw = 0;
  bool more_faults = false;
  uint8_t walker_error = 0;
  uint8_t permission_faults = 0;
  bool mapping_error = false;
  uint16_t cid = 0;
  bool write = false;
  bool atomic = false;
  uint8_t vmid = 0;
  bool vf = false;
  uint8_t vfid = 0;
};
HubFault decode_hub_fault(uint32_t raw);

// 9.6: the faulting address and the retry flag from an interrupt vector's source data.
constexpr uint64_t fault_address(uint32_t src_data0, uint32_t src_data1) {
  return uint64_t{src_data0} << 12 | uint64_t{src_data1 & 0xFu} << 44;
}
constexpr bool fault_is_retry(uint32_t src_data1) { return (src_data1 & 0x80u) != 0; }

// The client a fault status CID names (9.3 table): the GFXHUB list, or the MMHUB list of the version's client table (A5) for a read or
// a write. nullptr: the CID has no entry (reported as unknown).
const char* gfxhub_client_name(uint32_t cid);
const char* mmhub_client_name(MmhubClients clients, bool write, uint32_t cid);

// The GFXHUB registers the mode-2 reset loses (9.3), in save order.
struct HubSaveArea {
  static constexpr uint32_t kGlobalRegisters = 17;
  static constexpr uint32_t kPerVmid = 7;   // CONTEXTn_CNTL, base lo/hi, start lo/hi, end lo/hi
  uint32_t global[kGlobalRegisters] = {};
  uint32_t context[kHubVmids][kPerVmid] = {};
  uint32_t l1_tlb_cntl = 0;
  bool valid = false;
};

class AmdNavi2xHub {
 public:
  // `bases` are the block's segment bases from the discovery table (GC for the GFXHUB, MMHUB for an MMHUB; three entries, 0 where the
  // block has no such segment).
  AmdNavi2xHub(amd_core::AmdCoreMmio& mmio, const HubRegs& regs, const uint32_t (&bases)[3]);
  AmdNavi2xHub(const AmdNavi2xHub&) = delete;
  AmdNavi2xHub& operator=(const AmdNavi2xHub&) = delete;

  HubKind kind() const { return regs_.kind; }
  const HubRegs& regs() const { return regs_; }
  // The dword index of a hub register, false when the hub has no such register or its segment has no base.
  [[nodiscard]] bool word(const HubReg& r, uint32_t* out) const;

  // 9.3 steps 1-8 (Navi1x.md 9.3 with the GFX10.3 differences). Every register the sequence writes must exist before the first write.
  [[nodiscard]] HubStatus init(const HubConfig& config);
  // Fault defaults (9.3): every *_ENABLE_DEFAULT bit set, the CRASH bits clear; or (enable false) the opposite: a fault stops the engine.
  [[nodiscard]] HubStatus set_fault_defaults(bool enable);
  // Every CONTEXTn_CNTL 0, ENABLE_L1_TLB and ENABLE_ADVANCED_DRIVER_MODEL clear, ENABLE_L2_CACHE clear, L2_CNTL3 0. A virtual function
  // leaves the L1 and L2 registers to the host.
  void disable(bool virtual_function);

  // 9.5: a legacy flush of one VMID through engine `engine` (normally kKernelEngine). The MMHUB takes the engine semaphore first and
  // always gives it back.
  [[nodiscard]] HubStatus flush(uint32_t vmid, uint32_t engine = kKernelEngine);
  // CONTEXTn_PAGE_TABLE_BASE_ADDR_LO32 / HI32 of a VMID (9.5 step 2): `pde` is the root directory | VALID; bits 63:48 and 5:1 of the
  // address must be clear (9.2).
  [[nodiscard]] HubStatus set_context_base(uint32_t vmid, uint64_t pde);
  // 9.6: one read of the status (GC 10.3 returns current data on the first read), decoded; acknowledged by setting bit 0 of
  // L2_PROTECTION_FAULT_CNTL.
  [[nodiscard]] HubStatus read_fault(HubFault* fault);

  // --- GFXHUB only (kNotSupported on an MMHUB).
  // 9.3 UTCL2 harvest: the disabled-SA bitmap (CC_GC_SA_UNIT_DISABLE | GC_USER_SA_UNIT_DISABLE) limited to `shader_arrays` SAs; two
  // bypass-group bits per disabled SA, written to GCUTCL2_HARVEST_BYPASS_GROUPS at 0x0A560. The caller decides the chip (Van Gogh,
  // Rembrandt) and skips it on an S0ix resume. `*mask` gets the value written.
  [[nodiscard]] HubStatus program_utcl2_harvest(uint32_t shader_arrays, uint32_t* mask);
  // 9.3 halt: fault defaults off, contexts 1-15 given an empty range, then GRBM_STATUS2 polled until EA_BUSY and EA_LINK_BUSY are clear.
  [[nodiscard]] HubStatus halt();
  // 9.3 mode-2 save and restore. restore() writes the saved registers back in save order (the L1 TLB control last), with
  // GCMC_VM_FB_LOCATION_BASE / TOP = fb_start >> 24 / fb_end >> 24 between them and the L1 TLB control. kBadArgument when nothing was
  // saved.
  [[nodiscard]] HubStatus save(HubSaveArea* area);
  [[nodiscard]] HubStatus restore(const HubSaveArea& area, uint64_t fb_start, uint64_t fb_end);

  // --- MMHUB only (kNotSupported on the GFXHUB).
  // 9.3 medium-grain clock gating: MMHUB 2.1 through DAGB0_CNTL_MISC2 (the Sienna Cichlid location) only; MMHUB 2.3 also through
  // MM_ATC_L2_CGTT_CLK_CTRL.SOFT_OVERRIDE. `gate` true clears the disable / override bits.
  [[nodiscard]] HubStatus set_medium_grain_gating(bool gate);
  // 9.3 light sleep, MMHUB 2.3 only (MMHUB 2.1 has none: kNotSupported).
  [[nodiscard]] HubStatus set_light_sleep(bool enable);

 private:
  [[nodiscard]] bool write(const HubReg& r, uint32_t value, uint32_t offset = 0);
  [[nodiscard]] bool read(const HubReg& r, uint32_t* value, uint32_t offset = 0);
  [[nodiscard]] bool update(const HubReg& r, uint32_t mask, uint32_t value);
  // Read-modify-write only when the value changes (the gating registers).
  [[nodiscard]] bool update_on_change(const HubReg& r, uint32_t mask, uint32_t value);
  [[nodiscard]] bool resolve_all(const HubReg* const* list, uint32_t count) const;

  amd_core::AmdCoreMmio& mmio_;
  const HubRegs& regs_;
  uint32_t bases_[3];
  kernel::Mutex flush_lock_;
};

}  // namespace hardware::amd_navi2x
