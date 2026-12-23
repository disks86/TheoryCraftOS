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

// The performance counters of the Mali Utgard unit (docs/Hardware/Arm/MaliUtgard.md 5.1, 5.2, 5.4, 16, 18 item 11; MaliUtgard.Counters.md): the
// event tables checked against the document's numbering, the exact register writes of the GP, PP and L2 counter blocks, and the device counting the
// events of GP jobs, Mali-400 and Mali-450 PP jobs and the L2 caches against the board model (FakeMaliUtgardBoard), across a failed job and a power cycle.
// Single-threaded (tests/KernelStubs.cpp).
#include <stdint.h>
#include <stdio.h>
#include <set>
#include <vector>
#include "FakeMaliUtgardBoard.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPerfCounters.hpp"

using namespace hardware;
using namespace hardware::mali_utgard;
using drivertest::FakeMaliUtgardBoard;
using drivertest::FakeMaliUtgardGpu;
using drivertest::RegisterModel;
using Board = FakeMaliUtgardBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kSecond = 1'000'000;

void expect_clean(Board& board, int line) {
  const std::vector<std::string> v = board.gpu.violations();
  if (!v.empty()) {
    printf("FAILED line %d: %zu violations, first: %s\n", line, v.size(), v[0].c_str());
    ++g_failed;
  }
}

int64_t index_of(const std::vector<FakeMaliUtgardGpu::Write>& writes, uint64_t offset, uint32_t value) {
  for (size_t i = 0; i < writes.size(); ++i)
    if (writes[i].offset == offset && writes[i].value == value) return static_cast<int64_t>(i);
  return -1;
}

// --- The event numbers (Counters.md), typed in from the document's tables.

void test_event_tables() {
  // GP: 0x01-0x0C, 0x0E-0x10, 0x13, 0x16-0x19, 0x1B, 0x1C, 0x1E, 0x20, 0x21.
  const std::set<uint32_t> gp = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0E, 0x0F, 0x10, 0x13,
                                 0x16, 0x17, 0x18, 0x19, 0x1B, 0x1C, 0x1E, 0x20, 0x21};
  CHECK(gp.size() == counters::kGpEventCount);
  for (uint32_t e = 0; e < 0x200; ++e) CHECK(counter_event_valid(CounterUnit::Gp, static_cast<uint16_t>(e)) == (gp.count(e) != 0 || e == kCounterOff));
  // PP: the generated table's numbers, every one valid, the others not.
  std::set<uint32_t> pp;
  for (const counters::Event& e : counters::kPpEvents) pp.insert(e.number);
  CHECK(pp.size() == counters::kPpEventCount && pp.count(0x00) && pp.count(0x18) && pp.count(0x3D) && !pp.count(0x3E));
  // The four PP events GX525 names with the same numbers (Counters.md).
  CHECK(pp.count(0x1C) && pp.count(0x23) && pp.count(0x26) && pp.count(0x2E));
  for (uint32_t e = 0; e < 0x200; ++e) CHECK(counter_event_valid(CounterUnit::Pp, static_cast<uint16_t>(e)) == (pp.count(e) != 0 || e == kCounterOff));
  // L2: the two clock counts; the port events from the document's L2 table, by hand.
  std::set<uint32_t> l2 = {0x01, 0x02, 0x08, 0x09, 0x0A, 0x0B};
  for (uint32_t base = 0; base <= 8; ++base)
    for (const uint32_t port : {0x10u, 0x20u, 0x30u, 0x40u, 0x50u, 0x60u}) l2.insert(base + port);
  CHECK(l2.size() == 2 + 4 + 9 * 6);
  for (uint32_t e = 0; e < 0x200; ++e) CHECK(counter_event_valid(CounterUnit::L2, static_cast<uint16_t>(e)) == (l2.count(e) != 0 || e == kCounterOff));
  // The checklist's two events (18 item 11).
  CHECK(counters::kGpVerticesProcessed == 0x0A && counters::kPpPolygonCount == 0x18);
  CounterSelection selection;
  CHECK(counter_selection_valid(selection));
  selection.gp.event[1] = 0x0D;
  CHECK(!counter_selection_valid(selection));
  selection.gp.event[1] = 0x0A;
  selection.l2.event[0] = 0x0C;   // (read hits at the master port: hits exist for slave ports only)
  CHECK(!counter_selection_valid(selection));
  selection.l2.event[0] = 0x14;
  CHECK(counter_selection_valid(selection));
}

