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

// The kernel's GPU memory of one GFX10.3 device (docs/Hardware/AMD/Navi2x.md 9.1 and 9.2, Navi1x.md 9.1 and 9.3 step 1,
// AmdgpuCore.md 9.2): where video memory sits in the MC space (GCMC_VM_FB_LOCATION_BASE / _TOP, GCMC_VM_FB_OFFSET), the MC windows
// placed by AmdgpuCore's rules with the chip's GART size, the pre-OS frame buffer kept at the bottom of VRAM, the IP discovery table
// kept at the top, the single-level GART table (8 bytes per 4 KiB page) in CPU-visible VRAM, the VRAM scratch page
// (SYSTEM_APERTURE_DEFAULT_ADDR) and the system dummy page (PROTECTION_FAULT_DEFAULT_ADDR), and the buffers the rest of the driver
// asks for: in VRAM (through the CPU view of BAR 0) or in system memory bound into the GART. It is the IFwMemory the PSP and SMU
// classes take.
//
// Addresses: a buffer's gpu_address is its MC address (VRAM: fb_start + offset; GTT: gart_start + page * 4 KiB). The context-0 page
// table base is the GART table's *physical* address (GCMC_VM_FB_OFFSET << 24 + its VRAM offset) with VALID, as Navi1x.md 9.3 step 1
// says. (AmdgpuCore.md 9.6 calls it "its MC address"; the two differ by fb_start on a discrete chip. See the status file.)
//
// After the CPU changes GART entries, which it writes through BAR 0, it flushes the HDP (so the hub reads the new entries, 9.4) and
// then the VMID 0 TLB of both hubs through the IGartTlb the device sets once the hubs are up (9.5). Before that, nothing is cached.
//
// Locking: allocate() and release() may be called from any thread (not from an interrupt routine): one Mutex covers the two range
// spaces, the GART table and the record of live buffers. init() and the address queries are bring-up-time, one thread.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreGem.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xHdp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xHub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSmu.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint64_t kGpuPage = 4096;
inline constexpr uint64_t kGartEntryBytes = 8;
inline constexpr uint64_t kDiscoveryReserveBytes = 0x10000;   // AmdgpuCore.md 7.2 step 3: the table sits in the last 64 KiB of VRAM

enum class GpuMemoryStatus : uint8_t {
  kOk,
  kNotAnswering,     // a location register read all-ones
  kNotPosted,        // the FB window programmed by the firmware is smaller than the video memory
  kNoWindows,        // AmdgpuCore's placement refused (no room for the GART in the MC space)
  kNoBusWindow,      // the bus window was asked for and cannot be placed (a VF, or less than kBusWindowMinimum below VRAM)
  kNoVisibleVram,    // the CPU view is too small for the GART table and the scratch page above the reserved bottom
  kOutOfMemory,
  kBadArgument,
};
const char* gpu_memory_status_name(GpuMemoryStatus status);

// 9.1: the firmware's placement of video memory. fb_end is inclusive (FB_TOP << 24 | 0xFFFFFF).
struct McLocation {
  uint64_t fb_start = 0, fb_end = 0;
  uint64_t fb_offset = 0;    // GCMC_VM_FB_OFFSET << 24: the physical address of VRAM offset 0 (the carve-out on an APU, else 0)
};
// Reads GCMC_VM_FB_LOCATION_BASE, _TOP and GCMC_VM_FB_OFFSET at the GC segment bases. kNotAnswering: one read all-ones. kNotPosted: the
// window is smaller than `vram_bytes` (RCC_CONFIG_MEMSIZE) or its top is below its base.
[[nodiscard]] GpuMemoryStatus read_mc_location(amd_core::AmdCoreMmio& mmio, const GcBases& bases, uint64_t vram_bytes, McLocation* out);

// The MC windows of 9.1 for the chip: VRAM where the firmware put it, the GART of the chip's size (9.1: 1 GiB on the APUs, 512 MiB on
// the discrete chips) plus `extra_gart_bytes` (the SMU's private buffer), placed high as on GC 10 (AmdgpuCore.md 9.2), no AGP.
[[nodiscard]] GpuMemoryStatus place_windows(const ChipInfo& chip, const McLocation& location, uint64_t vram_bytes, uint64_t extra_gart_bytes,
                                            bool virtual_function, amd_core::McLayout* out);

