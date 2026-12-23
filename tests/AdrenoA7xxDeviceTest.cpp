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

// The Adreno A7xx device as a whole on the board model (tests/FakeAdrenoA7xxBoard.hpp), without threads (tests/KernelStubs.cpp: the
// deferred work is pumped from poll() and wait()): start with the interrupt lines and without them, submission and retirement through the
// GPU interrupt, ring preemption, HANG_DETECT and CP errors with the hung submission failed and the rest replayed, the software hang check,
// suspend (15.7 with step 10) and resume, a ring that does not drain, a device lost after a failed recovery, the parameters, and start()
// failing at every step (no context bank, no SQE, no cmd-db, a GMU that does not boot, memory running out at every allocation) with
// nothing left powered, attached or allocated.
#include <stdint.h>
#include <stdio.h>
#include <optional>
#include <vector>
#include "FakeAdrenoA7xxBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxDevice.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::FakeAdrenoA7xxBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA740 = 0x43050a01, kA750 = 0x43051401, kA702 = 0x07000200;
constexpr uint64_t kTtbr = 0x0000'0000'8000'0000ull;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

const adreno_cs::SubmitCmd kCmds[] = {{0x1'0000'0000ull, 64, adreno_cs::CmdType::Buffer}};

DeviceSubmit job(uint32_t ring, uint32_t context = 1) {
  DeviceSubmit s;
  s.ring = ring;
  s.cmds = ArrayView<const adreno_cs::SubmitCmd>(kCmds, 1);
  s.ttbr0 = kTtbr;
  s.asid = 1;
  s.context_seqno = context;
  return s;
}

void test_start_and_submit(bool lines) {
  FakeAdrenoA7xxBoard b(kA740);
  b.lines.refuse_attach = !lines;
  std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
  AdrenoA7xxDevice& d = *device;
  CHECK(b.bring_up(d) == DeviceError::None);
  if (!d.report().ok()) printf("  start: %s (cp step %u)\n", device_error_name(d.report().error), d.report().cp.step);
  CHECK(d.powered() && d.rings() == 4 && !d.threaded());
  CHECK(d.lines_attached() == lines);
  CHECK(b.lines.total_attached() == (lines ? 3u : 0u));
  CHECK(b.gmu.firmware.boots_seen == 1);
  // The CP ran CP_ME_INIT (10.2) and the preemption start on ring 0.
  const std::vector<uint32_t> init = b.shape(d.kernel_buffers().ring(0).gpu_address(), 0, d.kernel_buffers().ring(0).committed());
  bool me_init = false;
  for (uint32_t op : init) me_init |= op == adreno_cs::op::kCpMeInit;
  CHECK(me_init);
  // The interrupt mask of 14.1.
  CHECK(b.gmu.gpu.peek(W(reg::gpu::kRbbmInt0Mask)) == kA7xxInterruptMask);

  // Two submits on ring 0: the CP runs them at once and raises CP_CACHE_FLUSH_TS; wait() retires them.
  const uint32_t before = d.kernel_buffers().ring(0).committed();
  uint64_t f1 = 0, f2 = 0;
  CHECK(d.submit(job(0), &f1) == SubmitStatus::Ok && f1 == 1);
  CHECK(d.submit(job(0), &f2) == SubmitStatus::Ok && f2 == 2);
  CHECK(d.wait(0, f2, 1'000'000) == driver::FenceStatus::Done);
  CHECK(d.wait(0, f1, 0) == driver::FenceStatus::Done);
  CHECK(d.inflight(0) == 0);
  CHECK(b.fence_values.size() >= 4);   // BV and BR fence of each submit (10.3 steps 13 and 15)
  // The ring holds the sequence of 10.3 with the IB of the command.
  const std::vector<uint32_t> ops = b.shape(d.kernel_buffers().ring(0).gpu_address(), before, d.kernel_buffers().ring(0).committed());
  uint32_t ibs = 0;
  for (uint32_t op : ops) ibs += op == adreno_cs::op::kCpIndirectBuffer;
  CHECK(ibs == 2);
  // Bad requests.
  uint64_t f = 0;
  CHECK(d.submit(job(4), &f) == SubmitStatus::BadRequest);
  DeviceSubmit empty = job(0);
  empty.cmds = {};
  CHECK(d.submit(empty, &f) == SubmitStatus::BadRequest);
  CHECK(d.wait(0, 99, 0) == driver::FenceStatus::Failed);   // never created
  CHECK(d.wait(9, 1, 0) == driver::FenceStatus::Failed);
  // A shared line raised with nothing pending is not the GPU's.
  if (lines) {
    CHECK(!b.lines.raise(FakeAdrenoA7xxBoard::kGpuIrq));
    CHECK(b.lines.unhandled(FakeAdrenoA7xxBoard::kGpuIrq) == 1);
  }
  d.stop();
  CHECK(!d.powered() && b.lines.total_attached() == 0);
  CHECK(b.gmu.resources.all_off());
  device.reset();
  CHECK(b.arena.live_device_allocations() == 0);
  CHECK(b.clean());
}

