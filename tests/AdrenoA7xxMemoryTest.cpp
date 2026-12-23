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

// Memory of the Adreno A7xx unit (docs/Hardware/Qualcomm/AdrenoA7xx.md section 9): the kernel space in TTBR1 from the aperture start, the
// per-process spaces from 4 GiB and the bank's switch to split mode, the trap base outside every space, buffer kinds as page-table entries,
// the kernel buffers of 7.1 allocated through it, release with the TLB flush, the GMU space of 9.3 with the AdrenoGmu buffer layout at its
// exact addresses, the GMU bank programming, refusals, TLB timeouts, allocation failure at every index with nothing left behind, and four
// threads allocating and releasing at once (tests/HostThreads.cpp).
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxMemory.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
namespace cb = hardware::adreno_cs::cb;
namespace pte = hardware::adreno_cs::pte;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA740 = 0x43050a01;

struct Bank {
  drivertest::RegisterModel registers{"cb", cb::kBankBytes};
  drivertest::FakeDriverTime time;
  adreno_cs::AdrenoCsContextBank bank{registers, time};
  Bank() { registers.define(cb::kTlbStatus).reset_value(0); }
};

uint64_t ttbr(drivertest::RegisterModel& r, uint32_t offset) { return r.peek(offset) | r.peek(offset + 4) << 32; }

void test_gpu_spaces() {
  drivertest::DmaArena arena;
  AdrenoA7xxGpuMemory memory(arena, GpuSmmuConfig{});
  adreno_gmu::GpuBuffer early;
  CHECK(!memory.allocate_read_only(4096, &early));   // before initialize()
  CHECK(memory.initialize() == MemoryStatus::Ok);
  // 9.1: the kernel space is the TTBR1 half from its aperture start (above 16 MiB), the process range [4 GiB, 2^48).
  CHECK(memory.kernel_range().start == 0xffff000000000000ull);
  CHECK(memory.process_range().start == 0x100000000ull && memory.process_range().bytes == (1ull << 48) - 0x100000000ull);
  // Buffers before the bank is attached (the kernel buffers are allocated at probe).
  adreno_gmu::GpuBuffer ro, rw, priv;
  CHECK(memory.allocate_read_only(100, &ro) && ro.host.size() == 100 && ro.gpu_address >= memory.kernel_range().start);
  CHECK(memory.allocate_writable(5000, false, &rw) && rw.host.size() == 5000);
  CHECK(memory.allocate_writable(4096, true, &priv));
  CHECK(memory.live_buffers() == 3);
  bool zero = true;
  for (uint8_t b : rw.host) zero &= b == 0;
  CHECK(zero);
  // The page-table entries carry the kinds: read-only AP[2]; ordinary AP[1] (unprivileged); privileged neither.
  uint64_t entry = 0;
  uint32_t level = 0;
  CHECK(memory.kernel_space().entry_for(ro.gpu_address, &entry, &level));
  CHECK((entry & pte::kApReadOnly) != 0 && (entry & pte::kApUnprivileged) != 0);
  CHECK(memory.kernel_space().entry_for(rw.gpu_address + 4096, &entry, &level));   // the second page of the 5000-byte buffer
  CHECK((entry & pte::kApReadOnly) == 0 && (entry & pte::kApUnprivileged) != 0);
  CHECK(memory.kernel_space().entry_for(priv.gpu_address, &entry, &level));
  CHECK((entry & (pte::kApReadOnly | pte::kApUnprivileged)) == 0);
  CHECK(memory.kernel_space().translate(rw.gpu_address).has_value());
  CHECK(!memory.allocate(4096, 1u << 7, &early));   // an unknown flag
  CHECK(!memory.allocate_writable(0, false, &early));

  // A process space needs the bank.
  UniquePointer<adreno_cs::AdrenoCsAddressSpace> process;
  CHECK(memory.create_process_space(false, &process) == MemoryStatus::NotAttached);

  Bank b;
  CHECK(memory.attach(b.bank) == MemoryStatus::Ok && memory.attached());
  // 9.2: TTBR1 the kernel table, TTBR0 walks off (EPD0) until the first process.
  CHECK(ttbr(b.registers, cb::kTtbr1) == memory.kernel_ttbr() && memory.kernel_ttbr() == memory.kernel_space().root());
  CHECK((b.registers.peek(cb::kTcr) & cb::kTcrEpd0) != 0);
  CHECK(!b.bank.split_mode());

  CHECK(memory.create_process_space(false, &process) == MemoryStatus::Ok && process);
  CHECK(b.bank.split_mode() && ttbr(b.registers, cb::kTtbr0) == process->root());
  CHECK((b.registers.peek(cb::kTcr) & (cb::kTcrEpd0 | cb::kTcrEpd1)) == 0);
  CHECK(process->range().start == 0x100000000ull);
  // The trap base cannot be mapped in either space.
  CHECK(process->map_pinned(kUcheTrapBase, 0x10000, 4096, 0) == adreno_cs::VmStatus::BadArgument);
  // A second process: TTBR0 stays (the CP switches tables, 10.4).
  UniquePointer<adreno_cs::AdrenoCsAddressSpace> second;
  CHECK(memory.create_process_space(true, &second) == MemoryStatus::Ok && second->user_managed());
  CHECK(ttbr(b.registers, cb::kTtbr0) == process->root());

  // Release: the mapping goes, with the whole-context TLB flush.
  const size_t flushes = b.registers.writes_to(cb::kTlbiAll).size();
  memory.release(rw);
  CHECK(!memory.kernel_space().translate(rw.gpu_address).has_value());
  CHECK(b.registers.writes_to(cb::kTlbiAll).size() == flushes + 1);
  CHECK(memory.live_buffers() == 2);
  memory.release(rw);   // twice: nothing happens
  CHECK(memory.live_buffers() == 2);
  memory.release(ro);
  memory.release(priv);
  CHECK(memory.live_buffers() == 0);
  process = UniquePointer<adreno_cs::AdrenoCsAddressSpace>();
  second = UniquePointer<adreno_cs::AdrenoCsAddressSpace>();
  memory.detach();
}

