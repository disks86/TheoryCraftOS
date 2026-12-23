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

// The V3D device (Vc4V3dDevice) on the board model where no thread can be started (tests/KernelStubs.cpp with src/Kernel/Sync.cpp): every
// completion, the out-of-memory worker, the hang timer and the autosuspend happen in poll(), which wait() and every wait of the device call. Covers
// the bind of section 7 write by write, the autosuspend and the power-up of 15, render-only and binning jobs (10.2 to 10.5) with bin and render
// overlapping and jobs kept in order, the five-jobs throttle (10.7), the out-of-memory worker and slot ownership (14), a stale OUTOMEM reported again during its supply, the hang timer with the
// GFXH-16 clear and the recovery with and without a reset line (15), perfmon gating (17), polling without an interrupt line, suspend and resume,
// stop with work queued, a dead block, power and clock failures, refused jobs, and memory running out at every allocation of start() and submit().
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include "FakeVc4V3dBoard.hpp"

using namespace hardware;
using namespace hardware::vc4_v3d;
using drivertest::FakeVc4V3dBlock;
using drivertest::FakeVc4V3dBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kIntctl = 0x030, kIntena = 0x034, kIntdis = 0x038, kSlcactl = 0x024, kBpoa = 0x308, kBpos = 0x30c, kVpmbase = 0x504;
constexpr uint32_t kPctrc = 0x670, kPctre = 0x674;

bool clean(const FakeVc4V3dBoard& board) {
  const std::vector<std::string> v = board.block.violations();
  for (const std::string& line : v) printf("  violation: %s\n", line.c_str());
  return v.empty();
}

uint32_t lists_of(const FakeVc4V3dBoard& board, uint32_t thread) {
  uint32_t n = 0;
  for (const FakeVc4V3dBlock::List& list : board.block.lists()) n += list.thread == thread;
  return n;
}

