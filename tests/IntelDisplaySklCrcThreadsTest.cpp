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

// CRC capture (document 12.16.8, section 17) from several threads: for each of three pipes an interrupt thread half feeds CRC-done
// results while a reader drains the ring, and on pipe C a third thread closes and reopens the capture all the time. Every entry a
// reader gets is one the producer made, in increasing frame order; on the pipes that stay open nothing is lost or duplicated beyond
// what the drop counter reports.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklUserApi.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

int main() {
  DisplayInfo info;
  info.platform = Platform::TigerLake;
  info.version = 12;
  info.pipe_mask = 0x7;
  for (uint8_t& p : info.planes_per_pipe) p = 5;
  RegisterModel r("display", 0x200000);
  // PIPE_CRC_RES returns the frame number the producer stored last (the producer of a pipe is its only writer).
  IntelDisplaySklCrc crc(r, info);
  IntelDisplaySklCrcCapture cap(crc, info);
  constexpr uint32_t kFrames = 20000;
  for (uint8_t p = 0; p < 3; ++p) CHECK(cap.open(p, "pipe") == 0);
  std::atomic<bool> done[3] = {false, false, false};
  std::vector<std::thread> threads;
  uint64_t received[3] = {}, out_of_order[3] = {}, wrong[3] = {};
  for (uint8_t p = 0; p < 3; ++p) {
    threads.emplace_back([&, p] {
      for (uint32_t f = 1; f <= kFrames; ++f) {
        r.poke(0x60064u + 0x1000u * p, f * 7u + p);
        cap.on_crc_done(p, f);
      }
      done[p].store(true, std::memory_order_release);
    });
    threads.emplace_back([&, p] {
      CrcEntry e[16];
      uint32_t last = 0;
      for (;;) {
        const bool finished = done[p].load(std::memory_order_acquire);
        const uint32_t n = cap.read(p, ArrayView<CrcEntry>(e, 16));
        for (uint32_t i = 0; i < n; ++i) {
          out_of_order[p] += e[i].frame <= last;
          wrong[p] += e[i].crc != e[i].frame * 7u + p;
          last = e[i].frame;
          ++received[p];
        }
        if (finished && n == 0) break;
      }
    });
  }
  std::atomic<bool> stop_toggling{false};
  std::thread toggler([&] {
    while (!stop_toggling.load(std::memory_order_acquire)) {
      cap.close(2);
      const int32_t s = cap.open(2, "plane1");
      CHECK(s == 0 || s == uapi::kEbusy);
    }
  });
  for (auto& t : threads) t.join();
  stop_toggling.store(true, std::memory_order_release);
  toggler.join();
  for (uint8_t p = 0; p < 3; ++p) {
    CHECK(out_of_order[p] == 0 && wrong[p] == 0);
    CHECK(received[p] <= kFrames - 2);
  }
  // Pipes A and B never closed: every result after the first two arrived or was counted as dropped.
  for (uint8_t p = 0; p < 2; ++p) CHECK(received[p] + cap.dropped(p) == kFrames - 2);
  if (g_failed) {
    printf("IntelDisplaySklCrcThreadsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklCrcThreadsTest: passed\n");
  return 0;
}