void test_gpu_config() {
  drivertest::DmaArena arena;
  {
    GpuSmmuConfig config;
    config.ias = 20;
    AdrenoA7xxGpuMemory memory(arena, config);
    CHECK(memory.initialize() == MemoryStatus::BadConfig);
    Bank b;
    CHECK(memory.attach(b.bank) == MemoryStatus::NotReady);
  }
  {
    // Without split tables the process space is 4 GiB long (9.1).
    GpuSmmuConfig config;
    config.split = false;
    AdrenoA7xxGpuMemory memory(arena, config);
    CHECK(memory.initialize() == MemoryStatus::Ok);
    CHECK(memory.process_range().start == 0x100000000ull && memory.process_range().bytes == 0x100000000ull);
  }
  {
    // A bank whose TLB never syncs: attach reports it.
    AdrenoA7xxGpuMemory memory(arena, GpuSmmuConfig{});
    CHECK(memory.initialize() == MemoryStatus::Ok);
    Bank b;
    b.registers.define(cb::kTlbStatus).reset_value(cb::kTlbStatusActive).read_only();
    CHECK(memory.attach(b.bank) == MemoryStatus::BankTimeout);
    CHECK(!memory.attached());
  }
  CHECK(arena.live_device_allocations() == 0);
}

// The kernel buffers of 7.1 step 7 through this memory, with allocation failure at every index.
void test_kernel_buffers() {
  const Identity id = identify_chip_id(kA740);
  for (uint32_t n = 0;; ++n) {
    drivertest::DmaArena arena;
    AdrenoA7xxGpuMemory memory(arena, GpuSmmuConfig{});
    if (memory.initialize() != MemoryStatus::Ok) {
      CHECK(n < 4);   // the root table itself
      continue;
    }
    const uint64_t device_before = arena.live_device_allocations();
    const uint32_t tables_before = memory.kernel_space().table_count();
    AdrenoA7xxKernelBuffers buffers;
    arena.fail_after(n);
    const AdrenoA7xxKernelBuffers::Status status = buffers.allocate(memory, *id.chip, 4);
    arena.clear_failures();
    if (status == AdrenoA7xxKernelBuffers::Status::Ok) {
      CHECK(buffers.rings() == 4 && memory.live_buffers() > 8);
      // Every kernel buffer is in the kernel space.
      CHECK(buffers.ring(0).gpu_address() >= memory.kernel_range().start);
      buffers.release(memory);
      CHECK(memory.live_buffers() == 0);
      CHECK(n > 0);
      break;
    }
    CHECK(status == AdrenoA7xxKernelBuffers::Status::NoMemory);
    CHECK(memory.live_buffers() == 0);
    // Only the page tables made on the way remain (emptied tables are kept until the table goes, PageTableBuilder).
    CHECK(arena.live_device_allocations() == device_before + (memory.kernel_space().table_count() - tables_before));
    if (n > 400) {
      CHECK(false);
      break;
    }
  }
}

