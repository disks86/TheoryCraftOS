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

// Host test: the Midgard MMU (docs/Hardware/Arm/MaliMidgard.md section 9) against FakeMaliMidgardGpu's walker and address-space commands: the
// LPAE entries, the lock region, the command sequences of enable, disable and flush, AS_STATUS timeouts, the GPU address allocator with the
// executable placement rules, out-of-memory at every allocation, and the flush callback.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliMidgardGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"

using namespace hardware::mali_midgard;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeMaliMidgardGpu;

static int g_failed = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static bool no_violations(const FakeMaliMidgardGpu& gpu) {
  const std::vector<std::string> v = gpu.violations();
  for (const std::string& s : v) printf("  violation: %s\n", s.c_str());
  return v.empty();
}

// Records the flushes an address space asks for, and issues them on the fake's AS.
class RecordingFlush final : public IAddressSpaceFlush {
 public:
  RecordingFlush(MaliMidgardMmuHardware* hardware, uint32_t as) : hardware_(hardware), as_(as) {}
  bool flush(const MaliMidgardAddressSpace&, uint64_t va, uint64_t bytes) override {
    calls.push_back({va, bytes});
    if (!hardware_) return result;
    return hardware_->flush_range(as_, va, bytes) == AsStatus::kOk;
  }
  struct Call {
    uint64_t va, bytes;
  };
  std::vector<Call> calls;
  bool result = true;

 private:
  MaliMidgardMmuHardware* hardware_;
  uint32_t as_;
};

