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

// Host test of VIC composition with real threads (tests/HostThreads.cpp) and host1x interrupts: four sessions on four threads share the engine (the
// link serializes their jobs) and each thread's output must be its own clear colour after every job; then the engine is shut down while three
// threads are composing: every thread must come to a stop (Closed), every session's hardware is given back, and the images can be freed afterwards.
//
// Run: scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra --test NvTegraVicThreadsTest
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "FakeNvTegraHost1x.hpp"
#include "FakeNvTegraVic.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVic.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

class CountingEngine final : public INvTegraEngine {
 public:
  int get() override {
    users.fetch_add(1);
    return 0;
  }
  void put() override { users.fetch_sub(1); }
  std::atomic<int> users{0};
};

struct Rig {
  FakeNvTegraBoard board;
  FakeNvTegraVic model;
  NvTegraHost1x host1x;
  CountingEngine power;
  NvTegraVic vic;
  bool started = false;

  Rig() : board(NvTegraSoc::Tegra194), model(board.host1x, board.arena, FakeNvTegraVic::Version::V42) {
    NvTegraNvdecLink::Config c;
    c.host1x = &host1x;
    c.client.host1x_class = host1x_class::kVic;
    c.client.engine = &power;
    c.allocator = &board.arena;
    started = host1x.start(board.config()) == NvTegraHost1x::StartError::None && vic.start(c);
  }
};

// The output after a clear to grey level `level` (A8R8G8B8: B, G, R, A in memory).
bool cleared(const NvTegraVicImage& image, uint8_t level) {
  const ConstByteView v = static_cast<const NvTegraBuffer&>(*image.buffer).view();
  for (uint32_t y = 0; y < image.height; ++y)
    for (uint32_t x = 0; x < image.width; ++x) {
      const uint64_t at = uint64_t{y} * image.shape.pitch + x * 4;
      if (v[at] != level || v[at + 1] != level || v[at + 2] != level || v[at + 3] != 0xff) return false;
    }
  return true;
}

void test_parallel() {
  Rig rig;
  CHECK(rig.started);
  if (!rig.started) return;
  constexpr int kThreads = 4, kJobs = 25;
  std::vector<std::thread> threads;
  std::atomic<int> jobs{0};
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      NvTegraVicSession s(rig.vic);
      if (s.open() != NvTegraVicSession::Error::None) {
        CHECK(false);
        return;
      }
      UniquePointer<NvTegraVicImage> out = s.create_image(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 40 + t, 20);
      CHECK(out.get() != nullptr);
      if (!out) return;
      for (int j = 0; j < kJobs; ++j) {
        const uint8_t level = uint8_t(t * 40 + j);
        NvTegraVicJob job;
        job.output = out.get();
        job.target = {0, 0, out->width, out->height};
        job.background[0] = 0xffff;
        job.background[1] = job.background[2] = job.background[3] = uint16_t(level << 8);
        CHECK(s.compose(job) == NvTegraVicSession::Error::None);
        CHECK(cleared(*out, level));
        jobs.fetch_add(1);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(jobs.load() == kThreads * kJobs && rig.model.executes == uint32_t(kThreads * kJobs));
  for (const std::string& v : rig.model.violations) printf("  VIC model: %s\n", v.c_str());
  CHECK(rig.model.violations.empty() && rig.board.host1x.violations().empty());
  CHECK(rig.power.users.load() == 0 && rig.vic.sessions() == 0);
}

void test_shutdown_while_composing() {
  for (int round = 0; round < 3; ++round) {
    Rig rig;
    CHECK(rig.started);
    if (!rig.started) return;
    constexpr int kThreads = 3;
    std::atomic<int> ready{0}, stopped{0};
    std::vector<std::thread> threads;
    std::vector<UniquePointer<NvTegraVicSession>> sessions(kThreads);
    std::vector<UniquePointer<NvTegraVicImage>> images(kThreads);
    for (int t = 0; t < kThreads; ++t) {
      sessions[t] = UniquePointer<NvTegraVicSession>::make(rig.board.arena, rig.vic);
      CHECK(sessions[t]->open() == NvTegraVicSession::Error::None);
      images[t] = sessions[t]->create_image(NvTegraVicFormat::A8R8G8B8, NvTegraVicLayout::Pitch, 0, 64, 16);
      CHECK(images[t].get() != nullptr);
    }
    for (int t = 0; t < kThreads; ++t) {
      threads.emplace_back([&, t] {
        NvTegraVicJob job;
        job.output = images[t].get();
        job.target = {0, 0, 64, 16};
        ready.fetch_add(1);
        for (;;) {
          const NvTegraVicSession::Error e = sessions[t]->compose(job);
          if (e == NvTegraVicSession::Error::Closed) break;
          CHECK(e == NvTegraVicSession::Error::None);
        }
        stopped.fetch_add(1);
      });
    }
    while (ready.load() < kThreads) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(5 + round * 5));
    rig.vic.shutdown();
    for (std::thread& t : threads) t.join();
    CHECK(stopped.load() == kThreads && rig.power.users.load() == 0 && !rig.vic.running());
    images.clear();
    sessions.clear();
    CHECK(rig.model.violations.empty() && rig.board.host1x.violations().empty());
  }
}

}  // namespace

int main() {
  test_parallel();
  test_shutdown_while_composing();
  if (g_failed.load()) {
    printf("NvTegraVicThreadsTest: %d FAILED\n", g_failed.load());
    return 1;
  }
  printf("NvTegraVicThreadsTest: all passed\n");
  return 0;
}