void test_gmu_space() {
  const Identity id = identify_chip_id(kA740);
  drivertest::DmaArena arena;
  AdrenoA7xxGmuMemory memory(arena, false);
  adreno_gmu::IAdrenoGmuMemory::Mapping m;
  CHECK(!memory.map(0x60000000, 4096, adreno_gmu::IAdrenoGmuMemory::Access::Privileged, &m));   // before initialize()
  CHECK(memory.initialize() == MemoryStatus::Ok);
  // Refusals: unaligned, empty, outside 0..0x80000000, wrapping.
  CHECK(!memory.map(0x60000800, 4096, adreno_gmu::IAdrenoGmuMemory::Access::WriteCombined, &m));
  CHECK(!memory.map(0x60000000, 0, adreno_gmu::IAdrenoGmuMemory::Access::WriteCombined, &m));
  CHECK(!memory.map(0x80000000, 4096, adreno_gmu::IAdrenoGmuMemory::Access::WriteCombined, &m));
  CHECK(!memory.map(0x7ffff000, 0x2000, adreno_gmu::IAdrenoGmuMemory::Access::WriteCombined, &m));

  // The buffers of 9.3 through the AdrenoGmu unit's layout.
  {
    adreno_gmu::AdrenoGmuBuffers buffers;
    CHECK(buffers.allocate(*id.gmu, adreno_gmu::PowerControl::Gmu, memory) == adreno_gmu::AdrenoGmuBuffers::Status::Ok);
    CHECK(buffers.has(adreno_gmu::AdrenoGmuBuffers::kDummy) && buffers.buffer(adreno_gmu::AdrenoGmuBuffers::kDummy).gmu_address == 0x60000000);
    CHECK(buffers.has(adreno_gmu::AdrenoGmuBuffers::kIcache) && buffers.buffer(adreno_gmu::AdrenoGmuBuffers::kIcache).gmu_address == 0x4000);
    CHECK(buffers.buffer(adreno_gmu::AdrenoGmuBuffers::kIcache).bytes == 16u * 1024 * 1024 - 16 * 1024);
    for (uint32_t kind = 0; kind < adreno_gmu::AdrenoGmuBuffers::kKindCount; ++kind) {
      if (!buffers.has(static_cast<adreno_gmu::AdrenoGmuBuffers::Kind>(kind))) continue;
      const auto& mapping = buffers.buffer(static_cast<adreno_gmu::AdrenoGmuBuffers::Kind>(kind));
      const Optional<uint64_t> physical = memory.translate(mapping.gmu_address);
      CHECK(physical.has_value() && physical.value() == driver::dma_bus_address(mapping.host.data()));
      const Optional<uint64_t> last = memory.translate(mapping.gmu_address + mapping.bytes - 4096);
      CHECK(last.has_value() && last.value() == driver::dma_bus_address(mapping.host.data()) + mapping.bytes - 4096);
    }
    // The fixed-address dummy is privileged (AP[1] clear), the log write-combined (unprivileged, non-cacheable MAIR index 0).
    uint64_t entry = 0;
    CHECK(memory.entry_for(0x60000000, &entry) && (entry & pte::kApUnprivileged) == 0);
    CHECK(memory.entry_for(buffers.buffer(adreno_gmu::AdrenoGmuBuffers::kLog).gmu_address, &entry));
    CHECK((entry & pte::kApUnprivileged) != 0 && ((entry >> pte::kAttrIndxShift) & 7) == adreno_cs::kMairNonCacheable);
    // An overlapping request is refused.
    CHECK(!memory.map(0x60001000, 4096, adreno_gmu::IAdrenoGmuMemory::Access::Privileged, &m));
    const uint32_t live = memory.live_mappings();
    CHECK(live >= 5);
    // Attach the GMU stream's bank: SCTLR off, MAIR, TTBR0 = the table, TTBR1 0, TCR T0SZ 32 with EPD1, CONTEXTIDR, FSR cleared, SCTLR on.
    Bank b;
    CHECK(memory.attach(b.registers, b.time) == MemoryStatus::Ok);
    const uint32_t root_low = static_cast<uint32_t>(memory.root());
    CHECK(b.registers.wrote_in_order({{cb::kSctlr, 0},
                                      {cb::kMair0, static_cast<uint32_t>(adreno_cs::kMairValue)},
                                      {cb::kTtbr0, root_low},
                                      {cb::kTcr, adreno_cs::tcr_value(32, false, false) | cb::kTcrEpd1},
                                      {cb::kSctlr, cb::kSctlrM | cb::kSctlrCfie},
                                      {cb::kTlbiAll, 1}}));
    CHECK((b.registers.peek(cb::kTcr) & 0x3f) == 32);   // T0SZ: a 32-bit space
    CHECK(ttbr(b.registers, cb::kTtbr1) == 0);
    // Release: every buffer unmapped, each with a TLB flush.
    const size_t flushes = b.registers.writes_to(cb::kTlbiAll).size();
    buffers.release();
    CHECK(memory.live_mappings() == 0);
    CHECK(b.registers.writes_to(cb::kTlbiAll).size() == flushes + live);
    CHECK(!memory.translate(0x60000000).has_value());
    memory.detach();
  }
  {
    // A bank that never syncs: attach fails and leaves translation off.
    Bank b;
    b.registers.define(cb::kTlbStatus).reset_value(cb::kTlbStatusActive).read_only();
    CHECK(memory.attach(b.registers, b.time) == MemoryStatus::BankTimeout);
    CHECK(b.registers.peek(cb::kSctlr) == 0);
    drivertest::RegisterModel small("small", 0x100);
    CHECK(memory.attach(small, b.time) == MemoryStatus::BadConfig);
  }
}