void bind_sequence() {
  auto board = std::make_unique<FakeVc4V3dBoard>();
  Vc4V3dDevice device;
  CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None);
  CHECK(!device.threaded() && device.interrupt_driven() && device.powered() && board->lines.attached(FakeVc4V3dBoard::kLine) == 1);
  CHECK(device.identity().version == 21 && device.identity().slices == 3 && device.identity().qpus_per_slice == 4);
  // Section 7: domain, clock, VPMBASE = 0, the interrupt enable of 14 (no OUTOMEM: there is no pool yet), IDENT0, BPOA = BPOS = 0.
  CHECK(board->log.in_order({"power_on v3d@7ec00000 ", "clock_enable v3d@7ec00000 "}));
  CHECK(board->block.regs.wrote_exactly({{kVpmbase, 0}, {kIntctl, 3}, {kIntdis, 0xfffffffc}, {kIntena, 3}, {kBpoa, 0}, {kBpos, 0}}));
  CHECK(board->block.enabled() == 3);
  // Autosuspend: still up 39 ms later, down at 40 ms (interrupts disabled, then the clock and the domain).
  board->time.advance(39'000);
  device.poll();
  CHECK(device.powered());
  board->time.advance(1'000);
  const uint64_t from = board->block.regs.write_count();
  device.poll();
  CHECK(!device.powered() && board->resources.all_off());
  CHECK(board->block.regs.wrote_exactly({{kIntdis, 0xffffffff}, {kIntctl, 0xffffffff}}, from));
  CHECK(board->log.in_order({"clock_disable v3d@7ec00000 ", "power_off v3d@7ec00000 "}));
  device.stop();
  CHECK(board->resources.all_off() && board->lines.total_attached() == 0 && board->resources.unbalanced == 0 && clean(*board));
  CHECK(board->arena.live_device_allocations() == 0 && board->arena.live_heap_allocations() == 0);
}

void bind_failures() {
  {  // Not a V3D: the power goes again and the line is given back.
    auto board = std::make_unique<FakeVc4V3dBoard>();
    board->block.regs.define(0x000).reset_value(0x02443357);
    Vc4V3dDevice device;
    CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::WrongIdent);
    CHECK(board->resources.all_off() && board->lines.total_attached() == 0 && board->arena.live_heap_allocations() == 0);
  }
  {  // A Cygnus (version 26) where a V3D 2.1 was expected.
    auto board = std::make_unique<FakeVc4V3dBoard>();
    board->block.regs.define(0x004).reset_value(0x00102436);
    Vc4V3dDevice device;
    CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::WrongIdent && board->resources.all_off());
  }
  {  // A dead block (powered, but every read is all-ones).
    auto board = std::make_unique<FakeVc4V3dBoard>();
    Vc4V3dDevice device;
    Vc4V3dDevice::Config config = board->config();
    board->resources.observer = nullptr;   // the model never powers up
    board->block.set_powered(false);
    CHECK(device.start(config) == Vc4V3dDevice::StartError::WrongIdent && board->resources.all_off());
  }
  {  // The domain fails; then the clock fails (the domain is switched off again).
    auto board = std::make_unique<FakeVc4V3dBoard>();
    Vc4V3dDevice device;
    board->resources.fail("power_on", "", driver::ResourceStatus::Timeout);
    CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::NoPower && board->resources.all_off() && board->lines.total_attached() == 0);
    board->resources.fail("clock_enable", "", driver::ResourceStatus::Failed);
    CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::NoPower && board->resources.all_off());
    CHECK(board->log.in_order({"clock_enable v3d@7ec00000 ", "power_off v3d@7ec00000 "}));
    CHECK(board->block.regs.write_count() == 0);
  }
  {  // A clock the platform cannot switch is taken as the firmware left it.
    auto board = std::make_unique<FakeVc4V3dBoard>();
    board->resources.fail("clock_enable", "", driver::ResourceStatus::Unsupported, false);
    board->block.set_powered(true);
    board->resources.observer = nullptr;
    Vc4V3dDevice device;
    CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None && device.clock_assumed());
    device.stop();
    CHECK(board->resources.all_off());
  }
  {  // Bad configurations.
    auto board = std::make_unique<FakeVc4V3dBoard>();
    Vc4V3dDevice device;
    Vc4V3dDevice::Config config = board->config();
    config.registers = nullptr;
    CHECK(device.start(config) == Vc4V3dDevice::StartError::BadConfig);
    config = board->config();
    config.device = nullptr;
    CHECK(device.start(config) == Vc4V3dDevice::StartError::BadConfig);
    CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None);
    CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::AlreadyStarted);
  }
}

void render_only_job() {
  auto board = std::make_unique<FakeVc4V3dBoard>();
  board->block.completion = FakeVc4V3dBlock::Completion::Clock;
  Vc4V3dDevice device;
  CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None);
  Vc4V3dBuffer* color = nullptr;
  CHECK(device.create_buffer(64 * 64 * 4, BufferKind::User, &color) == BufferError::None && color);
  // The first buffer allocated the binner pool, and OUTOMEM is enabled from now on (7, "First use").
  CHECK(board->block.regs.writes_to(kIntena).back() == 4 && board->block.enabled() == 7);
  drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(board->arena, color, false);
  uint64_t seqno = 0;
  CHECK(job.run(device, &seqno) == SubmitError::None && seqno == 1);
  CHECK(lists_of(*board, 0) == 0 && lists_of(*board, 1) == 1);
  const std::vector<FakeVc4V3dBlock::List> lists = board->block.lists();
  CHECK(!lists.empty() && !lists[0].bytes.empty() && lists[0].bytes[0] == packet::kClearColors);
  CHECK(board->block.regs.wrote_in_order({{0x020, 4}, {kSlcactl, 0x0f0f0000}, {0x114, lists[0].start}, {0x10c, lists[0].end}}));
  CHECK(device.wait(seqno, 1'000'000) == driver::FenceStatus::Done && device.finished_seqno() == 1);
  const Vc4V3dStatistics s = device.statistics();
  CHECK(s.jobs_done == 1 && s.render_jobs == 1 && s.bin_jobs == 0 && s.interrupts >= 1 && s.hangs == 0);
  CHECK(device.destroy_buffer(color) == BufferError::None);
  device.stop();
  CHECK(clean(*board) && board->resources.all_off() && board->arena.live_device_allocations() == 0 && board->arena.live_heap_allocations() == 0);
}

