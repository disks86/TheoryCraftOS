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

// The memory stage of the device (NvMaxwellMemory) against docs/Hardware/Nvidia/MaxwellPascal.md 7 step 4, 7.4 steps 4-8, 7.5 steps 2-3,
// 5.2 and 9.4: the flush page, the debug buffers, the MMU mode per chip class, the tag store and LTC set-up (GM107, GM20x; none on the Pascal
// dGPUs), BAR1 and BAR2 bound in that order to instance blocks in VRAM whose root words are read back from the PRAMIN writes (the window
// model below is written from MemoryAndFifo.md 6.1: 0x001700 = base >> 16 of the 1 MiB window at 0x700000), BAR1's linear view of VRAM,
// BAR2's preallocated tables, stop() unbinding BAR2 then BAR1 and giving every block back; and the failure paths: a stuck bind, a dead GPU,
// apertures the spaces cannot cover, a Tegra chip, VRAM too small, and memory running out at every allocation.
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemory.hpp"

using namespace hardware::nv_maxwell;
using drivertest::FakeDriverTime;
using A = hardware::nv_memfifo::NvMemFifoAperture;
using nvmaxtest::chip;

namespace {

constexpr uint64_t KiB = 1024, MiB = 1024 * KiB, GiB = 1024 * MiB;
constexpr uint64_t kBar1 = 256 * MiB, kBar2 = 32 * MiB;

// VRAM as the CPU wrote it through the PRAMIN window: the log replayed, with 0x001700 moving the window (bits 23:0 base >> 16, bits 25:24
// target, 0 = VRAM).
std::map<uint64_t, uint32_t> vram_from_log(const drivertest::RegisterModel& bar0, uint32_t initial_window = 0) {
  std::map<uint64_t, uint32_t> vram;
  uint64_t window = uint64_t{initial_window & 0xffffff} << 16;
  uint32_t target = (initial_window >> 24) & 3;
  for (const drivertest::RegisterModel::Write& w : bar0.writes()) {
    if (w.offset == 0x001700) {
      window = (w.value & 0xffffff) << 16;
      target = (w.value >> 24) & 3;
    } else if (w.offset >= 0x700000 && w.offset < 0x800000 && target == 0) {
      vram[window + (w.offset - 0x700000)] = static_cast<uint32_t>(w.value);
    }
  }
  return vram;
}

struct Board {
  explicit Board(uint16_t chipset, uint64_t vram_bytes = 4 * GiB) : c(chip(chipset)), memory(arena, bar0, time) {
    fb.has_vram = true;
    fb.vram.size = vram_bytes;
    fb.vram.lower = vram_bytes;
    fb.vram.heap_count = 1;
    fb.vram.heaps[0].start = 0;
    fb.vram.heaps[0].bytes = vram_bytes;
    ltc.ltc_count = 4;
    ltc.slices_per_ltc = 2;
    ltc.comptags_per_line = 0x20;
    ltc.cache_line_bytes = 512;
    if (c.is_pascal()) ltc.gobs_per_line_per_slice = 0x10;
    // The invalidate slots and the "queue not full" bit of MMU_CTRL (5.5), as an idle MMU shows them.
    bar0.poke(0x100c80, 0x00ff8000);
  }
  NvMaxwellStatus start(uint64_t bar1 = kBar1, uint64_t bar2 = kBar2) { return memory.start(c, fb, ltc, bar1, bar2); }
  bool nothing_left() const {
    const bool ok = arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0;
    if (!ok) printf("  left: %llu device, %llu heap\n", (unsigned long long)arena.live_device_allocations(), (unsigned long long)arena.live_heap_allocations());
    return ok;
  }