// --- The register blocks (5.1, 5.2, 5.4).

void test_processor_registers() {
  // GP.
  RegisterModel gp("gp", 0x100);
  for (const uint32_t r : {reg::kGpPerfCnt0Enable, reg::kGpPerfCnt1Enable, reg::kGpPerfCnt0Src, reg::kGpPerfCnt1Src, reg::kGpPerfCnt0Value, reg::kGpPerfCnt1Value})
    gp.define(r);
  gp.poke(reg::kGpPerfCnt0Value, 1234);
  gp.poke(reg::kGpPerfCnt1Value, 99);
  MaliUtgardProcessorCounters g(gp, CounterUnit::Gp);
  CounterPair pair;
  pair.event[0] = 0x0A;
  g.program(pair);
  // The event, then the enable; the counter that is off disabled.
  CHECK(gp.wrote_exactly({{reg::kGpPerfCnt0Src, 0x0A}, {reg::kGpPerfCnt0Enable, 1}, {reg::kGpPerfCnt1Enable, 0}}));
  uint32_t values[2] = {7, 7};
  g.read(pair, values);
  CHECK(values[0] == 1234 && values[1] == 0 && gp.read_count(reg::kGpPerfCnt1Value) == 0);
  gp.clear_log();
  g.switch_off(pair);
  CHECK(gp.wrote_exactly({{reg::kGpPerfCnt0Enable, 0}}));
  pair.event[1] = 0x01;
  gp.clear_log();
  g.program(pair);
  CHECK(gp.wrote_exactly({{reg::kGpPerfCnt0Src, 0x0A}, {reg::kGpPerfCnt0Enable, 1}, {reg::kGpPerfCnt1Src, 0x01}, {reg::kGpPerfCnt1Enable, 1}}));
  g.read(pair, values);
  CHECK(values[0] == 1234 && values[1] == 99);
  gp.clear_log();
  g.switch_off(pair);
  CHECK(gp.wrote_exactly({{reg::kGpPerfCnt0Enable, 0}, {reg::kGpPerfCnt1Enable, 0}}));
  // Nothing selected: switch_off writes nothing.
  gp.clear_log();
  g.switch_off(CounterPair{});
  CHECK(gp.write_count() == 0 && gp.violations().empty());

  // PP: its own offsets (0x1080-0x10AC).
  RegisterModel pp("pp", 0x1100);
  for (const uint32_t r : {reg::kPpPerfCnt0Enable, reg::kPpPerfCnt0Src, reg::kPpPerfCnt0Value, reg::kPpPerfCnt1Enable, reg::kPpPerfCnt1Src, reg::kPpPerfCnt1Value})
    pp.define(r);
  pp.poke(reg::kPpPerfCnt1Value, 555);
  MaliUtgardProcessorCounters p(pp, CounterUnit::Pp);
  CounterPair pp_pair;
  pp_pair.event[1] = 0x18;
  p.program(pp_pair);
  CHECK(pp.wrote_exactly({{reg::kPpPerfCnt0Enable, 0}, {reg::kPpPerfCnt1Src, 0x18}, {reg::kPpPerfCnt1Enable, 1}}));
  p.read(pp_pair, values);
  CHECK(values[0] == 0 && values[1] == 555);
  pp.clear_log();
  p.switch_off(pp_pair);
  CHECK(pp.wrote_exactly({{reg::kPpPerfCnt1Enable, 0}}) && pp.violations().empty());
  // (no limit register is ever written: the limit-enable bit is unknown, 19)
  CHECK(pp.writes_to(reg::kPpPerfCnt0Limit).empty());

  // L2: SRC 0 is off; VAL = 0 restarts.
  RegisterModel l2("l2", 0x200);
  for (const uint32_t r : {reg::kL2PerfcntSrc0, reg::kL2PerfcntVal0, reg::kL2PerfcntSrc1, reg::kL2PerfcntVal1}) l2.define(r);
  MaliUtgardL2Counters c(l2);
  CounterPair l2_pair;
  l2_pair.event[0] = 0x01;
  c.program(l2_pair);
  CHECK(l2.wrote_exactly({{reg::kL2PerfcntSrc0, 0x01}, {reg::kL2PerfcntVal0, 0}, {reg::kL2PerfcntSrc1, 0}, {reg::kL2PerfcntVal1, 0}}));
  l2.poke(reg::kL2PerfcntVal0, 4321);
  l2.clear_log();
  c.take(l2_pair, values);
  CHECK(values[0] == 4321 && values[1] == 0);
  CHECK(l2.wrote_exactly({{reg::kL2PerfcntVal0, 0}}) && l2.read_count(reg::kL2PerfcntVal1) == 0 && l2.violations().empty());
}

