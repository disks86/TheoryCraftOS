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

// Instance memory and the BARs against docs/Hardware/Nvidia/NV50Tesla.md 6, 7.1 steps 9-10, 9.2 and 9.4: the register sequence (0x1700,
// the remap words, 0x1704 twice, 0x170c, 0x1708, the write-path flush, the BAR TLB flush) on G80 and G84 layouts, the BAR block's page
// directory and DMA objects read back from the VRAM model, the BAR3 aperture resolved through the tables by an independent walker
// (FakeNv50Vram), objects written through PRAMIN and BAR3 landing in VRAM, BAR1 mappings with kinds and 64 KiB pages, the stolen-memory
// aperture on MCP77, every configuration rule, missing windows, flush and TLB timeouts, a dead device, heap exhaustion, and allocation
// failure at every index with everything given back.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNv50Check.hpp"
#include "FakeNv50Vram.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Instmem.hpp"

using namespace hardware::nv_nv50;
namespace mf = hardware::nv_memfifo;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nv50test::FakeNv50Vram;
using Writes = std::vector<RegisterModel::Write>;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kHeap = 32 * kMiB;
constexpr uint64_t kHeapBytes = 4 * kMiB;
constexpr uint64_t kBar1 = 256 * kMiB;
constexpr uint64_t kBar3 = 16 * kMiB;

mf::NvMemFifoChip memfifo(uint16_t chipset) {
  mf::NvMemFifoChip c;
  if (!mf::nvmf_describe_chip(chipset, &c)) ++nv50test::g_failed;
  return c;
}

Nv50InstmemConfig config() {
  Nv50InstmemConfig c;
  c.heap_address = kHeap;
  c.heap_bytes = kHeapBytes;
  c.bar1_bytes = kBar1;
  c.bar3_bytes = kBar3;
  return c;
}

struct Rig {
  explicit Rig(uint16_t chipset, uint64_t vram_bytes = 64 * kMiB)
      : chip(memfifo(chipset)), bar0("bar0", 0x1000000), vram(bar0, vram_bytes, chipset == 0x50),
        instmem(arena, chip, bar0, time, vram) {
    bar0.define(0x100c80).self_clearing(1);
    vram.bar3_bytes = kHeapBytes;
  }
  DmaArena arena;
  mf::NvMemFifoChip chip;
  RegisterModel bar0;
  FakeDriverTime time;
  FakeNv50Vram vram;
  Nv50Instmem instmem;
};

uint32_t bar_flush_register(uint16_t chipset) { return chipset == 0x50 ? 0x00330c : 0x070000; }