void bin_and_render_overlap() {
  auto board = std::make_unique<FakeVc4V3dBoard>();
  Vc4V3dDevice device;
  CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None);
  Vc4V3dBuffer* color = nullptr;
  CHECK(device.create_buffer(64 * 64 * 4, BufferKind::User, &color) == BufferError::None);
  drivertest::FakeVc4V3dJob a = drivertest::fake_vc4v3d_job(board->arena, color, true);
  drivertest::FakeVc4V3dJob b = drivertest::fake_vc4v3d_job(board->arena, color, true);
  drivertest::FakeVc4V3dJob c = drivertest::fake_vc4v3d_job(board->arena, color, false);
  uint64_t sa = 0, sb = 0, sc = 0;
  CHECK(a.run(device, &sa) == SubmitError::None && b.run(device, &sb) == SubmitError::None && c.run(device, &sc) == SubmitError::None);
  CHECK(sa == 1 && sb == 2 && sc == 3);
  // Only A bins; each bin job holds a slot.
  CHECK(lists_of(*board, 0) == 1 && lists_of(*board, 1) == 0 && __builtin_popcount(device.binner_slots_used()) == 2);
  const std::vector<FakeVc4V3dBlock::List> first = board->block.lists();
  CHECK(first[0].bytes[0] == packet::kTileBinningModeConfig);
  board->block.finish(0);   // A binned: A renders while B bins
  device.poll();
  CHECK(lists_of(*board, 0) == 2 && lists_of(*board, 1) == 1 && board->block.running(0) && board->block.running(1));
  board->block.finish(0);   // B binned, but A still renders: B waits
  device.poll();
  CHECK(lists_of(*board, 1) == 1 && device.finished_seqno() == 0);
  board->block.finish(1);   // A done: B renders; C (no binning list) must stay behind B
  device.poll();
  CHECK(device.finished_seqno() == 1 && lists_of(*board, 1) == 2 && __builtin_popcount(device.binner_slots_used()) == 1);
  board->block.finish(1);
  device.poll();
  CHECK(device.finished_seqno() == 2 && lists_of(*board, 1) == 3);
  board->block.finish(1);
  CHECK(device.wait(sc, 1000) == driver::FenceStatus::Done && device.binner_slots_used() == 0);
  // The rendering list of a binning job waits on the semaphore and branches into the binned list of its slot.
  const std::vector<FakeVc4V3dBlock::List> all = board->block.lists();
  bool waits = false;
  for (uint8_t byte : all[1].bytes) waits |= byte == packet::kWaitOnSemaphore;
  CHECK(all[1].thread == 1 && waits);
  CHECK(device.wait(sa, 0) == driver::FenceStatus::Done && device.wait(sb, 0) == driver::FenceStatus::Done);
  CHECK(device.destroy_buffer(color) == BufferError::None);
  device.stop();
  CHECK(clean(*board) && board->arena.live_device_allocations() == 0);
}

