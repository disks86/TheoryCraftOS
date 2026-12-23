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

// The PowerVR Rogue device with real threads (tests/HostThreads.cpp): its housekeeping thread (poll() every 10 ms: autosuspend, watchdog) and the
// deferred-work thread run while several threads acquire the core, flush the MMU through the firmware and release it, and the main thread delivers
// firmware CCB commands through the interrupt line. Then two threads submit compute jobs on their own contexts, each waiting on the other's last job,
// while the deferred work retires them on the completion interrupts and the housekeeping thread collects a destroyed context. Afterwards every command
// was handled, every fence signalled done, nothing is in flight, the firmware model saw no broken rule, and stop() leaves nothing on. Also run with -fsanitize=thread (see the status file).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakePvrRogueBoard.hpp"
#include "FakePvrRogueStreamBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDevice.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using pvrtest::BoardCore;
using pvrtest::PvrRogueBoard;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

int main() {
  PvrRogueBoard board(BoardCore::Bxs);
  PvrRoguePower power(&board.resources, board.node(), board.time);
  PvrRogueDevice device(board.arena);
  PvrRogueDeviceConfig config;
  config.registers = &board.regs;
  config.register_physical = PvrRogueBoard::kRegisterBase;
  config.time = &board.time;
  config.power = &power;
  config.firmware = &board.firmware_source;
  config.interrupts = &board.lines;
  config.has_interrupt = true;
  config.interrupt = PvrRogueBoard::kInterrupt;
  CHECK(device.start(config) == DeviceError::None);

  constexpr int kThreads = 4, kRounds = 40, kNotifications = 20;
  std::atomic<int> flushed{0};
  std::vector<std::thread> users;
  for (int t = 0; t < kThreads; ++t) {
    users.emplace_back([&] {
      for (int i = 0; i < kRounds; ++i) {
        if (device.acquire() != DeviceError::None) {
          ++g_failed;
          continue;
        }
        if (device.flush_mmu(kMmuCachePt | kMmuCacheTlb) == FwStatus::Ok) ++flushed;
        device.release();
        board.time.advance(kAutosuspendUs / 4);   // (time passes between uses: the housekeeping thread may power the core down)
      }
    });
  }
  // The main thread: firmware CCB commands while the core is held.
  CHECK(device.acquire() == DeviceError::None);
  int delivered = 0;
  for (int i = 0; i < kNotifications; ++i) {
    if (board.firmware.push_fwccb(0x2ABC0000u | 105)) ++delivered;
    board.raise();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  for (std::thread& t : users) t.join();
  // Let the deferred work finish what was raised.
  for (int i = 0; i < 200 && device.statistics().context_resets < uint32_t(delivered); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  device.release();
  CHECK(flushed.load() == kThreads * kRounds);
  CHECK(device.statistics().context_resets == uint32_t(delivered));
  CHECK(!device.lost());

  // Concurrent submission.
  {
    SharedPointer<PvrRogueVmContext> vm = SharedPointer<PvrRogueVmContext>::make(board.arena, board.arena);
    CHECK(vm && vm->create(device.heap()) == GpuStatus::Ok);
    std::vector<uint8_t> state(8 + 7 * 8, 0);
    const uint32_t len = uint32_t(state.size());
    memcpy(state.data(), &len, 4);
    const std::vector<uint8_t> stream = pvrtest::build_stream(streams::StreamKind::Compute, device.info());
    SharedPointer<PvrRogueContext> contexts[2];
    for (SharedPointer<PvrRogueContext>& c : contexts) {
      ContextArgs args;
      args.type = ContextType::Compute;
      args.vm = vm;
      args.static_context_state = ConstByteView(state.data(), state.size());
      CHECK(device.create_context(args, &c) == GpuStatus::Ok);
    }
    constexpr int kJobs = 60;
    std::atomic<uint64_t> last[2] = {{0}, {0}};
    std::vector<std::thread> submitters;
    for (int t = 0; t < 2; ++t) {
      submitters.emplace_back([&, t] {
        for (int i = 0; i < kJobs; ++i) {
          JobDependency dep{contexts[1 - t], QueueKind::Compute, last[1 - t].load()};
          JobDesc job;
          job.type = JobType::Compute;
          job.context = contexts[t];
          job.stream = ConstByteView(stream.data(), stream.size());
          if (dep.sequence != 0) job.dependencies = ArrayView<const JobDependency>(&dep, 1);
          SubmittedJob out;
          uint32_t n = 0;
          const GpuStatus status = device.submit(ArrayView<const JobDesc>(&job, 1), ArrayView<SubmittedJob>(&out, 1), &n);
          if (status != GpuStatus::Ok || n != 1) {
            ++g_failed;
            continue;
          }
          last[t] = out.sequence;
          board.raise();
        }
      });
    }
    for (std::thread& t : submitters) t.join();
    for (int i = 0; i < 400 && device.gpu_objects().jobs_in_flight() != 0; ++i) {
      board.raise();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(device.gpu_objects().jobs_in_flight() == 0);
    for (int t = 0; t < 2; ++t) {
      CHECK(last[t].load() == kJobs);
      CHECK(contexts[t]->queue(0)->fences().wait(kJobs, 0) == driver::FenceStatus::Done);
    }
    CHECK(device.statistics().jobs_submitted == 2 * kJobs);
    // A destroyed context is cleaned by the housekeeping thread.
    CHECK(device.destroy_context(contexts[0].get()) == GpuStatus::Ok);
    contexts[0].reset();
    for (int i = 0; i < 400 && device.gpu_objects().pending_cleanups() != 0; ++i) {
      board.time.advance(1000);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(device.gpu_objects().pending_cleanups() == 0);
    contexts[1].reset();
    vm->destroy(device);
  }
  CHECK(board.firmware.violations().empty());
  for (const auto& v : board.firmware.violations()) printf("  firmware: %s\n", v.c_str());
  device.stop();
  CHECK(board.resources.all_off() && board.resources.unbalanced == 0);
  CHECK(board.lines.attached(PvrRogueBoard::kInterrupt) == 0);
  CHECK(board.arena.live_device_allocations() == 0);
  if (g_failed) {
    printf("PvrRogueDeviceThreadTest: %d FAILED\n", g_failed.load());
    return 1;
  }
  printf("PvrRogueDeviceThreadTest: all passed\n");
  return 0;
}
