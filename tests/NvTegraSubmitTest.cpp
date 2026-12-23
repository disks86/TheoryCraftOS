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

// Host test of a host1x channel (Tegra.md 10.2-10.6): CDMA start, the HW01-05 and HW06+ submit sequences word by word, waits, the queue and push
// buffer limits, wrap-around, stop, and the timeout recovery in both of its branches, against the host1x model of tests/FakeNvTegraHost1x.hpp that
// executes the push buffer. No threads: the channel is driven by its update()/check_timeout() and the virtual clock.
//
// Run: tests/run_host_tests.sh NvTegraSubmitTest
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeNvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraChannel.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void expect_clean_at(FakeNvTegraHost1x& model, int line) {
  const std::vector<std::string> v = model.violations();
  if (v.empty()) return;
  printf("FAILED line %d: the host1x model reports violations:\n", line);
  for (const std::string& s : v) printf("  %s\n", s.c_str());
  ++g_failed;
  model.clear_violations();
}
#define expect_clean(model) expect_clean_at(model, __LINE__)

// A command buffer in DMA memory.
struct Gather {
  driver::DmaBuffer memory;
  uint32_t words = 0;
  Gather(DmaArena& arena, const std::vector<uint32_t>& content) {
    if (!memory.allocate(arena, content.size() * 4 + 4, 64, driver::DmaZone::Below4G)) return;
    ArrayView<uint32_t> view = memory.view().cast<uint32_t>();
    for (uint32_t i = 0; i < content.size(); ++i) view[i] = content[i];
    words = static_cast<uint32_t>(content.size());
  }
  NvTegraCommand command() const {
    NvTegraCommand c;
    c.kind = NvTegraCommandKind::Gather;
    c.words = words;
    c.address = memory.bus();
    return c;
  }
};

// `n` INCR_SYNCPT (OP_DONE) of `id` as an engine's command stream.
std::vector<uint32_t> increments(const NvTegraSocInfo& soc, uint32_t id, uint32_t n) {
  const NvTegraHost1xLayout l = host1x_layout(soc);
  std::vector<uint32_t> words;
  for (uint32_t i = 0; i < n; ++i) {
    words.push_back(op::nonincr(0, 1));
    words.push_back(op::incr_syncpt(id, syncpt_cond::kOpDone, l.incr_cond_shift, l.incr_index_mask));
  }
  words.push_back(op::imm(0x10, 0x1234));   // some engine register, to see the stream reach the engine
  return words;
}

NvTegraCommand wait_command(uint32_t syncpoint, uint32_t value) {
  NvTegraCommand c;
  c.kind = NvTegraCommandKind::Wait;
  c.syncpoint = syncpoint;
  c.value = value;
  return c;
}
NvTegraCommand relative_wait(uint32_t value) {
  NvTegraCommand c;
  c.kind = NvTegraCommandKind::WaitRelative;
  c.value = value;
  return c;
}

// A channel, its syncpoints and the model.
struct Rig {
  DmaArena arena;
  FakeDriverTime time;
  FakeNvTegraHost1x model;
  NvTegraSyncpoints syncpoints;
  kernel::Mutex sync_mutex;
  NvTegraChannel channel;
  bool started = false;

  explicit Rig(NvTegraSoc soc, uint32_t index = 2, uint32_t preset_value = 0) : model(soc, arena) {
    if (preset_value) model.poke_syncpoint(1, preset_value);   // (left by the firmware; syncpoint 1 is the first allocated)
    NvTegraSyncpoints::Config sc;
    sc.soc = &model.info();
    sc.sync = &model;
    sc.hypervisor = model.info().wide() ? &model.hypervisor : nullptr;
    sc.count = model.info().syncpoints;
    if (!syncpoints.configure(sc)) return;
    syncpoints.initialize_hardware();
    model.clear_writes();
    started = channel.start(config(index), arena);
  }
  NvTegraChannel::Config config(uint32_t index) {
    NvTegraChannel::Config c;
    c.soc = &model.info();
    c.index = index;
    c.main = &model;
    c.hypervisor = model.info().wide() ? &model.hypervisor : nullptr;
    c.common = model.info().has_common() ? &model.common : nullptr;
    c.syncpoints = &syncpoints;
    c.time = &time;
    c.sync_mutex = &sync_mutex;
    c.host1x_stream_id = 0x11;
    return c;
  }
  uint32_t syncpoint() {
    Optional<uint32_t> id = syncpoints.allocate();
    return id.has_value() ? *id : 0;
  }
  std::vector<uint32_t> words(uint32_t from_slot, uint32_t slots) {
    std::vector<uint32_t> out;
    for (uint32_t i = 0; i < slots * 2; ++i) out.push_back(channel.push_buffer().word((from_slot * 2 + i) % 1022));
    return out;
  }
};

