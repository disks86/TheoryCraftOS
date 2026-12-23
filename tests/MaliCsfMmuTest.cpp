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

// The MMU of the Mali CSF GPUs (MaliValhallCsf/MaliCsfMmu) against docs/Hardware/Arm/MaliValhallCsf.md section 9 and tests/FakeMaliCsfGpu.hpp:
// the LPAE entries and shapes, AS_MEMATTR / AS_TRANSCFG, the VA layouts, AS enable / disable / lock / update as exact register sequences, a stuck
// MMU and a failed flush (reset requested), faults on user ASes and on AS0, allocation failures, and several threads updating one active VM.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliCsfGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfMmu.hpp"

using namespace hardware;
using namespace hardware::mali_csf;
using namespace drivertest;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

FakeMaliCsfGpu::Config g610() {
  FakeMaliCsfGpu::Config c;
  c.gpu_id = 0xA8670000;
  c.as_present = 0xFF;
  return c;
}

struct Rig {
  FakeDriverTime time;
  FakeMaliCsfGpu gpu{g610(), &time};
  MaliCsfGpuControl control{gpu.registers(), time, decode_gpu_id(0xA8670000)};
  MaliCsfMmu mmu{gpu.registers(), time, control, 0xFF, false};
  uint32_t as_base(uint32_t as) const { return 0x2400 + 0x40 * as; }
};