void test_preemption() {
  FakeAdrenoA7xxBoard b(kA740);
  std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
  AdrenoA7xxDevice& d = *device;
  CHECK(b.bring_up(d) == DeviceError::None);
  // A submit on ring 2 while ring 0 is current: no doorbell, the trigger switches to ring 2 (10.6), CP_SW completes it, then the WPTR write
  // of ring 2 lets the CP run it.
  const uint32_t doorbells = b.wptr_writes;
  uint64_t f = 0;
  CHECK(d.submit(job(2), &f) == SubmitStatus::Ok);
  CHECK(b.switches == 1 && b.current_ring == 2);
  CHECK(b.gmu.gpu.writes_to(W(reg::gpu::kCpContextSwitchCntl)).back() == kContextSwitchTrigger);
  CHECK(d.wait(2, f, 1'000'000) == driver::FenceStatus::Done);
  CHECK(d.submitter().current_ring() == 2 && d.submitter().preempt_state() == PreemptState::Idle);
  CHECK(b.wptr_writes == doorbells + 1);
  // Back to ring 0 for a higher-priority submit.
  CHECK(d.submit(job(0), &f) == SubmitStatus::Ok);
  CHECK(d.wait(0, f, 1'000'000) == driver::FenceStatus::Done);
  CHECK(b.switches == 2 && b.current_ring == 0);

  // A switch that never completes: the 10-second watchdog recovers the GPU (15.9) and the submit on ring 1 is replayed... the blamed one is
  // the oldest on the ring the CP was running (none is in flight on ring 0, so nothing is blamed) and ring 1's submit runs after the reset.
  b.preempt_hangs = true;
  CHECK(d.submit(job(1), &f) == SubmitStatus::Ok);
  CHECK(d.submitter().preempt_state() == PreemptState::Triggered);
  b.preempt_hangs = false;
  b.gmu.time.advance(kPreemptWatchdogUs);
  CHECK(d.wait(1, f, 1'000'000) == driver::FenceStatus::Done);
  CHECK(d.last_recovery().cause == RecoveryCause::Preemption && d.faults() == 1);
  CHECK(!d.last_recovery().blamed && d.last_recovery().replayed == 1);
  CHECK(b.gmu.firmware.boots_seen == 2);
  d.stop();
  device.reset();
  CHECK(b.arena.live_device_allocations() == 0 && b.gmu.resources.all_off());
}

