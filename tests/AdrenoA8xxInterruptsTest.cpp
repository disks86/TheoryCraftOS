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

// The GPU interrupt of AdrenoA8xx.md section 14 and the CP debug reads of section 6 against the banked GPU model: the fast routine (clear, the
// hang keep-alive and its SMMU-stall exception, shared-line and dead-block reads), the thread half in the document's order (hang state, AHB
// error details, per-pipe CP faults through the aperture with the opcode and protection reads and the masks, report-only bits, the SW fuse
// violations, retire and preemption), the IB-pointer walk, and the fast routine racing a thread that holds a pipe selection.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAdrenoA8xxRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

using namespace hardware::adreno_a8xx;
using drivertest::a8xx_chip;
using drivertest::FakeAdrenoA8xxRig;
namespace g = reg::gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t pipe_id(Pipe pipe) { return static_cast<uint32_t>(pipe); }

// RBBM_INT_CLEAR_CMD clears the written bits of RBBM_INT_0_STATUS; both, and RBBM_MISC_STATUS, are outside the aperture (A6).
struct Rig : FakeAdrenoA8xxRig {
  Rig() : FakeAdrenoA8xxRig(a8xx_chip(Chip::A830)) {
    gpu.unbanked = {g::kRbbmInt0Status, g::kRbbmIntClearCmd, g::kRbbmMiscStatus};
    gpu.on_write = [this](uint32_t reg, uint32_t, uint32_t, uint32_t value) {
      if (reg == g::kRbbmIntClearCmd) gpu.poke(g::kRbbmInt0Status, gpu.peek(g::kRbbmInt0Status) & ~value);
    };
  }
  AdrenoA8xxInterrupts irq{aperture, map};
};

void test_fast_routine() {
  Rig rig;
  CHECK(!rig.irq.on_interrupt());   // shared line, nothing of ours
  CHECK(!rig.irq.pending() && rig.gpu.register_writes().empty());
  rig.gpu.poke(g::kRbbmInt0Status, 0xffffffffu);
  CHECK(!rig.irq.on_interrupt());   // the block does not answer: no clear, nothing pending
  CHECK(rig.gpu.register_writes().empty());
  rig.gpu.poke(g::kRbbmInt0Status, rbbm_int::kCpCacheFlushTs | rbbm_int::kCpRbDoneTs);
  CHECK(rig.irq.on_interrupt());
  CHECK(rig.gpu.peek(g::kRbbmInt0Status) == 0);
  CHECK(rig.gpu.writes_to(g::kRbbmIntClearCmd) == (std::vector<std::pair<uint32_t, uint32_t>>{{rbbm_int::kCpCacheFlushTs | rbbm_int::kCpRbDoneTs, 0}}));
  CHECK(rig.irq.pending() && rig.irq.interrupt_count() == 1);
  CHECK(rig.gmu_writes(g::kGmuGmuPwrColKeepalive).empty());
  rig.gpu.poke(g::kRbbmInt0Status, rbbm_int::kCpSw);
  CHECK(rig.irq.on_interrupt());
  const InterruptReport report = rig.irq.service();
  CHECK(report.status == (rbbm_int::kCpCacheFlushTs | rbbm_int::kCpRbDoneTs | rbbm_int::kCpSw));
  CHECK(report.retire && report.preemption_done && !report.recovery && !report.hang);
  CHECK(!rig.irq.pending());
  const InterruptReport empty = rig.irq.service();
  CHECK(empty.status == 0 && !empty.retire);
}

