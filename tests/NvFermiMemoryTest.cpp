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

// NvFermiMemory against the BAR0 model of FakeNvFermiVram.hpp (a 64 MiB board, two partitions): the start sequence of NVC0Fermi.md 9.5,
// 9.6 and 9.7 (flush page, BAR2 page tables in system memory with the instance block written through PRAMIN, the BAR2 and BAR1 bindings
// after the double flush, the hub-only invalidates, the comptag RAM and the LTC init), worked out by hand; mappings with compression
// tags, the uncompressed fallback for small pages, for a full comptag RAM and without compression, the comptag clear and the TLB
// invalidate of 9.2; and the failure paths: allocation failure at every index, a stuck BAR flush, a stuck invalidate, a dead GPU, a bad
// configuration, a stuck comptag clear, each with everything undone.
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMemory.hpp"

using namespace hardware::nv_fermi;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using nvfermitest::FakeFermiBar0;
namespace nvmf = hardware::nv_memfifo;

namespace {

constexpr uint64_t kInstanceBase = 0x2f00000;   // (64 MiB - 1 MiB - 16 MiB), 64 KiB aligned: the top of the lower heap
constexpr uint64_t kBar2Bytes = 16ull << 20;
constexpr uint64_t kBar1Bytes = 64ull << 20;

struct Board {
  DmaArena arena;
  FakeFermiBar0 bar0{2, 32};
  FakeDriverTime time;
  NvFermiChip chip = nvfermitest::chip(0xc0);
  NvFermiMemoryConfig config;

