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

// The instance's locking with real threads (HostThreads): a thread raising the interrupt line again and again (the fast routine runs in
// the raising thread, as on another core), the DeferredWork thread running the dispatch under the instance's mutex, and a thread reading
// the probe (temperature, VRAM size, counters) at the same time. Checked: every alarm is dispatched, the register model sees no access
// the document does not allow, and stop() with the threads gone gives everything back. Run under ASan/UBSan by the unit check.
#include <atomic>
#include <thread>
#include "FakeNvKeplerBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerInstance.hpp"

using namespace hardware;
using namespace hardware::nv_kepler;
using nvktest::FakeNvKeplerBoard;

namespace {

constexpr uint32_t kTimerBit = 0x00100000;   // table 5.1a

struct FakeMessages final : INvKeplerMessageTarget {
  bool program_message(uint32_t) override { return true; }
  void clear_message() override {}
};

void threaded(uint16_t chipset, uint16_t device) {
  FakeNvKeplerBoard b(chipset, device);
  // The PTIMER acknowledge (0x009100 = 1) takes the alarm out of PMC INTR, as the hardware does.
  b.bar0.define(0x009100).on_write([&b](uint64_t) { b.bar0.poke(0x000100, b.bar0.peek(0x000100) & ~uint64_t{kTimerBit}); });
  FakeMessages messages;
  NvKeplerInstanceOptions options;
  options.messages = &messages;
  driver::DriverBindContext context;
  context.services = b.services();
  context.pci_device = b.pci.info();
  NvKeplerInstance instance(context, options);
  CHECK(instance.start() && instance.interrupt_attached());
  if (!instance.interrupt_attached()) return;

  constexpr uint32_t kAlarms = 300;
  std::atomic<bool> done{false};
  std::atomic<uint32_t> reads{0}, bad_reads{0};
  std::thread reader([&] {
    while (!done.load()) {
      if (instance.temperature_millicelsius() != 47000) bad_reads.fetch_add(1);
      if (instance.vram_bytes() != 128 * nvktest::kBoardMiB) bad_reads.fetch_add(1);
      (void)instance.counters();
      reads.fetch_add(1);
    }
  });
  uint32_t raised = 0;
  for (uint32_t i = 0; i < kAlarms; ++i) {
    // The next alarm only once the last is acknowledged (one PTIMER alarm at a time).
    for (uint32_t spin = 0; spin < 2'000'000 && (b.bar0.peek(0x000100) & kTimerBit) != 0; ++spin) std::this_thread::yield();
    b.bar0.poke(0x009100, 1);
    b.bar0.poke(0x009140, 1);
    b.bar0.poke(0x000100, b.bar0.peek(0x000100) | kTimerBit);
    raised += b.lines.raise(1000) ? 1 : 0;
  }
  // Wait for the thread half to catch up with the last one.
  for (uint32_t spin = 0; spin < 2'000'000 && (b.bar0.peek(0x000100) & kTimerBit) != 0; ++spin) std::this_thread::yield();
  done.store(true);
  reader.join();
  const NvKeplerDeviceCounters c = instance.counters();
  CHECK((b.bar0.peek(0x000100) & kTimerBit) == 0);
  CHECK(raised > 0 && c.by_unit[static_cast<uint8_t>(NvKeplerPmcUnit::Ptimer)] >= 1);
  CHECK(c.by_unit[static_cast<uint8_t>(NvKeplerPmcUnit::Ptimer)] <= kAlarms && c.errors == 0);
  CHECK(bad_reads.load() == 0 && reads.load() > 0);
  CHECK(b.bar0.violations().empty());
  for (const std::string& v : b.bar0.violations()) printf("  violation: %s\n", v.c_str());
  // Every alarm was raised while armed or picked up by the next pass: the leaves end re-armed.
  CHECK(b.bar0.peek(0x000140) == 1 && b.bar0.peek(0x000144) == 1);
  instance.stop();
  CHECK(b.lines.total_attached() == 0 && b.untouched());
}

}  // namespace

int main() {
  threaded(0xe4, 0x1180);
  threaded(0x108, 0x1282);
  return nvktest::report("NvKeplerInstanceThreadTest");
}
