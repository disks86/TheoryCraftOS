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

// A GPU address space of Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md 9.1-9.3): the page tables of format v1 (GM107..GM20B)
// and v2 (Pascal, with 2 MiB pages in PD0 and sparse entries from GM200 on), built by MemoryAndFifo's walker (NvMemFifoAddressSpace),
// with this chip family's rules applied in front of it:
//
//   - the address-space limits and big page size of the chip and of the MMU mode nvmaxwell_fb_mmu_init set (9.1);
//   - the kind chosen by nvmaxwell_choose_kind before the walker sees it, so that the Pascal dGPUs never get a compressed kind (19);
//   - compression tags: the range [first, last] is checked against the tag store and the tag field width (16 bits when 0x100c80 bit 12,
//     USE_FULL_COMP_TAG_LINE, is set: GM200+ in the 64 KiB and per-space modes; 17 otherwise; 18 on GP10B), and cleared through the CBC
//     (9.3 step 3) before the first PTE is written;
//   - GM20x with 64 KiB pages: one tag line per 128 KiB and PTE bit 60 from bit 16 of the page's physical address (NVIDIA's rule of 9.2,
//     which MemoryAndFifo's nvmf_comptagline implements). Two pages of one buffer would share a line half when the buffer's offset and
//     the physical address disagree in bit 16, so such a placement is mapped with the uncompressed kind;
//   - GP10B: one tag line per 64 KiB of system memory (9.3, nvgpu). MemoryAndFifo writes tags for VRAM only (its v2 encoder refuses a tag
//     with a system-memory address, since the tag field 53:36 overlaps address bits 53:36 there), so this space maps the pages with the
//     uncompressed kind and then rewrites the high half of each 64 KiB PTE with the compressed kind and its tag. That needs the page's
//     address below 2^40 (address bits 35:8 only); higher pages, and 2 MiB pages (one tag field for 32 lines), stay uncompressed;
//   - GM20B: compression is in system memory too (no VRAM); MemoryAndFifo keeps compressed kinds for VRAM only, so its PTEs get the kind
//     and tag (bits 43:36, 60:44, which do not overlap the 28-bit system-memory address) rewritten in the same way;
//   - Tegra (GM20B, GP10B): no VRAM: neither tables nor pages may be placed there.
//
// TLB invalidation after map()/unmap() is the caller's, as for the walker: invalidate() runs nvmaxwell_tlb_invalidate for this space.
//
// Not synchronized: the device's memory manager serializes every call on one space (map() allocates, so not under a spin lock).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_maxwell {

struct NvMaxwellSpaceSetup {
  uint64_t start = 0;                                // 4 KiB aligned
  uint64_t bytes = 0;                                // a multiple of 4 KiB, inside the 40-bit (Maxwell) or 49-bit (Pascal) space
  NvMaxwellBigPage mode = NvMaxwellBigPage::PerSpace;   // what nvmaxwell_fb_mmu_init programmed into 0x100c80
  uint32_t big_page_bytes = 0x10000;                 // 64 or 128 KiB; must agree with the mode (only PerSpace on GM200..GM20B chooses)
  // Compression (9.3): the tag store of nvmaxwell_tag_plan (tag_lines 0: no tags, compressed kinds always fall back), and what the CBC
  // clear of 9.3 step 3 needs. All three are required when tag_lines is not 0.
  uint32_t tag_lines = 0;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  const NvMaxwellLtcInfo* ltc = nullptr;
};

// One mapping. The fields are those of MemoryAndFifo's NvMemFifoMapRequest; `kind` is checked and possibly replaced here first.
struct NvMaxwellMapRequest {
  uint64_t va = 0;
  uint64_t bytes = 0;
  nv_memfifo::NvMemFifoAperture aperture = nv_memfifo::NvMemFifoAperture::Vram;
  uint64_t physical = 0;                  // a contiguous range (VRAM: its offset), or
  ArrayView<const uint64_t> pages;        // one address per page (then page_shift is required)
  uint8_t page_shift = 0;                 // 12, 16 or 17 (the space's big page), 21 (Pascal); 0: the largest that fits
  uint8_t kind = 0;
  bool tags = false;                      // tag lines comptag_first.. are reserved for this mapping (in units of the chip's tag line)
  uint32_t comptag_first = 0;
  nv_memfifo::NvMemFifoPte attributes;    // read_only, privileged, volatile_, atomic_disable (Pascal), lock, read/write disable (v1)
};

// What map() did.
struct NvMaxwellMapping {
  uint8_t kind = 0;          // the kind in the PTEs
  bool compressed = false;   // tags back the mapping
  uint8_t page_shift = 0;    // the page size used
  uint32_t first_tag = 0, last_tag = 0;   // with `compressed`: the tag lines cleared and used
};

