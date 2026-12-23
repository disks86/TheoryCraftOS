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

// MaliUtgardDevice with real threads (tests/HostThreads.cpp): the DeferredWork thread and the housekeeping thread run, several threads submit and wait
// at once while another raises the interrupt lines as fast as it can, so the fast routines run against the service path and the submitters. Then the
// same without interrupt delivery (the housekeeping thread polls). Run once with -fsanitize=thread as well (status file).
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeMaliUtgardBoard.hpp"

using namespace hardware;
using namespace hardware::mali_utgard;
using drivertest::FakeMaliUtgardBoard;
using Board = FakeMaliUtgardBoard;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kThreads = 4, kFrames = 25;

void run(bool interrupts) {
  Board board(Model::Mali400, 0x3, true);
  board.gpu.auto_complete = true;
  board.interrupts.refuse_attach = !interrupts;
  MaliUtgardDevice device;
  CHECK(device.start(board.config()) == MaliUtgardDevice::StartError::None);
  CHECK(device.threaded() && device.interrupt_driven(Pipe::Gp) == interrupts);
  std::atomic<bool> finished{false};
  std::thread raiser([&] {
    while (!finished.load()) {
      if (!interrupts) {
        std::this_thread::yield();
        continue;
      }
      for (const uint32_t line : {Board::kGpLine, Board::kGpMmuLine, Board::kPpLine, Board::kPpLine + 1, Board::kPpMmuLine, Board::kPpMmuLine + 1})
        (void)board.interrupts.raise(line);
    }
  });
  std::vector<std::thread> submitters;
  for (uint32_t t = 0; t < kThreads; ++t) {
    submitters.emplace_back([&] {
      UniquePointer<MaliUtgardAddressSpace> space;
      MaliUtgardBuffer lists;
      if (!device.create_address_space(&space) || !device.create_buffer(*space, 64 * 1024, &lists)) {
        CHECK(false);
        return;
      }
      for (uint32_t f = 0; f < kFrames; ++f) {
        GpSubmit gp;
        gp.space = space.get();
        gp.job = GpJob{lists.va, lists.va + 0x100, lists.va + 0x1000, lists.va + 0x1100, lists.va + 0x8000, lists.va + 0x10000};
        MaliUtgardJobHandle gp_handle, pp_handle;
        SubmitError e;
        while ((e = device.submit_gp(gp, &gp_handle)) == SubmitError::QueueFull) std::this_thread::yield();
        CHECK(e == SubmitError::None);
        PpSubmit pp;
        pp.space = space.get();
        pp.pp_count = 1 + (f & 1);
        pp.tile_lists[0] = lists.va + 0x2000, pp.tile_lists[1] = lists.va + 0x2100;
        pp.stacks[0] = lists.va + 0x4000, pp.stacks[1] = lists.va + 0x4400;
        pp.after_gp = gp_handle.fence;
        while ((e = device.submit_pp(pp, &pp_handle)) == SubmitError::QueueFull) std::this_thread::yield();
        CHECK(e == SubmitError::None);
        CHECK(device.wait(pp_handle, 5'000'000) == driver::FenceStatus::Done);
        CHECK(device.wait(gp_handle, 0) == driver::FenceStatus::Done);
      }
      device.destroy_buffer(lists);
      // (another thread's job may still use the pipe's MMUs: destroy waits for nothing, it only refuses while this space has jobs)
      CHECK(device.destroy_address_space(space));
    });
  }
  for (std::thread& t : submitters) t.join();
  finished.store(true);
  raiser.join();
  const MaliUtgardStatistics s = device.statistics();
  CHECK(s.jobs_done[0] == kThreads * kFrames && s.jobs_done[1] == kThreads * kFrames && s.jobs_failed[0] == 0 && s.jobs_failed[1] == 0);
  device.stop();
  CHECK(board.resources.all_off() && board.interrupts.total_attached() == 0);
  const std::vector<std::string> v = board.gpu.violations();
  if (!v.empty()) printf("  first violation: %s\n", v[0].c_str());
  CHECK(v.empty());
}

}  // namespace

int main() {
  run(true);
  run(false);
  if (g_failed.load()) {
    printf("MaliUtgardDeviceThreadTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("MaliUtgardDeviceThreadTest: all passed\n");
  return 0;
}
