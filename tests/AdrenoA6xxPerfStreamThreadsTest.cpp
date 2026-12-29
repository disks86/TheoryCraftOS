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

// AdrenoA6xxPerfcntrs with real threads (tests/HostThreads.cpp): the stream's own sampling thread against the real clock, one reader that
// blocks in stream_read, pollers, files configuring and dropping reservations, and a power thread that takes the "device lock", loses the
// power and programs the selects again (as AdrenoA6xxGpu's suspend and resume do). Checks: every sample the reader gets is whole and in
// sequence within a run (a run restarts at 0 after a power loss or a full FIFO), the counter values are what the registers held, the
// reservations end at zero, release joins the sampling thread while it may be sampling, and the destructor ends a stream left open.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA6xxFile.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxPerfStream.hpp"
#include "RegisterModel.hpp"

using namespace fake_a6xx_file;
using drivertest::RegisterModel;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

class RealTime final : public driver::ITimeSource {
 public:
  uint64_t now_us() const override {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000 + uint64_t(ts.tv_nsec) / 1000;
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

class Device final : public IAdrenoA6xxPerfDevice {
 public:
  drivertest::DmaArena arena;
  RegisterModel gpu{"gpu", 0x90000};
  RealTime time;
  AdrenoA6xxPerfcntrs* counters = nullptr;
  std::mutex lock;   // the device's lock (taken before the counter state's, as AdrenoA6xxGpu does)
  bool powered = true;
  uint32_t fence = 0;
  uint64_t timestamp = 0;
  std::atomic<uint32_t> samples{0};
  void perf_reprogram() override {
    std::lock_guard<std::mutex> g(lock);
    if (powered) program_locked();
  }
  void perf_sample() override {
    std::lock_guard<std::mutex> g(lock);
    ++samples;
    if (powered) counters->sample_locked(gpu, ++timestamp, fence);
  }
  driver::ITimeSource& perf_time() override { return time; }
  // The CP runs the programming at once: memptrs.perfcntr_fence takes the CP_MEM_WRITE's value.
  void program_locked() {
    List<uint32_t> out(arena);
    if (counters->emit_selects_locked(out, 0x1000)) fence = out.view()[out.count() - 1];
  }
};

std::vector<uint8_t> stream_args(User& user, uint64_t period_ns, uint32_t shift) {
  // CP 2 countables, TP 1: 16 + 3 * 8 = 40-byte samples.
  uint8_t group[64] = {};
  memcpy(group, "CP", 2);
  const uint32_t two = 2, one = 1;
  memcpy(group + 16, &two, 4);
  const uint64_t cp_countables = user.address(0x4000), tp_countables = user.address(0x4100);
  memcpy(group + 24, &cp_countables, 8);
  memcpy(group + 32, "TP", 2);
  memcpy(group + 48, &one, 4);
  memcpy(group + 56, &tp_countables, 8);
  memcpy(user.at(user.address(0x2000)), group, sizeof(group));
  user.put32(cp_countables, 2);
  user.put32(cp_countables + 4, 3);
  user.put32(tp_countables, 9);
  std::vector<uint8_t> args(32, 0);
  const uint32_t flags = perfcntr::kFlagStream, nr = 2, stride = 32;
  const uint64_t groups = user.address(0x2000);
  memcpy(&args[0], &flags, 4);
  memcpy(&args[4], &nr, 4);
  memcpy(&args[8], &groups, 8);
  memcpy(&args[16], &period_ns, 8);
  memcpy(&args[24], &shift, 4);
  memcpy(&args[28], &stride, 4);
  return args;
}

std::vector<uint8_t> reservation_args(User& user, uint64_t slot, const char* name, uint32_t nr) {
  uint8_t group[32] = {};
  memcpy(group, name, strlen(name));
  memcpy(group + 16, &nr, 4);
  const uint64_t at = user.address(0x8000 + slot * 0x100);
  memcpy(user.at(at), group, sizeof(group));
  std::vector<uint8_t> args(32, 0);
  const uint32_t one = 1, stride = 32;
  memcpy(&args[4], &one, 4);
  memcpy(&args[8], &at, 8);
  memcpy(&args[28], &stride, 4);
  return args;
}

void set_counter(RegisterModel& gpu, perf::GroupId id, uint32_t n, uint64_t value) {
  const uint32_t reg = perf::kGroups[static_cast<uint32_t>(id)].counter_reg + 2 * n;
  gpu.poke(uint64_t{reg} * 4, value & 0xffffffffu);
  gpu.poke(uint64_t{reg + 1} * 4, value >> 32);
}

void test_threads() {
  Device device;
  AdrenoA6xxPerfcntrs counters(device.arena, device);
  device.counters = &counters;
  User user;
  Sync sync;
  set_counter(device.gpu, perf::GroupId::Cp, 12, 0x1'0000'0012ull);
  set_counter(device.gpu, perf::GroupId::Cp, 13, 13);
  set_counter(device.gpu, perf::GroupId::Tp, 11, 11);
  // A 200 us period into a 1 KiB FIFO (25 samples): the reader keeps up most of the time, sometimes not.
  const std::vector<uint8_t> args = stream_args(user, 200'000, 10);
  int32_t fd = 0;
  CHECK(counters.configure(1, ConstByteView(args.data(), args.size()), true, user, &sync, &fd) == Err::Ok);
  const uint64_t id = counters.stream_id();
  CHECK(id != 0);

  std::atomic<bool> stop{false};
  std::atomic<uint32_t> whole{0}, restarts{0};
  // The reader: blocking reads, reassembling 40-byte samples.
  std::thread reader([&] {
    uint8_t sample[40];
    uint64_t have = 0;
    uint32_t expected = 0;
    bool first = true;
    while (whole.load() < 400) {
      uint64_t got = 0;
      const Err e = counters.stream_read(id, ByteView(sample + have, sizeof(sample) - have), false, &got);
      CHECK(e == Err::Ok);
      if (e != Err::Ok) break;
      have += got;
      if (have < sizeof(sample)) continue;
      have = 0;
      uint32_t seq;
      uint64_t a, b, c;
      memcpy(&seq, sample + 8, 4);
      memcpy(&a, sample + 16, 8);
      memcpy(&b, sample + 24, 8);
      memcpy(&c, sample + 32, 8);
      CHECK(a == 0x1'0000'0012ull && b == 13 && c == 11);
      if (seq == 0 && !first) ++restarts;
      CHECK(first || seq == 0 || seq == expected);
      first = false;
      expected = seq + 1;
      ++whole;
    }
  });
  // Pollers.
  std::vector<std::thread> pollers;
  for (int t = 0; t < 2; ++t) {
    pollers.emplace_back([&] {
      while (!stop.load()) (void)counters.stream_readable(id);
    });
  }
  // Files reserving and dropping counters (CP: the stream holds 2 of 13, so up to 11 fit).
  std::vector<std::thread> files;
  for (uint32_t t = 0; t < 3; ++t) {
    files.emplace_back([&, t] {
      uint32_t round = 0;
      while (!stop.load()) {
        const uint32_t context = 100 + t;
        const std::vector<uint8_t> a = reservation_args(user, t * 4 + (round % 4), t == 0 ? "CP" : "PC", 1 + round % 8);
        int32_t v = 0;
        const Err e = counters.configure(context, ConstByteView(a.data(), a.size()), false, user, &sync, &v);
        CHECK(e == Err::Ok);
        if ((round & 3) == 3) counters.release_file(context);
        ++round;
      }
      counters.release_file(100 + t);
    });
  }
  // Power: suspend and resume under the device lock.
  std::thread power([&] {
    while (!stop.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(7));
      {
        std::lock_guard<std::mutex> g(device.lock);
        device.powered = false;
        counters.power_lost_locked();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      {
        std::lock_guard<std::mutex> g(device.lock);
        device.powered = true;
        device.program_locked();
      }
    }
  });
  reader.join();
  stop = true;
  for (auto& t : pollers) t.join();
  for (auto& t : files) t.join();
  power.join();
  CHECK(whole.load() >= 400 && restarts.load() > 0);
  for (uint32_t g = 0; g < perfcntr::kKernelGroups; ++g) CHECK(counters.reserved_counters(g) == 0);
  // Release joins the sampling thread (which may be inside perf_sample).
  counters.stream_release(id);
  const uint32_t after = device.samples.load();
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  CHECK(device.samples.load() == after);
  CHECK(counters.stream_id() == 0);
}

void test_destructor_ends_stream() {
  Device device;
  User user;
  Sync sync;
  {
    AdrenoA6xxPerfcntrs counters(device.arena, device);
    device.counters = &counters;
    const std::vector<uint8_t> args = stream_args(user, 50'000, 10);
    int32_t fd = 0;
    CHECK(counters.configure(1, ConstByteView(args.data(), args.size()), true, user, &sync, &fd) == Err::Ok);
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    CHECK(device.samples.load() > 0);
  }
  const uint32_t after = device.samples.load();
  std::this_thread::sleep_for(std::chrono::milliseconds(3));
  CHECK(device.samples.load() == after);
}

}  // namespace

int main() {
  test_threads();
  test_destructor_ends_stream();
  if (g_failed.load()) {
    printf("AdrenoA6xxPerfStreamThreadsTest: %d failures\n", g_failed.load());
    return 1;
  }
  printf("AdrenoA6xxPerfStreamThreadsTest: all passed\n");
  return 0;
}
