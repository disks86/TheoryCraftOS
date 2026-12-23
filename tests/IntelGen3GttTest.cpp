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

// The global GTT of the Gen3 unit (docs/Hardware/Intel/Gen3.md 7 steps 5 to 7, 9.2): entry formats, the enable sequence with the saved
// PGTBL_CTL, the scratch page, bind and clear with read-back and the chipset flush of both generations, against register models.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Gtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_gen3;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Chip chip_of(uint16_t id) {
  Chip c;
  if (!identify(id, &c)) printf("no chip %04x\n", id);
  return c;
}

void test_entry_formats() {
  const Chip i945 = chip_of(0x2772), g33 = chip_of(0x29c2), i830 = chip_of(0x3577);
  uint32_t e = 0;
  CHECK(gtt_encode(i945, 0x12345000, GttCache::Cached, &e) && e == 0x12345007);
  CHECK(gtt_encode(i945, 0x12345000, GttCache::Uncached, &e) && e == 0x12345001);
  CHECK(gtt_encode(i830, 0xfffff000, GttCache::Cached, &e) && e == 0xfffff007);
  CHECK(!gtt_encode(i945, 0x1'0000'0000ull, GttCache::Cached, &e) && e == 0);   // beyond 32 bits
  CHECK(!gtt_encode(i945, 0x12345800, GttCache::Cached, &e));                    // unaligned
  // G33: address bits 35:32 in 7:4.
  CHECK(gtt_encode(g33, 0xa'1234'5000ull, GttCache::Cached, &e) && e == 0x123450a7);
  CHECK(gtt_encode(g33, 0xf'ffff'f000ull, GttCache::Uncached, &e) && e == 0xfffff0f1);
  CHECK(!gtt_encode(g33, 0x10'0000'0000ull, GttCache::Cached, &e));
  CHECK(gtt_decode(g33, 0x123450a7) == 0xa'1234'5000ull);
  CHECK(gtt_decode(i945, 0x123450a7) == 0x12345000);
  CHECK(gtt_valid(0x1) && !gtt_valid(0x6));
}

struct Gen3Rig {
  FakeDriverTime time;
  RegisterModel mmio{"mmio", 512 * 1024};
  RegisterModel gtt{"gtt", 256 * 1024};
  RegisterModel page{"flushpage", 4096};
  RegisterModel bridge{"bridge", 256};
  Chip chip;
  IntelGen3ChipsetFlush flush;
  IntelGen3Gtt table;
  explicit Gen3Rig(uint16_t id) : chip(chip_of(id)), flush(chip, mmio, time), table(chip, mmio, gtt, 0, flush) {}
  MemoryLayout layout(uint64_t entries) {
    MemoryLayout l;
    l.total_entries = entries;
    l.mappable_entries = entries;
    return l;
  }
};

struct FakeSpace final : IIntelGen3BusSpace {
  uint64_t next = 0xfec00000, limit_seen = 0;
  bool full = false;
  uint64_t released = 0;
  bool allocate(uint64_t bytes, uint64_t alignment, uint64_t limit, uint64_t* address) override {
    if (full || bytes != 4096 || alignment != 4096) return false;
    limit_seen = limit;
    *address = next;
    return true;
  }
  void release(uint64_t address, uint64_t) override { released = address; }
  bool reserved_by_firmware(uint64_t, uint64_t) override { return false; }
};

void test_enable_gen3() {
  // 915/945: GFX_FLSH_CNTL, PGTBL_CTL with bit 0 from the saved value, read back, GFX_FLSH_CNTL.
  Gen3Rig r(0x2772);
  r.mmio.poke(reg::kPgtblCtl, 0x0);   // after a reset: the register is clear; the saved value is used
  CHECK(r.table.enable(r.bridge, 0x3ff80000) == Status::Ok);
  CHECK(r.mmio.wrote_exactly({{reg::kGfxFlushControl, 0}, {reg::kPgtblCtl, 0x3ff80001}, {reg::kGfxFlushControl, 0}}));
  CHECK(r.mmio.read_count(reg::kPgtblCtl) == 1);
  CHECK(r.bridge.write_count() == 0);
  // The bit does not stick.
  Gen3Rig stuck(0x2582);
  stuck.mmio.define(reg::kPgtblCtl).read_only(1);
  CHECK(stuck.table.enable(stuck.bridge, 0x3ff80001) == Status::Invalid);
  Gen3Rig dead(0x2592);
  dead.mmio.set_dead(true);
  CHECK(dead.table.enable(dead.bridge, 0x1) == Status::Dead);
  // G33/Pineview: bit 0 written clear, no read-back.
  Gen3Rig g33(0xa011);
  CHECK(g33.table.enable(g33.bridge, 0x00000003) == Status::Ok);
  CHECK(g33.mmio.wrote_exactly({{reg::kGfxFlushControl, 0}, {reg::kPgtblCtl, 0x2}, {reg::kGfxFlushControl, 0}}));
  CHECK(g33.mmio.read_count(reg::kPgtblCtl) == 0);
}