void test_gmu_failures() {
  const Identity id = identify_chip_id(kA740);
  for (uint32_t n = 0;; ++n) {
    drivertest::DmaArena arena;
    AdrenoA7xxGmuMemory memory(arena, false);
    if (memory.initialize() != MemoryStatus::Ok) continue;
    adreno_gmu::AdrenoGmuBuffers buffers;
    arena.fail_after(n);
    const adreno_gmu::AdrenoGmuBuffers::Status status = buffers.allocate(*id.gmu, adreno_gmu::PowerControl::Gmu, memory);
    arena.clear_failures();
    if (status == adreno_gmu::AdrenoGmuBuffers::Status::Ok) {
      buffers.release();
      CHECK(memory.live_mappings() == 0);
      break;
    }
    CHECK(status == adreno_gmu::AdrenoGmuBuffers::Status::MapFailed);
    CHECK(memory.live_mappings() == 0);
    if (n > 400) {
      CHECK(false);
      break;
    }
  }
}

// Four threads allocate and release buffers of every kind while a fifth creates process spaces.
void test_threads() {
  drivertest::DmaArena arena;
  AdrenoA7xxGpuMemory memory(arena, GpuSmmuConfig{});
  CHECK(memory.initialize() == MemoryStatus::Ok);
  Bank b;
  CHECK(memory.attach(b.bank) == MemoryStatus::Ok);
  std::vector<std::thread> threads;
  std::vector<int> failures(5, 0);
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 200; ++i) {
        adreno_gmu::GpuBuffer buffer;
        const bool ok = (i % 3 == 0) ? memory.allocate_read_only(4096 * (1 + i % 4), &buffer)
                                     : memory.allocate_writable(4096 * (1 + i % 5), (i & 1) != 0, &buffer);
        if (!ok || !memory.kernel_space().translate(buffer.gpu_address).has_value()) ++failures[t];
        buffer.host[0] = static_cast<uint8_t>(t);
        memory.release(buffer);
      }
    });
  }
  threads.emplace_back([&] {
    for (int i = 0; i < 20; ++i) {
      UniquePointer<adreno_cs::AdrenoCsAddressSpace> space;
      if (memory.create_process_space(false, &space) != MemoryStatus::Ok) ++failures[4];
    }
  });
  for (std::thread& t : threads) t.join();
  for (int f : failures) CHECK(f == 0);
  CHECK(memory.live_buffers() == 0);
  memory.detach();
}

}  // namespace

int main() {
  test_gpu_spaces();
  test_gpu_config();
  test_kernel_buffers();
  test_gmu_space();
  test_gmu_failures();
  test_threads();
  if (g_failed) {
    printf("AdrenoA7xxMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxMemoryTest: all passed\n");
  return 0;
}