void test_start_sequence() {
  {
    Rig rig(NvTegraSoc::Tegra210, 3);
    CHECK(rig.started && rig.channel.running() && rig.channel.index() == 3);
    const uint64_t bus = rig.channel.push_buffer().bus();
    const auto w = rig.model.channel_writes(3);
    CHECK(w.size() == 6);
    if (w.size() == 6) {
      CHECK(w[0].offset == 0x24 && w[0].value == kDmaCtrlDmaStop);
      CHECK(w[1].offset == 0x14 && w[1].value == static_cast<uint32_t>(bus));
      CHECK(w[2].offset == 0x18 && w[2].value == 0);
      CHECK(w[3].offset == 0x20 && w[3].value == 4092);
      CHECK(w[4].offset == 0x24 && w[4].value == (kDmaCtrlDmaStop | kDmaCtrlDmaGetRst | kDmaCtrlDmaInitGet));
      CHECK(w[5].offset == 0x24 && w[5].value == 0);
    }
    CHECK(rig.model.running(3) && rig.model.get(3) == 0);
    expect_clean(rig.model);
  }
  {
    Rig rig(NvTegraSoc::Tegra194, 9);
    CHECK(rig.started);
    const uint64_t bus = rig.channel.push_buffer().bus();
    const auto w = rig.model.channel_writes(9);
    CHECK(w.size() == 9);
    if (w.size() == 9) {
      CHECK(w[0].offset == 0x20 && w[0].value == 1);
      CHECK(w[1].offset == 0x00 && w[1].value == static_cast<uint32_t>(bus) && w[2].offset == 0x04 && w[2].value == static_cast<uint32_t>(bus >> 32));
      CHECK(w[3].offset == 0x08 && w[3].value == 0 && w[4].offset == 0x0c && w[4].value == 0);
      CHECK(w[5].offset == 0x18 && w[5].value == 4092 && w[6].offset == 0x1c && w[6].value == 0);
      CHECK(w[7].offset == 0x20 && w[7].value == 7 && w[8].offset == 0x20 && w[8].value == 0);
    }
    expect_clean(rig.model);
  }
  // Out of device memory: start fails and leaves nothing.
  {
    Rig rig(NvTegraSoc::Tegra210);
    rig.channel.stop(0);
    rig.arena.fail_after(0);
    CHECK(!rig.channel.start(rig.config(2), rig.arena));
    CHECK(!rig.channel.running() && rig.arena.live_device_allocations() == 0);
    rig.arena.fail_after(UINT32_MAX);
  }
  // A bad configuration.
  {
    Rig rig(NvTegraSoc::Tegra210);
    rig.channel.stop(0);
    NvTegraChannel::Config bad = rig.config(14);   // Tegra210 has 14 channels
    CHECK(!rig.channel.start(bad, rig.arena));
    bad = rig.config(0);
    bad.syncpoints = nullptr;
    CHECK(!rig.channel.start(bad, rig.arena));
  }
}

void test_hw05_submit() {
  Rig rig(NvTegraSoc::Tegra210, 2, 1000);
  const uint32_t id = rig.syncpoint();
  CHECK(id == 1 && rig.syncpoints.max(id) == 1000);
  Gather gather(rig.arena, increments(rig.model.info(), id, 3));
  const NvTegraCommand commands[] = {gather.command()};
  NvTegraJob job;
  job.engine_class = host1x_class::kGr2d;
  job.syncpoint = id;
  job.increments = 3;
  job.commands = ArrayView<const NvTegraCommand>(commands);
  rig.model.clear_writes();
  NvTegraJobHandle handle;
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::None);
  CHECK(handle.fence == 1 && handle.syncpoint == id && handle.end == 1003);
  // The words of 10.5: SETCLASS(gr2d), NOP; GATHER(7), address.
  const std::vector<uint32_t> expected = {op::setclass(0, host1x_class::kGr2d, 0), op::nop(), op::gather(7), static_cast<uint32_t>(gather.memory.bus())};
  CHECK(rig.words(0, 2) == expected);
  // Before the job: the gather filter (CHANNELCTRL bit 2); then DMAPUT.
  const auto w = rig.model.channel_writes(2);
  CHECK(!w.empty() && w[0].offset == 0x98 && w[0].value == kChannelCtrlKernelFilterGbuffer);
  CHECK(!w.empty() && w.back().offset == 0x18 && w.back().value == 16);
  CHECK(rig.model.syncpoint(id) == 1003 && rig.model.engine_values(host1x_class::kGr2d, 0x10).size() == 1);
  CHECK(rig.channel.wait(handle, 0, false) == driver::FenceStatus::Done);
  CHECK(rig.channel.idle() && rig.channel.queued() == 0 && rig.channel.statistics().completed == 1);
  CHECK(rig.channel.push_buffer().used_slots() == 0);
  // A second job: the filter is already on, CHANNELCTRL is not written again.
  rig.model.clear_writes();
  NvTegraJobHandle second;
  CHECK(rig.channel.submit(job, &second) == NvTegraSubmitError::None);
  CHECK(second.end == 1006 && rig.model.syncpoint(id) == 1006);
  for (const auto& write : rig.model.channel_writes(2)) CHECK(write.offset != 0x98);
  expect_clean(rig.model);
}

