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

// Host test of a running A3xx (AdrenoA3xxGpu, AdrenoA3xxPower, AdrenoA3xxHang) against docs/Hardware/Qualcomm/AdrenoA3xx.md 7 step 1, 10, 14 and 15,
// on the GPU model, built with the kernel stubs (no deferred-work thread: everything runs from wait() and service(), as on a kernel without threads):
// the power-on order, submission and the ring sequence the CP executed, fences with the interrupt and with polling, bad command buffers, context
// restore buffers, the hang check and recovery (blame, failed fence, resubmission, the register dump), error interrupts (unknown opcode, protected
// register), the runtime suspend after 66 ms and the full re-initialisation at the next submit, the VBIF halt and a stuck VBIF, system suspend and
// resume, the busy counter and the operating-point choice, a power failure, a dead GPU, stop with work in flight, and an allocation failure at every
// index of start().
#include <stdio.h>
#include <algorithm>
#include <string>
#include <vector>
#include "FakeAdrenoA3xxRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a3xx;
using drivertest::A3xxRig;
using adreno_cs::CmdType;
using adreno_cs::SubmitCmd;
using Status = AdrenoA3xxGpu::SubmitStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t b(uint32_t dword) { return uint64_t{dword} * 4; }

uint64_t submit_one(AdrenoA3xxGpu& gpu, const SubmitCmd& cmd, uint32_t context = 1, Status want = Status::Ok, int line = __builtin_LINE()) {
  uint64_t fence = 0;
  const Status s = gpu.submit(ArrayView<const SubmitCmd>(&cmd, 1), context, &fence);
  if (s != want) {
    printf("FAILED line %d: submit gave %d, wanted %d\n", line, static_cast<int>(s), static_cast<int>(want));
    ++g_failed;
  }
  return fence;
}

