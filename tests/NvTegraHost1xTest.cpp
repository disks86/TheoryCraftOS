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

// Host test of host1x as a device (Tegra.md 4.1, 7.1, 14.1, 15.1) with real threads (tests/HostThreads.cpp): the registration and its status text, the
// power-up and table sequences per revision, every start failure and its rollback, out of memory at every allocation, the syncpoint interrupt path
// (threshold -> line -> fast routine -> deferred work -> fence), the housekeeping thread's timeout recovery, runtime suspend and resume, a guest's
// share of channels and syncpoints, and several threads submitting at once.
//
// Run: tests/run_host_tests.sh NvTegraHost1xTest
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "FakeNvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraRegistration.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); g_failed.fetch_add(1); } } while (0)

namespace {

void expect_clean_at(FakeNvTegraBoard& board, int line) {
  const std::vector<std::string> v = board.violations();
  if (v.empty() && board.resources.unbalanced == 0) return;
  printf("FAILED line %d: the models report violations (%u unbalanced resource calls):\n", line, board.resources.unbalanced);
  for (const std::string& s : v) printf("  %s\n", s.c_str());
  g_failed.fetch_add(1);
  board.host1x.clear_violations();
}
#define expect_clean(board) expect_clean_at(board, __LINE__)

std::string resource_event(const char* call, const char* resource) { return std::string(call) + " host1x@50000000 " + resource; }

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

NvTegraJob job_for(uint32_t cls, uint32_t id, uint32_t n, const NvTegraCommand* command, uint64_t timeout_us = kDefaultJobTimeoutUs) {
  NvTegraJob job;
  job.engine_class = cls;
  job.syncpoint = id;
  job.increments = n;
  job.commands = ArrayView<const NvTegraCommand>(command, 1);
  job.timeout_us = timeout_us;
  return job;
}

void test_registration() {
  driver::DriverRegistry registry;
  register_nv_tegra(registry);
  CHECK(host1x_compatibles().size() == 10);
  struct Case {
    NvTegraSoc soc;
    const char* status;
  };
  const Case cases[] = {
      {NvTegraSoc::Tegra20, "running: tegra20 host1x HW01, 8 channels, 32 syncpoints, interrupts"},
      {NvTegraSoc::Tegra210, "running: tegra210 host1x HW05, 14 channels, 192 syncpoints, interrupts"},
      {NvTegraSoc::Tegra186, "running: tegra186 host1x HW06, 63 channels, 576 syncpoints, interrupts"},
      {NvTegraSoc::Tegra234, "running: tegra234 host1x HW08, 63 channels, 1024 syncpoints, interrupts"},
      {NvTegraSoc::Tegra264, "running: tegra264 host1x HW10, 63 channels, 1024 syncpoints, interrupts"},
  };
  for (const Case& c : cases) {
    FakeNvTegraBoard board(c.soc);
    FakePlatformBus bus;
    (void)bus.add(board.device);
    {
      driver::DriverHost host(registry, board.services());
      const driver::DriverHost::Started started = host.start_platform_devices(bus);
      CHECK(started.matched == 1 && started.started == 1);
      CHECK(host.instance(0) && std::string(host.instance(0)->status()) == c.status);
      if (host.instance(0)) CHECK(std::string(host.instance(0)->name()) == "NVIDIA Tegra host1x");
      CHECK(board.resources.enable_count(board.device, "host1x") == 1);
      CHECK(host.suspend_all() == 1);
      CHECK(board.resources.enable_count(board.device, "host1x") == 0);
      CHECK(host.resume_all() == 1);
      CHECK(host.instance(0) && std::string(host.instance(0)->status()).rfind("running (resumed): ", 0) == 0);
    }
    CHECK(board.resources.all_off());
    CHECK(board.lines.total_attached() == 0);
    expect_clean(board);
  }
  // Polled: the platform refuses the lines.
  {
    FakeNvTegraBoard board(NvTegraSoc::Tegra210);
    board.lines.refuse_attach = true;
    FakePlatformBus bus;
    (void)bus.add(board.device);
    driver::DriverHost host(registry, board.services());
    CHECK(host.start_platform_devices(bus).started == 1);
    CHECK(host.instance(0) && std::string(host.instance(0)->status()) == "running: tegra210 host1x HW05, 14 channels, 192 syncpoints, polled");
  }
  // A guest's share; and malformed properties.
  {
    FakeNvTegraBoard board(NvTegraSoc::Tegra234);
    FakePlatformBus bus;
    const uint32_t index = bus.add(board.device);
    bus.set_property(index, "nvidia,channels", {0, 0, 0, 4, 0, 0, 0, 8});
    bus.set_property(index, "nvidia,syncpoints", {0, 0, 0, 64, 0, 0, 1, 0});
    driver::DriverHost host(registry, board.services());
    CHECK(host.start_platform_devices(bus).started == 1);
    CHECK(host.instance(0) && std::string(host.instance(0)->status()) == "running: tegra234 host1x HW08, 8 channels, 256 syncpoints, interrupts");
  }
  {
    FakeNvTegraBoard board(NvTegraSoc::Tegra234);
    FakePlatformBus bus;
    const uint32_t index = bus.add(board.device);
    bus.set_property(index, "nvidia,channels", {0, 0, 0, 4, 0, 0});
    driver::DriverHost host(registry, board.services());
    CHECK(host.start_platform_devices(bus).started == 0);
    CHECK(board.resources.all_off());
  }
  {
    FakeNvTegraBoard board(NvTegraSoc::Tegra234);
    FakePlatformBus bus;
    const uint32_t index = bus.add(board.device);
    bus.set_property(index, "nvidia,channels", {0, 0, 0, 60, 0, 0, 0, 8});   // past the 63 channels
    driver::DriverHost host(registry, board.services());
    CHECK(host.start_platform_devices(bus).started == 0);
  }
  // A node without its "vm" window.
  {
    FakeNvTegraBoard board(NvTegraSoc::Tegra194);
    driver::PlatformDevice d = FakePlatformBus::make("host1x@50000000", "nvidia,tegra194-host1x");
    FakePlatformBus::add_range(d, "hypervisor", FakeNvTegraBoard::kHypervisorBase, 0x10000);
    FakePlatformBus bus;
    (void)bus.add(d);
    driver::DriverHost host(registry, board.services());
    CHECK(host.start_platform_devices(bus).started == 0);
  }
}

void test_start_hw05() {
  FakeNvTegraBoard board(NvTegraSoc::Tegra210);
  NvTegraHost1x host1x;
  CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::None);
  CHECK(board.log.in_order({resource_event("clock_enable", "host1x"), resource_event("reset_release", "mc"), resource_event("reset_release", "host1x")}));
  const NvTegraHost1xLayout& l = board.host1x.layout();
  // 7.1 step 3: IP_BUSY 0, CTXSW 0xff, USEC_CLK = 408 for 408 MHz.
  const auto w = board.host1x.writes();
  CHECK(w.size() > 3 && w[0].offset == l.ip_busy_timeout && w[0].value == 0 && w[1].offset == l.ctxsw_timeout_cfg && w[1].value == 0xff);
  CHECK(w.size() > 3 && w[2].offset == l.usec_clk && w[2].value == 408);
  CHECK(board.lines.attached(board.host1x.line_number(0)) == 1);
  CHECK(host1x.interrupt_driven() && host1x.threaded() && !host1x.needs_pump() && !host1x.power_left_to_firmware());
  CHECK(host1x.channel_count() == 14 && host1x.first_channel() == 0);
  host1x.stop();
  CHECK(board.log.in_order({resource_event("reset_assert", "host1x"), resource_event("reset_assert", "mc"), resource_event("clock_disable", "host1x")}));
  CHECK(board.resources.all_off() && board.lines.total_attached() == 0);
  host1x.stop();
  // A rate that is not a whole number of MHz rounds up.
  board.resources.set_rate(board.device, "host1x", 12'500'001);
  board.host1x.clear_writes();
  CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::None);
  CHECK(board.host1x.wrote(l.usec_clk, 13));
  host1x.stop();
  expect_clean(board);
}

