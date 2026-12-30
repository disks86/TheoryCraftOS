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

// Memory management of GC 12.0.x (docs/Hardware/AMD/Navi4x.md section 9):
//
// - 9.1: where video memory sits (MMMC_VM_FB_LOCATION_BASE, MMMC_VM_FB_OFFSET, the size from NBIF), and the plan of the MC windows
//   (amd_core::place_mc_windows: the GART of 512 MiB placed low on GC 12), the page-table geometry and the addressing limits;
// - a VRAM range allocator (the pre-OS reservation and the GART table taken out first);
// - the GART: a one-level table of 8-byte entries in video memory, written by the CPU through the frame-buffer BAR, with entries
//   VALID | SYSTEM | SNOOPED | READABLE | WRITEABLE | EXECUTABLE | MTYPE UC | IS_PTE (9.2), flushed on both hubs after every change;
// - 9.2: per-process page tables (four levels of 512 8-byte entries) on driver::PageTableBuilder with the GC 12 encodings, and the
//   alignment of DCC buffers;
// - the bring-up and the disable of both hubs (9.3) with the VMID 0 flush of step 10.
//
// Locking: AmdNavi4xVram and AmdNavi4xGart lock themselves (a kernel::Mutex each; GART changes then flush under the TLB lock, so the
// order is GART, then TLB). AmdNavi4xAddressSpace is serialised by its owner (the process VM).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVmHub.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_navi4x {

using amd_core::IpVersion;

inline constexpr uint64_t kGpuPageBytes = 4096;
inline constexpr uint64_t kGartEntryBytes = 8;

enum class MemoryStatus : uint8_t {
  kOk,
  kVramNotReady,     // RCC_CONFIG_MEMSIZE reads 0 or all ones
  kDeviceLost,       // a hub register reads all ones
  kBadLayout,        // the MC windows cannot be placed
  kNoRoom,           // the GART table does not fit the CPU-visible part of video memory
  kOutOfMemory,      // system memory for the scratch and dummy pages
  kBadRange,         // a page range outside the GART, or an address that is not page aligned or too wide
  kHub,              // a hub refused its configuration
  kFlush,            // a TLB flush failed (the entries are written; the TLB may hold stale ones)
  kNotReady,
  kEngine,           // the engine that writes video-memory page tables (SDMA) did not complete an update
};
const char* memory_status_name(MemoryStatus status);

// --- 9.1 ----------------------------------------------------------------------------------------------------------------------------------
struct VramLocation {
  uint64_t fb_base = 0;            // MC address of video memory: FB_BASE << 24
  uint64_t fb_offset_field = 0;    // MMMC_VM_FB_OFFSET.FB_OFFSET (physical offset >> 24)
  uint64_t bytes = 0;              // from RCC_CONFIG_MEMSIZE (MiB)
};
[[nodiscard]] MemoryStatus read_vram_location(AmdNavi4xMmio& mmio, VramLocation* out);

