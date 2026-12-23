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

// Host test of host1x where no thread can be started (early boot; here tests/KernelStubs.cpp, whose kernel::spawn answers nullptr): completions,
// syncpoint interrupts and job timeouts are then done by NvTegraHost1x::poll() and by the waits, on the virtual clock. Nothing here sleeps.
//
// Run: tests/run_host_tests.sh NvTegraHost1xPumpTest
#include <stdint.h>
#include <stdio.h>
#include <string>
#include "FakeNvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraRegistration.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void expect_clean_at(FakeNvTegraBoard& board, int line) {
  const std::vector<std::string> v = board.violations();
  if (v.empty()) return;
  printf("FAILED line %d: the host1x model reports violations:\n", line);
  for (const std::string& s : v) printf("  %s\n", s.c_str());
  ++g_failed;
  board.host1x.clear_violations();
}
#define expect_clean(board) expect_clean_at(board, __LINE__)

struct Gather {
  driver::DmaBuffer memory;
  uint32_t words = 0;
  Gather(DmaArena& arena, const NvTegraSocInfo& soc, uint32_t id, uint32_t n) {
    const NvTegraHost1xLayout l = host1x_layout(soc);
    if (!memory.allocate(arena, n * 8 + 8, 64, driver::DmaZone::Below4G)) return;
    ArrayView<uint32_t> view = memory.view().cast<uint32_t>();
    for (uint32_t i = 0; i < n; ++i) {
      view[2 * i] = op::nonincr(0, 1);
      view[2 * i + 1] = op::incr_syncpt(id, syncpt_cond::kOpDone, l.incr_cond_shift, l.incr_index_mask);
    }
    words = 2 * n;
  }
  NvTegraCommand command() const {
    NvTegraCommand c;
    c.words = words;
    c.address = memory.bus();
    return c;
  }
};

NvTegraJob job_for(uint32_t cls, uint32_t id, uint32_t n, const NvTegraCommand* command, uint64_t timeout_us) {
  NvTegraJob job;
  job.engine_class = cls;
  job.syncpoint = id;
  job.increments = n;
  job.commands = ArrayView<const NvTegraCommand>(command, 1);
  job.timeout_us = timeout_us;
  return job;
}

void test_registry(bool interrupts) {
  FakeNvTegraBoard board(NvTegraSoc::Tegra194);
  board.lines.refuse_attach = !interrupts;
  driver::DriverRegistry registry;
  register_nv_tegra(registry);
  FakePlatformBus bus;
  (void)bus.add(board.device);
  {
    driver::DriverHost host(registry, board.services());
    CHECK(host.start_platform_devices(bus).started == 1);
    CHECK(host.instance(0) && std::string(host.instance(0)->status()) ==
                                  (interrupts ? "running: tegra194 host1x HW07, 63 channels, 704 syncpoints, interrupts"
                                              : "running: tegra194 host1x HW07, 63 channels, 704 syncpoints, polled"));
  }
  CHECK(board.resources.all_off());
}

void test_pumped(NvTegraSoc soc, bool lines) {
  FakeNvTegraBoard board(soc);
  board.host1x.auto_run = false;
  NvTegraHost1x host1x;
  CHECK(host1x.start(board.config(lines)) == NvTegraHost1x::StartError::None);
  CHECK(!host1x.threaded() && host1x.needs_pump() && host1x.interrupt_driven() == lines);
  NvTegraChannel* channel = host1x.acquire_channel();
  Optional<uint32_t> id = host1x.allocate_syncpoint();
  CHECK(channel && id.has_value());
  if (!channel || !id.has_value()) return;
  Gather gather(board.arena, board.host1x.info(), *id, 2);
  const NvTegraCommand command = gather.command();
  // 1. Completion through poll(): the line's routine (or poll's own service) clears the status, poll updates the channel.
  NvTegraJobHandle handle;
  CHECK(channel->submit(job_for(host1x_class::kVic, *id, 2, &command, 1'000'000), &handle) == NvTegraSubmitError::None);
  board.host1x.step();
  CHECK(board.host1x.status(*id) != lines);   // with a line the fast routine already took the bit
  host1x.poll();
  CHECK(channel->wait(handle, 0, false) == driver::FenceStatus::Done);
  CHECK(!board.host1x.status(*id) && !board.host1x.enabled(*id));
  // 2. Completion through a pumped wait.
  board.host1x.auto_run = true;
  NvTegraJobHandle second;
  CHECK(channel->submit(job_for(host1x_class::kVic, *id, 2, &command, 1'000'000), &second) == NvTegraSubmitError::None);
  CHECK(channel->wait(second, 1000, host1x.needs_pump()) == driver::FenceStatus::Done);
  // 3. A hung job times out inside a pumped wait, on the virtual clock.
  board.host1x.hang(host1x_class::kVic);
  NvTegraJobHandle third;
  const uint64_t before = board.time.now_us();
  CHECK(channel->submit(job_for(host1x_class::kVic, *id, 2, &command, 1'000'000), &third) == NvTegraSubmitError::None);
  CHECK(channel->wait(third, 3'000'000, true) == driver::FenceStatus::Failed);
  CHECK(board.time.now_us() - before >= 1'000'000 && board.time.now_us() - before < 1'100'000);
  CHECK(host1x.syncpoints().locked(*id));
  board.host1x.hang(host1x_class::kVic, false);
  // 4. Suspend and resume without threads.
  CHECK(host1x.suspend() && host1x.resume());
  host1x.free_syncpoint(*id);
  Optional<uint32_t> fresh = host1x.allocate_syncpoint();
  CHECK(fresh.has_value());
  if (fresh.has_value()) {
    Gather g2(board.arena, board.host1x.info(), *fresh, 1);
    const NvTegraCommand c2 = g2.command();
    NvTegraJobHandle fourth;
    CHECK(channel->submit(job_for(host1x_class::kVic, *fresh, 1, &c2, 1'000'000), &fourth) == NvTegraSubmitError::None);
    CHECK(channel->wait(fourth, 1000, true) == driver::FenceStatus::Done);
    // wait_syncpoint polls too.
    uint32_t value = 0;
    CHECK(host1x.wait_syncpoint(*fresh, fourth.end, 1000, &value) == driver::FenceStatus::Done && value == fourth.end);
  }
  host1x.stop();
  CHECK(board.resources.all_off() && board.lines.total_attached() == 0);
  expect_clean(board);
}

}  // namespace

int main() {
  test_registry(true);
  test_registry(false);
  test_pumped(NvTegraSoc::Tegra210, true);
  test_pumped(NvTegraSoc::Tegra210, false);
  test_pumped(NvTegraSoc::Tegra234, true);
  test_pumped(NvTegraSoc::Tegra186, false);
  if (g_failed) {
    printf("NvTegraHost1xPumpTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("NvTegraHost1xPumpTest: all passed\n");
  return 0;
}
