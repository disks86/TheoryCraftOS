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

// The channel table of GspRm.md 15.4 with real threads (tests/HostThreads.cpp): four owner threads add and remove their own channels while
// two event threads mark channels dead from made-up RC_TRIGGERED events and a reader counts. Every add of a free (engine, chid) pair must
// succeed, every remove of an own channel must find it, a mark must name the channel of that pair, and the counts must add up at the end.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChannelErrors.hpp"

using namespace hardware::nv_gsp;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kOwners = 4, kChannelsPerOwner = 64, kRounds = 300;

uint32_t handle_of(uint32_t owner, uint32_t i) { return 0xf1f00000u | (owner << 8) | i; }

}  // namespace

int main() {
  drivertest::DmaArena arena;
  NvGspChannelTable table(arena);
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> marked{0};
  std::vector<std::thread> threads;
  for (uint32_t owner = 0; owner < kOwners; ++owner) {
    threads.emplace_back([&, owner] {
      // Owner `owner` uses engine type 1 + owner and chids 0..63; every round adds all, then removes the even ones and re-adds them.
      for (uint32_t round = 0; round < kRounds; ++round) {
        for (uint32_t i = 0; i < kChannelsPerOwner; ++i) {
          if (round == 0) CHECK(table.add(handle_of(owner, i), 1 + owner, i));
        }
        for (uint32_t i = 0; i < kChannelsPerOwner; i += 2) CHECK(table.remove(handle_of(owner, i)));
        for (uint32_t i = 0; i < kChannelsPerOwner; i += 2) CHECK(table.add(handle_of(owner, i), 1 + owner, i));
      }
    });
  }
  for (uint32_t e = 0; e < 2; ++e) {
    threads.emplace_back([&, e] {
      uint32_t n = e;
      while (!stop.load()) {
        NvGspRcTriggered rc;
        rc.engine_type = 1 + n % kOwners;
        rc.chid = (n * 7) % kChannelsPerOwner;
        uint32_t handle = 0;
        if (table.mark_dead(rc, &handle)) {
          CHECK(handle == handle_of(rc.engine_type - 1, rc.chid));
          ++marked;
        }
        ++n;
      }
    });
  }
  threads.emplace_back([&] {
    while (!stop.load()) {
      const uint64_t count = table.count();
      CHECK(count <= kOwners * kChannelsPerOwner);
      CHECK(table.dead_count() <= kOwners * kChannelsPerOwner);
    }
  });
  for (uint32_t i = 0; i < kOwners; ++i) threads[i].join();
  stop.store(true);
  for (uint32_t i = kOwners; i < threads.size(); ++i) threads[i].join();
  CHECK(table.count() == kOwners * kChannelsPerOwner);
  CHECK(marked.load() > 0);
  // Only the odd channels were never re-added, so only they and the last re-added even ones can be dead; the sum cannot exceed the count.
  uint64_t dead = 0;
  for (uint32_t owner = 0; owner < kOwners; ++owner) {
    for (uint32_t i = 1; i < kChannelsPerOwner; i += 2) dead += table.dead(handle_of(owner, i));
  }
  CHECK(dead <= table.dead_count());
  if (g_failed.load()) {
    printf("NvGspChannelThreadTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("NvGspChannelThreadTest: all passed (%llu marks)\n", static_cast<unsigned long long>(marked.load()));
  return 0;
}