void test_hw05_waits_serialize_base() {
  Rig rig(NvTegraSoc::Tegra210);
  const uint32_t id = rig.syncpoint(), other = rig.syncpoint();
  Optional<uint32_t> base = rig.syncpoints.allocate_base();
  CHECK(base.has_value());
  Gather gather(rig.arena, increments(rig.model.info(), id, 2));
  const NvTegraCommand commands[] = {wait_command(other, 5), gather.command(), relative_wait(1), gather.command()};
  NvTegraJob job;
  job.engine_class = host1x_class::kGr3d;
  job.syncpoint = id;
  job.increments = 4;
  job.commands = ArrayView<const NvTegraCommand>(commands);
  job.serialize = true;
  job.syncpoint_base = static_cast<int32_t>(*base);
  NvTegraJobHandle handle;
  const uint32_t start = rig.syncpoints.max(id);
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::None);
  const uint32_t g = static_cast<uint32_t>(gather.memory.bus());
  const std::vector<uint32_t> expected = {
      op::setclass(host_method::kWaitSyncpt, 1, 1), op::wait_syncpt(id, start),
      op::setclass(host_method::kLoadSyncptBase, 1, 1), op::load_syncpt_base(*base, start),
      op::setclass(0, host1x_class::kGr3d, 0), op::nop(),
      op::setclass(host_method::kLoadSyncptPayload32, 1, 0b101), 5, other, op::nop(),
      op::setclass(0, host1x_class::kGr3d, 0), op::nop(),
      op::gather(5), g,
      op::setclass(host_method::kLoadSyncptPayload32, 1, 0b101), start + 1, id, op::nop(),
      op::setclass(0, host1x_class::kGr3d, 0), op::nop(),
      op::gather(5), g};
  CHECK(rig.words(0, 11) == expected);
  // Stalled on the other syncpoint; the head's threshold is armed at the end value.
  CHECK(rig.model.stalled(2) && rig.model.syncpoint(id) == start);
  CHECK(rig.model.enabled(id) && rig.model.threshold(id) == start + 4);
  CHECK(rig.channel.wait(handle, 0, false) == driver::FenceStatus::TimedOut);
  for (int i = 0; i < 5; ++i) rig.syncpoints.cpu_increment(other);
  CHECK(rig.model.syncpoint(id) == start + 4 && rig.model.base(*base) == start);
  // The threshold fired (no line here): the status bit is up; update() completes the job.
  CHECK(rig.model.status(id));
  CHECK(rig.syncpoints.service_all());
  rig.channel.update();
  CHECK(rig.channel.wait(handle, 0, false) == driver::FenceStatus::Done);
  expect_clean(rig.model);
}

void test_hw01_wait() {
  Rig rig(NvTegraSoc::Tegra20);
  const uint32_t id = rig.syncpoint(), other = rig.syncpoint();
  Gather gather(rig.arena, increments(rig.model.info(), id, 1));
  const NvTegraCommand commands[] = {wait_command(other, 2), gather.command()};
  NvTegraJob job;
  job.engine_class = host1x_class::kGr2d;
  job.syncpoint = id;
  job.increments = 1;
  job.commands = ArrayView<const NvTegraCommand>(commands);
  NvTegraJobHandle handle;
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::None);
  const std::vector<uint32_t> expected = {op::setclass(0, host1x_class::kGr2d, 0), op::nop(), op::setclass(host_method::kWaitSyncpt, 1, 1),
                                          op::wait_syncpt(other, 2), op::setclass(0, host1x_class::kGr2d, 0), op::nop(), op::gather(3),
                                          static_cast<uint32_t>(gather.memory.bus())};
  CHECK(rig.words(0, 4) == expected);
  CHECK(rig.model.stalled(2));
  rig.syncpoints.cpu_increment(other);
  rig.syncpoints.cpu_increment(other);
  rig.channel.update();
  CHECK(rig.channel.wait(handle, 0, false) == driver::FenceStatus::Done);
  // HW01 has no CHANNELCTRL and no filter.
  for (const auto& w : rig.model.channel_writes(2)) CHECK(w.offset != 0x98);
  expect_clean(rig.model);
}

