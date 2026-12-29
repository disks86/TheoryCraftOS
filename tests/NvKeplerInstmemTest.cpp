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

// Kepler instance memory and the BARs against docs/Hardware/Nvidia/NVE0Kepler.md 5.2, 6, 7.4 step 5, 9.2, 9.4 and 9.5: the register
// sequence (0x001700, the BAR2 binding with its two flushes, the BAR TLB invalidate 0x100cb8 / 0x100cbc = 0x80000005, the same for BAR1),
// the BAR2 aperture resolved through the tables by an independent walker (FakeNvKeplerVram) for both big-page sizes, objects written
// through PRAMIN and BAR2 landing in VRAM, BAR1 mappings with 4 KiB pages and the compressed-kind fallback, every configuration
// rule, missing windows, flush and invalidate timeouts, a dead device, heap exhaustion, and stop() giving everything back. Suspend and
// resume (15.8 step 3): the heap saved through BAR2 and the bootstrap area through PRAMIN, both bindings cleared, the VRAM wiped as a
// power loss would, then everything restored in the order that makes BAR2 work again (bootstrap area, BAR2, the rest, BAR1); the
// discarded objects zeroed; every refusal and failure leaving the instance memory running or suspended as documented.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPageFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerInstmem.hpp"

using namespace hardware::nv_kepler;
namespace mf = hardware::nv_memfifo;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvktest::FakeNvKeplerVram;
using Writes = std::vector<RegisterModel::Write>;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kHeap = 32 * kMiB;
constexpr uint64_t kHeapBytes = 4 * kMiB;
constexpr uint64_t kBar1 = 64 * kMiB;
constexpr uint64_t kBar2 = 16 * kMiB;

NvKeplerInstmemConfig config(bool big64 = false) {
  NvKeplerInstmemConfig c;
  c.heap_address = kHeap;
  c.heap_bytes = kHeapBytes;
  c.bar1_bytes = kBar1;
  c.bar2_bytes = kBar2;
  c.big_page_64k = big64;
  return c;
}

struct Rig {
  explicit Rig(uint16_t chipset, bool big64 = false)
      : chip(nvktest::chip(chipset)), bar0("bar0", nvktest::kBar0Bytes), vram(bar0, 64 * kMiB, kBar1, big64 ? 16 : 17),
        instmem(arena, chip, bar0, time, vram) {
    bar0.poke(0x100c80, 0x00ff8000u);   // 9.5: a flush slot free (23:16), the queue empty (bit 15)
    vram.bar2_bytes = kHeapBytes;
  }
  DmaArena arena;
  NvKeplerChip chip;
  RegisterModel bar0;
  FakeDriverTime time;
  FakeNvKeplerVram vram;
  NvKeplerInstmem instmem;
};

uint64_t pd_of(Rig& r, const NvKeplerObject& block) { return r.vram.directory_of_block(block.address); }

