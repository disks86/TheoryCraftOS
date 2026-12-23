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

// The VM block of the GFX6 / GFX7 chips (docs/Hardware/AMD/SouthernSeaIslands.md sections 7.5, 9.1, 9.2, 9.4 and 9.5):
//   - the page-table entry format (9.2) and the fragment rule;
//   - the per-process address-space sizes and the page-table block size (9.1, radeon's rule), the GART sizes and placement (9.1, 7.4);
//   - enabling the VM (7.5: L1 TLB, L2 cache, context 0 over the flat GART table, contexts 1 to 15, the GFX7 SH_MEM registers of every VMID
//     and Kaveri's CHUB_CONTROL) and disabling it;
//   - the TLB flush by register (9.4), the page-directory base of a context, and the protection-fault registers (9.5).
// The command-stream forms of the flush (9.4 from a ring) are built where the rings are (PM4, DMA and SDMA encoders).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"

namespace hardware::amd_si {

// --- 9.2 -------------------------------------------------------------------------------------------------------------------------------
inline constexpr uint64_t kPteValid = 1u << 0;
inline constexpr uint64_t kPteSystem = 1u << 1;
inline constexpr uint64_t kPteSnooped = 1u << 2;
inline constexpr uint64_t kPteExecutable = 1u << 4;   // not supported by this hardware: always cleared
inline constexpr uint64_t kPteReadable = 1u << 5;
inline constexpr uint64_t kPteWriteable = 1u << 6;
inline constexpr uint32_t kPteFragmentShift = 7;     // bits 11:7
inline constexpr uint32_t kPteFragmentMax = 31;
inline constexpr uint64_t kPteAddressMask = 0x000000FFFFFFF000ull;   // bits 39:12
inline constexpr uint64_t kPteFlagMask = kPteValid | kPteSystem | kPteSnooped | kPteReadable | kPteWriteable;
inline constexpr uint64_t kPageBytes = 4096;
// 40-bit GPU physical ("MC") address space (9.1).
inline constexpr uint64_t kMcAddressLimit = uint64_t{1} << 40;
// The fragment set-up of 7.5 step 4 (BANK_SELECT 4, L2_CACHE_BIGK_FRAGMENT_SIZE 4): fragments up to 64 KiB.
inline constexpr uint32_t kVmFragmentLimit = 4;

// An entry: the address bits 39:12, the flags of kPteFlagMask (EXECUTABLE and anything else dropped), the fragment (capped at 31).
constexpr uint64_t make_pte(uint64_t address, uint64_t flags, uint32_t fragment) {
  const uint64_t f = fragment > kPteFragmentMax ? kPteFragmentMax : fragment;
  return (address & kPteAddressMask) | (flags & kPteFlagMask) | (f << kPteFragmentShift);
}
constexpr uint64_t pte_address(uint64_t entry) { return entry & kPteAddressMask; }
constexpr uint32_t pte_fragment(uint64_t entry) { return static_cast<uint32_t>((entry >> kPteFragmentShift) & 0x1F); }
// 9.2: the largest fragment f <= `limit` for the block that starts at (va, pa) inside a run of `bytes`: both addresses aligned to 4 KiB << f
// and the block not longer than the run. 0 for a run shorter than two pages or unaligned addresses.
uint32_t fragment_for(uint64_t va, uint64_t pa, uint64_t bytes, uint32_t limit);

// --- 9.1 -------------------------------------------------------------------------------------------------------------------------------
struct VmSpaceLayout {
  uint32_t size_gib = 0;
  uint64_t pages = 0;               // VM_CONTEXT1_PAGE_TABLE_END_ADDR + 1
  uint32_t block_size = 0;          // log2 of the pages one page table maps (PAGE_TABLE_BLOCK_SIZE + 9)
  uint32_t directory_entries = 0;   // pages >> block_size
  uint32_t table_entries = 0;       // 1 << block_size
};
// radeon's rule: `size_gib` a power of two from 1 to 1024 (default 8); b = log2(size) + 18 page bits; block size b - 9 up to 8 GiB,
// (b + 3) / 2 above. False for any other size.
[[nodiscard]] bool vm_space_layout(uint32_t size_gib, VmSpaceLayout* out);
inline constexpr uint32_t kDefaultVmSizeGib = 8;
// 9.1: amdgpu's GART sizes (1 GiB, 256 MiB on Hainan).
uint64_t default_gart_bytes(Chip chip);
// 7.4: the GART range in the larger hole of the 40-bit space before or after video memory, aligned to 2 MiB (the largest fragment the
// common code uses). False when neither hole holds it.
[[nodiscard]] bool place_gart(const FbRange& vram, uint64_t gart_bytes, uint64_t* start);

// --- 9.5 -------------------------------------------------------------------------------------------------------------------------------
struct VmFault {
  uint32_t status = 0;           // VM_CONTEXT1_PROTECTION_FAULT_STATUS as read
  uint32_t page = 0;             // VM_CONTEXT1_PROTECTION_FAULT_ADDR: the faulting page number
  uint64_t address = 0;          // page << 12
  uint32_t protections = 0;      // PROTECTIONS 3:0, one bit per violated class
  uint32_t client_id = 0;        // MEMORY_CLIENT_ID 19:12 (20:12 on Hawaii)
  bool write = false;            // bit 24
  uint32_t vmid = 0;             // FAULT_VMID 28:25
  char client[5] = {};           // GFX7: VM_CONTEXT1_PROTECTION_FAULT_MCCLIENT, four characters (most significant byte first); empty on GFX6
};
VmFault decode_vm_fault(Chip chip, uint32_t status, uint32_t page, uint32_t mcclient);

// --- 7.5, 9.4, 9.5 ---------------------------------------------------------------------------------------------------------------------
struct VmConfig {
  uint64_t gart_start = 0;       // MC address of the first byte of the GART range (page aligned)
  uint64_t gart_bytes = 0;       // a multiple of 4 KiB
  uint64_t gart_table = 0;       // MC address of the flat context-0 table (page aligned, in video memory)
  uint64_t dummy_page = 0;       // bus address of the system page faulting accesses are redirected to (the drivers' dummy page; status-file decision)
  VmSpaceLayout space;           // contexts 1 to 15 (vm_space_layout)
};

class AmdSiVm {
 public:
  AmdSiVm(AmdSiRegisterAccess& access, Chip chip) : access_(access), chip_(chip) {}
  AmdSiVm(const AmdSiVm&) = delete;
  AmdSiVm& operator=(const AmdSiVm&) = delete;