void test_enable_gen2() {
  FakeDriverTime time;
  RegisterModel mmio("mmio", 0x10000 + 128 * 1024);
  RegisterModel bridge("bridge", 256);
  bridge.define(reg::kBridgeGmchControl).width(2).reset_value(0x0031);
  const Chip chip = chip_of(0x3582);
  IntelGen3ChipsetFlush flush(chip, mmio, time);
  IntelGen3Gtt gtt(chip, mmio, mmio, reg::kGen2GttOffset, flush);
  CHECK(gtt.enable(bridge, 0x1ff00000) == Status::Ok);
  CHECK(bridge.wrote_exactly({{reg::kBridgeGmchControl, 0x0035}}));
  CHECK(mmio.wrote_exactly({{reg::kPgtblCtl, 0x1ff00001}}));   // no GFX_FLSH_CNTL on Gen2
  CHECK(bridge.violations().empty());
  // GMCH_CTRL bit 2 does not stick.
  RegisterModel b2("bridge", 256);
  b2.define(reg::kBridgeGmchControl).width(2).read_only(0x4);
  RegisterModel m2("mmio", 0x10000 + 128 * 1024);
  IntelGen3Gtt g2(chip, m2, m2, reg::kGen2GttOffset, flush);
  CHECK(g2.enable(b2, 0x1ff00000) == Status::Invalid);
  CHECK(m2.write_count() == 0);
  RegisterModel b3("bridge", 256);
  b3.set_dead(true);
  CHECK(g2.enable(b3, 0x1ff00000) == Status::Dead);
}

