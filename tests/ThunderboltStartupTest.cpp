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

// ThunderboltStartup on real threads (HostThreads.cpp; with the address and undefined behaviour sanitizers, and again with ThreadSanitizer): a USB4 controller that never answers
// must not hold up whoever starts it, must end in a failure with its reason, and may be given up at any moment.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <map>
#include <vector>
#include "FakeThunderbolt.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"
#include "Hardware/Bus/Thunderbolt/ThunderboltStartup.hpp"
#include "Kernel/Sync.hpp"

namespace hardware {
void delay_us(uint64_t us) { kernel::sleep_us(us >= 200 && us < 1000 ? 1000 : us); }   // (a short sleep takes a tick of the scheduler, as in the kernel)
}  // namespace hardware

using namespace hardware;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// DMA memory in the low 2 GiB, as the kernel's pool. Threads share it.
struct TestAllocator final : allocators::IAllocator {
  kernel::Mutex mutex;
  std::map<void*, size_t> dma;
  long live = 0;
  void* allocate(uint64_t size) override { return allocate_aligned(size, 16); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t al = alignment < 16 ? 16 : alignment;
    __atomic_add_fetch(&live, 1, __ATOMIC_RELAXED);
    return aligned_alloc(al, (size + al - 1) / al * al);
  }
  void* allocate_dma(uint64_t size, uint64_t) override {
    const size_t rounded = (size + 4095) / 4096 * 4096;
    void* p = mmap(nullptr, rounded, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (p == MAP_FAILED) return nullptr;
    kernel::ScopedMutex guard(mutex);
    dma[p] = rounded;
    __atomic_add_fetch(&live, 1, __ATOMIC_RELAXED);
    return p;
  }
  void deallocate(void* p) override {
    if (!p) return;
    __atomic_sub_fetch(&live, 1, __ATOMIC_RELAXED);
    kernel::ScopedMutex guard(mutex);
    auto it = dma.find(p);
    if (it != dma.end()) { munmap(p, it->second); dma.erase(it); } else free(p);
  }
};

// A USB4 host interface with nothing alive behind its registers: they keep what is written, say it has 12 hops, and no descriptor is ever worked on.
struct SilentController final : IPciBus {
  alignas(4096) uint8_t registers[ThunderboltDriver::kRegisterBytes] = {};
  PciDeviceInfo info{{0xC6, 0, 5}, 0x1022, 0x158D, 0x0C, 0x03, 0x40};
  bool has_bar = true;
  SilentController() { MmioRegion(reinterpret_cast<uint64_t>(registers), sizeof registers).write32(tb_reg::kCaps, 12); }
  const char* name() const override { return "silent"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t, PciDeviceInfo* out) const override { *out = info; return true; }
  uint32_t read32(PciAddress, uint16_t) const override { return 0; }
  void write32(PciAddress, uint16_t, uint32_t) const override {}
  uint64_t memory_bar(PciAddress, uint8_t) const override { return has_bar ? reinterpret_cast<uint64_t>(registers) : 0; }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }
};

static uint64_t now_ms() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * 1000 + static_cast<uint64_t>(ts.tv_nsec) / 1000000;
}

// The firmware's rings are stopped before the function loses the firmware's memory.
struct Ownership final : IDmaOwnership {
  const SilentController& chip;
  uint32_t claims = 0;
  bool rings_off = false;
  explicit Ownership(const SilentController& c) : chip(c) {}
  void claim(PciAddress) override {
    ++claims;
    MmioRegion r(reinterpret_cast<uint64_t>(chip.registers), sizeof chip.registers);
    rings_off = r.read32(tb_reg::kTxOptionsBase) == 0 && r.read32(tb_reg::kRxOptionsBase) == 0;
  }
  void release(PciAddress) override {}
};

