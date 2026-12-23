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

// Mali Utgard GP, PP, BCAST and DLBU against the device model (FakeMaliUtgardGpu): the soft and hard resets of 7.5, the job starts of 10.2 and 10.6,
// completion and error classification (14), heap growth (10.5), the merged Mali-450 line, and the timeouts.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeMaliUtgardGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardBroadcast.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGp.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPp.hpp"

using namespace hardware;
using namespace hardware::mali_utgard;
using drivertest::FakeDriverTime;
using drivertest::FakeMaliUtgardGpu;
using Write = FakeMaliUtgardGpu::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool same(const std::vector<Write>& got, const std::vector<Write>& want) {
  bool ok = got.size() == want.size();
  for (size_t i = 0; ok && i < got.size(); ++i) ok = got[i].offset == want[i].offset && got[i].value == want[i].value;
  if (!ok) {
    printf("  writes:");
    for (const Write& w : got) printf(" %llx=%x", static_cast<unsigned long long>(w.offset), w.value);
    printf("\n");
  }
  return ok;
}

GpJob job() {
  GpJob j;
  j.vs_start = 0x100000, j.vs_end = 0x100400;
  j.plbu_start = 0x200000, j.plbu_end = 0x200100;
  j.heap_start = 0x400000, j.heap_end = 0x500000;
  return j;
}

void test_gp_reset_and_job() {
  FakeMaliUtgardGpu gpu(Model::Mali400, 0x1, false);
  FakeDriverTime time;
  driver::RegisterWindow window(gpu, kGpBase, kGpWindow);
  MaliUtgardGp gp(window, time);
  CHECK(gp.version() == 0x0B070101);
  CHECK(!gp.armed() && gp.handle_interrupt() == GpEvent::NotMine);
  // 7.5 soft reset.
  CHECK(gp.soft_reset() == ProcessorStatus::Ok && gp.armed() && !gp.soft_reset_pending());
  CHECK(same(gpu.writes(), {{reg::kGpIntMask, 0}, {reg::kGpIntClear, reg::kGpIrqResetCompleted}, {reg::kGpCmd, reg::kGpCmdSoftReset},
                            {reg::kGpIntClear, reg::kGpIrqMaskAll}, {reg::kGpIntMask, reg::kGpIrqMaskUsed}}));
  CHECK(gpu.gp_raw() == 0 && gpu.gp_mask() == reg::kGpIrqMaskUsed);
  // 10.2: the six registers, UPDATE_PLBU_ALLOC, then both starts in one CMD write.
  gpu.clear_log();
  CHECK(gp.start(job()) == GpStartError::None);
  CHECK(same(gpu.writes(), {{0x00, 0x100000}, {0x04, 0x100400}, {0x08, 0x200000}, {0x0C, 0x200100}, {0x10, 0x400000}, {0x14, 0x500000},
                            {reg::kGpCmd, reg::kGpCmdUpdatePlbuAlloc}, {reg::kGpCmd, reg::kGpCmdStartVs | reg::kGpCmdStartPlbu}}));
  CHECK(gpu.gp_latched_heap_start() == 0x400000 && gpu.gp_latched_heap_end() == 0x500000 && gp.plbu_start_written() == 0x200000);
  // The VS list ends first: Partial; then the PLBU list: Done. Each interrupt is cleared.
  CHECK(gp.handle_interrupt() == GpEvent::NotMine);
  gpu.gp_complete(true, false);
  CHECK(gp.handle_interrupt() == GpEvent::Partial && gpu.gp_raw() == 0);
  gpu.gp_complete(false, true);
  CHECK(gp.handle_interrupt() == GpEvent::Done && gpu.gp_raw() == 0 && !gpu.gp_running());
  // The soft reset after a good job is started but waited for only before the next job.
  gp.start_soft_reset();
  CHECK(gp.soft_reset_pending() && !gp.armed());
  GpJob vs_only = job();
  vs_only.plbu_start = vs_only.plbu_end = 0x200000;
  gpu.clear_log();
  CHECK(gp.start(vs_only) == GpStartError::None);
  CHECK(gpu.gp_starts().back().command == reg::kGpCmdStartVs && gp.armed());
  CHECK(gpu.writes()[0].offset == reg::kGpIntClear);   // the end of the soft reset came first
  gpu.gp_complete(true, false);
  CHECK(gp.handle_interrupt() == GpEvent::Done);
  // Bad jobs write nothing.
  gpu.clear_log();
  GpJob bad = job();
  bad.vs_end = bad.vs_start - 4;
  CHECK(gp.start(bad) == GpStartError::BadJob);
  bad = job();
  bad.vs_end = bad.vs_start, bad.plbu_end = bad.plbu_start;
  CHECK(gp.start(bad) == GpStartError::BadJob);
  bad = job();
  CHECK(gp.start(bad, 0xFFFFFFFF) == GpStartError::BadJob);
  CHECK(gpu.writes().empty());
  CHECK(gpu.violations().empty());

  // An error: Failed, masked, the status kept for the report.
  CHECK(gp.start(job()) == GpStartError::None);
  gpu.gp_raise(reg::kGpIrqAxiBusError | reg::kGpIrqVsEndCmdLst);
  CHECK(gp.handle_interrupt() == GpEvent::Failed && gpu.gp_mask() == 0 && gp.failed_status() == (reg::kGpIrqAxiBusError | reg::kGpIrqVsEndCmdLst));
  // 7.5 hard reset: marker, mask, STOP_BUS, poll, RESET, scratch probes until it holds, then the restore.
  gpu.clear_log();
  CHECK(gp.hard_reset() == ProcessorStatus::Ok && gp.armed() && gpu.gp_hard_resets() == 1 && !gpu.gp_running());
  const std::vector<Write> w = gpu.writes();
  // The model ignores the first two probes (hard_reset_probes = 2), so the third one holds.
  CHECK(w.size() == 10);
  CHECK(same(std::vector<Write>(w.begin(), w.begin() + 4), {{reg::kGpPerfCnt0Limit, 0xC0FFE000}, {reg::kGpIntMask, 0}, {reg::kGpCmd, reg::kGpCmdStopBus}, {reg::kGpCmd, reg::kGpCmdReset}}));
  CHECK(w[4].value == 0xC01A0000 && w[5].value == 0xC01A0000 && w[6].value == 0xC01A0000);
  CHECK(same(std::vector<Write>(w.begin() + 7, w.end()), {{reg::kGpPerfCnt0Limit, 0}, {reg::kGpIntClear, reg::kGpIrqMaskAll}, {reg::kGpIntMask, reg::kGpIrqMaskUsed}}));
  CHECK(gpu.violations().empty());
}