void start_and_stop() {
  for (uint16_t chipset : {uint16_t{0xe4}, uint16_t{0xf0}, uint16_t{0x108}}) {
    for (bool big64 : {false, true}) {
      Rig r(chipset, big64);
      CHECK(r.instmem.start(config(big64)) == NvKeplerStatus::Ok);
      CHECK(r.instmem.ready());
      const NvKeplerObject& b2 = r.instmem.bar2_block();
      const NvKeplerObject& b1 = r.instmem.bar1_block();
      CHECK(b2.address == kHeap);                                        // the first object of the bootstrap area
      CHECK(b1.address >= kHeap + kMiB && (b1.address & 0xfff) == 0);    // from the heap, through BAR2
      const uint64_t pd2 = pd_of(r, b2), pd1 = pd_of(r, b1);
      CHECK(pd2 >= kHeap && pd2 < kHeap + kMiB);                          // BAR2's tables in the bootstrap area
      CHECK(pd1 >= kHeap + kMiB);
      // 7.4 step 5 and 9.5, in order.
      const Writes want = {{0x001700, kHeap >> 16},
                           {0x001714, 0x80000000u | static_cast<uint32_t>(b2.address >> 12)},
                           {0x070000, 1},
                           {0x070000, 1},
                           {0x100cb8, static_cast<uint32_t>(pd2 >> 8)},
                           {0x100cbc, 0x80000005u},
                           {0x001704, 0x80000000u | static_cast<uint32_t>(b1.address >> 12)},
                           {0x070000, 1},
                           {0x070000, 1},
                           {0x100cb8, static_cast<uint32_t>(pd1 >> 8)},
                           {0x100cbc, 0x80000005u}};
      CHECK(r.bar0.wrote_in_order(want));
      CHECK(r.bar0.writes().front().offset == 0x001700);
      // 9.4: the limits are the BAR sizes - 1.
      CHECK(r.vram.limit_of_block(b2.address) == kBar2 - 1 && r.vram.limit_of_block(b1.address) == kBar1 - 1);
      // BAR2 maps the heap linearly with 4 KiB VRAM pages of kind 0; the model's own walk agrees.
      for (uint64_t offset : {uint64_t{0}, uint64_t{0x1000}, kMiB, kHeapBytes - 0x1000}) {
        const auto pte = r.vram.translate(pd2, offset + 0x123);
        CHECK(pte.has_value() && pte->physical == kHeap + offset + 0x123 && pte->page_shift == 12 && pte->aperture == 0 && pte->kind == 0);
      }
      CHECK(!r.vram.translate(pd2, kHeapBytes).has_value());   // the rest of BAR2 is not mapped
      CHECK(r.vram.violations == 0);
      CHECK(r.bar0.violations().empty());
      // An object written through BAR2 lands in VRAM, zeroed first (the model fills VRAM with 0xa5).
      const Optional<NvKeplerObject> o = r.instmem.allocate(0x2000, 0x1000);
      CHECK(o.has_value() && o.value().address >= kHeap + kMiB);
      if (o.has_value()) {
        CHECK(r.vram.read32(o.value().address + 4) == 0);
        CHECK(mf::nvmf_store32(o.value().view, 0x40, 0x12345678));
        CHECK(r.vram.read32(o.value().address + 0x40) == 0x12345678);
        CHECK(r.instmem.release(o.value()));
        CHECK(!r.instmem.release(o.value()));
      }
      CHECK(r.instmem.flush() == NvKeplerStatus::Ok);
      r.bar0.clear_log();
      r.instmem.stop();
      // Unbound again (bit 31 clear) with the bind waits, BAR1 first.
      CHECK(r.bar0.writes_to(0x001704).size() == 1 && (r.bar0.peek(0x001704) & 0x80000000u) == 0);
      CHECK(r.bar0.writes_to(0x001714).size() == 1 && (r.bar0.peek(0x001714) & 0x80000000u) == 0);
      CHECK(!r.instmem.ready() && r.instmem.allocation_count() == 0);
      CHECK(r.arena.live_heap_allocations() == 0);
      CHECK(!r.instmem.allocate(16, 16).has_value());
      CHECK(r.instmem.flush() == NvKeplerStatus::BadState);
    }
  }
}