void check_started(Rig& r, uint16_t chipset) {
  const uint32_t pd = chipset == 0x50 ? 0x1400 : 0x200;
  CHECK(r.instmem.ready());
  const Nv50Object& block = r.instmem.bar_block();
  CHECK(block.address == kHeap);                                   // the first object of the bootstrap area
  CHECK(r.bar0.writes().front().offset == 0x1700 && r.bar0.writes().front().value == (kHeap >> 16));
  const uint32_t b = static_cast<uint32_t>(block.address >> 12);
  const uint32_t dma1 = r.instmem.bar1_dma_offset(), dma3 = r.instmem.bar3_dma_offset();
  CHECK(dma1 == pd + 0x4000 && dma3 == dma1 + 0x20);
  Writes want;
  for (uint32_t i = 0; i < 8; ++i) want.push_back({0x1900 + 4 * i, 0});
  want.push_back({0x1704, b});
  want.push_back({0x1704, 0x40000000u | b});
  want.push_back({0x170c, 0x80000000u | (dma3 >> 4)});
  want.push_back({0x1708, 0x80000000u | (dma1 >> 4)});
  want.push_back({bar_flush_register(chipset), 1});
  want.push_back({0x100c80, (6u << 16) | 1});
  CHECK(r.bar0.wrote_in_order(want));
  // The two DMA objects (9.4 step 4).
  const uint64_t o1 = block.address + dma1, o3 = block.address + dma3;
  CHECK(r.vram.read32(o1) == 0x7fc00000u && r.vram.read32(o1 + 4) == kBar1 - 1 && r.vram.read32(o1 + 8) == 0 && r.vram.read32(o1 + 12) == 0);
  CHECK(r.vram.read32(o3) == 0x7fc00000u && r.vram.read32(o3 + 4) == static_cast<uint32_t>(0x100000000ull + kBar3 - 1));
  CHECK(r.vram.read32(o3 + 8) == 0 && r.vram.read32(o3 + 12) == ((1u << 24) | 1u));
  CHECK(r.vram.read32(o1 + 16) == 0 && r.vram.read32(o1 + 20) == 0);
  // The page directory: BAR1 in PDE 0, BAR3 in PDE 8, every other entry unused (0xdeadcafe00000000).
  for (uint32_t i = 0; i < 2048; ++i) {
    const uint64_t pde = r.vram.read64(block.address + pd + 8 * i);
    if (i == 8) CHECK((pde & 3) == 3 && ((pde >> 5) & 3) == 3);    // 4 KiB pages, a sixteenth table (32 MiB covers 16 MiB)
    else if (i != 0 && pde != 0xdeadcafe00000000ull) {
      CHECK(pde == 0xdeadcafe00000000ull);
      break;
    }
  }
  // BAR3 maps the heap linearly; the model's own walk agrees.
  for (uint64_t offset : {uint64_t{0}, uint64_t{0x1000}, kMiB, kHeapBytes - 0x1000}) {
    const auto pa = r.vram.translate(block.address, 0x100000000ull + offset + 0x123);
    CHECK(pa.has_value() && *pa == kHeap + offset + 0x123);
  }
  CHECK(!r.vram.translate(block.address, 0x100000000ull + kHeapBytes).has_value());   // the rest of BAR3 is not mapped
  CHECK(r.vram.violations == 0);
}

void start_g84_and_g80() {
  for (uint16_t chipset : {uint16_t{0x50}, uint16_t{0x94}, uint16_t{0xa3}}) {
    Rig r(chipset);
    CHECK(r.instmem.start(config()) == Nv50InstmemStatus::Ok);
    check_started(r, chipset);
    CHECK(r.bar0.violations().empty());
    // An object after start comes from above the bootstrap area and is written through BAR3 into VRAM.
    const Optional<Nv50Object> object = r.instmem.allocate(0x10000, 0x1000);
    CHECK(object.has_value() && object.value().address >= kHeap + kMiB && (object.value().address & 0xfff) == 0);
    if (object.has_value()) {
      CHECK(mf::nvmf_store32(object.value().view, 0x40, 0x12345678));
      CHECK(r.vram.read32(object.value().address + 0x40) == 0x12345678);
      CHECK(r.vram.read32(object.value().address) == 0);           // zeroed (the model fills VRAM with 0xa5)
      CHECK(r.instmem.release(object.value()));
      CHECK(!r.instmem.release(object.value()));                   // twice is refused
    }
    const uint64_t heap_live = r.arena.live_heap_allocations();
    CHECK(heap_live > 0);
    r.bar0.clear_log();
    r.instmem.stop();
    CHECK(r.bar0.wrote_exactly({{0x170c, 0}, {0x1708, 0}}));
    CHECK(!r.instmem.ready() && r.instmem.allocation_count() == 0);
    CHECK(r.arena.live_heap_allocations() == 0);
    CHECK(!r.instmem.allocate(16, 16).has_value());                // nothing after stop
  }
}