void test_gp_heap_growth() {
  HeapGrowth g;
  CHECK(plan_heap_growth(8 * 4096, 8 * 4096, 64 * 4096, &g) && g.grow && g.backed_bytes == 16 * 4096);
  CHECK(plan_heap_growth(32 * 4096, 32 * 4096, 40 * 4096, &g) && g.grow && g.backed_bytes == 40 * 4096);   // capped at the buffer
  CHECK(!plan_heap_growth(40 * 4096, 40 * 4096, 40 * 4096, &g));                                          // fully backed: fails
  CHECK(plan_heap_growth(0, 0, 64 * 4096, &g) && g.backed_bytes == kHeapInitialBytes);
  CHECK(plan_heap_growth(4 * 4096, 8 * 4096, 64 * 4096, &g) && !g.grow && g.backed_bytes == 8 * 4096);    // range ended inside the backed part

  FakeMaliUtgardGpu gpu(Model::Mali400, 0x1, false);
  FakeDriverTime time;
  driver::RegisterWindow window(gpu, kGpBase, kGpWindow);
  MaliUtgardGp gp(window, time);
  CHECK(gp.soft_reset() == ProcessorStatus::Ok);
  GpJob j = job();
  CHECK(gp.start(j, kHeapInitialBytes) == GpStartError::None);
  CHECK(gpu.gp_latched_heap_end() == 0x400000 + kHeapInitialBytes && gp.heap_end() == 0x400000 + kHeapInitialBytes);
  gpu.gp_raise(reg::kGpIrqPlbuOutOfMem, 0x400000 + kHeapInitialBytes);
  CHECK(gp.handle_interrupt() == GpEvent::OutOfMemory && gpu.gp_mask() == 0 && gp.failed_status() == 0);
  CHECK(gp.heap_pointer() == 0x400000 + kHeapInitialBytes);
  CHECK(plan_heap_growth(gp.heap_end() - j.heap_start, kHeapInitialBytes, 0x100000, &g) && g.grow);
  gpu.clear_log();
  CHECK(gp.resume_heap(j.heap_start, g.backed_bytes));
  CHECK(same(gpu.writes(), {{reg::kGpIntMask, reg::kGpIrqMaskUsed}, {reg::kGpPlbuAllocStartAddr, 0x400000 + kHeapInitialBytes},
                            {reg::kGpPlbuAllocEndAddr, 0x400000 + 2 * kHeapInitialBytes}, {reg::kGpCmd, reg::kGpCmdUpdatePlbuAlloc}}));
  CHECK(gpu.gp_latched_heap_start() == 0x400000 + kHeapInitialBytes && gpu.gp_latched_heap_end() == 0x400000 + 2 * kHeapInitialBytes);
  CHECK(!gp.resume_heap(j.heap_start, g.backed_bytes));   // nothing new: refused
  CHECK(!gp.resume_heap(0xFFFFF000, 0x2000));
  // Out of memory together with another error is a failure.
  gpu.gp_raise(reg::kGpIrqPlbuOutOfMem | reg::kGpIrqSyncError);
  CHECK(gp.handle_interrupt() == GpEvent::Failed);
  CHECK(gpu.violations().empty());
}