void bar1_mappings() {
  Rig r(0xe4);
  CHECK(r.instmem.start(config()) == NvKeplerStatus::Ok);
  const uint64_t pd1 = pd_of(r, r.instmem.bar1_block());
  // 4 KiB pages, kind 0.
  const Optional<uint64_t> a = r.instmem.bar1_map(8 * kMiB, 0x3000, 0);
  CHECK(a.has_value());
  if (a.has_value()) {
    const auto pte = r.vram.translate(pd1, a.value() + 0x2004);
    CHECK(pte.has_value() && pte->physical == 8 * kMiB + 0x2004 && pte->page_shift == 12 && pte->kind == 0);
    CHECK(r.bar0.writes_to(0x100cbc).back() == 0x80000005u && r.bar0.writes_to(0x100cb8).back() == static_cast<uint32_t>(pd1 >> 8));
  }
  // A compressed kind: BAR1 has no tags, so the PTE carries the uncompressed kind (9.3).
  uint8_t compressed = 0;
  for (uint32_t k = 1; k < 0xff; ++k) {
    if (mf::nvmf_kind_compressed(r.instmem.memfifo(), static_cast<uint8_t>(k))) {
      compressed = static_cast<uint8_t>(k);
      break;
    }
  }
  CHECK(compressed != 0);
  const Optional<uint64_t> b = r.instmem.bar1_map(16 * kMiB, 0x40000, compressed);
  CHECK(b.has_value());
  if (b.has_value()) {
    const auto pte = r.vram.translate(pd1, b.value() + 0x21000);
    CHECK(pte.has_value() && pte->physical == 16 * kMiB + 0x21000 && pte->page_shift == 12);
    CHECK(pte.has_value() && pte->kind != compressed && pte->comptag == 0 && !mf::nvmf_kind_compressed(r.instmem.memfifo(), pte->kind));
  }
  // The first mapping still translates.
  if (a.has_value()) CHECK(r.vram.translate(pd1, a.value()).has_value());
  // Malformed requests.
  CHECK(!r.instmem.bar1_map(8 * kMiB + 0x800, 0x1000, 0).has_value());   // not page aligned
  CHECK(!r.instmem.bar1_map(8 * kMiB, 0x1800, 0).has_value());           // not a whole page
  CHECK(!r.instmem.bar1_map(0, kBar1 + 0x1000, 0).has_value());          // larger than BAR1
  CHECK(!r.instmem.bar1_map(8 * kMiB, 0, 0).has_value());
  // Unmap.
  if (a.has_value()) {
    CHECK(r.instmem.bar1_unmap(a.value()));
    CHECK(!r.vram.translate(pd1, a.value()).has_value());
    CHECK(!r.instmem.bar1_unmap(a.value()));
  }
  // The view of BAR1.
  CHECK(r.instmem.bar1_view(0x1000, 0x200).has_value());
  CHECK(!r.instmem.bar1_view(kBar1 - 0x100, 0x200).has_value());
  // An invalidate that never finishes: the mapping is taken back.
  r.bar0.define(0x100c80).read_only().reset_value(0x00ff0000u);
  CHECK(!r.instmem.bar1_map(24 * kMiB, 0x1000, 0).has_value());
  r.instmem.stop();
  CHECK(r.arena.live_heap_allocations() == 0);
}

void configuration_rules() {
  const NvKeplerInstmemConfig good = config();
  std::vector<NvKeplerInstmemConfig> bad;
  for (int i = 0; i < 9; ++i) bad.push_back(good);
  bad[0].heap_address += 0x10000;            // not 1 MiB aligned
  bad[1].heap_bytes = kMiB;                  // no room past the bootstrap area
  bad[2].heap_bytes += 0x1000;               // not whole 64 KiB units
  bad[3].heap_bytes = 32 * kMiB;             // more than BAR2
  bad[4].bar1_bytes = 0;
  bad[5].bar1_bytes = 0x1800;
  bad[6].bar2_bytes = kBar2 + 0x1000;
  bad[7].heap_address = (1ull << 40) - kMiB;   // past 2^40
  bad[8].halve_bar2 = true;                  // half of BAR2 (8 MiB) still holds the heap: this one is fine ...
  bad[8].heap_bytes = 12 * kMiB;             // ... but not a 12 MiB heap
  for (const NvKeplerInstmemConfig& c : bad) {
    Rig r(0xe4);
    CHECK(r.instmem.start(c) == NvKeplerStatus::BadArgument);
    CHECK(r.bar0.writes().empty());
    CHECK(!r.instmem.ready());
  }
  {
    Rig r(0xe4);
    NvKeplerInstmemConfig halved = good;
    halved.halve_bar2 = true;
    CHECK(r.instmem.start(halved) == NvKeplerStatus::Ok);
    CHECK(r.bar0.peek(0x001714) == (0xc0000000u | static_cast<uint32_t>(r.instmem.bar2_block().address >> 12)));   // bit 30
    CHECK(r.vram.limit_of_block(r.instmem.bar2_block().address) == kBar2 / 2 - 1);
    CHECK(r.instmem.start(good) == NvKeplerStatus::BadArgument);   // twice
    CHECK(r.instmem.ready());
  }
  {   // A chip this unit does not know.
    DmaArena arena;
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    FakeNvKeplerVram vram(bar0, 64 * kMiB, kBar1);
    NvKeplerInstmem instmem(arena, NvKeplerChip{}, bar0, time, vram);
    CHECK(instmem.start(good) == NvKeplerStatus::UnknownChip);
    CHECK(bar0.writes().empty());
  }
}