int main() {
  TestAllocator alloc;
  static SilentController chip;
  fake_tb::FakeMapper mapper;
  {   // the caller goes on at once, sees when it is over, and gets the reason
    ThunderboltDriver driver(alloc);
    CHECK(ThunderboltDriver::supports(chip.info));
    CHECK(driver.attach(chip, chip.info, mapper) && driver.outcome() == ThunderboltDriver::Outcome::NotStarted);
    ThunderboltStartup startup(driver);
    CHECK(!startup.finished());
    const uint64_t start = now_ms();
    startup.begin();
    CHECK(now_ms() - start < 500 && !startup.finished());
    startup.begin();                                         // (a second call does nothing)
    uint32_t turns = 0;
    while (!startup.finished() && now_ms() - start < 60000) { ++turns; kernel::sleep_us(4000); }
    CHECK(turns > 50 && startup.finished());
    CHECK(now_ms() - start < 3500);                          // (four tries of half a second, by the clock and not by the sum of the sleeps)
    CHECK(startup.finish() == ThunderboltDriver::Outcome::ControllerFailed && StringView(driver.message()).equals("the router does not answer"));
    CHECK(startup.finish() == ThunderboltDriver::Outcome::ControllerFailed);   // (again: the same answer)
  }
  CHECK(alloc.live == 0 && alloc.dma.empty());
  {   // given up in the middle (a shutdown): waits for the thread, leaves nothing behind
    ThunderboltDriver driver(alloc);
    CHECK(driver.attach(chip, chip.info, mapper));
    ThunderboltStartup startup(driver);
    startup.begin();
  }
  CHECK(alloc.live == 0 && alloc.dma.empty());
  {   // rings the firmware left on
    MmioRegion r(reinterpret_cast<uint64_t>(chip.registers), sizeof chip.registers);
    r.write32(tb_reg::kTxOptionsBase, tb_reg::kRingFlagEnable | tb_reg::kRingFlagRaw);
    r.write32(tb_reg::kRxOptionsBase, tb_reg::kRingFlagEnable | tb_reg::kRingFlagRaw);
    Ownership ownership(chip);
    g_dma_ownership = &ownership;
    ThunderboltDriver driver(alloc);
    CHECK(driver.attach(chip, chip.info, mapper) && driver.leftover_rings() == 2 && ownership.claims == 1 && ownership.rings_off);
    g_dma_ownership = nullptr;
  }
  {   // registers that cannot be reached: attach() says so, and bringing it up anyway changes nothing
    ThunderboltDriver driver(alloc);
    chip.has_bar = false;
    CHECK(!driver.attach(chip, chip.info, mapper) && driver.outcome() == ThunderboltDriver::Outcome::BarUnmapped);
    chip.has_bar = true;
    mapper.fail = true;
    CHECK(!driver.attach(chip, chip.info, mapper) && driver.outcome() == ThunderboltDriver::Outcome::BarUnmapped);
    CHECK(driver.start(chip, chip.info, mapper) == ThunderboltDriver::Outcome::BarUnmapped);
    mapper.fail = false;
    ThunderboltStartup startup(driver);
    startup.begin();
    CHECK(startup.finish() == ThunderboltDriver::Outcome::BarUnmapped && startup.finished());
    PciDeviceInfo other = chip.info;
    other.prog_if = 0x30;                                    // (an xHCI)
    CHECK(!driver.attach(chip, other, mapper) && driver.outcome() == ThunderboltDriver::Outcome::UnknownDevice);
  }
  CHECK(alloc.live == 0 && alloc.dma.empty());
  {   // never begun
    ThunderboltDriver driver(alloc);
    CHECK(driver.attach(chip, chip.info, mapper));
    ThunderboltStartup startup(driver);
    CHECK(startup.finish() == ThunderboltDriver::Outcome::NotStarted && !startup.finished());
  }
  CHECK(alloc.live == 0 && alloc.dma.empty());
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("thunderbolt startup tests passed\n");
  return 0;
}