void test_start_hw08_tables() {
  FakeNvTegraBoard board(NvTegraSoc::Tegra234);
  NvTegraHost1x host1x;
  CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::None);
  RegisterModel& hv = board.host1x.hypervisor;
  CHECK(hv.peek(kVmStreamIdTable) == 0xff && hv.peek(kVmStreamIdTable + 4 * 127) == 0xff && hv.peek(kVmClassIdTable + 4 * 24) == 0xff);
  CHECK(hv.peek(kVmMmioTable) == 1 && hv.peek(kVmMmioTable + 4 * 24) == 1);
  for (const tables::StreamIdOverride& e : board.host1x.info().stream_ids) CHECK(hv.peek(e.base) == e.offset && hv.peek(e.base + 4) == e.limit);
  CHECK(hv.peek(host1x_layout(board.host1x.info()).syncpt_prot_en) == kSyncptProtEnChEn);
  for (uint32_t i = 0; i < 8; ++i) CHECK(board.lines.attached(board.host1x.line_number(i)) == 1);
  CHECK(board.host1x.intr_dest(1023) == 7);
  // No USEC_CLK etc. on HW06+.
  host1x.stop();
  // Tegra234 without the hypervisor aperture (a guest): nothing written there, PROT_EN left alone.
  NvTegraHost1x::Config guest = board.config();
  guest.hypervisor = nullptr;
  board.host1x.hypervisor.clear_log();
  CHECK(host1x.start(guest) == NvTegraHost1x::StartError::None);
  CHECK(board.host1x.hypervisor.writes().empty());
  host1x.stop();
  expect_clean(board);
}