struct MemoryPlan {
  VramLocation vram;
  amd_core::McLayout mc;
  amd_core::AddressingProfile profile;
  amd_core::PageTableGeometry geometry;
  uint64_t visible_bytes = 0;      // video memory the CPU reaches through the frame-buffer BAR
  uint64_t reserved_low = 0;       // the pre-OS frame buffer at offset 0
  uint64_t gart_table_offset = 0;  // VRAM offset of the GART table
  uint64_t gart_table_bytes = 0;
  bool retry_faults = false;
  // The physical address of a VRAM offset (video memory physical offset + offset).
  uint64_t physical(uint64_t vram_offset) const { return ((vram.fb_offset_field & 0xFFFFFF) << 24) + vram_offset; }
  uint64_t mc_address(uint64_t vram_offset) const { return mc.vram_start + vram_offset; }
  uint64_t gart_pages() const { return mc.gart_bytes / kGpuPageBytes; }
  // The AGP aperture is the identity window (below): a bus address under kAgpIdentityBytes is also its VMID 0 MC address.
  bool agp_identity() const { return mc.agp_enabled() && mc.agp_start == 0 && mc.agp_end == kAgpIdentityEnd; }
  static constexpr uint64_t kAgpIdentityBytes = 4ull << 30;
  static constexpr uint64_t kAgpIdentityEnd = kAgpIdentityBytes - 1;
};
// The windows of 9.1 for GC 12.0.x: VRAM at its MC location, the default GART (512 MiB), the four-level geometry, retry faults off (the
// GC 12.0 default). The GART table goes at the top of the CPU-visible video memory, above the pre-OS reservation `reserved_low` (rounded
// up to a page).
//
// The system (AGP) aperture of 9.3 step 2 (AGP_BASE 0, BOT = AGP start >> 24, TOP = AGP end >> 24) is opened over MC [0, 4 GiB): MC
// address m < 4 GiB reaches system address m, so memory the kernel hands out below 4 GiB (driver::DmaZone::Below4G) is reached at its
// bus address in VMID 0, with no GART entry. The VideoCodecs unit's rings place their ring and fence memory there and give the engine
// those bus addresses (status file). The GART then moves to the next 4 GiB boundary, [4 GiB, 4 GiB + 512 MiB). When video memory starts
// below the end of that GART the aperture stays closed and the GART is placed by amd_core as before (agp_identity() false).
[[nodiscard]] MemoryStatus plan_memory(const VramLocation& vram, IpVersion gc, uint8_t pci_revision, uint64_t visible_bytes,
                                       uint64_t reserved_low, MemoryPlan* out);

// --- 9.2 ----------------------------------------------------------------------------------------------------------------------------------
// The flag bits of a GART entry (9.2 rules).
uint64_t gart_entry_flags();
// 9.2: the video-memory alignment of a buffer with the GFX 12 DCC flag, for `channel_caches` texture channel caches (TCC): (t / 4 if
// t is a power of two, else t rounded up to a power of two) x t KiB. Empty for t = 0 or a result that does not fit 64 bits.
[[nodiscard]] Optional<uint64_t> dcc_alignment_bytes(uint32_t channel_caches);

// The GC 12 page-table format for driver::PageTableBuilder: four levels of 9 bits, 4 KiB pages, 8-byte entries. Directory entries hold
// the next table's bus address | VALID | SYSTEM | SNOOPED (the builder places tables in system memory); leaves carry the caller's flags
// with IS_PTE (bit 63), which on a directory level marks a huge page.
class AmdNavi4xPageFormat final : public driver::IPageTableFormat {
 public:
  static constexpr uint64_t kAddressMask = 0x0000FFFFFFFFF000ull;    // PTE bits 47:12
  static constexpr uint64_t kDirectoryAddressMask = 0x0000FFFFFFFFFFC0ull;
  static driver::PageTableShape shape();
  uint64_t table_entry(uint64_t table_bus_address, uint32_t level) const override;
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const override;
  bool present(uint64_t entry, uint32_t level) const override;
  bool is_block(uint64_t entry, uint32_t level) const override;
  uint64_t table_address(uint64_t entry, uint32_t level) const override;
  uint64_t leaf_address(uint64_t entry, uint32_t level) const override;
  void entries_written(ConstByteView entries, bool fresh) const override;
};

// --- VRAM -----------------------------------------------------------------------------------------------------------------------------------
class AmdNavi4xVram {
 public:
  // Everything forgotten; [0, plan.vram.bytes) free except the pre-OS reservation and the GART table.
  [[nodiscard]] bool reset(const MemoryPlan& plan);
  // `bytes` at a VRAM offset aligned to `alignment` (a power of two); empty when full.
  [[nodiscard]] Optional<uint64_t> allocate(uint64_t bytes, uint64_t alignment);
  [[nodiscard]] bool release(uint64_t offset);
  // Takes [offset, offset + bytes) out of the free space until the next reset() (a region the firmware writes: the memory-training data
  // area of FirmwarePspSmu 8.11). Counted as pinned. False, and nothing changes, unless all of it is free.
  [[nodiscard]] bool reserve(uint64_t offset, uint64_t bytes);
  // Section 17 (VRAM_GTT, MEMORY): what the kernel holds. Every kernel buffer is pinned, so `pinned` is the reservation and the GART
  // table plus every allocation, and `visible_pinned` the part of it below the CPU-visible limit.
  struct Usage {
    uint64_t pinned = 0, visible_pinned = 0;
  };
  Usage usage();