  NvMaxwellChip c;
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  drivertest::DmaArena arena{96 * MiB};
  NvMaxwellFbInfo fb;
  NvMaxwellLtcInfo ltc;
  NvMaxwellMemory memory;
};

size_t index_of(const std::vector<drivertest::RegisterModel::Write>& writes, uint64_t offset, size_t from = 0) {
  for (size_t i = from; i < writes.size(); ++i) {
    if (writes[i].offset == offset) return i;
  }
  return writes.size();
}

// The +0x200..+0x20c words of a block, read back from VRAM.
void check_block(const std::map<uint64_t, uint32_t>& vram, const NvMaxwellChip& c, uint64_t block, NvMaxwellAddressSpace& space,
                 uint64_t bytes) {
  hardware::nv_memfifo::NvMemFifoPdb root;
  CHECK(space.root(false, &root) == NvMaxwellStatus::Ok);
  uint32_t word = 0;
  CHECK(nvmaxwell_pdb_word(c, root, false, &word) == NvMaxwellStatus::Ok);
  auto at = [&](uint64_t offset) -> uint32_t {
    const auto it = vram.find(block + offset);
    return it == vram.end() ? 0xdeadbeefu : it->second;
  };
  CHECK(at(0x200) == word);
  CHECK(at(0x204) == static_cast<uint32_t>(root.address >> 32));
  CHECK(at(0x208) == static_cast<uint32_t>(bytes - 1) && at(0x20c) == static_cast<uint32_t>((bytes - 1) >> 32));
  // 9.1 by hand: coherent system memory tables (aperture 2) are volatile (bit 2); Pascal sets VER2 (bit 10) and 64 KiB (bit 11).
  CHECK((word & 3) == 2 && (word & 4) != 0);
  CHECK(((word >> 10) & 1) == (c.is_pascal() ? 1u : 0u));
  CHECK(((word >> 11) & 1) == (c.is_pascal() ? 1u : 0u));
  CHECK((word & 0xfffff000u) == static_cast<uint32_t>(root.address));
  // The rest of the block was written as zero (a VRAM block may hold an earlier user's data).
  uint32_t written = 0, nonzero = 0;
  for (uint64_t o = 0; o < 0x1000; o += 4) {
    const auto it = vram.find(block + o);
    if (it == vram.end()) continue;
    ++written;
    if (o < 0x200 || o >= 0x210) nonzero += it->second != 0;
  }
  CHECK(written == 0x400 && nonzero == 0);
}

void gm204() {
  Board b(0x124);
  CHECK(b.start() == NvMaxwellStatus::Ok && b.memory.running());
  const NvMaxwellMemoryReport& r = b.memory.report();
  const auto writes = b.bar0.writes();
  // 9.1: GM20x per space (0x100c80 bits 12:11 set, bit 0 unchanged), the unit's spaces at 128 KiB.
  CHECK(r.big_page == NvMaxwellBigPage::PerSpace && r.space_big_page_bytes == 128 * KiB);
  CHECK((b.bar0.peek(0x100c80) & 0x1801) == 0x1800);
  // 7.4 step 4: the flush page.
  CHECK(r.flush_page != 0 && (r.flush_page & 0xfff) == 0);
  CHECK(b.bar0.writes_to(0x100c10).size() == 1 && b.bar0.writes_to(0x100c10)[0] == r.flush_page >> 8);
  // 7.4 step 5: two VRAM buffers of the big page size, address >> 12 in bits 31:4, aperture 0, and the size field min(size >> 16, 2) = 2.
  CHECK(r.debug_write.valid && r.debug_read.valid && r.debug_write.bytes == 128 * KiB && r.debug_read.bytes == 128 * KiB);
  CHECK(r.debug_write.address != r.debug_read.address);
  CHECK(b.bar0.peek(0x100cc8) == (r.debug_write.address >> 12) << 4 && b.bar0.peek(0x100ccc) == (r.debug_read.address >> 12) << 4);
  CHECK(((b.bar0.peek(0x100cc4) >> 17) & 3) == 2);
  CHECK(b.bar0.writes_to(0x100c14).empty() && b.bar0.writes_to(0x1fac80).empty());   // Pascal / GP100 only
  CHECK(!b.memory.gm107_debug_word(true).has_value());
  // 7.5: a tag store in VRAM, its base in 0x17e278 = ceil(address / (LTC count * 0x800)) (GM200: no 0x17e27c).
  CHECK(r.tag_store.valid && r.tag_lines > 0 && r.tag_base != 0);
  CHECK(b.bar0.writes_to(0x17e278).size() == 1 && b.bar0.writes_to(0x17e278)[0] == r.tag_base);
  CHECK(uint64_t{r.tag_base} * 4 * 0x800 >= r.tag_store.address);
  // 9.4: BAR1 bound before BAR2, each after its block was written and flushed; nothing unbound.
  const size_t bar1 = index_of(writes, 0x001704), bar2 = index_of(writes, 0x001714);
  CHECK(bar1 < bar2 && bar2 < writes.size());
  CHECK(writes[bar1].value == (0x80000000u | (r.bar1_block.address >> 12)));
  CHECK(writes[bar2].value == (0x80000000u | (r.bar2_block.address >> 12)));
  size_t first_pramin = writes.size();
  for (size_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset >= 0x700000 && writes[i].offset < 0x800000) {
      first_pramin = i;
      break;
    }
  }
  CHECK(first_pramin < bar1 && index_of(writes, 0x070000, first_pramin) < bar1);   // host flush after the PRAMIN writes, before the bind
  CHECK(b.bar0.writes_to(0x001704).size() == 1 && b.bar0.writes_to(0x001714).size() == 1);
  // The window register is put back as it was (0) after each use.
  CHECK(b.bar0.peek(0x001700) == 0);
  const std::map<uint64_t, uint32_t> vram = vram_from_log(b.bar0);
  check_block(vram, b.c, r.bar1_block.address, b.memory.bar1(), kBar1);
  check_block(vram, b.c, r.bar2_block.address, b.memory.bar2(), kBar2);
  // BAR1's linear view: BAR1 offset x is VRAM x.
  CHECK(r.bar1_identity_bytes == kBar1);
  const auto t = b.memory.bar1().translate(0x01234000);
  CHECK(t.has_value() && t.value().pte.aperture == A::Vram && t.value().physical == 0x01234000);
  const auto end = b.memory.bar1().translate(kBar1 - 4 * KiB);
  CHECK(end.has_value() && end.value().physical == kBar1 - 4 * KiB);
  // BAR2: tables preallocated, nothing mapped yet; a map now allocates no table.
  CHECK(!b.memory.bar2().translate(0x5000).has_value());
  const uint64_t tables = b.memory.system_tables().count();
  NvMaxwellMapRequest map;
  map.va = 0x7000;
  map.bytes = 4 * KiB;
  map.physical = r.bar2_block.address;
  map.page_shift = 12;
  CHECK(b.memory.bar2().map(map) == NvMaxwellStatus::Ok && b.memory.system_tables().count() == tables);
  // VRAM for the engines comes from the same allocator.
  Optional<NvMaxwellVramBlock> extra = b.memory.allocate_vram(64 * KiB, 64 * KiB);
  CHECK(extra.has_value() && (extra.value().address & 0xffff) == 0);
  b.memory.release_vram(extra.value());
  CHECK(!extra.value().valid);
  // stop: BAR2 then BAR1 unbound, everything given back.
  b.bar0.clear_log();
  b.memory.stop();
  const auto after = b.bar0.writes();
  const size_t u2 = index_of(after, 0x001714), u1 = index_of(after, 0x001704);
  CHECK(u2 < u1 && u1 < after.size() && after[u2].value == 0 && after[u1].value == 0);
  CHECK(!b.memory.running() && b.memory.vram_allocations() == 0 && b.memory.system_tables().count() == 0);
  CHECK(b.nothing_left());
  b.memory.stop();   // twice is harmless
  // A second start works the same way.
  CHECK(b.start() == NvMaxwellStatus::Ok);
  CHECK(b.start() == NvMaxwellStatus::InUse);
  b.memory.stop();
  CHECK(b.nothing_left());
}

