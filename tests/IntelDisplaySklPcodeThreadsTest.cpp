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

// The pcode mailbox from several threads at once (IntelDisplaySklPcode, document 6.2): one mailbox serves the whole GPU, so the
// object's mutex must keep each transaction's DATA writes, command and reply together. The fake pcode takes a few reads to complete
// a command; every thread checks that it gets the reply to its own request and that no transaction finds the mailbox busy.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPcode.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;
using Pc = IntelDisplaySklPcode;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

class HostTime final : public hardware::driver::ITimeSource {
 public:
  uint64_t now_us() const override {
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

void test_threads() {
  RegisterModel r("pcode", 0x200000);
  std::atomic<uint32_t> reads_left{0};
  std::atomic<uint32_t> busy_seen{0};
  // A command completes on the third read of MAILBOX after it; the reply is DATA0 with its top half inverted.
  r.define(Pc::kMailbox)
      .on_write([&](uint64_t v) {
        if (v & Pc::kReady) {
          if (reads_left.load() != 0) busy_seen.fetch_add(1);   // a second command while one runs: the lock failed
          reads_left.store(3);
        }
      })
      .on_read([&](uint64_t v) {
        if (!(v & Pc::kReady)) return v;
        if (reads_left.fetch_sub(1) == 1) {
          r.poke(Pc::kData0, r.peek(Pc::kData0) ^ 0xFFFF0000u);
          return v & ~uint64_t{Pc::kReady | 0xFF};
        }
        return v;
      });
  HostTime time;
  Pc mailbox(r, time);
  constexpr uint32_t kThreads = 4, kEach = 200;
  std::atomic<uint32_t> wrong{0}, failed{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < kEach; ++i) {
        const uint32_t request = (t << 12) | i;
        uint32_t data0 = request;
        const PcodeStatus status = mailbox.read(pcode::kReadMemLatency, &data0, nullptr);
        if (status != PcodeStatus::Ok) failed.fetch_add(1);
        else if (data0 != (request ^ 0xFFFF0000u)) wrong.fetch_add(1);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(failed.load() == 0);
  CHECK(wrong.load() == 0);
  CHECK(busy_seen.load() == 0);
}

}  // namespace

int main() {
  test_threads();
  if (g_failed) {
    printf("IntelDisplaySklPcodeThreadsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklPcodeThreadsTest: all passed\n");
  return 0;
}