void bar1_mappings() {
  Rig r(0x94);
  CHECK(r.instmem.start(config()) == Nv50InstmemStatus::Ok);
  const uint64_t block = r.instmem.bar_block().address;
  const uint32_t flushes = static_cast<uint32_t>(r.bar0.writes_to(0x100c80).size());
  // A tiled buffer with 64 KiB pages and kind 0x70 (9.5).
  const Optional<uint64_t> a = r.instmem.bar1_map(8 * kMiB, kMiB, 0x70, 16);
  CHECK(a.has_value());
  if (a.has_value()) {
    CHECK((a.value() & 0xffff) == 0 && a.value() + kMiB <= kBar1);
    const auto pa = r.vram.translate(block, a.value() + 0x12345);
    CHECK(pa.has_value() && *pa == 8 * kMiB + 0x12345);
    const uint64_t pte = r.vram.pte(block, a.value());
    CHECK(((pte >> 40) & 0x7f) == 0x70 && ((pte >> 4) & 3) == 0);
  }
  CHECK(r.bar0.writes_to(0x100c80).size() == flushes + 1 && r.bar0.writes_to(0x100c80).back() == ((6u << 16) | 1));
  // A linear buffer next to it. A PDE has one page size (9.2) and BAR1 is one PDE, so 4 KiB pages are refused while 64 KiB ones are
  // mapped.
  CHECK(!r.instmem.bar1_map(12 * kMiB, 0x3000, 0, 12).has_value());
  const Optional<uint64_t> b = r.instmem.bar1_map(12 * kMiB, 0x30000, 0, 16);
  CHECK(b.has_value() && (!a.has_value() || b.value() != a.value()));
  if (b.has_value()) {
    const auto pa = r.vram.translate(block, b.value() + 0x22004);
    CHECK(pa.has_value() && *pa == 12 * kMiB + 0x22004);
    CHECK(((r.vram.pte(block, b.value()) >> 40) & 0x7f) == 0);
  }
  // Malformed requests.
  CHECK(!r.instmem.bar1_map(8 * kMiB + 0x1000, kMiB, 0x70, 16).has_value());   // not 64 KiB aligned
  CHECK(!r.instmem.bar1_map(8 * kMiB, 0x1800, 0, 12).has_value());             // not a whole page
  CHECK(!r.instmem.bar1_map(8 * kMiB, kMiB, 0, 14).has_value());               // no 16 KiB BAR1 pages here
  CHECK(!r.instmem.bar1_map(8 * kMiB, kMiB, 0x01, 12).has_value());            // an invalid kind (9.5)
  CHECK(!r.instmem.bar1_map(0, kBar1 + 0x10000, 0, 16).has_value());           // larger than BAR1
  // Unmap.
  if (a.has_value()) {
    CHECK(r.instmem.bar1_unmap(a.value()));
    CHECK(!r.vram.translate(block, a.value()).has_value());
    CHECK(!r.instmem.bar1_unmap(a.value()));
  }
  // A BAR TLB flush that never ends: the mapping is taken back.
  r.bar0.define(0x100c80).self_clearing(0).reset_value(1).read_only(1);
  CHECK(!r.instmem.bar1_map(16 * kMiB, 0x10000, 0, 16).has_value());
  r.instmem.stop();
  CHECK(r.arena.live_heap_allocations() == 0);
}

void stolen_memory() {
  // MCP77: the heap is in stolen memory, the BAR3 PTEs point at system memory (aperture 3) at base + offset (9.1, 9.2).
  Rig r(0xaa);
  r.vram.stolen_base = 0x40000000;
  Nv50InstmemConfig c = config();
  c.stolen_base = 0x40000000;
  CHECK(r.instmem.start(c) == Nv50InstmemStatus::Ok);
  const uint64_t block = r.instmem.bar_block().address;
  const uint64_t pte = r.vram.pte(block, 0x100000000ull);
  CHECK((pte & 1) == 1 && ((pte >> 4) & 3) == 3);
  const auto pa = r.vram.translate(block, 0x100000000ull + 0x5000);
  CHECK(pa.has_value() && *pa == 0x40000000ull + kHeap + 0x5000);
  CHECK(r.vram.violations == 0);
  // A stolen base on a discrete chip is refused.
  Rig d(0x94);
  CHECK(d.instmem.start(c) == Nv50InstmemStatus::BadArgument);
  CHECK(d.bar0.writes().empty());
}