void gm107() {
  Board b(0x117, 2 * GiB);
  CHECK(b.start() == NvMaxwellStatus::Ok);
  const NvMaxwellMemoryReport& r = b.memory.report();
  // 9.1: one global size, nouveau's 128 KiB: bit 0 clear; the PDB word has no bit 11.
  CHECK(r.big_page == NvMaxwellBigPage::Global128K && (b.bar0.peek(0x100c80) & 1) == 0);
  // 7.4 step 5: no 0x100cc8 / 0x100ccc on GM107; the words for 0x4188b4 / 0x4188b8 are the PGRAPH init's (address >> 8).
  CHECK(b.bar0.writes_to(0x100cc8).empty() && b.bar0.writes_to(0x100ccc).empty() && b.bar0.writes_to(0x100cc4).empty());
  CHECK(b.memory.gm107_debug_word(true).has_value() && b.memory.gm107_debug_word(true).value() == r.debug_write.address >> 8);
  CHECK(b.memory.gm107_debug_word(false).has_value() && b.memory.gm107_debug_word(false).value() == r.debug_read.address >> 8);
  // 7.5 step 3 GM107: 0x17e27c = LTC count, 0x17e278 = base, 0x17e264 bit 1 set for 128 KiB big pages.
  CHECK(r.tag_store.valid && b.bar0.peek(0x17e27c) == 4 && b.bar0.peek(0x17e278) == r.tag_base && (b.bar0.peek(0x17e264) & 2) != 0);
  const std::map<uint64_t, uint32_t> vram = vram_from_log(b.bar0);
  check_block(vram, b.c, r.bar1_block.address, b.memory.bar1(), kBar1);
  check_block(vram, b.c, r.bar2_block.address, b.memory.bar2(), kBar2);
  b.memory.stop();
  CHECK(b.nothing_left());
}