// A space, a 64 KiB buffer, the job words over it (as MaliUtgardDeviceTest).
struct Frame {
  UniquePointer<MaliUtgardAddressSpace> space;
  MaliUtgardBuffer lists;
  bool make(MaliUtgardDevice& device) { return device.create_address_space(&space) && device.create_buffer(*space, 64 * 1024, &lists); }
  GpSubmit gp() const {
    GpSubmit s;
    s.space = space.get();
    s.job.vs_start = lists.va, s.job.vs_end = lists.va + 0x100;
    s.job.plbu_start = lists.va + 0x1000, s.job.plbu_end = lists.va + 0x1100;
    s.job.heap_start = lists.va + 0x8000, s.job.heap_end = lists.va + 0x10000;
    return s;
  }
  PpSubmit pp(uint32_t count) const {
    PpSubmit s;
    s.space = space.get();
    s.pp_count = count;
    for (uint32_t k = 0; k < count; ++k) {
      s.tile_lists[k] = lists.va + 0x2000 + 0x100 * k;
      s.stacks[k] = lists.va + 0x4000 + 0x400 * k;
    }
    return s;
  }
  void destroy(MaliUtgardDevice& device) {
    device.destroy_buffer(lists);
    CHECK(device.destroy_address_space(space));
  }
};

// --- The device: GP and Mali-400 PP jobs, the L2 counters.