void throttle() {
  auto board = std::make_unique<FakeVc4V3dBoard>();
  Vc4V3dDevice device;
  CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None);
  Vc4V3dBuffer* color = nullptr;
  CHECK(device.create_buffer(64 * 64 * 4, BufferKind::User, &color) == BufferError::None);
  drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(board->arena, color, false);
  uint64_t seqno = 0;
  for (uint32_t i = 0; i < kMaxJobsInFlight; ++i) CHECK(job.run(device, &seqno) == SubmitError::None);
  // The sixth waits for the oldest: it finishes 20 ms into the wait.
  board->time.at(20'000, [&] { board->block.finish(1); });
  const uint64_t before = board->time.now_us();
  CHECK(job.run(device, &seqno) == SubmitError::None && seqno == kMaxJobsInFlight + 1);
  CHECK(board->time.now_us() - before >= 20'000 && device.finished_seqno() == 1);
  for (uint32_t i = 0; i < kMaxJobsInFlight; ++i) {
    board->block.finish(1);
    device.poll();
  }
  CHECK(device.wait(seqno, 0) == driver::FenceStatus::Done && device.statistics().jobs_done == kMaxJobsInFlight + 1);
  CHECK(device.destroy_buffer(color) == BufferError::None);
  device.stop();
  CHECK(clean(*board));
}

void out_of_memory() {
  auto board = std::make_unique<FakeVc4V3dBoard>();
  board->block.completion = FakeVc4V3dBlock::Completion::Clock;
  board->block.out_of_memory_bins = 2;
  Vc4V3dDevice device;
  CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None);
  Vc4V3dBuffer* color = nullptr;
  CHECK(device.create_buffer(64 * 64 * 4, BufferKind::User, &color) == BufferError::None);
  drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(board->arena, color, true);
  uint64_t seqno = 0;
  CHECK(job.run(device, &seqno) == SubmitError::None);
  CHECK(device.wait(seqno, 1'000'000) == driver::FenceStatus::Done);
  // One overflow slot (512 KiB), handed over with BPOA, BPOS, then INTCTL = INTENA = OUTOMEM (14); the binner keeps it after the job.
  const auto supplies = board->block.supplies();
  CHECK(supplies.size() == 2 && supplies[1].second == 512u << 10);   // (supplies[0] is BPOS = 0 of the bind)
  CHECK(board->block.regs.wrote_in_order({{kBpoa, supplies[1].first}, {kBpos, 512u << 10}, {kIntctl, 4}, {kIntena, 4}}));
  CHECK(__builtin_popcount(device.binner_slots_used()) == 1);
  // The second job runs out too: the slot the binner had becomes the binning job's and is freed with its render; the new one stays with the binner.
  CHECK(job.run(device, &seqno) == SubmitError::None);
  CHECK(device.wait(seqno, 1'000'000) == driver::FenceStatus::Done);
  CHECK(board->block.supplies().size() == 3 && __builtin_popcount(device.binner_slots_used()) == 1);
  CHECK(device.statistics().out_of_memory == 2 && device.statistics().out_of_memory_timeouts == 0);
  // The autosuspend takes it back from the binner first (BPOA = BPOS = 0).
  board->time.advance(kAutosuspendUs);
  device.poll();
  CHECK(!device.powered() && device.binner_slots_used() == 0 && board->block.regs.writes_to(kBpos).back() == 0);
  CHECK(device.destroy_buffer(color) == BufferError::None);
  device.stop();
  CHECK(clean(*board) && board->arena.live_device_allocations() == 0);
}

// The line is raised again while the worker hands the slot over (after BPOA, before BPOS): the fast routine reads OUTOMEM, still asserted, and
// masks it. The worker that this second report wakes finds the binner no longer out of memory: it only re-enables OUTOMEM, and takes no slot.
void stale_out_of_memory() {
  auto board = std::make_unique<FakeVc4V3dBoard>();
  board->block.completion = FakeVc4V3dBlock::Completion::Clock;
  board->block.out_of_memory_bins = 1;
  bool raised = false;
  board->block.on_overflow_address = [&] {
    if (raised || (board->block.status() & 4) == 0) return;   // (not the BPOA = 0 of the bind: the supply to a waiting binner)
    raised = true;
    (void)board->lines.raise(FakeVc4V3dBoard::kLine);
  };
  Vc4V3dDevice device;
  CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None);
  Vc4V3dBuffer* color = nullptr;
  CHECK(device.create_buffer(64 * 64 * 4, BufferKind::User, &color) == BufferError::None);
  drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(board->arena, color, true);
  uint64_t seqno = 0;
  CHECK(job.run(device, &seqno) == SubmitError::None);
  CHECK(device.wait(seqno, 1'000'000) == driver::FenceStatus::Done);
  CHECK(raised);
  device.poll();   // (the second report may still be pending when the fence is signalled)
  const Vc4V3dStatistics s = device.statistics();
  CHECK(s.out_of_memory == 1 && s.stale_out_of_memory == 1 && s.out_of_memory_timeouts == 0);
  CHECK(board->block.supplies().size() == 2 && __builtin_popcount(device.binner_slots_used()) == 1);   // (supplies[0] is BPOS = 0 of the bind)
  CHECK((board->block.enabled() & 4) != 0);   // OUTOMEM enabled again for the next job
  // The next job that runs out is served as usual.
  board->block.out_of_memory_bins = 1;
  CHECK(job.run(device, &seqno) == SubmitError::None);
  CHECK(device.wait(seqno, 1'000'000) == driver::FenceStatus::Done);
  CHECK(device.statistics().out_of_memory == 2 && board->block.supplies().size() == 3);
  CHECK(device.destroy_buffer(color) == BufferError::None);
  device.stop();
  CHECK(clean(*board) && board->arena.live_device_allocations() == 0);
}