void test_hang_interrupt() {
  FakeAdrenoA7xxBoard b(kA740);
  std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
  AdrenoA7xxDevice& d = *device;
  CHECK(b.bring_up(d) == DeviceError::None);
  // Two submits on ring 0 that never finish, then HANG_DETECT: the oldest is failed, the second replayed and (the CP well again) done.
  b.drop_fences = true;
  uint64_t f1 = 0, f2 = 0;
  CHECK(d.submit(job(0), &f1) == SubmitStatus::Ok);
  CHECK(d.submit(job(0, 2), &f2) == SubmitStatus::Ok);
  CHECK(d.wait(0, f1, 1000) == driver::FenceStatus::TimedOut);
  b.drop_fences = false;
  b.raise_gpu(kIrqHangDetect);
  CHECK(d.wait(0, f1, 1'000'000) == driver::FenceStatus::Failed);
  CHECK(d.wait(0, f2, 1'000'000) == driver::FenceStatus::Done);
  const DeviceRecovery& r = d.last_recovery();
  CHECK(r.cause == RecoveryCause::HangInterrupt && r.blamed && r.blamed_ring == 0 && r.blamed_seqno == 1 && r.replayed == 1);
  CHECK(r.power == DeviceError::None && d.powered());
  // 14.1: the handler masked everything; the new init wrote the mask again.
  CHECK(b.gmu.gpu.writes_to(W(reg::gpu::kRbbmInt0Mask)).size() >= 3);
  CHECK(b.gmu.gpu.peek(W(reg::gpu::kRbbmInt0Mask)) == kA7xxInterruptMask);
  // 15.9 step 1: the SQE was halted.
  bool halted = false;
  for (uint64_t v : b.gmu.gpu.writes_to(W(reg::gpu::kCpSqeCntl))) halted |= v == 3;
  CHECK(halted);
  uint64_t faults = 0;
  CHECK(d.query_param(Param::Faults, &faults) == ParamStatus::Ok && faults == 1);

  // HANG_DETECT while the SMMU stalls on a fault is left to the SMMU fault handler.
  b.gmu.gpu.poke(W(reg::gpu::kRbbmStatus3), 1u << 24);
  b.raise_gpu(kIrqHangDetect);
  d.poll();
  CHECK(d.faults() == 1);
  b.gmu.gpu.poke(W(reg::gpu::kRbbmStatus3), 0);

  // A CP hardware error (14.2): the opcode error decoded, and a recovery.
  b.gmu.gpu.poke(W(reg::gpu::kCpInterruptStatus), kCpErrOpcode);
  b.gmu.gpu.poke(W(reg::gpu::kCpSqeStatData), 0x1234);
  b.raise_gpu(kIrqCpHwError);
  d.poll();
  CHECK(d.faults() == 2 && d.last_recovery().cause == RecoveryCause::CpError);
  CHECK(d.last_cp_error().opcode && d.last_cp_error().opcode_value == 0x1234);
  // Bus errors are only counted; a FASTBLEND fuse violation is not fatal, a RAYTRACING one recovers.
  b.raise_gpu(kIrqUcheOobAccess);
  b.gmu.gpu.poke(W(reg::gpu::kRbbmSwFuseIntStatus), kFuseFastBlend);
  b.raise_gpu(kIrqSwFuseViolation);
  d.poll();
  CHECK(d.bus_errors() == 1 && d.fuse_violations() == 1 && d.faults() == 2);
  b.gmu.gpu.poke(W(reg::gpu::kRbbmSwFuseIntStatus), kFuseRaytracing);
  b.raise_gpu(kIrqSwFuseViolation);
  d.poll();
  CHECK(d.faults() == 3 && d.last_recovery().cause == RecoveryCause::FuseViolation);
  d.stop();
  device.reset();
  CHECK(b.arena.live_device_allocations() == 0 && b.gmu.resources.all_off());
}