 private:
  // The bytes of [offset, offset + bytes) below visible_limit_.
  uint64_t visible_part(uint64_t offset, uint64_t bytes) const;

  kernel::Mutex lock_;
  RangeAllocator<256> ranges_;
  uint64_t visible_limit_ = 0;
  Usage usage_;
};

// --- GART -----------------------------------------------------------------------------------------------------------------------------------
class AmdNavi4xGart {
 public:
  // `aperture` is the frame-buffer BAR (BAR 0): the table is at plan.gart_table_offset in it.
  AmdNavi4xGart(driver::IRegisterSpace& aperture, AmdNavi4xTlb& tlb) : aperture_(aperture), tlb_(tlb) {}

  // Every entry cleared (nothing mapped); the page allocator reset. kNoRoom when the table is not inside the aperture.
  [[nodiscard]] MemoryStatus init(const MemoryPlan& plan);
  // Once the hubs are enabled, every change is followed by an HDP flush and a VMID 0 flush on both hubs.
  void set_live(bool live);

  uint64_t pages() const { return pages_; }
  uint64_t gpu_address(uint64_t page) const { return start_ + page * kGpuPageBytes; }
  // `count` consecutive GART pages (first fit); empty when the GART is full.
  [[nodiscard]] Optional<uint64_t> allocate(uint64_t count);
  [[nodiscard]] bool release(uint64_t first_page);
  // Section 17: the GART pages handed out (all of them pinned kernel mappings).
  uint64_t pages_in_use();
  // Maps `bus_pages.size()` system pages (4 KiB aligned bus addresses) from GART page `first_page`. Every address is checked before
  // anything is written (kBadRange).
  [[nodiscard]] MemoryStatus map(uint64_t first_page, ArrayView<const uint64_t> bus_pages);
  // Clears `count` entries from `first_page`.
  [[nodiscard]] MemoryStatus unmap(uint64_t first_page, uint64_t count);
  // The entry of a page as the table holds it (0 for a page out of range).
  uint64_t entry(uint64_t page);
  // 15.5: video memory does not keep its contents across S3, so suspend copies the table out (pages() entries of 8 bytes) and resume
  // writes it back before the hubs are enabled again. False when `out` cannot hold the table, or `saved` is not a table of this size.
  [[nodiscard]] bool save(ByteBuffer& out);
  [[nodiscard]] bool restore(ConstByteView saved);

 private:
  [[nodiscard]] MemoryStatus flush(bool live);

  driver::IRegisterSpace& aperture_;
  AmdNavi4xTlb& tlb_;
  kernel::Mutex lock_;
  amd_core::AddressingProfile profile_;
  uint64_t table_offset_ = 0, pages_ = 0, start_ = 0, in_use_ = 0;
  bool live_ = false;
  RangeAllocator<256> ranges_;
};

// --- the hubs together (9.3, 9.4) ---------------------------------------------------------------------------------------------------------
class AmdNavi4xMemory {
 public:
  AmdNavi4xMemory(AmdNavi4xMmio& mmio, driver::IRegisterSpace& aperture, allocators::IAllocator& allocator, const HdpRemap& hdp,
                  bool virtual_function)
      : mmio_(mmio), allocator_(allocator), gfxhub_(mmio, Hub::kGfx), mmhub_(mmio, Hub::kMm), tlb_(gfxhub_, mmhub_, hdp, virtual_function),
        gart_(aperture, tlb_), aperture_bytes_(aperture.length()) {}
  AmdNavi4xMemory(const AmdNavi4xMemory&) = delete;
  AmdNavi4xMemory& operator=(const AmdNavi4xMemory&) = delete;