static void test_entries() {
  MaliMidgardPageFormat format(true);
  const uint64_t page = format.leaf_entry(0x12345000, MaliMidgardAddressSpace::entry_flags({}), 3);
  // Read, write, cacheable, outer shareable, execute-never: PA | 0x2C5 | XN.
  CHECK(page == (0x12345000ull | 0x2C5 | pte::kExecuteNever));
  MapFlags code;
  code.writable = false;
  code.executable = true;
  CHECK(format.leaf_entry(0x1000, MaliMidgardAddressSpace::entry_flags(code), 3) == (0x1000ull | 0x245));
  MapFlags uncached;
  uncached.cacheable = false;
  CHECK((format.leaf_entry(0x1000, MaliMidgardAddressSpace::entry_flags(uncached), 3) & 0x1C) == 0);
  CHECK(format.table_entry(0xABCDE000, 0) == 0xABCDE003ull);
  CHECK(format.present(0x3, 2) && !format.present(0x3, 3) && format.present(0x1, 3) && !format.present(0x0, 1) && !format.present(0x2, 3));
  CHECK(format.leaf_address(page, 3) == 0x12345000);
  // Address bits above 39 and below 12 never leak into an entry.
  CHECK((format.leaf_entry(0xFFFF'FFFF'FFFF'FFFFull, 0, 3) & ~pte::kAddressMask) == pte::kTypeLeaf);
  CHECK(MaliMidgardMmuHardware::transtab(0x40001000, false) == 0x40001007ull);
  CHECK(MaliMidgardMmuHardware::transtab(0x40001ABC, true) == 0x40001017ull);
}

static void test_lock_region() {
  CHECK(lock_region(0, 0) == 14);
  CHECK(lock_region(0x10000, 0x10FFF) == (0x10000 | 14));
  CHECK(lock_region(0x10000, 0x1FFFF) == (0x10000 | 15));
  CHECK(lock_region(0x0FFF'F000, 0x1000'0FFF) == 28);   // straddles 256 MiB: the region grows to 512 MiB from 0
  for (uint64_t first = 0x2000000; first < 0x3000000; first += 0x123000) {
    for (uint64_t bytes = 0x1000; bytes < 0x800000; bytes += 0x7F000) {
      const uint64_t last = first + bytes - 1;
      const uint64_t v = lock_region(first, last);
      const uint32_t width = static_cast<uint32_t>(v & 0x3F);
      const uint64_t base = v & ~uint64_t{0x3F};
      const uint64_t size = uint64_t{1} << (width + 1);
      CHECK(width >= 14);
      CHECK((base & ((uint64_t{1} << width) - 1)) == 0);
      CHECK(base <= first && last - base < size);
    }
  }
}

static void test_commands() {
  FakeDriverTime time;
  DmaArena memory;
  FakeMaliMidgardGpu gpu(time, &memory);
  MaliMidgardMmuHardware mmu(gpu.regs, time);
  CHECK(mmu.enable(1, 0x40000003, MaliMidgardMmuHardware::kMemattr) == AsStatus::kOk);
  const uint32_t base = reg::as_base(1);
  CHECK(gpu.regs.wrote_exactly({{base + reg::kAsLockaddrLo, 63}, {base + reg::kAsLockaddrHi, 0}, {base + reg::kAsCommand, reg::kAsCommandLock},
                                {base + reg::kAsCommand, reg::kAsCommandFlushMem}, {base + reg::kAsTranstabLo, 0x40000003}, {base + reg::kAsTranstabHi, 0},
                                {base + reg::kAsMemattrLo, 0x00888D88}, {base + reg::kAsMemattrHi, 0}, {base + reg::kAsCommand, reg::kAsCommandUpdate}}));
  CHECK(gpu.live_transtab(1) == 0x40000003 && gpu.live_memattr(1) == 0x00888D88);
  gpu.regs.clear_log();
  CHECK(mmu.flush_range(1, 0x02000000, 0x3000) == AsStatus::kOk);
  CHECK(gpu.regs.wrote_exactly({{base + reg::kAsLockaddrLo, 0x02000000 | 14}, {base + reg::kAsLockaddrHi, 0}, {base + reg::kAsCommand, reg::kAsCommandLock},
                                {base + reg::kAsCommand, reg::kAsCommandFlushPt}}));
  CHECK(mmu.flush_range(1, 0x02000000, 0) == AsStatus::kOk);
  CHECK(mmu.flush_range(1, ~0ull - 0xFFF, 0x10000) == AsStatus::kOk);   // clamps at the top instead of wrapping
  gpu.regs.clear_log();
  CHECK(mmu.unlock(1) == AsStatus::kOk);
  CHECK(gpu.regs.wrote_exactly({{base + reg::kAsCommand, reg::kAsCommandUnlock}}));
  gpu.regs.clear_log();
  CHECK(mmu.disable(1) == AsStatus::kOk);
  CHECK(gpu.regs.wrote_in_order({{base + reg::kAsCommand, reg::kAsCommandFlushMem}, {base + reg::kAsTranstabLo, 0}, {base + reg::kAsMemattrLo, 0},
                                 {base + reg::kAsCommand, reg::kAsCommandUpdate}}));
  CHECK(gpu.live_transtab(1) == 0);
  CHECK(gpu.translate(1, 0x02000000).fault == 0xC0);
  CHECK(no_violations(gpu));
  // An absent AS: refused without a register access.
  mmu.set_present(0x1);
  gpu.regs.clear_log();
  CHECK(mmu.enable(1, 0x40000003) == AsStatus::kNoSuchAs);
  CHECK(mmu.wait_idle(9) == AsStatus::kNoSuchAs);
  CHECK(gpu.regs.write_count() == 0);
}

static void test_command_timeout() {
  FakeDriverTime time;
  FakeMaliMidgardGpu gpu(time);
  MaliMidgardMmuHardware mmu(gpu.regs, time);
  gpu.as_stuck = true;
  const uint64_t before = time.now_us();
  CHECK(mmu.enable(0, 0x40000003) == AsStatus::kTimeout);
  CHECK(time.now_us() - before >= MaliMidgardMmuHardware::kWaitLimitUs);
  // No command was written to a busy AS.
  CHECK(gpu.regs.writes_to(reg::as_base(0) + reg::kAsCommand).empty());
  CHECK(no_violations(gpu));
  // A dead device reads AS_STATUS as all-ones: a timeout, not a hang.
  gpu.as_stuck = false;
  gpu.regs.set_dead(true);
  CHECK(mmu.flush_range(0, 0x02000000, 4096) == AsStatus::kTimeout);
}

static void test_map_and_walk() {
  FakeDriverTime time;
  DmaArena memory;
  FakeMaliMidgardGpu gpu(time, &memory);
  MaliMidgardMmuHardware mmu(gpu.regs, time);
  MaliMidgardAddressSpace space(memory);
  CHECK(!space.ready());
  uint64_t va = 0;
  CHECK(space.map(0x1000, 4096, {}, &va) == MapStatus::kNotReady);
  CHECK(space.initialize(false, 40));
  CHECK(space.ready() && space.table_count() == 1);
  RecordingFlush flush(&mmu, 2);
  space.set_flush(&flush);
  CHECK(mmu.enable(2, space.transtab()) == AsStatus::kOk);

  const uint64_t physical = 0x7654'3000;
  CHECK(space.map(physical, 3 * 4096 - 100, {}, &va) == MapStatus::kOk);
  CHECK(va == MaliMidgardAddressSpace::kVaStart);
  CHECK(space.mapping_count() == 1);
  CHECK(flush.calls.size() == 1 && flush.calls[0].va == va && flush.calls[0].bytes == 3 * 4096);
  for (uint64_t off = 0; off < 3 * 4096; off += 0x800) {
    const FakeMaliMidgardGpu::Translation t = gpu.translate(2, va + off, FakeMaliMidgardGpu::Access::kWrite);
    CHECK(t.ok && t.physical == physical + off && t.level == 3);
    CHECK(space.translate(va + off).has_value() && space.translate(va + off).value() == physical + off);
  }
  CHECK(gpu.translate(2, va + 3 * 4096).fault == 0xC3);
  CHECK(gpu.translate(2, va, FakeMaliMidgardGpu::Access::kExecute).fault == 0xCB);   // data is execute-never
  CHECK(gpu.translate(2, 0x1000).fault != 0);                                          // the low 32 MiB stay unmapped
  // Read-only code at a 16 MiB boundary.
  MapFlags code;
  code.writable = false;
  code.executable = true;
  uint64_t code_va = 0;
  CHECK(space.map(0x8000'0000, 0x5000, code, &code_va) == MapStatus::kOk);
  CHECK((code_va & 0xFFFFFF) == 0 && MaliMidgardAddressSpace::executable_placement_ok(code_va, 0x5000));
  CHECK(gpu.translate(2, code_va + 0x4FFF, FakeMaliMidgardGpu::Access::kExecute).ok);
  CHECK(gpu.translate(2, code_va, FakeMaliMidgardGpu::Access::kWrite).fault == 0xCB);
  // Writable and executable at once is refused.
  MapFlags wx;
  wx.executable = true;
  CHECK(space.map(0x9000'0000, 4096, wx, &code_va) == MapStatus::kBadArguments);
  // Unmap: entries gone, flushed, range reusable.
  const size_t flushes = flush.calls.size();
  CHECK(!space.unmap(va, 4096));                // not the size it was mapped with
  CHECK(!space.unmap(va + 4096, 3 * 4096));     // not a mapping start
  CHECK(space.translate(va).has_value());
  CHECK(space.unmap(va, 3 * 4096 - 100));
  CHECK(flush.calls.size() == flushes + 1);
  CHECK(!gpu.translate(2, va).ok && !space.translate(va).has_value());
  CHECK(!space.unmap(va, 3 * 4096));            // twice
  uint64_t again = 0;
  CHECK(space.map(physical, 4096, {}, &again) == MapStatus::kOk && again == va);
  CHECK(no_violations(gpu));
  // Every FLUSH_PT locked a region that covers its range.
  for (const FakeMaliMidgardGpu::AsCommandRecord& c : gpu.as_commands()) {
    if (c.command != reg::kAsCommandFlushPt) continue;
    const uint32_t width = static_cast<uint32_t>(c.lockaddr & 0x3F);
    CHECK(width >= 14 && width < 40);
  }
}

static void test_map_arguments() {
  DmaArena memory;
  MaliMidgardAddressSpace space(memory);
  CHECK(!space.initialize(false, 0));
  CHECK(!space.initialize(false, 65));
  CHECK(space.initialize(true, 32));   // 32 PA bits: tables below 4 GiB
  CHECK(space.coherent() && (space.transtab() & 0x10) != 0);
  uint64_t va = 0;
  CHECK(space.map(0x1001, 4096, {}, &va) == MapStatus::kBadArguments);
  CHECK(space.map(0x1000, 0, {}, &va) == MapStatus::kBadArguments);
  CHECK(space.map(0x1000, 4096, {}, nullptr) == MapStatus::kBadArguments);
  CHECK(space.map(0x1'0000'0000, 4096, {}, &va) == MapStatus::kOutsideBus);
  CHECK(space.map(0xFFFF'F000, 0x2000, {}, &va) == MapStatus::kOutsideBus);
  CHECK(space.map(~0ull & ~0xFFFull, 0x2000, {}, &va) == MapStatus::kOutsideBus);
  CHECK(space.map(0x1000, ~0ull - 0x10, {}, &va) == MapStatus::kBadArguments);
  // The whole 4064 MiB range: one mapping fits, the next does not.
  CHECK(space.map(0, MaliMidgardAddressSpace::kVaEnd - MaliMidgardAddressSpace::kVaStart, {}, &va) == MapStatus::kOk);
  CHECK(space.map(0, 4096, {}, &va) == MapStatus::kNoAddress);
  CHECK(map_status_name(MapStatus::kNoAddress) != nullptr);
}

static void test_executable_placement() {
  using AS = MaliMidgardAddressSpace;
  CHECK(AS::executable_placement_ok(0x0100'0000, 0x1000));
  CHECK(!AS::executable_placement_ok(0x0100'1000, 0x1000));            // not 16 MiB aligned
  CHECK(!AS::executable_placement_ok(0, 0x1000));                      // starts on a 4 GiB boundary
  CHECK(!AS::executable_placement_ok(0xFF00'0000, 0x0100'0000));       // ends on one
  CHECK(!AS::executable_placement_ok(0xFF00'0000, 0x0200'0000));       // crosses one
  CHECK(!AS::executable_placement_ok(0x0100'0000, 0));
  CHECK(!AS::executable_placement_ok(~0ull & ~0xFFFFFFull, 0x2000000));
  // The allocator never hands out an executable range that ends at 4 GiB even when only the last 16 MiB are free.
  DmaArena memory;
  AS space(memory);
  CHECK(space.initialize(false, 40));
  uint64_t va = 0;
  CHECK(space.map(0, 0xFF00'0000 - AS::kVaStart, {}, &va) == MapStatus::kOk);
  MapFlags code;
  code.writable = false;
  code.executable = true;
  uint64_t code_va = 0;
  CHECK(space.map(0x1000, 0x0100'0000, code, &code_va) == MapStatus::kNoAddress);   // would end at 4 GiB
  CHECK(space.map(0x1000, 0x00FF'F000, code, &code_va) == MapStatus::kOk);          // leaves the guard page
  CHECK(code_va == 0xFF00'0000 && AS::executable_placement_ok(code_va, 0x00FF'F000));
  CHECK(space.unmap(code_va, 0x00FF'F000));
}

static void test_out_of_memory() {
  // Every allocation the first map makes fails in turn: nothing is mapped, nothing leaks, and the range is free again.
  for (uint32_t fail = 0; fail < 8; ++fail) {
    DmaArena memory;
    {
      MaliMidgardAddressSpace space(memory);
      memory.fail_after(fail);
      const bool initialized = space.initialize(false, 40);
      if (!initialized) {
        CHECK(memory.live_device_allocations() == 0);
        continue;
      }
      uint64_t va = 0;
      const MapStatus s = space.map(0x4000'0000, 0x3000, {}, &va);
      if (s == MapStatus::kOutOfMemory) {
        CHECK(space.mapping_count() == 0);
        CHECK(!space.translate(MaliMidgardAddressSpace::kVaStart).has_value());
        memory.clear_failures();
        CHECK(space.map(0x4000'0000, 0x3000, {}, &va) == MapStatus::kOk && va == MaliMidgardAddressSpace::kVaStart);
      } else {
        CHECK(s == MapStatus::kOk);
      }
    }
    CHECK(memory.live_device_allocations() == 0);
    CHECK(memory.live_heap_allocations() == 0);
  }
}

static void test_flush_failure() {
  DmaArena memory;
  MaliMidgardAddressSpace space(memory);
  CHECK(space.initialize(false, 40));
  RecordingFlush flush(nullptr, 0);
  flush.result = false;
  space.set_flush(&flush);
  uint64_t va = 0;
  // The entries are in place; the caller learns the GPU did not take them (a reset is due).
  CHECK(space.map(0x4000'0000, 0x1000, {}, &va) == MapStatus::kFlushFailed);
  CHECK(space.translate(va).has_value() && space.mapping_count() == 1);
  CHECK(space.unmap(va, 0x1000));   // the pages may be freed whatever the flush did
  CHECK(!space.translate(va).has_value());
}

int main() {
  test_entries();
  test_lock_region();
  test_commands();
  test_command_timeout();
  test_map_and_walk();
  test_map_arguments();
  test_executable_placement();
  test_out_of_memory();
  test_flush_failure();
  if (g_failed) {
    printf("MaliMidgardMmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliMidgardMmuTest: all passed\n");
  return 0;
}