void test_software_hang_check() {
  FakeAdrenoA7xxBoard b(kA740);
  b.lines.refuse_attach = true;   // polled
  std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
  AdrenoA7xxDevice& d = *device;
  CHECK(b.bring_up(d) == DeviceError::None);
  b.drop_fences = true;
  uint64_t f = 0;
  CHECK(d.submit(job(0), &f) == SubmitStatus::Ok);
  // The CP position does not move: after one period the check finds the same sample and recovers.
  CHECK(d.wait(0, f, 2 * kHangCheckUs + 10'000) == driver::FenceStatus::Failed);
  CHECK(d.last_recovery().cause == RecoveryCause::SoftwareHang && d.last_recovery().blamed);
  // A CP that is moving is not hung.
  b.drop_fences = false;
  CHECK(d.submit(job(0), &f) == SubmitStatus::Ok);
  CHECK(d.wait(0, f, 1'000'000) == driver::FenceStatus::Done);
  CHECK(d.faults() == 1);
  d.stop();

  // Skipped with IFPC (the A750).
  FakeAdrenoA7xxBoard c(kA750);
  c.lines.refuse_attach = true;
  std::optional<AdrenoA7xxDevice> device_e(std::in_place, c.config);
  AdrenoA7xxDevice& e = *device_e;
  CHECK(c.bring_up(e) == DeviceError::None);
  if (!e.report().ok()) printf("  a750: %s\n", device_error_name(e.report().error));
  c.drop_fences = true;
  CHECK(e.submit(job(0), &f) == SubmitStatus::Ok);
  CHECK(e.wait(0, f, 3 * kHangCheckUs) == driver::FenceStatus::TimedOut);
  CHECK(e.faults() == 0);
  e.stop();
  device_e.reset();
  CHECK(c.arena.live_device_allocations() == 0);
}

void test_suspend_resume() {
  FakeAdrenoA7xxBoard b(kA740);
  std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
  AdrenoA7xxDevice& d = *device;
  CHECK(b.bring_up(d) == DeviceError::None);
  uint64_t f = 0;
  CHECK(d.submit(job(0), &f) == SubmitStatus::Ok);
  CHECK(d.suspend());
  CHECK(!d.powered() && b.gmu.resources.all_off() && b.gmu.firmware.slumbers == 1);
  // 15.7 step 10: the shadows zeroed and the records reset.
  for (uint32_t r = 0; r < d.rings(); ++r) {
    CHECK(d.kernel_buffers().shadow_rptr(r) == 0);
    CHECK(b.read32(d.kernel_buffers().record_address(r)) == 0xae399d6e);
    CHECK(b.read64(d.kernel_buffers().record_address(r) + 0x28) == d.kernel_buffers().ring(r).gpu_address());
  }
  CHECK(d.wait(0, f, 0) == driver::FenceStatus::Done);   // drained before the power-down
  CHECK(d.submit(job(0), &f) == SubmitStatus::NotStarted);
  uint64_t suspends = 0, ts = 0;
  CHECK(d.query_param(Param::Suspends, &suspends) == ParamStatus::Ok && suspends == 1);
  CHECK(d.query_param(Param::Timestamp, &ts) == ParamStatus::Unavailable);
  CHECK(d.suspend());   // already down
  CHECK(d.resume() && d.powered() && b.gmu.firmware.boots_seen == 2);
  CHECK(d.submit(job(0), &f) == SubmitStatus::Ok);
  CHECK(d.wait(0, f, 1'000'000) == driver::FenceStatus::Done);
  CHECK(d.resume());

  // A ring that does not drain: the suspend is refused and the GPU recovered.
  b.drop_fences = true;
  CHECK(d.submit(job(0), &f) == SubmitStatus::Ok);
  CHECK(!d.suspend());
  CHECK(d.last_recovery().cause == RecoveryCause::DrainTimeout && d.powered());
  CHECK(d.wait(0, f, 0) == driver::FenceStatus::Failed);
  b.drop_fences = false;

  // A GMU that does not boot again after a recovery: the device is lost, every fence in flight fails, nothing is left on.
  b.drop_fences = true;
  uint64_t g1 = 0, g2 = 0;
  CHECK(d.submit(job(0), &g1) == SubmitStatus::Ok && d.submit(job(1), &g2) == SubmitStatus::Ok);
  b.gmu.firmware.boots = false;
  const DeviceRecovery r = d.recover(RecoveryCause::Explicit);
  CHECK(r.power == DeviceError::PowerUp && d.lost());
  CHECK(d.wait(0, g1, 0) == driver::FenceStatus::Failed && d.wait(1, g2, 0) == driver::FenceStatus::Failed);
  CHECK(d.submit(job(0), &f) == SubmitStatus::NotStarted);
  CHECK(!d.resume());
  CHECK(b.gmu.resources.all_off());
  d.stop();
  device.reset();
  CHECK(b.arena.live_device_allocations() == 0 && b.lines.total_attached() == 0);
}

void test_a702() {
  FakeAdrenoA7xxBoard b(kA702);
  std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
  AdrenoA7xxDevice& d = *device;
  CHECK(b.bring_up(d) == DeviceError::None);
  if (!d.report().ok()) printf("  a702: %s\n", device_error_name(d.report().error));
  CHECK(d.rings() == 1 && b.lines.total_attached() == 1);
  CHECK(b.gmu.gpu.peek(W(reg::gpu::kRbbmInt0Mask)) == kA6xxInterruptMask);
  uint64_t f = 0;
  CHECK(d.submit(job(0), &f) == SubmitStatus::Ok);
  CHECK(d.wait(0, f, 1'000'000) == driver::FenceStatus::Done);
  CHECK(d.suspend() && b.gmu.resources.all_off());
  CHECK(d.resume());
  CHECK(d.submit(job(0), &f) == SubmitStatus::Ok && d.wait(0, f, 1'000'000) == driver::FenceStatus::Done);
  d.stop();
  device.reset();
  CHECK(b.arena.live_device_allocations() == 0);
}

void test_start_failures() {
  {
    // No context bank (the system SMMU driver is missing, R1): refused before anything is touched.
    FakeAdrenoA7xxBoard b(kA740);
    b.config.gpu_bank = nullptr;
    std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
    AdrenoA7xxDevice& d = *device;
    CHECK(d.start() == DeviceError::NoContextBank);
    CHECK(b.gmu.gpu.writes().empty() && b.gmu.resources.all_off() && b.lines.total_attached() == 0);
    CHECK(b.arena.live_device_allocations() == 0);
  }
  {
    FakeAdrenoA7xxBoard b(kA740);
    b.config.gmu_bank = nullptr;
    std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
    AdrenoA7xxDevice& d = *device;
    CHECK(d.start() == DeviceError::NoContextBank);
  }
  {
    FakeAdrenoA7xxBoard b(kA740);
    b.gmu.remove_sqe();
    std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
    AdrenoA7xxDevice& d = *device;
    CHECK(d.start() == DeviceError::NoSqe);
    device.reset();
    CHECK(b.arena.live_device_allocations() == 0);
  }
  {
    FakeAdrenoA7xxBoard b(kA740);
    b.gmu.sqe.resize(6);
    b.gmu.images[1].bytes = ConstByteView(b.gmu.sqe.data(), b.gmu.sqe.size());
    std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
    AdrenoA7xxDevice& d = *device;
    CHECK(d.start() == DeviceError::BadSqe);
    device.reset();
    CHECK(b.arena.live_device_allocations() == 0);
  }
  {
    // No RPMh command database (R3): the GMU probe fails.
    FakeAdrenoA7xxBoard b(kA740);
    b.config.command_db = nullptr;
    std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
    AdrenoA7xxDevice& d = *device;
    CHECK(d.start() == DeviceError::GmuProbe && d.report().gmu_probe.error == GmuProbeError::NoCommandDb);
    device.reset();
    CHECK(b.arena.live_device_allocations() == 0 && b.gmu.resources.all_off());
  }
  {
    // The GMU does not boot: start() undoes everything.
    FakeAdrenoA7xxBoard b(kA740);
    b.gmu.firmware.boots = false;
    std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
    AdrenoA7xxDevice& d = *device;
    CHECK(b.bring_up(d) == DeviceError::PowerUp);
    CHECK(!d.prepared() && !d.powered());
    CHECK(b.gmu.resources.all_off() && b.lines.total_attached() == 0);
    // And a second try with a GMU that boots works.
    b.gmu.firmware.boots = true;
    CHECK(b.bring_up(d) == DeviceError::None);
    d.stop();
  }
  {
    // The CP never drains CP_ME_INIT: CpStart, the GPU powered down with the GX halt.
    FakeAdrenoA7xxBoard b(kA740);
    b.cp_stalled = true;
    std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
    AdrenoA7xxDevice& d = *device;
    CHECK(b.bring_up(d) == DeviceError::CpStart && d.report().cp.step != 0);
    device.reset();
    CHECK(b.gmu.resources.all_off() && b.arena.live_device_allocations() == 0 && b.lines.total_attached() == 0);
  }
  // Memory running out at every allocation of prepare(): nothing left behind each time, until it succeeds.
  for (uint32_t at = 0;; ++at) {
    FakeAdrenoA7xxBoard b(kA740);
    const uint64_t heap = b.arena.live_heap_allocations();
    b.arena.fail_after(at);
    bool done = false;
    {
      std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
      AdrenoA7xxDevice& d = *device;
      const DeviceError e = b.bring_up(d);
      if (e == DeviceError::None) {
        done = true;
        d.stop();
      } else {
        CHECK(!d.prepared() && b.lines.total_attached() == 0);
        device.reset();
        CHECK(b.arena.live_device_allocations() == 0);
        CHECK(b.gmu.resources.all_off());
      }
    }
    CHECK(b.arena.live_heap_allocations() == heap);
    if (done || at > 400) {
      CHECK(done && at > 20);   // prepare() and the power-up allocate far more than that
      printf("  start() succeeded at allocation %u\n", at);
      break;
    }
  }
}

void test_params() {
  FakeAdrenoA7xxBoard b(kA740);
  std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
  AdrenoA7xxDevice& d = *device;
  uint64_t v = 0;
  CHECK(d.query_param(Param::GpuId, &v) == ParamStatus::NotReady);
  CHECK(b.bring_up(d) == DeviceError::None);
  CHECK(d.query_param(Param::MaxFreq, &v) == ParamStatus::Ok && v == 680'000'000);
  CHECK(d.query_param(Param::Priorities, &v) == ParamStatus::Ok && v == 4 * kSchedulerPrioritiesPerRing);
  CHECK(d.query_param(Param::VaStart, &v) == ParamStatus::Ok && v == 0x100000000ull);
  UniquePointer<adreno_cs::AdrenoCsAddressSpace> space;
  CHECK(d.create_process_space(false, &space) == MemoryStatus::Ok && space);
  d.stop();
}

}  // namespace

void test_perf_counters() {
  using namespace hardware::adreno_a7xx::reg::gpu;
  using W = drivertest::RegisterModel::Write;
  constexpr uint32_t kCp = 0, kPc = 2, kBvSp = 22;
  FakeAdrenoA7xxBoard b(kA740);
  std::optional<AdrenoA7xxDevice> device(std::in_place, b.config);
  AdrenoA7xxDevice& d = *device;
  CHECK(d.select_perf_counter(kPc, 1, 5) == PerfStatus::NotPowered);   // not started
  CHECK(b.bring_up(d) == DeviceError::None);
  CHECK(tables::kPerfGroupCount == 28 && StringView(tables::kPerfGroups[kPc].name).equals("PC") &&
        StringView(tables::kPerfGroups[kBvSp].name).equals("BV_SP"));
  CHECK(d.select_perf_counter(kCp, 0, 1) == PerfStatus::Reserved);
  CHECK(d.select_perf_counter(tables::kPerfGroupCount, 0, 1) == PerfStatus::BadGroup);
  CHECK(d.select_perf_counter(kCp, 14, 1) == PerfStatus::BadCounter);
  CHECK(d.release_perf_counter(kPc, 1) == PerfStatus::NotSelected);
  adreno_gmu::AdrenoGmuPowerUpList& list = d.kernel_buffers().power_up_list();
  const uint32_t dynamic = list.dynamic_count();

  // The first selection: RBBM_PERFCTR_CNTL on (through the list), then the select written with the BR aperture.
  uint64_t from = b.gmu.gpu.write_count();
  CHECK(d.select_perf_counter(kPc, 1, 5) == PerfStatus::Ok);
  const uint32_t br = aperture_value(Pipe::Br), bv = aperture_value(Pipe::Bv);
  CHECK(b.gmu.gpu.wrote_exactly({W{0x500 * 4, 1}, W{kCpApertureCntlHost * 4, br}, W{0x9e43 * 4, 5}, W{kCpApertureCntlHost * 4, 0}}, from));
  CHECK(list.perfcounters() == 1 && list.dynamic_count() == dynamic + 2 && d.perf_selections() == 1);
  // The triple in the list: aperture, select, countable (then RBBM_PERFCTR_CNTL = 1 behind it).
  bool listed = false;
  for (uint32_t i = 4; i + 2 < 2048; ++i) listed |= list.word(i) == br && list.word(i + 1) == 0x9e43 && list.word(i + 2) == 5;
  CHECK(listed);
  // Again with another countable: replaced, not added.
  CHECK(d.select_perf_counter(kPc, 1, 7) == PerfStatus::Ok);
  CHECK(list.perfcounters() == 1 && d.perf_selections() == 1 && b.gmu.gpu.peek(0x9e43 * 4) == 7);
  // A BV group and a global one.
  from = b.gmu.gpu.write_count();
  CHECK(d.select_perf_counter(kBvSp, 3, 9) == PerfStatus::Ok);
  CHECK(b.gmu.gpu.wrote_exactly({W{kCpApertureCntlHost * 4, bv}, W{0x0ae83 * 4, 9}, W{kCpApertureCntlHost * 4, 0}}, from));
  from = b.gmu.gpu.write_count();
  CHECK(d.select_perf_counter(1, 2, 3) == PerfStatus::Ok);   // RBBM counter 2
  CHECK(b.gmu.gpu.wrote_exactly({W{0x00509 * 4, 3}}, from));
  CHECK(list.perfcounters() == 3 && d.perf_selections() == 3);

  // Reading: high, low, high. The reserved CP counter can be read.
  b.gmu.gpu.poke(0x326 * 4, 0x89abcdef);
  b.gmu.gpu.poke(0x327 * 4, 0x01234567);
  uint64_t value = 0;
  CHECK(d.read_perf_counter(kPc, 1, &value) == PerfStatus::Ok && value == 0x0123456789abcdefull);
  b.gmu.gpu.poke(0x300 * 4, 42);
  CHECK(d.read_perf_counter(kCp, 0, &value) == PerfStatus::Ok && value == 42);
  CHECK(d.read_perf_counter(kCp, 99, &value) == PerfStatus::BadCounter);

  // Slumber: the selects are lost and programmed again at the power-up, RBBM_PERFCTR_CNTL too.
  CHECK(d.suspend());
  CHECK(d.select_perf_counter(kPc, 2, 1) == PerfStatus::NotPowered);
  CHECK(d.read_perf_counter(kPc, 1, &value) == PerfStatus::NotPowered);
  b.gmu.gpu.poke(0x9e43 * 4, 0);
  b.gmu.gpu.poke(0x0ae83 * 4, 0);
  b.gmu.gpu.poke(0x500 * 4, 0);
  CHECK(d.resume());
  CHECK(b.gmu.gpu.peek(0x9e43 * 4) == 7 && b.gmu.gpu.peek(0x0ae83 * 4) == 9 && b.gmu.gpu.peek(0x00509 * 4) == 3);
  CHECK(b.gmu.gpu.peek(0x500 * 4) == 1);
  CHECK(list.perfcounters() == 3 && d.perf_selections() == 3 && d.perf_restore_failures() == 0);
  // After a recovery too.
  b.gmu.gpu.poke(0x9e43 * 4, 0);
  CHECK(d.recover(RecoveryCause::Explicit).power == DeviceError::None);
  CHECK(b.gmu.gpu.peek(0x9e43 * 4) == 7 && list.perfcounters() == 3);

  // Release: the list keeps the order; with the last one RBBM_PERFCTR_CNTL goes off.
  CHECK(d.release_perf_counter(kPc, 1) == PerfStatus::Ok);
  CHECK(d.release_perf_counter(kPc, 1) == PerfStatus::NotSelected);
  CHECK(d.release_perf_counter(kBvSp, 3) == PerfStatus::Ok);
  CHECK(list.perfcounters() == 1 && b.gmu.gpu.peek(0x500 * 4) == 1);
  CHECK(d.release_perf_counter(1, 2) == PerfStatus::Ok);
  CHECK(list.perfcounters() == 0 && list.dynamic_count() == dynamic && b.gmu.gpu.peek(0x500 * 4) == 0 && d.perf_selections() == 0);

  // Every counter of every group but the reserved one can be selected until the device's table is full.
  uint32_t selected = 0;
  PerfStatus last = PerfStatus::Ok;
  for (uint32_t g = 0; g < tables::kPerfGroupCount && last == PerfStatus::Ok; ++g)
    for (uint32_t c = 0; c < tables::kPerfGroups[g].counters && last == PerfStatus::Ok; ++c) {
      const PerfStatus s = d.select_perf_counter(g, c, 1);
      if (s == PerfStatus::Reserved) continue;
      last = s;
      selected += s == PerfStatus::Ok;
    }
  CHECK(last == PerfStatus::Full && selected == d.perf_selections() && selected > 16);
  printf("  %u counters selected before %s\n", selected, perf_status_name(last));
  CHECK(b.clean());
  d.stop();
  CHECK(d.perf_selections() == 0);

  // The A702: its A6xx counter block is not in the table.
  FakeAdrenoA7xxBoard s(kA702);
  std::optional<AdrenoA7xxDevice> small(std::in_place, s.config);
  CHECK(s.bring_up(*small) == DeviceError::None);
  CHECK(small->select_perf_counter(kPc, 1, 5) == PerfStatus::Unsupported);
  CHECK(small->read_perf_counter(kCp, 0, &value) == PerfStatus::Unsupported);
}

int main() {
  test_perf_counters();
  test_start_and_submit(true);
  test_start_and_submit(false);
  test_preemption();
  test_hang_interrupt();
  test_software_hang_check();
  test_suspend_resume();
  test_a702();
  test_start_failures();
  test_params();
  if (g_failed) {
    printf("AdrenoA7xxDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxDeviceTest: all passed\n");
  return 0;
}