void hang_recovery(bool with_reset, uint32_t thread) {
  auto board = std::make_unique<FakeVc4V3dBoard>();
  board->block.completion = FakeVc4V3dBlock::Completion::Clock;
  Vc4V3dDevice device;
  CHECK(device.start(board->config(with_reset)) == Vc4V3dDevice::StartError::None);
  Vc4V3dBuffer* color = nullptr;
  CHECK(device.create_buffer(64 * 64 * 4, BufferKind::User, &color) == BufferError::None);
  drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(board->arena, color, thread == 0);
  board->block.hang(thread);
  uint64_t seqno = 0;
  CHECK(job.run(device, &seqno) == SubmitError::None);
  const driver::FenceStatus status = device.wait(seqno, 2'000'000);
  const Vc4V3dStatistics s = device.statistics();
  // 100 ms: no progress, ICC/UCC cleared (GFXH-16); 200 ms: hung.
  CHECK(s.stall_cache_clears == 1 && s.hangs == 1);
  CHECK(board->block.regs.wrote_in_order({{kSlcactl, 0x00000f0f}, {kIntdis, 0xffffffff}, {kIntctl, 0xffffffff}}));
  const Vc4V3dHangState hang = device.hang_state();
  CHECK(hang.valid && (thread == 0 ? hang.bin_seqno == seqno && hang.start_bin != 0 : hang.render_seqno == seqno && hang.start_render != 0));
  CHECK(hang.registers.ct0ca == hang.start_bin || thread == 1);
  if (with_reset) {
    CHECK(s.resets == 1 && board->block.resets() == 1 && board->log.in_order({"reset_assert v3d@7ec00000 ", "reset_release v3d@7ec00000 "}));
    // After the reset: VPMBASE = 0 and the interrupt enable again.
    CHECK(board->block.regs.wrote_in_order({{kIntctl, 0xffffffff}, {kVpmbase, 0}, {kIntctl, 7}, {kIntdis, 0xfffffff8}, {kIntena, 7}}));
  } else {
    CHECK(s.resets == 0 && !board->log.contains("reset_assert v3d@7ec00000 "));
  }
  if (thread == 0) {
    // The bin job is binned again (same list), then renders: done.
    CHECK(lists_of(*board, 0) == (with_reset ? 2u : 2u) && status == (with_reset ? driver::FenceStatus::Done : driver::FenceStatus::Done));
  } else {
    // The render job is retired, as failed.
    CHECK(status == driver::FenceStatus::Failed && s.jobs_failed == 1);
  }
  // The device goes on working.
  CHECK(job.run(device, &seqno) == SubmitError::None || !with_reset);
  if (with_reset) CHECK(device.wait(seqno, 1'000'000) == driver::FenceStatus::Done);
  CHECK(device.destroy_buffer(color) == BufferError::None);
  device.stop();
  CHECK(board->resources.all_off() && board->arena.live_device_allocations() == 0);
}