  // 9.1: reads the location, plans the windows, takes the scratch and dummy pages (system memory), clears the GART. On failure nothing
  // is kept.
  [[nodiscard]] MemoryStatus init(IpVersion gc, uint8_t pci_revision, uint64_t reserved_low);
  // 9.3 on GFXHUB then MMHUB, then step 10 (a VMID 0 flush on both; GFXHUB's is skipped while the graphics core is off). A failure
  // disables both hubs again.
  [[nodiscard]] MemoryStatus enable();
  // Both hubs disabled (9.3 last paragraph, 15.5 GMC suspend); the GART stops flushing.
  void disable();
  // The pages and buffers given back (after disable()).
  void release();

  const MemoryPlan& plan() const { return plan_; }
  AmdNavi4xVram& vram() { return vram_; }
  AmdNavi4xGart& gart() { return gart_; }
  AmdNavi4xTlb& tlb() { return tlb_; }
  AmdNavi4xVmHub& hub(Hub which) { return which == Hub::kGfx ? gfxhub_ : mmhub_; }
  uint64_t dummy_page() const { return dummy_.bus(); }
  bool enabled() const { return enabled_; }

 private:
  HubConfig hub_config() const;

  AmdNavi4xMmio& mmio_;
  allocators::IAllocator& allocator_;
  AmdNavi4xVmHub gfxhub_, mmhub_;
  AmdNavi4xTlb tlb_;
  AmdNavi4xGart gart_;
  AmdNavi4xVram vram_;
  uint64_t aperture_bytes_;
  MemoryPlan plan_;
  driver::DmaBuffer scratch_, dummy_;
  bool ready_ = false, enabled_ = false;
};

// --- 9.2 / 9.4: a process address space -----------------------------------------------------------------------------------------------------
class AmdNavi4xAddressSpace {
 public:
  AmdNavi4xAddressSpace(allocators::IAllocator& allocator, AmdNavi4xTlb& tlb) : tables_(allocator, format_), tlb_(tlb) {}
  AmdNavi4xAddressSpace(const AmdNavi4xAddressSpace&) = delete;
  AmdNavi4xAddressSpace& operator=(const AmdNavi4xAddressSpace&) = delete;

  // The root table (and the 48-bit space minus the reserved ranges of amd_core::reserved_va for the VA allocator).
  [[nodiscard]] bool initialize();
  void shutdown();
  uint64_t root() const { return tables_.root(); }

  // A free virtual range (4 KiB aligned unless asked for more); empty when the space is full.
  [[nodiscard]] Optional<uint64_t> allocate(uint64_t bytes, uint64_t alignment = kGpuPageBytes);
  [[nodiscard]] bool release(uint64_t address);

  // Maps `bytes` at `address` (canonical form; the upper half folds onto bit 47) to `physical` with the flags amd_core::user_pte_flags
  // gives for GC 12.0. A system address must be a bus address. kBadRange for a range in the VA hole or misaligned; an NOALLOC request
  // is refused there (bit 58 is DCC on GC 12).
  [[nodiscard]] MemoryStatus map(uint64_t address, uint64_t physical, uint64_t bytes, const amd_core::MappingFlags& request,
                                 const amd_core::BufferKind& buffer);
  [[nodiscard]] MemoryStatus unmap(uint64_t address, uint64_t bytes);
  [[nodiscard]] Optional<uint64_t> translate(uint64_t address) const;
  [[nodiscard]] bool entry_for(uint64_t address, uint64_t* entry) const;

  // 9.4: binds the root to VMID n on `hub` (address | 1, then a flush). Later map/unmap calls flush that VMID.
  [[nodiscard]] HubStatus bind(Hub hub, uint32_t vmid);
  void unbind() { bound_ = false; }

 private:
  [[nodiscard]] MemoryStatus flush_if_bound();

  AmdNavi4xPageFormat format_;
  driver::PageTableBuilder tables_;
  AmdNavi4xTlb& tlb_;
  RangeAllocator<512> va_;
  Hub hub_ = Hub::kGfx;
  uint32_t vmid_ = 0;
  bool bound_ = false;
};

}  // namespace hardware::amd_navi4x