void test_format() {
  driver::PageTableShape s = MaliCsfPageFormat::shape(48);
  CHECK(s.levels == 4 && s.index_bits[0] == 9 && s.index_bits[3] == 9 && s.address_bits() == 48 && s.valid());
  s = MaliCsfPageFormat::shape(40);
  CHECK(s.levels == 4 && s.index_bits[0] == 1 && s.address_bits() == 40);
  s = MaliCsfPageFormat::shape(39);
  CHECK(s.levels == 3 && s.index_bits[0] == 9 && s.address_bits() == 39);
  s = MaliCsfPageFormat::shape(32);
  CHECK(s.levels == 3 && s.index_bits[0] == 2 && s.address_bits() == 32);
  s = MaliCsfPageFormat::shape(30);
  CHECK(s.levels == 2 && s.index_bits[0] == 9 && s.address_bits() == 30);
  CHECK(leaf_attributes(0) == 0xF44 && leaf_attributes(kMapUncached | kMapNoExec) == 0x0060'0000'0000'0E40ull);
  CHECK(leaf_attributes(kMapReadOnly) == 0xFC4);
  MaliCsfPageFormat f;
  f.configure(48, true);
  CHECK(f.block_level() == 2 && f.leaf_entry(0x1234'5678'9000ull, 0, 3) == (0x1234'5678'9000ull | 0xF44 | 3));
  CHECK(f.leaf_entry(0x4000'0000ull, kMapNoExec, 2) == (0x4000'0000ull | leaf_attributes(kMapNoExec) | 1));
  CHECK(f.table_entry(0xABC'D000ull, 0) == 0xABC'D003ull && f.table_address(0xFFF0'0000'ABCD'EF03ull, 1) == 0xABCD'E000ull);
  CHECK(f.is_block(0x4000'0001ull, 2) && !f.is_block(0x4000'0003ull, 2) && !f.is_block(0x4000'0003ull, 3) && !f.present(0x4000'0002ull, 3));
  f.configure(39, false);
  CHECK(f.block_level() == 1 && (f.leaf_entry(0x20'0000, 0, 2) & 3) == 3 && (f.leaf_entry(0x20'0000, 0, 1) & 3) == 1);
  CHECK(as_transcfg(48, false) == 0x420001C6 && as_transcfg(48, true) == 0x620001C6 && as_transcfg(40, false) == (0x42000006 | (15u << 6)));
  CHECK(as_memattr(false) == 0x4C4C4C4C'8C4C8F4Cull && mair_to_memattr(0xFF, true) == 0x9F && mair_to_memattr(0x04, true) == 0x4C);
  CHECK(lock_region(0x10000, 0x101000) == 20 && lock_region(0x8000'0000, 0x8000'8000) == (0x8000'0000 | 14));
  const MmuFault fault = decode_mmu_fault(3, 0x0042'07C1, 0xDEAD'0000ull);
  CHECK(fault.as == 3 && fault.exception == 0xC1 && fault.access == 3 && fault.decoder && fault.source == 0x42 && fault.address == 0xDEAD'0000ull);
}

void test_va_layout() {
  UserVaLayout l;
  CHECK(user_va_layout(48, 0, 0, &l) && l.full == (1ull << 48) && l.user == (1ull << 47) && l.kernel_start == (1ull << 47));
  CHECK(user_va_layout(48, 0, 1ull << 39, &l) && l.user == (1ull << 39) && l.kernel_start == (1ull << 47));
  CHECK(user_va_layout(32, 0, 0, &l) && l.user == 0xF000'0000ull && l.kernel_start == 0xF000'0000ull);
  CHECK(user_va_layout(33, 0, 0, &l) && l.user == (1ull << 32) && l.kernel_start == (1ull << 32));
  CHECK(user_va_layout(40, 0x100'0000'0000ull - (256ull << 20), 0, &l) && l.kernel_start == 0x100'0000'0000ull - (256ull << 20));
  CHECK(user_va_layout(40, 1ull << 36, 0, &l) && l.user == (1ull << 36) && l.kernel_start == (1ull << 39));
  CHECK(!user_va_layout(40, 0x100'0000'0000ull - (255ull << 20), 0, &l));   // more than full - 256 MiB: EINVAL
  CHECK(!user_va_layout(40, 0x1001, 0, &l) && !user_va_layout(31, 0, 0, &l) && !user_va_layout(49, 0, 0, &l));
  // A CPU task size of the full range or more is not used.
  CHECK(user_va_layout(39, 0, 1ull << 40, &l) && l.user == (1ull << 38));
  CHECK(kernel_va_alignment(2ull << 20) == (2ull << 20) && kernel_va_alignment((2ull << 20) - 4096) == 4096);
}

void test_vm_tables() {
  DmaArena arena;
  {
    MaliCsfVm mcu(arena, false);
    CHECK(mcu.map(0, 0x10000, 0x1000, 0) == Status::InvalidArgument);   // not initialized
    CHECK(mcu.initialize_mcu(48) == Status::Ok && mcu.ready() && mcu.is_mcu() && mcu.root() != 0 && arena.device_range_ok(mcu.root(), 4096));
    CHECK(mcu.initialize_mcu(48) == Status::InvalidArgument);
    CHECK(mcu.auto_va_start() == 0x0400'0000 && mcu.auto_va_end() == 0x0800'0000);
    // The firmware's shared section at 0x04000000: reserved in the auto-VA range.
    CHECK(mcu.map(0x0400'0000, 0x8000'0000, 0x2000, kMapNoExec) == Status::Ok);
    CHECK(mcu.translate(0x0400'1234) && *mcu.translate(0x0400'1234) == 0x8000'1234);
    uint64_t entry = 0;
    uint32_t level = 0;
    CHECK(mcu.entry_for(0x0400'1000, &entry, &level) && level == 3 && entry == (0x8000'1000ull | leaf_attributes(kMapNoExec) | 3));
    uint64_t va = 0;
    CHECK(mcu.map_auto(0x9000'0000, 0x3000, kMapUncached, &va) == Status::Ok && va >= 0x0400'2000 && va + 0x3000 <= 0x0800'0000 && (va & 0xFFF) == 0);
    CHECK(mcu.map_auto(0xA000'0000, 2ull << 20, 0, &va) == Status::Ok && (va & ((2ull << 20) - 1)) == 0);
    CHECK(mcu.entry_for(va, &entry, &level) && level == 2 && (entry & 3) == 1);   // a 2 MiB block
    CHECK(mcu.auto_range_count() == 2);
    // Overlap, misalignment, beyond 4 GiB, unmap cutting a block.
    CHECK(mcu.map(0x0400'1000, 0x1000, 0x1000, 0) == Status::InvalidArgument);
    CHECK(mcu.map(0x1'0000'0000ull - 0x1000, 0x1000, 0x2000, 0) == Status::InvalidArgument && mcu.map(0x1000, 0x10, 0x1000, 0) == Status::InvalidArgument);
    CHECK(mcu.map(0x1000, 0x1000, 0, 0) == Status::InvalidArgument && mcu.unmap(va, 0x1000) == Status::InvalidArgument);
    CHECK(mcu.unmap(va, 2ull << 20) == Status::Ok && !mcu.translate(va) && mcu.auto_range_count() == 1);
    // A fixed VA in the hole of an auto-VA range: mapped, then taken out again since it cannot be reserved.
    uint64_t auto_va = 0;
    CHECK(mcu.map_auto(0xB000'0000, 0x4000, 0, &auto_va) == Status::Ok && mcu.unmap(auto_va + 0x1000, 0x1000) == Status::Ok);
    CHECK(mcu.map(auto_va + 0x1000, 0xC000'0000, 0x1000, 0) == Status::InvalidArgument && !mcu.translate(auto_va + 0x1000));
    // A user VM: auto VA in the kernel range at the top.
    MaliCsfVm user(arena, true);
    CHECK(user.initialize_user(48, 0, 0) == Status::Ok && user.auto_va_start() == (1ull << 47) && !user.is_mcu());
    CHECK(user.map_auto(0x5000'0000, 0x1000, kMapUncached | kMapNoExec, &va) == Status::Ok && va >= (1ull << 47));
    CHECK(user.map(0x1000, 0x6000'0000, 0x1000, kMapReadOnly) == Status::Ok && user.entry_for(0x1000, &entry, &level) && (entry & pte::kApReadOnly));
    CHECK(user.map((1ull << 48) - 0x1000, 0x7000'0000, 0x1000, 0) == Status::Ok && user.map(1ull << 48, 0x7000'0000, 0x1000, 0) == Status::InvalidArgument);
    MaliCsfVm bad(arena, false);
    CHECK(bad.initialize_user(48, 0x123, 0) == Status::InvalidArgument && bad.initialize_mcu(24) == Status::InvalidArgument && bad.initialize_mcu(49) == Status::InvalidArgument);
  }
  CHECK(arena.live_device_allocations() == 0);
  // Allocation failures: the root table; a table in the middle of a walk (nothing stays mapped, the auto-VA range is given back).
  {
    MaliCsfVm vm(arena, false);
    arena.fail_after(0, true);
    CHECK(vm.initialize_mcu(48) == Status::OutOfMemory && !vm.ready());
    arena.clear_failures();
  }
  for (uint32_t fail = 0; fail < 3; ++fail) {
    MaliCsfVm vm(arena, false);
    CHECK(vm.initialize_mcu(48) == Status::Ok);
    arena.fail_after(fail, true);
    uint64_t va = 0;
    CHECK(vm.map_auto(0x9000'0000, 0x1000, 0, &va) == Status::OutOfMemory && vm.auto_range_count() == 0 && !vm.translate(0x0400'0000));
    arena.clear_failures();
    CHECK(vm.map_auto(0x9000'0000, 0x1000, 0, &va) == Status::Ok && vm.translate(va));
  }
  CHECK(arena.live_device_allocations() == 0);
}

void test_enable_update_disable() {
  DmaArena arena;
  Rig rig;
  MaliCsfVm mcu(arena, false);
  CHECK(mcu.initialize_mcu(48) == Status::Ok);
  rig.gpu.registers().poke(0x2000, 0xFFFF);
  rig.mmu.enable_interrupts();
  CHECK(rig.gpu.registers().wrote_exactly({{0x2004, 0xFF}, {0x2008, 0xFF}}));
  rig.mmu.mask_interrupts();
  rig.gpu.registers().clear_log();
  CHECK(rig.mmu.enable(0, mcu) == Status::Ok && mcu.active_as() == 0 && rig.mmu.active_vm(0) == &mcu);
  const uint64_t root = mcu.root();
  CHECK(rig.gpu.registers().wrote_exactly({{0x2008, 1}, {0x2400, static_cast<uint32_t>(root)}, {0x2404, static_cast<uint32_t>(root >> 32)}, {0x2408, 0x8C4C8F4C},
                                           {0x240C, 0x4C4C4C4C}, {0x2430, 0x420001C6}, {0x2434, 0}, {0x2418, 1}}));
  CHECK(rig.gpu.as_commands.size() == 1 && rig.gpu.as_commands[0].transtab == root && rig.gpu.as_commands[0].transcfg == 0x420001C6);
  // An update on the active AS: LOCKADDR, LOCK, the tables, GPU_CMD 0x3304, UNLOCK.
  rig.gpu.registers().clear_log();
  CHECK(mcu.map(0x0500'0000, 0x8000'0000, 0x1000, 0) == Status::Ok);
  CHECK(rig.gpu.registers().wrote_in_order({{0x2410, 0x0500'0000 | 14}, {0x2414, 0}, {0x2418, 2}, {0x30, 0x3304}, {0x2418, 3}}));
  CHECK(rig.gpu.as_commands.size() == 3 && rig.gpu.as_commands[1].command == kAsLock && rig.gpu.as_commands[2].command == kAsUnlock);
  CHECK(rig.gpu.flushes.size() == 1 && rig.gpu.flushes[0] == 0x3304);
  // A lock held over two calls widens.
  CHECK(rig.mmu.lock(0, 0x10000, 0x11000) == Status::Ok && rig.mmu.lock(0, 0x100000, 0x101000) == Status::Ok);
  CHECK(rig.gpu.as_commands.back().lockaddr == 20 && rig.mmu.unlock(0) == Status::Ok);
  // Errors: AS0 only for the MCU VM; Busy; an AS that is not there.
  MaliCsfVm user(arena, false), other(arena, false);
  CHECK(user.initialize_user(48, 0, 0) == Status::Ok && other.initialize_user(48, 0, 0) == Status::Ok);
  CHECK(rig.mmu.enable(0, user) == Status::InvalidArgument && rig.mmu.enable(1, mcu) == Status::InvalidArgument);
  CHECK(rig.mmu.enable(9, user) == Status::InvalidArgument && rig.mmu.enable(16, user) == Status::InvalidArgument);
  CHECK(rig.mmu.enable(1, user) == Status::Ok && rig.mmu.enable(1, other) == Status::Busy && rig.mmu.enable(2, user) == Status::Busy);
  CHECK(rig.mmu.enable(1, user) == Status::Ok);   // (again on the same AS: reprogrammed)
  CHECK(rig.mmu.user_as_count() == 7);
  // Disable: mask, (no lock held) the zeroed registers with TRANSCFG UNMAPPED, UPDATE, then the cache flush.
  rig.gpu.registers().clear_log();
  CHECK(rig.mmu.disable(1) == Status::Ok && user.active_as() == -1 && rig.mmu.active_vm(1) == nullptr);
  CHECK(rig.gpu.registers().wrote_exactly({{0x2008, 1}, {0x2440, 0}, {0x2444, 0}, {0x2448, 0}, {0x244C, 0}, {0x2470, 1}, {0x2474, 0}, {0x2458, 1},
                                           {0x24, 1u << 17}, {0x30, 0x3304}, {0x24, 1u << 17}}));
  // An inactive VM: no lock, no commands.
  const uint64_t commands = rig.gpu.as_commands.size();
  CHECK(user.map(0x2000, 0x1000, 0x1000, 0) == Status::Ok && rig.gpu.as_commands.size() == commands);
  // Disable with a lock held: UNLOCK first.
  CHECK(rig.mmu.enable(1, user) == Status::Ok && rig.mmu.lock(1, 0x2000, 0x3000) == Status::Ok);
  CHECK(rig.mmu.disable(1) == Status::Ok && rig.gpu.as_commands[rig.gpu.as_commands.size() - 2].command == kAsUnlock);
  CHECK(rig.mmu.disable(0) == Status::Ok && !rig.mmu.reset_requested());
  CHECK(rig.gpu.registers().violations().empty());
}

void test_stuck_and_flush_failures() {
  DmaArena arena;
  {
    Rig rig;
    MaliCsfVm mcu(arena, false);
    CHECK(mcu.initialize_mcu(48) == Status::Ok && rig.mmu.enable(0, mcu) == Status::Ok);
    // AS_STATUS stays ACTIVE: the lock fails, nothing changes, the reset is requested.
    rig.gpu.as_stuck = true;
    const uint64_t before = rig.time.total_delay_us();
    CHECK(mcu.map(0x0500'0000, 0x8000'0000, 0x1000, 0) == Status::MmuStuck && !mcu.translate(0x0500'0000));
    CHECK(rig.mmu.reset_requested() && rig.time.total_delay_us() - before >= kAsTimeoutUs);
    rig.mmu.clear_reset_request();
    CHECK(rig.mmu.send_command(0, kAsNop) == Status::MmuStuck && rig.mmu.reset_requested());
    rig.gpu.as_stuck = false;
    rig.mmu.clear_reset_request();
    // The flush of an update never completes: the tables are written, UNLOCK is still sent, the reset is requested.
    rig.gpu.flush_never = true;
    const Status flush_failed = mcu.map(0x0500'0000, 0x8000'0000, 0x1000, 0);
    CHECK(flush_failed == Status::MmuStuck && mcu.translate(0x0500'0000));
    if (flush_failed != Status::MmuStuck) printf("  map gave %s\n", status_name(flush_failed));
    CHECK(rig.gpu.as_commands.back().command == kAsUnlock && rig.mmu.reset_requested());
    // Disable with the flush failing: still inactive afterwards.
    CHECK(rig.mmu.disable(0) == Status::MmuStuck && mcu.active_as() == -1);
    // A busy AS_STATUS for a few reads is waited for.
    rig.gpu.flush_never = false;
    rig.gpu.as_busy_reads = 5;
    rig.mmu.clear_reset_request();
    CHECK(rig.mmu.enable(0, mcu) == Status::Ok && !rig.mmu.reset_requested());
    // A stuck UPDATE at enable: the AS is not active and its interrupt masked again.
    CHECK(rig.mmu.disable(0) == Status::Ok);
    rig.gpu.as_stuck = true;
    CHECK(rig.mmu.enable(0, mcu) == Status::MmuStuck && mcu.active_as() == -1 && (rig.gpu.registers().peek(0x2008) & 1) == 0);
    // After the reset: every assignment forgotten.
    rig.gpu.as_stuck = false;
    CHECK(rig.mmu.enable(0, mcu) == Status::Ok);
    rig.mmu.forget_all();
    CHECK(mcu.active_as() == -1 && rig.mmu.active_vm(0) == nullptr);
  }
}

// A stuck LOCK (AS_STATUS stays ACTIVE): map_auto maps nothing and hands out no VA; unmap still takes the entries out (MmuStuck), so the AS the
// reset enables again cannot reach the memory the owner keeps until then and frees afterwards.
void test_stuck_unmap() {
  DmaArena arena;
  {
    Rig rig;
    MaliCsfVm mcu(arena, false);
    CHECK(mcu.initialize_mcu(48) == Status::Ok && rig.mmu.enable(0, mcu) == Status::Ok);
    uint64_t va = 0;
    CHECK(mcu.map_auto(0x8000'0000, 0x2000, kMapNoExec, &va) == Status::Ok && va != 0 && mcu.translate(va));
    const uint32_t ranges = mcu.auto_range_count();
    rig.gpu.as_stuck = true;
    CHECK(mcu.unmap(va, 0x2000) == Status::MmuStuck && rig.mmu.reset_requested());
    CHECK(!mcu.translate(va) && !mcu.translate(va + 0x1000) && mcu.auto_range_count() == ranges - 1);
    uint64_t other = 0;
    CHECK(mcu.map_auto(0x9000'0000, 0x1000, kMapNoExec, &other) == Status::MmuStuck && other == 0 && mcu.auto_range_count() == ranges - 1);
    rig.gpu.as_stuck = false;
    rig.mmu.clear_reset_request();
    // The flush failing after the tables were written: the VA comes back (mapped), and the caller unmaps it.
    rig.gpu.flush_never = true;
    CHECK(mcu.map_auto(0x9000'0000, 0x1000, kMapNoExec, &other) == Status::MmuStuck && other != 0 && mcu.translate(other));
    CHECK(mcu.unmap(other, 0x1000) == Status::MmuStuck && !mcu.translate(other));
    rig.gpu.flush_never = false;
  }
  CHECK(arena.live_device_allocations() == 0);
}

void test_faults() {
  DmaArena arena;
  Rig rig;
  MaliCsfVm mcu(arena, false), user(arena, false), user2(arena, false);
  CHECK(mcu.initialize_mcu(48) == Status::Ok && user.initialize_user(48, 0, 0) == Status::Ok && user2.initialize_user(48, 0, 0) == Status::Ok);
  CHECK(rig.mmu.enable(0, mcu) == Status::Ok && rig.mmu.enable(1, user) == Status::Ok && rig.mmu.enable(3, user2) == Status::Ok);
  rig.gpu.raise_mmu_fault(1, 0x0007'06C3, 0x1234'5000);
  rig.gpu.raise_mmu_fault(3, 0x0001'02C1, 0x9999'0000);
  rig.gpu.registers().poke_bits(0x2000, 0x30000);   // command-completed bits: never handled
  MmuFault faults[1];
  const uint32_t raw = rig.gpu.registers().read32(0x2000);
  CHECK(rig.mmu.handle_faults(raw, ArrayView<MmuFault>(faults, 1)) == 2);
  CHECK(faults[0].as == 1 && faults[0].exception == 0xC3 && faults[0].access == 2 && faults[0].decoder && faults[0].source == 7 && faults[0].address == 0x1234'5000);
  CHECK(user.unhandled_fault() && user2.unhandled_fault() && user.active_as() == -1 && user2.active_as() == -1 && rig.mmu.faulty(1) && rig.mmu.faulty(3));
  CHECK((rig.gpu.registers().peek(0x2000) & 0xFFFF) == 0 && (rig.gpu.registers().peek(0x2000) & 0x30000) == 0x30000 && !rig.mmu.reset_requested());
  CHECK(mcu.active_as() == 0 && !mcu.unhandled_fault());
  // Re-activating clears the fault flag and the pending bit, and enables the AS again.
  rig.gpu.registers().clear_log();
  CHECK(rig.mmu.enable(1, user) == Status::Ok && !user.unhandled_fault() && !rig.mmu.faulty(1));
  CHECK(rig.gpu.registers().writes_to(0x2004).size() == 1 && rig.gpu.registers().writes_to(0x2004)[0] == 2);
  // AS0: a firmware bug; the reset is requested, AS1's bit waits for it.
  rig.gpu.raise_mmu_fault(0, 0xC4, 0x100);
  rig.gpu.raise_mmu_fault(1, 0xC4, 0x200);
  CHECK(rig.mmu.handle_faults(rig.gpu.registers().read32(0x2000), ArrayView<MmuFault>()) == 1);
  CHECK(rig.mmu.reset_requested() && mcu.unhandled_fault() && mcu.active_as() == 0 && (rig.gpu.registers().peek(0x2000) & 3) == 2 && user.active_as() == 1);
  CHECK(rig.gpu.registers().violations().empty());
}

void test_threads() {
  // Four threads map and unmap in one active user VM while another enables and disables an unrelated AS.
  DmaArena arena(256ull << 20);
  Rig rig;
  MaliCsfVm vm(arena, false), other(arena, false);
  CHECK(vm.initialize_user(48, 0, 0) == Status::Ok && other.initialize_user(48, 0, 0) == Status::Ok);
  CHECK(rig.mmu.enable(1, vm) == Status::Ok);
  std::vector<std::thread> threads;
  std::atomic<uint32_t> mapped{0};
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t n = 0; n < 50; ++n) {
        uint64_t va = 0;
        if (vm.map_auto(0x1000'0000 + (uint64_t{t} << 24) + n * 0x1000ull, 0x1000, 0, &va) != Status::Ok) continue;
        const Optional<uint64_t> pa = vm.translate(va);
        if (pa && *pa == 0x1000'0000 + (uint64_t{t} << 24) + n * 0x1000ull) ++mapped;
        if ((n & 1) && vm.unmap(va, 0x1000) != Status::Ok) ++g_failed;
      }
    });
  }
  threads.emplace_back([&] {
    for (uint32_t n = 0; n < 20; ++n) {
      if (rig.mmu.enable(2, other) != Status::Ok || rig.mmu.disable(2) != Status::Ok) ++g_failed;
    }
  });
  for (std::thread& thread : threads) thread.join();
  CHECK(mapped.load() == 200 && vm.auto_range_count() == 100 && !rig.mmu.reset_requested());
  // Every update locked and unlocked in pairs on AS1.
  uint32_t locks = 0, unlocks = 0;
  for (const FakeMaliCsfGpu::AsCommand& c : rig.gpu.as_commands) {
    locks += c.as == 1 && c.command == kAsLock;
    unlocks += c.as == 1 && c.command == kAsUnlock;
  }
  CHECK(locks == 300 && unlocks == 300);
  CHECK(rig.mmu.disable(1) == Status::Ok);
}

}  // namespace

int main() {
  test_format();
  test_va_layout();
  test_vm_tables();
  test_enable_update_disable();
  test_stuck_and_flush_failures();
  test_stuck_unmap();
  test_faults();
  test_threads();
  if (g_failed) {
    printf("MaliCsfMmuTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("MaliCsfMmuTest: all passed\n");
  return 0;
}
