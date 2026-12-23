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

// The aux table of docs/Hardware/Intel/Gen12XeLP.md section 9.4: entry encodings worked out by hand from the document's bit positions,
// the three-level walk read back from the table memory itself (as the hardware walks it), and the maintenance rules: 64 KiB steps,
// reference counts, refused conflicts, failure without partial mappings, unmapping that keeps bits 63:1, the generation rules, memory
// running out at every allocation, and several threads mapping at once.
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpAuxTable.hpp"

using namespace hardware::intel_xelp;
using drivertest::DmaArena;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

// The address space: each block goes at the next 1 MiB slot from a base, and is remembered so the walk can read graphics addresses back.
class FakeAuxMemory final : public IXeLpAuxMemory {
 public:
  MemStatus map_tables(uint64_t bus, uint64_t bytes, uint64_t alignment, uint64_t* gpu) override {
    if (fail) return MemStatus::Invalid;
    const uint64_t at = (next + alignment - 1) & ~(alignment - 1);
    next = at + bytes + misalign;
    *gpu = at + misalign;
    maps.push_back({at + misalign, bus, bytes});
    return MemStatus::Ok;
  }
  void unmap_tables(uint64_t gpu, uint64_t bytes) override {
    for (size_t i = 0; i < maps.size(); ++i)
      if (maps[i].gpu == gpu && maps[i].bytes == bytes) {
        maps.erase(maps.begin() + static_cast<long>(i));
        return;
      }
    ++bad_unmaps;
  }
  // The CPU address of graphics address `gpu`, or null.
  uint64_t* at(uint64_t gpu) const {
    for (const Map& m : maps)
      if (gpu >= m.gpu && gpu - m.gpu < m.bytes) return reinterpret_cast<uint64_t*>(m.bus + (gpu - m.gpu));
    return nullptr;
  }
  struct Map {
    uint64_t gpu, bus, bytes;
  };
  std::vector<Map> maps;
  uint64_t next = 0x100000000ull;
  uint64_t misalign = 0;
  bool fail = false;
  int bad_unmaps = 0;
};

// The hardware's walk (9.4 "Geometry"): from the L3 table's address through the entries in memory. 0 when an entry on the way is invalid.
uint64_t walk(const FakeAuxMemory& mem, uint64_t l3, uint64_t main) {
  const uint64_t* e3 = mem.at(l3 + ((main >> 36) & 0xFFF) * 8);
  if (e3 == nullptr || (*e3 & 1) == 0) return 0;
  const uint64_t* e2 = mem.at((*e3 & 0x0000FFFFFFFF8000ull) + ((main >> 24) & 0xFFF) * 8);
  if (e2 == nullptr || (*e2 & 1) == 0) return 0;
  const uint64_t* e1 = mem.at((*e2 & 0x0000FFFFFFFFE000ull) + ((main >> 16) & 0xFF) * 8);
  return e1 == nullptr ? 0 : *e1;
}

XeLpAuxFormat rgba8() {
  XeLpAuxFormat f;
  CHECK(aux_surface_format("R8G8B8A8_UNORM", 32, AuxTiling::Y, &f));
  return f;
}

}  // namespace