void test_initialize_and_bind_gen3() {
  DmaArena arena;
  Gen3Rig r(0x2772);
  uint64_t page = 0;
  r.bridge.poke(reg::kBridgeIfpAddr915, 0xfed98001);   // the firmware set the flush page up
  CHECK(r.flush.setup(r.bridge, nullptr, &page) == Status::Ok && page == 0xfed98000);
  CHECK(r.bridge.write_count() == 0);
  // flush before attach()
  CHECK(r.flush.flush() == Status::NotReady);
  r.flush.attach(r.page);
  CHECK(r.table.initialize(arena, r.layout(1024), 16, 8) == Status::Ok);
  CHECK(r.table.entries() == 1024);
  const uint32_t scratch = r.table.scratch_entry();
  CHECK((scratch & 0x7) == 1 && (scratch & 0xFFFFF000u) == r.table.scratch_bus());
  CHECK(r.gtt.write_count() == 1024 - 8);
  CHECK(r.gtt.peek(0) == scratch && r.gtt.peek(15 * 4) == scratch && r.gtt.peek(16 * 4) == 0 && r.gtt.peek(23 * 4) == 0);
  CHECK(r.gtt.peek(24 * 4) == scratch && r.gtt.peek(1023 * 4) == scratch);
  CHECK(r.page.writes_to(0) == std::vector<uint64_t>{1});
  // bind: entries, read back of the last, flush page written once.
  r.gtt.clear_log();
  r.page.clear_log();
  const uint64_t pages[] = {0x10000000, 0x10001000, 0x2abcd000};
  CHECK(r.table.bind(100, ArrayView<const uint64_t>(pages), GttCache::Cached) == Status::Ok);
  CHECK(r.gtt.wrote_exactly({{400, 0x10000007}, {404, 0x10001007}, {408, 0x2abcd007}}));
  const auto acc = r.gtt.accesses();
  CHECK(!acc.empty() && !acc.back().write && acc.back().offset == 408);
  CHECK(r.page.writes_to(0).size() == 1);
  CHECK(r.table.read_entry(101) == 0x10001007 && r.table.read_entry(5000) == 0);
  // clear
  r.gtt.clear_log();
  CHECK(r.table.clear(100, 3) == Status::Ok);
  CHECK(r.gtt.wrote_exactly({{400, scratch}, {404, scratch}, {408, scratch}}));
  // Out of range and bad addresses: nothing written.
  r.gtt.clear_log();
  CHECK(r.table.bind(1022, ArrayView<const uint64_t>(pages), GttCache::Cached) == Status::BadArgument);
  const uint64_t bad[] = {0x10000000, 0x1'0000'0000ull};
  CHECK(r.table.bind(0, ArrayView<const uint64_t>(bad), GttCache::Cached) == Status::BadArgument);
  CHECK(r.table.clear(1024, 1) == Status::BadArgument);
  CHECK(r.table.clear(1000, 25) == Status::BadArgument);
  CHECK(r.gtt.write_count() == 0);
  CHECK(r.table.bind(0, ArrayView<const uint64_t>(), GttCache::Cached) == Status::Ok);
  // restore
  std::vector<uint32_t> saved(1024, scratch);
  saved[7] = 0x55555007;
  CHECK(r.table.restore(ArrayView<const uint32_t>(saved.data(), saved.size())) == Status::Ok);
  CHECK(r.gtt.peek(28) == 0x55555007);
  CHECK(r.table.restore(ArrayView<const uint32_t>(saved.data(), 10)) == Status::BadArgument);
  // The 945 is coherent: aperture ordering is the fence alone.
  r.page.clear_log();
  CHECK(r.table.aperture_writes_done() == Status::Ok && r.page.write_count() == 0 && r.mmio.read_count(reg::kRingTail) == 0);
}

void test_initialize_failures() {
  DmaArena arena;
  Gen3Rig r(0x2772);
  CHECK(r.table.bind(0, ArrayView<const uint64_t>(), GttCache::Cached) == Status::NotReady);
  CHECK(r.table.initialize(arena, r.layout(0), 0, 0) == Status::BadArgument);
  CHECK(r.table.initialize(arena, r.layout(65537), 0, 0) == Status::BadArgument);   // a 256 KiB table mapping holds 65536
  CHECK(r.table.initialize(arena, r.layout(1024), 1000, 25) == Status::BadArgument);
  arena.fail_after(0);
  CHECK(r.table.initialize(arena, r.layout(1024), 0, 0) == Status::OutOfMemory);
  CHECK(r.gtt.write_count() == 0 && r.table.entries() == 0);
}

void test_flush_page_setup() {
  // 915: bit 0 clear, a page is allocated below 4 GiB.
  Gen3Rig r(0x2582);
  FakeSpace space;
  uint64_t page = 0;
  CHECK(r.flush.setup(r.bridge, nullptr, &page) == Status::Unsupported);
  space.full = true;
  CHECK(r.flush.setup(r.bridge, &space, &page) == Status::NoSpace);
  space.full = false;
  CHECK(r.flush.setup(r.bridge, &space, &page) == Status::Ok && page == 0xfec00000 && space.limit_seen == (uint64_t{1} << 32));
  CHECK(r.bridge.wrote_exactly({{reg::kBridgeIfpAddr915, 0xfec00001}}));
  r.flush.release(r.bridge);
  CHECK(r.bridge.peek(reg::kBridgeIfpAddr915) == 0 && space.released == 0xfec00000);
  // G33: 64-bit register, 36-bit limit, high dword first.
  Gen3Rig g(0x29c2);
  space.next = 0x9'fec0'0000ull;
  CHECK(g.flush.setup(g.bridge, &space, &page) == Status::Ok && page == 0x9'fec0'0000ull && space.limit_seen == (uint64_t{1} << 36));
  CHECK(g.bridge.wrote_exactly({{reg::kBridgeIfpAddrG33 + 4, 0x9}, {reg::kBridgeIfpAddrG33, 0xfec00001}}));
  // Already enabled on G33.
  Gen3Rig g2(0xa001);
  g2.bridge.poke(reg::kBridgeIfpAddrG33, 0xfed80001);
  g2.bridge.poke(reg::kBridgeIfpAddrG33 + 4, 0x1);
  CHECK(g2.flush.setup(g2.bridge, &space, &page) == Status::Ok && page == 0x1'fed8'0000ull && g2.bridge.write_count() == 0);
  // Misaligned answer from the allocator; dead bridge.
  Gen3Rig m(0x2772);
  space.next = 0xfec00010;
  CHECK(m.flush.setup(m.bridge, &space, &page) == Status::Invalid && space.released == 0xfec00010);
  m.bridge.set_dead(true);
  CHECK(m.flush.setup(m.bridge, &space, &page) == Status::Dead);
  // Gen2: nothing to set up.
  Gen3Rig i830(0x3577);
  CHECK(i830.flush.setup(i830.bridge, nullptr, &page) == Status::Ok && page == 0 && i830.bridge.accesses().empty());
}

