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
// GFX8 GPU memory management (docs/Hardware/AMD/VolcanicIslandsPolaris.md section 9, 7.6 for the GMC part of shutdown, 7.8 step 4 for
// GMC 7.4 on Topaz): the address spaces and their sizes (9.1), the GART (9.2, the flat VMID 0 table in VRAM), the PTE and PDE format
// (9.3), TLB flushes by VMID and by PASID (9.4, the register form; the ring forms are built by the PM4 and SDMA encoders), PRT (9.5),
// fault decode and acknowledge (9.6), and the per-process two-level tables of VMIDs 1 to 15 over driver::PageTableBuilder with a VMID
// pool.
//
// Where the tables live. The GART table is in VRAM and written through a CPU window of it (the frame-buffer BAR), followed by an HDP flush
// (10.4) and a VMID 0 flush. A per-process VM keeps its directory and page tables in system device memory (PageTableBuilder); the
// directory is mapped into the GART so that its VM_CONTEXTn_PAGE_TABLE_BASE_ADDR is a GPU (MC) address, and its PDEs carry the System and
// Snooped bits because the page tables they point at are system memory (see the status file: the document gives PDE = address | Valid).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_polaris {

// ------------------------------------------------------------------------------------------------------------------- 9.3 entries

inline constexpr uint64_t kGpuPageBytes = 4096;
inline constexpr uint32_t kGpuPageShift = 12;
inline constexpr uint32_t kMcAddressBits = 40;
inline constexpr uint64_t kMcAddressLimit = uint64_t{1} << kMcAddressBits;   // one past the last MC address

namespace pte {
inline constexpr uint64_t kValid = uint64_t{1} << 0;
inline constexpr uint64_t kSystem = uint64_t{1} << 1;       // system memory, not VRAM
inline constexpr uint64_t kSnooped = uint64_t{1} << 2;      // cacheable system memory
inline constexpr uint64_t kExecutable = uint64_t{1} << 4;
inline constexpr uint64_t kReadable = uint64_t{1} << 5;
inline constexpr uint64_t kWriteable = uint64_t{1} << 6;
inline constexpr uint32_t kFragmentShift = 7;               // bits 11:7
inline constexpr uint64_t kFragmentMask = uint64_t{0x1F} << kFragmentShift;
inline constexpr uint64_t kFrameMask = 0x000000FFFFFFF000ull;   // bits 39:12
inline constexpr uint64_t kPrt = uint64_t{1} << 51;
// The flags a caller may give (everything but Valid, the fragment and the frame).
inline constexpr uint64_t kFlagMask = kSystem | kSnooped | kExecutable | kReadable | kWriteable | kPrt;
}  // namespace pte

// A PTE: `address` (bits 63:40 and 11:0 clear) | flags | fragment << 7 | Valid. False for a bad address, flags outside kFlagMask or a
// fragment above 31: `out` is not written.
[[nodiscard]] bool pte_encode(uint64_t address, uint64_t flags, uint32_t fragment, uint64_t* out);
// A PDE: the page table's address with the Valid bit; `system` adds System and Snooped (a table in system memory).
[[nodiscard]] bool pde_encode(uint64_t table_address, bool system, uint64_t* out);
inline constexpr uint64_t pte_address(uint64_t entry) { return entry & pte::kFrameMask; }
inline constexpr uint32_t pte_fragment(uint64_t entry) { return static_cast<uint32_t>((entry & pte::kFragmentMask) >> pte::kFragmentShift); }

// ------------------------------------------------------------------------------------------------------------------- 9.1 sizes

// The GART window in the 40-bit MC space.
struct GartPlacement {
  uint64_t start = 0, bytes = 0;
  uint64_t end() const { return start + bytes - 1; }   // inclusive
  uint64_t pages() const { return bytes / kGpuPageBytes; }
};
// 9.1: 1 GiB on Tonga, Fiji, Carrizo and Stoney, 256 MiB on Polaris, VegaM and Topaz.
inline uint64_t gart_bytes(const ChipInfo& info) { return uint64_t{info.gart_mib} << 20; }
// Best fit beside VRAM [vram_start, vram_end]: below VRAM (from 0) when that range holds the GART and is the smaller of the two free
// ranges, or when the range above cannot hold it; otherwise at the top of the MC space. The range above VRAM starts at the next 4 GiB
// boundary (the codec engines must not see a buffer cross a 4 GiB line). False when neither range holds `bytes`, `bytes` is not a
// non-zero multiple of 4 KiB, or VRAM is not inside the MC space.
[[nodiscard]] bool place_gart(uint64_t vram_start, uint64_t vram_end, uint64_t bytes, GartPlacement* out);