static void test_encoding() {
  uint8_t code = 0xFF;
  CHECK(aux_bpp_code(16, &code) && code == 0);
  CHECK(aux_bpp_code(8, &code) && code == 4);
  CHECK(aux_bpp_code(32, &code) && code == 5);
  CHECK(aux_bpp_code(64, &code) && code == 6);
  CHECK(aux_bpp_code(128, &code) && code == 7);
  CHECK(!aux_bpp_code(24, &code) && !aux_bpp_code(0, &code));
  CHECK(aux_bpp_code(AuxYuv::Packed422) == 3 && aux_bpp_code(AuxYuv::Planar420_8) == 3 && aux_bpp_code(AuxYuv::Planar12) == 2 &&
        aux_bpp_code(AuxYuv::Planar10) == 1 && aux_bpp_code(AuxYuv::Planar16) == 0);
  CHECK(aux_format_code("R8_UNORM", &code) && code == 0x0a);
  CHECK(aux_format_code("YcrcbNormal", &code) && code == 0x03);
  CHECK(!aux_format_code("NOT_A_FORMAT", &code) && !aux_format_code("", &code));
  XeLpAuxFormat f;
  CHECK(aux_surface_format("Planar420_10", 0, AuxTiling::Ys, &f) && f.format_code == 0x07 && f.bpp_code == 1 && f.tiling == AuxTiling::Ys);
  CHECK(aux_surface_format("YcrcbSwapY", 999, AuxTiling::Y, &f) && f.format_code == 0x0b && f.bpp_code == 3);
  CHECK(!aux_surface_format("R8_UNORM", 24, AuxTiling::Y, &f));
  // L1 entry: CCS 47:8, tile mode 53:52, bpp 56:54, chroma 57, format 63:58, valid 0.
  XeLpAuxFormat g{0x2A, 5, AuxTiling::Y};
  const uint64_t want = 0x0000123456789A00ull | (1ull << 52) | (5ull << 54) | (1ull << 57) | (0x2Aull << 58) | 1;
  CHECK(aux_l1_entry(0xFFFF123456789AFFull, g, true) == want);
  CHECK(aux_l3_entry(0x123456789FFFull) == (0x123456788000ull | 1) && aux_l2_entry(0x123456789FFFull) == (0x12345678A000ull - 0x2000 + 1));
  CHECK(aux_l3_index(0xFFF000000000ull) == 0xFFF && aux_l2_index(0x000FFF000000ull) == 0xFFF && aux_l1_index(0xFF0000) == 0xFF);
}

static void test_placement() {
  XeLpCompressedLayout l;
  // 1 MiB main surface, no HiZ/MCS, private clear colour: CCS 4 KiB at 1 MiB, clear colour right after it.
  CHECK(compressed_layout(0x100000, 0, 0, true, false, &l) == MemStatus::Ok);
  CHECK(l.ccs_offset == 0x100000 && l.ccs_bytes == 0x1000 && l.clear_color_offset == 0x101000 && l.total_bytes == 0x101040);
  // With an MCS of 0x12345 bytes at 64 KiB and a shared clear colour (4 KiB aligned).
  CHECK(compressed_layout(0x200000, 0x12345, 0x10000, true, true, &l) == MemStatus::Ok);
  CHECK(l.extra_offset == 0x200000 && l.ccs_offset == 0x213000 && l.ccs_bytes == 0x2000 && l.clear_color_offset == 0x215000 &&
        l.total_bytes == 0x215040);
  // 64 KiB main: a CCS of 256 bytes, no clear colour.
  CHECK(compressed_layout(0x10000, 0, 0, false, false, &l) == MemStatus::Ok && l.ccs_bytes == 256 && l.total_bytes == 0x10100);
  CHECK(compressed_layout(0x18000, 0, 0, false, false, &l) == MemStatus::BadArgument);
  CHECK(compressed_layout(0, 0, 0, false, false, &l) == MemStatus::BadArgument);
  CHECK(compressed_layout(0x10000, 0x100, 3, false, false, &l) == MemStatus::BadArgument);
  CHECK(compressed_layout(0x10000, UINT64_MAX - 0x10000, 0x10, false, false, &l) == MemStatus::BadArgument);
  CHECK(compressed_layout(0xFFFFFFFFFFFF0000ull, 0, 0, true, false, &l) == MemStatus::BadArgument);
}

