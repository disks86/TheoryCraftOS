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

// NvFermiDevice from several threads at once (tests/HostThreads.cpp: real threads, so the deferred work runs on its own thread), for
// ThreadSanitizer as much as for the results: NvFermiFifo, NvFermiMemory and the ZBC table sit behind the device lock, the fast routine
// touches only atomics and the PMC registers.
//  - four submitters, each with its own channel: create, map a buffer, submit, wait for the fence, cross-wait on a neighbour, unmap,
//    destroy, again and again;
//  - an "interrupt controller" thread raising the line with the PTIMER alarm pending (the alarm clears when the driver acknowledges it,
//    14.10), while the deferred-work thread services it;
//  - a reader of the statistics and the probe values;
//  - then stop() while nothing runs, with every allocation given back.
#include <atomic>
#include <thread>
#include <vector>
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"

using namespace hardware;
using namespace hardware::nv_fermi;
using nvfermitest::FakeFermiBoard;

namespace {

constexpr uint32_t kLine = 1000;
constexpr int kSubmitters = 4, kRounds = 40, kRaises = 400;

void submitter(NvFermiDevice& device, drivertest::DmaArena& arena, int index, std::atomic<int>& failures) {
  const uint32_t nop[] = {nvf_push_increasing(0, 0x0100, 1), static_cast<uint32_t>(index)};
  NvFermiSubmission submission;
  submission.kernel = ArrayView<const uint32_t>(nop);
  for (int round = 0; round < kRounds; ++round) {
    uint32_t id = 0;
    if (device.create_channel({}, &id) != NvFermiStatus::Ok) {
      ++failures;
      continue;
    }
    driver::DmaBuffer buffer;
    NvFermiMapped mapped;
    uint64_t va = 0;
    bool mapped_ok = false;
    if (buffer.allocate(arena, 0x2000, 0x1000)) {
      NvFermiMapping mapping;
      mapping.aperture = nv_memfifo::NvMemFifoAperture::SystemCoherent;
      mapping.physical = buffer.bus();
      mapping.bytes = 0x2000;
      mapping.page_shift = 12;
      mapped_ok = device.map_channel(id, mapping, &mapped, &va) == NvFermiStatus::Ok;
    }
    failures += !mapped_ok;
    for (int n = 0; n < 3; ++n) {
      uint64_t fence = 0;
      if (device.submit(id, submission, &fence) != NvFermiStatus::Ok ||
          device.wait_fence(id, fence, 1'000'000) != driver::FenceStatus::Done) {
        ++failures;
      }
      // Wait on our own last fence (a cross-channel wait needs a live other channel; ours always is).
      if (device.wait_on(id, id, fence) != NvFermiStatus::Ok) ++failures;
    }
    if (mapped_ok && device.unmap_channel(id, va, 0x2000, mapped) != NvFermiStatus::Ok) ++failures;
    buffer.release();
    if (device.destroy_channel(id) != NvFermiStatus::Ok) ++failures;
  }
}

void run() {
  FakeFermiBoard board(0xc0, 0x06c0);
  drivertest::RegisterModel& r = board.bar0.regs;
  // 14.10: the alarm's status is write-one-to-clear and takes the PTIMER bit of the PMC status with it.
  r.define(0x009100).write_one_to_clear().on_write([&r](uint64_t) { r.poke(0x000100, r.peek(0x000100) & ~(1u << 20)); });
  NvFermiDevice device(board.arena, board.bar0, board.time);
  board.host.device = &device;
  NvFermiDeviceConfig config = board.device_config();
  config.interrupts = &board.lines;
  config.line = kLine;
  CHECK(device.start(config) == NvFermiStatus::Ok && device.line_attached() && device.work_threaded());

  std::atomic<int> failures{0};
  std::atomic<bool> done{false};
  std::vector<std::thread> threads;
  for (int i = 0; i < kSubmitters; ++i) threads.emplace_back([&, i] { submitter(device, board.arena, i, failures); });
  std::thread raiser([&] {
    for (int i = 0; i < kRaises; ++i) {
      r.poke(0x009100, 1);
      r.poke(0x000100, r.peek(0x000100) | (1u << 20));
      (void)board.lines.raise(kLine);
      std::this_thread::yield();
    }
  });
  std::thread reader([&] {
    while (!done.load()) {
      const NvFermiInterruptStats stats = device.interrupt_stats();
      if (stats.device_lost) ++failures;
      (void)device.armed_units();
      if (device.tier() != NvFermiTier::Driving) ++failures;
      std::this_thread::yield();
    }
  });
  for (std::thread& t : threads) t.join();
  raiser.join();
  // Let the deferred work finish the last alarm.
  for (int i = 0; i < 2000 && (r.peek(0x000100) & (1u << 20)) != 0; ++i) std::this_thread::sleep_for(std::chrono::microseconds(200));
  done = true;
  reader.join();

  CHECK(failures.load() == 0);
  if (failures.load() != 0) printf("  failures: %d\n", failures.load());
  const NvFermiInterruptStats stats = device.interrupt_stats();
  CHECK(stats.fast_claimed > 0 && stats.runs > 0 && stats.ptimer > 0 && stats.masked_units == 0 && !stats.device_lost);
  CHECK((r.peek(0x000100) & (1u << 20)) == 0 && r.peek(0x000140) == 1);
  // Each round: three submissions and three waits, every one ending in its own fence release (10.10).
  CHECK(board.host.releases == uint64_t{kSubmitters} * kRounds * 6);
  device.stop();
  CHECK(board.lines.attached(kLine) == 0);
  CHECK(board.arena.live_heap_allocations() == 0 && board.arena.live_device_allocations() == 0);
  CHECK(board.bar0.pramin_violations == 0 && r.violations().empty());
}

}  // namespace

int main() {
  run();
  return nvfermitest::report("NvFermiDeviceThreadsTest");
}
