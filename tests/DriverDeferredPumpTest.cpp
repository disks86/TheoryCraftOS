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

// Host test of driver::DeferredWork (Driver/InterruptLines.hpp) where no thread can be started (the kernel before its scheduler runs; here tests/KernelStubs.cpp,
// whose spawn() gives no thread): the owner pumps the routine from its own loop. The threaded mode is covered by tests/DriverRegistryTest.cpp.
//
//   g++ -std=c++20 -O1 -g -fsanitize=address,undefined -I src tests/DriverDeferredPumpTest.cpp tests/KernelStubs.cpp src/Kernel/Sync.cpp
#include <stdint.h>
#include <stdio.h>
#include "Hardware/Driver/InterruptLines.hpp"

using namespace hardware::driver;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Device {
  DeferredWork work;
  uint32_t runs = 0;
  uint32_t status = 0;        // what the "interrupt" left for the thread half
  uint32_t handled = 0;
  bool resignal = false;
};
// The fast half: as a unit's interrupt routine does it.
bool on_interrupt(void* context) {
  Device* device = static_cast<Device*>(context);
  device->status |= 1;
  device->work.signal();
  return true;
}
void on_work(void* context) {
  Device* device = static_cast<Device*>(context);
  ++device->runs;
  device->handled |= device->status;
  device->status = 0;
  if (device->resignal) {       // the routine finds more to do and asks for another run
    device->resignal = false;
    device->work.signal();
  }
}

}  // namespace

int main() {
  {
    Device device;
    // No thread here: start() says so, and the routine waits for pump().
    CHECK(!device.work.start("pump-test", &on_work, &device) && !device.work.threaded());
    CHECK(!device.work.pump() && device.runs == 0);                    // nothing was signalled
    SharedInterruptLine line;
    CHECK(line.add(&on_interrupt, &device));
    CHECK(line.dispatch() && device.runs == 0 && device.status == 1);  // the interrupt alone runs nothing
    CHECK(device.work.pump() && device.runs == 1 && device.handled == 1 && device.status == 0);
    CHECK(!device.work.pump() && device.runs == 1);                    // once per signal
    // Several signals before a pump are one run.
    for (uint32_t i = 0; i < 5; ++i) (void)line.dispatch();
    CHECK(device.work.pump() && !device.work.pump() && device.runs == 2);
    // A routine that signals itself runs again at the next pump, not inside the first.
    device.resignal = true;
    device.work.signal();
    CHECK(device.work.pump() && device.runs == 3 && device.work.pump() && device.runs == 4 && !device.work.pump());
    // After stop() nothing runs, signalled or not; it can be started again.
    device.work.signal();
    device.work.stop();
    CHECK(!device.work.pump() && device.runs == 4);
    device.work.signal();
    CHECK(!device.work.pump());
    CHECK(!device.work.start("pump-test", &on_work, &device));
    CHECK(device.work.pump() && device.runs == 5);                     // (the signal that came while it was stopped was kept)
    CHECK(line.remove(&on_interrupt, &device, [] {}) && line.empty());
    device.work.signal();                                              // destroyed with a signal pending: nothing runs
  }
  if (g_failed) {
    printf("DriverDeferredPumpTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("DriverDeferredPumpTest: all passed\n");
  return 0;
}