// The per-VMID virtual address space (9.1).
struct VmLayout {
  uint64_t gib = 0;                  // next power of two of clamp(3 x RAM in GiB, 64, 1024)
  uint64_t pages = 0;                // max_pfn = gib << 18
  uint32_t block_bits = 10;          // each page table: 1024 entries, 4 MiB
  uint32_t fragment = 9;             // VM_L2_CNTL3 BANK_SELECT and L2_CACHE_BIGK_FRAGMENT_SIZE
  uint64_t directory_entries = 0;    // pages >> block_bits
  uint64_t reserved_bottom = 0x10000;    // 64 KiB kept unmapped at the bottom
  uint64_t reserved_top = 0x402000;      // and at the top (see the status file)
  uint64_t bytes() const { return pages * kGpuPageBytes; }
};
// RAM in whole GiB is rounded up.
VmLayout vm_layout(uint64_t ram_bytes);

// ------------------------------------------------------------------------------------------------------------------- 9.2, 7.6

struct GartEnableConfig {
  GartPlacement gart;
  uint64_t table_mc = 0;        // the GART table in VRAM (4 KiB aligned)
  uint64_t dummy_page = 0;      // the scratch page faults are sent to (bus address of a system page)
  VmLayout vm;
};
// 9.2 steps 1 to 9 (7.8 step 4 on Topaz, whose context 1 has six fault-default bits: no execute). False for an unaligned table or
// dummy page or an empty layout: nothing is written.
[[nodiscard]] bool gart_enable(AmdPolarisAccess& access, const GartEnableConfig& config);
// 7.6, the GMC part: fault interrupts off, both contexts off, the L1 TLB and the L2 cache off, VM_L2_CNTL2 = 0.
void gart_disable(AmdPolarisAccess& access);
// 9.6: the seven *_PROTECTION_FAULT_ENABLE_INTERRUPT bits of VM_CONTEXT0_CNTL and VM_CONTEXT1_CNTL.
void set_vm_fault_interrupts(AmdPolarisAccess& access, bool enable);
// The VM_CONTEXTn_PAGE_TABLE_BASE_ADDR register of a VMID (0..15).
uint32_t page_table_base_register(uint32_t vmid);

// ------------------------------------------------------------------------------------------------------------------- 9.4 flushes

// 10.4: write 1 to HDP_MEM_COHERENCY_FLUSH_CNTL and read it back (CPU writes through the frame-buffer BAR become visible).
void hdp_flush(AmdPolarisAccess& access);
// HDP read-cache invalidate: write 1 to HDP_DEBUG0 and read it back.
void hdp_invalidate(AmdPolarisAccess& access);
// VM_INVALIDATE_REQUEST = mask (bit n flushes VMID n).
void flush_vmids(AmdPolarisAccess& access, uint16_t mask);
// The VMIDs 1..15 whose ATC_VMIDn_PASID_MAPPING is valid with `pasid`; when any, the mask is written and VM_INVALIDATE_RESPONSE read.
// Returns the mask (0: no VMID runs that process, nothing was written).
uint16_t flush_pasid(AmdPolarisAccess& access, uint16_t pasid);
// 9.4 last item, the register form: IH_VMID_0_LUT + vmid = pasid (fault reports name the process).
void set_vmid_pasid(AmdPolarisAccess& access, uint32_t vmid, uint16_t pasid);

// ------------------------------------------------------------------------------------------------------------------- 9.5 PRT

// Enabling sets the seven VM_PRT_CNTL fields and the four apertures [reserved bottom >> 12, pages - (reserved top >> 12)]; disabling
// clears the fields, LOW = 0x0FFFFFFF, HIGH = 0. While enabled no context reports faults on unmapped accesses.
void set_prt(AmdPolarisAccess& access, bool enable, const VmLayout& layout);
// PRT is offered to user space on every GFX8 chip but Carrizo and Stoney (Mesa); Fiji's render-to-sparse fault bug is a user-space quirk.
inline bool prt_available(const ChipInfo& info) { return info.chip != Chip::Carrizo && info.chip != Chip::Stoney; }