static void test_map_walk() {
  DmaArena arena;
  FakeAuxMemory mem;
  XeLpAuxTable t(arena, mem);
  CHECK(!t.ready());
  CHECK(t.map(0, 0x10000, 0, rgba8(), false) == MemStatus::NotReady);
  CHECK(t.initialize() == MemStatus::Ok && t.ready() && t.initialize() == MemStatus::Ok);
  const uint64_t l3 = t.l3_address();
  CHECK(l3 != 0 && (l3 & 0x7FFF) == 0 && t.blocks() == 1);
  // 1 MiB across an L1 boundary of 16 MiB: two L1 tables under one L2 table.
  const uint64_t main = 0x00007F0000F80000ull, ccs = 0x0000000100200000ull;
  const XeLpAuxFormat f = rgba8();
  CHECK(t.map(main, 0x100000, ccs, f, false) == MemStatus::Ok);
  CHECK(t.l2_tables() == 1 && t.l1_tables() == 2 && t.generation() == 0);
  for (uint64_t i = 0; i < 16; ++i) {
    const uint64_t want = aux_l1_entry(ccs + i * 256, f, false);
    CHECK(walk(mem, l3, main + i * 0x10000) == want);
    CHECK(walk(mem, l3, main + i * 0x10000 + 0xFFFF) == want);   // anywhere in the page
    CHECK(t.entry(main + i * 0x10000).value_or(0) == want && t.references(main + i * 0x10000) == 1);
  }
  CHECK(walk(mem, l3, main - 0x10000) == 0 && walk(mem, l3, main + 0x100000) == 0);
  // Every table aligned as 9.4 requires.
  const uint64_t e3 = *mem.at(l3 + aux_l3_index(main) * 8);
  CHECK((e3 & 1) && ((e3 & ~1ull) & 0x7FFF) == 0);
  // The same content again: shared, counted.
  CHECK(t.map(main, 0x20000, ccs, f, false) == MemStatus::Ok && t.references(main) == 2 && t.references(main + 0x10000) == 2);
  // Different content over a valid entry: refused, nothing changed (not even the steps before it).
  CHECK(t.map(main - 0x10000, 0x30000, 0x0000000200000000ull, f, false) == MemStatus::BadArgument);
  CHECK(walk(mem, l3, main - 0x10000) == 0 && t.references(main) == 2);
  XeLpAuxFormat chroma = f;
  CHECK(t.map(main, 0x10000, ccs, chroma, true) == MemStatus::BadArgument);
  // Arguments.
  CHECK(t.map(main + 0x1000, 0x10000, ccs, f, false) == MemStatus::BadArgument);
  CHECK(t.map(main, 0x18000, ccs, f, false) == MemStatus::BadArgument);
  CHECK(t.map(main, 0x10000, ccs + 0x80, f, false) == MemStatus::BadArgument);
  CHECK(t.map(main, 0, ccs, f, false) == MemStatus::BadArgument);
  CHECK(t.map(1ull << 48, 0x10000, ccs, f, false) == MemStatus::BadArgument);
  CHECK(t.map((1ull << 48) - 0x10000, 0x20000, ccs, f, false) == MemStatus::BadArgument);
  CHECK(t.map(0, 0x10000, (1ull << 48) - 0x100, f, false) == MemStatus::Ok);
  CHECK(t.map(0x10000, 0x20000, (1ull << 48) - 0x100, f, false) == MemStatus::BadArgument);
  XeLpAuxFormat badf{0x40, 0, AuxTiling::Y};
  CHECK(t.map(0, 0x10000, 0, badf, false) == MemStatus::BadArgument);
  // The very top of the space.
  CHECK(t.map((1ull << 48) - 0x10000, 0x10000, 0x1000, f, false) == MemStatus::Ok);
  CHECK(walk(mem, l3, (1ull << 48) - 1) == aux_l1_entry(0x1000, f, false));
}