void polling() {
  auto board = std::make_unique<FakeVc4V3dBoard>();
  board->lines.refuse_attach = true;
  board->block.completion = FakeVc4V3dBlock::Completion::Clock;
  Vc4V3dDevice device;
  CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None && !device.interrupt_driven());
  Vc4V3dBuffer* color = nullptr;
  CHECK(device.create_buffer(64 * 64 * 4, BufferKind::User, &color) == BufferError::None);
  drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(board->arena, color, true);
  board->block.out_of_memory_bins = 1;
  uint64_t seqno = 0;
  for (int i = 0; i < 3; ++i) {
    CHECK(job.run(device, &seqno) == SubmitError::None);
    CHECK(device.wait(seqno, 1'000'000) == driver::FenceStatus::Done);
  }
  CHECK(device.statistics().jobs_done == 3 && device.statistics().out_of_memory == 1 && board->block.supplies().size() == 2);
  CHECK(device.destroy_buffer(color) == BufferError::None);
  device.stop();
  CHECK(clean(*board));
}

void perfmons() {
  auto board = std::make_unique<FakeVc4V3dBoard>();
  Vc4V3dDevice device;
  CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None);
  const uint8_t events[] = {13, 14};
  const uint8_t bad[] = {30};
  CHECK(device.create_perfmon(ArrayView<const uint8_t>(bad, 1)) == 0 && device.create_perfmon(ArrayView<const uint8_t>()) == 0);
  const uint32_t id = device.create_perfmon(ArrayView<const uint8_t>(events, 2));
  CHECK(id != 0);
  Vc4V3dBuffer* color = nullptr;
  CHECK(device.create_buffer(64 * 64 * 4, BufferKind::User, &color) == BufferError::None);
  drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(board->arena, color, true);
  uint64_t a = 0, b = 0;
  CHECK(job.run(device, &a, id + 7) == SubmitError::BadPerfmon);
  CHECK(job.run(device, &a, id) == SubmitError::None && job.run(device, &b, 0) == SubmitError::None);
  // 17: PCTRS(i) = event, PCTRC = mask, PCTRE = 0x80000000 | mask, before the bin thread starts.
  CHECK(board->block.regs.wrote_in_order({{0x684, 13}, {0x68c, 14}, {kPctrc, 3}, {kPctre, 0x80000003}, {0x110, board->block.lists()[0].start}}));
  uint64_t values[2] = {};
  CHECK(!device.perfmon_values(id, ArrayView<uint64_t>(values, 2)));   // (still counting)
  CHECK(!device.destroy_perfmon(id));                                  // (a job uses it)
  board->block.finish(0);
  device.poll();
  // B has another perfmon (none): it does not bin while A renders.
  CHECK(lists_of(*board, 0) == 1 && lists_of(*board, 1) == 1);
  board->block.finish(1);
  device.poll();
  // A done: the counters stop (PCTRE = 0), then B bins.
  CHECK(board->block.regs.writes_to(kPctre).back() == 0 && lists_of(*board, 0) == 2);
  CHECK(device.perfmon_values(id, ArrayView<uint64_t>(values, 2)) && values[0] == 14 && values[1] == 14);   // bin and render, 7 each
  board->block.finish(0);
  device.poll();
  board->block.finish(1);
  CHECK(device.wait(b, 1000) == driver::FenceStatus::Done);
  CHECK(device.perfmon_values(id, ArrayView<uint64_t>(values, 2)) && values[0] == 14);
  CHECK(device.destroy_perfmon(id) && !device.destroy_perfmon(id));
  CHECK(device.destroy_buffer(color) == BufferError::None);
  device.stop();
  CHECK(clean(*board));
}