void test_start_tegra186_no_reset_assert() {
  FakeNvTegraBoard board(NvTegraSoc::Tegra186);
  NvTegraHost1x host1x;
  CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::None);
  CHECK(board.host1x.hypervisor.peek(board.host1x.info().stream_ids[0].base) == board.host1x.info().stream_ids[0].offset);
  CHECK(host1x.suspend());
  CHECK(!board.log.contains(resource_event("reset_assert", "host1x")) && !board.log.contains(resource_event("reset_assert", "mc")));
  CHECK(board.resources.enable_count(board.device, "host1x") == 0);
  CHECK(host1x.resume());
  host1x.stop();
  CHECK(!board.log.contains(resource_event("reset_assert", "host1x")));
  CHECK(board.resources.all_off());
  expect_clean(board);
}

void test_start_failures() {
  struct Case {
    const char* call;
    const char* resource;
    const char* step;
  };
  const Case cases[] = {{"clock_enable", "host1x", "clock host1x"}, {"reset_release", "mc", "reset mc"}, {"reset_release", "host1x", "reset host1x"}};
  for (const Case& c : cases) {
    FakeNvTegraBoard board(NvTegraSoc::Tegra210);
    board.resources.fail(c.call, c.resource, driver::ResourceStatus::Timeout);
    NvTegraHost1x host1x;
    CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::NoPower);
    CHECK(std::string(host1x.failed_step()) == c.step && host1x.resource_status() == driver::ResourceStatus::Timeout);
    CHECK(!host1x.started() && board.resources.all_off() && board.lines.total_attached() == 0);
    CHECK(board.host1x.writes().empty());
    CHECK(board.arena.live_heap_allocations() == 0 && board.arena.live_device_allocations() == 0);
    // Then it starts.
    CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::None);
    host1x.stop();
    expect_clean(board);
  }
  // Unsupported clocks and resets (firmware-owned): started, and said so.
  {
    FakeNvTegraBoard board(NvTegraSoc::Tegra234);
    board.resources.fail("clock_enable", "host1x", driver::ResourceStatus::Unsupported);
    NvTegraHost1x host1x;
    CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::None);
    CHECK(host1x.power_left_to_firmware());
    host1x.stop();
  }
  // HW05 with no clock rate.
  {
    FakeNvTegraBoard board(NvTegraSoc::Tegra124);
    board.resources.set_rate(board.device, "host1x", 0);
    NvTegraHost1x host1x;
    CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::ClockRate);
    CHECK(std::string(host1x.failed_step()) == "host1x clock rate unknown");
    CHECK(board.resources.all_off() && board.resources.in_reset(board.device, "host1x"));
    CHECK(board.arena.live_heap_allocations() == 0);
  }
  // Bad configurations.
  {
    FakeNvTegraBoard board(NvTegraSoc::Tegra210);
    NvTegraHost1x host1x;
    NvTegraHost1x::Config c = board.config();
    c.first_channel = 10;
    c.channel_count = 5;
    CHECK(host1x.start(c) == NvTegraHost1x::StartError::BadConfig);
    c = board.config();
    c.first_syncpoint = 100;
    c.syncpoint_count = 100;
    CHECK(host1x.start(c) == NvTegraHost1x::StartError::BadConfig);
    c = board.config();
    c.main = nullptr;
    CHECK(host1x.start(c) == NvTegraHost1x::StartError::BadConfig);
    c = board.config();
    c.line_count = 9;
    CHECK(host1x.start(c) == NvTegraHost1x::StartError::BadConfig);
    CHECK(board.resources.all_off() && board.host1x.writes().empty() && board.arena.live_heap_allocations() == 0);
  }
  // Out of memory at every allocation of start() and of the first channel.
  for (uint32_t n = 0; n < 64; ++n) {
    FakeNvTegraBoard board(NvTegraSoc::Tegra194);
    board.arena.fail_after(n);
    NvTegraHost1x host1x;
    const NvTegraHost1x::StartError error = host1x.start(board.config());
    NvTegraChannel* channel = error == NvTegraHost1x::StartError::None ? host1x.acquire_channel() : nullptr;
    if (error != NvTegraHost1x::StartError::None) {
      CHECK(error == NvTegraHost1x::StartError::OutOfMemory);
      CHECK(board.arena.live_heap_allocations() == 0 && board.arena.live_device_allocations() == 0 && board.resources.all_off());
      continue;
    }
    host1x.release_channel(channel);
    host1x.stop();
    CHECK(board.arena.live_heap_allocations() == 0 && board.arena.live_device_allocations() == 0 && board.resources.all_off());
    if (channel) break;   // every allocation succeeded from here on
  }
}

