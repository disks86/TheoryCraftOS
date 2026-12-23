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

// Host test of the host1x MLOCK registers and the hang dumps (Tegra.md 5.1, 5.2): the literal offsets of MLOCK, MLOCK_OWNER, CF_SETUP, CBREAD, CBSTAT,
// CFPEEK and the HW06 channel registers; the Tegra186 MLOCK timeout (INTRMASK, then host1x kHz x 16 ms in MLOCK_TIMEOUT, on every channel start);
// the CPU taking and giving back HW01-05 MLOCKs; the timeout recovery releasing an MLOCK the hung channel took in its gather; the FIFO peek sequence
// and the dump the recovery keeps. Against the host1x model of tests/FakeNvTegraHost1x.hpp; no threads.
//
// Run: tests/run_host_tests.sh NvTegraDebugTest
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeNvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHost1x.hpp"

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
    c.words = words;
    c.address = memory.bus();
    return c;
  }
};

struct Rig {
  DmaArena arena;
  FakeDriverTime time;
  FakeNvTegraHost1x model;
  NvTegraSyncpoints syncpoints;
  kernel::Mutex sync_mutex;
  NvTegraChannel channel;
  bool started = false;

  explicit Rig(NvTegraSoc soc, uint32_t index = 2) : model(soc, arena) {
    NvTegraSyncpoints::Config sc;
    sc.soc = &model.info();
    sc.sync = &model;
    sc.hypervisor = model.info().wide() ? &model.hypervisor : nullptr;
    sc.count = model.info().syncpoints;
    if (!syncpoints.configure(sc)) return;
    syncpoints.initialize_hardware();
    NvTegraChannel::Config c;
    c.soc = &model.info();
    c.index = index;
    c.main = &model;
    c.hypervisor = sc.hypervisor;
    c.common = model.info().has_common() ? &model.common : nullptr;
    c.syncpoints = &syncpoints;
    c.time = &time;
    c.sync_mutex = &sync_mutex;
    started = channel.start(c, arena);
  }
  uint32_t syncpoint() {
    Optional<uint32_t> id = syncpoints.allocate();
    return id.has_value() ? *id : 0;
  }
};

NvTegraJob job_for(uint32_t cls, uint32_t id, uint32_t n, const NvTegraCommand* command) {
  NvTegraJob job;
  job.engine_class = cls;
  job.syncpoint = id;
  job.increments = n;
  job.commands = ArrayView<const NvTegraCommand>(command, 1);
  job.timeout_us = 100'000;
  return job;
}

std::vector<uint32_t> increments(const NvTegraSocInfo& soc, uint32_t id, uint32_t n) {
  const NvTegraHost1xLayout l = host1x_layout(soc);
  std::vector<uint32_t> words;
  for (uint32_t i = 0; i < n; ++i) {
    words.push_back(op::nonincr(0, 1));
    words.push_back(op::incr_syncpt(id, syncpt_cond::kOpDone, l.incr_cond_shift, l.incr_index_mask));
  }
  return words;
}