void suspend_resume() {
  auto board = std::make_unique<FakeVc4V3dBoard>();
  board->block.completion = FakeVc4V3dBlock::Completion::Clock;
  Vc4V3dDevice device;
  CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None);
  Vc4V3dBuffer* color = nullptr;
  CHECK(device.create_buffer(64 * 64 * 4, BufferKind::User, &color) == BufferError::None);
  drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(board->arena, color, true);
  uint64_t seqno = 0;
  CHECK(job.run(device, &seqno) == SubmitError::None);
  CHECK(device.suspend());   // the job finishes first
  CHECK(device.wait(seqno, 0) == driver::FenceStatus::Done && !device.powered() && board->resources.all_off());
  CHECK(job.run(device, &seqno) == SubmitError::Stopped);
  device.resume();
  const uint64_t from = board->block.regs.write_count();
  CHECK(job.run(device, &seqno) == SubmitError::None && device.powered());
  // The power-up of 15: VPMBASE = 0, then the interrupts with OUTOMEM (the pool exists).
  const auto writes = board->block.regs.writes();
  CHECK(writes.size() >= from + 5 && writes[from].offset == kVpmbase && writes[from].value == 0 && writes[from + 1].offset == kIntctl &&
        writes[from + 1].value == 7 && writes[from + 2].offset == kIntdis && writes[from + 2].value == 0xfffffff8 &&
        writes[from + 3].offset == kIntena && writes[from + 3].value == 7 && writes[from + 4].offset == 0x020);
  CHECK(device.wait(seqno, 1'000'000) == driver::FenceStatus::Done && device.statistics().power_ups == 2);
  CHECK(device.destroy_buffer(color) == BufferError::None);
  device.stop();
  CHECK(clean(*board) && board->resources.all_off());
}

void stop_with_work() {
  auto board = std::make_unique<FakeVc4V3dBoard>();
  Vc4V3dDevice device;
  CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None);
  Vc4V3dBuffer* color = nullptr;
  CHECK(device.create_buffer(64 * 64 * 4, BufferKind::User, &color) == BufferError::None);
  drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(board->arena, color, true);
  uint64_t a = 0, b = 0;
  board->block.hang(0);
  CHECK(job.run(device, &a) == SubmitError::None && job.run(device, &b) == SubmitError::None);
  // The buffer is still held by the jobs: destroy only marks it.
  CHECK(device.destroy_buffer(color) == BufferError::None && device.buffers()->statistics().live == 1);
  device.stop();   // the jobs never finish (manual completion): recovered by the hang timer, then failed
  CHECK(device.wait(a, 0) == driver::FenceStatus::Failed || device.wait(a, 0) == driver::FenceStatus::Done);
  CHECK(!device.started() && board->resources.all_off() && board->lines.total_attached() == 0);
  CHECK(board->arena.live_device_allocations() == 0 && board->arena.live_heap_allocations() == 0);
  CHECK(job.run(device, &a) == SubmitError::Stopped);
}

void refused_jobs() {
  auto board = std::make_unique<FakeVc4V3dBoard>();
  Vc4V3dDevice device;
  CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None);
  Vc4V3dBuffer* color = nullptr;
  CHECK(device.create_buffer(64 * 64 * 4, BufferKind::User, &color) == BufferError::None);
  drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(board->arena, color, true);
  uint64_t seqno = 0;
  job.bcl.pop_back();   // no FLUSH at the end
  CHECK(job.run(device, &seqno) == SubmitError::Invalid && device.last_job_error() == JobError::BclBadEnd && seqno == 0);
  // (the job hive keeps the block its first job took)
  const uint64_t heap = board->arena.live_heap_allocations(), dev = board->arena.live_device_allocations();
  job = drivertest::fake_vc4v3d_job(board->arena, color, false);
  job.submit.color_write.hindex = 5;
  CHECK(job.run(device, &seqno) == SubmitError::Invalid && device.last_job_error() == JobError::BadBufferIndex);
  // A buffer that is not the device's, and one that was purged.
  job = drivertest::fake_vc4v3d_job(board->arena, color, false);
  Vc4V3dBuffer stranger(BufferKind::User);
  job.buffers[0] = &stranger;
  CHECK(job.run(device, &seqno) == SubmitError::BadBuffer);
  bool retained = true;
  CHECK(device.madvise(color, Madvise::DontNeed, &retained) == BufferError::None && retained);
  CHECK(device.buffers()->purge() >= 64 * 64 * 4);
  job.buffers[0] = color;
  CHECK(job.run(device, &seqno) == SubmitError::BadBuffer);
  CHECK(device.madvise(color, Madvise::WillNeed, &retained) == BufferError::None && !retained);
  CHECK(board->arena.live_heap_allocations() == heap && board->arena.live_device_allocations() == dev - 1);   // (the purged buffer's memory)
  CHECK(device.statistics().jobs_submitted == 0 && device.binner_slots_used() == 0);
  CHECK(device.destroy_buffer(color) == BufferError::None);
  device.stop();
  CHECK(clean(*board));
}