// ------------------------------------------------------------------------------------------------------------------- 9.6 faults

struct VmFault {
  uint32_t source = 0;          // 146 page invalid, 147 protection
  uint64_t address = 0;         // VM_CONTEXT1_PROTECTION_FAULT_ADDR (a page number) << 12
  uint32_t status = 0;
  uint32_t protections = 0, client_id = 0, vmid = 0;
  bool write = false, atomic = false;
  uint32_t mcclient = 0;
  char client[5] = {};          // the four characters of MCCLIENT, most significant byte first, NUL-terminated
};
inline bool is_vm_fault_source(uint32_t source) { return source == reg::kSrcGfxPageInvFault || source == reg::kSrcGfxMemProtFault; }
// Decodes the three registers; no register is written.
VmFault decode_vm_fault(uint32_t source, uint32_t fault_page, uint32_t status, uint32_t mcclient);
// Reads the three registers, then acknowledges by setting bit 0 of VM_CONTEXT1_CNTL2.
VmFault read_and_ack_vm_fault(AmdPolarisAccess& access, uint32_t source);

// ------------------------------------------------------------------------------------------------------------------- the GART

enum class VmResult : uint8_t { Done, OutOfMemory, BadRange, AlreadyMapped, NotReady, NoSpace };
const char* vm_result_name(VmResult result);

// The VMID 0 table: one PTE per 4 KiB page of the window, written through `table` (a CPU view of the table in VRAM, 8 bytes per entry).
// Unused entries point at the dummy page (valid, system, snooped, readable, writeable), so a stray access lands there. Thread-safe.
class AmdPolarisGart {
 public:
  // `table_mc`: the table's MC address (VM_CONTEXT0_PAGE_TABLE_BASE_ADDR, and the safe default of the other contexts).
  AmdPolarisGart(AmdPolarisAccess& access, driver::IRegisterSpace& table, uint64_t table_mc, const GartPlacement& placement,
                 uint64_t dummy_page);
  AmdPolarisGart(const AmdPolarisGart&) = delete;
  AmdPolarisGart& operator=(const AmdPolarisGart&) = delete;

  // Fills every entry with the dummy entry and opens the window allocator. False if `table` is shorter than the window needs, the
  // window or the dummy page is unaligned.
  [[nodiscard]] bool initialize();
  bool ready() const { return ready_; }
  const GartPlacement& placement() const { return placement_; }
  uint64_t table_mc() const { return table_mc_; }
  AmdPolarisAccess& access() { return access_; }
  uint64_t dummy_entry() const { return dummy_entry_; }

  // Window space (4 KiB multiples) for map(); empty when full.
  [[nodiscard]] Optional<uint64_t> allocate(uint64_t bytes, uint64_t alignment = kGpuPageBytes);
  [[nodiscard]] bool release(uint64_t gart_address);
  // Pages [gart_address, + bytes) to [physical, + bytes): Valid | Executable | `flags` (System, Snooped, Readable, Writeable), then an
  // HDP flush and a VMID 0 flush. A range outside the window or unaligned is BadRange, nothing written.
  [[nodiscard]] VmResult map(uint64_t gart_address, uint64_t physical, uint64_t bytes, uint64_t flags);
  // Back to the dummy entry, then the flushes.
  [[nodiscard]] VmResult unmap(uint64_t gart_address, uint64_t bytes);
  // The entry of the page at `gart_address`; 0 outside the window.
  uint64_t entry(uint64_t gart_address);
  // The physical address `gart_address` maps to, if it is mapped (not the dummy page).
  Optional<uint64_t> translate(uint64_t gart_address);

 private:
  bool in_window(uint64_t gart_address, uint64_t bytes) const;
  void write_entry_locked(uint64_t page, uint64_t value) { table_.write64(page * 8, value); }
  void flush_locked();

  AmdPolarisAccess& access_;
  driver::IRegisterSpace& table_;
  uint64_t table_mc_;
  GartPlacement placement_;
  uint64_t dummy_page_;
  uint64_t dummy_entry_ = 0;
  bool ready_ = false;
  kernel::Mutex mutex_;
  RangeAllocator<512> space_;
};

// ------------------------------------------------------------------------------------------------------------------- per-process VMs