void windows_and_timeouts() {
  {   // No PRAMIN window: nothing but 0x001700 was written.
    Rig r(0xe4);
    r.vram.refuse_pramin = true;
    CHECK(r.instmem.start(config()) == NvKeplerStatus::Unsupported);
    CHECK(r.bar0.writes().size() == 1 && r.arena.live_heap_allocations() == 0 && !r.instmem.ready());
  }
  {   // No BAR2 aperture: BAR2 is bound and then unbound again.
    Rig r(0xe4);
    r.vram.refuse_bar2 = true;
    CHECK(r.instmem.start(config()) == NvKeplerStatus::Unsupported);
    CHECK(r.bar0.writes_to(0x001714).size() == 2 && (r.bar0.peek(0x001714) & 0x80000000u) == 0);
    CHECK(r.bar0.writes_to(0x001704).empty());
    CHECK(r.arena.live_heap_allocations() == 0 && !r.instmem.ready());
  }
  {   // The BAR flush never finishes.
    Rig r(0xe4);
    r.bar0.define(0x070000).read_only().reset_value(2);
    CHECK(r.instmem.start(config()) == NvKeplerStatus::Timeout);
    CHECK(!r.instmem.ready() && r.arena.live_heap_allocations() == 0);
  }
  {   // The BAR TLB invalidate never finds a free slot.
    Rig r(0xe4);
    r.bar0.define(0x100c80).read_only().reset_value(0);
    CHECK(r.instmem.start(config()) == NvKeplerStatus::Timeout);
    CHECK((r.bar0.peek(0x001714) & 0x80000000u) == 0 && !r.instmem.ready());
  }
  {   // A dead device answers all ones to the flush poll.
    Rig r(0xe4);
    r.bar0.set_dead(true);
    CHECK(r.instmem.start(config()) != NvKeplerStatus::Ok);
    CHECK(!r.instmem.ready() && r.arena.live_heap_allocations() == 0);
  }
}

void exhaustion() {
  Rig r(0xe4);
  CHECK(r.instmem.start(config()) == NvKeplerStatus::Ok);
  std::vector<NvKeplerObject> taken;
  for (;;) {
    const Optional<NvKeplerObject> o = r.instmem.allocate(0x40000, 0x1000);
    if (!o.has_value()) break;
    taken.push_back(o.value());
  }
  CHECK(!taken.empty() && taken.size() < kHeapBytes / 0x40000);
  CHECK(!r.instmem.allocate(kHeapBytes + 16, 16).has_value());
  CHECK(!r.instmem.allocate(16, 3).has_value());                 // not a power of two
  CHECK(!r.instmem.allocate(16, 0x20000).has_value());           // alignment past 64 KiB
  CHECK(!r.instmem.allocate(0, 16).has_value());
  for (const NvKeplerObject& o : taken) CHECK(r.instmem.release(o));
  CHECK(r.instmem.allocate(0x40000, 0x1000).has_value());
  r.instmem.stop();
  CHECK(r.arena.live_heap_allocations() == 0);
}

// Fills the heap's VRAM with junk, as a power loss leaves it.
void wipe(Rig& r) {
  for (uint64_t a = kHeap; a < kHeap + kHeapBytes; a += 4) r.vram.write32(a, 0xdeadbeef);
}

