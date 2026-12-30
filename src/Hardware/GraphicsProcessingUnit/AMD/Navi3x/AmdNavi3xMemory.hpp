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

// The kernel's own GPU memory on a GC 11 device (Navi3x.md 9.1 to 9.3, the GMC step of 7.1):
//
//   - the GART table: context 0's flat table (8 bytes per 4 KiB page of the GART window, 9.1: 512 MiB by default, so 1 MiB of table) in
//     VRAM, written through the CPU's view of VRAM (amd_core::AmdCoreGart). It is placed at the first 64 KiB boundary after the VRAM the
//     firmware still uses (the pre-OS reservation of 9.2 step 4), inside the part of VRAM the CPU sees;
//   - the scratch page: one 4 KiB VRAM page right after the table, the system aperture's default address of 9.4 step 2 (given to the hub as
//     a physical address: FB_OFFSET + the page's VRAM offset, the "VRAM base offset" rule of 9.2 step 2);
//   - the dummy page: one zeroed page of system memory the hub reads instead of an unmapped address (9.6);
//   - GTT buffers: zeroed system memory (DmaBuffer, anywhere the 44-bit bus reaches) bound page by page into the GART with the kernel flags
//     of 9.1 (VALID, SYSTEM, SNOOPED, READABLE, WRITEABLE, EXECUTABLE, MTYPE UC). A buffer's GPU address is its GART address. Rings,
//     MQDs, EOP buffers, the IH rings, the write-back page, the IB pools and the PSP firmware buffer come from here.
//
// The GART windows and the table's MC address come from place_mc() (9.2 steps 1 to 3); the hub registers that point at them are written
// by AmdNavi3xHub::enable() from hub_config().
//
// After PTEs change in a GART the hubs already use, their VMID 0 TLB must be flushed (9.5): the owner sets an IGartTlbFlush once the MMHUB
// runs (the GMC block); before that nothing is cached and no flush is needed.
//
// Locking: allocate(), release() and rebind() take the object's mutex (they allocate memory, so they sleep: not from an interrupt).
// init() and fini() run on the device's bring-up thread with no other user.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xHub.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_navi3x {

enum class MemoryStatus : uint8_t {
  kOk,
  kBadConfig,   // windows inverted or unaligned, no GART, a CPU view of VRAM that is empty or larger than VRAM
  kNoRoom,      // the table and scratch page do not fit the visible VRAM after the reservation, or the GART space is used up
  kNoMemory,    // the dummy page or a buffer could not be allocated, or every buffer slot is taken
  kGart,        // a PTE could not be written (an address beyond the PTE mask)
  kTlb,         // the VMID 0 TLB flush after a change failed (the entries were written; the hub may still use stale ones)
  kNotReady,    // init() has not succeeded
  kUnknown,     // release() of a buffer this object did not hand out (or already released)
};
const char* memory_status_name(MemoryStatus status);

// The VMID 0 TLB flush after a GART change: HDP flush, then every running hub's VMID 0 (9.5).
class IGartTlbFlush {
 public:
  [[nodiscard]] virtual bool flush_gart_tlb() = 0;

 protected:
  constexpr IGartTlbFlush() = default;
  ~IGartTlbFlush() = default;
};

struct KernelMemoryConfig {
  amd_core::McLayout layout;     // place_mc(): VRAM, GART and AGP windows
  VramLocation vram;             // read_vram_location(): FB_OFFSET for the scratch page's physical address
  ByteView vram_cpu;             // the CPU's view of VRAM from offset 0 (the mapped part of BAR 0 or the carve-out)
  uint64_t reserved_bytes = 0;   // VRAM from offset 0 that the firmware still uses (9.2 step 4)
};

// A GTT buffer as handed out: the CPU view, the GPU (GART) address and the bus address of its first page.
struct GttBuffer {
  static constexpr uint32_t kNone = 0xFFFFFFFFu;
  ByteView cpu;
  uint64_t gpu = 0;
  uint64_t bus = 0;
  uint32_t id = kNone;
  bool valid() const { return id != kNone; }
};

// A buffer in VRAM (the CPU-visible part after the scratch page): the CPU view, its MC address and its VRAM offset.
struct VramBuffer {
  ByteView cpu;
  uint64_t mc = 0;
  uint64_t offset = 0;
  bool valid() const { return !cpu.empty(); }
};

// The table goes at a 64 KiB boundary (the hub's fragment unit for VRAM, and clear of the reservation's last page).
inline constexpr uint64_t kGartTableAlignment = 64 * 1024;
inline constexpr uint64_t kGpuPageBytes = 4096;

class AmdNavi3xMemory {
 public:
  static constexpr uint32_t kMaxBuffers = 64;
  static constexpr uint32_t kMaxVramBuffers = 32;