void pascal(uint16_t chipset) {
  Board b(chipset, 8 * GiB);
  CHECK(b.start() == NvMaxwellStatus::Ok);
  const NvMaxwellMemoryReport& r = b.memory.report();
  CHECK(r.big_page == NvMaxwellBigPage::PerSpace && r.space_big_page_bytes == 64 * KiB);
  // 7.4 steps 5-6: the size field min(64 KiB >> 16, 2) = 1; the remapper bit cleared.
  CHECK(((b.bar0.peek(0x100cc4) >> 17) & 3) == 1);
  CHECK(b.bar0.writes_to(0x100c14).size() == 1 && (b.bar0.peek(0x100c14) & (1u << 18)) == 0);
  // 7.4 step 8: the HSMMU copies on GP100 only.
  CHECK(b.bar0.writes_to(0x1facc8).empty() == (chipset != 0x130));
  if (chipset == 0x130) CHECK(b.bar0.peek(0x1facc8) == b.bar0.peek(0x100cc8) && b.bar0.peek(0x1faccc) == b.bar0.peek(0x100ccc));
  // 7.5: no tag store on the Pascal dGPUs (19); nothing written to the base.
  CHECK(!r.tag_store.valid && r.tag_lines == 0 && b.bar0.writes_to(0x17e278).empty());
  const std::map<uint64_t, uint32_t> vram = vram_from_log(b.bar0);
  check_block(vram, b.c, r.bar1_block.address, b.memory.bar1(), kBar1);
  check_block(vram, b.c, r.bar2_block.address, b.memory.bar2(), kBar2);
  // BAR1 linear view with Pascal's 2 MiB pages where they fit.
  const auto t = b.memory.bar1().translate(0x0abc0000);
  CHECK(t.has_value() && t.value().physical == 0x0abc0000);
  b.memory.stop();
  CHECK(b.nothing_left());
}

void heap_after_vga_reserve() {
  // MemoryAndFifo's single heap starts after the 256 KiB VGA reserve and ends before the VBIOS reserve; BAR1's linear view still starts at
  // VRAM 0 (the firmware console) and covers the whole aperture.
  Board b(0x124);
  b.fb.vram.heaps[0].start = 256 * KiB;
  b.fb.vram.heaps[0].bytes = 4 * GiB - 256 * KiB - 1 * MiB;
  CHECK(b.start() == NvMaxwellStatus::Ok);
  CHECK(b.memory.report().bar1_identity_bytes == kBar1);
  const auto zero = b.memory.bar1().translate(0);
  CHECK(zero.has_value() && zero.value().physical == 0);
  b.memory.stop();
  CHECK(b.nothing_left());
}

void mixed_board() {
  // 7.4 step 2: the lower heap is what BAR1's linear view covers when it is smaller than the aperture.
  Board b(0x124);
  b.fb.vram.heap_count = 2;
  b.fb.vram.heaps[0].bytes = 192 * MiB;
  b.fb.vram.heaps[1].start = 64 * GiB + 192 * MiB;
  b.fb.vram.heaps[1].bytes = 1 * GiB;
  b.fb.vram.heaps[1].compressible = b.fb.vram.heaps[1].scanout = false;
  CHECK(b.start() == NvMaxwellStatus::Ok);
  CHECK(b.memory.report().bar1_identity_bytes == 192 * MiB);
  CHECK(b.memory.bar1().translate(192 * MiB - 4 * KiB).has_value() && !b.memory.bar1().translate(192 * MiB).has_value());
  b.memory.stop();
  CHECK(b.nothing_left());
}