void suspend_and_resume() {
  for (uint16_t chipset : {uint16_t{0xe4}, uint16_t{0x108}}) {
    Rig r(chipset);
    CHECK(r.instmem.start(config()) == NvKeplerStatus::Ok);
    const uint64_t heap_before = r.arena.live_heap_allocations();
    const Optional<NvKeplerObject> kept = r.instmem.allocate(0x3000, 0x1000);
    const Optional<NvKeplerObject> lost = r.instmem.allocate(0x2000, 0x1000);
    const Optional<NvKeplerObject> small = r.instmem.allocate(0x40, 16);
    CHECK(kept.has_value() && lost.has_value() && small.has_value());
    if (!kept.has_value() || !lost.has_value() || !small.has_value()) return;
    for (uint32_t i = 0; i < 0x3000; i += 4) CHECK(mf::nvmf_store32(kept.value().view, i, 0x1000000u + i));
    for (uint32_t i = 0; i < 0x2000; i += 4) CHECK(mf::nvmf_store32(lost.value().view, i, 0x77777777u));
    CHECK(mf::nvmf_store32(small.value().view, 0x3c, 0xcafef00d));
    const uint32_t binding2 = static_cast<uint32_t>(r.bar0.peek(0x001714)), binding1 = static_cast<uint32_t>(r.bar0.peek(0x001704));
    const uint32_t boot_word = r.vram.read32(r.instmem.bar2_block().address + 0x200);
    const uint64_t pd1 = pd_of(r, r.instmem.bar1_block());

    r.bar0.clear_log();
    const NvKeplerObject discard[] = {lost.value()};
    CHECK(r.instmem.suspend(ArrayView<const NvKeplerObject>(discard, 1)) == NvKeplerStatus::Ok);
    CHECK(r.instmem.suspended() && !r.instmem.ready());
    CHECK(r.instmem.saved_bytes() == kHeapBytes - 0x2000);
    // A flush, BAR2 off, PRAMIN pointed at the heap, BAR1 off.
    CHECK(r.bar0.wrote_in_order({{0x070000, 1}, {0x001714, binding2 & 0x7fffffffu}, {0x001700, kHeap >> 16}, {0x001704, binding1 & 0x7fffffffu}}));
    CHECK((r.bar0.peek(0x001714) & 0x80000000u) == 0 && (r.bar0.peek(0x001704) & 0x80000000u) == 0);
    // Nothing is handed out while suspended, and suspend() is not repeated.
    CHECK(!r.instmem.allocate(0x1000, 0x1000).has_value() && !r.instmem.bar1_map(kHeap + kMiB, 0x1000, 0).has_value());
    CHECK(r.instmem.suspend(ArrayView<const NvKeplerObject>()) == NvKeplerStatus::BadState);

    wipe(r);
    r.bar0.clear_log();
    const int violations = r.vram.violations;
    CHECK(r.instmem.resume() == NvKeplerStatus::Ok);
    CHECK(r.vram.violations == violations);   // BAR2 resolved through the restored tables at the first try
    CHECK(!r.instmem.suspended() && r.instmem.ready() && r.instmem.saved_bytes() == 0);
    CHECK(r.bar0.wrote_in_order({{0x001700, kHeap >> 16}, {0x001714, binding2}, {0x070000, 1}, {0x001704, binding1}}));
    CHECK(r.bar0.writes().front().offset == 0x001700);
    CHECK(r.vram.read32(r.instmem.bar2_block().address + 0x200) == boot_word && pd_of(r, r.instmem.bar1_block()) == pd1);
    bool same = true;
    for (uint32_t i = 0; i < 0x3000; i += 4) same = same && r.vram.read32(kept.value().address + i) == 0x1000000u + i;
    CHECK(same);
    CHECK(r.vram.read32(small.value().address + 0x3c) == 0xcafef00d);
    bool zeroed = true;
    for (uint32_t i = 0; i < 0x2000; i += 4) zeroed = zeroed && r.vram.read32(lost.value().address + i) == 0;
    CHECK(zeroed);
    // The BAR1 tables are back: a new mapping works and lands where it should.
    const Optional<uint64_t> bar1 = r.instmem.bar1_map(kept.value().address, 0x1000, 0);
    CHECK(bar1.has_value());
    if (bar1.has_value()) {
      const auto pte = r.vram.translate(pd1, bar1.value());
      CHECK(pte.has_value() && pte->physical == kept.value().address);
    }
    CHECK(r.instmem.resume() == NvKeplerStatus::BadState);
    CHECK(r.arena.live_heap_allocations() == heap_before);   // the saved copy is given back
    r.instmem.stop();
    CHECK(r.arena.live_heap_allocations() == 0 && r.bar0.violations().empty());
  }
}

