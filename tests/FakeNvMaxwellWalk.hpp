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

// The GPU's page-table walk for the Maxwell / Pascal board models (FakeNvMaxwellHost, the ACR falcons of FakeNvMaxwellBoard), written from
// docs/Hardware/Nvidia/MaxwellPascal.md 9.1 and 9.2, not from the unit's code: version 1 on Maxwell (the PDE covers 64 or 128 MiB by the
// big page of the space: global through MMU_CTRL 0x100c80 bit 0, per space with bits 12:11 set and bit 11 of the PDB word), version 2 on
// Pascal (PDB word bit 10 required; PD3, PD2, PD1, then PD0 with a 2 MiB page, a 64 KiB big-page or a small-page table). A valid
// big-page PTE decides, the small-page table otherwise. A read-only page refuses a write. Where the memory lies is the
// caller's (`memory`: VRAM or system memory); resolve() gives the physical address alone.
#pragma once
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <functional>
#include <string>
#include "RegisterModel.hpp"

namespace nvmtest {

class FakeNvMaxwellWalker {
 public:
  // Host memory for [address, address + bytes) in VRAM (`vram`) or system memory; null where nothing is modelled.
  using Memory = std::function<uint8_t*(bool vram, uint64_t address, uint64_t bytes)>;

  FakeNvMaxwellWalker(drivertest::RegisterModel& bar0, bool pascal, Memory memory, std::function<void(const std::string&)> violation = {})
      : bar0_(bar0), pascal_(pascal), memory_(std::move(memory)), violation_(std::move(violation)) {}

  static uint32_t rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
  static uint64_t rd64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }

  // Where a virtual address lands: VRAM or system memory, the physical address, whether the page is read-only.
  struct Physical {
    bool vram = false;
    uint64_t address = 0;
    bool read_only = false;
  };

  // A PDB word (the instance block's +0x200 / +0x204): aperture 0 VRAM, 2 / 3 system memory (9.1). False where nothing is mapped. A
  // valid big-page PTE decides; an invalid one (whatever its "use the small table" bit says) leaves it to the small-page table (9.2).
  bool resolve(uint64_t pdb_word, uint64_t va, Physical* out) const {
    const uint32_t pdb_aperture = pdb_word & 3;
    const uint64_t pdb = pdb_word & ~uint64_t{0xfff};
    if (pascal_) {
      if (((pdb_word >> 10) & 1) == 0) {
        if (violation_) violation_("Pascal PDB without the version-2 bit");
        return false;
      }
      uint64_t table_address = pdb;
      uint32_t aperture = pdb_aperture;
      const uint32_t shifts[3] = {47, 38, 29};
      const uint32_t masks[3] = {3, 0x1ff, 0x1ff};
      for (uint32_t level = 0; level < 3; ++level) {
        const uint64_t at = table_address + 8 * ((va >> shifts[level]) & masks[level]);
        uint8_t* e = level == 0 ? target(aperture, at, 8) : table(aperture, at, 8);
        if (!e) return false;
        const uint64_t pde = rd64(e);
        aperture = (pde >> 1) & 3;
        if (aperture == 0 || (pde & 1)) return false;
        table_address = (pde & 0x003ffffffffffff0ull) << 4;
      }
      uint8_t* e = table(aperture, table_address + 16 * ((va >> 21) & 0xff), 16);
      if (!e) return false;
      const uint64_t lo = rd64(e), hi = rd64(e + 8);
      if (lo & 1) {   // a 2 MiB page
        return pte_v2(lo, (((lo >> 8) & ((1ull << 46) - 1)) << 12) + (va & 0x1fffff), out);
      }
      if (((lo >> 1) & 3) != 0) {   // the big-page table (bytes 0..7: aperture 2:1, address 53:4 >> 8), 64 KiB pages
        uint8_t* t = table((lo >> 1) & 3, (((lo >> 4) & ((1ull << 50) - 1)) << 8) + 8 * ((va >> 16) & 0x1f), 8);
        if (!t) return false;
        const uint64_t pte = rd64(t);
        if (pte & 1) return pte_v2(pte, (((pte >> 8) & ((1ull << 46) - 1)) << 12) + (va & 0xffff), out);
      }
      if (((hi >> 1) & 3) != 0) {   // the small-page table (bytes 8..15: aperture 66:65, address 117:72 >> 12)
        uint8_t* t = table((hi >> 1) & 3, (((hi >> 8) & ((1ull << 46) - 1)) << 12) + 8 * ((va >> 12) & 0x1ff), 8);
        if (!t) return false;
        const uint64_t pte = rd64(t);
        if (pte & 1) return pte_v2(pte, (((pte >> 8) & ((1ull << 46) - 1)) << 12) | (va & 0xfff), out);
      }
      return false;
    }
    // Version 1: the big page of the space (9.1) decides how much one PDE covers.
    const uint64_t mmu = bar0_.peek(0x100c80);
    bool big64 = (mmu & 1) != 0;
    if ((mmu & 0x1800) == 0x1800) big64 = ((pdb_word >> 11) & 1) != 0;
    const uint32_t pde_shift = big64 ? 26 : 27, big_shift = big64 ? 16 : 17;
    uint8_t* e = target(pdb_aperture, pdb + 8 * (va >> pde_shift), 8);
    if (!e) return false;
    const uint64_t pde = rd64(e);
    const uint32_t spt_aperture = (pde >> 32) & 3, bpt_aperture = pde & 3;
    if (bpt_aperture != 0) {
      const uint64_t bpt = ((pde >> 4) & 0x0fffffffull) << 12;
      const uint64_t index = (va >> big_shift) & ((1ull << (pde_shift - big_shift)) - 1);
      uint8_t* t = table(bpt_aperture, bpt + 8 * index, 8);
      if (!t) return false;
      const uint64_t pte = rd64(t);
      if (pte & 1) return pte_v1(pte, (((pte >> 4) & 0x0fffffffull) << 12) + (va & ((1ull << big_shift) - 1)), out);
    }
    if (spt_aperture != 0) {
      const uint64_t spt = (pde >> 36) << 12;
      const uint64_t index = (va >> 12) & ((1ull << (pde_shift - 12)) - 1);
      uint8_t* t = table(spt_aperture, spt + 8 * index, 8);
      if (!t) return false;
      const uint64_t pte = rd64(t);
      if (pte & 1) return pte_v1(pte, (((pte >> 4) & 0x0fffffffull) << 12) | (va & 0xfff), out);
    }
    return false;
  }

