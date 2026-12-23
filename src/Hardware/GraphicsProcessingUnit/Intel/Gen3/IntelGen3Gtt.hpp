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

// The global GTT of Gen2 and Gen3 (docs/Hardware/Intel/Gen3.md 7 steps 5 to 7, 9.2): the entry formats, the enable sequence, the scratch
// page, binding and clearing entries, and the chipset flush that makes CPU writes to RAM visible to the GPU.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Memory.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen3 {

enum class GttCache : uint8_t { Uncached, Cached };

// 9.2: bits 31:12 page address, bit 0 valid, bits 2:1 = 3 for cacheable system memory; G33/Pineview add address bits 35:32 in bits
// 7:4. False for an unaligned address or one beyond the chip's reach (32 bits, 36 on G33/Pineview).
[[nodiscard]] bool gtt_encode(const Chip& chip, uint64_t bus_address, GttCache cache, uint32_t* entry);
// The bus address an entry points at (the inverse of gtt_encode, for read-back and the error dump).
uint64_t gtt_decode(const Chip& chip, uint32_t entry);
inline bool gtt_valid(uint32_t entry) { return (entry & 1u) != 0; }

// 9.2 chipset flush.
class IntelGen3ChipsetFlush {
 public:
  static constexpr uint64_t kHicPollUs = 50, kHicTimeoutUs = 1'000'000;

  IntelGen3ChipsetFlush(const Chip& chip, driver::IRegisterSpace& mmio, driver::ITimeSource& time) : chip_(chip), mmio_(mmio), time_(time) {}

  // Gen3 (7 step 7): reads the flush page register (bridge 0x60 on 915/945, 0x70/0x74 on G33/Pineview). If bit 0 is clear, one page of
  // unused bus address space is taken from `space` and written with bit 0 set. `*page` gets the page's bus address, which the caller maps
  // uncached and hands to attach(). Gen2: nothing to set up. Dead for an all-ones register, Unsupported if a page is needed and there is no
  // `space`, NoSpace if it has none.
  [[nodiscard]] Status setup(driver::IRegisterSpace& bridge, IIntelGen3BusSpace* space, uint64_t* page);
  void attach(driver::IRegisterSpace& page) { page_ = &page; }
  // On unload: a page this driver allocated is disabled and given back.
  void release(driver::IRegisterSpace& bridge);

  // The flush after the CPU wrote `written` (memory the GPU will read). Gen2: the written lines are written back from every CPU's caches
  // (clflush reaches every cache of the coherence domain: the document's wbinvd on every CPU does the same for these lines), then HIC bit 31
  // is set and polled until clear (50 us steps, 1 s). Gen3: a store fence, then 1 is written to the first dword of the flush page.
  // NotReady on Gen3 before attach(), Timeout when HIC does not clear, Dead when it reads all-ones.
  [[nodiscard]] Status flush(ConstByteView written = {});

 private:
  Chip chip_;
  driver::IRegisterSpace& mmio_;
  driver::ITimeSource& time_;
  driver::IRegisterSpace* page_ = nullptr;
  IIntelGen3BusSpace* space_ = nullptr;
  uint64_t allocated_page_ = 0;
};

class IntelGen3Gtt {
 public:
  // `table`: the CPU mapping of the entries (GTTADR on Gen3; MMADR on Gen2, where the table starts at `table_offset` 0x10000).
  IntelGen3Gtt(const Chip& chip, driver::IRegisterSpace& mmio, driver::IRegisterSpace& table, uint64_t table_offset, IntelGen3ChipsetFlush& flush)
      : chip_(chip), mmio_(mmio), table_(table), table_offset_(table_offset), flush_(flush) {}
  ~IntelGen3Gtt() { release(); }
  IntelGen3Gtt(const IntelGen3Gtt&) = delete;
  IntelGen3Gtt& operator=(const IntelGen3Gtt&) = delete;

  // 7 step 5: takes the sizes from `layout`, allocates the zeroed scratch page below 4 GiB and points every entry outside
  // [keep_first, keep_first + keep_count) at it (the firmware's framebuffer, which stays as the firmware left it). A software copy of every
  // entry is kept (from the allocator) so that resume can rewrite the table (7, 15.4). OutOfMemory without a page or the copy (nothing is
  // kept then), BadArgument when the table mapping is too small or the kept range lies outside the table.
  [[nodiscard]] Status initialize(allocators::IAllocator& allocator, const MemoryLayout& layout, uint64_t keep_first = 0, uint64_t keep_count = 0);

  // 7 step 6, also on resume and after a reset: `bridge` is 0:0.0 (GMCH_CTRL on Gen2), `saved_pgtbl_ctl` the PGTBL_CTL value read at the
  // first probe. Invalid when an enable bit did not stick (Gen2 GMCH_CTRL bit 2; PGTBL_CTL bit 0 on Gen2/915/945), Dead for all-ones.
  [[nodiscard]] Status enable(driver::IRegisterSpace& bridge, uint32_t saved_pgtbl_ctl);

  // Points `pages.size()` entries from `first` at the pages (bus addresses), then reads the last entry back and flushes the chipset.
  // BadArgument for a range outside the table or an address gtt_encode refuses (nothing is written then). The buffers must be idle.
  [[nodiscard]] Status bind(uint64_t first, ArrayView<const uint64_t> pages, GttCache cache);
  // Points `count` entries from `first` back at the scratch page (the same read-back and flush).
  [[nodiscard]] Status clear(uint64_t first, uint64_t count);
  // Every entry rewritten from a copy the caller kept (resume, 7: "rewrites every GTT entry").
  [[nodiscard]] Status restore(ArrayView<const uint32_t> entries);
  // Every entry rewritten from the unit's own copy (resume: the table may live in memory that lost its contents, 15.4).
  [[nodiscard]] Status restore();
  // Gives back the scratch page and the copy (the entries must no longer be used by the GPU). initialize() may run again afterwards.
  void release();
  // The software copy of entry `index` (0 outside the table).
  uint32_t shadow_entry(uint64_t index) const { return index < shadow_.size() ? shadow_[index] : 0; }

  uint32_t read_entry(uint64_t index) const;
  uint64_t entries() const { return total_entries_; }
  uint64_t mappable_entries() const { return mappable_entries_; }
  uint64_t scratch_bus() const { return scratch_.bus(); }
  uint32_t scratch_entry() const { return scratch_entry_; }

  // 9.2 ordering of CPU writes made through the aperture: a store fence; on the "GGTT not coherent" chips (all Gen2, the 915G) also the
  // chipset flush and an uncached read of RING_TAIL (0x2030).
  [[nodiscard]] Status aperture_writes_done();

 private:
  void write_entry(uint64_t index, uint32_t value) {
    shadow_[index] = value;
    table_.write32(table_offset_ + index * 4, value);
  }
  [[nodiscard]] Status finish(uint64_t last);

  Chip chip_;
  driver::IRegisterSpace& mmio_;
  driver::IRegisterSpace& table_;
  uint64_t table_offset_;
  IntelGen3ChipsetFlush& flush_;
  driver::DmaBuffer scratch_;
  allocators::IAllocator* allocator_ = nullptr;
  ArrayView<uint32_t> shadow_;
  uint32_t scratch_entry_ = 0;
  uint64_t total_entries_ = 0, mappable_entries_ = 0;
};

}  // namespace hardware::intel_gen3