void test_hang() {
  {   // Not stalled: keep-alive at once, ring and IB pointers in the thread half, recovery.
    Rig rig;
    rig.gpu.poke(g::kCpRbRptr, 0x10);
    rig.gpu.poke(g::kCpRbWptr, 0x40);
    rig.gpu.poke(g::kCpRbRptrBv, 0x20);
    // CP_SQE_UCODE_DBG_DATA_PIPE auto-increments from the address written; the values encode pipe and index.
    uint32_t index[16] = {};
    rig.gpu.on_write = [&rig, &index](uint32_t reg, uint32_t pipe, uint32_t, uint32_t value) {
      if (reg == g::kRbbmIntClearCmd) rig.gpu.poke(g::kRbbmInt0Status, rig.gpu.peek(g::kRbbmInt0Status) & ~value);
      if (reg == g::kCpSqeUcodeDbgAddrPipe) index[pipe] = value;
    };
    rig.gpu.on_read = [&index](uint32_t reg, uint32_t pipe, uint32_t, uint32_t value) {
      if (reg != g::kCpSqeUcodeDbgDataPipe) return value;
      return pipe << 24 | index[pipe]++;
    };
    rig.gpu.poke(g::kRbbmInt0Status, rbbm_int::kHangDetect);
    CHECK(rig.irq.on_interrupt());
    CHECK(rig.gmu_writes(g::kGmuGmuPwrColKeepalive) == std::vector<uint64_t>{1});
    const InterruptReport report = rig.irq.service();
    CHECK(report.hang && !report.smmu_stalled_hang && report.recovery);
    CHECK(report.hang_state.ring.rptr == 0x10 && report.hang_state.ring.wptr == 0x40 && report.hang_state.ring.bv_rptr == 0x20);
    const uint32_t br = pipe_id(Pipe::Br) << 24, bv = pipe_id(Pipe::Bv) << 24;
    CHECK(report.hang_state.br.base[0] == ((uint64_t{br | 0x7006} << 32) | (br | 0x7005)));
    CHECK(report.hang_state.br.size[0] == (br | 0x7007) && report.hang_state.br.offset[0] == (br | 0x7008));
    CHECK(report.hang_state.br.base[2] == ((uint64_t{br | 0x700e} << 32) | (br | 0x700d)));
    CHECK(report.hang_state.br.offset[2] == (br | 0x7010));
    CHECK(report.hang_state.bv.base[1] == ((uint64_t{bv | 0x700a} << 32) | (bv | 0x7009)));
    // Both addresses were written through their pipe; the aperture ends global.
    const auto addr = rig.gpu.writes_to(g::kCpSqeUcodeDbgAddrPipe);
    CHECK(addr.size() == 2 && addr[0].first == kUcodeDbgIbBase && addr[0].second == pipe_id(Pipe::Br) && addr[1].second == pipe_id(Pipe::Bv));
    CHECK(((rig.gpu.aperture_writes().back() >> 12) & 0xf) == 0);
  }
  {   // Stalled on an SMMU fault: no keep-alive, no recovery from here (the fault handler owns it).
    Rig rig;
    rig.gpu.poke(g::kRbbmMiscStatus, 1);
    rig.gpu.poke(g::kRbbmInt0Status, rbbm_int::kHangDetect);
    CHECK(rig.irq.on_interrupt());
    CHECK(rig.gmu_writes(g::kGmuGmuPwrColKeepalive).empty());
    const InterruptReport report = rig.irq.service();
    CHECK(!report.hang && report.smmu_stalled_hang && !report.recovery);
    CHECK(rig.gpu.writes_to(g::kCpSqeUcodeDbgAddrPipe).empty());
  }
}

void test_ahb_and_report_only() {
  Rig rig;
  rig.gpu.poke(g::kCpRlErrorDetails0, 0x10001234);
  rig.gpu.poke(g::kCpRlErrorDetails1, 0x55);
  rig.gpu.poke(g::kRbbmInt0Status, rbbm_int::kCpAhbError | rbbm_int::kUcheOobAccess | rbbm_int::kTsbWriteError | rbbm_int::kAtbBusOverflow);
  CHECK(rig.irq.on_interrupt());
  const InterruptReport report = rig.irq.service();
  CHECK(report.ahb_error && report.ahb_error_details[0] == 0x10001234 && report.ahb_error_details[1] == 0x55);
  CHECK(report.reported == (rbbm_int::kUcheOobAccess | rbbm_int::kTsbWriteError | rbbm_int::kAtbBusOverflow));
  CHECK(!report.recovery);
  CHECK(rig.gpu.writes_to(g::kRbbmInt0Mask).empty());   // only a CP_HW_ERROR masks
}

void test_cp_hw_error() {
  Rig rig;
  // BR: a hardware fault (IB2 CSF, microcode error). BV: an opcode error and a protection error. LPAC: nothing.
  rig.gpu.poke(g::kCpInterruptStatusGlobal, 1u << 0 | 1u << 17);
  rig.gpu.poke(g::kCpHwFaultStatusPipe, 1u << 2 | 1u << 10, pipe_id(Pipe::Br));
  rig.gpu.poke(g::kCpInterruptStatusPipe, kPipeOpcodeError | kPipeRegisterProtectionError, pipe_id(Pipe::Bv));
  rig.gpu.poke(g::kCpProtectStatusPipe, 1u << 22 | 1u << 21 | 0x8e09, pipe_id(Pipe::Bv));
  rig.gpu.poke(g::kCpSqeStatDataPipe, 0xbeef, pipe_id(Pipe::Bv));
  rig.gpu.poke(g::kCpHwFaultStatusPipe, 0x7f, pipe_id(Pipe::Lpac));   // not flagged in the global status: never read
  rig.gpu.poke(g::kRbbmInt0Status, rbbm_int::kCpHwError);
  CHECK(rig.irq.on_interrupt());
  const InterruptReport report = rig.irq.service();
  CHECK(report.cp_hw_error && report.recovery);
  const PipeFault& br = report.pipes[pipe_id(Pipe::Br)];
  CHECK(br.hw_fault && !br.sw_fault && br.hw.csf_faults == 0x4 && br.hw.ucode_error && !br.hw.event_engine_overflow);
  const PipeFault& bv = report.pipes[pipe_id(Pipe::Bv)];
  CHECK(!bv.hw_fault && bv.sw_fault && bv.has_opcode && bv.sqe_pc == 0xbeef);
  CHECK(bv.has_protect && bv.protect.register_offset == 0x8e09 && bv.protect.halted && bv.protect.violation && !bv.protect.read);
  CHECK(!report.pipes[pipe_id(Pipe::Lpac)].hw_fault);
  // The SQE stat address went to BV; both masks are cleared with the global view.
  CHECK(rig.gpu.writes_to(g::kCpSqeStatAddrPipe) == (std::vector<std::pair<uint32_t, uint32_t>>{{kSqeStatPc, pipe_id(Pipe::Bv)}}));
  CHECK(rig.gpu.writes_to(g::kCpInterruptStatusMaskGlobal) == (std::vector<std::pair<uint32_t, uint32_t>>{{0, 0}}));
  CHECK(rig.gpu.writes_to(g::kRbbmInt0Mask) == (std::vector<std::pair<uint32_t, uint32_t>>{{0, 0}}));
  // No reads of LPAC registers.
  for (const drivertest::FakeAdrenoA8xxGpu::Access& a : rig.gpu.accesses())
    CHECK(a.write || ((a.aperture >> 12) & 0xf) != pipe_id(Pipe::Lpac));
}