void test_literal_offsets() {
  // 5.1 and 5.2 as printed, so that the layout and the model (which decodes through it) cannot drift together.
  const NvTegraHost1xLayout hw01 = host1x_layout(*soc_info(NvTegraSoc::Tegra20));
  CHECK(hw01.mlock(0) == 0x3000 + 0x2c0 && hw01.mlock(15) == 0x3000 + 0x2c0 + 60);
  CHECK(hw01.mlock_owner(1) == 0x3000 + 0x344);
  CHECK(hw01.cf_setup(1) == 0x3000 + 0x084 && hw01.cbread(2) == 0x3000 + 0x728 && hw01.cbstat(3) == 0x3000 + 0x764);
  CHECK(hw01.cfpeek_ctrl == 0x3000 + 0x74c && hw01.cfpeek_read == 0x3000 + 0x750 && hw01.cfpeek_ptrs == 0x3000 + 0x754);
  CHECK(hw01.cf_field_mask == 0x1FF && hw01.cfpeek_channel_mask == 0x7);
  const NvTegraHost1xLayout hw02 = host1x_layout(*soc_info(NvTegraSoc::Tegra114));
  CHECK(hw02.cf_field_mask == 0x3FF && hw02.cfpeek_channel_mask == 0xF && hw02.cf_setup(0) == 0x3080);
  const NvTegraHost1xLayout hw04 = host1x_layout(*soc_info(NvTegraSoc::Tegra124));
  CHECK(hw04.cf_setup(0) == 0x2100 + 0xc00 && hw04.cbread(1) == 0x2100 + 0xc84 && hw04.cbstat(2) == 0x2100 + 0xcc8);
  CHECK(hw04.mlock(0) == 0x2100 + 0x2c0 && hw04.mlock_owner(0) == 0x2100 + 0x340 && hw04.cfpeek_ctrl == 0x2100 + 0x74c);
  const NvTegraHost1xLayout hw05 = host1x_layout(*soc_info(NvTegraSoc::Tegra210));
  CHECK(hw05.mlock_owner(15) == 0x2100 + 0x340 + 60 && hw05.cbstat(13) == 0x2100 + 0xcc0 + 52);
  const NvTegraHost1xLayout hw06 = host1x_layout(*soc_info(NvTegraSoc::Tegra186));
  CHECK(hw06.ch_intrmask == 0x80 && hw06.ch_mlock_timeout == 0x88 && hw06.ch_cmdp_offset == 0x30 && hw06.ch_cmdp_class == 0x34 && hw06.ch_channelstat == 0x38);
  CHECK(hw06.mlock_base == kNoRegister && hw06.cfpeek_ctrl == kNoRegister);
  const NvTegraHost1xLayout hw07 = host1x_layout(*soc_info(NvTegraSoc::Tegra194));
  CHECK(hw07.ch_mlock_timeout == kNoRegister && hw07.ch_intrmask == kNoRegister && hw07.ch_channelstat == 0x38);
  const NvTegraHost1xLayout hw08 = host1x_layout(*soc_info(NvTegraSoc::Tegra234));
  CHECK(hw08.ch_mlock_timeout == kNoRegister && hw08.mlock_owner_base == kNoRegister);
}

void test_tegra186_mlock_timeout() {
  // 408 MHz: 408000 kHz x 16 = 6528000, INTRMASK = 1 first, on the channel's start and again after a resume.
  FakeNvTegraBoard board(NvTegraSoc::Tegra186);
  NvTegraHost1x host1x;
  CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::None);
  CHECK(host1x.mlock_timeout() == 408000u * 16);
  NvTegraChannel* channel = host1x.acquire_channel();
  CHECK(channel != nullptr);
  const uint32_t index = channel ? channel->index() : 0;
  CHECK(board.host1x.channel_intrmask(index) == kChannelIntrMaskMlockTimeout && board.host1x.channel_mlock_timeout(index) == 408000u * 16);
  const std::vector<FakeNvTegraHost1x::Write> w = board.host1x.channel_writes(index);
  CHECK(w.size() > 2 && w[0].offset == 0x80 && w[0].value == 1 && w[1].offset == 0x88 && w[1].value == 6528000);
  CHECK(host1x.suspend());
  board.host1x.clear_writes();
  CHECK(host1x.resume());
  uint32_t programmed = 0;
  for (const FakeNvTegraHost1x::Write& write : board.host1x.channel_writes(index)) programmed += write.offset == 0x88 && write.value == 6528000;
  CHECK(programmed == 1);
  host1x.release_channel(channel);
  host1x.stop();
  // A guest (no hypervisor aperture) leaves it alone; so does an unknown rate.
  NvTegraHost1x::Config guest = board.config();
  guest.hypervisor = nullptr;
  board.host1x.clear_writes();
  CHECK(host1x.start(guest) == NvTegraHost1x::StartError::None);
  CHECK(host1x.mlock_timeout() == 0);
  channel = host1x.acquire_channel();
  CHECK(channel != nullptr);
  if (channel) for (const FakeNvTegraHost1x::Write& write : board.host1x.channel_writes(channel->index())) CHECK(write.offset != 0x80 && write.offset != 0x88);
  host1x.release_channel(channel);
  host1x.stop();
  board.resources.set_rate(board.device, "host1x", 0);
  CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::None);
  CHECK(host1x.mlock_timeout() == 0);
  host1x.stop();
  expect_clean(board.host1x);
  // Tegra194 has no such register.
  FakeNvTegraBoard xavier(NvTegraSoc::Tegra194);
  CHECK(host1x.start(xavier.config()) == NvTegraHost1x::StartError::None);
  CHECK(host1x.mlock_timeout() == 0);
  host1x.stop();
  expect_clean(xavier.host1x);
}