void test_interrupt_path() {
  // The job runs only when the model is stepped; its end raises the line; the fast routine and the deferred work signal the fence, with no poll.
  FakeNvTegraBoard board(NvTegraSoc::Tegra234);
  board.host1x.auto_run = false;
  NvTegraHost1x host1x;
  CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::None);
  NvTegraChannel* channel = host1x.acquire_channel();
  Optional<uint32_t> id;
  for (int i = 0; i < 70; ++i) id = host1x.allocate_syncpoint();   // (70: word 2, served by line 1)
  CHECK(channel && id.has_value() && *id == 70);
  if (!channel || !id.has_value()) return;
  Gather gather(board.arena, board.host1x.info(), *id, 3);
  const NvTegraCommand command = gather.command();
  NvTegraJobHandle handle;
  CHECK(channel->submit(job_for(host1x_class::kVic, *id, 3, &command), &handle) == NvTegraSubmitError::None);
  CHECK(board.host1x.enabled(*id) && board.host1x.threshold(*id) == handle.end);
  CHECK(channel->wait(handle, 0, false) == driver::FenceStatus::TimedOut);
  board.host1x.step();
  CHECK(channel->wait(handle, 2'000'000, false) == driver::FenceStatus::Done);
  CHECK(board.lines.raised(board.host1x.line_number(1)) >= 1 && board.lines.raised(board.host1x.line_number(0)) == 0);
  CHECK(board.lines.unhandled(board.host1x.line_number(1)) == 0);
  CHECK(!board.host1x.enabled(*id) && !board.host1x.status(*id));
  // wait_syncpoint.
  uint32_t value = 0;
  CHECK(host1x.wait_syncpoint(*id, handle.end, 0, &value) == driver::FenceStatus::Done && value == handle.end);
  CHECK(host1x.wait_syncpoint(*id, handle.end + 1, 1000, &value) == driver::FenceStatus::TimedOut);
  CHECK(host1x.wait_syncpoint(5000, 0, 0, &value) == driver::FenceStatus::Failed);
  host1x.release_channel(channel);
  host1x.free_syncpoint(*id);
  host1x.stop();
  expect_clean(board);
}

void test_housekeeping_timeout() {
  FakeNvTegraBoard board(NvTegraSoc::Tegra210);
  NvTegraHost1x host1x;
  CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::None);
  NvTegraChannel* channel = host1x.acquire_channel();
  Optional<uint32_t> id = host1x.allocate_syncpoint();
  CHECK(channel && id.has_value());
  if (!channel || !id.has_value()) return;
  Gather gather(board.arena, board.host1x.info(), *id, 1);
  const NvTegraCommand command = gather.command();
  board.host1x.hang(host1x_class::kGr2d);
  NvTegraJobHandle handle;
  CHECK(channel->submit(job_for(host1x_class::kGr2d, *id, 1, &command, 1'000'000), &handle) == NvTegraSubmitError::None);
  board.time.advance(1'000'001);   // past the deadline; the housekeeping thread notices within its 10 ms
  CHECK(channel->wait(handle, 5'000'000, false) == driver::FenceStatus::Failed);
  CHECK(channel->statistics().timed_out == 1);
  host1x.stop();
  expect_clean(board);
}