void test_device_mali400() {
  Board board(Model::Mali400, 0x3, true);
  MaliUtgardDevice::Config config = board.config();
  config.autosuspend_us = 200'000;
  MaliUtgardDevice device;
  CounterSelection selection;
  CHECK(!device.set_counters(selection));   // not started
  CHECK(device.start(config) == MaliUtgardDevice::StartError::None);
  Frame frame;
  CHECK(frame.make(device));

  // Without a selection no counter register is written (and a job has no counts).
  board.gpu.clear_log();
  MaliUtgardJobHandle plain;
  CHECK(device.submit_gp(frame.gp(), &plain) == SubmitError::None);
  board.gp_done();
  CHECK(device.wait(plain, kSecond) == driver::FenceStatus::Done);
  CHECK(board.gpu.writes_in(reg::kGpPerfCnt0Enable, reg::kGpPerfCnt1Value - reg::kGpPerfCnt0Enable + 4).empty());
  JobCounterValues values;
  CHECK(!device.job_counters(plain, &values));

  // Unknown events are refused and change nothing.
  selection.gp.event[0] = 0x0D;
  CHECK(!device.set_counters(selection) && !device.counters().gp.any());
  // 18 item 11: vertices processed and active cycles on the GP, the polygon count on the PPs, clock counts on the L2 cache.
  selection.gp.event[0] = counters::kGpVerticesProcessed;
  selection.gp.event[1] = 0x01;
  selection.pp.event[0] = counters::kPpPolygonCount;
  selection.l2.event[0] = 0x01;
  selection.l2.event[1] = 0x14;
  board.gpu.clear_log();
  CHECK(device.set_counters(selection));
  // The L2 sources at once (the GPU is powered), with the counts restarted.
  CHECK(board.gpu.l2_counter(0, 0).source == 0x01 && board.gpu.l2_counter(0, 1).source == 0x14);
  CHECK(index_of(board.gpu.writes(), 0x1000 + reg::kL2PerfcntVal0, 0) >= 0);
  board.gpu.gp_event_counts[counters::kGpVerticesProcessed] = 3;
  board.gpu.gp_event_counts[0x01] = 1500;
  board.gpu.pp_event_counts[counters::kPpPolygonCount] = 7;

  board.gpu.clear_log();
  MaliUtgardJobHandle gp;
  CHECK(device.submit_gp(frame.gp(), &gp) == SubmitError::None);
  const std::vector<FakeMaliUtgardGpu::Write> w = board.gpu.writes();
  // 5.1: the event, then the enable, both before the start command.
  const int64_t src0 = index_of(w, reg::kGpPerfCnt0Src, counters::kGpVerticesProcessed);
  const int64_t en0 = index_of(w, reg::kGpPerfCnt0Enable, 1);
  const int64_t src1 = index_of(w, reg::kGpPerfCnt1Src, 0x01);
  const int64_t en1 = index_of(w, reg::kGpPerfCnt1Enable, 1);
  const int64_t start = index_of(w, reg::kGpCmd, reg::kGpCmdStartVs | reg::kGpCmdStartPlbu);
  CHECK(src0 >= 0 && src0 < en0 && src1 >= 0 && src1 < en1 && en0 < start && en1 < start);
  board.gp_done();
  CHECK(device.wait(gp, kSecond) == driver::FenceStatus::Done);
  CHECK(device.job_counters(gp, &values) && values.fence == gp.fence && values.value[0] == 3 && values.value[1] == 1500);
  CHECK(values.events.event[0] == counters::kGpVerticesProcessed && values.events.event[1] == 0x01);
  // Switched off after the job (one write each: no limit is enabled, GX525 548681).
  CHECK(board.gpu.gp_counter(0).enable == 0 && board.gpu.gp_counter(1).enable == 0);

  // A PP job on both PPs: each PP's own counters, the sum.
  MaliUtgardJobHandle pp;
  CHECK(device.submit_pp(frame.pp(2), &pp) == SubmitError::None);
  for (uint32_t i = 0; i < 2; ++i) CHECK(board.gpu.pp_counter(i, 0).enable == 1 && board.gpu.pp_counter(i, 0).source == counters::kPpPolygonCount);
  CHECK(board.gpu.pp_counter(0, 1).enable == 0);
  board.gpu.pp_complete(0);
  board.gpu.pp_complete(1);
  (void)board.interrupts.raise(Board::kPpLine);
  (void)board.interrupts.raise(Board::kPpLine + 1);
  CHECK(device.wait(pp, kSecond) == driver::FenceStatus::Done);
  CHECK(device.job_counters(pp, &values) && values.value[0] == 14 && values.value[1] == 0 && values.pp_mask == 0x3);
  CHECK(values.per_pp[0][0] == 7 && values.per_pp[1][0] == 7);
  CHECK(board.gpu.pp_counter(0, 0).enable == 0 && board.gpu.pp_counter(1, 0).enable == 0);
  // The other pipe's handle does not find it.
  CHECK(!device.job_counters(MaliUtgardJobHandle{Pipe::Gp, pp.fence + 100}, &values));

  // A failed GP job: its counts are read before the recovery, the counters off.
  MaliUtgardJobHandle bad;
  CHECK(device.submit_gp(frame.gp(), &bad) == SubmitError::None);
  board.gpu.gp_raise(reg::kGpIrqAxiBusError);
  (void)board.interrupts.raise(Board::kGpLine);
  CHECK(device.wait(bad, kSecond) == driver::FenceStatus::Failed);
  CHECK(device.job_counters(bad, &values) && values.value[0] == 0);   // (it never ended: the model added nothing)
  CHECK(board.gpu.gp_counter(0).enable == 0);

  // The L2 cache counts freely; the totals survive a power-down (the counters are read before the domains go off) and the sources come back with the
  // power.
  board.gpu.l2_tick(0, 40);
  L2CounterTotals totals = device.l2_counters();
  CHECK(totals.l2_mask == 0x1 && totals.value[0][0] == 40 && totals.value[0][1] == 40 && board.gpu.l2_counter(0, 0).value == 0);
  board.gpu.l2_tick(0, 2);
  board.time.advance(300'000);
  device.poll();
  CHECK(!device.powered());
  totals = device.l2_counters();
  CHECK(totals.value[0][0] == 42);
  MaliUtgardJobHandle again;
  CHECK(device.submit_gp(frame.gp(), &again) == SubmitError::None && device.powered());
  CHECK(board.gpu.l2_counter(0, 0).source == 0x01 && board.gpu.l2_counter(0, 1).source == 0x14);
  board.gp_done();
  CHECK(device.wait(again, kSecond) == driver::FenceStatus::Done);
  CHECK(device.job_counters(again, &values) && values.value[0] == 3);

  // Selecting nothing switches the L2 sources off at once.
  CHECK(device.set_counters(CounterSelection{}));
  CHECK(board.gpu.l2_counter(0, 0).source == 0 && board.gpu.l2_counter(0, 1).source == 0);
  CHECK(device.l2_counters().value[0][0] == 0);
  expect_clean(board, __LINE__);
  frame.destroy(device);
  device.stop();
  CHECK(board.resources.all_off());
}

// --- Mali-450: PP counters through each PP's own registers, the broadcast start; two L2 caches for four PPs.

void test_device_mali450() {
  Board board(Model::Mali450, 0x3, true, Board::Lines::Merged);
  MaliUtgardDevice device;
  CHECK(device.start(board.config()) == MaliUtgardDevice::StartError::None);
  Frame frame;
  CHECK(frame.make(device));
  CounterSelection selection;
  selection.pp.event[0] = 0x00;   // active clock cycles
  selection.pp.event[1] = 0x23;
  selection.l2.event[1] = 0x02;
  CHECK(device.set_counters(selection));
  board.gpu.pp_event_counts[0x00] = 100;
  board.gpu.pp_event_counts[0x23] = 5;
  board.gpu.clear_log();
  MaliUtgardJobHandle pp;
  CHECK(device.submit_pp(frame.pp(2), &pp) == SubmitError::None);
  for (uint32_t i = 0; i < 2; ++i) {
    const uint64_t base = pp_base(Model::Mali450, i);
    const std::vector<FakeMaliUtgardGpu::Write> own = board.gpu.writes_in(base, kPpWindow);
    CHECK(index_of(own, reg::kPpPerfCnt0Src, 0x00) >= 0 && index_of(own, reg::kPpPerfCnt0Src, 0x00) < index_of(own, reg::kPpPerfCnt0Enable, 1));
    CHECK(index_of(own, reg::kPpPerfCnt1Src, 0x23) < index_of(own, reg::kPpPerfCnt1Enable, 1));
  }
  // Nothing through the PP broadcast region for the counters.
  const std::vector<FakeMaliUtgardGpu::Write> broadcast = board.gpu.writes_in(kPpBroadcastBase, kPpWindow);
  CHECK(index_of(broadcast, reg::kPpPerfCnt0Enable, 1) < 0);
  board.gpu.pp_complete(0);
  board.gpu.pp_complete(1);
  (void)board.interrupts.raise(Board::kPpMergedLine);
  CHECK(device.wait(pp, kSecond) == driver::FenceStatus::Done);
  JobCounterValues values;
  CHECK(device.job_counters(pp, &values) && values.value[0] == 200 && values.value[1] == 10);
  // The L2 caches of the topology (cache 0 for the GP, cache 1 for PP0-PP3).
  const L2CounterTotals totals = device.l2_counters();
  CHECK(totals.l2_mask == 0x3);
  for (uint32_t left = totals.l2_mask; left != 0; left &= left - 1) CHECK(board.gpu.l2_counter(__builtin_ctz(left), 1).source == 0x02);
  expect_clean(board, __LINE__);
  frame.destroy(device);
  device.stop();
}

// --- More than kRememberedCounters jobs: the oldest are forgotten.

void test_remembered() {
  Board board(Model::Mali400, 0x1, true);
  MaliUtgardDevice device;
  CHECK(device.start(board.config()) == MaliUtgardDevice::StartError::None);
  Frame frame;
  CHECK(frame.make(device));
  CounterSelection selection;
  selection.gp.event[0] = 0x0A;
  CHECK(device.set_counters(selection));
  std::vector<MaliUtgardJobHandle> jobs;
  for (uint32_t k = 0; k < kRememberedCounters + 3; ++k) {
    board.gpu.gp_event_counts[0x0A] = k + 1;
    MaliUtgardJobHandle job;
    CHECK(device.submit_gp(frame.gp(), &job) == SubmitError::None);
    board.gp_done();
    CHECK(device.wait(job, kSecond) == driver::FenceStatus::Done);
    jobs.push_back(job);
  }
  JobCounterValues values;
  CHECK(!device.job_counters(jobs[0], &values) && !device.job_counters(jobs[2], &values));
  CHECK(device.job_counters(jobs[3], &values) && values.value[0] == 4);
  CHECK(device.job_counters(jobs.back(), &values) && values.value[0] == kRememberedCounters + 3);
  CHECK(!device.job_counters(MaliUtgardJobHandle{}, &values));
  expect_clean(board, __LINE__);
  frame.destroy(device);
  device.stop();
}

}  // namespace

int main() {
  test_event_tables();
  test_processor_registers();
  test_device_mali400();
  test_device_mali450();
  test_remembered();
  if (g_failed) {
    printf("MaliUtgardCountersTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliUtgardCountersTest: all passed\n");
  return 0;
}