void test_cpu_mlocks() {
  FakeNvTegraBoard board(NvTegraSoc::Tegra210);
  NvTegraHost1x host1x;
  CHECK(!host1x.cpu_acquire_mlock(0));   // (stopped)
  CHECK(host1x.start(board.config()) == NvTegraHost1x::StartError::None);
  Optional<NvTegraMlockOwner> owner = host1x.mlock_owner(4);
  CHECK(owner.has_value() && !owner->cpu_owns && !owner->channel_owns);
  CHECK(host1x.cpu_acquire_mlock(4));
  CHECK(!host1x.cpu_acquire_mlock(4));   // held: the read returns non-zero
  owner = host1x.mlock_owner(4);
  CHECK(owner.has_value() && owner->cpu_owns && !owner->channel_owns);
  CHECK(host1x.cpu_release_mlock(4));
  CHECK(!host1x.cpu_release_mlock(4));   // not the CPU's any more: nothing written
  CHECK(board.host1x.legacy_mlock_releases() == 1);
  // Held by channel 5: the CPU does not get it and may not release it.
  board.host1x.set_mlock_owner(7, 5);
  owner = host1x.mlock_owner(7);
  CHECK(owner.has_value() && owner->channel_owns && owner->channel == 5 && !owner->cpu_owns);
  CHECK(!host1x.cpu_acquire_mlock(7) && !host1x.cpu_release_mlock(7));
  // Past the 16 MLOCKs.
  CHECK(!host1x.mlock_owner(16).has_value() && !host1x.cpu_acquire_mlock(16) && !host1x.cpu_release_mlock(16));
  CHECK(host1x.suspend());
  CHECK(!host1x.mlock_owner(4).has_value() && !host1x.cpu_acquire_mlock(4));   // (powered down: no register is read)
  CHECK(host1x.resume());
  host1x.stop();
  expect_clean(board.host1x);
  // HW06+ has no such registers.
  FakeNvTegraBoard parker(NvTegraSoc::Tegra186);
  CHECK(host1x.start(parker.config()) == NvTegraHost1x::StartError::None);
  CHECK(!host1x.mlock_owner(0).has_value() && !host1x.cpu_acquire_mlock(0) && !host1x.cpu_release_mlock(0));
  host1x.stop();
  expect_clean(parker.host1x);
}