void test_bad_jobs() {
  Rig rig(NvTegraSoc::Tegra210);
  const uint32_t id = rig.syncpoint();
  Gather gather(rig.arena, increments(rig.model.info(), id, 1));
  NvTegraJobHandle handle;
  NvTegraJob job;
  job.engine_class = host1x_class::kGr2d;
  job.syncpoint = id;
  job.increments = 1;
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::BadJob && handle.fence == 0);   // no commands
  std::vector<NvTegraCommand> many(kMaxJobCommands + 1, gather.command());
  job.commands = ArrayView<const NvTegraCommand>(many.data(), many.size());
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::BadJob);
  NvTegraCommand far = gather.command();
  far.address = uint64_t{1} << 32;
  const NvTegraCommand far_commands[] = {far};
  job.commands = ArrayView<const NvTegraCommand>(far_commands);
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::GatherAddress);
  NvTegraCommand empty = gather.command();
  empty.words = 0;
  const NvTegraCommand empty_commands[] = {empty};
  job.commands = ArrayView<const NvTegraCommand>(empty_commands);
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::BadJob);
  NvTegraCommand huge = gather.command();
  huge.words = 0x4000;
  const NvTegraCommand huge_commands[] = {huge};
  job.commands = ArrayView<const NvTegraCommand>(huge_commands);
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::BadJob);
  const NvTegraCommand beyond[] = {relative_wait(2), gather.command()};
  job.commands = ArrayView<const NvTegraCommand>(beyond);
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::BadJob);   // waits past the job's own increments
  const NvTegraCommand no_such[] = {wait_command(192, 1), gather.command()};
  job.commands = ArrayView<const NvTegraCommand>(no_such);
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::BadJob);
  const NvTegraCommand good[] = {gather.command()};
  job.commands = ArrayView<const NvTegraCommand>(good);
  job.syncpoint = id + 5;   // not allocated
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::BadJob);
  job.syncpoint = id;
  job.syncpoint_base = 64;
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::BadJob);
  job.syncpoint_base = -1;
  job.increments = 0xFFFFFFFFu;
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::None);   // (HW05 adds nothing, so the count fits)
  CHECK(rig.channel.statistics().submitted == 1);
  rig.channel.stop(0);
  job.increments = 1;
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::Stopped);
  CHECK(std::string(submit_error_name(NvTegraSubmitError::SyncpointLocked)) == "syncpoint locked");
  // The max moved only for the accepted job.
  expect_clean(rig.model);
}

// HW06+ sequence of 10.6 for one gather and an optional leading absolute wait.
std::vector<uint32_t> wide_sequence(const NvTegraSocInfo& soc, uint32_t cls, uint32_t id, uint32_t start, uint32_t stream_id, uint32_t gather_words,
                                    uint64_t gather_address, bool prefence, uint32_t other, uint32_t other_value, uint32_t increments) {
  const NvTegraHost1xLayout l = host1x_layout(soc);
  const uint32_t idle = op::incr_syncpt(id, syncpt_cond::kEngineIdle, l.incr_cond_shift, l.incr_index_mask);
  std::vector<uint32_t> w;
  auto wait = [&](uint32_t sp, uint32_t value) {
    w.insert(w.end(), {op::setclass(host_method::kLoadSyncptPayload32, 1, 0b101), value, sp, op::nop()});
  };
  if (prefence) {
    w.insert(w.end(), {op::acquire_mlock(1), op::setclass(0, 1, 0), op::setpayload(0), op::setstreamid(0x1fffff)});
    wait(other, other_value);
    w.insert(w.end(), {op::nop(), op::release_mlock(1)});
  }
  w.insert(w.end(), {op::acquire_mlock(cls), op::setclass(0, cls, 0), op::setpayload(0), op::setstreamid(0x30 / 4)});
  w.insert(w.end(), {op::nonincr(0, 1), idle});
  wait(id, start + 1);
  w.insert(w.end(), {op::setclass(0, cls, 0), op::setpayload(stream_id), op::setstreamid(0x30 / 4), op::nop()});
  if (gather_address >> 32) {
    w.insert(w.end(), {op::gather_wide(gather_words), static_cast<uint32_t>(gather_address), static_cast<uint32_t>(gather_address >> 32), op::nop()});
  } else {
    w.insert(w.end(), {op::gather(gather_words), static_cast<uint32_t>(gather_address)});
  }
  w.insert(w.end(), {op::nonincr(0, 1), idle});
  wait(id, start + 2 + increments);
  w.insert(w.end(), {op::nop(), op::release_mlock(cls)});
  return w;
}

