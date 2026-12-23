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

// The address-space walker against docs/Hardware/Nvidia/MemoryAndFifo.md 9.4-9.6 and 7.5: every format's tables are walked from the root
// in GPU memory (the NV50 page directory from the instance block) by an independent walker written here from the document, as the MMU
// would walk them; hand-computed entries; page-size choice and the aperture rules; overlaps and cut pages refused with nothing changed;
// the GK104+ LPT markers; GM200/VER2/VER3 sparse regions at every level; 2 MiB pages; the NV50 contiguous-block field, PDE copies into
// joined instance blocks, per-PDE page sizes and shrunken tables; the NV50 BAR spaces with BAR2's tables up front; MCP7x stolen memory;
// running out of table memory and of host memory at every step; and a random map/unmap run against a model.
#include <map>
#include <random>
#include <vector>
#include "FakeNvMemFifoCheck.hpp"
#include "FakeNvMemFifoMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBar.hpp"

using namespace hardware::nv_memfifo;
using nvmftest::FakeGpuMemory;
using nvmftest::HostAllocator;
using A = NvMemFifoAperture;
using R = NvMemFifoMapResult;

namespace {

constexpr uint64_t KiB = 1024, MiB = 1024 * KiB, GiB = 1024 * MiB;
constexpr uint64_t kVramBase = 0x10000000;   // where the fake places the tables in "VRAM"

// What the MMU finds for an address.
struct Walk {
  bool mapped = false;
  bool sparse = false;
  uint64_t physical = 0;
  uint8_t shift = 0;
  A aperture = A::Vram;
};

uint64_t load(const FakeGpuMemory& m, uint64_t address) { return m.read64(address); }

// Leaf lookup shared by the dual formats: the big-page entry first; invalid or "use the small table" falls through to the small table.
Walk leaf_walk(const NvMemFifoChip& chip, const FakeGpuMemory& m, const NvMemFifoDualPde& d, uint64_t va, uint8_t big_shift, uint32_t big_bits,
               uint32_t small_bits) {
  Walk w;
  if (d.big.present) {
    const NvMemFifoPte p = nvmf_decode_pte(chip, load(m, d.big.address + 8 * ((va >> big_shift) & ((1u << big_bits) - 1))));
    if (p.valid) {
      w.mapped = true;
      w.physical = p.address + (va & ((uint64_t{1} << big_shift) - 1));
      w.shift = big_shift;
      w.aperture = p.aperture;
      return w;
    }
    if (p.sparse) w.sparse = true;
    if (!p.use_small_table && !d.small.present) return w;
  }
  if (d.small.present) {
    const NvMemFifoPte p = nvmf_decode_pte(chip, load(m, d.small.address + 8 * ((va >> 12) & ((1u << small_bits) - 1))));
    w.sparse = p.sparse;
    if (p.valid) {
      w.mapped = true;
      w.sparse = false;
      w.physical = p.address + (va & 0xfff);
      w.shift = 12;
      w.aperture = p.aperture;
    }
    return w;
  }
  w.sparse = w.sparse || d.sparse;
  return w;
}

NvMemFifoDualPde dual_at(const NvMemFifoChip& chip, const FakeGpuMemory& m, uint64_t address, bool wide) {
  NvMemFifoEntry128 e;
  e.lo = load(m, address);
  e.hi = wide ? load(m, address + 8) : 0;
  return nvmf_decode_dual_pde(chip, e);
}

Walk walk(const NvMemFifoChip& chip, const FakeGpuMemory& m, uint64_t root, uint32_t big_bytes, uint64_t va) {
  Walk w;
  switch (chip.mmu) {
    case NvMemFifoMmuFormat::Gf100: {
      const uint8_t pd_shift = big_bytes == 128 * KiB ? 27 : 26;
      const uint8_t big_shift = big_bytes == 128 * KiB ? 17 : 16;
      const uint32_t small_bits = big_bytes == 128 * KiB ? 15 : 14;
      const NvMemFifoDualPde d = dual_at(chip, m, root + 8 * ((va >> pd_shift) & ((1u << (40 - pd_shift)) - 1)), false);
      return leaf_walk(chip, m, d, va, big_shift, 10, small_bits);
    }
    case NvMemFifoMmuFormat::Ver2:
    case NvMemFifoMmuFormat::Ver3: {
      const bool v3 = chip.mmu == NvMemFifoMmuFormat::Ver3;
      const uint8_t shifts[5] = {56, 47, 38, 29, 21};
      const uint8_t bits[5] = {1, 9, 9, 9, 8};
      uint64_t table = root;
      for (uint32_t l = v3 ? 0 : 1; l < 4; ++l) {
        const uint32_t b = (!v3 && l == 1) ? 2 : bits[l];
        const NvMemFifoPde p = nvmf_decode_pde(chip, load(m, table + 8 * ((va >> shifts[l]) & ((1u << b) - 1))));
        if (p.sparse) {
          w.sparse = true;
          return w;
        }
        if (!p.table.present) return w;
        table = p.table.address;
      }
      const NvMemFifoDualPde d = dual_at(chip, m, table + 16 * ((va >> 21) & 0xff), true);
      if (d.is_pte) {
        if (d.pte.valid) {
          w.mapped = true;
          w.physical = d.pte.address + (va & (2 * MiB - 1));
          w.shift = 21;
          w.aperture = d.pte.aperture;
        }
        return w;
      }
      return leaf_walk(chip, m, d, va, 16, 5, 9);
    }
    default: break;
  }
  return w;
}

// NV50 (9.5.1, 9.4): the PDE from the instance block's page directory.
Walk walk_nv50(const NvMemFifoChip& chip, const FakeGpuMemory& m, const std::vector<uint8_t>& block, uint64_t va) {
  Walk w;
  uint64_t pde = 0;
  memcpy(&pde, block.data() + chip.nv50_pd_offset + 8 * (va >> 29), 8);
  const NvMemFifoPde d = nvmf_decode_pde(chip, pde);
  if (!d.table.present) return w;
  const uint8_t shift = d.nv50_page == NvMemFifoNv50PageSize::Large64K ? 16 : (d.nv50_page == NvMemFifoNv50PageSize::Medium16K ? 14 : 12);
  const uint64_t index = (va & (512 * MiB - 1)) >> shift;
  const NvMemFifoPte p = nvmf_decode_pte(chip, load(m, d.table.address + 8 * index));
  if (p.valid) {
    w.mapped = true;
    w.physical = p.address + (va & ((uint64_t{1} << shift) - 1));
    w.shift = shift;
    w.aperture = p.aperture;
  }
  return w;
}

struct Fixture {
  explicit Fixture(uint16_t chipset, A tables = A::Vram) : chip(nvmftest::chip(chipset)), memory(kVramBase, 64 * MiB, tables), space(host, memory) {}
  bool init(uint64_t start, uint64_t bytes, uint32_t big = 0, uint64_t stolen = 0) {
    NvMemFifoSpaceConfig c;
    c.start = start;
    c.bytes = bytes;
    c.big_page_bytes = big;
    c.stolen_base = stolen;
    return space.initialize(chip, c);
  }
  Walk at(uint64_t va) const { return walk(chip, memory, space.pdb().has_value() ? space.pdb().value().address : 0, space.big_page_bytes(), va); }
  R map(uint64_t va, uint64_t bytes, uint64_t physical, A aperture = A::Vram, uint8_t shift = 0, uint8_t kind = 0) {
    NvMemFifoMapRequest r;
    r.va = va;
    r.bytes = bytes;
    r.physical = physical;
    r.aperture = aperture;
    r.page_shift = shift;
    r.kind = kind;
    return space.map(r);
  }
  NvMemFifoChip chip;
  HostAllocator host;
  FakeGpuMemory memory;
  NvMemFifoAddressSpace space;
};

void gf100_basics() {
  Fixture f(0xc0);
  CHECK(f.space.pdb().has_value() == false);
  CHECK(f.map(0, 4096, 0) == R::NotReady);
  CHECK(!f.init(0x800, 1 * GiB));                 // not page aligned
  CHECK(!f.init(0, 0));
  CHECK(!f.init(0, 2048 * GiB));                  // past the 40-bit space
  CHECK(!f.init(0, 1 * GiB, 32 * KiB));           // no such big page size
  CHECK(f.init(0x1000, 4 * GiB));
  CHECK(!f.init(0x1000, 4 * GiB));                // once
  CHECK(f.space.big_page_bytes() == 128 * KiB);   // GF100 default (0x100c80 bit 0 global)
  CHECK(f.space.table_count() == 1);
  const NvMemFifoPdb pdb = f.space.pdb().value();
  CHECK(pdb.address == kVramBase && pdb.aperture == A::Vram && !pdb.volatile_ && !pdb.big_page_64k && pdb.limit == 0x1000 + 4 * GiB - 1);
  // The root is filled: 8192 empty dual PDEs, no garbage left.
  for (uint64_t i = 0; i < 8192; ++i) CHECK(f.memory.read64(kVramBase + 8 * i) == 0);
  CHECK(f.memory.flushes == 1);

  // A 4 KiB VRAM page, hand-computed (9.5.2): valid | address >> 12 << 4.
  CHECK(f.map(0x200000, 4096, 0x12345000) == R::Done);
  CHECK(f.space.entry(0x200000, 12).value() == 0x123451);
  CHECK(f.memory.flushes == 2);
  const uint64_t pde = f.space.directory_entry(0x200000, 0).value();
  CHECK((pde & 3) == 0);                                    // no big table
  CHECK(((pde >> 32) & 3) == 1);                            // APERTURE_SMALL VRAM
  const uint64_t spt = (pde >> 36) << 12;
  CHECK(f.memory.read64(spt + 8 * (0x200000 >> 12)) == 0x123451);
  Walk w = f.at(0x200abc);
  CHECK(w.mapped && w.physical == 0x12345abc && w.shift == 12);
  const Optional<NvMemFifoTranslation> t = f.space.translate(0x200abc);
  CHECK(t.has_value() && t.value().physical == 0x12345abc && t.value().page_shift == 12 && t.value().pte.address == 0x12345000);
  CHECK(!f.space.translate(0x201000).has_value());
  CHECK(!f.space.translate(0).has_value());                 // below the space

  // Range checks.
  CHECK(f.map(0, 4096, 0) == R::BadRange);                  // below the start
  CHECK(f.map(0x1000 + 4 * GiB, 4096, 0) == R::BadRange);
  CHECK(f.map(0x1000 + 4 * GiB - 4096, 8192, 0) == R::BadRange);
  CHECK(f.map(0x200800, 4096, 0, A::Vram, 12) == R::BadRange);
  CHECK(f.map(0x300000, 4096, 0x800, A::Vram, 12) == R::BadArgument);
  CHECK(f.map(0x300000, 4096, 0, A::Vram, 13) == R::BadArgument);
  CHECK(f.map(0x300000, 4096, 0, A::Vram, 21) == R::Unsupported);   // no 2 MiB pages before VER2
  CHECK(f.map(0x300000, 4096, uint64_t{1} << 40) == R::BadArgument); // VRAM address beyond the PTE's field
  CHECK(f.map(0x300000, 4096, 0, A::Vram, 12, 0x06) == R::BadArgument);   // invalid kind (Tables section 1: 0x06 is not a GF100 kind)
  CHECK(f.map(0x200000, 4096, 0) == R::AlreadyMapped);

  // Automatic page size: 128 KiB VRAM pages where everything is aligned; system memory gets 4 KiB pages on a discrete GPU.
  CHECK(f.map(0x400000, 256 * KiB, 0x20000000) == R::Done);
  w = f.at(0x420010);
  CHECK(w.mapped && w.shift == 17 && w.physical == 0x20020010);
  CHECK(f.map(0x800000, 256 * KiB, 0x40000000, A::SystemCoherent) == R::Done);
  w = f.at(0x830000);
  CHECK(w.mapped && w.shift == 12 && w.aperture == A::SystemCoherent && w.physical == 0x40030000);
  CHECK(f.map(0xc00000, 128 * KiB, 0x40000000, A::SystemCoherent, 17) == R::BadArgument);
  CHECK(f.map(0xc00000, 128 * KiB, 0x20001000) == R::Done);         // misaligned physical: 4 KiB pages
  CHECK(f.at(0xc00000).shift == 12);

  // Overlaps in both directions change nothing.
  const uint32_t tables = f.space.table_count();
  const uint64_t big_entry = f.space.entry(0x400000, 17).value();
  CHECK(f.map(0x400000 + 0x3000, 4096, 0) == R::AlreadyMapped);
  CHECK(f.map(0x200000 - 0x0, 128 * KiB, 0x60000000, A::Vram, 17) == R::AlreadyMapped);
  CHECK(f.space.table_count() == tables && f.space.entry(0x400000, 17).value() == big_entry);

  // Unmapping may not cut a big page.
  CHECK(f.space.unmap(0x400000 + 0x1000, 0x1000) == R::BadRange);
  CHECK(f.space.unmap(0x400000, 64 * KiB) == R::BadRange);
  CHECK(f.space.unmap(0x400000 - 0x1000, 0x2000) == R::BadRange);
  CHECK(f.at(0x400000).mapped);
  CHECK(f.space.unmap(0x400000, 256 * KiB) == R::Done);
  CHECK(!f.at(0x400000).mapped && !f.at(0x420000).mapped);
  CHECK(f.space.entry(0x400000, 17).value() == 0);
  CHECK(f.space.unmap(0x400000, 256 * KiB) == R::Done);              // nothing there: passed over
  CHECK(f.space.unmap(0, 4096) == R::BadRange);
  CHECK(f.space.unmap(0x400000, 0) == R::BadRange);
  // The 4 KiB system pages, one by one and as a range.
  CHECK(f.space.unmap(0x800000, 4096) == R::Done);
  CHECK(!f.at(0x800000).mapped && f.at(0x801000).mapped);
  CHECK(f.space.unmap(0x800000, 256 * KiB) == R::Done);
  CHECK(!f.at(0x801000).mapped);

  f.space.shutdown();
  CHECK(f.memory.live() == 0 && f.memory.bad_frees == 0 && f.host.live == 0);
  CHECK(!f.space.ready() && f.space.map(NvMemFifoMapRequest{}) == R::NotReady);
}

void gf100_attributes() {
  // System memory: aperture 2 (coherent) with VOL, privileged, read-only; GF100 VRAM compression with 128 KiB pages.
  Fixture f(0xc0);
  CHECK(f.init(0, 1 * GiB));
  NvMemFifoMapRequest r;
  r.va = 0x10000;
  r.bytes = 4096;
  r.aperture = A::SystemCoherent;
  r.physical = 0x87654000;
  r.attributes.volatile_ = true;
  r.attributes.privileged = true;
  r.attributes.read_only = true;
  CHECK(f.space.map(r) == R::Done);
  CHECK(f.space.entry(0x10000, 12).value() == (1 | 2 | 4 | (uint64_t{0x87654} << 4) | (uint64_t{1} << 32) | (uint64_t{2} << 33)));
  r.attributes.atomic_disable = true;   // a VER2 field: GF100 PTEs cannot hold it
  r.va = 0x20000;
  CHECK(f.space.map(r) == R::BadArgument);
  CHECK(!f.at(0x20000).mapped);

  // GF100 kind 0xdb is compressed with fallback 0x11 (Tables section 1)? Use the generated table: find a compressed kind.
  uint8_t compressed = 0, plain = 0;
  for (uint32_t k = 1; k < 255; ++k) {
    if (nvmf_kind_compressed(f.chip, static_cast<uint8_t>(k))) {
      compressed = static_cast<uint8_t>(k);
      NvMemFifoKindChoice c;
      CHECK(nvmf_choose_kind(f.chip, compressed, A::Vram, 12, false, 0, &c) == NvMemFifoKindStatus::Ok);
      plain = c.kind;
      break;
    }
  }
  CHECK(compressed != 0 && plain != compressed);
  NvMemFifoMapRequest c;
  c.va = 0x4000000;
  c.bytes = 256 * KiB;
  c.physical = 0x1000000;
  c.kind = compressed;
  c.tags = true;
  c.comptag_first = 40;
  CHECK(f.space.map(c) == R::Done);
  NvMemFifoPte p = nvmf_decode_pte(f.chip, f.space.entry(0x4000000, 17).value());
  CHECK(p.kind == compressed && p.comptag == 40);
  p = nvmf_decode_pte(f.chip, f.space.entry(0x4020000, 17).value());
  CHECK(p.kind == compressed && p.comptag == 41);
  // Without tags, or with 4 KiB pages, the uncompressed kind.
  c.va = 0x8000000;
  c.tags = false;
  CHECK(f.space.map(c) == R::Done);
  p = nvmf_decode_pte(f.chip, f.space.entry(0x8000000, 17).value());
  CHECK(p.kind == plain && p.comptag == 0);
  c.va = 0xc000000;
  c.tags = true;
  c.page_shift = 12;
  CHECK(f.space.map(c) == R::Done);
  p = nvmf_decode_pte(f.chip, f.space.entry(0xc001000, 12).value());
  CHECK(p.kind == plain && p.comptag == 0);
  // A tag line beyond the 17-bit field.
  c.va = 0x10000000;
  c.page_shift = 0;
  c.comptag_first = 0x1ffff;
  CHECK(f.space.map(c) == R::BadArgument);
  CHECK(!f.at(0x10000000).mapped);

  // A page list: scattered system pages.
  const uint64_t pages[3] = {0x5000, 0x9000, 0x2000};
  NvMemFifoMapRequest l;
  l.va = 0x20000000;
  l.bytes = 3 * 4096;
  l.aperture = A::SystemNonCoherent;
  l.pages = ArrayView<const uint64_t>(pages, 3);
  CHECK(f.space.map(l) == R::BadArgument);   // a page list needs its page size
  l.page_shift = 12;
  CHECK(f.space.map(l) == R::Done);
  CHECK(f.at(0x20000010).physical == 0x5010 && f.at(0x20001010).physical == 0x9010 && f.at(0x20002010).physical == 0x2010);
  l.va = 0x30000000;
  l.bytes = 4 * 4096;
  CHECK(f.space.map(l) == R::BadArgument);   // short list
  const uint64_t bad[2] = {0x5000, 0x9800};
  l.pages = ArrayView<const uint64_t>(bad, 2);
  l.bytes = 2 * 4096;
  CHECK(f.space.map(l) == R::BadArgument);   // a misaligned page: nothing mapped
  CHECK(!f.at(0x30000000).mapped);
}

void lpt_markers() {
  // GK104+ (9.5.2): big-page entries above small pages hold 0x2.
  Fixture f(0xe4);
  CHECK(f.init(0, 1 * GiB));
  CHECK(f.space.big_page_bytes() == 128 * KiB);
  CHECK(f.map(0x100000, 4096, 0x1000) == R::Done);                    // no big table yet: nothing to mark
  CHECK(!f.space.entry(0x100000, 17).has_value());
  CHECK(f.map(0x140000, 128 * KiB, 0x200000) == R::Done);             // creates the LPT: its fill marks the 4 KiB page's slot
  CHECK(f.space.entry(0x100000, 17).value() == kNvmfGf100LptUseSmall);
  CHECK(f.space.entry(0x120000, 17).value() == 0);
  CHECK(f.at(0x100000).mapped && f.at(0x100000).physical == 0x1000);   // through the marker to the small table
  CHECK(f.at(0x140000).shift == 17);
  CHECK(f.map(0x121000, 4096, 0x3000) == R::Done);                     // a small page under an existing LPT
  CHECK(f.space.entry(0x120000, 17).value() == kNvmfGf100LptUseSmall);
  CHECK(f.space.unmap(0x121000, 4096) == R::Done);
  CHECK(f.space.entry(0x120000, 17).value() == 0);                     // the last small page went: the marker goes
  CHECK(f.map(0x102000, 4096, 0x5000) == R::Done);
  CHECK(f.space.unmap(0x100000, 4096) == R::Done);
  CHECK(f.space.entry(0x100000, 17).value() == kNvmfGf100LptUseSmall);  // one is left
  CHECK(f.space.unmap(0x102000, 4096) == R::Done);
  CHECK(f.space.entry(0x100000, 17).value() == 0);

  // GF100 (Fermi) has no marker.
  Fixture g(0xc0);
  CHECK(g.init(0, 1 * GiB));
  CHECK(g.map(0x100000, 4096, 0x1000) == R::Done);
  CHECK(g.map(0x140000, 128 * KiB, 0x200000) == R::Done);
  CHECK(g.space.entry(0x100000, 17).value() == 0);
  CHECK(g.at(0x100000).mapped);
}

void gm200_sparse() {
  Fixture f(0x120);
  CHECK(f.init(0, 64 * GiB));
  CHECK(f.space.big_page_bytes() == 64 * KiB);   // GM200 default (per instance, bit 11)
  CHECK(f.space.pdb().value().big_page_64k);
  CHECK(f.space.set_sparse(0x10000, 0x1000) == R::BadRange);   // not big-page aligned
  CHECK(f.space.set_sparse(64 * GiB, 64 * KiB) == R::BadRange);

  // Two whole 64 MiB PDEs and half of a third.
  const uint64_t s = 128 * MiB, n = 128 * MiB + 32 * MiB;
  CHECK(f.space.set_sparse(s, n) == R::Done);
  CHECK(f.space.sparse_count() == 1);
  CHECK(f.space.set_sparse(s + n - 64 * KiB, 128 * KiB) == R::AlreadyMapped);   // overlaps
  const uint64_t pde0 = f.space.directory_entry(s, 0).value();
  CHECK(pde0 == (uint64_t{1} << 35));                    // VOL_BIG with no table: the sparse PDE
  CHECK(f.space.directory_entry(s + 64 * MiB, 0).value() == (uint64_t{1} << 35));
  const uint64_t pde2 = f.space.directory_entry(s + 128 * MiB, 0).value();
  CHECK((pde2 & 3) == 1 && ((pde2 >> 32) & 3) == 0);    // partly sparse: a big-page table, no small one
  CHECK(f.space.entry(s + 128 * MiB, 16).value() == (uint64_t{1} << 32));             // sparse PTE
  CHECK(f.space.entry(s + 160 * MiB - 64 * KiB, 16).value() == (uint64_t{1} << 32));
  CHECK(f.space.entry(s + 160 * MiB, 16).value() == 0);                                // past the region
  CHECK(f.at(s + 5).sparse && f.at(s + 140 * MiB).sparse && !f.at(s + 170 * MiB).sparse && !f.at(0).sparse);

  // A 4 KiB page inside the sparse region: the PDE gets both tables, the small table's other entries are sparse and the big-page entry
  // above the page says "use the small table".
  CHECK(f.map(s + 0x1000, 4096, 0x7000) == R::Done);
  const uint64_t pde = f.space.directory_entry(s, 0).value();
  CHECK((pde & 3) == 1 && ((pde >> 32) & 3) == 1 && ((pde >> 35) & 1) == 0);
  CHECK(f.space.entry(s, 12).value() == (uint64_t{1} << 32));
  CHECK(f.space.entry(s + 0x2000, 12).value() == (uint64_t{1} << 32));
  CHECK(f.space.entry(s, 16).value() == kNvmfGf100LptUseSmall);
  CHECK(f.space.entry(s + 64 * KiB, 16).value() == (uint64_t{1} << 32));
  CHECK(f.at(s + 0x1008).mapped && f.at(s + 0x1008).physical == 0x7008);
  CHECK(f.at(s + 0x3000).sparse && !f.at(s + 0x3000).mapped);
  // A big page in the region, then unmapping both: entries return to sparse, not to invalid.
  CHECK(f.map(s + 64 * KiB, 64 * KiB, 0x100000) == R::Done);
  CHECK(f.at(s + 64 * KiB).shift == 16);
  CHECK(f.space.unmap(s, 128 * KiB) == R::Done);
  CHECK(f.space.entry(s + 0x1000, 12).value() == (uint64_t{1} << 32));
  CHECK(f.space.entry(s, 16).value() == (uint64_t{1} << 32));
  CHECK(f.space.entry(s + 64 * KiB, 16).value() == (uint64_t{1} << 32));
  CHECK(f.at(s + 0x1000).sparse && f.at(s + 64 * KiB).sparse);
  // Outside a sparse region a fresh small table is not sparse.
  CHECK(f.map(0x1000, 4096, 0x1000) == R::Done);
  CHECK(f.space.entry(0x2000, 12).value() == 0);

  // Clearing takes exactly a region and leaves every marker invalid; mappings stay.
  CHECK(f.map(s + 140 * MiB, 64 * KiB, 0x200000) == R::Done);
  CHECK(f.space.clear_sparse(s, 64 * MiB) == R::BadRange);
  const uint32_t tables = f.space.table_count();
  CHECK(f.space.clear_sparse(s, n) == R::Done);
  CHECK(f.space.table_count() == tables);       // the clearing walk allocates nothing
  CHECK(f.space.sparse_count() == 0);
  CHECK(f.space.directory_entry(s + 64 * MiB, 0).value() == 0);
  CHECK(f.space.entry(s, 16).value() == 0 && f.space.entry(s + 0x1000, 12).value() == 0);
  CHECK(f.space.entry(s + 128 * MiB, 16).value() == 0);
  CHECK(!f.at(s + 5).sparse && f.at(s + 140 * MiB).mapped);
  CHECK(f.space.clear_sparse(s, n) == R::BadRange);

  // Before GM200 there is no sparse encoding.
  Fixture k(0xe4);
  CHECK(k.init(0, 1 * GiB));
  CHECK(k.space.set_sparse(0, 128 * KiB) == R::Unsupported);
  CHECK(k.space.clear_sparse(0, 128 * KiB) == R::Unsupported);
}

void ver2() {
  Fixture f(0x130);
  CHECK(f.init(0, uint64_t{1} << 49));
  CHECK(f.space.levels().count == 5 && f.space.big_page_bytes() == 64 * KiB);
  CHECK(f.space.pdb().value().big_page_64k);
  // A 2 MiB VRAM page, chosen automatically and hand-computed (9.5.3): valid | address >> 12 << 8.
  CHECK(f.map(0x40000000, 2 * MiB, 0x40000000) == R::Done);
  CHECK(f.space.entry(0x40000000, 21).value() == (1 | (uint64_t{0x40000} << 8)));
  Walk w = f.at(0x40123456);
  CHECK(w.mapped && w.shift == 21 && w.physical == 0x40123456);
  CHECK(f.space.translate(0x40123456).value().page_shift == 21);
  CHECK(f.map(0x40001000, 4096, 0) == R::AlreadyMapped);
  CHECK(f.space.unmap(0x40000000, 1 * MiB) == R::BadRange);   // cuts the 2 MiB page
  // 4 KiB and 64 KiB pages next to it, then a 2 MiB page over a PD0 entry whose tables hold pages: refused.
  CHECK(f.map(0x40200000, 4096, 0x9000) == R::Done);
  CHECK(f.map(0x40210000, 64 * KiB, 0x50000) == R::Done);
  CHECK(f.at(0x40210004).shift == 16 && f.at(0x40210004).physical == 0x50004);
  CHECK(f.space.entry(0x40200000, 16).value() == 0x20);           // VER2 "use the small table" marker (bit 5)
  CHECK(f.map(0x40200000, 2 * MiB, 0x80000000, A::Vram, 21) == R::AlreadyMapped);
  // Unmap them, map 2 MiB over the now empty tables, unmap: the entry points at its tables again.
  CHECK(f.space.unmap(0x40200000, 2 * MiB) == R::Done);
  const uint64_t tables_lo = f.space.directory_entry(0x40200000, 3).value();
  CHECK(f.map(0x40200000, 2 * MiB, 0x80000000, A::Vram, 21) == R::Done);
  CHECK(f.at(0x40200000).shift == 21);
  CHECK(f.space.unmap(0x40200000, 2 * MiB) == R::Done);
  CHECK(f.space.directory_entry(0x40200000, 3).value() == tables_lo);
  CHECK(!f.at(0x40200000).mapped);
  CHECK(f.map(0x40200000, 4096, 0x9000) == R::Done);              // the kept tables work again
  CHECK(f.at(0x40200000).physical == 0x9000);
  // System memory: 4 KiB only on a discrete chip; VOL from the caller.
  CHECK(f.map(0x80000000, 2 * MiB, 0, A::SystemCoherent, 21) == R::BadArgument);
  CHECK(f.map(0x80000000, 2 * MiB, 0, A::SystemCoherent) == R::Done);
  CHECK(f.at(0x80100000).shift == 12 && f.at(0x80100000).aperture == A::SystemCoherent);
  // A system address above the 2^37 VRAM range but within the 46-bit system field.
  CHECK(f.map(0xa0000000, 4096, uint64_t{1} << 45, A::SystemNonCoherent) == R::Done);
  CHECK(f.at(0xa0000000).physical == uint64_t{1} << 45);
  CHECK(f.map(0xa0001000, 4096, uint64_t{1} << 37, A::Vram) == R::BadArgument);

  // Sparse at the upper levels: two whole PD1 entries (512 MiB each) get the sparse PDE (aperture 0, bit 3), and no PD0 below.
  CHECK(f.space.set_sparse(512 * GiB, 1 * GiB) == R::Done);
  CHECK(f.space.directory_entry(512 * GiB, 2).value() == 0x8);
  CHECK(f.space.directory_entry(512 * GiB + 512 * MiB, 2).value() == 0x8);
  CHECK(f.space.directory_entry(512 * GiB + 1 * GiB, 2).value() == 0);
  CHECK(!f.space.directory_entry(512 * GiB, 3).has_value());
  CHECK(f.at(512 * GiB + 12345).sparse);
  // Mapping inside builds PD0 and both leaf tables with sparse markers around the page.
  CHECK(f.map(512 * GiB + 0x1000, 4096, 0xb000) == R::Done);
  CHECK(f.at(512 * GiB + 0x1000).mapped && f.at(512 * GiB + 0x2000).sparse && f.at(512 * GiB + 2 * MiB).sparse);
  CHECK(f.space.directory_entry(512 * GiB + 2 * MiB, 3).value() == 0x8);   // the sparse dual PDE
  CHECK(f.space.entry(512 * GiB, 16).value() == 0x20);
  CHECK(f.space.entry(512 * GiB + 64 * KiB, 16).value() == 0x8);
  CHECK(f.space.entry(512 * GiB + 0x2000, 12).value() == 0x8);
  // A 2 MiB page in a sparse PD0 entry, unmapped again: back to the sparse dual PDE.
  CHECK(f.map(512 * GiB + 4 * MiB, 2 * MiB, 0x40000000) == R::Done);
  CHECK(f.space.unmap(512 * GiB + 4 * MiB, 2 * MiB) == R::Done);
  CHECK(f.space.directory_entry(512 * GiB + 4 * MiB, 3).value() == 0x8);
  CHECK(f.space.unmap(512 * GiB, 4096 * 2) == R::Done);
  CHECK(f.space.entry(512 * GiB + 0x1000, 12).value() == 0x8 && f.space.entry(512 * GiB, 16).value() == 0x8);
  CHECK(f.space.clear_sparse(512 * GiB, 1 * GiB) == R::Done);
  CHECK(f.space.directory_entry(512 * GiB + 512 * MiB, 2).value() == 0);
  CHECK(f.space.entry(512 * GiB + 0x1000, 12).value() == 0 && !f.at(512 * GiB + 3 * MiB).sparse);

  f.space.shutdown();
  CHECK(f.memory.live() == 0);
  CHECK(f.memory.bad_frees == 0);
  CHECK(f.host.live == 0);
}

void ver3() {
  Fixture f(0x180);
  CHECK(f.init(0, uint64_t{1} << 57));
  CHECK(f.space.levels().count == 6);
  NvMemFifoMapRequest r;
  r.va = uint64_t{1} << 56;   // the upper half of the 57-bit space
  r.bytes = 64 * KiB;
  r.physical = 0x30000;
  CHECK(f.space.map(r) == R::Done);
  Walk w = f.at((uint64_t{1} << 56) + 0x1234);
  CHECK(w.mapped && w.shift == 16 && w.physical == 0x31234);
  // VER3 PTE: valid, aperture 0, PCF 0x10 (ACD; nouveau's form), address >> 12 at bit 12 (Tables section 3).
  CHECK(f.space.entry(uint64_t{1} << 56, 16).value() == (1 | (uint64_t{0x10} << 3) | (uint64_t{0x30} << 12)));
  // PDEs of VRAM tables carry PCF 2 (nouveau, 9.5.4).
  const uint64_t pde = f.space.directory_entry(uint64_t{1} << 56, 0).value();
  CHECK((pde & 1) == 0 && ((pde >> 1) & 3) == 1 && ((pde >> 3) & 7) == 2);
  CHECK(f.space.set_sparse(0, 1 * GiB) == R::Done);
  CHECK(f.at(0x12345678).sparse && !f.at(0x12345678).mapped);
  CHECK(f.map(0x200000, 2 * MiB, 0x400000) == R::Done);
  CHECK(f.at(0x200100).shift == 21);
  CHECK(f.space.unmap(0x200000, 2 * MiB) == R::Done);
  CHECK(f.at(0x200100).sparse);
  CHECK(f.space.clear_sparse(0, 1 * GiB) == R::Done);
  CHECK(!f.at(0x200100).sparse);
  // VER3 PTEs have no compression tag field.
  r.va = 0x10000000;
  r.tags = true;
  r.kind = 0;
  CHECK(f.space.map(r) == R::Done);
}

void nv50() {
  Fixture f(0x50);
  CHECK(f.init(0, 1 * GiB));
  CHECK(!f.space.pdb().has_value());
  std::vector<uint8_t> block(0x10000, 0xee);
  CHECK(!f.space.join(ByteView(block.data(), 0x1000)));   // too small for the directory at 0x1400
  CHECK(nvmf_nv50_clear_page_directory(f.chip, ByteView(block.data(), block.size())));
  CHECK(f.space.join(ByteView(block.data(), block.size())));
  CHECK(!f.space.join(ByteView(block.data(), block.size())));   // once
  uint64_t pde = 0;
  memcpy(&pde, block.data() + 0x1400, 8);
  CHECK(pde == kNvmfNv50UnusedPde);
  CHECK(block[0x13ff] == 0xee);                                  // nothing before the directory touched

  // 1 MiB of 4 KiB pages: one PDE of a full 4 KiB table, the contiguous-block field 7 on every PTE (128-page aligned runs).
  CHECK(f.map(0, 1 * MiB, 0x100000, A::Vram, 12) == R::Done);
  memcpy(&pde, block.data() + 0x1400, 8);
  CHECK(pde == f.space.directory_entry(0, 0).value());
  CHECK((pde & 3) == 3 && ((pde >> 5) & 3) == 0);                 // 4 KiB pages, the full table (1 GiB space covers the PDE)
  const uint64_t pte = f.space.entry(0x5000, 12).value();
  CHECK(pte == (1 | (uint64_t{7} << 7) | 0x105000));
  Walk w = walk_nv50(f.chip, f.memory, block, 0x5123);
  CHECK(w.mapped && w.physical == 0x105123 && w.shift == 12);
  // Unmapping a page in the first block of 128 takes the field off that block's survivors; the second block keeps it.
  CHECK(f.space.unmap(0x5000, 4096) == R::Done);
  CHECK(f.space.entry(0x5000, 12).value() == 0);
  CHECK(f.space.entry(0x4000, 12).value() == (1 | 0x104000));
  CHECK(f.space.entry(0x7f000, 12).value() == (1 | 0x17f000));
  CHECK(f.space.entry(0x80000, 12).value() == (1 | (uint64_t{7} << 7) | 0x180000));
  // An odd run: 3 pages from page 1 → blocks of 1 and 2.
  CHECK(f.map(0x200000 + 0x1000, 0x3000, 0x900000, A::Vram, 12) == R::Done);
  CHECK(((f.space.entry(0x201000, 12).value() >> 7) & 7) == 0);
  CHECK(((f.space.entry(0x202000, 12).value() >> 7) & 7) == 1 && ((f.space.entry(0x203000, 12).value() >> 7) & 7) == 1);

  // One page size per PDE: 64 KiB pages in the same PDE conflict; in the next PDE they work. Host memory only with 4 KiB pages.
  CHECK(f.map(0x400000, 64 * KiB, 0x800000, A::Vram, 16) == R::PageSizeConflict);
  CHECK(f.map(512 * MiB, 64 * KiB, 0x800000, A::Vram, 16) == R::Done);
  memcpy(&pde, block.data() + 0x1400 + 8, 8);
  CHECK((pde & 3) == 1);
  CHECK(walk_nv50(f.chip, f.memory, block, 512 * MiB + 0x10).physical == 0x800010);
  CHECK(f.map(512 * MiB + 64 * KiB, 64 * KiB, 0x40000000, A::SystemCoherent, 16) == R::BadArgument);
  CHECK(f.map(512 * MiB + 64 * KiB, 4096, 0x40000000, A::SystemCoherent) == R::PageSizeConflict);
  CHECK(f.map(512 * MiB, 16 * KiB, 0, A::Vram, 14) == R::Unsupported);   // 16 KiB pages are GT215-class only
  // An emptied PDE may change its page size.
  CHECK(f.space.unmap(512 * MiB, 64 * KiB) == R::Done);
  CHECK(f.map(512 * MiB + 0x1000, 4096, 0x40000000, A::SystemCoherent) == R::Done);
  memcpy(&pde, block.data() + 0x1400 + 8, 8);
  CHECK((pde & 3) == 3);
  CHECK(walk_nv50(f.chip, f.memory, block, 512 * MiB + 0x1000).aperture == A::SystemCoherent);

  // A second block joined later gets the current directory; parting writes the unused PDE.
  std::vector<uint8_t> second(0x10000, 0);
  CHECK(f.space.join(ByteView(second.data(), second.size())));
  CHECK(memcmp(second.data() + 0x1400, block.data() + 0x1400, 16) == 0);
  CHECK(f.space.joined() == 2);
  CHECK(f.space.part(ByteView(second.data(), second.size())));
  memcpy(&pde, second.data() + 0x1400, 8);
  CHECK(pde == kNvmfNv50UnusedPde && f.space.joined() == 1);
  CHECK(!f.space.part(ByteView(second.data(), second.size())));
  CHECK(f.space.set_sparse(0, 64 * KiB) == R::Unsupported);

  // A space that ends inside its PDE gets a shrunken 4 KiB table (9.5.1: a sixteenth for 32 MiB).
  Fixture g(0x84);
  CHECK(g.init(0, 32 * MiB));
  std::vector<uint8_t> b2(0x10000, 0);
  CHECK(g.space.join(ByteView(b2.data(), b2.size())));
  const uint64_t before = g.memory.live();
  CHECK(g.map(0x10000, 4096, 0x1000) == R::Done);
  CHECK(g.memory.live() == before + 1);
  memcpy(&pde, b2.data() + 0x200, 8);                    // G84: the directory at 0x200
  CHECK((pde & 3) == 3 && ((pde >> 5) & 3) == 3);
  CHECK(walk_nv50(g.chip, g.memory, b2, 0x10000).physical == 0x1000);

  // GT215 class: 16 KiB pages.
  Fixture h(0xa3);
  CHECK(h.init(0, 1 * GiB));
  std::vector<uint8_t> b3(0x10000, 0);
  CHECK(h.space.join(ByteView(b3.data(), b3.size())));
  CHECK(h.map(0x100000, 32 * KiB, 0x200000, A::Vram, 14) == R::Done);
  memcpy(&pde, b3.data() + 0x200, 8);
  CHECK((pde & 3) == 2);
  Walk w3 = walk_nv50(h.chip, h.memory, b3, 0x104010);
  CHECK(w3.shift == 14 && w3.physical == 0x204010);
}

void mcp_stolen() {
  // MCP77: "VRAM" is stolen memory, mapped with aperture 3 and the stolen base added (9.5.1); 64 KiB pages may not be compressed.
  Fixture f(0xaa);
  CHECK(f.init(0, 1 * GiB, 0, 0x70000000));
  CHECK(f.map(0x10000, 64 * KiB, 0x20000) == R::Done);
  const NvMemFifoPte p = nvmf_decode_pte(f.chip, f.space.entry(0x10000, 16).value());
  CHECK(p.aperture == A::SystemNonCoherent && p.address == 0x70020000);
  NvMemFifoMapRequest r;
  r.va = 0x100000;
  r.bytes = 64 * KiB;
  r.physical = 0x40000;
  r.nv50_comp = 1;
  r.tags = true;
  CHECK(f.space.map(r) == R::BadArgument);
  // NV50 discrete: compression mode 1 with tags, one tag per 64 KiB.
  Fixture g(0x50);
  CHECK(g.init(0, 1 * GiB));
  r.va = 0x100000;
  r.bytes = 128 * KiB;
  r.comptag_first = 10;
  CHECK(g.space.map(r) == R::Done);
  const NvMemFifoPte q = nvmf_decode_pte(g.chip, g.space.entry(0x110000, 16).value());
  CHECK(q.comp_mode == 1 && q.comptag == 11);
  r.va = 0x200000;
  r.bytes = 4096;
  r.page_shift = 12;
  CHECK(g.space.map(r) == R::BadArgument);   // compression needs 64 KiB pages
}

NvMemFifoMapRequest vram_request(uint64_t va, uint64_t bytes, uint64_t physical) {
  NvMemFifoMapRequest r;
  r.va = va;
  r.bytes = bytes;
  r.physical = physical;
  return r;
}

void nv50_bars() {
  const NvMemFifoChip chip = nvmftest::chip(0x84);
  HostAllocator host;
  FakeGpuMemory memory(kVramBase, 64 * MiB, A::Vram);
  NvMemFifoAddressSpace bar1(host, memory), bar2(host, memory);
  std::vector<uint8_t> block(kNvmfNv50BarBlockBytes, 0xcc);
  CHECK(!nvmf_nv50_bar_spaces(chip, ByteView(block.data(), 0x1000), 256 * MiB, 32 * MiB, bar1, bar2));
  CHECK(!nvmf_nv50_bar_spaces(nvmftest::chip(0xc0), ByteView(block.data(), block.size()), 256 * MiB, 32 * MiB, bar1, bar2));
  CHECK(nvmf_nv50_bar_spaces(chip, ByteView(block.data(), block.size()), 256 * MiB, 32 * MiB, bar1, bar2));
  CHECK(bar2.start() == 4 * GiB && bar2.end() == 4 * GiB + 32 * MiB && bar1.start() == 0 && bar1.end() == 256 * MiB);
  uint64_t pde = 0;
  memcpy(&pde, block.data() + 0x200 + 8 * 8, 8);          // BAR2's PDE (4 GiB / 512 MiB = 8), present up front
  CHECK((pde & 3) == 3 && ((pde >> 5) & 3) == 3);         // 4 KiB pages, a sixteenth table for 32 MiB
  memcpy(&pde, block.data() + 0x200, 8);
  CHECK(pde == kNvmfNv50UnusedPde);                       // BAR1 has nothing yet
  memcpy(&pde, block.data() + 0x200 + 8 * 2047, 8);
  CHECK(pde == kNvmfNv50UnusedPde);
  CHECK(block[0x1ff] == 0xcc && block[0x4200] == 0xcc);   // only the directory written
  // Mapping in BAR2 allocates no table.
  const uint64_t allocations = memory.allocations;
  CHECK(bar2.map(vram_request(4 * GiB + 0x10000, 0x4000, 0x300000)) == R::Done);
  CHECK(memory.allocations == allocations);
  CHECK(walk_nv50(chip, memory, block, 4 * GiB + 0x12000).physical == 0x302000);
  CHECK(bar1.map(vram_request(0x20000, 0x10000, 0x400000)) == R::Done);
  CHECK(walk_nv50(chip, memory, block, 0x20004).physical == 0x400004);
  CHECK(walk_nv50(chip, memory, block, 4 * GiB + 0x10004).physical == 0x300004);

  // Then the registers (7.5): the BAR2 DMA object covers [4 GiB, 4 GiB + 32 MiB).
  NvMemFifoNv50Bars bars;
  bars.block = ByteView(block.data(), block.size());
  bars.instance_address = 0x100000;
  bars.bar1_bytes = 256 * MiB;
  bars.bar2_bytes = 32 * MiB;
  bars.bar1_dma_offset = 0x4200;
  bars.bar2_dma_offset = 0x4220;
  uint32_t word = 0;
  CHECK(nvmf_nv50_bar_dma_object(bars.block.subview(0x4220), 4 * GiB, 32 * MiB));
  memcpy(&word, block.data() + 0x4220 + 12, 4);
  CHECK(word == ((1u << 24) | 1u));
}

// Out of table memory at every allocation of a map, and out of host memory: nothing stays mapped and the space keeps working.
void out_of_memory() {
  for (int64_t fail = 0; fail < 6; ++fail) {
    Fixture f(0x130);
    CHECK(f.init(0, uint64_t{1} << 49));
    f.memory.fail_after = fail;
    const R r = f.map(0x1000000, 8 * MiB, 0x1000000, A::Vram, 12);
    if (r != R::Done) {
      CHECK(r == R::OutOfMemory);
      CHECK(!f.space.translate(0x1000000).has_value() && !f.space.translate(0x1000000 + 8 * MiB - 4096).has_value());
      CHECK(!f.at(0x1000000).mapped && !f.at(0x1600000).mapped);
    }
    f.memory.fail_after = -1;
    CHECK(f.map(0x1000000, 8 * MiB, 0x1000000, A::Vram, 12) == R::Done);
    CHECK(f.at(0x1000000 + 8 * MiB - 1).physical == 0x1000000 + 8 * MiB - 1);
    f.space.shutdown();
    CHECK(f.memory.live() == 0 && f.memory.bad_frees == 0 && f.host.live == 0);
  }
  for (int64_t fail = 0; fail < 8; ++fail) {
    Fixture f(0x120);
    f.host.fail_after = fail;
    if (!f.init(0, 1 * GiB)) {
      f.space.shutdown();
      CHECK(f.memory.live() == 0 && f.host.live == 0);
      continue;
    }
    const R r = f.map(0x100000, 4096, 0x1000);
    CHECK(r == R::Done || r == R::OutOfMemory);
    if (r != R::Done) CHECK(!f.at(0x100000).mapped);
    const R s = f.space.set_sparse(0x10000000, 64 * MiB + 128 * KiB);
    CHECK(s == R::Done || s == R::OutOfMemory);
    f.space.shutdown();
    CHECK(f.memory.live() == 0 && f.host.live == 0);
  }
  // A sparse region that runs out of tables is taken out again.
  Fixture g(0x130);
  CHECK(g.init(0, uint64_t{1} << 49));
  g.memory.fail_after = 1;
  CHECK(g.space.set_sparse(64 * KiB, 128 * KiB) == R::OutOfMemory);
  CHECK(g.space.sparse_count() == 0 && !g.at(64 * KiB).sparse);
  g.memory.fail_after = -1;
  CHECK(g.space.set_sparse(64 * KiB, 128 * KiB) == R::Done && g.at(64 * KiB).sparse);
}

// Random maps and unmaps of every page size against a model, with sparse regions; the GPU walk and translate() must agree with the model at
// sampled addresses.
void random_run(uint16_t chipset) {
  Fixture f(chipset);
  const uint64_t span = 64 * MiB;
  CHECK(f.init(0, span));
  std::mt19937_64 rng(chipset);
  std::map<uint64_t, std::pair<uint64_t, uint8_t>> pages;   // va -> (physical, shift)
  const bool sparse = f.chip.sparse;
  if (sparse) CHECK(f.space.set_sparse(16 * MiB, 8 * MiB) == R::Done);
  auto model = [&](uint64_t va, uint64_t* physical, uint8_t* shift) {
    auto it = pages.upper_bound(va);
    if (it == pages.begin()) return false;
    --it;
    if (va >= it->first + (uint64_t{1} << it->second.second)) return false;
    *physical = it->second.first + (va - it->first);
    *shift = it->second.second;
    return true;
  };
  const uint8_t big = static_cast<uint8_t>(__builtin_ctz(f.space.big_page_bytes()));
  for (int step = 0; step < 1500; ++step) {
    const uint32_t choice = rng() % 3;
    uint8_t shift = choice == 0 ? 12 : big;
    if (choice == 2 && f.chip.mmu == NvMemFifoMmuFormat::Ver2) shift = 21;
    const uint64_t size = uint64_t{1} << shift;
    const uint64_t count = 1 + rng() % 4;
    const uint64_t va = (rng() % (span / size - count)) * size;
    if (rng() % 3 != 0) {
      const uint64_t physical = (rng() % 1024) * size;
      const R r = f.map(va, count * size, physical, A::Vram, shift);
      bool overlap = false;
      for (uint64_t a = va; a < va + count * size && !overlap; a += 4096) {
        uint64_t p;
        uint8_t s;
        overlap = model(a, &p, &s);
      }
      CHECK((r == R::Done) == !overlap);
      if (r == R::Done) {
        for (uint64_t i = 0; i < count; ++i) pages[va + i * size] = {physical + i * size, shift};
      } else {
        CHECK(r == R::AlreadyMapped);
      }
    } else {
      // Unmap; refused if it cuts a page.
      uint64_t p;
      uint8_t s;
      bool cut = false;
      if (model(va, &p, &s) && (va & ((uint64_t{1} << s) - 1)) != 0) cut = true;
      if (model(va + count * size - 1, &p, &s) && ((va + count * size) & ((uint64_t{1} << s) - 1)) != 0) cut = true;
      const R r = f.space.unmap(va, count * size);
      CHECK((r == R::Done) == !cut);
      if (r == R::Done) {
        for (auto it = pages.lower_bound(va); it != pages.end() && it->first < va + count * size;) it = pages.erase(it);
      }
    }
    for (int k = 0; k < 8; ++k) {
      const uint64_t a = (rng() % (span / 4096)) * 4096 + rng() % 4096;
      uint64_t p = 0;
      uint8_t s = 0;
      const bool m = model(a, &p, &s);
      const Walk w = f.at(a);
      CHECK(w.mapped == m);
      if (m) CHECK(w.physical == p && w.shift == s);
      if (!m) CHECK(w.sparse == (sparse && a >= 16 * MiB && a < 24 * MiB));
      const Optional<NvMemFifoTranslation> t = f.space.translate(a);
      CHECK(t.has_value() == m);
      if (m && t.has_value()) CHECK(t.value().physical == p);
    }
  }
  f.space.shutdown();
  CHECK(f.memory.live() == 0 && f.memory.bad_frees == 0 && f.host.live == 0);
}

}  // namespace

int main() {
  gf100_basics();
  gf100_attributes();
  lpt_markers();
  gm200_sparse();
  ver2();
  ver3();
  nv50();
  mcp_stolen();
  nv50_bars();
  out_of_memory();
  random_run(0xc0);
  random_run(0xe4);
  random_run(0x120);
  random_run(0x130);
  return nvmftest::report("NvMemFifoAddressSpaceTest");
}