static void test_unmap_generation() {
  DmaArena arena;
  FakeAuxMemory mem;
  XeLpAuxTable t(arena, mem);
  CHECK(t.initialize() == MemStatus::Ok);
  const uint64_t l3 = t.l3_address();
  const XeLpAuxFormat f = rgba8();
  const uint64_t a = 0x40000000ull;
  CHECK(t.map(a, 0x20000, 0x1000, f, false) == MemStatus::Ok && t.map(a, 0x10000, 0x1000, f, false) == MemStatus::Ok);
  CHECK(t.generation() == 0);
  // First unmap: one reference left on a, b invalid but keeps bits 63:1.
  CHECK(t.unmap(a, 0x20000) == MemStatus::Ok);
  CHECK(t.references(a) == 1 && (walk(mem, l3, a) & 1) == 1);
  const uint64_t b_old = aux_l1_entry(0x1100, f, false);
  CHECK(walk(mem, l3, a + 0x10000) == (b_old & ~1ull) && t.references(a + 0x10000) == 0);
  CHECK(t.generation() == 0);   // bits 63:1 are not all zero
  // Unmapping what is not mapped: refused and nothing changed.
  CHECK(t.unmap(a, 0x20000) == MemStatus::BadArgument && t.references(a) == 1);
  CHECK(t.unmap(0x80000000ull, 0x10000) == MemStatus::BadArgument);
  // The same content into the invalid entry: no new generation.
  CHECK(t.map(a + 0x10000, 0x10000, 0x1100, f, false) == MemStatus::Ok && t.generation() == 0);
  CHECK(t.unmap(a + 0x10000, 0x10000) == MemStatus::Ok && t.generation() == 0);
  // Other content into it: a context may still cache the old translation.
  CHECK(t.map(a + 0x10000, 0x10000, 0x9900, f, false) == MemStatus::Ok && t.generation() == 1);
  // An entry whose remaining bits are all zero after unmapping: CCS 0, format 0, bpp 16 (code 0), Ys.
  XeLpAuxFormat zero{0, 0, AuxTiling::Ys};
  const uint64_t c = 0x50000000ull;
  CHECK(t.map(c, 0x10000, 0, zero, false) == MemStatus::Ok && t.generation() == 1);
  CHECK(walk(mem, l3, c) == 1);
  CHECK(t.unmap(c, 0x10000) == MemStatus::Ok && t.generation() == 2);
  // Release: every valid entry in the range at once, whatever its count; the gaps ignored.
  CHECK(t.map(a, 0x10000, 0x1000, f, false) == MemStatus::Ok && t.references(a) == 2);
  CHECK(t.release(a - 0x100000, 0x400000) == MemStatus::Ok);
  CHECK(t.references(a) == 0 && t.references(a + 0x10000) == 0 && (walk(mem, l3, a) & 1) == 0 && (walk(mem, l3, a + 0x10000) & 1) == 0);
  CHECK(t.generation() == 2);
  CHECK(t.release(a, 0x18000) == MemStatus::BadArgument);
  // Tables stay (9.4 step 4).
  CHECK(t.l1_tables() == 2 && t.l2_tables() == 1);
}

static void test_blocks_and_failures() {
  // Many L1 tables: blocks are added as they fill, and every table stays in its block.
  {
    DmaArena arena;
    FakeAuxMemory mem;
    XeLpAuxTable t(arena, mem);
    CHECK(t.initialize() == MemStatus::Ok);
    const XeLpAuxFormat f = rgba8();
    for (uint64_t i = 0; i < 200; ++i) CHECK(t.map(i << 24, 0x10000, i * 256, f, false) == MemStatus::Ok);   // a new L1 table each
    CHECK(t.l1_tables() == 200 && t.l2_tables() == 1);
    // 32 KiB L3 + 32 KiB L2 + 200 x 8 KiB = 1664 KiB: two blocks.
    CHECK(t.blocks() == 2);
    for (uint64_t i = 0; i < 200; ++i) CHECK(walk(mem, t.l3_address(), (i << 24) + 0x8000) == aux_l1_entry(i * 256, f, false));
  }
  CHECK(true);
  // The mapper failing, or giving a misaligned address.
  {
    DmaArena arena;
    FakeAuxMemory mem;
    mem.fail = true;
    {
      XeLpAuxTable t(arena, mem);
      CHECK(t.initialize() == MemStatus::Invalid && !t.ready());
    }
    CHECK(arena.live_device_allocations() == 0);
    mem.fail = false;
    mem.misalign = 0x1000;
    {
      XeLpAuxTable t(arena, mem);
      CHECK(t.initialize() == MemStatus::Invalid);
    }
    CHECK(arena.live_device_allocations() == 0 && mem.maps.empty() && mem.bad_unmaps == 0);
  }
  // Memory running out at every allocation of initialize() and of maps that need new tables and a new block: an error, no step mapped,
  // and retrying after memory is back gives the full mapping.
  const XeLpAuxFormat f = rgba8();
  for (uint32_t n = 0;; ++n) {
    DmaArena arena;
    FakeAuxMemory mem;
    MemStatus st = MemStatus::Ok;
    {
      XeLpAuxTable t(arena, mem);
      arena.fail_after(n);
      st = t.initialize();
      for (uint64_t i = 0; st == MemStatus::Ok && i < 130; ++i) st = t.map(i << 24, 0x20000, i * 512, f, false);
      if (st == MemStatus::Ok) st = t.map(0x7F0000000000ull, 0x2000000, 0x100000, f, false);   // a new L2 table and two L1 tables
      arena.clear_failures();
      if (st != MemStatus::Ok) {
        CHECK(st == MemStatus::OutOfMemory);
        // Nothing half-mapped: any entry that is valid belongs to a map call that returned Ok, and that one is whole.
        if (t.ready()) {
          for (uint64_t i = 0; i < 130; ++i) {
            const bool first = (walk(mem, t.l3_address(), i << 24) & 1) != 0, second = (walk(mem, t.l3_address(), (i << 24) + 0x10000) & 1) != 0;
            CHECK(first == second);
          }
          CHECK((walk(mem, t.l3_address(), 0x7F0000000000ull) & 1) == 0 && (walk(mem, t.l3_address(), 0x7F0001FF0000ull) & 1) == 0);
          if (t.initialize() == MemStatus::Ok) CHECK(t.map(0x7F0000000000ull, 0x2000000, 0x100000, f, false) == MemStatus::Ok);
          CHECK((walk(mem, t.l3_address(), 0x7F0001FF0000ull) & 1) == 1);
        }
      }
    }
    CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0 && mem.maps.empty() && mem.bad_unmaps == 0);
    if (st == MemStatus::Ok) break;
    if (n > 200) {
      CHECK(false);
      break;
    }
  }
}