void test_hw07_submit() {
  Rig rig(NvTegraSoc::Tegra194, 5);
  const NvTegraHost1xLayout& l = rig.model.layout();
  const uint32_t id = rig.syncpoint(), other = rig.syncpoint();
  const uint32_t start = rig.syncpoints.max(id);
  Gather gather(rig.arena, increments(rig.model.info(), id, 2));
  const NvTegraCommand commands[] = {gather.command()};
  NvTegraJob job;
  job.engine_class = host1x_class::kVic;
  job.syncpoint = id;
  job.increments = 2;
  job.commands = ArrayView<const NvTegraCommand>(commands);
  job.stream_id = 0x15;
  rig.model.clear_writes();
  NvTegraJobHandle handle;
  CHECK(rig.channel.submit(job, &handle) == NvTegraSubmitError::None);
  CHECK(handle.end == start + 4);
  const std::vector<uint32_t> expected = wide_sequence(rig.model.info(), host1x_class::kVic, id, start, 0x15, 5, gather.memory.bus(), false, 0, 0, 2);
  CHECK(rig.words(0, static_cast<uint32_t>(expected.size() / 2)) == expected);
  // Before the job: SMMU_STREAMID, the filter bit in the hypervisor, CH_APP = channel 5.
  const auto w = rig.model.channel_writes(5);
  CHECK(!w.empty() && w[0].offset == 0x84 && w[0].value == 0x11);
  CHECK(rig.model.hypervisor.peek(l.filter_word(5)) == 1u << 5);
  CHECK(rig.model.ch_app(id) == 5u << 8);
  // Executed: two condition-4 increments and the gather's two; the engine saw stream ID 0 and then the job's.
  CHECK(rig.model.syncpoint(id) == start + 4);
  const auto sids = rig.model.stream_ids(host1x_class::kVic);
  CHECK(sids.size() == 2 && sids[0] == std::make_pair(0xCu, 0u) && sids[1] == std::make_pair(0xCu, 0x15u));
  CHECK(rig.channel.wait(handle, 0, false) == driver::FenceStatus::Done);
  CHECK(rig.model.mlock_owner(host1x_class::kVic) == FakeNvTegraHost1x::kNobody);
  // A leading absolute wait: the pre-fence; relative waits count the first condition-4 increment.
  const uint32_t start2 = rig.syncpoints.max(id);
  const NvTegraCommand prefenced[] = {wait_command(other, 1), gather.command()};
  job.commands = ArrayView<const NvTegraCommand>(prefenced);
  NvTegraJobHandle second;
  CHECK(rig.channel.submit(job, &second) == NvTegraSubmitError::None);
  const uint32_t first_slot = static_cast<uint32_t>(expected.size() / 2);
  const std::vector<uint32_t> expected2 = wide_sequence(rig.model.info(), host1x_class::kVic, id, start2, 0x15, 5, gather.memory.bus(), true, other, 1, 2);
  CHECK(rig.words(first_slot, static_cast<uint32_t>(expected2.size() / 2)) == expected2);
  CHECK(rig.model.stalled(5));
  rig.syncpoints.cpu_increment(other);
  rig.channel.update();
  CHECK(rig.channel.wait(second, 0, false) == driver::FenceStatus::Done);
  // The filter bit is not written twice.
  CHECK(rig.model.hypervisor.writes_to(l.filter_word(5)).size() == 1);
  // A gather above 4 GiB: GATHER_W with both halves.
  rig.model.add_far_memory(0x123400000ull, increments(rig.model.info(), id, 1));
  NvTegraCommand far;
  far.kind = NvTegraCommandKind::Gather;
  far.words = 3;
  far.address = 0x123400000ull;
  const NvTegraCommand far_commands[] = {far};
  job.commands = ArrayView<const NvTegraCommand>(far_commands);
  job.increments = 1;
  const uint32_t start3 = rig.syncpoints.max(id);
  const uint32_t slot3 = rig.channel.push_buffer().slot();
  NvTegraJobHandle third;
  CHECK(rig.channel.submit(job, &third) == NvTegraSubmitError::None);
  const std::vector<uint32_t> expected3 = wide_sequence(rig.model.info(), host1x_class::kVic, id, start3, 0x15, 3, 0x123400000ull, false, 0, 0, 1);
  CHECK(rig.words(slot3, static_cast<uint32_t>(expected3.size() / 2)) == expected3);
  CHECK(rig.channel.wait(third, 0, false) == driver::FenceStatus::Done && rig.model.syncpoint(id) == start3 + 3);
  expect_clean(rig.model);
}

void test_wraparound() {
  for (const NvTegraSoc soc : {NvTegraSoc::Tegra30, NvTegraSoc::Tegra210, NvTegraSoc::Tegra186, NvTegraSoc::Tegra234}) {
    Rig rig(soc);
    const uint32_t id = rig.syncpoint();
    Gather gather(rig.arena, increments(rig.model.info(), id, 1));
    const NvTegraCommand commands[] = {gather.command()};
    NvTegraJob job;
    job.engine_class = host1x_class::kVic;
    job.syncpoint = id;
    job.increments = 1;
    job.commands = ArrayView<const NvTegraCommand>(commands);
    bool all = true;
    bool padded = false;
    for (int n = 0; n < 700; ++n) {
      NvTegraJobHandle handle;
      all &= rig.channel.submit(job, &handle) == NvTegraSubmitError::None;
      all &= rig.channel.wait(handle, 0, false) == driver::FenceStatus::Done;
      padded |= rig.channel.push_buffer().word(1020) == op::kPadRestart && rig.channel.push_buffer().word(1021) == op::kPadData;
    }
    CHECK(all);
    CHECK(rig.channel.statistics().completed == 700);
    if (rig.model.info().wide()) CHECK(padded);   // a wide wait met the end of the buffer at least once
    CHECK(rig.model.get(2) == rig.channel.push_buffer().position());
    expect_clean(rig.model);
  }
}