  Board() {
    CHECK(nvf_fb_detect(chip, bar0, &config.fb) == NvFermiStatus::Ok);
    CHECK(nvf_ltc_read_layout(chip, bar0, &config.ltc) == NvFermiStatus::Ok);
    const NvFermiBarInfo b0{0xf6000000, 16u << 20, false, false}, b1{0xe0000000, kBar1Bytes, true, true},
        b2{0xf0000000, kBar2Bytes, true, true};
    CHECK(nvf_bar_layout(b0, b1, b2, &config.bars) == NvFermiStatus::Ok);
    config.instance_view = ByteView(bar0.vram.data() + kInstanceBase, kBar2Bytes);
  }
};

void start_sequence() {
  Board b;
  NvFermiMemory memory(b.arena, b.chip, b.bar0, b.time);
  CHECK(memory.start(b.config) == NvFermiStatus::Ok && memory.ready());
  CHECK(memory.instance().base() == kInstanceBase && memory.instance().bytes() == kBar2Bytes);
  CHECK(memory.bar2_block() == kInstanceBase);   // the first 4 KiB of instance memory
  CHECK(memory.flush_page() != 0 && (memory.flush_page() & 0xfff) == 0);

  // BAR2: page tables in coherent system memory, the root's PDB word with aperture 2 and VOL (10.3), written through PRAMIN.
  const nvmf::NvMemFifoPdb bar2 = memory.bar2().space.pdb().value();
  CHECK(bar2.aperture == nvmf::NvMemFifoAperture::SystemCoherent && bar2.address < (1ull << 32));
  CHECK(b.bar0.vram32(kInstanceBase + 0x200) == (static_cast<uint32_t>(bar2.address) | 6));
  CHECK(b.bar0.vram32(kInstanceBase + 0x204) == 0 && b.bar0.vram32(kInstanceBase + 0x208) == kBar2Bytes - 1);
  CHECK(b.bar0.vram32(kInstanceBase + 0x20c) == 0);
  CHECK(b.bar0.pramin_writes == 1024 && b.bar0.pramin_violations == 0);   // the whole block, word by word
  // BAR2 maps instance memory from offset 0 with 4 KiB pages, to the end of the instance range.
  const Optional<nvmf::NvMemFifoTranslation> t = memory.bar2().space.translate(0x123000);
  CHECK(t.has_value() && t.value().physical == kInstanceBase + 0x123000 && t.value().page_shift == 12 && t.value().pte.aperture == nvmf::NvMemFifoAperture::Vram);
  CHECK(memory.bar2().space.translate(kBar2Bytes - 0x1000).has_value());

  // BAR1: page tables and block in instance memory (VRAM aperture).
  const nvmf::NvMemFifoPdb bar1 = memory.bar1().space.pdb().value();
  CHECK(bar1.aperture == nvmf::NvMemFifoAperture::Vram && bar1.address >= kInstanceBase && bar1.address < kInstanceBase + kBar2Bytes);
  CHECK(b.bar0.vram32(memory.bar1_block() + 0x200) == static_cast<uint32_t>(bar1.address));
  CHECK(b.bar0.vram32(memory.bar1_block() + 0x208) == kBar1Bytes - 1);

  // The debug buffers: one 128 KiB big page each, in instance memory, 4 KiB aligned.
  CHECK(memory.mmu_rd() != memory.mmu_wr() && (memory.mmu_rd() & 0xfff) == 0 && (memory.mmu_wr() & 0xfff) == 0);
  CHECK(memory.mmu_rd() >= kInstanceBase && memory.mmu_wr() >= kInstanceBase && memory.big_page_bytes() == 0x20000);

  // The comptag RAM for 64 MiB and two LTCs: 128 lines, 0x13000 bytes, first fit at 0x40000; tag_base = ceil(0x46000 / 0x1000).
  CHECK(memory.compression() && memory.comptag_plan().tags == 128 && memory.comptag_plan().bytes == 0x13000);
  CHECK(memory.comptag_ram() == 0x40000 && memory.tag_base() == 0x46);

  const drivertest::RegisterModel& r = b.bar0.regs;
  CHECK(r.writes_to(0x100c10) == std::vector<uint64_t>{memory.flush_page() >> 8});
  CHECK(r.wrote_in_order({
      {0x100c10, memory.flush_page() >> 8},
      {0x001700, kInstanceBase >> 16},                                     // PRAMIN at the BAR2 block
      {0x070000, 1}, {0x070000, 1},                                        // the block reaches VRAM
      {0x001714, 0x80000000 | (kInstanceBase >> 12)},                      // BAR2 bound
      {0x070000, 1}, {0x070000, 1},                                        // bind wait
      {0x100cb8, ((bar2.address >> 12) << 4) | 2}, {0x100cbc, 0x80000005}, // hub-only invalidate of BAR2
      {0x001704, 0x80000000 | (memory.bar1_block() >> 12)},                // BAR1 bound
      {0x100cb8, (bar1.address >> 12) << 4}, {0x100cbc, 0x80000005},
      {0x17e8d8, 2}, {0x17e8d4, 0x46},                                     // LTC init
  }));
  CHECK((r.peek(0x100c80) & 1) == 0);   // 128 KiB big pages
  CHECK(r.violations().empty());

  memory.stop();
  CHECK(!memory.ready());
  CHECK((r.writes_to(0x001704).back() & 0x80000000) == 0 && (r.writes_to(0x001714).back() & 0x80000000) == 0);
  CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
  // And again.
  CHECK(memory.start(b.config) == NvFermiStatus::Ok);
  CHECK(memory.comptag_ram() == 0x40000 && memory.bar2_block() == kInstanceBase);
  memory.stop();
  CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
}

void mappings() {
  Board b;
  NvFermiMemory memory(b.arena, b.chip, b.bar0, b.time);
  CHECK(memory.start(b.config) == NvFermiStatus::Ok);
  NvFermiVm vm(b.arena, memory.instance_tables());
  CHECK(memory.create_vm(vm, 1ull << 32) == NvFermiStatus::Ok);
  const uint64_t root = vm.space.pdb().value().address;
  CHECK(vm.space.pdb().value().aperture == nvmf::NvMemFifoAperture::Vram && root >= kInstanceBase);

  // 256 KiB of a compressed 32-bit colour kind (0xdd) on big pages: two comptag lines, cleared first; PTE kind 0xdd, lines 0 and 1.
  b.bar0.regs.clear_log();
  NvFermiMapping m;
  m.va = 0x20000000;
  m.bytes = 0x40000;
  m.physical = 0x1000000;
  m.kind = 0xdd;
  NvFermiMapped compressed;
  CHECK(memory.map(vm, m, &compressed) == NvFermiStatus::Ok);
  CHECK(compressed.compressed && compressed.kind == 0xdd && compressed.comptag_first == 0 && compressed.comptag_count == 2);
  CHECK(b.bar0.regs.wrote_in_order({{0x17e8cc, 0}, {0x17e8d0, 1}, {0x17e8c8, 4}, {0x070000, 1}, {0x070000, 1},
                                    {0x100cb8, (root >> 12) << 4}, {0x100cbc, 0x80000001}}));
  Optional<nvmf::NvMemFifoTranslation> t = vm.space.translate(0x20000000);
  CHECK(t.has_value() && t.value().page_shift == 17 && t.value().pte.kind == 0xdd && t.value().pte.comptag == 0 && t.value().physical == 0x1000000);
  t = vm.space.translate(0x20020010);
  CHECK(t.has_value() && t.value().pte.comptag == 1 && t.value().physical == 0x1020010);

  // The same kind on 4 KiB pages: never compressed (9.2), the fallback 0xfe.
  NvFermiMapping small = m;
  small.va = 0x30000000;
  small.bytes = 0x2000;
  small.physical = 0x2000000;
  small.page_shift = 12;
  NvFermiMapped plain;
  CHECK(memory.map(vm, small, &plain) == NvFermiStatus::Ok && !plain.compressed && plain.kind == 0xfe);
  CHECK(vm.space.translate(0x30001000).value().pte.kind == 0xfe);

  // 16 MiB compressed needs 128 lines; 126 are left: the fallback kind, no lines taken.
  NvFermiMapping big = m;
  big.va = 0x40000000;
  big.bytes = 16ull << 20;
  big.physical = 0x0;
  NvFermiMapped full;
  CHECK(memory.map(vm, big, &full) == NvFermiStatus::Ok && !full.compressed && full.kind == 0xfe);
  CHECK(vm.space.translate(0x40000000).value().pte.kind == 0xfe);

  // System memory, 4 KiB, pitch: volatile (9.2).
  NvFermiMapping sys;
  sys.va = 0x50000000;
  sys.bytes = 0x1000;
  sys.aperture = nvmf::NvMemFifoAperture::SystemCoherent;
  sys.physical = 0x12345000;
  sys.read_only = true;
  NvFermiMapped sys_mapped;
  CHECK(memory.map(vm, sys, &sys_mapped) == NvFermiStatus::Ok);
  t = vm.space.translate(0x50000000);
  CHECK(t.has_value() && t.value().pte.volatile_ && t.value().pte.read_only && t.value().pte.aperture == nvmf::NvMemFifoAperture::SystemCoherent);

  // Refusals change nothing: an invalid kind, a range already mapped, a big page on system memory.
  NvFermiMapped none;
  NvFermiMapping bad = m;
  bad.kind = 0x06;
  CHECK(memory.map(vm, bad, &none) == NvFermiStatus::BadArgument);
  CHECK(memory.map(vm, m, &none) == NvFermiStatus::BadArgument);
  CHECK(vm.space.translate(0x20000000).value().pte.comptag == 0);   // the first mapping is untouched
  NvFermiMapping sys_big = sys;
  sys_big.va = 0x60000000;
  sys_big.bytes = 0x20000;
  sys_big.page_shift = 17;
  CHECK(memory.map(vm, sys_big, &none) == NvFermiStatus::BadArgument);

  // Unmap gives the lines back: the next compressed mapping gets line 0 again.
  b.bar0.regs.clear_log();
  CHECK(memory.unmap(vm, m.va, m.bytes, compressed) == NvFermiStatus::Ok);
  CHECK(!vm.space.translate(0x20000000).has_value());
  CHECK(b.bar0.regs.wrote_in_order({{0x100cb8, (root >> 12) << 4}, {0x100cbc, 0x80000001}}));
  NvFermiMapped again;
  m.va = 0x70000000;
  CHECK(memory.map(vm, m, &again) == NvFermiStatus::Ok && again.compressed && again.comptag_first == 0);

  // A stuck comptag clear: Timeout, nothing mapped, the lines free again.
  b.bar0.regs.poke(0x1410c8, 1);
  NvFermiMapping stuck = m;
  stuck.va = 0x80000000;
  CHECK(memory.map(vm, stuck, &none) == NvFermiStatus::Timeout);
  CHECK(!vm.space.translate(0x80000000).has_value());
  b.bar0.regs.poke(0x1410c8, 0);
  CHECK(memory.map(vm, stuck, &none) == NvFermiStatus::Ok && none.comptag_first == 2);

  // A stuck invalidate after the tables changed: the mapping is taken out again.
  b.bar0.regs.poke(0x100c80, 0x00ff0000);
  NvFermiMapping late = small;
  late.va = 0x90000000;
  NvFermiMapped late_mapped;
  CHECK(memory.map(vm, late, &late_mapped) == NvFermiStatus::Timeout);
  CHECK(!vm.space.translate(0x90000000).has_value());
  b.bar0.regs.poke(0x100c80, 0x00ff8000);

  // BAR1 mappings invalidate hub-only.
  b.bar0.regs.clear_log();
  NvFermiMapping fb;
  fb.va = 0;
  fb.bytes = 0x20000;
  fb.physical = 0x3000000;
  NvFermiMapped fb_mapped;
  CHECK(memory.map(memory.bar1(), fb, &fb_mapped) == NvFermiStatus::Ok);
  CHECK(b.bar0.regs.writes_to(0x100cbc) == std::vector<uint64_t>{0x80000005});

  // Rebinding after an MMU fault rewrites the bindings; the PEEPHOLE register is read and written back.
  b.bar0.regs.clear_log();
  b.bar0.regs.poke(0x001718, 0x80001234);
  CHECK(memory.rebind_bar1() == NvFermiStatus::Ok && memory.rebind_bar2() == NvFermiStatus::Ok);
  memory.touch_peephole();
  CHECK(b.bar0.regs.wrote_in_order({{0x001704, 0x80000000 | (memory.bar1_block() >> 12)}, {0x070000, 1}, {0x070000, 1},
                                    {0x001714, 0x80000000 | (kInstanceBase >> 12)}, {0x001718, 0x80001234}}));

  // VRAM allocation from the heap: never inside the instance range or the comptag RAM.
  nvmf::NvMemFifoVramRequest request;
  request.bytes = 1u << 20;
  request.page_bytes = 0x20000;
  const Optional<nvmf::NvMemFifoVramBlock> block = memory.allocate_vram(request);
  CHECK(block.has_value() && block.value().address >= 0x40000 + 0x13000 && block.value().address + block.value().bytes <= kInstanceBase);
  CHECK(!memory.release_vram(memory.comptag_ram()));
  CHECK(memory.release_vram(block.value().address));

  vm.space.shutdown();
  memory.stop();
  CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
  CHECK(b.bar0.regs.violations().empty() && b.bar0.pramin_violations == 0);
}

void without_compression() {
  Board b;
  b.config.compression = false;
  b.config.big_page_64k = true;
  NvFermiMemory memory(b.arena, b.chip, b.bar0, b.time);
  CHECK(memory.start(b.config) == NvFermiStatus::Ok && !memory.compression());
  CHECK(b.bar0.regs.writes_to(0x17e8d4).empty());
  CHECK((b.bar0.regs.peek(0x100c80) & 1) == 1 && memory.big_page_bytes() == 0x10000);
  NvFermiVm vm(b.arena, memory.instance_tables());
  CHECK(memory.create_vm(vm, 1ull << 30) == NvFermiStatus::Ok);
  NvFermiMapping m;
  m.va = 0x100000;
  m.bytes = 0x10000;
  m.physical = 0x800000;
  m.kind = 0xdd;
  NvFermiMapped mapped;
  CHECK(memory.map(vm, m, &mapped) == NvFermiStatus::Ok && !mapped.compressed && mapped.kind == 0xfe);
  CHECK(vm.space.translate(0x100000).value().page_shift == 16);
  vm.space.shutdown();
  memory.stop();
  CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
}

void failures() {
  {
    // A BAR flush that never finishes: the BAR2 block never becomes bound.
    Board b;
    b.bar0.regs.define(0x070000).on_write([&](uint64_t) { b.bar0.regs.poke(0x070000, 2); });
    NvFermiMemory memory(b.arena, b.chip, b.bar0, b.time);
    CHECK(memory.start(b.config) == NvFermiStatus::Timeout && memory.failed_step() == NvFermiMemoryStep::Bar2Bind);
    CHECK(b.bar0.regs.writes_to(0x001714).empty() && b.bar0.regs.writes_to(0x001704).empty());
    CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
  }
  {
    // The invalidate never reports done: BAR2 was bound and is unbound again.
    Board b;
    b.bar0.regs.poke(0x100c80, 0x00ff0000);
    NvFermiMemory memory(b.arena, b.chip, b.bar0, b.time);
    CHECK(memory.start(b.config) == NvFermiStatus::Timeout && memory.failed_step() == NvFermiMemoryStep::Bar2Bind);
    const std::vector<uint64_t> bindings = b.bar0.regs.writes_to(0x001714);
    CHECK(bindings.size() == 2 && bindings[0] == (0x80000000 | (kInstanceBase >> 12)) && (bindings[1] & 0x80000000) == 0);
    CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
  }
  {
    Board b;
    b.bar0.regs.set_dead(true);
    NvFermiMemory memory(b.arena, b.chip, b.bar0, b.time);
    CHECK(memory.start(b.config) == NvFermiStatus::NoDevice && memory.failed_step() == NvFermiMemoryStep::MmuControl);
    CHECK(b.arena.live_device_allocations() == 0);
  }
  {
    Board b;
    b.config.instance_view = b.config.instance_view.first(1u << 20);   // shorter than the 16 MiB range
    NvFermiMemory memory(b.arena, b.chip, b.bar0, b.time);
    CHECK(memory.start(b.config) == NvFermiStatus::BadArgument && memory.failed_step() == NvFermiMemoryStep::InstanceRange);
    b.config.instance_view = ByteView(b.bar0.vram.data() + kInstanceBase, kBar2Bytes);
    b.config.instance_bytes = 0x18000;   // not a multiple of 64 KiB
    CHECK(memory.start(b.config) == NvFermiStatus::BadArgument);
    b.config.instance_bytes = 0;
    b.config.ltc.ltc_count = 0;
    CHECK(memory.start(b.config) == NvFermiStatus::BadArgument && memory.failed_step() == NvFermiMemoryStep::Comptags);
    CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
    NvFermiVm vm(b.arena, memory.instance_tables());
    CHECK(memory.create_vm(vm, 1ull << 30) == NvFermiStatus::BadArgument);   // not started
  }
  {
    // Memory running out at every allocation of start(), then of a mapping.
    bool started = false;
    uint32_t attempts = 0;
    for (uint32_t n = 0; n < 200 && !started; ++n, ++attempts) {
      Board b;
      NvFermiMemory memory(b.arena, b.chip, b.bar0, b.time);
      b.arena.fail_after(n);
      const NvFermiStatus status = memory.start(b.config);
      b.arena.clear_failures();
      if (status == NvFermiStatus::Ok) {
        started = true;
        memory.stop();
      } else {
        CHECK(status == NvFermiStatus::NoSpace && !memory.ready());
        CHECK((b.bar0.regs.writes_to(0x001714).empty() || (b.bar0.regs.writes_to(0x001714).back() & 0x80000000) == 0));
      }
      CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
    }
    CHECK(started && attempts > 8);   // start() allocates more than eight times: every one of them failed once
    bool mapped = false;
    uint32_t map_attempts = 0;
    for (uint32_t n = 0; n < 50 && !mapped; ++n, ++map_attempts) {
      Board b;
      NvFermiMemory memory(b.arena, b.chip, b.bar0, b.time);
      CHECK(memory.start(b.config) == NvFermiStatus::Ok);
      const uint64_t device = b.arena.live_device_allocations(), heap = b.arena.live_heap_allocations();
      {
        NvFermiVm vm(b.arena, memory.instance_tables());
        b.arena.fail_after(n);
        NvFermiStatus status = memory.create_vm(vm, 1ull << 32);
        NvFermiMapped out;
        if (status == NvFermiStatus::Ok) {
          NvFermiMapping m;
          m.va = 0x1000000;
          m.bytes = 0x40000;
          m.physical = 0x1000000;
          m.kind = 0xdd;
          status = memory.map(vm, m, &out);
          if (status != NvFermiStatus::Ok) CHECK(!vm.space.translate(0x1000000).has_value());
        }
        b.arena.clear_failures();
        mapped = status == NvFermiStatus::Ok;
        if (!mapped) CHECK(status == NvFermiStatus::NoSpace);
        vm.space.shutdown();
      }
      CHECK(b.arena.live_device_allocations() == device && b.arena.live_heap_allocations() == heap);
      memory.stop();
    }
    CHECK(mapped && map_attempts > 2);
  }
  CHECK(std::string(nvf_memory_step_name(NvFermiMemoryStep::Bar1Bind)) == "BAR1 binding");
}

}  // namespace

int main() {
  start_sequence();
  mappings();
  without_compression();
  failures();
  return nvfermitest::report("NvFermiMemoryTest");
}