void suspend_failures() {
  {   // Bad discard lists: in the bootstrap area, outside the heap, overlapping, too many; nothing changes.
    Rig r(0xe4);
    CHECK(r.instmem.suspend(ArrayView<const NvKeplerObject>()) == NvKeplerStatus::BadState);   // not started
    CHECK(r.instmem.start(config()) == NvKeplerStatus::Ok);
    const Optional<NvKeplerObject> a = r.instmem.allocate(0x2000, 0x1000);
    CHECK(a.has_value());
    if (!a.has_value()) return;
    NvKeplerObject boot = r.instmem.bar2_block();
    NvKeplerObject outside = a.value();
    outside.address = kHeap + kHeapBytes;
    NvKeplerObject tail = a.value();
    tail.bytes = kHeapBytes;
    NvKeplerObject overlap = a.value();
    overlap.address += 0x1000;
    const NvKeplerObject lists[][2] = {{boot, a.value()}, {outside, a.value()}, {tail, a.value()}, {a.value(), overlap}};
    r.bar0.clear_log();
    for (const auto& list : lists) CHECK(r.instmem.suspend(ArrayView<const NvKeplerObject>(list, 2)) == NvKeplerStatus::BadArgument);
    NvKeplerObject many[NvKeplerInstmem::kMaxDiscarded + 1];
    for (NvKeplerObject& m : many) m = a.value();
    CHECK(r.instmem.suspend(ArrayView<const NvKeplerObject>(many, NvKeplerInstmem::kMaxDiscarded + 1)) == NvKeplerStatus::BadArgument);
    CHECK(r.bar0.writes().empty() && r.instmem.ready());
  }
  {   // No system memory for the copy: nothing written, still running.
    Rig r(0xe4);
    CHECK(r.instmem.start(config()) == NvKeplerStatus::Ok);
    const uint64_t before = r.arena.live_heap_allocations();
    for (uint32_t n = 0; n < 4; ++n) {
      r.bar0.clear_log();
      r.arena.fail_after(n);
      CHECK(r.instmem.suspend(ArrayView<const NvKeplerObject>()) == NvKeplerStatus::OutOfMemory);
      r.arena.clear_failures();
      CHECK(r.bar0.writes().empty() && r.instmem.ready() && !r.instmem.suspended() && r.arena.live_heap_allocations() == before);
    }
  }
  {   // The flush before the copy never finishes: Timeout, still running.
    Rig r(0xe4);
    CHECK(r.instmem.start(config()) == NvKeplerStatus::Ok);
    r.bar0.define(0x070000).read_only().reset_value(2);
    CHECK(r.instmem.suspend(ArrayView<const NvKeplerObject>()) == NvKeplerStatus::Timeout);
    CHECK(r.instmem.ready() && !r.instmem.suspended() && (r.bar0.peek(0x001714) & 0x80000000u) != 0);
  }
  {   // The PRAMIN window is gone at suspend: BAR2 is bound again and the instance memory keeps running.
    Rig r(0xe4);
    CHECK(r.instmem.start(config()) == NvKeplerStatus::Ok);
    const uint32_t binding2 = static_cast<uint32_t>(r.bar0.peek(0x001714));
    r.vram.refuse_pramin = true;
    CHECK(r.instmem.suspend(ArrayView<const NvKeplerObject>()) == NvKeplerStatus::Unsupported);
    CHECK(r.instmem.ready() && !r.instmem.suspended() && r.bar0.peek(0x001714) == binding2 && (r.bar0.peek(0x001704) & 0x80000000u) != 0);
    r.vram.refuse_pramin = false;
    CHECK(r.instmem.allocate(0x1000, 0x1000).has_value());
  }
  {   // Resume without PRAMIN or BAR2: Unsupported, still suspended; once the windows are back, the resume works; stop() frees all.
    Rig r(0xe4);
    CHECK(r.instmem.start(config()) == NvKeplerStatus::Ok);
    CHECK(r.instmem.suspend(ArrayView<const NvKeplerObject>()) == NvKeplerStatus::Ok);
    r.vram.refuse_pramin = true;
    CHECK(r.instmem.resume() == NvKeplerStatus::Unsupported && r.instmem.suspended());
    r.vram.refuse_pramin = false;
    r.vram.refuse_bar2 = true;
    CHECK(r.instmem.resume() == NvKeplerStatus::Unsupported && r.instmem.suspended());
    r.vram.refuse_bar2 = false;
    CHECK(r.instmem.resume() == NvKeplerStatus::Ok && r.instmem.ready());
    CHECK(r.instmem.suspend(ArrayView<const NvKeplerObject>()) == NvKeplerStatus::Ok);
    r.instmem.stop();
    CHECK(r.arena.live_heap_allocations() == 0 && !r.instmem.suspended());
  }
}

}  // namespace

int main() {
  start_and_stop();
  bar1_mappings();
  configuration_rules();
  windows_and_timeouts();
  exhaustion();
  suspend_and_resume();
  suspend_failures();
  return nvktest::report("NvKeplerInstmemTest");
}
