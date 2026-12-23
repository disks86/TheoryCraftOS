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

// The Gen7 concurrent-MMIO serialization (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md sections 15 and 16), with real threads: a BAR whose
// accesses record how many were in progress at once must never see two, also when the forcewake and uncore code of the wave 1 unit run
// on top of it from several threads; the try_ forms fail at once while an access is in progress.
#include <stdio.h>
#include <atomic>
#include <functional>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Serialized.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

using namespace hardware::intel_gen7;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// A BAR that counts the accesses in progress (each access lingers a little so that overlaps show) and answers like plain storage, with
// the forcewake acknowledges following their requests at once (enough for the wave 1 code to run on it).
class OverlapBar final : public hardware::driver::IRegisterSpace {
 public:
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    enter();
    uint64_t value = 0;
    if (offset == 0x130044 || offset == 0x130040 || offset == 0x130090) value = fw_ack.load();
    else if (offset == 0x120008) value = 0x40;   // GTFIFOCTL: plenty of room
    else value = cells[(offset / 4) % kCells].load();
    leave();
    (void)bytes;
    return value;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    enter();
    if (offset == 0xa188) {   // FORCEWAKE_MT (masked)
      const uint32_t mask = static_cast<uint32_t>(value >> 16);
      fw_ack = (fw_ack.load() & ~mask) | (static_cast<uint32_t>(value) & mask & 1u);
    } else {
      cells[(offset / 4) % kCells] = value;
    }
    leave();
    (void)bytes;
  }
  uint64_t length() const override { return 0x400000; }

  static constexpr uint32_t kCells = 1024;
  std::atomic<uint64_t> cells[kCells] = {};
  std::atomic<uint32_t> fw_ack{0};
  std::atomic<int> inside{0};
  std::atomic<int> most{0};
  std::atomic<uint64_t> accesses{0};
  std::function<void()> during;   // called once inside the next access (single-threaded parts of the test)

 private:
  void enter() {
    const int now = ++inside;
    int seen = most.load();
    while (now > seen && !most.compare_exchange_weak(seen, now)) {
    }
    ++accesses;
    if (during) {
      std::function<void()> hook = std::move(during);   // one shot
      during = nullptr;
      hook();
    }
    for (int i = 0; i < 50; ++i) std::atomic_signal_fence(std::memory_order_seq_cst);   // linger (not optimized away)
  }
  void leave() { --inside; }
};

void test_threads_raw() {
  OverlapBar bar;
  IntelGen7SerializedBar serialized(bar);
  constexpr int kThreads = 8, kLoops = 4000;
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kLoops; ++i) {
        // Neighbouring registers of one 64-byte line: the pattern that hangs the hardware.
        const uint32_t offset = 0x2030 + 4u * static_cast<uint32_t>((t + i) % 16);
        if (i & 1) serialized.write32(offset, static_cast<uint32_t>(i));
        else (void)serialized.read32(offset);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(bar.most.load() == 1);
  CHECK(bar.accesses.load() == uint64_t{kThreads} * kLoops);
  CHECK(bar.inside.load() == 0);
  printf("  contended accesses: %llu of %d\n", static_cast<unsigned long long>(serialized.contended()), kThreads * kLoops);
}

void test_threads_through_uncore() {
  OverlapBar bar;
  IntelGen7SerializedBar serialized(bar);
  Gen7Variant v;
  CHECK(variant_of_device(0x0416, &v));   // Haswell
  drivertest::FakeDriverTime time;
  hardware::intel_mem::IntelMemForcewake fw(serialized, time, {mem_device(v)});
  hardware::intel_mem::IntelMemUncore uncore(serialized, time, fw, mem_device(v));
  CHECK(fw.reset() == hardware::intel_mem::ForcewakeStatus::Ok);
  constexpr int kThreads = 6, kLoops = 1500;
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kLoops; ++i) {
        uint32_t value = 0;
        const uint32_t offset = 0x2000 + 4u * static_cast<uint32_t>(t);   // render engine registers: behind the well
        if (!uncore.write32(offset, static_cast<uint32_t>(i)) || !uncore.read32(offset, &value)) ++errors;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(errors.load() == 0);
  CHECK(bar.most.load() == 1);
}

void test_try_forms() {
  OverlapBar bar;
  IntelGen7SerializedBar serialized(bar);
  uint32_t value = 0;
  CHECK(serialized.try_write32(0x44000, 0x1234) && serialized.try_read32(0x44000, &value) && value == 0x1234);
  CHECK(serialized.try_failures() == 0);
  // While an access is in progress (here: from inside it, as an interrupt on the same core would see it) the try_ forms fail at once
  // without touching the BAR.
  bool inner_read = true, inner_write = true;
  uint64_t accesses_inside = 0;
  bar.during = [&] {
    accesses_inside = bar.accesses.load();
    uint32_t v = 0;
    inner_read = serialized.try_read32(0x44000, &v);
    inner_write = serialized.try_write32(0x44000, 0);
  };
  (void)serialized.read32(0x44004);
  CHECK(!inner_read && !inner_write && serialized.try_failures() == 2);
  CHECK(bar.accesses.load() == accesses_inside);   // the failed tries made no access
  CHECK(serialized.try_read32(0x44000, &value) && value == 0x1234);   // free again afterwards
  CHECK(serialized.length() == 0x400000);
}

}  // namespace

int main() {
  test_threads_raw();
  test_threads_through_uncore();
  test_try_forms();
  if (g_failed) {
    printf("IntelGen7SerializedTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("IntelGen7SerializedTest: all passed\n");
  return 0;
}
