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

// The Maxwell/Pascal address space (NvMaxwellAddressSpace) against sections 9.1-9.3 of docs/Hardware/Nvidia/MaxwellPascal.md: the mode
// and big page rules, the instance-block root, the kind choice before the walker, the compression tag rules of every chip class (GM107
// one line per big page; GM20x one line per 128 KiB with PTE bit 60 from bit 16 of the physical address; GP10B and GM20B tags in system
// memory written by the unit), the CBC clear of 9.3 step 3 before the map, Pascal 2 MiB pages, sparse entries, the TLB invalidate of a
// space; and the failure paths (bad arguments, a mapped range, a CBC timeout, a dead GPU, memory running out at every allocation). The
// PTE values are worked out by hand from the bit tables of 9.2.
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

using namespace hardware::nv_maxwell;
using drivertest::FakeDriverTime;
using hardware::nv_memfifo::INvMemFifoTableMemory;
using hardware::nv_memfifo::NvMemFifoPdb;
using hardware::nv_memfifo::NvMemFifoTable;
using A = hardware::nv_memfifo::NvMemFifoAperture;
using nvmaxtest::chip;

namespace {

constexpr uint64_t KiB = 1024, MiB = 1024 * KiB, GiB = 1024 * MiB;
constexpr uint8_t kCompressedDepth = 0xdb;   // a compressed kind of both tables

// Table memory: each table its own host buffer at a made-up GPU address, poisoned when handed out (the space must fill it).
struct FakeTables final : INvMemFifoTableMemory {
  FakeTables(A aperture_, uint64_t base) : aperture(aperture_), next(base) {}
  bool allocate_table(uint64_t bytes, uint32_t align, NvMemFifoTable* out) override {
    if (fail_in >= 0 && fail_in-- == 0) return false;
    next = (next + align - 1) & ~uint64_t{align - 1};
    std::vector<uint8_t>& buffer = buffers[next];
    buffer.assign(bytes, 0xcd);
    NvMemFifoTable t;
    t.address = next;
    t.aperture = aperture;
    t.view = ByteView(buffer.data(), buffer.size());
    t.handle = next;
    *out = t;
    next += bytes;
    return true;
  }
  void free_table(const NvMemFifoTable& table) override { buffers.erase(table.handle); }
  void tables_written() override { ++flushes; }
  uint64_t read64(uint64_t address) const {
    for (const auto& [base, buffer] : buffers) {
      if (address >= base && address + 8 <= base + buffer.size()) {
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= uint64_t{buffer[address - base + i]} << (8 * i);
        return v;
      }
    }
    return 0xdeaddeaddeaddeadull;
  }
  A aperture;
  uint64_t next;
  int fail_in = -1;
  uint32_t flushes = 0;
  std::map<uint64_t, std::vector<uint8_t>> buffers;
};

NvMaxwellLtcInfo two_slices() {
  NvMaxwellLtcInfo ltc;
  ltc.ltc_count = 1;
  ltc.slices_per_ltc = 2;
  return ltc;
}

struct Fixture {
  Fixture(uint16_t chipset, A tables_in, NvMaxwellBigPage mode, uint32_t big, uint32_t tag_lines = 0)
      : c(chip(chipset)), tables(tables_in, tables_in == A::Vram ? 0x40000000 : 0x80000000), space(arena, tables) {
    setup.start = 0x100000;
    setup.bytes = 64 * GiB;
    setup.mode = mode;
    setup.big_page_bytes = big;
    setup.tag_lines = tag_lines;
    setup.bar0 = &bar0;
    setup.time = &time;
    setup.ltc = &ltc;
  }
  NvMaxwellStatus init() { return space.initialize(c, setup); }
  NvMaxwellStatus map(uint64_t va, uint64_t bytes, A aperture, uint64_t physical, uint8_t shift, uint8_t kind, bool tags = false,
                      uint32_t first = 0, NvMaxwellMapping* m = nullptr) {
    NvMaxwellMapRequest r;
    r.va = va;
    r.bytes = bytes;
    r.aperture = aperture;
    r.physical = physical;
    r.page_shift = shift;
    r.kind = kind;
    r.tags = tags;
    r.comptag_first = first;
    return space.map(r, m);
  }
  uint64_t pte(uint64_t va, uint8_t shift) const {
    const Optional<uint64_t> e = space.walker().entry(va, shift);
    return e.has_value() ? e.value() : 0xdeadull;
  }
  NvMaxwellChip c;
  drivertest::DmaArena arena{4 * MiB};
  FakeTables tables;
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  NvMaxwellLtcInfo ltc = two_slices();
  NvMaxwellSpaceSetup setup;
  NvMaxwellAddressSpace space;
};

// --- 9.1: modes, big pages, limits, the root ---

void test_initialize_rules() {
  {
    Fixture f(0x117, A::Vram, NvMaxwellBigPage::PerSpace, 0x10000);   // GM107: global modes only
    CHECK(f.init() == NvMaxwellStatus::BadArgument);
    f.setup.mode = NvMaxwellBigPage::Global128K;
    CHECK(f.init() == NvMaxwellStatus::BadArgument);                   // 64 KiB spaces do not belong to the 128 KiB mode
    f.setup.big_page_bytes = 0x20000;
    CHECK(f.init() == NvMaxwellStatus::Ok);
    CHECK(f.init() == NvMaxwellStatus::BadArgument);                   // once
    CHECK_EQ(f.space.tag_bits(), 17u);
    CHECK_EQ(f.space.walker().big_page_bytes(), 0x20000u);
  }
  {
    Fixture f(0x134, A::Vram, NvMaxwellBigPage::Global64K, 0x10000);  // Pascal: per space, 64 KiB
    CHECK(f.init() == NvMaxwellStatus::BadArgument);
    f.setup.mode = NvMaxwellBigPage::PerSpace;
    f.setup.big_page_bytes = 0x20000;
    CHECK(f.init() == NvMaxwellStatus::BadArgument);
    f.setup.big_page_bytes = 0x10000;
    f.setup.tag_lines = 64;                                            // the Pascal dGPUs take no tags (19)
    CHECK(f.init() == NvMaxwellStatus::BadArgument);
    f.setup.tag_lines = 0;
    f.setup.bytes = (uint64_t{1} << 49);                               // past the 49-bit space
    CHECK(f.init() == NvMaxwellStatus::BadArgument);
    f.setup.bytes = 1 * GiB;
    CHECK(f.init() == NvMaxwellStatus::Ok);
    CHECK_EQ(f.space.tag_bits(), 0u);
  }
  {
    Fixture f(0x124, A::Vram, NvMaxwellBigPage::PerSpace, 0x10000, 0x10001);   // GM204: 16-bit tags with USE_FULL_COMP_TAG_LINE
    CHECK(f.init() == NvMaxwellStatus::BadArgument);
    f.setup.tag_lines = 0x10000;
    f.setup.ltc = nullptr;                                             // a tag store needs the CBC registers
    CHECK(f.init() == NvMaxwellStatus::BadArgument);
    f.setup.ltc = &f.ltc;
    f.setup.start = 0x800;
    CHECK(f.init() == NvMaxwellStatus::BadArgument);
    f.setup.start = 0;
    f.setup.bytes = 2048 * GiB;                                        // past 40 bits
    CHECK(f.init() == NvMaxwellStatus::BadArgument);
    f.setup.bytes = 1 * GiB;
    CHECK(f.init() == NvMaxwellStatus::Ok);
    CHECK_EQ(f.space.tag_bits(), 16u);
  }
  {
    Fixture f(0x124, A::Vram, NvMaxwellBigPage::Global128K, 0x20000, 0x20000);   // bit 12 clear: 17 bits
    CHECK(f.init() == NvMaxwellStatus::Ok);
    CHECK_EQ(f.space.tag_bits(), 17u);
  }
  {
    Fixture f(0x13b, A::Vram, NvMaxwellBigPage::PerSpace, 0x10000);   // GP10B with VRAM tables: refused, nothing left
    CHECK(f.init() == NvMaxwellStatus::OutOfMemory);
    CHECK(f.tables.buffers.empty());
    CHECK(!f.space.ready());
  }
  {
    Fixture f(0x13b, A::SystemNonCoherent, NvMaxwellBigPage::PerSpace, 0x10000, 1u << 18);
    CHECK(f.init() == NvMaxwellStatus::Ok);
    CHECK_EQ(f.space.tag_bits(), 18u);
  }
  {
    Fixture f(0x124, A::Vram, NvMaxwellBigPage::PerSpace, 0x10000);
    NvMemFifoPdb pdb;
    CHECK(f.space.root(false, &pdb) == NvMaxwellStatus::BadArgument);   // not initialized
    CHECK(f.map(0x200000, 4096, A::Vram, 0, 12, 0) == NvMaxwellStatus::BadArgument);
    CHECK(f.space.unmap(0x200000, 4096) == NvMaxwellStatus::BadArgument);
  }
}

void test_root() {
  {
    Fixture f(0x117, A::Vram, NvMaxwellBigPage::Global64K, 0x10000);
    CHECK(f.init() == NvMaxwellStatus::Ok);
    NvMemFifoPdb pdb;
    CHECK(f.space.root(false, &pdb) == NvMaxwellStatus::Ok);
    CHECK(!pdb.big_page_64k);                                          // GM107: the size is global, bit 11 is not used
    CHECK_EQ(pdb.address, 0x40000000ull);
    CHECK(pdb.aperture == A::Vram);
    CHECK_EQ(pdb.limit, 0x100000 + 64 * GiB - 1);
    uint32_t word = 0;
    CHECK(nvmaxwell_pdb_word(f.c, pdb, false, &word) == NvMaxwellStatus::Ok);
    CHECK_EQ(word, 0x40000000u);
    CHECK(f.space.root(true, &pdb) == NvMaxwellStatus::BadArgument);    // replay is Pascal's
  }
  {
    Fixture f(0x124, A::Vram, NvMaxwellBigPage::PerSpace, 0x10000);
    CHECK(f.init() == NvMaxwellStatus::Ok);
    NvMemFifoPdb pdb;
    CHECK(f.space.root(false, &pdb) == NvMaxwellStatus::Ok);
    uint32_t word = 0;
    CHECK(nvmaxwell_pdb_word(f.c, pdb, false, &word) == NvMaxwellStatus::Ok);
    CHECK_EQ(word, 0x40000000u | (1u << 11));                          // 64 KiB for this space
  }
  {
    Fixture f(0x134, A::SystemCoherent, NvMaxwellBigPage::PerSpace, 0x10000);
    CHECK(f.init() == NvMaxwellStatus::Ok);
    NvMemFifoPdb pdb;
    CHECK(f.space.root(true, &pdb) == NvMaxwellStatus::Ok);
    uint32_t word = 0;
    CHECK(nvmaxwell_pdb_word(f.c, pdb, true, &word) == NvMaxwellStatus::Ok);
    // aperture 2 | volatile | replay TEX, GCC | VER2 | 64 KiB | address
    CHECK_EQ(word, 0x80000000u | 2 | 4 | 0x10 | 0x20 | (1u << 10) | (1u << 11));
  }
}

// --- 9.2, 9.3: kinds and tags ---

void test_gm20x_vram_tags() {
  Fixture f(0x124, A::Vram, NvMaxwellBigPage::PerSpace, 0x10000, 4096);
  CHECK(f.init() == NvMaxwellStatus::Ok);
  // 256 KiB at VRAM 0x100000 (bit 16 clear): two lines, 10 and 11; the pages take halves 0, 1, 0, 1 from bit 16 of their addresses.
  NvMaxwellMapping m;
  CHECK(f.map(0x400000, 256 * KiB, A::Vram, 0x100000, 16, kCompressedDepth, true, 10, &m) == NvMaxwellStatus::Ok);
  CHECK(m.compressed && m.kind == kCompressedDepth && m.page_shift == 16 && m.first_tag == 10 && m.last_tag == 11);
  CHECK(f.bar0.wrote_in_order({{0x17e270, 10}, {0x17e274, 11}, {0x17e26c, 0x4}}));
  for (uint64_t n = 0; n < 4; ++n) {
    const uint64_t physical = 0x100000 + n * 0x10000;
    const uint64_t field = (10 + n / 2) | ((physical >> 16) & 1) << 16;
    // valid | address >> 12 << 4 | aperture VRAM 0 | kind 43:36 | tag 60:44
    CHECK_EQ(f.pte(0x400000 + n * 0x10000, 16), 1 | ((physical >> 12) << 4) | (uint64_t{kCompressedDepth} << 36) | (field << 44));
  }
  // The CBC clear came before the first PTE: the walker's flush counter moved only after the clear (one map, one flush).
  CHECK_EQ(f.tables.flushes, 2u);
  // A buffer whose physical address disagrees with its offset in bit 16 would put two pages in one line half: uncompressed kind.
  f.bar0.clear_log();
  CHECK(f.map(0x800000, 128 * KiB, A::Vram, 0x210000, 16, kCompressedDepth, true, 20, &m) == NvMaxwellStatus::Ok);
  CHECK(!m.compressed);
  CHECK_EQ(m.kind, kNvMaxwellKindsGm200[kCompressedDepth]);
  CHECK(f.bar0.writes_to(0x17e26c).empty());
  CHECK_EQ((f.pte(0x800000, 16) >> 36) & 0xff, uint64_t{kNvMaxwellKindsGm200[kCompressedDepth]});
  CHECK_EQ(f.pte(0x800000, 16) >> 44, 0u);
  // A page list follows the same rule page by page.
  const uint64_t good[2] = {0x500000, 0x730000};    // bit 16: 0 at offset 0, 1 at offset 64 KiB
  NvMaxwellMapRequest r;
  r.va = 0xc00000;
  r.bytes = 128 * KiB;
  r.pages = ArrayView<const uint64_t>(good, 2);
  r.page_shift = 16;
  r.kind = kCompressedDepth;
  r.tags = true;
  r.comptag_first = 30;
  CHECK(f.space.map(r, &m) == NvMaxwellStatus::Ok && m.compressed && m.first_tag == 30 && m.last_tag == 30);
  CHECK_EQ(f.pte(0xc10000, 16) >> 44, 30u | (1u << 16));
  const uint64_t bad[2] = {0x500000, 0x720000};
  r.va = 0xe00000;
  r.pages = ArrayView<const uint64_t>(bad, 2);
  CHECK(f.space.map(r, &m) == NvMaxwellStatus::Ok && !m.compressed);
  // Tags past the store or the 16-bit field: refused, nothing mapped, no clear.
  f.bar0.clear_log();
  CHECK(f.map(0x1000000, 256 * KiB, A::Vram, 0x100000, 16, kCompressedDepth, true, 4095) == NvMaxwellStatus::BadArgument);
  CHECK(!f.space.translate(0x1000000).has_value());
  CHECK(f.bar0.writes_to(0x17e26c).empty());
  // Small pages and system memory never compress; system memory cannot use big pages on a dGPU.
  CHECK(f.map(0x1400000, 64 * KiB, A::Vram, 0x100000, 12, kCompressedDepth, true, 40, &m) == NvMaxwellStatus::Ok && !m.compressed);
  CHECK(f.map(0x1800000, 64 * KiB, A::SystemCoherent, 0x100000, 16, 0) == NvMaxwellStatus::BadArgument);
  // Tags asked for in a space without a store; an invalid kind.
  Fixture g(0x124, A::Vram, NvMaxwellBigPage::PerSpace, 0x10000);
  CHECK(g.init() == NvMaxwellStatus::Ok);
  CHECK(g.map(0x400000, 64 * KiB, A::Vram, 0, 16, kCompressedDepth, true, 0) == NvMaxwellStatus::BadArgument);
  CHECK(g.map(0x400000, 64 * KiB, A::Vram, 0, 16, kCompressedDepth, false, 0, &m) == NvMaxwellStatus::Ok && !m.compressed);
  uint8_t invalid = 0;
  while (kNvMaxwellKindsGm200[invalid] != kNvMaxwellKindInvalid) ++invalid;
  CHECK(g.map(0x800000, 64 * KiB, A::Vram, 0, 16, invalid) == NvMaxwellStatus::BadArgument);
  // The same range again: in use, nothing changed.
  CHECK(g.map(0x400000, 64 * KiB, A::Vram, 0x900000, 16, 0) == NvMaxwellStatus::InUse);
  CHECK(g.space.translate(0x400000).value().physical == 0);
}

void test_gm20x_128k_and_gm107_tags() {
  {
    Fixture f(0x124, A::Vram, NvMaxwellBigPage::PerSpace, 0x20000, 1024);
    CHECK(f.init() == NvMaxwellStatus::Ok);
    NvMaxwellMapping m;
    CHECK(f.map(0x400000, 384 * KiB, A::Vram, 0x300000, 0, kCompressedDepth, true, 7, &m) == NvMaxwellStatus::Ok);
    CHECK(m.compressed && m.page_shift == 17 && m.first_tag == 7 && m.last_tag == 9);
    for (uint64_t n = 0; n < 3; ++n) CHECK_EQ(f.pte(0x400000 + n * 0x20000, 17) >> 44, 7 + n);
    CHECK(f.map(0x800000, 128 * KiB, A::Vram, 0x310000, 17, kCompressedDepth, true, 7) == NvMaxwellStatus::BadArgument);   // misaligned
  }
  {
    Fixture f(0x117, A::Vram, NvMaxwellBigPage::Global64K, 0x10000, 1024);   // GM107: one line per big page
    CHECK(f.init() == NvMaxwellStatus::Ok);
    NvMaxwellMapping m;
    CHECK(f.map(0x400000, 192 * KiB, A::Vram, 0x110000, 16, kCompressedDepth, true, 3, &m) == NvMaxwellStatus::Ok);
    CHECK(m.compressed && m.first_tag == 3 && m.last_tag == 5);
    for (uint64_t n = 0; n < 3; ++n) CHECK_EQ(f.pte(0x400000 + n * 0x10000, 16) >> 44, 3 + n);
    CHECK(f.space.set_sparse(0x10000000, 1 * MiB) == NvMaxwellStatus::Unsupported);   // sparse is GM200+
    CHECK(f.map(0x20000000, 2 * MiB, A::Vram, 0, 21, 0) == NvMaxwellStatus::Unsupported);   // 2 MiB pages are Pascal's
  }
}

void test_pascal_dgpu() {
  Fixture f(0x134, A::Vram, NvMaxwellBigPage::PerSpace, 0x10000);
  CHECK(f.init() == NvMaxwellStatus::Ok);
  NvMaxwellMapping m;
  // A compressed kind on a Pascal dGPU always takes its fallback; tags cannot be asked for.
  CHECK(f.map(0x400000, 64 * KiB, A::Vram, 0x100000, 16, kCompressedDepth, false, 0, &m) == NvMaxwellStatus::Ok);
  CHECK(!m.compressed && m.kind == kNvMaxwellKindsGm200[kCompressedDepth]);
  // PTE v2: valid | aperture VRAM | address >> 12 << 8 | kind 63:56.
  CHECK_EQ(f.pte(0x400000, 16), 1 | (uint64_t{0x100} << 8) | (uint64_t{kNvMaxwellKindsGm200[kCompressedDepth]} << 56));
  CHECK(f.map(0x800000, 64 * KiB, A::Vram, 0x100000, 16, kCompressedDepth, true, 0) == NvMaxwellStatus::BadArgument);
  // 2 MiB pages: chosen for an aligned range, written into PD0's low quadword.
  CHECK(f.map(0x40000000, 4 * MiB, A::Vram, 0x2000000, 0, 0, false, 0, &m) == NvMaxwellStatus::Ok);
  CHECK_EQ(m.page_shift, 21u);
  const Optional<hardware::nv_memfifo::NvMemFifoTranslation> t = f.space.translate(0x40212345);
  CHECK(t.has_value() && t.value().page_shift == 21 && t.value().physical == 0x2212345);
  CHECK_EQ(f.space.walker().directory_entry(0x40200000, 3).value(), 1 | (uint64_t{0x2200} << 8));
  CHECK(f.space.unmap(0x40000000, 1 * MiB) == NvMaxwellStatus::BadArgument);   // would cut a 2 MiB page
  CHECK(f.space.unmap(0x40000000, 4 * MiB) == NvMaxwellStatus::Ok);
  CHECK(!f.space.translate(0x40000000).has_value());
  // Sparse regions (GM200+): the 2 MiB-covering marker in PD0 (invalid with VOL), then back.
  CHECK(f.space.set_sparse(0x80000000, 2 * MiB) == NvMaxwellStatus::Ok);
  CHECK_EQ(f.space.walker().directory_entry(0x80000000, 3).value() & 0xf, 0x8u);
  CHECK(f.space.set_sparse(0x80000000, 2 * MiB) == NvMaxwellStatus::InUse);
  CHECK(f.space.clear_sparse(0x80000000, 2 * MiB) == NvMaxwellStatus::Ok);
  CHECK(f.space.clear_sparse(0x80000000, 2 * MiB) == NvMaxwellStatus::BadArgument);
  // Preallocation (BAR2 spaces) and its bad page size.
  CHECK(f.space.preallocate(0xc0000000, 4 * MiB, 12) == NvMaxwellStatus::Ok);
  CHECK(f.space.preallocate(0xc0000000, 4 * MiB, 21) == NvMaxwellStatus::BadArgument);
}

void test_gp10b_system_memory_tags() {
  Fixture f(0x13b, A::SystemNonCoherent, NvMaxwellBigPage::PerSpace, 0x10000, 1024);
  CHECK(f.init() == NvMaxwellStatus::Ok);
  NvMaxwellMapping m;
  CHECK(f.map(0x400000, 64 * KiB, A::Vram, 0x80000000, 16, 0) == NvMaxwellStatus::BadArgument);   // no VRAM on Tegra
  // 128 KiB of system memory at 0x80000000: two lines (one per 64 KiB), 5 and 6, cleared first.
  CHECK(f.map(0x400000, 128 * KiB, A::SystemNonCoherent, 0x80000000, 16, kCompressedDepth, true, 5, &m) == NvMaxwellStatus::Ok);
  CHECK(m.compressed && m.kind == kCompressedDepth && m.first_tag == 5 && m.last_tag == 6);
  CHECK(f.bar0.wrote_in_order({{0x17e270, 5}, {0x17e274, 6}, {0x17e26c, 0x4}}));
  for (uint64_t n = 0; n < 2; ++n) {
    const uint64_t physical = 0x80000000 + n * 0x10000;
    // valid | aperture code 0 (GP10B: system memory) | address >> 12 << 8 | tag 53:36 | kind 63:56
    CHECK_EQ(f.pte(0x400000 + n * 0x10000, 16), 1 | ((physical >> 12) << 8) | ((5 + n) << 36) | (uint64_t{kCompressedDepth} << 56));
    const Optional<hardware::nv_memfifo::NvMemFifoTranslation> t = f.space.translate(0x400000 + n * 0x10000 + 0x123);
    CHECK(t.has_value() && t.value().physical == physical + 0x123 && t.value().pte.comptag == 5 + n && t.value().pte.kind == kCompressedDepth);
  }
  // Above 2^40 the tag field would overlap the address: uncompressed. 2 MiB pages carry one tag field: uncompressed.
  CHECK(f.map(0x800000, 64 * KiB, A::SystemNonCoherent, uint64_t{1} << 41, 16, kCompressedDepth, true, 20, &m) == NvMaxwellStatus::Ok);
  CHECK(!m.compressed);
  CHECK_EQ(f.pte(0x800000, 16) >> 56, uint64_t{kNvMaxwellKindsGm200[kCompressedDepth]});
  CHECK(f.map(0x40000000, 2 * MiB, A::SystemNonCoherent, 0x90000000, 21, kCompressedDepth, true, 40, &m) == NvMaxwellStatus::Ok);
  CHECK(!m.compressed);
  // A page list below 2^40, then one with a page above it.
  const uint64_t pages[2] = {0x91230000, 0x80450000};
  NvMaxwellMapRequest r;
  r.va = 0x1000000;
  r.bytes = 128 * KiB;
  r.aperture = A::SystemNonCoherent;
  r.pages = ArrayView<const uint64_t>(pages, 2);
  r.page_shift = 16;
  r.kind = kCompressedDepth;
  r.tags = true;
  r.comptag_first = 100;
  CHECK(f.space.map(r, &m) == NvMaxwellStatus::Ok && m.compressed);
  CHECK_EQ(f.space.translate(0x1010000).value().physical, 0x80450000ull);
  CHECK_EQ(f.space.translate(0x1010000).value().pte.comptag, 101u);
  const uint64_t high[2] = {0x91230000, uint64_t{1} << 40};
  r.va = 0x2000000;
  r.pages = ArrayView<const uint64_t>(high, 2);
  CHECK(f.space.map(r, &m) == NvMaxwellStatus::Ok && !m.compressed);
  // Unmapping removes the rewritten entries like any other.
  CHECK(f.space.unmap(0x400000, 128 * KiB) == NvMaxwellStatus::Ok);
  CHECK(!f.space.translate(0x400000).has_value());
  CHECK_EQ(f.pte(0x400000, 16) & 1, 0u);
}

void test_gm20b_system_memory_tags() {
  Fixture f(0x12b, A::SystemNonCoherent, NvMaxwellBigPage::PerSpace, 0x10000, 1024);
  CHECK(f.init() == NvMaxwellStatus::Ok);
  NvMaxwellMapping m;
  CHECK(f.map(0x400000, 128 * KiB, A::SystemNonCoherent, 0x80000000, 16, kCompressedDepth, true, 9, &m) == NvMaxwellStatus::Ok);
  CHECK(m.compressed && m.first_tag == 9 && m.last_tag == 9);
  for (uint64_t n = 0; n < 2; ++n) {
    const uint64_t physical = 0x80000000 + n * 0x10000;
    // valid | address >> 12 << 4 | aperture code 0 | kind 43:36 | tag 9 with bit 60 = physical bit 16
    CHECK_EQ(f.pte(0x400000 + n * 0x10000, 16), 1 | ((physical >> 12) << 4) | (uint64_t{kCompressedDepth} << 36) | ((9 | n << 16) << 44));
    CHECK_EQ(f.space.translate(0x400000 + n * 0x10000).value().pte.comptag, 9 | n << 16);
  }
}

// --- 9.4: the space's invalidate ---

void test_invalidate() {
  Fixture f(0x124, A::Vram, NvMaxwellBigPage::PerSpace, 0x10000);
  CHECK(f.init() == NvMaxwellStatus::Ok);
  f.bar0.poke(0x100c80, 0x00ff8000);   // a free slot, the empty bit
  CHECK(f.space.invalidate(f.bar0, f.time, false) == NvMaxwellStatus::Ok);
  CHECK(f.bar0.wrote_in_order({{0x070000, 1}, {0x100cb8, (0x40000000u >> 12) << 4}, {0x100cbc, 0x80000001u}}));
  f.bar0.clear_log();
  CHECK(f.space.invalidate(f.bar0, f.time, true) == NvMaxwellStatus::Ok);
  CHECK_EQ(f.bar0.writes_to(0x100cbc).back(), 0x80000005u);
  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(f.space.invalidate(dead, f.time, false) == NvMaxwellStatus::DeviceLost);
}

// --- Failures: the CBC clear, memory ---

void test_cbc_failures() {
  Fixture f(0x124, A::Vram, NvMaxwellBigPage::PerSpace, 0x10000, 1024);
  CHECK(f.init() == NvMaxwellStatus::Ok);
  f.bar0.poke(0x14066c, 0x4);   // slice 1 never finishes the clear
  CHECK(f.map(0x400000, 128 * KiB, A::Vram, 0, 16, kCompressedDepth, true, 1) == NvMaxwellStatus::Timeout);
  CHECK(!f.space.translate(0x400000).has_value());
  CHECK(f.time.total_delay_us() >= 2'000'000u);
  // The same map without tags does not touch the CBC.
  CHECK(f.map(0x400000, 128 * KiB, A::Vram, 0, 16, kCompressedDepth) == NvMaxwellStatus::Ok);
  Fixture g(0x124, A::Vram, NvMaxwellBigPage::PerSpace, 0x10000, 1024);
  CHECK(g.init() == NvMaxwellStatus::Ok);
  g.bar0.set_dead(true);
  CHECK(g.map(0x400000, 128 * KiB, A::Vram, 0, 16, kCompressedDepth, true, 1) == NvMaxwellStatus::DeviceLost);
  CHECK(!g.space.translate(0x400000).has_value());
}

// Every allocation of initialize() and of a GP10B compressed map failing in turn (the walker's nodes and the table index from the
// allocator, the tables from the table memory): each failure leaves nothing mapped and, once the space is gone, nothing allocated.
void test_allocation_failures() {
  for (int memory_side = 0; memory_side < 2; ++memory_side) {
    bool succeeded = false;
    for (int n = 0; n < 64 && !succeeded; ++n) {
      drivertest::DmaArena arena(4 * MiB);
      FakeTables tables(A::SystemNonCoherent, 0x80000000);
      nvmaxtest::Bar0 bar0;
      FakeDriverTime time;
      const NvMaxwellLtcInfo ltc = two_slices();
      const uint64_t heap_before = arena.live_heap_allocations();
      {
        NvMaxwellAddressSpace space(arena, tables);
        NvMaxwellSpaceSetup setup;
        setup.start = 0x100000;
        setup.bytes = 64 * GiB;
        setup.tag_lines = 1024;
        setup.bar0 = &bar0;
        setup.time = &time;
        setup.ltc = &ltc;
        if (memory_side == 0) arena.fail_after(static_cast<uint32_t>(n));
        else tables.fail_in = n;
        const NvMaxwellStatus s = space.initialize(chip(0x13b), setup);
        if (s == NvMaxwellStatus::Ok) {
          NvMaxwellMapRequest r;
          r.va = 0x400000;
          r.bytes = 128 * KiB;
          r.aperture = A::SystemNonCoherent;
          r.physical = 0x80000000;
          r.page_shift = 16;
          r.kind = kCompressedDepth;
          r.tags = true;
          r.comptag_first = 5;
          const NvMaxwellStatus mapped = space.map(r);
          if (mapped == NvMaxwellStatus::Ok) {
            succeeded = true;
            CHECK(space.translate(0x410000).value().pte.comptag == 6);
          } else {
            CHECK(mapped == NvMaxwellStatus::OutOfMemory);
            CHECK(!space.translate(0x400000).has_value());
          }
        } else {
          CHECK(s == NvMaxwellStatus::OutOfMemory);
          CHECK(!space.ready());
        }
        arena.clear_failures();
        space.shutdown();
        CHECK(tables.buffers.empty());
      }
      CHECK_EQ(arena.live_heap_allocations(), heap_before);
    }
    CHECK(succeeded);
  }
}

}  // namespace

int main() {
  test_initialize_rules();
  test_root();
  test_gm20x_vram_tags();
  test_gm20x_128k_and_gm107_tags();
  test_pascal_dgpu();
  test_gp10b_system_memory_tags();
  test_gm20b_system_memory_tags();
  test_invalidate();
  test_cbc_failures();
  test_allocation_failures();
  return nvmaxtest::report("NvMaxwellAddressSpaceTest");
}