namespace {

struct ThreadArgs {
  XeLpAuxTable* table;
  uint32_t id;
  int failures;
};

void* thread_main(void* p) {
  ThreadArgs* a = static_cast<ThreadArgs*>(p);
  XeLpAuxFormat f{0x0a, 4, AuxTiling::Y};
  const uint64_t shared = 0x10000000ull;
  for (uint32_t round = 0; round < 200; ++round) {
    // Its own range, a new L1 table now and then.
    const uint64_t own = (uint64_t{a->id + 1} << 36) | (uint64_t{round % 8} << 24);
    if (a->table->map(own, 0x40000, (uint64_t{a->id} << 32) | (round * 0x1000ull), f, false) != MemStatus::Ok) ++a->failures;
    // A range every thread shares, with the same content.
    if (a->table->map(shared, 0x10000, 0x8000, f, false) != MemStatus::Ok) ++a->failures;
    if (a->table->unmap(shared, 0x10000) != MemStatus::Ok) ++a->failures;
    if (a->table->unmap(own, 0x40000) != MemStatus::Ok) ++a->failures;
  }
  return nullptr;
}

}  // namespace

static void test_threads() {
  DmaArena arena;
  FakeAuxMemory mem;
  XeLpAuxTable t(arena, mem);
  CHECK(t.initialize() == MemStatus::Ok);
  XeLpAuxFormat f{0x0a, 4, AuxTiling::Y};
  CHECK(t.map(0x10000000ull, 0x10000, 0x8000, f, false) == MemStatus::Ok);   // held across the run so the shared entry stays valid
  constexpr uint32_t kThreads = 6;
  pthread_t threads[kThreads];
  ThreadArgs args[kThreads];
  for (uint32_t i = 0; i < kThreads; ++i) {
    args[i] = {&t, i, 0};
    CHECK(pthread_create(&threads[i], nullptr, thread_main, &args[i]) == 0);
  }
  for (uint32_t i = 0; i < kThreads; ++i) pthread_join(threads[i], nullptr);
  for (const ThreadArgs& a : args) CHECK(a.failures == 0);
  CHECK(t.references(0x10000000ull) == 1);
  CHECK(t.l2_tables() == 1 + kThreads && t.l1_tables() == 1 + kThreads * 8);
  for (uint32_t i = 0; i < kThreads; ++i)
    for (uint32_t r = 0; r < 8; ++r) CHECK(t.references((uint64_t{i + 1} << 36) | (uint64_t{r} << 24)) == 0);
}

int main() {
  test_encoding();
  test_placement();
  test_map_walk();
  test_unmap_generation();
  test_blocks_and_failures();
  test_threads();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpAuxTableTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelXeLpAuxTableTest: all passed\n");
  return 0;
}