// The PageTableBuilder format of a VMID 1..15 table: level 0 the directory (PDEs to system-memory tables), level 1 the page tables.
// A PRT-only leaf (no Valid) counts as present, so it can be taken out again.
class AmdPolarisVmFormat final : public driver::IPageTableFormat {
 public:
  uint64_t table_entry(uint64_t table_bus_address, uint32_t level) const override;
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const override;
  bool present(uint64_t entry, uint32_t level) const override;
  bool is_block(uint64_t entry, uint32_t level) const override;
  uint64_t table_address(uint64_t entry, uint32_t level) const override;
  uint64_t leaf_address(uint64_t entry, uint32_t level) const override;
  void entries_written(ConstByteView entries, bool fresh) const override;
};

// What a user mapping may be.
struct VmMapping {
  bool system = true;       // system memory (bus addresses); false: VRAM (MC addresses)
  bool snooped = true;      // cacheable system memory
  bool readable = true, writeable = true, executable = false;
};
uint64_t vm_mapping_flags(const VmMapping& mapping);

// One process's GPU address space. Thread-safe (one mutex); map/unmap allocate, so not from an interrupt routine.
class AmdPolarisVmSpace {
 public:
  AmdPolarisVmSpace(allocators::IAllocator& allocator, AmdPolarisGart& gart, const VmLayout& layout);
  ~AmdPolarisVmSpace() { shutdown(); }
  AmdPolarisVmSpace(const AmdPolarisVmSpace&) = delete;
  AmdPolarisVmSpace& operator=(const AmdPolarisVmSpace&) = delete;

  // The directory (layout.directory_entries PDEs), mapped into the GART, and the address allocator over [reserved bottom, size -
  // reserved top). Everything is undone on failure.
  [[nodiscard]] VmResult initialize();
  // Detaches (when attached), unmaps the directory from the GART and frees every table.
  void shutdown();
  bool ready() const { return builder_.ready(); }
  // The directory's GPU address (in the GART): the page-table base register takes it >> 12.
  uint64_t directory_mc() const { return directory_mc_; }
  const VmLayout& layout() const { return layout_; }

  [[nodiscard]] Optional<uint64_t> allocate(uint64_t bytes, uint64_t alignment = kGpuPageBytes);
  [[nodiscard]] bool release(uint64_t address);
  // Maps with PRT cleared and Executable as the mapping says; then flushes the VMID when attached.
  [[nodiscard]] VmResult map(uint64_t address, uint64_t physical, uint64_t bytes, const VmMapping& mapping);
  // Sparse residency (9.5): PRT entries with no page behind them.
  [[nodiscard]] VmResult map_sparse(uint64_t address, uint64_t bytes);
  [[nodiscard]] bool unmap(uint64_t address, uint64_t bytes);
  Optional<uint64_t> translate(uint64_t address);
  [[nodiscard]] bool entry_for(uint64_t address, uint64_t* entry);

  // Binds the space to a VMID (1..15) by the register form of 9.4: the page-table base register = directory >> 12, then the flush.
  // False for a bad VMID or a space that is not ready.
  [[nodiscard]] bool attach(AmdPolarisAccess& access, uint32_t vmid);
  // Points the VMID back at the GART table (the safe default of 9.2 step 8) and flushes it.
  void detach();
  Optional<uint32_t> vmid() const;

 private:
  VmResult translate_result(driver::PageTableBuilder::Result result) const;
  void flush_locked();

  AmdPolarisGart& gart_;
  VmLayout layout_;
  AmdPolarisVmFormat format_;
  driver::PageTableBuilder builder_;
  RangeAllocator<1024> space_;
  uint64_t directory_mc_ = 0;
  uint64_t directory_bytes_ = 0;
  AmdPolarisAccess* access_ = nullptr;
  uint32_t vmid_ = 0;
  mutable kernel::Mutex mutex_;
};

// VMIDs 1..7 (9.1: 8..15 belong to the compute scheduler). Lock-free.
class AmdPolarisVmidPool {
 public:
  static constexpr uint32_t kFirst = 1, kLast = 7;
  // The lowest free VMID; empty when all seven are taken.
  [[nodiscard]] Optional<uint32_t> acquire();
  // False for a VMID that is not taken (nothing changes).
  [[nodiscard]] bool release(uint32_t vmid);
  uint32_t taken_mask() const { return __atomic_load_n(&taken_, __ATOMIC_ACQUIRE); }

 private:
  uint32_t taken_ = 0;
};

}  // namespace hardware::amd_polaris