void test_gp_timeouts() {
  for (int which = 0; which < 3; ++which) {
    FakeMaliUtgardGpu gpu(Model::Mali450, 0xF, false);
    FakeDriverTime time;
    driver::RegisterWindow window(gpu, kGpBase, kGpWindow);
    MaliUtgardGp gp(window, time);
    const uint64_t before = time.now_us();
    if (which == 0) {
      gpu.gp_soft_reset_stuck = true;
      CHECK(gp.soft_reset() == ProcessorStatus::SoftResetTimeout && !gp.armed() && gp.soft_reset_pending());
      CHECK(gp.start(job()) == GpStartError::ResetTimeout && gpu.gp_starts().empty());
      // The hard reset recovers it and clears the pending soft reset.
      CHECK(gp.hard_reset() == ProcessorStatus::Ok && !gp.soft_reset_pending() && gp.start(job()) == GpStartError::None);
    } else if (which == 1) {
      gpu.bus_stop_stuck = true;
      CHECK(gp.hard_reset() == ProcessorStatus::BusStopTimeout && !gp.armed() && gpu.gp_hard_resets() == 0 && gpu.gp_mask() == 0);
    } else {
      gpu.hard_reset_stuck = true;
      CHECK(gp.hard_reset() == ProcessorStatus::HardResetTimeout && !gp.armed() && gpu.gp_mask() == 0);
    }
    CHECK(time.now_us() - before >= 100 && time.now_us() - before < 1000);
  }
  CHECK(StringView(processor_status_name(ProcessorStatus::BusStopTimeout)).equals("bus stop timed out"));
}

PpFrame frame() {
  PpFrame f;
  for (uint32_t i = 0; i < kPpFrameWords; ++i) f.frame[i] = 0x1000 + i;
  for (uint32_t u = 0; u < kPpWbUnits; ++u)
    for (uint32_t i = 0; i < reg::kWbWords; ++i) f.wb[u][i] = (u + 1) << 16 | i;
  return f;
}

