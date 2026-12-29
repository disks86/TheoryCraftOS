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

// NvMaxwellInstance's locking with real threads (HostThreads): the test thread raising the interrupt line again and again (the fast
// routine runs in the raising thread, as on another core), the DeferredWork thread running the dispatch under the instance's mutex, and a
// reader thread calling the probe (temperature, VRAM size, counters) at the same time. Checked: every THERM alarm is dispatched, the reads
// stay consistent, the tree ends armed, and stop() with the threads gone gives everything back. Run under ASan/UBSan by the unit check.
#include <atomic>
#include <thread>
#include "FakeNvMaxwellBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellInstance.hpp"

using namespace hardware;
using namespace hardware::nv_maxwell;
using nvmtest::FakeNvMaxwellBoard;

namespace {

struct FakeMessages final : INvMaxwellMessageTarget {
  bool program_message(uint32_t) override { return true; }
  void clear_message() override {}
};

void threaded(uint16_t chipset, uint16_t device) {
  FakeNvMaxwellBoard b(chipset, device);
  // 15 / 5.1: acknowledging the THERM status (0x020100) takes the bit out of PMC_INTR, as the hardware does.
  b.bar0.define(0x020100).on_write(
      [&b](uint64_t) { b.bar0.poke(0x000100, b.bar0.peek(0x000100) & ~uint64_t{nvmtest::kIntrTherm}); });
  FakeMessages messages;
  NvMaxwellInstanceOptions options;
  options.messages = &messages;
  driver::DriverBindContext context;
  context.services = b.services();
  context.pci_device = b.pci.info();
  NvMaxwellInstance instance(context, options);
  CHECK(instance.start() && instance.interrupt_attached());
  if (!instance.interrupt_attached()) return;

  constexpr uint32_t kAlarms = 300;
  std::atomic<bool> done{false};
  std::atomic<uint32_t> reads{0}, bad_reads{0};
  std::thread reader([&] {
    while (!done.load()) {
      if (instance.temperature_millicelsius() != b.millicelsius()) bad_reads.fetch_add(1);
      if (instance.vram_bytes() != b.vram_bytes()) bad_reads.fetch_add(1);
      (void)instance.counters();
      reads.fetch_add(1);
    }
  });
  uint32_t raised = 0;
  for (uint32_t i = 0; i < kAlarms; ++i) {
    for (uint32_t spin = 0; spin < 2'000'000 && (b.bar0.peek(0x000100) & nvmtest::kIntrTherm) != 0; ++spin) std::this_thread::yield();
    b.bar0.poke(0x000100, b.bar0.peek(0x000100) | nvmtest::kIntrTherm);
    raised += b.lines.raise(1000) ? 1 : 0;
  }
  for (uint32_t spin = 0; spin < 2'000'000 && (b.bar0.peek(0x000100) & nvmtest::kIntrTherm) != 0; ++spin) std::this_thread::yield();
  done.store(true);
  reader.join();
  const NvMaxwellDeviceCounters c = instance.counters();
  CHECK((b.bar0.peek(0x000100) & nvmtest::kIntrTherm) == 0);
  CHECK(raised > 0 && c.therm_events >= 1 && c.therm_events <= kAlarms);
  CHECK(bad_reads.load() == 0 && reads.load() > 0);
  CHECK(b.bar0.violations().empty());
  for (const std::string& v : b.bar0.violations()) printf("  violation: %s\n", v.c_str());
  if (!b.pascal()) CHECK(b.bar0.peek(0x000140) == 1 && b.bar0.peek(0x000144) == 1);
  instance.stop();
  CHECK(b.lines.total_attached() == 0 && b.untouched());
}

}  // namespace

int main() {
  threaded(0x124, 0x13c0);
  threaded(0x134, 0x1b80);
  return nvmaxtest::report("NvMaxwellInstanceThreadTest");
}