// The bus window: the AGP aperture of AmdgpuCore.md 9.1 placed at MC address 0 with AGP_BASE 0, so that in VMID 0 an MC address below
// agp_end is the bus address itself. The video engines' rings (VideoCodecs' AmdVideoRing) live in DMA memory and are given to the engine
// by their bus address; without this window context 0 would send those accesses to the default page. AmdgpuCore.md 9.2 step 3 places
// the aperture in the larger gap; here it takes the gap below VRAM, and the GART moves to the "high" position (gart_start = max_mc -
// size + 1, rounded down to 4 GiB) when the best-fit placement had put it below VRAM. The window ends at the 16 MiB granule (the AGP
// registers hold address >> 24) below the lower of VRAM and the GART. Refused (kNoBusWindow, `layout` unchanged) on a virtual function
// (the host owns the apertures, Navi1x.md 9.3 step 2) and when less than kBusWindowMinimum fits below VRAM.
inline constexpr uint64_t kBusWindowGranule = uint64_t{1} << 24;
inline constexpr uint64_t kBusWindowMinimum = uint64_t{4} << 30;   // every Below4G DMA buffer must be inside
[[nodiscard]] GpuMemoryStatus place_bus_window(bool virtual_function, amd_core::McLayout* layout);

// Flushes the VMID 0 TLB of both hubs after a GART change (MMHUB first, then GFXHUB, as the enable order of 9.3).
class IGartTlb {
 public:
  [[nodiscard]] virtual bool flush_gart() = 0;

 protected:
  constexpr IGartTlb() = default;
  ~IGartTlb() = default;
};

// The hubs of an AmdNavi2xGmc as an IGartTlb (engine 17, the kernel's).
class GmcGartTlb final : public IGartTlb {
 public:
  GmcGartTlb(AmdNavi2xHub& mmhub, AmdNavi2xHub& gfxhub) : mmhub_(mmhub), gfxhub_(gfxhub) {}
  [[nodiscard]] bool flush_gart() override {
    const bool mm = mmhub_.flush(0) == HubStatus::kOk;
    const bool gfx = gfxhub_.flush(0) == HubStatus::kOk;
    return mm & gfx;
  }

 private:
  AmdNavi2xHub& mmhub_;
  AmdNavi2xHub& gfxhub_;
};

struct GpuMemorySetup {
  amd_core::McLayout windows;
  uint64_t fb_offset = 0;          // McLocation::fb_offset
  uint64_t vram_bytes = 0;
  ByteView vram_cpu;               // the CPU view of BAR 0: VRAM offset 0 onwards (its length is the visible size)
  uint64_t reserved_low = 0;       // the pre-OS frame buffer (amd_core::stolen_vram), kept from offset 0
  uint64_t reserved_high = kDiscoveryReserveBytes;
  bool direct_hdp_flush = false;   // 7.2 step 3: a virtual function, or the remap page is not used
};

class AmdNavi2xGpuMemory final : public IFwMemory {
 public:
  AmdNavi2xGpuMemory(allocators::IAllocator& allocator, AmdNavi2xHdp& hdp);
  AmdNavi2xGpuMemory(const AmdNavi2xGpuMemory&) = delete;
  AmdNavi2xGpuMemory& operator=(const AmdNavi2xGpuMemory&) = delete;
  // Gives every buffer's memory back without touching the GART: destroy it only after both hubs are disabled (AmdNavi2xGmc::disable).
  ~AmdNavi2xGpuMemory();

  // Places the GART table and the scratch page at the bottom of the usable CPU-visible VRAM (both zeroed: every GART entry invalid),
  // allocates the dummy page, and opens both range spaces. Again after a failure or after a reset that lost VRAM: everything earlier is
  // forgotten (buffers still live are an error of the caller: kBadArgument).
  [[nodiscard]] GpuMemoryStatus init(const GpuMemorySetup& setup);
  bool ready() const { return ready_; }
  // The end of software teardown, after both hubs are disabled: the dummy page given back and the range spaces closed. False (and nothing
  // changed) while buffers are still live.
  [[nodiscard]] bool shut_down();