void test_sw_fuse() {
  struct Case {
    uint32_t status;
    bool recovery;
  };
  for (const Case c : {Case{kSwFuseFastblend, false}, Case{kSwFuseLpac, true}, Case{kSwFuseRaytracing, true}, Case{0, false}}) {
    Rig rig;
    rig.gpu.poke(g::kRbbmSwFuseIntStatus, c.status);
    rig.gpu.poke(g::kRbbmInt0Status, rbbm_int::kSwFuseViolation);
    CHECK(rig.irq.on_interrupt());
    const InterruptReport report = rig.irq.service();
    CHECK(report.sw_fuse && report.sw_fuse_status == c.status && report.recovery == c.recovery);
    CHECK(rig.gpu.writes_to(g::kRbbmSwFuseIntMask) == (std::vector<std::pair<uint32_t, uint32_t>>{{0, 0}}));
  }
}

void test_sqe_pc_and_ring() {
  Rig rig;
  rig.gpu.poke(g::kCpSqeStatDataPipe, 0x123, pipe_id(Pipe::Lpac));
  rig.gpu.poke(g::kCpRbRptr, 7, pipe_id(Pipe::Br));   // a pipe copy is not the ring pointer
  AdrenoA8xxAperture::Scope scope(rig.aperture);
  scope.select(Pipe::Lpac);
  CHECK(read_sqe_pc(scope) == 0x123);
  CHECK(read_ring_pointers(scope).rptr == 0);
}

// The fast routine runs on another core while a thread holds a BV selection and writes BV registers: it must not wait for the aperture lock,
// must not change the selection, and nothing it writes may land in a pipe copy; every interrupt raised is seen exactly once.
void test_race() {
  Rig rig;
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> raised{0}, holder_bad{0};
  std::thread holder([&] {
    for (uint32_t round = 0; !stop.load(); ++round) {
      AdrenoA8xxAperture::Scope scope(rig.aperture);
      scope.select(Pipe::Bv);
      scope.write(g::kCpProtectCntlPipe, round);
      if (scope.read(g::kCpProtectCntlPipe) != round) holder_bad.fetch_add(1);
    }
  });
  uint32_t seen = 0, serviced = 0;
  for (uint32_t i = 0; i < 2000; ++i) {
    rig.gpu.poke(g::kRbbmInt0Status, rbbm_int::kCpCacheFlushTs);
    raised.fetch_add(1);
    seen += rig.irq.on_interrupt();
    if (i % 7 == 0) serviced += rig.irq.service().retire;
  }
  stop.store(true);
  holder.join();
  serviced += rig.irq.service().retire;
  CHECK(holder_bad.load() == 0);
  CHECK(seen == raised.load() && rig.irq.interrupt_count() == seen);
  CHECK(rig.gpu.peek(g::kCpProtectCntlPipe) == 0);   // the global copy never got a BV write
  CHECK(serviced > 0 && !rig.irq.pending());
  for (const auto& [value, pipe] : rig.gpu.writes_to(g::kRbbmIntClearCmd)) CHECK(value == rbbm_int::kCpCacheFlushTs);
  CHECK(rig.gpu.violations().empty());
}

}  // namespace

int main() {
  test_fast_routine();
  test_hang();
  test_ahb_and_report_only();
  test_cp_hw_error();
  test_sw_fuse();
  test_sqe_pc_and_ring();
  test_race();
  if (g_failed) {
    printf("AdrenoA8xxInterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxInterruptsTest: all passed\n");
  return 0;
}