void test_recovery_releases_mlock() {
  // Tegra114 (no gather filter): a gr2d job takes MLOCK 3 in its gather and hangs. The recovery frees MLOCK 3 (MLOCK_OWNER names channel 2) and
  // leaves MLOCK 9, which channel 4 holds, alone; the dump it keeps shows both the hung job and the MLOCK.
  Rig rig(NvTegraSoc::Tegra114);
  CHECK(rig.started);
  rig.model.teardown_releases_mlocks = false;
  rig.model.set_mlock_owner(9, 4);
  const uint32_t s1 = rig.syncpoint();
  std::vector<uint32_t> words = {op::acquire_mlock(3)};
  for (const uint32_t w : increments(rig.model.info(), s1, 1)) words.push_back(w);
  Gather g(rig.arena, words);
  const NvTegraCommand c[] = {g.command()};
  rig.model.hang(host1x_class::kGr2d);
  NvTegraJobHandle a;
  CHECK(rig.channel.submit(job_for(host1x_class::kGr2d, s1, 1, c), &a) == NvTegraSubmitError::None);
  CHECK(rig.model.mlock_owner(3) == 2);
  NvTegraChannelDump dump;
  CHECK(!rig.channel.last_hang(&dump));
  rig.model.poke_fifo(32, 0x11111111);
  rig.model.poke_fifo(47, 0x22222222);
  rig.model.set_peek_pointers(0x00230021);
  rig.time.advance(100'001);
  rig.channel.check_timeout();
  CHECK(rig.channel.wait(a, 0, false) == driver::FenceStatus::Failed);
  CHECK(rig.model.mlock_owner(3) == FakeNvTegraHost1x::kNobody && rig.model.mlock_owner(9) == 4);
  CHECK(rig.model.legacy_mlock_releases() == 1);
  CHECK(rig.channel.last_hang(&dump));
  CHECK(dump.channel == 2 && dump.legacy && dump.queued == 1 && dump.head_syncpoint == s1 && dump.head_class == host1x_class::kGr2d);
  CHECK(dump.head_end == a.end && dump.head_value == a.end - 1);
  CHECK(dump.mlocks_held == 1u << 3);
  CHECK(dump.fifo_base == 32 && dump.fifo_limit == 47 && dump.fifo_word_count == 16 && dump.peek_pointers == 0x00230021);
  CHECK(dump.fifo_words[0] == 0x11111111 && dump.fifo_words[15] == 0x22222222);
  CHECK(dump.cb_class == host1x_class::kGr2d);
  CHECK(!dump.fifo_empty || dump.dma_get == dump.dma_put);
  // The peek sequence: ENA | CHANNR(2) | address for each word of the slice, then CFPEEK_CTRL = 0.
  const NvTegraHost1xLayout& l = rig.model.layout();
  std::vector<uint32_t> peek;
  for (const FakeNvTegraHost1x::Write& w : rig.model.writes()) if (w.offset == l.cfpeek_ctrl) peek.push_back(w.value);
  CHECK(peek.size() == 18 && peek[0] == (kCfPeekEnable | 2u << 16 | 32) && peek[1] == (kCfPeekEnable | 2u << 16 | 32) &&
        peek[16] == (kCfPeekEnable | 2u << 16 | 47) && peek[17] == 0);
  expect_clean(rig.model);
}

void test_dump_now() {
  // HW05: a dump on request, the FIFO slice clipped to 32 words; HW07 dumps the command processor registers instead.
  {
    Rig rig(NvTegraSoc::Tegra210, 3);
    CHECK(rig.started);
    rig.model.set_mlock_owner(0, 3);
    const NvTegraHost1xLayout& l = rig.model.layout();
    rig.model.write(l.cf_setup(3), 4, 100 | 400u << 16);   // (a bigger slice than the dump keeps)
    for (uint32_t i = 0; i < 64; ++i) rig.model.poke_fifo(100 + i, 0xA000 + i);
    NvTegraChannelDump dump;
    CHECK(rig.channel.dump(&dump));
    CHECK(dump.fifo_base == 100 && dump.fifo_limit == 400 && dump.fifo_word_count == kDumpFifoWords && dump.fifo_words[31] == 0xA000 + 31);
    CHECK(dump.mlocks_held == 1 && dump.queued == 0 && dump.fifo_empty);
    // A slice whose limit lies below its base gives no words.
    rig.model.write(l.cf_setup(3), 4, 50 | 10u << 16);
    CHECK(rig.channel.dump(&dump) && dump.fifo_word_count == 0);
    rig.channel.stop(0);
    CHECK(!rig.channel.dump(&dump));
    expect_clean(rig.model);
  }
  {
    Rig rig(NvTegraSoc::Tegra194, 5);
    CHECK(rig.started);
    const uint32_t s1 = rig.syncpoint();
    Gather g(rig.arena, increments(rig.model.info(), s1, 1));
    const NvTegraCommand c[] = {g.command()};
    rig.model.hang(host1x_class::kVic);
    NvTegraJobHandle a;
    CHECK(rig.channel.submit(job_for(host1x_class::kVic, s1, 1, c), &a) == NvTegraSubmitError::None);
    NvTegraChannelDump dump;
    CHECK(rig.channel.dump(&dump));
    CHECK(!dump.legacy && dump.fifo_word_count == 0 && dump.queued == 1 && dump.head_syncpoint == s1);
    CHECK(dump.cmdp_class == host1x_class::kHost1x || dump.cmdp_class == host1x_class::kVic);
    CHECK(dump.dma_start == rig.channel.push_buffer().bus());
    rig.time.advance(100'001);
    rig.channel.check_timeout();
    CHECK(rig.channel.last_hang(&dump) && dump.head_syncpoint == s1 && !dump.legacy);
    expect_clean(rig.model);
  }
}

}  // namespace

int main() {
  test_literal_offsets();
  test_tegra186_mlock_timeout();
  test_cpu_mlocks();
  test_recovery_releases_mlock();
  test_dump_now();
  if (g_failed) {
    printf("NvTegraDebugTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraDebugTest: all passed\n");
  return 0;
}
