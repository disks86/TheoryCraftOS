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

// Host test of the MMU of the Mali Valhall JM driver (MaliValhallJmMmu.*, docs/Hardware/Arm/MaliValhallJm.md section 9) against the device model in
// tests/FakeMaliValhallJmGpu.hpp, whose walker reads the page tables the driver built in DmaArena memory: both page-table formats, MEMATTR from the
// host MAIR, lock regions, the address-space command sequences, VA placement, 2 MiB blocks, heap growth on a translation fault, real faults, address
// space eviction, timeouts, every allocation failing in turn, and several threads mapping while faults are processed.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliValhallJmGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmModel.hpp"

using namespace hardware::mali_valhall_jm;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeMaliValhallJmGpu;
using hardware::driver::DmaBuffer;
using AsCommand = FakeMaliValhallJmGpu::AsCommand;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MiB = uint64_t{1} << 20;

struct Rig {
  DmaArena arena{256 * MiB};
  FakeMaliValhallJmGpu gpu;
  FakeDriverTime time;
  MaliValhallJmMmu mmu;
  Rig(PageTableKind kind = PageTableKind::MaliLpae, bool coherent = false, uint32_t as_present = 0xFF)
      : gpu(config(as_present), nullptr, &arena), mmu(gpu.registers(), time, settings(kind, coherent, as_present)) {
    mmu.set_powered(true);
    mmu.reset();
  }
  static FakeMaliValhallJmGpu::Config config(uint32_t as_present) {
    FakeMaliValhallJmGpu::Config c;
    c.as_present = as_present;
    return c;
  }
  static MmuSettings settings(PageTableKind kind, bool coherent, uint32_t as_present) {
    MmuSettings s;
    s.kind = kind;
    s.coherent = coherent;
    s.as_present = as_present;
    return s;
  }
  uint32_t commands(uint32_t command) const {
    uint32_t n = 0;
    for (const AsCommand& c : gpu.as_commands()) n += c.command == command;
    return n;
  }
};

DmaBuffer buffer(DmaArena& arena, uint64_t bytes, uint64_t alignment = 4096) {
  DmaBuffer b;
  if (!b.allocate(arena, bytes, alignment)) abort();
  return b;
}

Optional<uint32_t> pack_read(const DmaBuffer& b, uint64_t offset) {
  ByteView v = b.view();
  if (offset > v.size() || v.size() - offset < 4) return {};
  return uint32_t{v[offset]} | uint32_t{v[offset + 1]} << 8 | uint32_t{v[offset + 2]} << 16 | uint32_t{v[offset + 3]} << 24;
}

void test_memattr_and_lock_region() {
  CHECK(aarch64_memattr(kHostMair, false) == 0x4C4C4C4C8C4C8F4CULL);
  CHECK(aarch64_memattr(kHostMair, true) == 0x4C4C4C4C9C4C9F4CULL);
  CHECK(aarch64_memattr(0, false) == 0x4C4C4C4C4C4C4C4CULL);
  CHECK(lock_region(0x100000, 0x101000) == (0x100000 | 14));   // one page: the 32 KiB minimum (width 14)
  CHECK(lock_region(0x1000, 0x3000) == 14);                      // [0x1000, 0x3000) crosses 0x2000: the 32 KiB region at 0
  CHECK(lock_region(0x4000, 0x5000) == 14);                      // 16 KiB in: the base is aligned to the 32 KiB region, not to 16 KiB
  CHECK(lock_region(0xC000, 0xD000) == (0x8000 | 14));
  CHECK(lock_region(0, uint64_t{1} << 48) == 47);
  CHECK(lock_region(0x1'0020'0000ULL, 0x1'0040'0000ULL) == (0x1'0020'0000ULL | 20));   // 2 MiB aligned: width 20
  CHECK(lock_region(0x1'001F'F000ULL, 0x1'0020'1000ULL) == (0x1'0000'0000ULL | 21));   // straddles 2 MiB: 4 MiB region
  CHECK(strcmp(map_error_name(MapError::NoAddressSpace), "no address space left") == 0);
}