  // 7.5 steps 1 to 10. False (nothing written) for a configuration that does not fit the registers: unaligned addresses, an empty GART,
  // anything beyond the 40-bit space, a block size below 9.
  [[nodiscard]] bool enable(const VmConfig& config);
  // 7.5: contexts off, the L1 TLB and the L2 cache off.
  void disable();
  bool enabled() const { return enabled_; }

  // 9.4 by register: HDP flush (HDP_MEM_COHERENCY_FLUSH_CNTL = 1, as amdgpu on both generations), VM_INVALIDATE_REQUEST with a bit per context,
  // one read of VM_INVALIDATE_RESPONSE.
  void flush_tlb(uint32_t context_mask);
  // The page-table base register of context `vmid` (0x153C + 4n below 8, 0x1438 + 4(n - 8) from 8); 0 for vmid > 15.
  static uint32_t page_table_base_register(uint32_t vmid);
  // A context's page directory (contexts 1 to 15) or table (context 0); false for a vmid above 15 or an address that is not page aligned or
  // beyond 40 bits. Flush afterwards.
  [[nodiscard]] bool set_page_table(uint32_t vmid, uint64_t mc_address);

  // 9.5: false when no fault is latched (status and address both 0). Then acknowledge_fault() clears the registers.
  [[nodiscard]] bool read_fault(VmFault* fault);
  void acknowledge_fault();

 private:
  AmdSiRegisterAccess& access_;
  Chip chip_;
  bool enabled_ = false;
};

}  // namespace hardware::amd_si
