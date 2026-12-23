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

// A model of Kepler VRAM as the CPU and the MMU see it (docs/Hardware/Nvidia/NVE0Kepler.md 4, 5.2, 6, 9.2, 9.4), written from the
// document and not from the unit's code: the VRAM bytes; the PRAMIN window that follows 0x001700; the BAR2 aperture, which the model
// resolves through the page tables in its own VRAM as the MMU would (BAR2 instance block from 0x001714, its page directory from 0x200 of
// the block); a BAR1 aperture; and a walker that translates any VM address of any page directory.
//
// Assumptions of this model:
//  - The BAR2 aperture is linear: bar2() checks that the first `bar2_bytes` of BAR2 translate to consecutive VRAM and returns an empty
//    view (and counts a violation) otherwise. A real aperture shows whatever the PTEs say; the unit promises a linear map.
//  - BAR1 is a separate buffer of `bar1_bytes` (the CPU's writes through it are what a test checks; where BAR1 points is checked with
//    translate() on BAR1's page directory). The host side of a test reads USERD from that buffer.
//  - 9.2's walk: the PDE index is va >> 27 (128 KiB big pages) or va >> 26 (64 KiB); the PDE's low word is the big-page table (aperture
//    bits 1:0, address >> 8 in bits 31:4), its high word the small-page table (aperture bits 33:32, address << 24 in bits 63:36). A valid
//    big-page PTE maps the big page; a big-page PTE of 0 (or no big-page table) lets the walk use the small-page table; a big-page PTE
//    reading 0x00000002 (VALID = 0, PRIVILEGED = 1) makes the range fault without looking at the small-page table. Only VRAM tables are
//    followed.
#pragma once
#include <stdint.h>
#include <optional>
#include <vector>
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerInstmem.hpp"

namespace nvktest {

struct KeplerPte {
  uint64_t physical = 0;   // the translated address
  uint64_t raw = 0;        // the PTE
  uint32_t page_shift = 0;
  uint32_t aperture = 0;   // bits 34:33
  uint32_t kind = 0;       // bits 43:36
  uint32_t comptag = 0;    // bits 60:44
  bool privileged = false, read_only = false, volatile_ = false;
};

class FakeNvKeplerVram final : public hardware::nv_kepler::INvKeplerVramWindows {
 public:
  FakeNvKeplerVram(drivertest::RegisterModel& bar0, uint64_t bytes, uint64_t bar1_bytes, uint32_t big_shift = 17)
      : bar0_(bar0), vram_(bytes, 0xa5), bar1_(bar1_bytes, 0), big_shift_(big_shift) {}

  uint64_t bar2_bytes = 0;     // how much of BAR2 bar2() must resolve (the heap the unit maps)
  bool refuse_pramin = false;
  bool refuse_bar1 = false;
  bool refuse_bar2 = false;
  int violations = 0;

  ByteView pramin() override {
    if (refuse_pramin) return ByteView();
    const uint64_t base = (bar0_.peek(0x001700) & 0xffffff) << 16;
    if (base >= vram_.size()) return ByteView();
    const uint64_t bytes = vram_.size() - base < 0x100000 ? vram_.size() - base : 0x100000;
    return ByteView(vram_.data() + base, bytes);
  }

  ByteView bar2() override {
    if (refuse_bar2) return ByteView();
    const uint32_t binding = static_cast<uint32_t>(bar0_.peek(0x001714));
    if ((binding & 0x80000000u) == 0) return fail();
    const uint64_t pd = directory_of_block((uint64_t{binding} & 0x0fffffff) << 12);
    std::optional<uint64_t> first;
    for (uint64_t offset = 0; offset < bar2_bytes; offset += 0x1000) {
      const std::optional<KeplerPte> pte = translate(pd, offset);
      if (!pte || pte->aperture != 0) return fail();
      if (!first) first = pte->physical;
      if (pte->physical != *first + offset) return fail();
    }
    if (!first || *first + bar2_bytes > vram_.size()) return fail();
    return ByteView(vram_.data() + *first, bar2_bytes);
  }

  ByteView bar1() override { return refuse_bar1 ? ByteView() : ByteView(bar1_.data(), bar1_.size()); }

  // 9.4: the page directory named at 0x200/0x204 of an instance block (VRAM aperture only; 0 otherwise).
  uint64_t directory_of_block(uint64_t block) const {
    const uint32_t lo = read32(block + 0x200);
    if ((lo & 3) != 0) return 0;
    return (uint64_t{lo} & ~uint64_t{0xfff}) | (uint64_t{read32(block + 0x204)} << 32);
  }
  uint64_t limit_of_block(uint64_t block) const { return read32(block + 0x208) | (uint64_t{read32(block + 0x20c)} << 32); }

  // The MMU's translation of `va` in the space whose page directory is at `pd` (9.2).
  std::optional<KeplerPte> translate(uint64_t pd, uint64_t va) const {
    if (pd == 0 || va >= (uint64_t{1} << 40)) return std::nullopt;
    const uint32_t pde_shift = big_shift_ + 10;
    const uint64_t pde = read64(pd + (va >> pde_shift) * 8);
    const uint32_t big_ap = pde & 3, small_ap = (pde >> 32) & 3;
    const uint64_t big_table = (pde & 0xfffffff0ull) << 8;
    const uint64_t small_table = ((pde >> 32) & 0xfffffff0ull) << 8;
    const uint64_t inside = va & ((uint64_t{1} << pde_shift) - 1);
    if (big_ap == 1) {
      const uint64_t big = read64(big_table + (inside >> big_shift_) * 8);
      if (big & 1) return decode(big, big_shift_, va);
      if ((big & 0xffffffffull) == 2) return std::nullopt;   // "ignore the small-page entries": the range faults
      if (big != 0) return std::nullopt;
    } else if (big_ap != 0) {
      return std::nullopt;
    }
    if (small_ap != 1) return std::nullopt;
    const uint64_t small = read64(small_table + (inside >> 12) * 8);
    if ((small & 1) == 0) return std::nullopt;
    return decode(small, 12, va);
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
  uint32_t bar1_read32(uint64_t offset) const {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t{bar1_[offset + i]} << (8 * i);
    return v;
  }
  void bar1_write32(uint64_t offset, uint32_t value) {
    for (int i = 0; i < 4; ++i) bar1_[offset + i] = static_cast<uint8_t>(value >> (8 * i));
  }
  uint8_t* data() { return vram_.data(); }
  uint64_t size() const { return vram_.size(); }

 private:
  static std::optional<KeplerPte> decode(uint64_t raw, uint32_t shift, uint64_t va) {
    KeplerPte p;
    p.raw = raw;
    p.page_shift = shift;
    p.privileged = (raw >> 1) & 1;
    p.read_only = (raw >> 2) & 1;
    p.volatile_ = (raw >> 32) & 1;
    p.aperture = (raw >> 33) & 3;
    p.kind = (raw >> 36) & 0xff;
    p.comptag = (raw >> 44) & 0x1ffff;
    const uint64_t page = (raw & 0xfffffff0ull) << 8;
    p.physical = (page & ~((uint64_t{1} << shift) - 1)) + (va & ((uint64_t{1} << shift) - 1));
    return p;
  }
  ByteView fail() {
    ++violations;
    return ByteView();
  }
  drivertest::RegisterModel& bar0_;
  std::vector<uint8_t> vram_;
  std::vector<uint8_t> bar1_;
  uint32_t big_shift_;
};

}  // namespace nvktest
