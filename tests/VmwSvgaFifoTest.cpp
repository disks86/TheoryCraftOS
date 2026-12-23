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

// The SVGA II FIFO (Svga.md 7.1 step 14.4, 10.2) against the device model: the set-up and its read-back check, commands written in place and across
// the wrap with and without SVGA_FIFO_CAP_RESERVE (the device never sees a partial command), the doorbell compare-and-exchange, waiting for space with
// a slow device, the 3 s lock-up, corrupt pointers, the FIFO registers that exist only above MIN, and several writer threads.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeVmwSvgaDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFifo.hpp"

using namespace hardware::vmw_svga;
using namespace vmwsvgatest;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

struct Rig {
  explicit Rig(const DeviceConfig& c) : device(c), registers(Personality::Svga2, device), fifo(registers, device.fifo(), time) {
    if (identify(registers, &device.fifo(), true, info) != IdentifyStatus::Ok) CHECK(false);
  }
  FakeVmwSvgaDevice device;
  VmwSvgaRegisterFile registers;
  FakeDriverTime time;
  VmwSvgaFifo fifo;
  VmwSvgaDeviceInfo info;
};

std::vector<uint8_t> update(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  const uint32_t words[5] = {cmd::kUpdate, x, y, w, h};
  std::vector<uint8_t> out(20);
  for (int i = 0; i < 5; ++i)
    for (int b = 0; b < 4; ++b) out[i * 4 + b] = static_cast<uint8_t>(words[i] >> (8 * b));
  return out;
}
std::vector<uint8_t> fence(uint32_t id) {
  std::vector<uint8_t> out(8);
  const uint32_t words[2] = {cmd::kFence, id};
  for (int i = 0; i < 2; ++i)
    for (int b = 0; b < 4; ++b) out[i * 4 + b] = static_cast<uint8_t>(words[i] >> (8 * b));
  return out;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

void test_configure() {
  DeviceConfig c;
  Rig rig(c);
  CHECK(!rig.fifo.configured());
  CHECK(rig.fifo.write(view(update(0, 0, 1, 1))) == FifoStatus::NotConfigured);
  CHECK(rig.fifo.configure(rig.info, true) == FifoSetupStatus::Ok);
  CHECK(rig.fifo.configured());
  CHECK(rig.fifo.min() == 291 * 4 + 4 - 4 + (4096 - 291 * 4));   // MEM_REGS 291 -> 1164, raised to 4096
  CHECK(rig.fifo.min() == 4096);
  CHECK(rig.fifo.max() == c.fifo_bytes);
  CHECK(rig.device.fifo_word(reg::kFifoNextCmd) == 4096 && rig.device.fifo_word(reg::kFifoStop) == 4096);
  CHECK(rig.device.fifo_word(reg::kFifoBusy) == 0);
  CHECK(rig.device.fifo_word(reg::kFifoGuest3dHwversion) == reg::kHwversionCurrent);
  CHECK(rig.device.reg_value(reg::kRegConfigDone) == 1);
  CHECK(rig.fifo.capabilities() == c.fifo_capabilities);
  CHECK(rig.fifo.hardware_version() == reg::kHwversionWs8B1);
  CHECK(rig.fifo.has_register(reg::kFifoFence));
  CHECK(rig.fifo.has_register(reg::kFifoBusy));
  CHECK(!rig.fifo.has_register(1024));

  // Without announcing 3D, the guest version stays 0.
  Rig quiet(c);
  CHECK(quiet.fifo.configure(quiet.info, false) == FifoSetupStatus::Ok);
  CHECK(quiet.device.fifo_word(reg::kFifoGuest3dHwversion) == 0);

  // Not extended: MIN 16 raised to 4096; no capability word, no FIFO registers above 3 used.
  DeviceConfig basic;
  basic.capabilities = 0;
  Rig b(basic);
  CHECK(b.fifo.configure(b.info, true) == FifoSetupStatus::Ok);
  CHECK(b.fifo.min() == 4096 && b.fifo.capabilities() == 0);
  CHECK(b.fifo.hardware_version() == 0 || b.fifo.has_register(reg::kFifo3dHwversion));

  // A huge MEM_REGS: MIN above the default page.
  DeviceConfig big;
  big.mem_regs = 2048;
  Rig g(big);
  CHECK(g.fifo.configure(g.info, true) == FifoSetupStatus::Ok);
  CHECK(g.fifo.min() == 8192);
}

void test_configure_failures() {
  {  // MEM_SIZE larger than the mapped memory.
    DeviceConfig c;
    c.fifo_bytes = 512 * 1024;
    Rig rig(c);
    CHECK(rig.fifo.configure(rig.info, true) == FifoSetupStatus::NoMemory);
    CHECK(rig.device.config_done_writes == 0);
  }
  {  // No FIFO at all.
    DeviceConfig c;
    c.fifo_bytes = 0;
    Rig rig(c);
    CHECK(rig.fifo.configure(rig.info, true) == FifoSetupStatus::NoMemory);
  }
  {  // Too small a ring (below 10 KiB after MIN).
    DeviceConfig c;
    c.fifo_bytes = 12 * 1024;
    Rig rig(c);
    CHECK(rig.fifo.configure(rig.info, true) == FifoSetupStatus::TooSmall);
  }
  {  // MEM_REGS beyond the FIFO.
    DeviceConfig c;
    c.mem_regs = 0x7FFFFFFF;
    Rig rig(c);
    CHECK(rig.fifo.configure(rig.info, true) == FifoSetupStatus::TooSmall);
  }
  {  // MIN reads back >= MAX: CONFIG_DONE is withdrawn.
    DeviceConfig c;
    Rig rig(c);
    rig.device.corrupt_readback = true;
    CHECK(rig.fifo.configure(rig.info, true) == FifoSetupStatus::TooSmall);
    CHECK(rig.device.reg_value(reg::kRegConfigDone) == 0);
    CHECK(!rig.fifo.configured());
    CHECK(fifo_setup_status_name(FifoSetupStatus::TooSmall)[0] != 0);
  }
}

void test_write_reserve() {
  DeviceConfig c;
  Rig rig(c);
  CHECK(rig.fifo.configure(rig.info, true) == FifoSetupStatus::Ok);
  CHECK(rig.fifo.write(view(update(1, 2, 3, 4))) == FifoStatus::Ok);
  CHECK(rig.device.executed.size() == 1);
  CHECK(rig.device.executed[0].id == cmd::kUpdate && rig.device.executed[0].words[4] == 4);
  CHECK(rig.device.fifo_word(reg::kFifoReserved) == 0);
  CHECK(rig.device.ring_empty());
  // The doorbell: BUSY was 0, so SYNC was written with the generic reason; the model clears BUSY when idle.
  CHECK(!rig.device.sync_writes.empty() && rig.device.sync_writes.back() == reg::kSyncGeneric);
  // While the device is "busy" (BUSY word 1), a ping does not write SYNC.
  rig.device.set_fifo_word(reg::kFifoBusy, 1);
  const size_t syncs = rig.device.sync_writes.size();
  rig.device.stalled = true;
  CHECK(rig.fifo.write(view(fence(7))) == FifoStatus::Ok);
  CHECK(rig.device.sync_writes.size() == syncs);
  rig.device.stalled = false;
  rig.device.process();
  CHECK(rig.device.fifo_word(reg::kFifoFence) == 7);
  CHECK(rig.fifo.fence() == 7);

  // Bad sizes.
  std::vector<uint8_t> odd(6, 0);
  CHECK(rig.fifo.write(view(odd)) == FifoStatus::BadSize);
  CHECK(rig.fifo.write(ConstByteView()) == FifoStatus::BadSize);
  std::vector<uint8_t> huge(c.fifo_bytes - 4096, 0);
  CHECK(rig.fifo.write(view(huge)) == FifoStatus::TooLarge);
}

// Writes until the ring has wrapped several times, with the device draining after every write; checks every command arrives whole and in order.
void wrap_run(bool reserve) {
  DeviceConfig c;
  c.fifo_bytes = c.fifo_memory_bytes = 16 * 1024;   // 12 KiB ring
  if (!reserve) c.fifo_capabilities &= ~reg::kFifoCapReserve;
  Rig rig(c);
  CHECK(rig.fifo.configure(rig.info, true) == FifoSetupStatus::Ok);
  const uint32_t count = 2000;   // 40 KB of commands through a 12 KiB ring
  for (uint32_t i = 0; i < count; ++i) CHECK(rig.fifo.write(view(update(i, i + 1, i + 2, i + 3))) == FifoStatus::Ok);
  CHECK(!rig.device.command_error);
  CHECK(rig.device.executed.size() == count);
  bool in_order = true;
  for (uint32_t i = 0; i < rig.device.executed.size(); ++i) {
    const auto& e = rig.device.executed[i];
    in_order &= e.id == cmd::kUpdate && e.words.size() == 5 && e.words[1] == i && e.words[4] == i + 3;
  }
  CHECK(in_order);
  if (!reserve) {
    // Without RESERVE the bytes were published one dword at a time.
    CHECK(rig.device.fifo_word(reg::kFifoReserved) == 0);
  }
}

void test_wrap() {
  wrap_run(true);
  wrap_run(false);
}

void test_partial_publication() {
  // Without RESERVE, a device that looks at the ring between the dword publications sees a partial command and waits for the rest.
  DeviceConfig c;
  c.fifo_capabilities &= ~reg::kFifoCapReserve;
  Rig rig(c);
  CHECK(rig.fifo.configure(rig.info, true) == FifoSetupStatus::Ok);
  // Simulate by publishing only part of a command by hand, then running the device.
  const uint32_t min = rig.fifo.min();
  rig.device.set_fifo_word(min / 4, cmd::kUpdate);
  rig.device.set_fifo_word(min / 4 + 1, 5);
  rig.device.set_fifo_word(reg::kFifoNextCmd, min + 8);
  rig.device.process();
  CHECK(rig.device.executed.empty());
  CHECK(rig.device.partial_waits == 1);
  // Reset the pointers (the device consumed nothing) and let the FIFO write a whole command from there.
  rig.device.set_fifo_word(reg::kFifoNextCmd, min);
  CHECK(rig.fifo.write(view(update(5, 6, 7, 8))) == FifoStatus::Ok);
  CHECK(rig.device.executed.size() == 1 && rig.device.executed[0].words[1] == 5);
}

void test_full_and_lockup() {
  DeviceConfig c;
  c.fifo_bytes = c.fifo_memory_bytes = 16 * 1024;
  Rig rig(c);
  CHECK(rig.fifo.configure(rig.info, true) == FifoSetupStatus::Ok);
  // A slow device: consumes one command per occasion.
  rig.device.consume_limit = 20;
  rig.device.process_one_in = 4;
  for (uint32_t i = 0; i < 1500; ++i) CHECK(rig.fifo.write(view(update(i, 0, 1, 1))) == FifoStatus::Ok);
  CHECK(rig.fifo.full_waits() > 0);
  bool saw_fifofull = false;
  for (uint32_t r : rig.device.sync_writes) saw_fifofull |= r == reg::kSyncFifofull;
  CHECK(saw_fifofull);
  rig.device.consume_limit = 0;
  rig.device.process_one_in = 1;
  rig.device.process();
  CHECK(rig.device.executed.size() == 1500);

  // A stalled device: the ring fills, then after 3 s the FIFO gives up.
  rig.device.stalled = true;
  FifoStatus last = FifoStatus::Ok;
  uint32_t written = 0;
  for (uint32_t i = 0; i < 2000 && last == FifoStatus::Ok; ++i) {
    last = rig.fifo.write(view(update(i, 0, 1, 1)));
    written += last == FifoStatus::Ok;
  }
  CHECK(last == FifoStatus::LockedUp);
  CHECK(written > 0 && written <= (16 * 1024 - 4096) / 20);
  CHECK(rig.time.now_us() >= VmwSvgaFifo::kLockupTimeoutUs);
  CHECK(fifo_status_name(FifoStatus::LockedUp)[0] != 0);
}

struct Waiter final : IVmwSvgaFifoWaiter {
  FakeVmwSvgaDevice* device = nullptr;
  FakeDriverTime* time = nullptr;
  uint32_t calls = 0;
  bool wait_for_fifo_progress(uint64_t timeout_us) override {
    ++calls;
    // The interrupt path: time passes, the device drains, progress is reported.
    time->advance(timeout_us < 500 ? timeout_us : 500);
    device->process();   // (process() ignores process_one_in)
    return true;
  }
};

void test_waiter() {
  DeviceConfig c;
  c.fifo_bytes = c.fifo_memory_bytes = 16 * 1024;
  Rig rig(c);
  CHECK(rig.fifo.configure(rig.info, true) == FifoSetupStatus::Ok);
  Waiter waiter;
  waiter.device = &rig.device;
  waiter.time = &rig.time;
  rig.fifo.set_waiter(&waiter);
  rig.device.consume_limit = 20;   // slow: one command on one occasion in 4, so the ring fills
  rig.device.process_one_in = 4;
  for (uint32_t i = 0; i < 2000; ++i) CHECK(rig.fifo.write(view(update(i, 0, 1, 1))) == FifoStatus::Ok);
  CHECK(rig.fifo.full_waits() > 0);
  CHECK(waiter.calls > 0);
  CHECK(!rig.device.command_error);
}

void test_corrupt_pointers() {
  DeviceConfig c;
  Rig rig(c);
  CHECK(rig.fifo.configure(rig.info, true) == FifoSetupStatus::Ok);
  rig.device.stalled = true;
  rig.device.set_fifo_word(reg::kFifoStop, 8);   // below MIN
  CHECK(rig.fifo.write(view(update(0, 0, 1, 1))) == FifoStatus::Corrupt);
  rig.device.set_fifo_word(reg::kFifoStop, rig.fifo.min() + 2);   // unaligned
  CHECK(rig.fifo.write(view(update(0, 0, 1, 1))) == FifoStatus::Corrupt);
  rig.device.set_fifo_word(reg::kFifoStop, rig.fifo.min());
  rig.device.set_fifo_word(reg::kFifoNextCmd, c.fifo_bytes);   // at MAX
  CHECK(rig.fifo.write(view(update(0, 0, 1, 1))) == FifoStatus::Corrupt);
}

void test_registers_above_min() {
  DeviceConfig c;
  c.mem_regs = 8;   // only words 0..7 exist: MIN = 32 raised to 4096 by the driver, but the device's own count is what MEM_REGS says
  Rig rig(c);
  CHECK(rig.fifo.configure(rig.info, true) == FifoSetupStatus::Ok);
  // The driver raised MIN to 4096, so the registers below it exist from the driver's side.
  CHECK(rig.fifo.has_register(reg::kFifoFence));
  // Cursor bypass 3 and pitch lock with their capabilities.
  CHECK(rig.fifo.set_cursor(1, 10, 20));
  CHECK(rig.device.fifo_word(reg::kFifoCursorOn) == 1 && rig.device.fifo_word(reg::kFifoCursorX) == 10 && rig.device.fifo_word(reg::kFifoCursorY) == 20);
  CHECK(rig.device.fifo_word(reg::kFifoCursorCount) == 1);
  CHECK(rig.fifo.set_cursor(0, 10, 20));
  CHECK(rig.device.fifo_word(reg::kFifoCursorCount) == 2);
  CHECK(rig.fifo.store_pitchlock(4096));
  CHECK(rig.device.fifo_word(reg::kFifoPitchlock) == 4096);
  CHECK(rig.fifo.store_fence(99));
  CHECK(rig.fifo.fence() == 99);
  CHECK(rig.fifo.store_fence_goal(100));
  CHECK(rig.device.fifo_word(reg::kFifoFenceGoal) == 100);

  // Without the capabilities, refused.
  DeviceConfig none;
  none.fifo_capabilities = 0;
  Rig n(none);
  CHECK(n.fifo.configure(n.info, true) == FifoSetupStatus::Ok);
  CHECK(!n.fifo.set_cursor(1, 0, 0));
  CHECK(!n.fifo.store_pitchlock(4096));
  // Unconfigured: no registers.
  n.fifo.unconfigure();
  CHECK(!n.fifo.has_register(reg::kFifoFence));
  CHECK(!n.fifo.store_fence(1));
  CHECK(n.fifo.fence() == 0);
  CHECK(n.fifo.write(view(fence(1))) == FifoStatus::NotConfigured);
}

void test_threads() {
  DeviceConfig c;
  c.fifo_bytes = c.fifo_memory_bytes = 16 * 1024;
  Rig rig(c);
  CHECK(rig.fifo.configure(rig.info, true) == FifoSetupStatus::Ok);
  rig.device.consume_limit = 20;
  rig.device.process_one_in = 3;
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 500; ++i) CHECK(rig.fifo.write(view(update(t, i, 1, 1))) == FifoStatus::Ok);
    });
  }
  for (auto& thread : threads) thread.join();
  rig.device.consume_limit = 0;
  rig.device.process();
  CHECK(!rig.device.command_error);
  CHECK(rig.fifo.full_waits() > 0);
  CHECK(rig.device.executed.size() == 2000);
  // Per writer, its commands arrive in order.
  uint32_t next[4] = {0, 0, 0, 0};
  bool ordered = true;
  for (const auto& e : rig.device.executed) {
    const uint32_t t = e.words[1];
    ordered &= t < 4 && e.words[2] == next[t];
    if (t < 4) ++next[t];
  }
  CHECK(ordered);
}

}  // namespace

int main() {
  test_configure();
  test_configure_failures();
  test_write_reserve();
  test_wrap();
  test_partial_publication();
  test_full_and_lockup();
  test_waiter();
  test_corrupt_pointers();
  test_registers_above_min();
  test_threads();
  if (g_failed) {
    printf("VmwSvgaFifoTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VmwSvgaFifoTest: all passed\n");
  return 0;
}
