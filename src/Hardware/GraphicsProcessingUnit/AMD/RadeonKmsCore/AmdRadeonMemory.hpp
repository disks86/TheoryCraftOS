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

// Radeon GPU memory (docs/Hardware/AMD/RadeonKmsCore.md 9.1 and 9.2): where VRAM and the GTT go in the GPU address space, and the GART
// with its shadow table, dummy page, bind/unbind and resume rewrite. The entry format and the table/TLB registers are the family's
// (IAmdRadeonGartHardware); the R600-and-later 64-bit entry bits are here because the GART and the VM tables of several families share them.
#pragma once
#include <stdint.h>
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

// 9.1.
struct AgpAperture {
  uint64_t base = 0;
  uint64_t size = 0;
};

struct AddressLayout {
  uint64_t vram_start = 0, vram_end = 0, vram_size = 0;   // end inclusive
  bool vram_limited = false;                               // the usable VRAM was cut to the CPU-visible aperture
  uint64_t gtt_start = 0, gtt_end = 0, gtt_size = 0;
  bool gtt_shrunk = false;                                 // the GTT was made smaller to fit the free space
};

// Step 1: VRAM at `base` with `real_size` bytes; limited to `visible_aperture` bytes if it would pass `mask` or overlap the AGP aperture.
void place_vram(uint64_t base, uint64_t real_size, uint64_t visible_aperture, uint64_t mask, const AgpAperture* agp, AddressLayout* layout);
// Step 2 (no AGP) or step 3 (AGP): the GTT. `gtt_alignment` is the family's GTT base alignment (a power of two, at least 1).
// False if no GTT fits (no free space on either side, or a zero size).
[[nodiscard]] bool place_gtt(uint64_t requested_size, uint64_t gtt_alignment, uint64_t mask, const AgpAperture* agp, AddressLayout* layout);

inline constexpr uint64_t kGpuPageBytes = 4096;

// 9.2: the flags the common code passes to the family's entry encoder.
namespace gart_flag {
inline constexpr uint32_t kValid = 1;
inline constexpr uint32_t kReadable = 2;
inline constexpr uint32_t kWritable = 4;
inline constexpr uint32_t kSnooped = 8;
}  // namespace gart_flag

// The 64-bit page-table entry of R600 and later (GART and VM tables).
namespace pte {
inline constexpr uint64_t kValid = 1ull << 0;
inline constexpr uint64_t kSystem = 1ull << 1;
inline constexpr uint64_t kSnooped = 1ull << 2;
inline constexpr uint64_t kReadable = 1ull << 5;
inline constexpr uint64_t kWritable = 1ull << 6;
inline constexpr uint32_t kFragmentShift = 7;
inline constexpr uint64_t kFragmentMask = 0x1full << kFragmentShift;
inline constexpr uint64_t kAddressMask = ~0xfffull;
inline constexpr uint32_t kFragment4K = 0, kFragment64K = 4, kFragment256K = 6;
}  // namespace pte
// An entry from a page address, the common flags, whether the address is a system (bus) address and the fragment field.
uint64_t r600_pte(uint64_t address, uint32_t flags, bool system, uint32_t fragment);

// The family part of a GART.
class IAmdRadeonGartHardware {
 public:
  // The entry for a GPU page (a 4 KiB-aligned bus address with the flags of gart_flag).
  virtual uint64_t encode(uint64_t address, uint32_t flags) = 0;
  // Stores the entry in the table the chip reads (32 or 64 bits wide, in system memory or VRAM).
  virtual void write_entry(uint32_t index, uint64_t entry) = 0;
  virtual void flush_tlb() = 0;

 protected:
  IAmdRadeonGartHardware() = default;
  ~IAmdRadeonGartHardware() = default;
};

enum class GartStatus : uint8_t { Ok, OutOfMemory, OutOfRange, BadPageSize, NotReady };

class AmdRadeonGart {
 public:
  AmdRadeonGart(allocators::IAllocator& allocator, IAmdRadeonGartHardware& hardware) : hardware_(hardware), shadow_(allocator) {}

  // Sets up the shadow for `gtt_bytes` of GTT (a multiple of 4 KiB) and points every entry at the dummy page (bus address, 4 KiB aligned).
  [[nodiscard]] GartStatus init(uint64_t gtt_bytes, uint64_t dummy_page_bus);
  uint32_t entry_count() const { return entries_; }

  // Maps CPU pages of `cpu_page_bytes` (4 KiB or a multiple) from GTT offset `gtt_offset` on: each CPU page fills cpu_page_bytes / 4096
  // consecutive GPU entries. Then a barrier and a TLB flush. `flags` are those of gart_flag.
  [[nodiscard]] GartStatus bind(uint64_t gtt_offset, ArrayView<const uint64_t> cpu_pages_bus, uint32_t cpu_page_bytes, uint32_t flags);
  // Points the entries of `cpu_page_count` CPU pages at the dummy page again; barrier; flush.
  [[nodiscard]] GartStatus unbind(uint64_t gtt_offset, uint64_t cpu_page_count, uint32_t cpu_page_bytes);
  // After the table was pinned again (resume): rewrites every entry from the shadow and flushes.
  void restore();

  uint64_t shadow_entry(uint32_t index) const;

 private:
  [[nodiscard]] GartStatus range(uint64_t gtt_offset, uint64_t cpu_page_count, uint32_t cpu_page_bytes, uint32_t* first, uint32_t* per_cpu_page) const;

  IAmdRadeonGartHardware& hardware_;
  mutable kernel::Mutex lock_;
  List<uint64_t> shadow_;
  uint64_t dummy_entry_ = 0;
  uint32_t entries_ = 0;
};

}  // namespace hardware::amd_radeon