void configuration_rules() {
  const Nv50InstmemConfig good = config();
  std::vector<Nv50InstmemConfig> bad;
  for (int i = 0; i < 10; ++i) bad.push_back(good);
  bad[0].heap_address += 0x10000;      // not 1 MiB aligned
  bad[1].heap_bytes = kMiB;            // no room past the bootstrap area
  bad[2].heap_bytes += 0x1000;         // not whole 64 KiB units
  bad[3].heap_bytes = 32 * kMiB;       // more than BAR3
  bad[4].bar1_bytes = 0;
  bad[5].bar1_bytes = 0x1800;
  bad[6].bar1_bytes = 8ull << 30;      // BAR1 would reach BAR3's space
  bad[7].bar3_bytes = kBar3 + 0x800;
  bad[8].heap_address = (1ull << 40) - kMiB;   // past 2^40
  bad[9].stolen_base = 0x1000;         // a discrete chip
  for (const Nv50InstmemConfig& c : bad) {
    Rig r(0x94);
    CHECK(r.instmem.start(c) == Nv50InstmemStatus::BadArgument);
    CHECK(r.bar0.writes().empty());
    CHECK(!r.instmem.ready());
  }
  {   // A chip outside the family.
    DmaArena arena;
    RegisterModel bar0("bar0", 0x1000000);
    FakeDriverTime time;
    FakeNv50Vram vram(bar0, 64 * kMiB, false);
    Nv50Instmem instmem(arena, memfifo(0xc0), bar0, time, vram);
    CHECK(instmem.start(good) == Nv50InstmemStatus::BadArgument);
  }
  {   // Starting twice.
    Rig r(0x94);
    CHECK(r.instmem.start(good) == Nv50InstmemStatus::Ok);
    CHECK(r.instmem.start(good) == Nv50InstmemStatus::BadArgument);
    CHECK(r.instmem.ready());
  }
  CHECK(nv50_instmem_default_bytes(256 * kMiB) == 32 * kMiB);
  CHECK(nv50_instmem_default_bytes(16 * kMiB + 0x8000) == 16 * kMiB);
}

void windows_and_timeouts() {
  {   // No PRAMIN window: nothing but 0x1700 was written.
    Rig r(0x94);
    r.vram.refuse_pramin = true;
    CHECK(r.instmem.start(config()) == Nv50InstmemStatus::NoWindow);
    CHECK(r.bar0.writes_to(0x1704).empty() && r.arena.live_heap_allocations() == 0 && !r.instmem.ready());
  }
  {   // No BAR3 aperture: the BAR registers are written and then disabled again.
    Rig r(0x94);
    r.vram.refuse_bar3 = true;
    CHECK(r.instmem.start(config()) == Nv50InstmemStatus::NoWindow);
    const Writes w = r.bar0.writes();
    CHECK(w.size() >= 2 && w[w.size() - 2].offset == 0x170c && w[w.size() - 2].value == 0 && w.back().offset == 0x1708 && w.back().value == 0);
    CHECK(r.arena.live_heap_allocations() == 0 && r.instmem.allocation_count() == 0);
  }
  {   // The BAR3 aperture shows something else than the heap (a wrong mapping would be caught here).
    Rig r(0x94);
    r.vram.bar3_bytes = kHeapBytes + 0x1000;   // one page further than the unit maps
    CHECK(r.instmem.start(config()) == Nv50InstmemStatus::NoWindow);
    CHECK(r.vram.violations == 1);
  }
  {   // The BAR TLB flush never finishes.
    Rig r(0x94);
    r.bar0.define(0x100c80).self_clearing(0).reset_value(1).read_only(1);
    CHECK(r.instmem.start(config()) == Nv50InstmemStatus::Timeout);
    CHECK(r.time.total_delay_us() >= 2'000'000);
    CHECK(r.bar0.writes().back().offset == 0x1708 && r.bar0.writes().back().value == 0);
    CHECK(r.arena.live_heap_allocations() == 0);
  }
  for (uint16_t chipset : {uint16_t{0x50}, uint16_t{0x94}}) {   // The BAR write-path flush stays busy (bit 1).
    Rig r(chipset);
    r.bar0.define(bar_flush_register(chipset)).reset_value(2).read_only(2);
    CHECK(r.instmem.start(config()) == Nv50InstmemStatus::Timeout);
    CHECK(!r.instmem.ready() && r.arena.live_heap_allocations() == 0);
  }
  {   // A dead device: every poll reads all-ones.
    Rig r(0x94);
    r.bar0.set_dead(true);
    const Nv50InstmemStatus s = r.instmem.start(config());
    CHECK(s == Nv50InstmemStatus::Timeout || s == Nv50InstmemStatus::NoDevice || s == Nv50InstmemStatus::NoWindow);
    CHECK(!r.instmem.ready() && r.arena.live_heap_allocations() == 0);
  }
}

