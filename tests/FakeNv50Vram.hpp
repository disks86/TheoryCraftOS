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

// A model of NV50-family VRAM as the CPU sees it (docs/Hardware/Nvidia/NV50Tesla.md 3, 6, 9.2, 9.4), written from the document and not
// from the unit's code: the VRAM bytes, the PRAMIN window that follows 0x1700, and the BAR3 aperture, which this model resolves through
// the page tables in its own VRAM exactly as the MMU would (BAR instance block from 0x1704, page directory at 0x1400 / 0x200 of it, the
// BAR3 space at VM address 0x0100000000). It also translates any VM address of any instance block, for tests of the channel VMs and BAR1.
//
// Assumptions of this model:
//  - The BAR aperture is linear only if every page of it translates to consecutive VRAM: bar3() checks that for `bar3_bytes` and
//    returns an empty view (and counts a violation) otherwise. A real aperture would show whatever the PTEs say; a linear map is what
//    the unit promises, so anything else is a failure here.
//  - The VRAM aperture of a PTE (bits 5:4 = 0) and of a PDE (bits 3:2 = 0) is all this model resolves; on the IGPs (aperture 3 plus the
//    stolen base) translate() returns the system address and bar3() subtracts `stolen_base`.
//  - The contiguous-run field (PTE bits 9:7) is applied as 9.2 says: the hardware takes the address of the run's first PTE and adds the
//    position inside the run. 9.2 also says every PTE of a run is identical; MemoryAndFifo writes each page's own address into the
//    later PTEs of a run instead. The model reads only the first PTE of a run, so both encodings resolve the same way here (status file,
//    open gaps).
#pragma once
#include <stdint.h>
#include <string.h>
#include <optional>
#include <vector>
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Instmem.hpp"

namespace nv50test {

class FakeNv50Vram final : public hardware::nv_nv50::INv50VramWindows {
 public:
  FakeNv50Vram(drivertest::RegisterModel& bar0, uint64_t bytes, bool g80) : bar0_(bar0), vram_(bytes, 0xa5), g80_(g80) {}

  uint64_t bar3_bytes = 0;      // how much of the BAR3 aperture bar3() must resolve (the heap the unit maps)
  uint64_t stolen_base = 0;
  bool refuse_pramin = false;
  bool refuse_bar3 = false;
  int violations = 0;

  ByteView pramin() override {
    if (refuse_pramin) return ByteView();
    const uint64_t base = (bar0_.peek(0x1700) & 0xffffff) << 16;
    if (base >= vram_.size()) return ByteView();
    const uint64_t bytes = vram_.size() - base < 0x100000 ? vram_.size() - base : 0x100000;
    return ByteView(vram_.data() + base, bytes);
  }

  ByteView bar3() override {
    if (refuse_bar3) return ByteView();
    const uint64_t block = (bar0_.peek(0x1704) & 0x3fffffff) << 12;
    std::optional<uint64_t> first;
    for (uint64_t offset = 0; offset < bar3_bytes; offset += 0x1000) {
      const std::optional<uint64_t> physical = translate(block, 0x100000000ull + offset);
      if (!physical || *physical < stolen_base) return fail();
      const uint64_t vram = *physical - stolen_base;
      if (!first) first = vram;
      if (vram != *first + offset) return fail();
    }
    if (!first || *first + bar3_bytes > vram_.size()) return fail();
    return ByteView(vram_.data() + *first, bar3_bytes);
  }

  // The BAR1 aperture from VM address 0 (9.4: BAR1 is the low part of the BAR VM): as far as its pages translate to consecutive VRAM
  // from the first one, in 64 KiB steps (the display maps its scanout with 64 KiB pages). Empty when VM address 0 is not mapped. A real
  // aperture shows whatever each PTE says; the run is what the display's scanout mapping promises.
  ByteView bar1() override {
    if (refuse_bar1) return ByteView();
    const uint64_t block = (bar0_.peek(0x1704) & 0x3fffffff) << 12;
    const std::optional<uint64_t> first = translate(block, 0);
    if (!first || *first < stolen_base || *first - stolen_base >= vram_.size()) return ByteView();
    const uint64_t start = *first - stolen_base;
    uint64_t bytes = 0;
    while (bytes < bar1_limit && start + bytes < vram_.size()) {
      const std::optional<uint64_t> physical = translate(block, bytes);
      if (!physical || *physical - stolen_base != start + bytes) break;
      bytes += 0x10000;
    }
    if (start + bytes > vram_.size()) bytes = vram_.size() - start;
    return ByteView(vram_.data() + start, bytes);
  }
  uint64_t bar1_limit = 256ull << 20;
  bool refuse_bar1 = false;

  // The MMU's translation of `va` in the address space whose page directory is in the instance block at `block` (9.2).
  std::optional<uint64_t> translate(uint64_t block, uint64_t va) const {
    const uint64_t pd = block + (g80_ ? 0x1400 : 0x200);
    const uint64_t pde = read64(pd + (va >> 29) * 8);
    const uint32_t kind = pde & 3;
    if (kind == 0 || ((pde >> 2) & 3) != 0) return std::nullopt;   // no table, or a table outside VRAM
    const uint64_t table = pde & 0x000000fffffff000ull;
    const uint32_t shift = kind == 1 ? 16 : (kind == 2 ? 14 : 12);
    uint64_t entries = 1ull << (29 - shift);
    if (kind == 3) entries >>= std::vector<uint32_t>{0, 2, 3, 4}[(pde >> 5) & 3];
    const uint64_t index = (va & ((1ull << 29) - 1)) >> shift;
    if (index >= entries) return std::nullopt;
    const uint64_t pte = read64(table + index * 8);
    if ((pte & 1) == 0) return std::nullopt;
    const uint64_t run = 1ull << ((pte >> 7) & 7);
    // The address comes from the first PTE of the run; the position inside the run is added (9.2).
    const uint64_t head = read64(table + (index & ~(run - 1)) * 8);
    if ((head & 1) == 0 || ((head >> 7) & 7) != ((pte >> 7) & 7)) return std::nullopt;
    const uint64_t page = head & 0x000000fffffff000ull & ~((1ull << shift) - 1);
    const uint64_t base = page + ((index & (run - 1)) << shift);
    return base + (va & ((1ull << shift) - 1));
  }
  // The raw PTE that maps `va` (0 when there is none).
  uint64_t pte(uint64_t block, uint64_t va) const {
    const uint64_t pde = read64(block + (g80_ ? 0x1400 : 0x200) + (va >> 29) * 8);
    if ((pde & 3) == 0) return 0;
    const uint32_t shift = (pde & 3) == 1 ? 16 : ((pde & 3) == 2 ? 14 : 12);
    return read64((pde & 0x000000fffffff000ull) + ((va & ((1ull << 29) - 1)) >> shift) * 8);
  }

  uint32_t read32(uint64_t address) const {
    if (address + 4 > vram_.size()) return 0xffffffffu;
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t{vram_[address + i]} << (8 * i);
    return v;
  }
  uint64_t read64(uint64_t address) const { return read32(address) | (uint64_t{read32(address + 4)} << 32); }
  void write32(uint64_t address, uint32_t value) {
    for (int i = 0; i < 4; ++i) vram_[address + i] = static_cast<uint8_t>(value >> (8 * i));
  }
  uint8_t* data() { return vram_.data(); }
  uint64_t size() const { return vram_.size(); }

 private:
  ByteView fail() {
    ++violations;
    return ByteView();
  }
  drivertest::RegisterModel& bar0_;
  std::vector<uint8_t> vram_;
  bool g80_;
};

}  // namespace nv50test
