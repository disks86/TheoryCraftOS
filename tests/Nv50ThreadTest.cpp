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

// The device used from several threads at once, against the board model (tests/FakeNv50Board.hpp), with real threads
// (tests/HostThreads.cpp): the poll thread of 14.1 runs the deferred pass while worker threads open channels, create objects, map and
// unmap VM ranges, start, kick and close channels, and a reader asks for the statistics and per-channel state; a stray interrupt call
// hits the fast routine meanwhile (not armed: it must not touch the board). At the end every channel is gone, the device stops with the
// poll thread joined, and every allocation is back. Meant to be run once under -fsanitize=thread as well (DriverArchitecture 7.3).
#include <atomic>
#include <cstring>
#include <sys/resource.h>
#include <thread>
#include <vector>
#include "FakeNv50Board.hpp"
#include "FakeNv50Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Device.hpp"

using namespace hardware::nv_nv50;
namespace mf = hardware::nv_memfifo;
using nv50test::FakeNv50Board;
using S = Nv50FifoStatus;

namespace {

constexpr int kWorkers = 4;
constexpr int kRounds = 12;

void workers(uint16_t chipset) {
  FakeNv50Board board(chipset);
  Nv50Device device(board.arena, board.bar0, board.time, board.vram);
  Nv50DeviceConfig config;
  config.pci_device_id = FakeNv50Board::default_device(chipset);
  config.bar1_bytes = nv50test::kBar1Bytes;
  config.bar3_bytes = nv50test::kBar3Bytes;
  CHECK(device.start(config));
  const Nv50Chip chip = nv50test::chip(chipset);
  // No MSI: the device polls from its own thread (14.1), which takes the device mutex for every pass.
  CHECK(device.enable_interrupts(nullptr));
  CHECK(device.polling() && device.threaded());

  std::atomic<int> failures{0};
  std::atomic<int> channels{0};
  std::atomic<bool> done{false};
  std::vector<std::thread> threads;
  for (int t = 0; t < kWorkers; ++t) {
    threads.emplace_back([&, t] {
      for (int round = 0; round < kRounds; ++round) {
        uint32_t id = 0;
        if (device.open_channel(&id) != S::Ok) {
          ++failures;
          continue;
        }
        ++channels;
        const uint32_t handle = 0xbe000000u | (static_cast<uint32_t>(t) << 8) | static_cast<uint32_t>(round);
        failures += device.create_object(id, handle, chip.row->class_3d) != S::Ok;
        failures += device.create_object(id, handle, chip.row->class_3d) != S::Exists;   // (same handle again: refused)
        mf::NvMemFifoMapRequest map;
        map.va = 0x2000000 + (uint64_t{static_cast<uint32_t>(t)} << 20);
        map.bytes = 0x10000;
        map.physical = 0x100000 + (uint64_t{static_cast<uint32_t>(t)} << 16);
        map.page_shift = 16;
        failures += device.map(id, map) != S::Ok;
        failures += device.start_channel(id, 0x1000000, 512) != S::Ok;
        failures += device.kick(id, 1) != S::Ok;
        failures += device.channel_faulted(id);
        failures += device.unmap(id, map.va, map.bytes) != S::Ok;
        failures += device.close_channel(id) != S::Ok;
      }
    });
  }
  // A reader of the statistics and the per-channel state, and stray calls of the fast routine (the line is shared with someone else).
  std::thread reader([&] {
    while (!done.load()) {
      const Nv50InterruptStats s = device.stats();
      failures += s.device_lost;
      for (uint32_t id = 1; id < 8; ++id) {
        (void)device.graph_errors(id);
        (void)device.graph_context_lost(id);
      }
      failures += device.interrupt();   // not armed while polling: false, and nothing written
      (void)device.status();
    }
  });
  for (std::thread& thread : threads) thread.join();
  done.store(true);
  reader.join();
  CHECK(failures.load() == 0);
  CHECK(channels.load() == kWorkers * kRounds);
  const Nv50InterruptStats s = device.stats();
  CHECK(s.fast_calls == s.not_mine && s.fast_calls > 0);
  CHECK(s.passes > 0);   // the poll thread ran the deferred pass meanwhile
  CHECK(device.running());
  device.stop();
  CHECK(!device.running() && !device.threaded());
  CHECK(board.bar0.violations().empty() && board.vram.violations == 0);
  CHECK(board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == 0);
}

struct Messages final : INv50MessageTarget {
  bool program_message(uint32_t) override { return true; }
  void clear_message() override {}
  void rearm_through_config() override { ++config_rearms; }
  int config_rearms = 0;
};

Nv50DeviceConfig config_for(uint16_t chipset) {
  Nv50DeviceConfig config;
  config.pci_device_id = FakeNv50Board::default_device(chipset);
  config.bar1_bytes = nv50test::kBar1Bytes;
  config.bar3_bytes = nv50test::kBar3Bytes;
  return config;
}

// With a scheduler, the MSI path runs the deferred pass in its own thread and is armed.
void message_thread() {
  FakeNv50Board board(0x84);
  Nv50Device device(board.arena, board.bar0, board.time, board.vram);
  CHECK(device.start(config_for(0x84)));
  Messages m;
  CHECK(device.enable_interrupts(&m));
  CHECK(device.threaded() && !device.polling());
  CHECK(board.bar0.writes_to(0x140).back() == 1);
  CHECK(!device.enable_interrupts(&m));   // already armed
  device.stop();
  CHECK(!device.threaded());
  CHECK(board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == 0);
}

// No thread can be started (RLIMIT_NPROC of 0 makes pthread_create fail for an unprivileged user): neither the deferred-work thread nor
// the poll thread exists, so the device is not armed, says why, and enable_interrupts fails, for the MSI and the polling case alike.
void no_thread() {
  rlimit saved{};
  CHECK(getrlimit(RLIMIT_NPROC, &saved) == 0);
  for (const bool msi : {true, false}) {
    FakeNv50Board board(0x84);
    Nv50Device device(board.arena, board.bar0, board.time, board.vram);
    CHECK(device.start(config_for(0x84)));
    Messages m;
    board.bar0.clear_log();
    rlimit none = saved;
    none.rlim_cur = 0;
    CHECK(setrlimit(RLIMIT_NPROC, &none) == 0);
    const bool enabled = device.enable_interrupts(msi ? &m : nullptr);
    const bool any_thread = device.threaded();
    CHECK(setrlimit(RLIMIT_NPROC, &saved) == 0);
    if (any_thread) {
      // (a privileged user ignores the limit: nothing to check)
      CHECK(enabled);
      device.stop();
      continue;
    }
    CHECK(!enabled);
    CHECK(!device.polling() && !device.poll());
    CHECK(std::strstr(device.status(), "interrupt service not started") != nullptr);
    CHECK(board.bar0.writes_to(0x140).empty());   // never armed
    CHECK(m.config_rearms == 0);
    CHECK(!device.interrupt());                   // not armed: not this device's
    device.stop();
    CHECK(board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == 0);
  }
}

}  // namespace

int main() {
  message_thread();
  no_thread();
  workers(0x84);   // G84: PGRAPH TLB flush with the idle wait (9.3), PMPEG and PCRYPT running
  workers(0xa3);   // GT215: the GT215 family layout
  return nv50test::report("Nv50ThreadTest");
}
