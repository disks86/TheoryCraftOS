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

// The kernel's memory of a Navi 1x device (docs/Hardware/AMD/Navi1x.md 9.1 to 9.3; AmdgpuCore.md 9.2): what the hub programming of 9.3
// needs and every buffer the bring-up and the firmware unit ask for.
//
//   - VRAM: the CPU-visible part of video memory (BAR 0, mapped by the device) less the pre-OS reservation at offset 0, handed out first fit
//     (RangeAllocator). A VRAM buffer's GPU address is its MC address (vram_start + offset); the CPU writes it through BAR 0 (followed by an
//     HDP flush before the GPU reads it, 9.4: the owner's).
//   - GTT: system memory (DmaBuffer, device-reachable), bound page by page into the GART (context 0's single-level table, 9.1: 512 MiB by
//     default, 8 bytes per 4 KiB page, entries MTYPE UC | EXECUTABLE | READABLE | WRITEABLE | VALID with SYSTEM and SNOOPED, 9.2). The GPU
//     address is the GART address. The GART table itself lives in VRAM (amd_core::AmdCoreGart writes it through the BAR view).
//   - The scratch page (VRAM, the system aperture's default address, 9.3 step 2) and the dummy page (system memory, the protection-fault
//     default address).
//
// After entries are written into a GART the hub may already use, its VMID 0 TLB must be flushed (9.5): the owner lends an
// IAmdNavi1xGartTlb once the hubs run; before that no flush is needed (nothing is cached).
//
// Locking: allocate() and release() take one kernel::Mutex (they may be called by the bring-up thread and by later users); they allocate,
// so never under a spin lock or in an interrupt routine.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGmc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_navi1x {

// The VMID 0 TLB flush after a GART change (both hubs, 9.5). Implemented by the device over AmdNavi1xGmc.
class IAmdNavi1xGartTlb {
 public:
  [[nodiscard]] virtual bool flush_gart_tlb() = 0;

 protected:
  constexpr IAmdNavi1xGartTlb() = default;
  ~IAmdNavi1xGartTlb() = default;
};

struct MemorySetup {
  amd_core::McLayout windows;     // place_mc()
  uint64_t fb_offset = 0;         // GCMC_VM_FB_OFFSET << 24 (9.1)
  ByteView vram_cpu;              // the CPU's view of VRAM from offset 0 (BAR 0); only this part is handed out
  uint64_t reserved_low = 0;      // bytes from offset 0 kept for the pre-OS frame buffer (amd_core::stolen_vram)
};

enum class MemoryStatus : uint8_t {
  kOk,
  kBadArgument,   // windows inverted, no GART, a visible window smaller than the GART table, an unaligned reservation
  kNoMemory,      // the GART table, the scratch page or the dummy page could not be allocated
};

class AmdNavi1xMemory final : public IAmdNavi1xGpuMemory {
 public:
  static constexpr uint32_t kMaxBuffers = 256;
  static constexpr uint64_t kPage = 4096;

  explicit AmdNavi1xMemory(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~AmdNavi1xMemory() { shutdown(); }
  AmdNavi1xMemory(const AmdNavi1xMemory&) = delete;
  AmdNavi1xMemory& operator=(const AmdNavi1xMemory&) = delete;

  // Places the GART table (gart_bytes / 512, 4 KiB aligned) and the scratch page in VRAM, allocates the dummy page. On failure nothing stays
  // allocated.
  [[nodiscard]] MemoryStatus init(const MemorySetup& setup);
  // Gives back every buffer still allocated (their GART entries are cleared) and the three pages.
  void shutdown();
  bool ready() const { return ready_; }

  void set_tlb(IAmdNavi1xGartTlb* tlb) { tlb_ = tlb; }

  const amd_core::McLayout& windows() const { return windows_; }
  uint64_t gart_table_mc() const { return gart_table_mc_; }
  uint64_t gart_base_pde() const { return gart_ ? gart_->base_pde() : 0; }
  uint64_t scratch_page_mc() const { return scratch_mc_; }
  uint64_t dummy_page_bus() const { return dummy_.bus(); }
  const amd_core::AmdCoreGart* gart() const { return gart_.has_value() ? &gart_.value() : nullptr; }

  // The HubSetup of 9.3 for this layout (both hubs take the same apart from their registers). `max_pfn`: pages of a per-process VM.
  HubSetup hub_setup(bool virtual_function, uint64_t max_pfn) const;

  // IAmdNavi1xGpuMemory: VRAM for Placement::Vram; GTT for Gtt and VramOrGtt (the CPU writes it at full speed and no HDP flush is needed).
  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) override;
  void release(amd_fw::GpuBuffer& buffer) override;

  // MC address of a VRAM byte offset and the CPU view's bus-side counterpart (9.1: bus = mc - vram_start + fb_offset).
  uint64_t vram_mc(uint64_t offset) const { return windows_.vram_start + offset; }
  uint32_t live_buffers() const;
  uint64_t gart_pages_used() const;

 private:
  struct Record {
    bool used = false;
    bool in_vram = false;
    uint64_t vram_offset = 0;
    uint64_t gart_first = 0, gart_pages = 0;
    driver::DmaBuffer system;
  };
  [[nodiscard]] bool allocate_vram(uint64_t bytes, uint64_t alignment, Record& record, amd_fw::GpuBuffer* out);
  [[nodiscard]] bool allocate_gtt(uint64_t bytes, uint64_t alignment, Record& record, amd_fw::GpuBuffer* out);
  [[nodiscard]] bool bind(uint64_t first, uint64_t bus, uint64_t pages);
  void free_record(Record& record);

  allocators::IAllocator& allocator_;
  mutable kernel::Mutex lock_;
  bool ready_ = false;
  amd_core::McLayout windows_;
  uint64_t fb_offset_ = 0;
  ByteView vram_cpu_;
  amd_core::AddressingProfile profile_;
  uint64_t gart_flags_ = 0;
  uint64_t gart_table_offset_ = 0, gart_table_mc_ = 0, scratch_offset_ = 0, scratch_mc_ = 0;
  Optional<amd_core::AmdCoreGart> gart_;
  driver::DmaBuffer dummy_;
  RangeAllocator<kMaxBuffers + 4> vram_;
  RangeAllocator<kMaxBuffers + 4> gart_space_;   // GART page indices
  Record records_[kMaxBuffers];
  IAmdNavi1xGartTlb* tlb_ = nullptr;
};

}  // namespace hardware::amd_navi1x
