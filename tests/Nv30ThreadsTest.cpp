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

// The Nv30 unit's lock-free shared state under real threads (docs/Hardware/DriverArchitecture.md section 7.3, "Concurrency"): the
// software objects of the NV10 software class (NV30NV40.md sections 10 and 12), which the PFIFO interrupt half reads and counts into
// while threads register and remove handles (under the device's channel lock) and the display side takes the PAGE_FLIP counts. Run
// under ThreadSanitizer as well as ASan/UBSan (status file, "How to check").
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeNv30Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Fifo.hpp"

using namespace hardware::nv_nv30;

namespace {

constexpr uint32_t kChannels = 8;
constexpr uint32_t kRounds = 20000;
constexpr uint32_t kFixedHandle = 0x6e;      // registered before the threads start and never removed
constexpr uint32_t kChurnBase = 0x1000;      // handles the registration threads add and remove

// Two interrupt-side threads (each over half of the channels) bind the fixed software object and issue PAGE_FLIPs; registration threads add and remove other handles under one lock (the channel
// lock); consumers take the counts. Every PAGE_FLIP the interrupt side reported as handled is taken exactly once.
void software_objects_threads() {
  Nv30SoftwareObjects software;
  for (uint32_t c = 0; c < kChannels; ++c) CHECK(software.add(c, kFixedHandle));

  std::atomic<uint64_t> handled{0};
  std::atomic<uint64_t> taken{0};
  std::atomic<uint32_t> failures{0};
  std::atomic<bool> stop{false};
  std::mutex channel_lock;
  std::vector<std::thread> threads;

  for (uint32_t half = 0; half < 2; ++half) {
    threads.emplace_back([&, half] {
      for (uint32_t round = 0; round < kRounds; ++round) {
        const uint32_t channel = half * (kChannels / 2) + round % (kChannels / 2);
        const uint32_t subchannel = round % 8;
        if (!software.bind_object(channel, subchannel, kFixedHandle)) failures.fetch_add(1);
        if (software.method(channel, subchannel, kNv30MethodPageFlip, round)) handled.fetch_add(1);
        else failures.fetch_add(1);
        // A method the software class does not have is never counted.
        if (software.method(channel, subchannel, 0x0104, round)) failures.fetch_add(1);
        // Another object bound on the subchannel takes it from the software class: its methods are not ours any more.
        if (software.bind_object(channel, subchannel, 0xdead0000 + round)) failures.fetch_add(1);
        if (software.method(channel, subchannel, kNv30MethodPageFlip, round)) failures.fetch_add(1);
      }
    });
  }
  for (uint32_t r = 0; r < 2; ++r) {
    threads.emplace_back([&, r] {
      for (uint32_t round = 0; round < kRounds / 4; ++round) {
        const uint32_t channel = (round + r) % kChannels;
        const uint32_t handle = kChurnBase + r * kRounds + round;
        std::lock_guard<std::mutex> hold(channel_lock);
        // Slot 0 holds the fixed handle; the other three are free for churn, so the add always finds one (the lock serializes the two).
        if (!software.add(channel, handle)) failures.fetch_add(1);
        software.remove(channel, handle);
      }
    });
  }
  for (uint32_t k = 0; k < 2; ++k) {
    threads.emplace_back([&, k] {
      while (!stop.load(std::memory_order_acquire)) {
        for (uint32_t c = k; c < kChannels; c += 2) {
          uint32_t data = 0;
          taken.fetch_add(software.take_page_flips(c, &data));
        }
      }
    });
  }
  for (uint32_t t = 0; t < 4; ++t) threads[t].join();
  stop.store(true, std::memory_order_release);
  for (uint32_t t = 4; t < threads.size(); ++t) threads[t].join();
  for (uint32_t c = 0; c < kChannels; ++c) taken.fetch_add(software.take_page_flips(c, nullptr));

  CHECK(failures.load() == 0);
  CHECK(handled.load() == 2ull * kRounds);
  CHECK(taken.load() == handled.load());
  // The churn left only the fixed handle: each channel takes three more handles and then is full.
  for (uint32_t c = 0; c < kChannels; ++c) {
    for (uint32_t k = 1; k < kNv30SoftwareHandles; ++k) CHECK(software.add(c, 0x9000 + k));
    CHECK(!software.add(c, 0x9100));
  }
}

}  // namespace

int main() {
  software_objects_threads();
  return nv30test::report("Nv30ThreadsTest");
}