void test_suspend_resume() {
  FakeNvTegraBoard board(NvTegraSoc::Tegra210);
  NvTegraHost1x host1x;
  CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::None);
  NvTegraChannel* channel = host1x.acquire_channel();
  Optional<uint32_t> id = host1x.allocate_syncpoint();
  CHECK(channel && id.has_value());
  if (!channel || !id.has_value()) return;
  Gather gather(board.arena, board.host1x.info(), *id, 2);
  const NvTegraCommand command = gather.command();
  NvTegraJobHandle handle;
  CHECK(channel->submit(job_for(host1x_class::kGr2d, *id, 2, &command), &handle) == NvTegraSubmitError::None);
  CHECK(channel->wait(handle, 1'000'000, false) == driver::FenceStatus::Done);
  CHECK(host1x.suspend() && host1x.suspended());
  CHECK(board.resources.enable_count(board.device, "host1x") == 0 && board.resources.in_reset(board.device, "host1x"));
  CHECK(host1x.acquire_channel() == nullptr);
  NvTegraJobHandle refused;
  CHECK(channel->submit(job_for(host1x_class::kGr2d, *id, 2, &command), &refused) == NvTegraSubmitError::Stopped && refused.fence == 0);
  // The power went: everything reads 0.
  for (uint32_t i = 0; i < 192; ++i) board.host1x.poke_syncpoint(i, 0);
  board.host1x.clear_writes();
  CHECK(host1x.suspend());   // (again: nothing)
  CHECK(host1x.resume() && !host1x.suspended());
  CHECK(board.host1x.syncpoint(*id) == handle.end);   // restored
  const auto w = board.host1x.channel_writes(channel->index());
  CHECK(w.size() >= 6 && w.back().offset == 0x24 && w.back().value == 0);   // the DMA started again
  NvTegraJobHandle after;
  CHECK(channel->submit(job_for(host1x_class::kGr2d, *id, 2, &command), &after) == NvTegraSubmitError::None);
  CHECK(channel->wait(after, 1'000'000, false) == driver::FenceStatus::Done && after.end == handle.end + 2);
  // A channel that does not drain: suspend gives up after 1 s (virtual) and leaves everything running.
  board.host1x.auto_run = false;
  NvTegraJobHandle stuck;
  CHECK(channel->submit(job_for(host1x_class::kGr2d, *id, 2, &command, 100'000'000), &stuck) == NvTegraSubmitError::None);
  CHECK(!host1x.suspend() && !host1x.suspended());
  CHECK(board.resources.enable_count(board.device, "host1x") == 1);
  board.host1x.auto_run = true;
  board.host1x.step();
  CHECK(channel->wait(stuck, 1'000'000, false) == driver::FenceStatus::Done);
  // A clock that does not come back: resume fails, the device stays suspended.
  CHECK(host1x.suspend());
  board.resources.fail("clock_enable", "host1x", driver::ResourceStatus::Failed);
  CHECK(!host1x.resume() && host1x.suspended());
  CHECK(host1x.resume());
  host1x.stop();
  CHECK(board.resources.all_off());
  expect_clean(board);
}

void test_guest_share() {
  FakeNvTegraBoard board(NvTegraSoc::Tegra194);
  NvTegraHost1x::Config c = board.config();
  c.first_channel = 4;
  c.channel_count = 2;
  c.first_syncpoint = 96;
  c.syncpoint_count = 32;
  NvTegraHost1x host1x;
  CHECK(host1x.start(c) == NvTegraHost1x::StartError::None);
  NvTegraChannel* a = host1x.acquire_channel();
  NvTegraChannel* b = host1x.acquire_channel();
  CHECK(a && b && a->index() == 4 && b->index() == 5 && host1x.acquire_channel() == nullptr);
  CHECK(host1x.channel(4) == a && host1x.channel(0) == nullptr);
  Optional<uint32_t> id = host1x.allocate_syncpoint();
  CHECK(id.has_value() && *id == 96);
  // Nothing outside the share was written: channels 0-3 and syncpoints below 96.
  for (const auto& w : board.host1x.writes()) {
    CHECK(w.offset >= 4 * 0x100 || w.offset >= 0x6400);
    if (w.offset >= 0x8080 && w.offset < 0x8080 + 4 * 704) CHECK((w.offset - 0x8080) / 4 >= 96 && (w.offset - 0x8080) / 4 < 128);
  }
  host1x.release_channel(a);
  NvTegraChannel* again = host1x.acquire_channel();
  CHECK(again == a);
  host1x.stop();
  expect_clean(board);
}