void test_pp() {
  FakeMaliUtgardGpu gpu(Model::Mali400, 0x3, false);
  FakeDriverTime time;
  driver::RegisterWindow window(gpu, pp_base(Model::Mali400, 1), kPpWindow);
  MaliUtgardPp pp(window, time);
  CHECK(pp.version() == 0xCD070101);
  // 7.5 PP soft reset: INT_MASK 0, INT_RAWSTAT = MASK_ALL, SOFT_RESET, poll, clear and unmask.
  CHECK(pp.soft_reset() == ProcessorStatus::Ok && pp.armed());
  CHECK(same(gpu.writes_in(pp_base(Model::Mali400, 1), kPpWindow), {{reg::kPpIntMask, 0}, {reg::kPpIntRawstat, reg::kPpIrqMaskAll}, {reg::kPpCtrl, reg::kPpCtrlSoftReset},
                                                                   {reg::kPpIntClear, reg::kPpIrqMaskAll}, {reg::kPpIntMask, reg::kPpIrqMaskUsed}}));
  CHECK(gpu.pp_raw(1) == 0 && gpu.pp_int_mask(1) == reg::kPpIrqMaskUsed && gpu.pp_soft_resets(0) == 0);
  // 10.6 Mali-400: frame with this PP's tile list and stack, 36 WB words, START_RENDERING.
  gpu.clear_log();
  CHECK(pp.start(frame(), 0x00800000, 0x00900000) == ProcessorStatus::Ok);
  CHECK(gpu.pp_starts().size() == 1 && gpu.pp_starts()[0].pp == 1);
  const FakeMaliUtgardGpu::PpStart s = gpu.pp_starts()[0];
  CHECK(s.frame[0] == 0x00800000 && s.frame[12] == 0x00900000 && s.frame[1] == 0x1001 && s.frame[22] == 0x1016);
  CHECK(s.wb[0] == (1u << 16) && s.wb[12 + 5] == (2u << 16 | 5) && s.wb[35] == (3u << 16 | 11));
  CHECK(gpu.writes().size() == 23 + 36 + 1 && gpu.writes().back().value == reg::kPpCtrlStartRendering);
  CHECK(pp.handle_interrupt() == PpEvent::NotMine);
  gpu.pp_complete(1);
  CHECK(pp.handle_interrupt() == PpEvent::Done && gpu.pp_raw(1) == 0);
  // Error: Failed, masked, STATUS and INT_STATUS kept.
  pp.start_soft_reset();
  CHECK(pp.start(frame(), 0x00800000, 0x00900000) == ProcessorStatus::Ok);
  gpu.pp_raise(1, reg::kPpIrqInvalidPlistCommand);
  CHECK(pp.handle_interrupt() == PpEvent::Failed && gpu.pp_int_mask(1) == 0 && pp.failed_status() == reg::kPpIrqInvalidPlistCommand);
  CHECK((pp.failed_pp_status() & reg::kPpStatusRenderingActive) != 0);
  // Hard reset with the same scratch pattern as the GP.
  gpu.clear_log();
  CHECK(pp.hard_reset() == ProcessorStatus::Ok && gpu.pp_hard_resets(1) == 1 && !gpu.pp_rendering(1) && pp.armed());
  const std::vector<Write> w = gpu.writes_in(pp_base(Model::Mali400, 1), kPpWindow);
  CHECK(w.size() == 10 && w[0].offset == reg::kPpPerfCnt0Limit && w[0].value == 0xC0FFE000 && w[2].value == reg::kPpCtrlStopBus && w[3].value == reg::kPpCtrlForceReset);
  CHECK(w.back().offset == reg::kPpIntMask && w.back().value == reg::kPpIrqMaskUsed);
  CHECK(gpu.pp_frame_word(1, 3) == 0x2 && gpu.pp_frame_word(1, 18) == 0x75);   // the reset values came back
  CHECK(gpu.violations().empty());

  // Timeouts.
  gpu.pp_soft_reset_stuck = true;
  CHECK(pp.soft_reset() == ProcessorStatus::SoftResetTimeout && !pp.armed());
  CHECK(pp.start(frame(), 1, 2) == ProcessorStatus::SoftResetTimeout);
  gpu.pp_soft_reset_stuck = false;
  gpu.bus_stop_stuck = true;
  CHECK(pp.hard_reset() == ProcessorStatus::BusStopTimeout);
  gpu.bus_stop_stuck = false;
  gpu.hard_reset_stuck = true;
  CHECK(pp.hard_reset() == ProcessorStatus::HardResetTimeout && !pp.armed());
  gpu.hard_reset_stuck = false;
  CHECK(pp.hard_reset() == ProcessorStatus::Ok);
  // A soft reset whose raw register still has another bit is not complete (7.5 step 4: exactly RESET_COMPLETED).
  pp.start_soft_reset();
  gpu.pp_raise(1, reg::kPpIrqEndOfTile);
  CHECK(pp.wait_soft_reset() == ProcessorStatus::SoftResetTimeout);
}