void test_gen2_flush_and_ordering() {
  DmaArena arena;   // first: it outlives the scratch pages
  FakeDriverTime time;
  RegisterModel mmio("mmio", 0x10000 + 64 * 1024);
  mmio.define(reg::kHic).self_clearing(reg::kHicFlush, 2).reset_value(0x5);
  const Chip chip = chip_of(0x2572);
  IntelGen3ChipsetFlush flush(chip, mmio, time);
  IntelGen3Gtt gtt(chip, mmio, mmio, reg::kGen2GttOffset, flush);
  MemoryLayout layout;
  layout.total_entries = layout.mappable_entries = 16384;   // 64 MiB aperture
  CHECK(gtt.initialize(arena, layout, 0, 0) == Status::Ok);
  CHECK(mmio.peek(reg::kGen2GttOffset) == gtt.scratch_entry() && mmio.peek(reg::kGen2GttOffset + 16383 * 4) == gtt.scratch_entry());
  CHECK(mmio.writes_to(reg::kHic) == std::vector<uint64_t>{0x80000005});
  CHECK(time.total_delay_us() == 100);   // two polls saw the bit still set
  // Aperture ordering on a non-coherent chip: flush and a RING_TAIL read.
  mmio.clear_log();
  CHECK(gtt.aperture_writes_done() == Status::Ok);
  CHECK(mmio.writes_to(reg::kHic).size() == 1 && mmio.read_count(reg::kRingTail) == 1);
  // HIC never clears: 1 s in 50 us steps, Timeout.
  RegisterModel stuck("mmio", 0x10000 + 64 * 1024);
  FakeDriverTime t2;
  IntelGen3ChipsetFlush f2(chip, stuck, t2);
  const uint64_t start = t2.now_us();
  CHECK(f2.flush() == Status::Timeout);
  CHECK(t2.now_us() - start == 1'000'000 && t2.delay_count() == 20000);
  // Dead HIC.
  stuck.set_dead(true);
  CHECK(f2.flush() == Status::Dead);
  // The 915G is not coherent either; it flushes through its page.
  Gen3Rig r(0x2582);
  r.flush.attach(r.page);
  CHECK(r.table.initialize(arena, r.layout(64), 0, 0) == Status::Ok);
  r.page.clear_log();
  CHECK(r.table.aperture_writes_done() == Status::Ok && r.page.write_count() == 1 && r.mmio.read_count(reg::kRingTail) == 1);
}

void test_dead_table() {
  DmaArena arena;
  Gen3Rig r(0x2772);
  r.flush.attach(r.page);
  CHECK(r.table.initialize(arena, r.layout(64), 0, 0) == Status::Ok);
  r.gtt.set_dead(true);
  r.mmio.set_dead(true);
  const uint64_t pages[] = {0x1000};
  CHECK(r.table.bind(0, ArrayView<const uint64_t>(pages), GttCache::Cached) == Status::Dead);
}

}  // namespace

int main() {
  test_entry_formats();
  test_enable_gen3();
  test_enable_gen2();
  test_initialize_and_bind_gen3();
  test_initialize_failures();
  test_flush_page_setup();
  test_gen2_flush_and_ordering();
  test_dead_table();
  if (g_failed) {
    printf("IntelGen3GttTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3GttTest: all checks passed\n");
  return 0;
}