void test_threads() {
  // Four threads, each with its channel and syncpoint, submit and wait 150 jobs; the housekeeping thread and the interrupt path run meanwhile.
  FakeNvTegraBoard board(NvTegraSoc::Tegra234);
  NvTegraHost1x host1x;
  CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::None);
  constexpr int kThreads = 4, kJobs = 150;
  std::vector<std::thread> threads;
  std::atomic<int> done{0};
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      NvTegraChannel* channel = host1x.acquire_channel();
      Optional<uint32_t> id = host1x.allocate_syncpoint();
      CHECK(channel && id.has_value());
      if (!channel || !id.has_value()) return;
      Gather gather(board.arena, board.host1x.info(), *id, 1 + t);
      const NvTegraCommand command = gather.command();
      for (int j = 0; j < kJobs; ++j) {
        NvTegraJobHandle handle;
        NvTegraSubmitError error;
        while ((error = channel->submit(job_for(t % 2 ? host1x_class::kVic : host1x_class::kNvDec, *id, 1 + t, &command), &handle)) == NvTegraSubmitError::Busy) {
          std::this_thread::yield();
        }
        CHECK(error == NvTegraSubmitError::None);
        if (j % 3 == 0) CHECK(channel->wait(handle, 2'000'000, host1x.needs_pump()) == driver::FenceStatus::Done);
        if (j == kJobs - 1) CHECK(channel->wait(handle, 2'000'000, host1x.needs_pump()) == driver::FenceStatus::Done);
      }
      done.fetch_add(1);
      host1x.release_channel(channel);
      host1x.free_syncpoint(*id);
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(done.load() == kThreads);
  host1x.stop();
  CHECK(board.resources.all_off());
  expect_clean(board);
}

void test_stop_with_work() {
  FakeNvTegraBoard board(NvTegraSoc::Tegra210);
  board.host1x.auto_run = false;
  NvTegraHost1x host1x;
  CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::None);
  NvTegraChannel* channel = host1x.acquire_channel();
  Optional<uint32_t> id = host1x.allocate_syncpoint();
  CHECK(channel && id.has_value());
  if (!channel || !id.has_value()) return;
  Gather gather(board.arena, board.host1x.info(), *id, 1);
  const NvTegraCommand command = gather.command();
  NvTegraJobHandle handle;
  CHECK(channel->submit(job_for(host1x_class::kGr2d, *id, 1, &command), &handle) == NvTegraSubmitError::None);
  // (the fence lives in the channel, which stop() frees: look at it before)
  std::atomic<bool> waited{false};
  driver::FenceStatus status = driver::FenceStatus::Done;
  std::thread waiter([&] {
    status = channel->wait(handle, 5'000'000, false);
    waited.store(true);
  });
  while (!waited.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (!waited.load()) {
      // Freeze and fail the queue (as stop() does), without freeing the channel under the waiter.
      channel->stop(0);
    }
  }
  waiter.join();
  CHECK(status == driver::FenceStatus::Failed);
  host1x.stop();
  CHECK(board.resources.all_off() && board.arena.live_device_allocations() == 1);   // (the gather)
  expect_clean(board);
}

}  // namespace

int main() {
  test_registration();
  test_start_hw05();
  test_start_hw08_tables();
  test_start_tegra186_no_reset_assert();
  test_start_failures();
  test_interrupt_path();
  test_housekeeping_timeout();
  test_suspend_resume();
  test_guest_share();
  test_threads();
  test_stop_with_work();
  if (g_failed.load()) {
    printf("NvTegraHost1xTest: %d FAILED\n", g_failed.load());
    return 1;
  }
  printf("NvTegraHost1xTest: all passed\n");
  return 0;
}