void test_queue_limits() {
  Rig rig(NvTegraSoc::Tegra210);
  rig.model.auto_run = false;
  const uint32_t id = rig.syncpoint();
  Gather gather(rig.arena, increments(rig.model.info(), id, 1));
  const NvTegraCommand commands[] = {gather.command()};
  NvTegraJob job;
  job.engine_class = host1x_class::kGr2d;
  job.syncpoint = id;
  job.increments = 1;
  job.commands = ArrayView<const NvTegraCommand>(commands);
  NvTegraJobHandle handles[kChannelQueueDepth];
  for (uint32_t i = 0; i < kChannelQueueDepth; ++i) CHECK(rig.channel.submit(job, &handles[i]) == NvTegraSubmitError::None);
  NvTegraJobHandle extra;
  const uint32_t max = rig.syncpoints.max(id);
  CHECK(rig.channel.submit(job, &extra) == NvTegraSubmitError::Busy && extra.fence == 0 && rig.syncpoints.max(id) == max);
  CHECK(rig.channel.queued() == kChannelQueueDepth);
  rig.model.step();
  rig.channel.update();
  CHECK(rig.channel.queued() == 0);
  for (const NvTegraJobHandle& h : handles) CHECK(rig.channel.wait(h, 0, false) == driver::FenceStatus::Done);
  // The push buffer: two jobs of 256 gathers (257 slots each) do not fit together.
  std::vector<NvTegraCommand> many(kMaxJobCommands, gather.command());
  job.commands = ArrayView<const NvTegraCommand>(many.data(), many.size());
  job.increments = kMaxJobCommands;
  NvTegraJobHandle big;
  CHECK(rig.channel.submit(job, &big) == NvTegraSubmitError::None);
  NvTegraJobHandle big2;
  CHECK(rig.channel.submit(job, &big2) == NvTegraSubmitError::Busy);
  rig.model.step();
  rig.channel.update();
  CHECK(rig.channel.wait(big, 0, false) == driver::FenceStatus::Done);
  CHECK(rig.channel.submit(job, &big2) == NvTegraSubmitError::None);
  rig.model.step();
  rig.channel.update();
  CHECK(rig.channel.wait(big2, 0, false) == driver::FenceStatus::Done);
  expect_clean(rig.model);
}

void test_stop_with_queue() {
  Rig rig(NvTegraSoc::Tegra210);
  rig.model.auto_run = false;
  const uint32_t id = rig.syncpoint();
  Gather gather(rig.arena, increments(rig.model.info(), id, 1));
  const NvTegraCommand commands[] = {gather.command()};
  NvTegraJob job;
  job.engine_class = host1x_class::kGr2d;
  job.syncpoint = id;
  job.increments = 1;
  job.commands = ArrayView<const NvTegraCommand>(commands);
  NvTegraJobHandle a, b;
  CHECK(rig.channel.submit(job, &a) == NvTegraSubmitError::None && rig.channel.submit(job, &b) == NvTegraSubmitError::None);
  rig.model.clear_writes();
  rig.channel.stop(1000);   // nothing runs: the drain gives up after 1 ms of virtual time
  CHECK(!rig.channel.running());
  CHECK(rig.channel.wait(a, 0, false) == driver::FenceStatus::Failed && rig.channel.wait(b, 0, false) == driver::FenceStatus::Failed);
  // Frozen: CMDPROC_STOP set (and cleared again), DMASTOP, teardown; finally DMASTOP.
  const NvTegraHost1xLayout& l = rig.model.layout();
  CHECK(rig.model.wrote(l.sync_cmdproc_stop, 1u << 2) && rig.model.wrote(l.sync_ch_teardown, 1u << 2) && rig.model.wrote(l.sync_cmdproc_stop, 0));
  CHECK(rig.model.teardowns(2) == 1);
  CHECK(rig.arena.live_device_allocations() == 1);   // (the gather; the push buffer is gone)
  rig.channel.stop(0);   // idempotent
  expect_clean(rig.model);
}

NvTegraJob vic_job(uint32_t id, uint32_t increments_count, ArrayView<const NvTegraCommand> commands, uint32_t cls = host1x_class::kVic) {
  NvTegraJob job;
  job.engine_class = cls;
  job.syncpoint = id;
  job.increments = increments_count;
  job.commands = commands;
  job.timeout_us = 100'000;
  return job;
}