  // Host memory for [va, va + bytes) inside one 4 KiB page; null where nothing is mapped (or a write to a read-only page).
  uint8_t* translate(uint64_t pdb_word, uint64_t va, uint64_t bytes, bool write) const {
    if ((va & 0xfff) + bytes > 0x1000) return nullptr;
    Physical p;
    if (!resolve(pdb_word, va, &p) || (write && p.read_only)) return nullptr;
    return memory_(p.vram, p.address, bytes);
  }

  // Copies [va, va + bytes) out of the space, page by page; false where a page is not mapped.
  bool read(uint64_t pdb_word, uint64_t va, uint8_t* out, uint64_t bytes) const {
    while (bytes != 0) {
      const uint64_t chunk = std::min<uint64_t>(bytes, 0x1000 - (va & 0xfff));
      const uint8_t* p = translate(pdb_word, va, chunk, false);
      if (!p) return false;
      memcpy(out, p, chunk);
      out += chunk;
      va += chunk;
      bytes -= chunk;
    }
    return true;
  }

 private:
  // An address with a PDB / PTE aperture code (0 VRAM, 2 coherent, 3 non-coherent).
  uint8_t* target(uint32_t aperture, uint64_t address, uint64_t bytes) const {
    return aperture == 0 ? memory_(true, address, bytes) : aperture >= 2 ? memory_(false, address, bytes) : nullptr;
  }
  // A PDE's aperture (9.2): 0 none, 1 VRAM, 2 coherent, 3 non-coherent.
  uint8_t* table(uint32_t aperture, uint64_t address, uint64_t bytes) const {
    return aperture == 1 ? memory_(true, address, bytes) : aperture >= 2 ? memory_(false, address, bytes) : nullptr;
  }
  // PTE v2: aperture 2:1 (0 VRAM, 2 coherent, 3 non-coherent; 1 peer is not modelled), read-only bit 6.
  static bool pte_v2(uint64_t pte, uint64_t phys, Physical* out) {
    const uint32_t aperture = (pte >> 1) & 3;
    if (aperture == 1) return false;
    *out = Physical{aperture == 0, phys, ((pte >> 6) & 1) != 0};
    return true;
  }
  // PTE v1: aperture 34:33 (0 VRAM, 1 peer, 2 coherent, 3 non-coherent), read-only bit 2.
  static bool pte_v1(uint64_t pte, uint64_t phys, Physical* out) {
    const uint32_t aperture = (pte >> 33) & 3;
    if (aperture == 1) return false;
    *out = Physical{aperture == 0, phys, ((pte >> 2) & 1) != 0};
    return true;
  }

  drivertest::RegisterModel& bar0_;
  bool pascal_;
  Memory memory_;
  std::function<void(const std::string&)> violation_;
};

}  // namespace nvmtest