void test_lpae_entries() {
  MaliValhallJmPageFormat f(PageTableKind::MaliLpae, false);
  CHECK(f.table_entry(0x12345000, 0) == 0x12345003ULL);
  // Read/write data: type 1, attr 1 (cached), R bit 6, W bit 7, XN 53+54, no shareability.
  CHECK(f.leaf_entry(0xABC000, kMapRead | kMapWrite, 3) == (0xABC000ULL | 1 | (1 << 2) | (1 << 6) | (1 << 7) | (3ULL << 53)));
  CHECK(f.leaf_entry(0xABC000, kMapRead | kMapExecute, 3) == (0xABC000ULL | 1 | (1 << 2) | (1 << 6)));
  CHECK(f.leaf_entry(0x200000, kMapRead | kMapUncached, 2) == (0x200000ULL | 1 | (1 << 6) | (3ULL << 53)));
  MaliValhallJmPageFormat c(PageTableKind::MaliLpae, true);
  CHECK((c.leaf_entry(0xABC000, kMapRead, 3) >> 8 & 3) == 2);   // outer shareable on a coherent system
  CHECK(f.present(1, 3) && f.present(3, 1) && !f.present(0, 3) && f.is_block(1, 2) && !f.is_block(3, 2));
}

void test_aarch64_entries() {
  MaliValhallJmPageFormat f(PageTableKind::Aarch64, false);
  // Page: type 3, attr 1, AP[1] bit 6, AF bit 10, nG bit 11, SH inner (3), XN.
  CHECK(f.leaf_entry(0xABC000, kMapRead | kMapWrite, 3) == (0xABC000ULL | 3 | (1 << 2) | (1 << 6) | (1 << 10) | (1 << 11) | (3 << 8) | (3ULL << 53)));
  // Block, read-only, uncached: type 1, attr 0, AP[2], SH outer (2).
  CHECK(f.leaf_entry(0x400000, kMapRead | kMapUncached, 2) == (0x400000ULL | 1 | (1 << 6) | (1 << 7) | (1 << 10) | (1 << 11) | (2 << 8) | (3ULL << 53)));
  CHECK(f.leaf_entry(0x1000, kMapRead | kMapExecute, 3) >> 53 == 0);
  CHECK(f.present(1, 2) && !f.present(2, 2) && f.table_address(0xFFFF'0000'1234'5003ULL, 1) == 0x1234'5000ULL);
}

void test_enable_sequence(PageTableKind kind, bool coherent) {
  Rig rig(kind, coherent);
  MaliValhallJmVm vm(rig.arena, rig.mmu);
  CHECK(vm.initialize());
  CHECK(vm.va_end() == uint64_t{1} << 48);
  rig.gpu.registers().clear_log();
  Optional<uint32_t> as = rig.mmu.acquire(vm);
  CHECK(as.has_value() && *as == 0 && rig.mmu.users(0) == 1);
  // LOCK the whole VA (width 47), FLUSH_MEM, then the three registers, then UPDATE.
  const std::vector<AsCommand> cmds = rig.gpu.as_commands();
  CHECK(cmds.size() == 3 && cmds[0].command == reg::kAsCommandLock && cmds[0].lockaddr == 47 && cmds[1].command == reg::kAsCommandFlushMem &&
        cmds[2].command == reg::kAsCommandUpdate);
  const FakeMaliValhallJmGpu::AsState state = rig.gpu.as_state(0);
  const AsSettings want = vm.settings();
  CHECK(state.transtab == want.transtab && state.memattr == want.memattr && state.transcfg == want.transcfg);
  if (kind == PageTableKind::MaliLpae) {
    CHECK((state.transtab & 0x1F) == (3u | 4u | (coherent ? 16u : 0u)) && state.memattr == 0x888D88 && state.transcfg == 0);
  } else {
    CHECK((state.transtab & 0xFFF) == 0 && state.memattr == aarch64_memattr(kHostMair, coherent));
    CHECK(state.transcfg == (6 | (7u << 6) | (2u << 24) | (1u << 30) | (coherent ? 2u << 28 : 0u)));
  }
  CHECK(rig.gpu.registers().wrote_in_order({{reg::address_space(0) + reg::kAsTranstab, want.transtab & 0xFFFFFFFF},
                                            {reg::address_space(0) + reg::kAsMemattr, want.memattr & 0xFFFFFFFF},
                                            {reg::address_space(0) + reg::kAsTranscfg, want.transcfg & 0xFFFFFFFF},
                                            {reg::address_space(0) + reg::kAsCommand, reg::kAsCommandUpdate}}));
  // A second acquire of the bound VM programs nothing.
  rig.gpu.clear_as_commands();
  CHECK(*rig.mmu.acquire(vm) == 0 && rig.mmu.users(0) == 2 && rig.gpu.as_commands().empty());
  rig.mmu.release(0);
  rig.mmu.release(0);
  rig.mmu.release(0);   // one too many: ignored
  CHECK(rig.mmu.users(0) == 0);
  CHECK(rig.gpu.violations().empty());
}

void test_map_and_walk(PageTableKind kind) {
  Rig rig(kind);
  MaliValhallJmVm vm(rig.arena, rig.mmu);
  CHECK(vm.initialize());
  const uint32_t as = *rig.mmu.acquire(vm);
  DmaBuffer data = buffer(rig.arena, 3 * 4096);
  DmaBuffer code = buffer(rig.arena, 8192);
  DmaBuffer ro = buffer(rig.arena, 4096);
  uint64_t data_va = 0, code_va = 0, ro_va = 0;
  rig.gpu.clear_as_commands();
  CHECK(vm.map(data.bus(), 3 * 4096 - 100, kMapRead | kMapWrite, &data_va) == MapError::None);
  // Bound: the new range is flushed with LOCK + FLUSH_PT.
  std::vector<AsCommand> cmds = rig.gpu.as_commands();
  CHECK(cmds.size() == 2 && cmds[0].command == reg::kAsCommandLock && cmds[0].lockaddr == lock_region(data_va, data_va + 3 * 4096) &&
        cmds[1].command == reg::kAsCommandFlushPt);
  CHECK(vm.map(code.bus(), 8192, kMapRead | kMapExecute, &code_va) == MapError::None);
  CHECK(vm.map(ro.bus(), 4096, kMapRead, &ro_va) == MapError::None);
  CHECK(vm.mapping_count() == 3);
  // Placement: data above 4 GiB, code in [32 MiB, 4 GiB - 16 MiB) aligned to its size.
  CHECK(data_va >= kFourGiB && code_va >= kVaStart && code_va + 8192 <= kFourGiB - kExecutableWindow && (code_va & 8191) == 0);
  // The GPU sees the memory through the tables.
  CHECK(rig.gpu.gpu_write32(as, data_va + 0x2004, 0xCAFEF00D));
  CHECK(*pack_read(data, 0x2004) == 0xCAFEF00D);
  CHECK(*vm.translate(data_va + 0x2004) == data.bus() + 0x2004);
  uint32_t value = 0, fault = 0;
  CHECK(rig.gpu.gpu_read32(as, data_va + 0x2004, &value) && value == 0xCAFEF00D);
  // Read-only refuses writes, data refuses execution, code executes.
  CHECK(!rig.gpu.gpu_write32(as, ro_va, 1, &fault) && (fault & 0xF8) == 0xC8);
  CHECK(!rig.gpu.translate(as, data_va, false, true, &fault).has_value());
  CHECK(rig.gpu.translate(as, code_va + 4096, false, true).has_value());
  // Unmapped addresses fault with a translation fault.
  CHECK(!rig.gpu.translate(as, data_va + 3 * 4096 + 0x10000, false, false, &fault).has_value() && exception_is_translation_fault(fault));
  CHECK(!rig.gpu.translate(as, 0x1000, false, false, &fault).has_value());
  // Unmap: LOCK + FLUSH_MEM over the range, then the walk faults.
  rig.gpu.clear_as_commands();
  CHECK(vm.unmap(data_va));
  cmds = rig.gpu.as_commands();
  CHECK(cmds.size() == 2 && cmds[1].command == reg::kAsCommandFlushMem && cmds[0].lockaddr == lock_region(data_va, data_va + 3 * 4096));
  CHECK(!rig.gpu.translate(as, data_va, false, false).has_value() && !vm.translate(data_va).has_value());
  CHECK(!vm.unmap(data_va) && !vm.unmap(data_va + 4096));
  CHECK(vm.mapping_count() == 2);
  CHECK(rig.gpu.violations().empty());
  rig.mmu.release(as);
}

void test_blocks_and_placement() {
  Rig rig;
  MaliValhallJmVm vm(rig.arena, rig.mmu);
  CHECK(vm.initialize());
  const uint32_t as = *rig.mmu.acquire(vm);
  const uint64_t tables_before = rig.arena.live_device_allocations();
  // 4 MiB, 2 MiB aligned: two level-2 blocks, so only the level-1 and level-2 tables are new (root exists).
  DmaBuffer big = buffer(rig.arena, 4 * MiB, 2 * MiB);
  const uint64_t with_buffer = rig.arena.live_device_allocations();
  CHECK(with_buffer == tables_before + 1);
  uint64_t va = 0;
  CHECK(vm.map(big.bus(), 4 * MiB, kMapRead | kMapWrite, &va) == MapError::None);
  CHECK((va & (2 * MiB - 1)) == 0 && va >= kFourGiB);
  CHECK(rig.arena.live_device_allocations() == with_buffer + 2);
  CHECK(rig.gpu.gpu_write32(as, va + 3 * MiB + 8, 7) && *pack_read(big, 3 * MiB + 8) == 7);
  CHECK(*vm.translate(va + 4 * MiB - 4) == big.bus() + 4 * MiB - 4);
  // The same memory 4 KiB off its 2 MiB alignment in VA terms cannot use blocks: pages (two level-3 tables more for 4 MiB + the head/tail).
  uint64_t va2 = 0;
  CHECK(vm.map(big.bus() + 4096, 4 * MiB - 4096, kMapRead, &va2) == MapError::None);
  CHECK(*vm.translate(va2) == big.bus() + 4096 && *vm.translate(va2 + 4 * MiB - 8192) == big.bus() + 4 * MiB - 4096);
  // Executable: at most 16 MiB, never crossing a 16 MiB boundary.
  DmaBuffer code = buffer(rig.arena, 16 * MiB);
  uint64_t code_va = 0;
  CHECK(vm.map(code.bus(), 16 * MiB, kMapRead | kMapExecute, &code_va) == MapError::None);
  CHECK((code_va & (16 * MiB - 1)) == 0 && code_va >= kVaStart);
  CHECK(vm.map(code.bus(), 16 * MiB + 4096, kMapExecute, &code_va) == MapError::BadArguments && code_va == 0);
  DmaBuffer small = buffer(rig.arena, 12 * 4096);
  for (int i = 0; i < 20; ++i) {
    uint64_t at = 0;
    CHECK(vm.map(small.bus(), 12 * 4096, kMapRead | kMapExecute, &at) == MapError::None);
    CHECK((at >> 24) == ((at + 12 * 4096 - 1) >> 24) && (at & (16 * 4096 - 1)) == 0);
  }
  // Bad arguments.
  CHECK(vm.map(small.bus() + 1, 4096, kMapRead, &va) == MapError::BadArguments);
  CHECK(vm.map(small.bus(), 0, kMapRead, &va) == MapError::BadArguments);
  CHECK(vm.map(uint64_t{1} << 40, 4096, kMapRead, &va) == MapError::BadArguments);           // beyond 40 PA bits
  CHECK(vm.map((uint64_t{1} << 40) - 4096, 8192, kMapRead, &va) == MapError::BadArguments);
  CHECK(vm.map(small.bus(), ~uint64_t{0}, kMapRead, &va) == MapError::BadArguments);
  // Not initialized.
  MaliValhallJmVm cold(rig.arena, rig.mmu);
  CHECK(cold.map(small.bus(), 4096, kMapRead, &va) == MapError::NotReady && !cold.ready());
  CHECK(cold.map_heap(2 * MiB, &va) == MapError::NotReady);
  CHECK(rig.gpu.violations().empty());
}

void test_va_bits() {
  // 33 VA bits: the data window is [4 GiB, 8 GiB). Fewer than 33: refused.
  DmaArena arena(64 * MiB);
  FakeMaliValhallJmGpu gpu(FakeMaliValhallJmGpu::Config(), nullptr, &arena);
  FakeDriverTime time;
  MmuSettings s;
  s.as_present = 1;
  s.va_bits = 33;
  MaliValhallJmMmu mmu(gpu.registers(), time, s);
  MaliValhallJmVm vm(arena, mmu);
  CHECK(vm.initialize() && vm.va_end() == uint64_t{1} << 33);
  uint64_t va = 0;
  CHECK(vm.map_heap(4 * kFourGiB / 4 - 2 * MiB, &va) == MapError::None);   // nearly all of the window
  CHECK(vm.map_heap(4 * MiB, &va) == MapError::NoAddressSpace);
  s.va_bits = 32;
  MaliValhallJmMmu narrow(gpu.registers(), time, s);
  MaliValhallJmVm vm2(arena, narrow);
  CHECK(!vm2.initialize());
}

void test_heap_growth() {
  Rig rig(PageTableKind::Aarch64);
  MaliValhallJmVm vm(rig.arena, rig.mmu);
  CHECK(vm.initialize());
  const uint32_t as = *rig.mmu.acquire(vm);
  uint64_t heap = 0;
  CHECK(vm.map_heap(8 * MiB - 5, &heap) == MapError::None);
  CHECK((heap & (2 * MiB - 1)) == 0 && vm.heap_bytes_backed() == 0);
  uint32_t fault = 0;
  CHECK(!rig.gpu.gpu_write32(as, heap + 3 * MiB + 16, 5, &fault) && exception_is_translation_fault(fault));
  // The handler masks the line; the bottom half grows the heap, clears the bit and unmasks.
  rig.gpu.on_mmu_interrupt = [&] { CHECK(rig.mmu.handle_interrupt()); };
  rig.gpu.raise_mmu_fault(as, heap + 3 * MiB + 16, 0x2C0 | (fault & 7));
  CHECK(rig.gpu.registers().peek(reg::kMmuIrqMask) == 0);
  rig.mmu.process_faults();
  CHECK(rig.mmu.heap_growths() == 1 && vm.heap_bytes_backed() == 2 * MiB && rig.mmu.fault_count() == 0);
  CHECK(rig.gpu.registers().peek(reg::kMmuIrqMask) == 0xFFFFFFFFu && rig.gpu.registers().peek(reg::kMmuIrqRawstat) == 0);
  CHECK(rig.gpu.gpu_write32(as, heap + 3 * MiB + 16, 5));
  CHECK(rig.gpu.gpu_write32(as, heap + 2 * MiB, 6) && !rig.gpu.translate(as, heap + 4 * MiB, false, false).has_value());
  // A second fault in the same chunk (two units raced): nothing more is allocated.
  rig.gpu.raise_mmu_fault(as, heap + 2 * MiB + 4, 0x2C3);
  rig.mmu.process_faults();
  CHECK(vm.heap_bytes_backed() == 2 * MiB && rig.mmu.fault_count() == 0 && !rig.mmu.faulty(as));
  // Out of memory while growing: a real fault.
  rig.arena.fail_after(0, true);
  rig.gpu.raise_mmu_fault(as, heap, 0x2C2);
  rig.mmu.process_faults();
  rig.arena.clear_failures();
  CHECK(rig.mmu.fault_count() == 1 && rig.mmu.faulty(as) && vm.heap_bytes_backed() == 2 * MiB);
  // Unmapping the heap frees its chunks.
  const uint64_t live = rig.arena.live_device_allocations();
  CHECK(vm.unmap(heap) && vm.heap_bytes_backed() == 0 && rig.arena.live_device_allocations() < live);
}

void test_real_faults() {
  Rig rig;
  MaliValhallJmVm a(rig.arena, rig.mmu), b(rig.arena, rig.mmu);
  CHECK(a.initialize() && b.initialize());
  const uint32_t as_a = *rig.mmu.acquire(a), as_b = *rig.mmu.acquire(b);
  CHECK(as_a == 0 && as_b == 1);
  // A permission fault in A, a bus fault in B at the same time.
  rig.gpu.raise_mmu_fault(as_a, 0x1234'5000, 0x3C8);
  rig.gpu.raise_mmu_fault(as_b, 0x9000, 0x2D1, true);
  CHECK(rig.mmu.handle_interrupt());
  rig.gpu.clear_as_commands();
  rig.mmu.process_faults();
  CHECK(rig.mmu.fault_count() == 2 && rig.mmu.faulty(as_a) && rig.mmu.faulty(as_b));
  MmuFault last = rig.mmu.last_fault();
  CHECK(last.valid && last.as == 1 && last.bus_fault && last.status == 0x2D1 && last.address == 0x9000);
  // Both disabled (TRANSCFG 1, UNMAPPED), both kept out of the mask.
  CHECK(rig.gpu.as_state(as_a).transcfg == kAdrmodeUnmapped && rig.gpu.as_state(as_b).transcfg == kAdrmodeUnmapped);
  CHECK(rig.gpu.registers().peek(reg::kMmuIrqMask) == ~0x00030003u);
  CHECK(!rig.gpu.translate(as_a, 0x1234'5000, false, false).has_value());
  // A fault already handled stays silent even if the hardware raises its bit again before the AS is reused.
  rig.gpu.raise_mmu_fault(as_a, 0x1, 0x3C8);
  rig.mmu.process_faults();
  CHECK(rig.mmu.fault_count() == 2);
  // Reuse: the bits are cleared, the AS programmed afresh and unmasked.
  rig.mmu.release(as_a);
  CHECK(*rig.mmu.acquire(a) == as_a && !rig.mmu.faulty(as_a));
  CHECK(rig.gpu.as_state(as_a).transcfg == a.settings().transcfg && rig.gpu.registers().peek(reg::kMmuIrqMask) == ~0x00020002u);
  CHECK((rig.gpu.registers().peek(reg::kMmuIrqRawstat) & 1) == 0);
  // Mapping into a faulty AS flushes nothing.
  DmaBuffer page = buffer(rig.arena, 4096);
  uint64_t va = 0;
  rig.gpu.clear_as_commands();
  CHECK(b.map(page.bus(), 4096, kMapRead, &va) == MapError::None && rig.gpu.as_commands().empty());
  // Unpowered: the handler does not touch the registers.
  rig.mmu.set_powered(false);
  rig.gpu.raise_mmu_fault(as_a, 0, 0xC0);
  CHECK(!rig.mmu.handle_interrupt());
  rig.mmu.set_powered(true);
  rig.gpu.registers().set_dead(true);
  CHECK(!rig.mmu.handle_interrupt());
  rig.mmu.process_faults();   // all-ones: nothing
  CHECK(rig.mmu.fault_count() == 2);
  rig.gpu.registers().set_dead(false);
}

void test_eviction() {
  Rig rig(PageTableKind::MaliLpae, false, 0x5);   // address spaces 0 and 2
  MaliValhallJmVm a(rig.arena, rig.mmu), b(rig.arena, rig.mmu), c(rig.arena, rig.mmu);
  CHECK(a.initialize() && b.initialize() && c.initialize());
  CHECK(*rig.mmu.acquire(a) == 0 && *rig.mmu.acquire(b) == 2);
  CHECK(!rig.mmu.acquire(c).has_value());   // both held
  rig.mmu.release(0);
  rig.mmu.release(2);
  CHECK(*rig.mmu.acquire(b) == 2);          // b used most recently
  rig.mmu.release(2);
  rig.gpu.clear_as_commands();
  CHECK(*rig.mmu.acquire(c) == 0);          // a evicted: disabled, then c programmed
  CHECK(!rig.mmu.address_space_of(a).has_value() && *rig.mmu.address_space_of(c) == 0);
  const std::vector<AsCommand> cmds = rig.gpu.as_commands();
  CHECK(cmds.size() == 6 && cmds[2].command == reg::kAsCommandUpdate && cmds[5].command == reg::kAsCommandUpdate);
  CHECK(rig.gpu.as_state(0).transtab == c.settings().transtab);
  // Destroying a bound VM disables its address space.
  {
    MaliValhallJmVm d(rig.arena, rig.mmu);
    CHECK(d.initialize());
    rig.mmu.release(0);
    rig.mmu.release(2);
    CHECK(rig.mmu.acquire(d).has_value());
  }
  bool any_unmapped = rig.gpu.as_state(0).transcfg == kAdrmodeUnmapped || rig.gpu.as_state(2).transcfg == kAdrmodeUnmapped;
  CHECK(any_unmapped);
  CHECK(rig.gpu.violations().empty());
}

void test_timeouts() {
  Rig rig;
  MaliValhallJmVm vm(rig.arena, rig.mmu);
  CHECK(vm.initialize());
  rig.gpu.as_stuck[0] = true;
  const uint64_t start = rig.time.now_us();
  CHECK(!rig.mmu.acquire(vm).has_value());
  CHECK(rig.time.now_us() - start >= kAsTimeoutUs && rig.mmu.reset_needed());
  CHECK(rig.commands(reg::kAsCommandLock) == 0);   // nothing written to a busy AS
  rig.mmu.clear_reset_needed();
  rig.gpu.as_stuck[0] = false;
  CHECK(rig.mmu.acquire(vm).has_value() && !rig.mmu.reset_needed());
  // A reset forgets the bindings and unmasks everything.
  rig.mmu.reset();
  CHECK(!rig.mmu.address_space_of(vm).has_value() && rig.gpu.registers().peek(reg::kMmuIrqMask) == 0xFFFFFFFFu);
}

void test_allocation_failures() {
  // Every allocation in turn fails, of device memory and of everything: no leak, no crash, and a failed map leaves nothing behind.
  for (bool device_only : {true, false}) {
    for (uint32_t n = 0; n < 40; ++n) {
      Rig rig(PageTableKind::Aarch64);
      DmaBuffer memory = buffer(rig.arena, 4 * MiB, 2 * MiB);
      const uint64_t device = rig.arena.live_device_allocations(), heap = rig.arena.live_heap_allocations();
      {
        MaliValhallJmVm vm(rig.arena, rig.mmu);
        rig.arena.fail_after(n, device_only);
        uint64_t va = 0, va2 = 0, h = 0;
        if (vm.initialize()) {
          const MapError e1 = vm.map(memory.bus(), 4 * MiB, kMapRead | kMapWrite, &va);
          const MapError e2 = vm.map(memory.bus() + 4096, 8192, kMapRead | kMapExecute, &va2);
          const MapError e3 = vm.map_heap(4 * MiB, &h);
          CHECK(e1 == MapError::None || e1 == MapError::OutOfMemory);
          CHECK(e2 == MapError::None || e2 == MapError::OutOfMemory);
          CHECK(e3 == MapError::None || e3 == MapError::OutOfMemory);
          if (e1 != MapError::None) CHECK(va == 0 && !vm.translate(0x1'0000'0000ULL).has_value());
          if (e1 == MapError::None) CHECK(*vm.translate(va + 4 * MiB - 1) == memory.bus() + 4 * MiB - 1);
          if (e3 == MapError::None) {
            const MaliValhallJmVm::Grow g = vm.grow_heap(h + 4096);
            CHECK(g == MaliValhallJmVm::Grow::Grown || g == MaliValhallJmVm::Grow::OutOfMemory);
            if (g == MaliValhallJmVm::Grow::OutOfMemory) CHECK(vm.heap_bytes_backed() == 0 && !vm.translate(h).has_value());
          }
          if (e1 == MapError::None) CHECK(vm.unmap(va));
        }
        rig.arena.clear_failures();
      }
      CHECK(rig.arena.live_device_allocations() == device && rig.arena.live_heap_allocations() == heap);
    }
  }
}

void test_threads() {
  Rig rig;
  constexpr int kThreads = 4;
  std::vector<std::unique_ptr<MaliValhallJmVm>> vms;
  for (int t = 0; t < kThreads; ++t) {
    vms.push_back(std::make_unique<MaliValhallJmVm>(rig.arena, rig.mmu));
    CHECK(vms.back()->initialize());
  }
  MaliValhallJmVm shared(rig.arena, rig.mmu);
  CHECK(shared.initialize());
  uint64_t heap = 0;
  CHECK(shared.map_heap(64 * MiB, &heap) == MapError::None);
  const uint32_t shared_as = *rig.mmu.acquire(shared);
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> errors{0};
  // A fault thread: page faults in the shared heap, processed while the workers map and unmap.
  std::thread faults([&] {
    for (uint32_t i = 0; i < 32 && !stop.load(); ++i) {
      rig.gpu.raise_mmu_fault(shared_as, heap + i * 2 * MiB + 64, 0x2C3);
      rig.mmu.process_faults();
    }
  });
  std::vector<std::thread> workers;
  for (int t = 0; t < kThreads; ++t) {
    workers.emplace_back([&, t] {
      DmaBuffer page;
      if (!page.allocate(rig.arena, 16384)) { errors.fetch_add(1); return; }
      for (int i = 0; i < 150; ++i) {
        MaliValhallJmVm& vm = (i & 1) ? *vms[t] : shared;
        Optional<uint32_t> as = rig.mmu.acquire(vm);
        uint64_t va = 0;
        if (vm.map(page.bus(), 16384, (i & 2) ? kMapRead | kMapExecute : kMapRead | kMapWrite, &va) != MapError::None) errors.fetch_add(1);
        if (*vm.translate(va + 8192) != page.bus() + 8192) errors.fetch_add(1);
        if (!vm.unmap(va)) errors.fetch_add(1);
        if (as.has_value()) rig.mmu.release(*as);
      }
    });
  }
  for (std::thread& w : workers) w.join();
  stop.store(true);
  faults.join();
  CHECK(errors.load() == 0);
  CHECK(shared.heap_bytes_backed() == rig.mmu.heap_growths() * 2 * MiB && rig.mmu.heap_growths() == 32 && rig.mmu.fault_count() == 0);
  CHECK(shared.mapping_count() == 1);
  CHECK(rig.gpu.violations().empty());
  rig.mmu.release(shared_as);
}

}  // namespace

// 15.7 PROTECTED_DEBUG_MODE: in protected mode without debug enabled the fault address is not usable, so a heap is never grown from it.
void test_protected_fault_address() {
  for (bool debug : {false, true}) {
    Rig rig(PageTableKind::Aarch64);
    MaliValhallJmVm vm(rig.arena, rig.mmu);
    CHECK(vm.initialize());
    const uint32_t as = *rig.mmu.acquire(vm);
    uint64_t heap = 0;
    CHECK(vm.map_heap(4 * MiB, &heap) == MapError::None);
    rig.gpu.registers().poke_bits(reg::kGpuStatus, (1u << 7) | (debug ? 1u << 8 : 0u));
    rig.gpu.on_mmu_interrupt = [&] { CHECK(rig.mmu.handle_interrupt()); };
    rig.gpu.raise_mmu_fault(as, heap + 64, 0x2C1);
    rig.mmu.process_faults();
    if (debug) {
      CHECK(rig.mmu.heap_growths() == 1 && rig.mmu.fault_count() == 0 && vm.heap_bytes_backed() == 2 * MiB);
    } else {
      CHECK(rig.mmu.heap_growths() == 0 && rig.mmu.fault_count() == 1 && rig.mmu.faulty(as) && vm.heap_bytes_backed() == 0);
      const MmuFault fault = rig.mmu.last_fault();
      CHECK(fault.valid && fault.in_protected_mode && !fault.address_valid && fault.as == as);
    }
  }
}

int main() {
  test_memattr_and_lock_region();
  test_lpae_entries();
  test_aarch64_entries();
  test_enable_sequence(PageTableKind::MaliLpae, false);
  test_enable_sequence(PageTableKind::MaliLpae, true);
  test_enable_sequence(PageTableKind::Aarch64, false);
  test_enable_sequence(PageTableKind::Aarch64, true);
  test_map_and_walk(PageTableKind::MaliLpae);
  test_map_and_walk(PageTableKind::Aarch64);
  test_blocks_and_placement();
  test_va_bits();
  test_heap_growth();
  test_protected_fault_address();
  test_real_faults();
  test_eviction();
  test_timeouts();
  test_allocation_failures();
  test_threads();
  if (g_failed) {
    printf("MaliValhallJmMmuTest: %d check(s) FAILED\n", g_failed.load());
    return 1;
  }
  printf("MaliValhallJmMmuTest: all passed\n");
  return 0;
}