void test_broadcast() {
  // Mali-450 MP4: BCAST init, a job on PP0-PP3 through the broadcast region with the DLBU, the merged line.
  FakeMaliUtgardGpu gpu(Model::Mali450, 0xF, false);
  FakeDriverTime time;
  driver::RegisterWindow bcast_window(gpu, kBcastBase, kBcastWindow);
  driver::RegisterWindow dlbu_window(gpu, kDlbuBase, kDlbuWindow);
  driver::RegisterWindow pp_broadcast(gpu, kPpBroadcastBase, kPpWindow);
  MaliUtgardBroadcast bcast(bcast_window);
  MaliUtgardDlbu dlbu(dlbu_window);
  bcast.initialize(0xF);
  CHECK(gpu.bcast_mask() == 0x000F0000 && gpu.bcast_interrupts() == 0xF && bcast.broadcast_mask() == 0x000F0000);
  CHECK(!dlbu.initialize(0x40000800) && !dlbu.initialize(0) && !dlbu.initialize(uint64_t{1} << 32));
  CHECK(dlbu.initialize(0x40002000));
  CHECK(gpu.dlbu(0) == 0x40002001 && gpu.dlbu(1) == 0xFFF00000 && gpu.dlbu(2) == 0 && gpu.dlbu(6) == 0);

  std::vector<driver::RegisterWindow> windows;
  windows.reserve(4);
  std::vector<MaliUtgardPp> pps;
  pps.reserve(4);
  for (uint32_t i = 0; i < 4; ++i) {
    windows.emplace_back(gpu, pp_base(Model::Mali450, i), kPpWindow);
    pps.emplace_back(windows.back(), time);
  }
  // A broadcast soft reset of the selected PPs.
  bcast.select_pps(0xF);
  CHECK(gpu.bcast_mask() == 0x000F000F);
  MaliUtgardPp::issue_soft_reset(pp_broadcast);
  for (MaliUtgardPp& pp : pps) {
    pp.soft_reset_issued();
    CHECK(pp.wait_soft_reset() == ProcessorStatus::Ok);
  }
  for (uint32_t i = 0; i < 4; ++i) CHECK(gpu.pp_soft_resets(i) == 1);
  // The job: DLBU, the selection, the common frame through the broadcast region, each PP's stack, START_RENDERING once.
  DlbuJob dj;
  dj.plb_va = 0x00600000, dj.fb_dim = (15u << 16) | 19u, dj.conf = (1u << 28) | (1u << 16) | 1u;
  CHECK(!dlbu.configure(DlbuJob{0x00600010, 0, 0, 0}, 0xF));
  CHECK(dlbu.configure(dj, 0xF) && gpu.dlbu(6) == 0xF && gpu.dlbu(2) == 0x00600000 && gpu.dlbu(3) == dj.fb_dim && gpu.dlbu(4) == dj.conf);
  bcast.select_pps(0x5);
  CHECK(gpu.bcast_mask() == 0x000F0005);
  PpFrame f = frame();
  f.frame[kPpFrameWordTileList] = MaliUtgardDlbu::kPageVa;
  MaliUtgardPp::write_frame(pp_broadcast, f);
  pps[0].write_own_words(0, 0x00A00000);
  pps[2].write_own_words(0, 0x00A10000);
  pps[0].job_started();
  pps[2].job_started();
  MaliUtgardPp::start_rendering(pp_broadcast);
  CHECK(gpu.pp_starts().size() == 2 && gpu.pp_starts()[0].pp == 0 && gpu.pp_starts()[1].pp == 2);
  CHECK(gpu.pp_starts()[0].frame[0] == 0xFFF00000 && gpu.pp_starts()[0].frame[12] == 0x00A00000 && gpu.pp_starts()[1].frame[12] == 0x00A10000);
  CHECK(!gpu.pp_rendering(1) && gpu.pp_frame_word(1, 1) == 0);   // PP1 was not selected
  // The merged line: PP0 done, PP2 still rendering; then PP2 fails.
  gpu.pp_complete(0);
  CHECK(pps[0].poll_merged() == PpEvent::Done && pps[2].poll_merged() == PpEvent::Running && pps[1].poll_merged() == PpEvent::Done);
  CHECK(pps[0].poll_merged() == PpEvent::Done);   // idle and nothing raised
  gpu.pp_raise(2, reg::kPpIrqBusError);
  CHECK(pps[2].poll_merged() == PpEvent::Failed && pps[2].failed_status() == reg::kPpIrqBusError && gpu.pp_int_mask(2) == 0);
  // Recovery step 2 and 4.
  bcast.disable();
  CHECK(gpu.bcast_mask() == 0 && gpu.bcast_interrupts() == 0);
  bcast.initialize(0xF);
  dlbu.unused();
  CHECK(gpu.dlbu(6) == 0 && gpu.bcast_mask() == 0x000F0000);
  CHECK(gpu.violations().empty());
}

}  // namespace

int main() {
  test_gp_reset_and_job();
  test_gp_heap_growth();
  test_gp_timeouts();
  test_pp();
  test_broadcast();
  if (g_failed) {
    printf("MaliUtgardProcessorTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliUtgardProcessorTest: all passed\n");
  return 0;
}