void failures() {
  {
    // BAR2's bind never completes (0x001710 bits 3:2 stay set): Timeout after 2 s, BAR1 unbound again, nothing left.
    Board b(0x124);
    b.bar0.define(0x001710).read_only().reset_value(0xc);
    CHECK(b.start() == NvMaxwellStatus::Timeout && !b.memory.running());
    CHECK(b.bar0.writes_to(0x001704).size() == 2 && b.bar0.writes_to(0x001704).back() == 0);
    CHECK(b.nothing_left());
  }
  {
    // BAR1's bind times out: BAR2 is never touched.
    Board b(0x134, 8 * GiB);
    b.bar0.define(0x001710).read_only().reset_value(0x3);
    CHECK(b.start() == NvMaxwellStatus::Timeout && b.bar0.writes_to(0x001714).empty() && b.nothing_left());
  }
  {
    // The host flush after the PRAMIN writes never ends.
    Board b(0x124);
    b.bar0.define(0x070000).read_only().reset_value(0x2);
    CHECK(b.start() == NvMaxwellStatus::Timeout && b.bar0.writes_to(0x001704).empty() && b.nothing_left());
  }
  {
    // A dead GPU: DeviceLost, and stop() writes nothing to a GPU that is gone.
    Board b(0x124);
    b.bar0.set_dead(true);
    CHECK(b.start() == NvMaxwellStatus::DeviceLost && b.nothing_left());
    CHECK(b.bar0.writes_to(0x001704).empty() && b.bar0.writes_to(0x001714).empty());
  }
  {
    // The window register reads as a PRI error.
    Board b(0x124);
    b.bar0.poke(0x001700, 0xbadf1100);
    CHECK(b.start() == NvMaxwellStatus::PrivError && b.nothing_left());
  }
  {
    // Apertures the spaces cannot take: nothing written.
    Board b(0x124);
    CHECK(b.start(0, kBar2) == NvMaxwellStatus::BadArgument);
    CHECK(b.start(kBar1, 3 * MiB) == NvMaxwellStatus::BadArgument);
    CHECK(b.start(kBar1, 64 * KiB) == NvMaxwellStatus::BadArgument);
    CHECK(b.start(uint64_t{1} << 41, kBar2) == NvMaxwellStatus::BadArgument);   // past the 40-bit space
    CHECK(b.bar0.writes().empty() && b.nothing_left());
  }
  {
    // A Tegra chip (no VRAM) and a board without VRAM are not this stage's.
    Board t(0x12b);
    t.fb.has_vram = false;
    CHECK(t.start() == NvMaxwellStatus::Unsupported && t.bar0.writes().empty());
    Board n(0x124);
    n.fb.has_vram = false;
    CHECK(n.start() == NvMaxwellStatus::Unsupported && n.bar0.writes().empty());
  }
  {
    // VRAM too small for the buffers and the blocks.
    Board b(0x124, 192 * KiB);
    CHECK(b.start() == NvMaxwellStatus::OutOfMemory && b.nothing_left());
  }
  {
    // No heap at all.
    Board b(0x124);
    b.fb.vram.heap_count = 0;
    CHECK(b.start() == NvMaxwellStatus::BadArgument && b.bar0.writes().empty() && b.nothing_left());
  }
}

void allocation_failures(uint16_t chipset) {
  bool done = false;
  uint32_t failed = 0;
  for (uint32_t n = 0; !done && n < 2000; ++n) {
    Board b(chipset, chipset >= 0x130 ? 8 * GiB : 4 * GiB);
    b.arena.fail_after(n);
    const NvMaxwellStatus s = b.start();
    b.arena.clear_failures();
    if (s == NvMaxwellStatus::Ok) {
      done = true;
      b.memory.stop();
    } else {
      ++failed;
      CHECK(s == NvMaxwellStatus::OutOfMemory);
      if (s != NvMaxwellStatus::OutOfMemory) printf("  %03x allocation %u: %s\n", chipset, n, nvmaxwell_status_name(s));
      // Whatever was bound is unbound again.
      CHECK(b.bar0.writes_to(0x001704).size() % 2 == 0 && b.bar0.writes_to(0x001714).size() % 2 == 0);
    }
    CHECK(b.nothing_left());
  }
  CHECK(done && failed >= 3);
}

void system_tables() {
  drivertest::DmaArena arena{4 * MiB};
  NvMaxwellSystemTables tables(arena);
  hardware::nv_memfifo::NvMemFifoTable t;
  CHECK(tables.allocate_table(256, 256, &t) && t.aperture == A::SystemCoherent && (t.address & 0xfff) == 0 && t.view.size() >= 256);
  CHECK(t.view[0] == 0);   // device memory starts zeroed
  CHECK(!tables.allocate_table(0, 256, &t) && !tables.allocate_table(256, 3, &t) && !tables.allocate_table(256, 256, nullptr));
  // A limit below every address the arena hands out: refused, nothing kept.
  tables.set_limit_bits(12);
  hardware::nv_memfifo::NvMemFifoTable u;
  CHECK(!tables.allocate_table(256, 256, &u) && tables.count() == 1);
  tables.set_limit_bits(40);
  // A foreign handle is ignored.
  hardware::nv_memfifo::NvMemFifoTable foreign = t;
  foreign.handle = 0x1234;
  tables.free_table(foreign);
  CHECK(tables.count() == 1);
  tables.tables_written();
  tables.free_table(t);
  tables.free_table(t);   // twice: ignored
  CHECK(tables.count() == 0 && arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  gm204();
  gm107();
  pascal(0x130);
  pascal(0x134);
  pascal(0x132);
  heap_after_vga_reserve();
  mixed_board();
  failures();
  allocation_failures(0x124);
  allocation_failures(0x134);
  system_tables();
  return nvmaxtest::report("NvMaxwellMemoryTest");
}