  explicit AmdNavi3xMemory(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~AmdNavi3xMemory() { fini(); }
  AmdNavi3xMemory(const AmdNavi3xMemory&) = delete;
  AmdNavi3xMemory& operator=(const AmdNavi3xMemory&) = delete;

  // Places the table and the scratch page, clears the table, allocates the dummy page. Refused (kBadConfig) while initialised. On failure
  // nothing stays allocated.
  [[nodiscard]] MemoryStatus init(const KernelMemoryConfig& config);
  // Releases every buffer still allocated (their entries cleared) and the dummy page; forgets the placement.
  void fini();
  bool ready() const { return gart_.has_value(); }

  // The hub programming of 9.3 / 9.4 for these windows: FB, GART (the table's PDE), AGP, the scratch page, the dummy page.
  [[nodiscard]] bool hub_config(const amd_core::PageTableGeometry& geometry, bool sriov, HubEnableConfig* out) const;

  // `bytes` (non-zero) of zeroed memory bound into the GART. kNoMemory, kNoRoom, kGart (nothing kept) or kTlb (the buffer is kept and
  // bound; the caller decides whether a failed flush is fatal: before the first use by the GPU it is not).
  // `alignment` (a power of two, at least one page) aligns the GART address.
  [[nodiscard]] MemoryStatus allocate(uint64_t bytes, GttBuffer* out, uint64_t alignment = kGpuPageBytes);
  // Clears the buffer's entries, flushes, frees the memory. kUnknown for a buffer that is not allocated here.
  [[nodiscard]] MemoryStatus release(const GttBuffer& buffer);
  // `bytes` (non-zero) of zeroed VRAM aligned to `alignment` (a power of two) inside the CPU-visible part after the scratch page: the kernel
  // buffers the PSP wants in VRAM (the TMR on discrete chips, FirmwarePspSmu.md 4). kNoRoom when it does not fit, kBadConfig for a bad size
  // or alignment. VRAM contents are lost with VRAM (15.4): the owner re-creates what it keeps there.
  [[nodiscard]] MemoryStatus allocate_vram(uint64_t bytes, uint64_t alignment, VramBuffer* out);
  // kUnknown for a buffer that is not allocated here.
  [[nodiscard]] MemoryStatus release_vram(const VramBuffer& buffer);
  uint32_t vram_buffers() const;
  // The VRAM the kernel holds (INFO VRAM_GTT / MEMORY): from offset 0 to the end of the scratch page (the firmware's reservation, the
  // GART table, the scratch page) and every VRAM buffer; 0 before init().
  uint64_t vram_bytes_held() const;
  // Writes every live buffer's entries again (after a resume or a reset that lost VRAM, 15.4) and flushes.
  [[nodiscard]] MemoryStatus rebind();

  void set_tlb(IGartTlbFlush* tlb);

  uint32_t buffers() const;
  uint64_t gart_pages_used() const;
  const amd_core::AmdCoreGart* gart() const { return gart_.has_value() ? &gart_.value() : nullptr; }
  uint64_t gart_table_offset() const { return table_offset_; }   // VRAM offset
  uint64_t gart_table_mc() const { return table_mc_; }
  uint64_t gart_base_pde() const { return gart_.has_value() ? gart_->base_pde() : 0; }
  uint64_t scratch_offset() const { return scratch_offset_; }    // VRAM offset
  uint64_t scratch_physical() const { return scratch_physical_; }
  uint64_t dummy_page_bus() const { return dummy_.valid() ? dummy_.bus() : 0; }
  uint64_t gart_flags() const { return flags_; }
  const amd_core::McLayout& layout() const { return layout_; }
  // The first 64 bytes of the table (7.3, 15.4).
  ConstByteView reset_magic() const { return gart_.has_value() ? gart_->reset_magic() : ConstByteView(); }

 private:
  struct Slot {
    driver::DmaBuffer memory;
    uint64_t first = 0, pages = 0;
    bool used = false;
  };
  [[nodiscard]] bool bind_slot(const Slot& slot);
  [[nodiscard]] MemoryStatus flush();
  void release_locked(Slot& slot);

  allocators::IAllocator& allocator_;
  mutable kernel::Mutex lock_;
  amd_core::McLayout layout_;
  amd_core::AddressingProfile profile_;
  Optional<amd_core::AmdCoreGart> gart_;
  driver::DmaBuffer dummy_;
  RangeAllocator<kMaxBuffers> space_;   // GART page indices
  RangeAllocator<kMaxVramBuffers> vram_space_;   // VRAM offsets after the scratch page
  ByteView vram_cpu_;
  uint32_t vram_used_ = 0;
  uint64_t vram_bytes_ = 0;
  Slot slots_[kMaxBuffers];
  IGartTlbFlush* tlb_ = nullptr;
  uint64_t flags_ = 0;
  uint64_t table_offset_ = 0, table_mc_ = 0, scratch_offset_ = 0, scratch_physical_ = 0;
};

}  // namespace hardware::amd_navi3x