  // The apertures for both hubs (HubConfig of 9.3) with the GART table, scratch and dummy pages filled in.
  HubConfig hub_config(bool virtual_function, uint64_t vm_pages, bool translate_further) const;
  // Called once the hubs are enabled (nullptr again before they are disabled).
  void set_tlb(IGartTlb* tlb);
  // After a resume or reset in which VRAM may have lost its contents (the GART table lives there): the scratch page and every GART entry
  // written again from the record of live GTT buffers (unbound pages 0), then the HDP and TLB flushed. kNotAnswering: the TLB flush was
  // not acknowledged (the entries are written all the same); kBadArgument: not ready. VRAM buffers keep their place, not their contents.
  [[nodiscard]] GpuMemoryStatus restore_gart();

  uint64_t gart_table_physical() const { return setup_.fb_offset + table_offset_; }
  uint64_t gart_table_offset() const { return table_offset_; }
  uint64_t gart_pages() const { return gart_pages_; }
  uint64_t scratch_page_physical() const { return setup_.fb_offset + scratch_offset_; }
  uint64_t dummy_page_bus() const { return dummy_.bus(); }
  // The GART entry of page `page` as the hub reads it (0 for an unbound page). For the tests and the "reset magic" of AmdgpuCore.md 7.1.
  uint64_t gart_entry(uint64_t page);
  // The first 64 bytes of the GART table as the CPU sees them (AmdgpuCore.md 7.1 step 12, 15.4: VRAM lost when they changed).
  ConstByteView reset_magic() const;
  uint64_t free_vram_bytes();
  uint64_t free_gart_bytes();
  uint32_t live_buffers();

  // --- IFwMemory
  void hdp_flush() override { hdp_.flush(setup_.direct_hdp_flush); }
  void hdp_invalidate() override { hdp_.invalidate_read_cache(); }
  // Placement::Vram: CPU-visible VRAM; Gtt: zeroed system memory (one contiguous DmaBuffer) bound into the GART; VramOrGtt: VRAM first. `bytes` is
  // rounded up to 4 KiB; `alignment` must be a power of two (below 4 KiB taken as 4 KiB). False: not ready, a bad argument, out of
  // memory, or (GTT) the TLB flush failed, in which case nothing stays bound.
  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) override;
  // Unbinds (GTT: entries cleared, HDP and TLB flushed) and gives the memory back. A buffer this object did not hand out is ignored.
  void release(amd_fw::GpuBuffer& buffer) override;
  uint64_t vram_bytes() const override { return setup_.vram_bytes; }

 private:
  struct Block {
    driver::DmaBuffer system;     // GTT: the pages
    uint64_t start = 0;           // VRAM: byte offset; GTT: first GART page
    uint64_t bytes = 0;           // VRAM: bytes taken; GTT: pages * 4 KiB
    uint64_t id = 0;              // the buffer's cookie
    bool in_vram = false;
  };

  [[nodiscard]] bool allocate_vram_locked(uint64_t bytes, uint64_t alignment, amd_fw::GpuBuffer* out);
  [[nodiscard]] bool allocate_gtt_locked(uint64_t bytes, uint64_t alignment, amd_fw::GpuBuffer* out);
  [[nodiscard]] bool write_entries_locked(uint64_t first_page, uint64_t pages, uint64_t bus);   // bus 0: clear
  [[nodiscard]] bool flush_locked();
  void forget_locked();
  ArrayView<uint64_t> table_locked() const;

  allocators::IAllocator& allocator_;
  AmdNavi2xHdp& hdp_;
  kernel::Mutex lock_;
  GpuMemorySetup setup_;
  amd_core::AmdCoreRangeSpace vram_;
  amd_core::AmdCoreRangeSpace gart_;
  Hive<Block> blocks_;
  driver::DmaBuffer dummy_;
  IGartTlb* tlb_ = nullptr;
  uint64_t next_id_ = 0;
  uint64_t table_offset_ = 0, table_bytes_ = 0, scratch_offset_ = 0, gart_pages_ = 0;
  bool ready_ = false;
};

}  // namespace hardware::amd_navi2x
