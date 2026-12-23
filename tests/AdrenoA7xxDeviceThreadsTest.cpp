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

// The Adreno A7xx device with real threads (tests/HostThreads.cpp): the deferred work runs in its own thread, the GPU interrupt arrives
// on the submitting threads, and four threads submit to the four rings and wait at once (so preemption switches between them under load),
// while a fifth asks for parameters; then a recovery in the middle of that traffic, and suspend/resume between rounds. Every fence must end
// Done or (only for the one a recovery blames) Failed; none may be left waiting.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <optional>
#include <thread>
#include <vector>
#include "FakeAdrenoA7xxBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxDevice.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::FakeAdrenoA7xxBoard;

static int g_failed = 0;
static std::atomic<int> g_thread_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define TCHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_thread_failed; } } while (0)

namespace {

constexpr uint32_t kA740 = 0x43050a01;
const adreno_cs::SubmitCmd kCmds[] = {{0x1'0000'0000ull, 16, adreno_cs::CmdType::Buffer}};

DeviceSubmit job(uint32_t ring, uint32_t context) {
  DeviceSubmit s;
  s.ring = ring;
  s.cmds = ArrayView<const adreno_cs::SubmitCmd>(kCmds, 1);
  s.ttbr0 = 0x8000'0000ull + uint64_t{ring} * 0x1000;
  s.asid = static_cast<uint16_t>(ring + 1);
  s.context_seqno = context;
  s.allow_preempt = true;
  return s;
}

// One thread's traffic: `count` submits on `ring`, each waited for. Full is retried after a wait.
void traffic(AdrenoA7xxDevice& d, uint32_t ring, uint32_t count, std::atomic<uint32_t>& failed_fences) {
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t fence = 0;
    SubmitStatus status;
    uint32_t tries = 0;
    while ((status = d.submit(job(ring, ring + 1), &fence)) == SubmitStatus::Full && tries++ < 1000) std::this_thread::yield();
    TCHECK(status == SubmitStatus::Ok);
    if (status != SubmitStatus::Ok) return;
    const driver::FenceStatus result = d.wait(ring, fence, 5'000'000);
    TCHECK(result != driver::FenceStatus::TimedOut);
    if (result == driver::FenceStatus::Failed) failed_fences.fetch_add(1);
  }
}

void test_four_rings() {
  FakeAdrenoA7xxBoard b(kA740);
  std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
  AdrenoA7xxDevice& d = *device;
  CHECK(b.bring_up(d) == DeviceError::None);
  CHECK(d.threaded() && d.lines_attached());
  std::atomic<uint32_t> failed{0};
  std::atomic<bool> stop{false};
  for (uint32_t round = 0; round < 3; ++round) {
    std::vector<std::thread> threads;
    for (uint32_t r = 0; r < 4; ++r) threads.emplace_back([&, r] { traffic(d, r, 40, failed); });
    std::thread asker([&] {
      while (!stop.load()) {
        uint64_t v = 0;
        TCHECK(d.query_param(Param::MaxFreq, &v) == ParamStatus::Ok);
        std::this_thread::yield();
      }
    });
    if (round == 1) {
      // A recovery in the middle of the traffic: whatever it blames fails, the rest is replayed and finishes.
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      const DeviceRecovery r = d.recover(RecoveryCause::Explicit);
      CHECK(r.power == DeviceError::None);
    }
    for (std::thread& t : threads) t.join();
    stop.store(true);
    asker.join();
    stop.store(false);
    for (uint32_t r = 0; r < 4; ++r) CHECK(d.inflight(r) == 0);
    CHECK(d.suspend());
    CHECK(d.resume());
  }
  CHECK(failed.load() <= 1);   // at most the one submission the recovery blamed
  CHECK(d.faults() == 1);
  CHECK(b.switches > 0);
  device.reset();
  CHECK(b.arena.live_device_allocations() == 0 && b.gmu.resources.all_off() && b.lines.total_attached() == 0);
}

void test_polled_threads() {
  // No interrupt lines: the waiting threads poll, the deferred work still runs in its thread.
  FakeAdrenoA7xxBoard b(kA740);
  b.lines.refuse_attach = true;
  std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
  AdrenoA7xxDevice& d = *device;
  CHECK(b.bring_up(d) == DeviceError::None);
  CHECK(!d.lines_attached());
  std::atomic<uint32_t> failed{0};
  std::vector<std::thread> threads;
  for (uint32_t r = 0; r < 4; ++r) threads.emplace_back([&, r] { traffic(d, r, 20, failed); });
  for (std::thread& t : threads) t.join();
  CHECK(failed.load() == 0);
  device.reset();
  CHECK(b.arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_four_rings();
  test_polled_threads();
  g_failed += g_thread_failed.load();
  if (g_failed) {
    printf("AdrenoA7xxDeviceThreadsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxDeviceThreadsTest: all passed\n");
  return 0;
}
