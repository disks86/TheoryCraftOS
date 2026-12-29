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

// One AdrenoA6xxFile used by several threads of a process at once (real threads, tests/HostThreads.cpp), as a render-node file is:
// - four submitter threads, each with its own queue and object, write 80 submits and wait for every fence (WAIT_FENCE, CPU_PREP), then close
//   their object; every queue's fence numbers run 1..80;
// - a churn thread creates, maps, names, mmaps and closes objects meanwhile;
// - a signaller thread retires the device's fences while they run;
// at the end every object is freed and the file destroys cleanly. Built with ASan/UBSan by the check script.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAdrenoA6xxFile.hpp"

using namespace fake_a6xx_file;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kThreads = 4, kSubmits = 80;

Err call(AdrenoA6xxFile& f, MsmIoctl nr, Args& a, uint64_t size) { return f.ioctl(static_cast<uint32_t>(nr), a.view(size)); }

void submitter(AdrenoA6xxFile& f, User& user, uint32_t index) {
  Args q;
  if (call(f, MsmIoctl::SubmitqueueNew, q, msm_args::kSubmitqueue) != Err::Ok) {
    CHECK(false);
    return;
  }
  const uint32_t queue = q.get32(8);
  Args n;
  n.put64(0, 0x2000);
  n.put32(8, adreno_cs::uapi::gem::kWriteCombine);
  CHECK(call(f, MsmIoctl::GemNew, n, msm_args::kGemNew) == Err::Ok);
  const uint32_t handle = n.get32(12);
  // This thread's arrays in the process's memory.
  const uint64_t at = user.address(0x10000 * (index + 1));
  user.put32(at, adreno_cs::uapi::bo_flag::kRead | adreno_cs::uapi::bo_flag::kWrite);
  user.put32(at + 4, handle);
  user.put64(at + 8, 0);
  user.put32(at + 16, 1);
  user.put32(at + 20, 0);
  user.put32(at + 24, 0x40);
  user.put32(at + 28, 32);
  user.put32(at + 32, 0);
  user.put32(at + 36, 0);
  user.put64(at + 40, 0);
  uint32_t expected = 1;
  for (uint32_t i = 0; i < kSubmits; ++i) {
    Args s;
    s.put32(0, adreno_cs::uapi::kPipe3d0);
    s.put32(8, 1);
    s.put32(12, 1);
    s.put64(16, at);
    s.put64(24, at + 16);
    s.put32(36, queue);
    CHECK(call(f, MsmIoctl::GemSubmit, s, msm_args::kSubmit) == Err::Ok);
    CHECK(s.get32(4) == expected);
    ++expected;
    if (i % 3 == 0) {
      Args w;
      w.put32(0, s.get32(4));
      w.put64(8, 1'000'000);   // far after the model's clock
      w.put32(24, queue);
      CHECK(call(f, MsmIoctl::WaitFence, w, msm_args::kWaitFence) == Err::Ok);
    } else if (i % 3 == 1) {
      Args c;
      c.put32(0, handle);
      c.put32(4, adreno_cs::uapi::cpu_prep::kWrite);
      c.put64(8, 1'000'000);
      CHECK(call(f, MsmIoctl::GemCpuPrep, c, msm_args::kCpuPrep) == Err::Ok);
    }
  }
  CHECK(f.close_handle(handle) == Err::Ok);
  Args close;
  close.put32(0, queue);
  CHECK(call(f, MsmIoctl::SubmitqueueClose, close, msm_args::kSubmitqueueClose) == Err::Ok);
}

void churn(AdrenoA6xxFile& f, User& user, std::atomic<bool>& stop) {
  uint32_t rounds = 0;
  while (!stop.load() || rounds < 50) {
    ++rounds;
    Args n;
    n.put64(0, 0x1000 * (1 + rounds % 4));
    n.put32(8, adreno_cs::uapi::gem::kWriteCombine);
    if (call(f, MsmIoctl::GemNew, n, msm_args::kGemNew) != Err::Ok) {
      CHECK(false);
      continue;
    }
    const uint32_t handle = n.get32(12);
    Args i;
    i.put32(0, handle);
    i.put32(4, static_cast<uint32_t>(adreno_cs::uapi::GemInfo::Iova));
    CHECK(call(f, MsmIoctl::GemInfo, i, msm_args::kGemInfo) == Err::Ok && i.get64(8) >= 0x100000000ull);
    Args name;
    name.put32(0, handle);
    name.put32(4, static_cast<uint32_t>(adreno_cs::uapi::GemInfo::SetName));
    name.put64(8, user.address(0));
    name.put32(16, 4);
    CHECK(call(f, MsmIoctl::GemInfo, name, msm_args::kGemInfo) == Err::Ok);
    Args m;
    m.put32(0, handle);
    m.put32(4, static_cast<uint32_t>(adreno_cs::uapi::GemInfo::MmapOffset));
    CHECK(call(f, MsmIoctl::GemInfo, m, msm_args::kGemInfo) == Err::Ok);
    ByteView view;
    const bool mapped = f.mmap_acquire(m.get64(8), 0x1000, &view);
    CHECK(mapped);
    CHECK(f.close_handle(handle) == Err::Ok);
    if (mapped) {
      view[0] = static_cast<uint8_t>(rounds);   // still alive through the mapping
      f.mmap_release(m.get64(8));
    }
  }
}

}  // namespace

int main() {
  drivertest::DmaArena arena;
  Host host(arena);
  host.now = 0;
  User user(1 << 20);
  memcpy(user.at(user.address(0)), "name", 4);
  AdrenoA6xxFile::OpenInfo info;
  info.context_id = 9;
  {
    AdrenoA6xxFile file(arena, host, user, nullptr, info);
    CHECK(file.open());
    std::atomic<bool> stop{false};
    std::thread signaller([&] {
      while (!stop.load()) {
        host.line.signal(host.line.last_created());
        std::this_thread::yield();
      }
    });
    std::thread churner([&] { churn(file, user, stop); });
    std::vector<std::thread> submitters;
    for (uint32_t t = 0; t < kThreads; ++t) submitters.emplace_back([&, t] { submitter(file, user, t); });
    for (std::thread& t : submitters) t.join();
    stop.store(true);
    churner.join();
    signaller.join();
    host.line.signal(host.line.last_created());
    // A last ioctl reaps what retired after the closes.
    Args n;
    n.put64(0, 0x1000);
    n.put32(8, adreno_cs::uapi::gem::kWriteCombine);
    CHECK(call(file, MsmIoctl::GemNew, n, msm_args::kGemNew) == Err::Ok && file.close_handle(n.get32(12)) == Err::Ok);
    CHECK(file.live_objects() == 0 && file.queues() == 1);
    CHECK(host.jobs.size() == kThreads * kSubmits);
  }
  CHECK(host.spaces_open == 0);
  if (g_failed) {
    printf("AdrenoA6xxFileThreadsTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AdrenoA6xxFileThreadsTest: passed\n");
  return 0;
}