void memory_runs_out() {
  // start(): every allocation index.
  bool reached = false;
  for (uint32_t n = 0;; ++n) {
    auto board = std::make_unique<FakeVc4V3dBoard>();
    Vc4V3dDevice device;
    board->arena.fail_after(n);
    const Vc4V3dDevice::StartError error = device.start(board->config());
    board->arena.clear_failures();
    if (error == Vc4V3dDevice::StartError::None) {
      device.stop();
      CHECK(board->arena.live_heap_allocations() == 0 && n > 0);
      reached = true;
      break;
    }
    CHECK(error == Vc4V3dDevice::StartError::OutOfMemory && board->resources.all_off() && board->lines.total_attached() == 0);
    CHECK(board->arena.live_heap_allocations() == 0 && board->arena.live_device_allocations() == 0);
    if (n > 64) break;
  }
  CHECK(reached);
  // create_buffer() and submit(): every allocation index, binning and not.
  for (bool binning : {false, true}) {
    reached = false;
    uint32_t tried = 0;
    for (uint32_t n = 0;; ++n) {
      tried = n;
      auto board = std::make_unique<FakeVc4V3dBoard>();
      board->block.completion = FakeVc4V3dBlock::Completion::Clock;
      Vc4V3dDevice device;
      CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None);
      drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(board->arena, nullptr, binning);
      board->arena.fail_after(n);
      Vc4V3dBuffer* color = nullptr;
      const BufferError created = device.create_buffer(64 * 64 * 4, BufferKind::User, &color);
      SubmitError submitted = SubmitError::OutOfMemory;
      uint64_t seqno = 0;
      job.buffers[0] = color;
      if (created == BufferError::None) submitted = job.run(device, &seqno);
      board->arena.clear_failures();
      if (submitted == SubmitError::None) {
        CHECK(device.wait(seqno, 1'000'000) == driver::FenceStatus::Done);
        CHECK(device.destroy_buffer(color) == BufferError::None);
        device.stop();
        CHECK(board->arena.live_heap_allocations() == 0 && board->arena.live_device_allocations() == 0 && clean(*board));
        reached = true;
        break;
      }
      CHECK(created == BufferError::OutOfMemory || submitted == SubmitError::OutOfMemory);
      CHECK(device.statistics().jobs_submitted == 0 && device.binner_slots_used() == 0);
      if (color) CHECK(device.destroy_buffer(color) == BufferError::None);
      device.stop();
      CHECK(board->arena.live_heap_allocations() == 0 && board->arena.live_device_allocations() == 0);
      if (n > 200) break;
    }
    CHECK(reached && tried >= 6);
  }
}

}  // namespace

int main() {
  bind_sequence();
  bind_failures();
  render_only_job();
  bin_and_render_overlap();
  throttle();
  out_of_memory();
  stale_out_of_memory();
  hang_recovery(true, 1);
  hang_recovery(true, 0);
  hang_recovery(false, 1);
  polling();
  perfmons();
  suspend_resume();
  stop_with_work();
  refused_jobs();
  memory_runs_out();
  if (g_failed) {
    printf("Vc4V3dDevicePumpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4V3dDevicePumpTest: all passed\n");
  return 0;
}