class NvMaxwellAddressSpace {
 public:
  NvMaxwellAddressSpace(allocators::IAllocator& allocator, nv_memfifo::INvMemFifoTableMemory& memory);
  NvMaxwellAddressSpace(const NvMaxwellAddressSpace&) = delete;
  NvMaxwellAddressSpace& operator=(const NvMaxwellAddressSpace&) = delete;

  // BadArgument for limits, a big page size or mode the chip cannot take (GM107/GM108: global modes only; Pascal: per space, 64 KiB), or
  // a tag store without its registers; Unsupported for a chip MemoryAndFifo does not describe; OutOfMemory for the root (or, on Tegra, a
  // root the table memory placed in VRAM).
  [[nodiscard]] NvMaxwellStatus initialize(const NvMaxwellChip& chip, const NvMaxwellSpaceSetup& setup);
  void shutdown();
  bool ready() const { return space_.ready(); }

  // The root for the instance block, through nvmaxwell_instance_pdb (`replayable`: Pascal TEX/GCC faults to the fault buffer).
  [[nodiscard]] NvMaxwellStatus root(bool replayable, nv_memfifo::NvMemFifoPdb* out) const;
  // nvmaxwell_tlb_invalidate of this space (BarSpace for a BAR1/BAR2 space: HUB_ONLY).
  [[nodiscard]] NvMaxwellStatus invalidate(driver::IRegisterSpace& bar0, driver::ITimeSource& time, bool bar_space) const;

  // BadArgument: not initialized, a range or page size the space cannot map, an invalid kind, VRAM on Tegra, tags asked for without a tag
  // store or past it or past the tag field; InUse: part of the range is mapped (nothing changed); OutOfMemory: a table could not be
  // allocated (nothing stays mapped); Unsupported: a 2 MiB page before Pascal; Timeout / DeviceLost / PrivError: the CBC clear.
  [[nodiscard]] NvMaxwellStatus map(const NvMaxwellMapRequest& request, NvMaxwellMapping* out = nullptr);
  // BadArgument for a range outside the space or one that would cut a big or 2 MiB page (nothing changed).
  [[nodiscard]] NvMaxwellStatus unmap(uint64_t va, uint64_t bytes);
  // Every table [va, va + bytes) needs for pages of `page_shift`, without mapping (BAR2 spaces, 9.4).
  [[nodiscard]] NvMaxwellStatus preallocate(uint64_t va, uint64_t bytes, uint8_t page_shift);
  // GM200+ (Unsupported on GM107/GM108): unmapped addresses inside read zero and drop writes (9.2). Big page aligned, not overlapping.
  [[nodiscard]] NvMaxwellStatus set_sparse(uint64_t va, uint64_t bytes);
  [[nodiscard]] NvMaxwellStatus clear_sparse(uint64_t va, uint64_t bytes);

  // The page that maps `va` (GP10B compressed system-memory pages decoded with the unit's field layout).
  [[nodiscard]] Optional<nv_memfifo::NvMemFifoTranslation> translate(uint64_t va) const;
  // The walker's raw views, for tests and fault reports.
  const nv_memfifo::NvMemFifoAddressSpace& walker() const { return space_; }
  uint32_t tag_bits() const { return tag_bits_; }

 private:
  // The caller's table memory, with the tables remembered by GPU address (GP10B: to find a PTE to rewrite) and VRAM refused on Tegra.
  class Tables final : public nv_memfifo::INvMemFifoTableMemory {
   public:
    Tables(allocators::IAllocator& allocator, nv_memfifo::INvMemFifoTableMemory& inner) : inner_(inner), known_(allocator) {}
    [[nodiscard]] bool allocate_table(uint64_t bytes, uint32_t align, nv_memfifo::NvMemFifoTable* out) override;
    void free_table(const nv_memfifo::NvMemFifoTable& table) override;
    void tables_written() override { inner_.tables_written(); }
    const nv_memfifo::NvMemFifoTable* find(nv_memfifo::NvMemFifoAperture aperture, uint64_t address) const;
    bool tegra = false;
    bool remember = false;

   private:
    static uint64_t key(nv_memfifo::NvMemFifoAperture aperture, uint64_t address) { return address | static_cast<uint64_t>(aperture); }
    nv_memfifo::INvMemFifoTableMemory& inner_;
    Dictionary<uint64_t, nv_memfifo::NvMemFifoTable> known_;
  };

  uint8_t pick_shift(const NvMaxwellMapRequest& r) const;
  bool placement_compressible(const NvMaxwellMapRequest& r, uint8_t shift) const;
  [[nodiscard]] bool write_tegra_tags(const NvMaxwellMapRequest& r, uint8_t kind);

  Tables tables_;                            // before space_: the walker frees its tables into it when it is destroyed
  nv_memfifo::NvMemFifoAddressSpace space_;
  NvMaxwellChip chip_;
  nv_memfifo::NvMemFifoChip mf_;
  NvMaxwellSpaceSetup setup_;
  uint32_t tag_bits_ = 0;
};

}  // namespace hardware::nv_maxwell
