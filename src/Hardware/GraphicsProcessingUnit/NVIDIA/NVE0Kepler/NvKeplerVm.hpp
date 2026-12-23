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


// Channel address spaces and compression tags of a Kepler GPU (docs/Hardware/Nvidia/NVE0Kepler.md 9.1-9.5, 9.7, 7.4 step 4.4):
//
//   - NvKeplerTagPool: the tag lines of the compression tag RAM (9.7) handed out per mapping or per memory object. The count for a
//     buffer is 9.3's (size rounded up to 128 KiB) >> 16 with 64 KiB big pages, >> 17 with 128 KiB ones; every range is cleared with
//     the CBC clear of 7.4 step 4.4 when it is allocated and again when it is freed (9.7 step 5).
//   - NvKeplerVm: one 40-bit GPU virtual address space (9.1) on the MemoryAndFifo walker, its tables in instance memory: the VA
//     allocator, map and unmap with the rules of 9.3 (big pages for compressed kinds in VRAM with tags, the uncompressed kind otherwise,
//     VOLATILE for coherent system memory by default, the first tag = range start + (offset in the memory object >> 17)), and the TLB
//     invalidate of 9.5 (type 0x1, all pages of this page directory) after every change; joining an instance block (9.4, 0x200-0x20c).
//
// Not synchronized: the owner of the space (a channel or a client) serializes. map() allocates, so not in an interrupt handler.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerInstmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerLtc.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::nv_kepler {

// A range of tag lines.
struct NvKeplerTags {
  uint32_t first = 0;
  uint32_t count = 0;
  bool valid() const { return count != 0; }
};

// 9.3: tags for a buffer of `bytes` (non-zero): round up to 128 KiB, then >> 16 (64 KiB big pages) or >> 17. Empty for 0 or a count past
// the 17-bit tag field.
[[nodiscard]] Optional<uint32_t> nvk_tags_for(uint64_t bytes, bool big_page_64k);

class NvKeplerTagPool {
 public:
  // `tag_ram` from nvk_ltc_tag_ram (its tag count), the LTC counts for the CBC clear. BadArgument for an unknown chip or no tags.
  [[nodiscard]] NvKeplerStatus initialize(const NvKeplerChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                          const NvKeplerLtcCounts& counts, const NvKeplerTagRam& tag_ram, bool big_page_64k);
  bool ready() const { return ready_; }
  uint32_t tags() const { return allocator_.tags(); }
  uint32_t in_use() const { return in_use_; }

  // Tags for `bytes`, cleared. OutOfMemory when the tag RAM has no such range left (an ordinary outcome: the caller maps uncompressed);
  // Timeout when the clear does not finish (the range is given back).
  [[nodiscard]] NvKeplerStatus allocate(uint64_t bytes, NvKeplerTags* out);
  // Clears the range and gives it back. BadArgument for a range this pool did not hand out.
  [[nodiscard]] NvKeplerStatus release(const NvKeplerTags& tags);

 private:
  driver::IRegisterSpace* bar0_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  NvKeplerLtcCounts counts_;
  nv_memfifo::NvMemFifoTagAllocator allocator_;
  bool big_page_64k_ = false;
  bool ready_ = false;
  uint32_t in_use_ = 0;
};

struct NvKeplerMapRequest {
  uint64_t va = 0;                     // 0: the space picks an address aligned to the page size
  uint64_t bytes = 0;
  nv_memfifo::NvMemFifoAperture aperture = nv_memfifo::NvMemFifoAperture::Vram;
  uint64_t physical = 0;               // a physically contiguous range (VRAM offset or bus address)
  ArrayView<const uint64_t> pages;     // or one address per page (then page_shift must be given)
  uint8_t page_shift = 0;              // 12 or the big-page shift; 0: big pages when everything is aligned to them, else 4 KiB
  uint8_t kind = 0;                    // 9.6
  bool compress = false;               // want compression tags (only VRAM on big pages gets them, 9.3)
  NvKeplerTags object_tags;            // tags of the memory object (valid: used with object_offset instead of the mapping's own)
  uint64_t object_offset = 0;          // offset of this mapping in the memory object
  bool read_only = false;
  bool privileged = false;
  bool volatile_default = true;        // 9.3: VOLATILE for coherent system memory when the caller gives no arguments
  bool volatile_ = false;              // used when volatile_default is false
};

struct NvKeplerMapping {
  uint64_t va = 0;
  uint64_t bytes = 0;
  uint8_t page_shift = 0;
  NvKeplerTags own_tags;               // tags this mapping allocated (freed with it)
  bool va_allocated = false;           // the space picked the address
  bool valid() const { return bytes != 0; }
};

class NvKeplerVm {
 public:
  static constexpr uint64_t kVaBits = 40;
  // The first big page (128 KiB) is never handed out, so a null GPU pointer faults.
  static constexpr uint64_t kVaStart = 0x20000;
  // Small pages live below 2^39 and big pages above it, so no PDE ever holds both page sizes (a PDE boundary for either big-page size):
  // NVE0Kepler.md 9.2 makes an LPT entry of 0x2 hide the small-page table, and the MemoryAndFifo walker writes 0x2 over small pages
  // when a PDE holds both (status file, integration request R4). A fixed address must lie in the half of its page size.
  static constexpr uint64_t kBigVaStart = uint64_t{1} << 39;

  NvKeplerVm(allocators::IAllocator& allocator, NvKeplerInstmem& instmem, NvKeplerTagPool* tags);
  ~NvKeplerVm() { shutdown(); }
  NvKeplerVm(const NvKeplerVm&) = delete;
  NvKeplerVm& operator=(const NvKeplerVm&) = delete;

  // The 40-bit space with the instance memory's big-page size. BadState before instance memory is ready, OutOfMemory without room for
  // the root.
  [[nodiscard]] NvKeplerStatus initialize();
  // Frees every table. Every instance block must have been unbound first.
  void shutdown();
  bool ready() const { return space_.ready(); }

  [[nodiscard]] NvKeplerStatus map(const NvKeplerMapRequest& request, NvKeplerMapping* out);
  [[nodiscard]] NvKeplerStatus unmap(NvKeplerMapping* mapping);
  // 9.5 type 0x1 for this space.
  [[nodiscard]] NvKeplerStatus invalidate();

  // 9.4: the space's root into an instance block (0x200-0x20c).
  [[nodiscard]] NvKeplerStatus join(ByteView instance_block);
  [[nodiscard]] Optional<nv_memfifo::NvMemFifoPdb> pdb() const { return space_.pdb(); }
  const nv_memfifo::NvMemFifoAddressSpace& space() const { return space_; }
  uint8_t big_shift() const { return instmem_.config().big_page_64k ? 16 : 17; }

 private:
  NvKeplerInstmem& instmem_;
  NvKeplerTagPool* tags_;
  nv_memfifo::NvMemFifoAddressSpace space_;
  RangeAllocator<1024> small_va_;   // [kVaStart, kBigVaStart)
  RangeAllocator<1024> big_va_;     // [kBigVaStart, 2^40)
};

}  // namespace hardware::nv_kepler