void test_recovery_channel_submit() {
  // HW08: a hung VIC; the hung job fails, the later job on its syncpoint is skipped by RESTART_W, a job on another syncpoint runs after the common
  // region released VIC's MLOCK.
  Rig rig(NvTegraSoc::Tegra234, 4);
  const NvTegraHost1xLayout& l = rig.model.layout();
  const uint32_t s1 = rig.syncpoint(), s2 = rig.syncpoint();
  Gather g1(rig.arena, increments(rig.model.info(), s1, 1));
  Gather g2(rig.arena, increments(rig.model.info(), s2, 1));
  const NvTegraCommand c1[] = {g1.command()};
  const NvTegraCommand c2[] = {g2.command()};
  rig.model.hang(host1x_class::kVic);
  NvTegraJobHandle a, b, c;
  CHECK(rig.channel.submit(vic_job(s1, 1, ArrayView<const NvTegraCommand>(c1)), &a) == NvTegraSubmitError::None);
  const uint32_t b_slot = rig.channel.push_buffer().slot();
  CHECK(rig.channel.submit(vic_job(s1, 1, ArrayView<const NvTegraCommand>(c1)), &b) == NvTegraSubmitError::None);
  const uint32_t c_slot = rig.channel.push_buffer().slot();
  CHECK(rig.channel.submit(vic_job(s2, 1, ArrayView<const NvTegraCommand>(c2)), &c) == NvTegraSubmitError::None);
  CHECK(rig.model.stalled(4) && rig.model.mlock_owner(host1x_class::kVic) == 4);
  rig.channel.check_timeout();
  CHECK(rig.channel.wait(a, 0, false) == driver::FenceStatus::TimedOut);   // not yet due
  rig.model.hang(host1x_class::kVic, false);
  rig.time.advance(100'001);
  rig.model.clear_writes();
  rig.channel.check_timeout();
  CHECK(rig.channel.wait(a, 0, false) == driver::FenceStatus::Failed);
  CHECK(rig.model.teardowns(4) == 1 && rig.model.common_mlock_releases() == 1);
  CHECK(rig.model.common.writes_to(0x4078).size() == 1);
  CHECK(rig.syncpoints.locked(s1) && !rig.syncpoints.locked(s2));
  // B's first slot is RESTART_W to C's first slot; its others are the 0x1bad0000 pairs.
  CHECK(rig.channel.push_buffer().word(b_slot * 2) == op::restart_wide(c_slot * 2) && rig.channel.push_buffer().word(b_slot * 2 + 1) == 0);
  CHECK(rig.channel.push_buffer().word(b_slot * 2 + 2) == op::kCancelledSlotWord);
  // Resumed at B's first slot: C ran.
  CHECK(rig.model.syncpoint(s2) == rig.syncpoints.max(s2));
  rig.channel.update();
  CHECK(rig.channel.wait(b, 0, false) == driver::FenceStatus::Failed);
  CHECK(rig.channel.wait(c, 0, false) == driver::FenceStatus::Done);
  CHECK(rig.channel.idle());
  // The resume sequence of 10.3 (channel window offsets).
  const auto w = rig.model.channel_writes(4);
  std::vector<uint32_t> ctrl;
  for (const auto& write : w) if (write.offset == 0x20) ctrl.push_back(write.value);
  CHECK(ctrl == (std::vector<uint32_t>{1, 1, 7, 1, 0}));
  // CMDPROC_STOP 1, later 0.
  std::vector<uint32_t> cmdproc;
  for (const auto& write : w) if (write.offset == l.ch_cmdproc_stop) cmdproc.push_back(write.value);
  CHECK(cmdproc == (std::vector<uint32_t>{1, 1, 0}));
  // A new job on the locked syncpoint is refused; after free and a new allocation it runs.
  NvTegraJobHandle d;
  CHECK(rig.channel.submit(vic_job(s1, 1, ArrayView<const NvTegraCommand>(c1)), &d) == NvTegraSubmitError::SyncpointLocked);
  rig.syncpoints.free(s1);
  const uint32_t s3 = rig.syncpoint();
  CHECK(s3 == s1);
  CHECK(rig.channel.submit(vic_job(s3, 1, ArrayView<const NvTegraCommand>(c1)), &d) == NvTegraSubmitError::None);
  CHECK(rig.channel.wait(d, 0, false) == driver::FenceStatus::Done);
  const NvTegraChannelStatistics st = rig.channel.statistics();
  CHECK(st.timed_out == 1 && st.recoveries == 1 && st.cancelled == 1 && st.completed == 2);
  expect_clean(rig.model);
}

void test_recovery_legacy() {
  // HW05, legacy SUBMIT: the CPU completes the hung job's syncpoint; the later job on the same syncpoint runs unchanged.
  Rig rig(NvTegraSoc::Tegra210);
  const uint32_t s1 = rig.syncpoint();
  Gather g1(rig.arena, increments(rig.model.info(), s1, 2));
  const NvTegraCommand c1[] = {g1.command()};
  NvTegraJob job = vic_job(s1, 2, ArrayView<const NvTegraCommand>(c1), host1x_class::kGr2d);
  job.syncpoint_recovery = true;
  rig.model.hang(host1x_class::kGr2d);
  NvTegraJobHandle a, b;
  CHECK(rig.channel.submit(job, &a) == NvTegraSubmitError::None);
  const uint32_t b_slot = rig.channel.push_buffer().slot();
  CHECK(rig.channel.submit(job, &b) == NvTegraSubmitError::None);
  // The hung job's increments are dropped: its end is not reached.
  CHECK(rig.model.syncpoint(s1) != a.end);
  const std::vector<uint32_t> b_words = rig.words(b_slot, 2);
  rig.model.hang(host1x_class::kGr2d, false);
  rig.time.advance(100'001);
  rig.channel.check_timeout();
  CHECK(rig.channel.wait(a, 0, false) == driver::FenceStatus::Failed);
  CHECK(rig.model.cpu_increments(s1) == 2);
  CHECK(!rig.syncpoints.locked(s1));
  CHECK(rig.words(b_slot, 2) == b_words);   // not overwritten
  rig.channel.update();
  CHECK(rig.channel.wait(b, 0, false) == driver::FenceStatus::Done && rig.model.syncpoint(s1) == b.end);
  // The teardown went through the sync block's bit.
  CHECK(rig.model.wrote(rig.model.layout().sync_ch_teardown, 1u << 2));
  expect_clean(rig.model);
}

void test_recovery_old_chip_cancel() {
  // HW05 CHANNEL_SUBMIT: a later job on the hung syncpoint gets 0x1bad0000 in every slot and is passed over; a job on another syncpoint runs.
  Rig rig(NvTegraSoc::Tegra210);
  const uint32_t s1 = rig.syncpoint(), s2 = rig.syncpoint();
  Gather g1(rig.arena, increments(rig.model.info(), s1, 1));
  Gather g2(rig.arena, increments(rig.model.info(), s2, 1));
  const NvTegraCommand c1[] = {g1.command()};
  const NvTegraCommand c2[] = {g2.command()};
  rig.model.hang(host1x_class::kGr2d);
  NvTegraJobHandle a, b, c;
  CHECK(rig.channel.submit(vic_job(s1, 1, ArrayView<const NvTegraCommand>(c1), host1x_class::kGr2d), &a) == NvTegraSubmitError::None);
  const uint32_t b_slot = rig.channel.push_buffer().slot();
  CHECK(rig.channel.submit(vic_job(s1, 1, ArrayView<const NvTegraCommand>(c1), host1x_class::kGr2d), &b) == NvTegraSubmitError::None);
  CHECK(rig.channel.submit(vic_job(s2, 1, ArrayView<const NvTegraCommand>(c2), host1x_class::kGr3d), &c) == NvTegraSubmitError::None);
  // (gr2d hung: the gather increments of the first job are dropped; the later jobs run their gathers, but the gr2d ones drop too)
  rig.model.hang(host1x_class::kGr2d, false);
  rig.time.advance(100'001);
  rig.channel.check_timeout();
  CHECK(rig.channel.push_buffer().word(b_slot * 2) == op::kCancelledSlotWord && rig.channel.push_buffer().word(b_slot * 2 + 3) == op::kCancelledSlotWord);
  rig.channel.update();
  CHECK(rig.channel.wait(a, 0, false) == driver::FenceStatus::Failed);
  CHECK(rig.channel.wait(b, 0, false) == driver::FenceStatus::Failed);
  CHECK(rig.channel.wait(c, 0, false) == driver::FenceStatus::Done);
  expect_clean(rig.model);
}

void test_pumped_wait() {
  // wait(pump = true) polls the channel on the virtual clock: a job that never finishes fails after its timeout, without any other thread.
  Rig rig(NvTegraSoc::Tegra210);
  const uint32_t s1 = rig.syncpoint();
  Gather g1(rig.arena, increments(rig.model.info(), s1, 1));
  const NvTegraCommand c1[] = {g1.command()};
  rig.model.hang(host1x_class::kGr2d);
  NvTegraJobHandle a;
  CHECK(rig.channel.submit(vic_job(s1, 1, ArrayView<const NvTegraCommand>(c1), host1x_class::kGr2d), &a) == NvTegraSubmitError::None);
  CHECK(rig.channel.wait(a, 50'000, true) == driver::FenceStatus::TimedOut);
  CHECK(rig.channel.wait(a, 200'000, true) == driver::FenceStatus::Failed);
  CHECK(rig.time.total_delay_us() >= 100'000);
  NvTegraJobHandle none;
  CHECK(rig.channel.wait(none, 0, true) == driver::FenceStatus::Failed);
  expect_clean(rig.model);
}

void test_dead_device() {
  // A device that reads all-ones: nothing completes (all-ones is "reached" for any threshold below 2^31 away, so a job may appear done), the channel
  // neither crashes nor writes outside its window, and stop() finishes.
  Rig rig(NvTegraSoc::Tegra194);
  const uint32_t s1 = rig.syncpoint();
  Gather g1(rig.arena, increments(rig.model.info(), s1, 1));
  const NvTegraCommand c1[] = {g1.command()};
  rig.model.set_dead(true);
  NvTegraJobHandle a;
  (void)rig.channel.submit(vic_job(s1, 1, ArrayView<const NvTegraCommand>(c1)), &a);
  rig.time.advance(200'000);
  rig.channel.check_timeout();
  rig.channel.stop(0);
  CHECK(!rig.channel.running());
  rig.model.set_dead(false);
  expect_clean(rig.model);
}

}  // namespace

int main() {
  test_start_sequence();
  test_hw05_submit();
  test_hw05_waits_serialize_base();
  test_hw01_wait();
  test_bad_jobs();
  test_hw07_submit();
  test_wraparound();
  test_queue_limits();
  test_stop_with_queue();
  test_recovery_channel_submit();
  test_recovery_legacy();
  test_recovery_old_chip_cancel();
  test_pumped_wait();
  test_dead_device();
  if (g_failed) {
    printf("NvTegraSubmitTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("NvTegraSubmitTest: all passed\n");
  return 0;
}