void test_start_and_submit() {
  A3xxRig rig;
  AdrenoA3xxGpu gpu;
  CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
  CHECK(gpu.powered() && gpu.interrupt_driven() && gpu.current_hz() == 450'000'000);
  // 7 step 1: supplies, domain, core rate (the fastest point, with its voltage), clocks in binding order, bandwidth.
  CHECK(rig.log.in_order({"supply_enable adreno-3xx@4300000 vdd", "power_on adreno-3xx@4300000 ", "set_operating_point adreno-3xx@4300000 450000000 1050000",
                          "clock_enable adreno-3xx@4300000 core", "clock_enable adreno-3xx@4300000 iface", "clock_enable adreno-3xx@4300000 mem",
                          "clock_enable adreno-3xx@4300000 mem_iface", "set_bandwidth adreno-3xx@4300000 gfx-mem 28800000 28800000"}));
  CHECK(rig.gpu.me_inits.size() == 1);
  rig.gpu.executed_opcodes.clear();

  const uint64_t fence = submit_one(gpu, rig.marker(0x1234));
  CHECK(fence == 1);
  CHECK(gpu.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  // 10.4: IB_PFD (then the filler), SCRATCH_REG2 = seqno, HLSQ_FLUSH, WFI, CACHE_FLUSH_TS; the IB ran (NOP inside).
  CHECK(rig.gpu.executed_opcodes == std::vector<uint32_t>({0x37, 0x10, 0x46, 0x26, 0x46}));
  CHECK(rig.gpu.regs.peek(b(reg::kCpScratchReg7)) == 0x1234 && rig.gpu.regs.peek(b(reg::kCpScratchReg2)) == 1);
  CHECK(gpu.memptrs().fence() == 1 && gpu.inflight() == 0);
  // The interrupt was cleared with the status read (14).
  CHECK(rig.gpu.int_status() == 0);
  CHECK(rig.gpu.regs.writes_to(b(reg::kRbbmIntClearCmd)).size() >= 1);

  // Several jobs in order; context-restore buffers only when another context ran last.
  const SubmitCmd restore = rig.marker(0x7777);
  SubmitCmd restore_cmd = restore;
  restore_cmd.type = CmdType::ContextRestore;
  const SubmitCmd target = [&] { SubmitCmd t = rig.marker(0x5555); t.type = CmdType::IbTarget; return t; }();
  const SubmitCmd job[3] = {restore_cmd, target, rig.marker(0x42)};
  uint64_t f1 = 0, f2 = 0, f3 = 0;
  rig.gpu.regs.poke(b(reg::kCpScratchReg7), 0);
  CHECK(gpu.submit(ArrayView<const SubmitCmd>(job, 3), 1, &f1) == Status::Ok);   // context 1 ran last: the restore is skipped
  CHECK(gpu.wait(f1, 1'000'000) == driver::FenceStatus::Done);
  CHECK(rig.gpu.regs.peek(b(reg::kCpScratchReg7)) == 0x42);
  const uint64_t ib_calls_before = std::count(rig.gpu.executed_opcodes.begin(), rig.gpu.executed_opcodes.end(), 0x37u);
  CHECK(gpu.submit(ArrayView<const SubmitCmd>(job, 3), 2, &f2) == Status::Ok);   // another context: the restore runs, the IB target never
  CHECK(gpu.submit(ArrayView<const SubmitCmd>(job, 3), 2, &f3) == Status::Ok);
  CHECK(gpu.wait(f3, 1'000'000) == driver::FenceStatus::Done && gpu.wait(f2, 0) == driver::FenceStatus::Done);
  const uint64_t ib_calls = std::count(rig.gpu.executed_opcodes.begin(), rig.gpu.executed_opcodes.end(), 0x37u) - ib_calls_before;
  CHECK(ib_calls == 3);   // f2: restore + buffer, f3: buffer
  CHECK(f1 == 2 && f2 == 3 && f3 == 4);
  gpu.stop();
  CHECK(rig.resources.all_off() && !gpu.powered());
  CHECK(rig.arena.live_device_allocations() == rig.buffers.size());
}

void test_polling() {
  A3xxRig rig;
  rig.lines.refuse_attach = true;
  AdrenoA3xxGpu gpu;
  CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
  CHECK(!gpu.interrupt_driven());
  for (uint32_t i = 0; i < 20; ++i) {
    const uint64_t fence = submit_one(gpu, rig.marker(i));
    CHECK(gpu.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  }
  CHECK(rig.gpu.regs.peek(b(reg::kCpScratchReg7)) == 19);
  // A second line-less GPU: no config.has_interrupt.
  A3xxRig rig2;
  AdrenoA3xxGpu gpu2;
  GpuConfig& c = rig2.configure();
  c.has_interrupt = false;
  CHECK(gpu2.start(c) == AdrenoA3xxGpu::StartError::None && !gpu2.interrupt_driven());
  CHECK(gpu2.wait(submit_one(gpu2, rig2.marker(1)), 1'000'000) == driver::FenceStatus::Done);
}

void test_bad_buffers() {
  A3xxRig rig;
  AdrenoA3xxGpu gpu;
  CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
  const uint64_t wptr_writes = rig.gpu.regs.writes_to(b(reg::kCpRbWptr)).size();
  uint64_t fence = 7;
  CHECK(gpu.submit(ArrayView<const SubmitCmd>(), 1, &fence) == Status::BadArgument && fence == 0);
  std::vector<SubmitCmd> many(kMaxCmdsPerJob + 1, rig.marker(1));
  CHECK(gpu.submit(ArrayView<const SubmitCmd>(many.data(), many.size()), 1, &fence) == Status::BadArgument);
  SubmitCmd bad = rig.marker(1);
  bad.dwords = 0;
  (void)submit_one(gpu, bad, 1, Status::BadArgument);
  bad = rig.marker(1);
  bad.address += 2;
  (void)submit_one(gpu, bad, 1, Status::BadArgument);
  bad.address = 0x1'0000'0000ull;
  (void)submit_one(gpu, bad, 1, Status::BadArgument);
  bad.address = 0xFFFFFFF0u;
  bad.dwords = 8;
  (void)submit_one(gpu, bad, 1, Status::BadArgument);   // runs past 4 GiB
  bad = rig.marker(1);
  bad.dwords = adreno_cs::kMaxIbDwords + 1;
  (void)submit_one(gpu, bad, 1, Status::BadArgument);
  bad = rig.marker(1);
  bad.type = static_cast<CmdType>(9);
  (void)submit_one(gpu, bad, 1, Status::BadArgument);
  CHECK(rig.gpu.regs.writes_to(b(reg::kCpRbWptr)).size() == wptr_writes && gpu.fences().last_created() == 0);
  AdrenoA3xxGpu stopped;
  (void)submit_one(stopped, rig.marker(1), 1, Status::NotRunning);
}

void test_hang_recovery() {
  A3xxRig rig;
  AdrenoA3xxGpu gpu;
  CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
  const uint64_t ok = submit_one(gpu, rig.marker(1));
  CHECK(gpu.wait(ok, 1'000'000) == driver::FenceStatus::Done);
  rig.gpu.hang = true;
  const uint64_t hung = submit_one(gpu, rig.marker(2));
  const uint64_t after = submit_one(gpu, rig.marker(3));
  const uint64_t start = rig.time.now_us();
  // 15.4: two 250 ms samples without progress, then recovery; the hung job fails, the next one is run again and finishes.
  CHECK(gpu.wait(hung, 5'000'000) == driver::FenceStatus::Failed);
  const uint64_t took = rig.time.now_us() - start;
  CHECK(took >= 500'000 && took <= 1'100'000);
  CHECK(gpu.wait(after, 1'000'000) == driver::FenceStatus::Done);
  CHECK(gpu.recoveries() == 1 && gpu.faults() == 1 && rig.gpu.resets == 1);
  CHECK(rig.gpu.regs.peek(b(reg::kCpScratchReg7)) == 3);
  // The reset sequence: 1, read back, 0; the full init again (a second CP_ME_INIT).
  const std::vector<uint64_t> resets = rig.gpu.regs.writes_to(b(reg::kRbbmSwResetCmd));
  CHECK(resets == std::vector<uint64_t>({1, 0}));
  CHECK(rig.gpu.me_inits.size() == 2);
  const HangReport report = gpu.last_hang();
  CHECK(report.valid && !report.from_interrupt && report.blamed_fence == hung && report.fence == 1);
  CHECK(report.rbbm_status == kRbbmStatusGpuBusy);
  CHECK(gpu.crash_dump().size() == dump_register_count());
  CHECK(dump_ranges().size() == 60 + 2 * 34 + 8);
  CHECK(dump_ranges()[0].first == 0x0000 && dump_ranges()[0].last == 0x0002 && dump_ranges()[dump_ranges().size() - 1].first == 0x305e);
  CHECK(dump_register_count() == 817);   // (counted from the list in 5.5)
  // Later work runs normally.
  CHECK(gpu.wait(submit_one(gpu, rig.marker(4)), 1'000'000) == driver::FenceStatus::Done);
}

void test_error_interrupts() {
  // An unknown opcode in an IB: INT_0 bit 9, recovery at once (14), the job fails, the next one runs.
  {
    A3xxRig rig;
    AdrenoA3xxGpu gpu;
    CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
    const uint64_t bad = submit_one(gpu, rig.buffer({adreno_cs::pkt3(0x01, 1), 0}));
    const uint64_t next = submit_one(gpu, rig.marker(9));
    const uint64_t start = rig.time.now_us();
    CHECK(gpu.wait(bad, 1'000'000) == driver::FenceStatus::Failed);
    CHECK(rig.time.now_us() - start < 250'000);   // not the hang check
    CHECK(gpu.wait(next, 1'000'000) == driver::FenceStatus::Done);
    const HangReport report = gpu.last_hang();
    CHECK(report.valid && report.from_interrupt && (report.int_status & int0::kOpcodeError) && report.blamed_fence == bad);
    CHECK(gpu.error_interrupts() == 1 && gpu.recoveries() == 1);
  }
  // A protected register written from an IB: bit 16, CP_PROTECT_STATUS in the report.
  {
    A3xxRig rig;
    AdrenoA3xxGpu gpu;
    CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
    const uint64_t bad = submit_one(gpu, rig.buffer({adreno_cs::pkt0(0x0010, 1), 0}));
    CHECK(gpu.wait(bad, 1'000'000) == driver::FenceStatus::Failed);
    const HangReport report = gpu.last_hang();
    CHECK((report.int_status & int0::kRegProtectFault) && report.protect_status == 0x80000010u);
  }
  // Bits 1 and 5 are counted, not fatal; an interrupt with no enabled bit is not this device's.
  {
    A3xxRig rig;
    AdrenoA3xxGpu gpu;
    CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
    rig.gpu.raise(int0::kAhbError);
    gpu.service();
    CHECK(gpu.ignored_interrupts() == 1 && gpu.recoveries() == 0);
    rig.gpu.regs.poke_bits(b(reg::kRbbmInt0Status), int0::kGpuIdle);   // not in the mask
    CHECK(!rig.lines.raise(drivertest::kA3xxIrq));
  }
}

void test_power() {
  A3xxRig rig;
  AdrenoA3xxGpu gpu;
  CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
  CHECK(gpu.wait(submit_one(gpu, rig.marker(1)), 1'000'000) == driver::FenceStatus::Done);
  // 15.1: 66 ms without work, then power-down: VBIF halt (mask 0x3f, then 0), clocks off, the core parked at 27 MHz.
  rig.log.clear();
  rig.gpu.regs.clear_log();
  rig.time.advance(60'000);
  gpu.service();
  CHECK(gpu.powered());
  rig.time.advance(10'000);
  gpu.service();
  CHECK(!gpu.powered() && gpu.suspends() == 1);
  CHECK(rig.gpu.regs.writes_to(b(reg::kVbifXinHaltCtrl0)) == std::vector<uint64_t>({0x3f, 0}));
  CHECK(rig.log.in_order({"clock_disable adreno-3xx@4300000 mem_iface", "clock_disable adreno-3xx@4300000 core",
                          "clock_set_rate adreno-3xx@4300000 core 27000000", "supply_disable adreno-3xx@4300000 vdd", "power_off adreno-3xx@4300000 ",
                          "set_bandwidth adreno-3xx@4300000 gfx-mem 0 0"}));
  CHECK(rig.resources.all_off());
  CHECK(gpu.busy_cycles() == 0);
  // The next submit powers up and runs the whole initialisation.
  CHECK(gpu.wait(submit_one(gpu, rig.marker(2)), 1'000'000) == driver::FenceStatus::Done);
  CHECK(gpu.powered() && rig.gpu.me_inits.size() == 2);

  // System suspend: idle, VBIF halted, off; resume then submit.
  CHECK(gpu.suspend() && !gpu.powered() && gpu.suspends() == 2);
  gpu.resume();
  CHECK(gpu.wait(submit_one(gpu, rig.marker(3)), 1'000'000) == driver::FenceStatus::Done && rig.gpu.me_inits.size() == 3);
  // A stuck VBIF refuses the power-down and the GPU stays on.
  rig.gpu.vbif_stuck = true;
  const uint64_t before = rig.time.now_us();
  CHECK(!gpu.suspend() && gpu.powered());
  CHECK(rig.time.now_us() - before >= kVbifHaltTimeoutUs);
  rig.gpu.vbif_stuck = false;
  gpu.stop();
  CHECK(rig.resources.all_off());
}

void test_frequency() {
  A3xxRig rig;
  AdrenoA3xxGpu gpu;
  CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
  CHECK(gpu.current_hz() == 450'000'000);
  // An idle sampling period: one point down (with its voltage).
  rig.time.advance(kLoadPeriodUs);
  gpu.service();
  CHECK(gpu.last_load_percent() == 0 && gpu.current_hz() == 320'000'000);
  CHECK(rig.log.contains("set_operating_point adreno-3xx@4300000 320000000 950000"));
  // A busy period: every cycle counted (LO then HI, across 32 bits) -> back up.
  CHECK(gpu.wait(submit_one(gpu, rig.marker(1)), 1'000'000) == driver::FenceStatus::Done);
  rig.gpu.busy_cycles = gpu.busy_cycles() + uint64_t{320} * kLoadPeriodUs + (1ull << 33);
  rig.time.advance(kLoadPeriodUs);
  gpu.service();
  CHECK(gpu.last_load_percent() == 100 && gpu.current_hz() == 450'000'000);
  rig.gpu.busy_cycles = 0x1'2345'6789ull;
  CHECK(gpu.busy_cycles() == 0x1'2345'6789ull);
}

void test_failures() {
  // Power failure on a clock: start fails, everything undone in reverse.
  {
    A3xxRig rig;
    rig.resources.fail("clock_enable", "mem", driver::ResourceStatus::Failed);
    AdrenoA3xxGpu gpu;
    CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::Power);
    CHECK(rig.power->failed_step() == PowerStep::Clock && rig.resources.all_off() && !gpu.running());
    CHECK(rig.arena.live_device_allocations() == 0);
  }
  // Unsupported answers are taken as the firmware's state.
  {
    A3xxRig rig;
    rig.resources.fail("power_on", "", driver::ResourceStatus::Unsupported);
    AdrenoA3xxGpu gpu;
    CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None && rig.power->assumed() == 1);
  }
  // Without any resource control (firmware power).
  {
    A3xxRig rig;
    rig.with_resources = false;
    AdrenoA3xxGpu gpu;
    CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None && rig.power->firmware_power());
    CHECK(gpu.wait(submit_one(gpu, rig.marker(1)), 1'000'000) == driver::FenceStatus::Done);
  }
  // A CP that never runs the microcode: start fails with the init error, nothing left on.
  {
    A3xxRig rig;
    rig.gpu.hang = true;
    AdrenoA3xxGpu gpu;
    CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::Init && gpu.init_error() == InitError::NotIdle);
    CHECK(rig.resources.all_off() && rig.arena.live_device_allocations() == 0);
  }
  // Bad configurations.
  {
    A3xxRig rig;
    AdrenoA3xxGpu gpu;
    GpuConfig c = rig.configure();
    c.points.count = 0;
    CHECK(gpu.start(c) == AdrenoA3xxGpu::StartError::BadConfig);
    c = rig.configure();
    c.firmware = nullptr;
    CHECK(gpu.start(c) == AdrenoA3xxGpu::StartError::BadConfig);
  }
  // A GPU that dies while running: the hang check recovers, re-init fails, every job fails; the next submit reports the power-up failure.
  {
    A3xxRig rig;
    AdrenoA3xxGpu gpu;
    CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
    rig.gpu.regs.set_dead(true);
    // (the write to the ring sees RPTR all-ones: Ring; the job stays queued and the hang check gives it up)
    const uint64_t fence = submit_one(gpu, rig.marker(1), 1, Status::Ring);
    CHECK(fence != 0);
    CHECK(gpu.wait(fence, 10'000'000) == driver::FenceStatus::Failed);
    CHECK(!gpu.powered() && gpu.recoveries() == 1);
    (void)submit_one(gpu, rig.marker(2), 1, Status::Power);
    rig.gpu.regs.set_dead(false);
    CHECK(gpu.wait(submit_one(gpu, rig.marker(3)), 1'000'000) == driver::FenceStatus::Done);
  }
  // stop() with work in flight: the fences fail.
  {
    A3xxRig rig;
    AdrenoA3xxGpu gpu;
    CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
    rig.gpu.hang = true;
    const uint64_t fence = submit_one(gpu, rig.marker(1));
    gpu.stop();
    CHECK(gpu.fences().wait(fence, 0) == driver::FenceStatus::Failed && rig.resources.all_off());
    CHECK(rig.lines.attached(drivertest::kA3xxIrq) == 0);
  }
  // Allocation failure at every index of start().
  for (uint32_t n = 0; n < 12; ++n) {
    A3xxRig rig;
    GpuConfig& c = rig.configure();
    const uint64_t device_before = rig.arena.live_device_allocations();
    const uint64_t heap_before = rig.arena.live_heap_allocations();
    AdrenoA3xxGpu gpu;
    rig.arena.fail_after(n);
    const AdrenoA3xxGpu::StartError e = gpu.start(c);
    rig.arena.clear_failures();
    CHECK(e == AdrenoA3xxGpu::StartError::None || e == AdrenoA3xxGpu::StartError::OutOfMemory);
    if (e != AdrenoA3xxGpu::StartError::None) {
      CHECK(rig.arena.live_device_allocations() == device_before && rig.arena.live_heap_allocations() == heap_before && rig.resources.all_off());
    } else {
      CHECK(gpu.wait(submit_one(gpu, rig.marker(1)), 1'000'000) == driver::FenceStatus::Done);
    }
  }
}

}  // namespace

int main() {
  test_start_and_submit();
  test_polling();
  test_bad_buffers();
  test_hang_recovery();
  test_error_interrupts();
  test_power();
  test_frequency();
  test_failures();
  if (g_failed) {
    printf("AdrenoA3xxGpuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA3xxGpuTest: all passed\n");
  return 0;
}