void heap_use() {
  Rig r(0x94);
  CHECK(r.instmem.start(config()) == Nv50InstmemStatus::Ok);
  const uint32_t base = r.instmem.allocation_count();
  // Malformed requests.
  CHECK(!r.instmem.allocate(0, 16).has_value());
  CHECK(!r.instmem.allocate(16, 24).has_value());
  CHECK(!r.instmem.allocate(16, 8).has_value());
  CHECK(!r.instmem.allocate(16, 0x20000).has_value());
  CHECK(!r.instmem.allocate(kHeapBytes + 1, 16).has_value());
  // Fill the heap with 64 KiB blocks; the last ones come from what is left of the bootstrap area.
  std::vector<Nv50Object> blocks;
  for (;;) {
    const Optional<Nv50Object> o = r.instmem.allocate(0x10000, 0x10000);
    if (!o.has_value()) break;
    blocks.push_back(o.value());
    if (blocks.size() > 100) break;
  }
  CHECK(blocks.size() > 40 && blocks.size() < 64);   // 3 MiB above the bootstrap area plus its free part
  bool some_in_boot = false;
  for (const Nv50Object& o : blocks) some_in_boot |= o.address < kHeap + kMiB;
  CHECK(some_in_boot);
  for (const Nv50Object& o : blocks) {   // every view reaches the right VRAM
    CHECK(mf::nvmf_store32(o.view, 0, static_cast<uint32_t>(o.address)));
    CHECK(r.vram.read32(o.address) == static_cast<uint32_t>(o.address));
  }
  CHECK(r.instmem.allocation_count() == base + blocks.size());
  CHECK(r.instmem.release(blocks.back()));
  CHECK(r.instmem.allocate(0x10000, 0x10000).has_value());
  Nv50Object foreign;
  foreign.address = 0x1000;
  foreign.bytes = 16;
  CHECK(!r.instmem.release(foreign));
}

void allocation_failures() {
  // Every heap allocation of start() failing in turn, until it succeeds; nothing is left behind.
  bool done = false;
  for (uint32_t n = 0; n < 200 && !done; ++n) {
    Rig r(0x94);
    r.arena.fail_after(n);
    const Nv50InstmemStatus s = r.instmem.start(config());
    if (s == Nv50InstmemStatus::Ok) {
      done = true;
      r.arena.clear_failures();
      r.instmem.stop();
    } else {
      CHECK(s == Nv50InstmemStatus::OutOfMemory || s == Nv50InstmemStatus::MapFailed || s == Nv50InstmemStatus::BadArgument);
      CHECK(!r.instmem.ready());
    }
    CHECK(r.arena.live_heap_allocations() == 0);
  }
  CHECK(done);
}

}  // namespace

int main() {
  start_g84_and_g80();
  bar1_mappings();
  stolen_memory();
  configuration_rules();
  windows_and_timeouts();
  heap_use();
  allocation_failures();
  return nv50test::report("Nv50InstmemTest");
}
