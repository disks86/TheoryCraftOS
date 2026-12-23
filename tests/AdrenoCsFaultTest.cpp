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

// Host test of Adreno CP error decoding, hang detection and recovery (AdrenoCsFault) against docs/Hardware/Qualcomm/AdrenoCommandStream.md
// 5.4, 15.2 and 15.3 (and the A5xx and A8xx status layouts of AdrenoA5xx.md / AdrenoA8xx.md): every status bit of every layout, unknown bits,
// protect-status layouts, the opcode read sequences on a register model, the IB snapshot with the ROQ correction, the hang-check verdicts
// (fence progress, IB progress with its 3 extra periods, A4xx without progress detection, IFPC), and recovery with a recording host: blame,
// fault counts, VM marking, fence advance, failed reinit, retire on every ring, resubmission order and empty replays.
#include <stdio.h>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFault.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_cs;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr CpErrorSet E(CpError e) { return cp_error_bit(e); }

void test_axxx() {
  CHECK(cp_int::kLinuxEnable == 0xCF800000u);
  const AxxxCpInterrupt fence = decode_axxx_cp_interrupt(0x80000000u);
  CHECK(fence.fence && !fence.software && fence.errors == 0);
  const AxxxCpInterrupt all = decode_axxx_cp_interrupt(0xFFFFFFFFu);
  CHECK(all.fence && all.software && all.ib1 && all.ib2 &&
        all.errors == (E(CpError::T0PacketInIb) | E(CpError::OpcodeError) | E(CpError::RegisterProtection) | E(CpError::ReservedBitError) |
                       E(CpError::IbError)));
  CHECK(decode_axxx_cp_interrupt(1u << 25).errors == E(CpError::RegisterProtection));
}

void test_status_layouts() {
  uint32_t unknown = 0;
  // A6xx: bits 0, 1, 2, 4, 5, 6, 7; bit 3 and LPAC/BV bits unknown.
  CpErrorsByPipe a6 = decode_cp_interrupt_status(Generation::A6xx, 0xFF | (1u << 8), &unknown);
  CHECK(a6.of(CpPipe::Br) == (E(CpError::OpcodeError) | E(CpError::UcodeError) | E(CpError::HwFault) | E(CpError::RegisterProtection) |
                              E(CpError::AhbError) | E(CpError::VsdParityError) | E(CpError::IllegalInstruction)));
  CHECK(unknown == ((1u << 3) | (1u << 8)) && a6.of(CpPipe::Lpac) == 0);
  // A7xx: LPAC bits 8-12, BV 13-17.
  CpErrorsByPipe a7 = decode_cp_interrupt_status(Generation::A7xx, (1u << 8) | (1u << 11) | (1u << 15) | (1u << 17), &unknown);
  CHECK(a7.of(CpPipe::Br) == 0 && a7.of(CpPipe::Lpac) == (E(CpError::OpcodeError) | E(CpError::RegisterProtection)) &&
        a7.of(CpPipe::Bv) == (E(CpError::HwFault) | E(CpError::IllegalInstruction)) && unknown == 0 && a7.any());
  CHECK(!decode_cp_interrupt_status(Generation::A7xx, 0).any());
  // A5xx: bits 0 to 5.
  CpErrorsByPipe a5 = decode_cp_interrupt_status(Generation::A5xx, 0x3F | (1u << 6), &unknown);
  CHECK(a5.of(CpPipe::Br) == (E(CpError::OpcodeError) | E(CpError::ReservedBitError) | E(CpError::HwFault) | E(CpError::DmaError) |
                              E(CpError::RegisterProtection) | E(CpError::AhbError)) &&
        unknown == (1u << 6));
  // A8xx, A3xx: CP_INTERRUPT_STATUS has another meaning or does not exist: everything unknown.
  CHECK(!decode_cp_interrupt_status(Generation::A8xx, 0xFF, &unknown).any() && unknown == 0xFF);
  // A8xx global and pipe status.
  const A8xxGlobalStatus g = decode_a8xx_global_status((1u << 0) | (1u << 6) | (1u << 17) | (1u << 31));
  CHECK(g.hw_fault_pipes == 0x41 && g.sw_fault_pipes == 0x02);
  CHECK(decode_a8xx_pipe_status(1u << 8) == E(CpError::OpcodeError) && decode_a8xx_pipe_status(1u << 10) == E(CpError::RegisterProtection) &&
        decode_a8xx_pipe_status(1u << 12) == E(CpError::SmmuFault) && decode_a8xx_pipe_status(0x7F) == E(CpError::CsfWrapError) &&
        decode_a8xx_pipe_status(1u << 21) == E(CpError::VbifResponse) && decode_a8xx_pipe_status(1u << 26) == E(CpError::RenderTargetOverflow) &&
        decode_a8xx_pipe_status(1u << 9) == E(CpError::VsdParityError) && decode_a8xx_pipe_status(1u << 11) == E(CpError::IllegalInstruction) &&
        decode_a8xx_pipe_status(1u << 14) == 0);
  const A8xxHwFault hw = decode_a8xx_hw_fault(0x2 | (1u << 10));
  CHECK(hw.csf_faults == 2 && hw.ucode_error && !hw.sqe_read_burst_overflow && !hw.event_engine_overflow);
  CHECK(decode_a8xx_hw_fault(0x300).sqe_read_burst_overflow && decode_a8xx_hw_fault(0x300).event_engine_overflow);
  // Names.
  CHECK(std::string(cp_error_name(CpError::RegisterProtection)) == "register protection" && std::string(cp_error_name(CpError::Count)) == "unknown");
  CHECK(std::string(cp_pipe_name(CpPipe::DdeBv)) == "DDE_BV" && std::string(cp_pipe_name(CpPipe::Count)) == "unknown");
}

void test_protect_and_opcode() {
  ProtectFault p = decode_protect_status(Generation::A6xx, 0x00E00000u | 0x8a1);
  CHECK(p.decoded && p.register_offset == 0x8a1 && p.write && p.halted && p.violation);
  p = decode_protect_status(Generation::A7xx, (1u << 20) | 0x3FFFF);
  CHECK(p.register_offset == 0x3FFFF && !p.write && !p.halted);
  p = decode_protect_status(Generation::A5xx, (1u << 24) | (0x8a1 << 2) | 0xFFF00000u);
  CHECK(p.decoded && p.register_offset == 0x8a1 && p.write);
  CHECK(!decode_protect_status(Generation::A4xx, 0x1234).decoded);
  // A6xx: write 1 to CP_SQE_STAT_ADDR (0x908), read CP_SQE_STAT_DATA (0x909).
  RegisterModel regs("cp", 0x10000);
  regs.poke(0x909 * 4, 0x70bf8003);
  const auto op6 = read_faulting_opcode(regs, Generation::A6xx);
  CHECK(op6.value_or(0) == 0x70bf8003 && regs.wrote_exactly({{0x908 * 4, 1}}));
  // A5xx: address 0, two reads, the second counts.
  RegisterModel a5("cp", 0x10000);
  uint32_t reads = 0;
  a5.define(0xbb1 * 4).on_read([&](uint64_t) -> uint64_t { return ++reads == 2 ? 0xdead : 0x1; });
  const auto op5 = read_faulting_opcode(a5, Generation::A5xx, 0xbb0, 0xbb1);
  CHECK(op5.value_or(0) == 0xdead && reads == 2 && a5.wrote_exactly({{0xbb0 * 4, 0}}));
  CHECK(!read_faulting_opcode(a5, Generation::A5xx).has_value());
  CHECK(!read_faulting_opcode(a5, Generation::A8xx).has_value() && !read_faulting_opcode(a5, Generation::A3xx).has_value());
  // A8xx through the pipe registers the caller passes.
  RegisterModel a8("cp", 0x10000);
  a8.poke(0x951 * 4, 7);
  CHECK(read_faulting_opcode(a8, Generation::A8xx, 0x950, 0x951).value_or(0) == 7 && a8.wrote_exactly({{0x950 * 4, 1}}));
}

void test_progress_and_hang() {
  RegisterModel regs("cp", 0x10000);
  const CpRegisters& r6 = cp_registers(Generation::A6xx);
  regs.poke(r6.ib1_base * 4ull, 0x1000);
  regs.poke(r6.ib1_base * 4ull + 4, 0x2);
  regs.poke(r6.ib1_rem_size * 4ull, 10);
  regs.poke(r6.roq_avail_ib1 * 4ull, 0x0005'1234);   // 5 dwords in the ROQ
  regs.poke(r6.ib2_rem_size * 4ull, 3);
  regs.poke(r6.roq_avail_ib2 * 4ull, 0x0001'0000);
  const CpProgress p = read_cp_progress(regs, Generation::A6xx);
  CHECK(p.ib1_base == 0x2'0000'1000ull && p.ib1_remaining == 15 && p.ib2_remaining == 4);
  // A5xx: no ROQ correction.
  const CpRegisters& r5 = cp_registers(Generation::A5xx);
  regs.poke(r5.ib1_rem_size * 4ull, 9);
  CHECK(read_cp_progress(regs, Generation::A5xx).ib1_remaining == 9);

  AdrenoCsHangCheck check(Generation::A6xx, false);
  CHECK(check.period_ms() == 250);
  CpProgress s;
  CHECK(check.check(5, 5, s) == AdrenoCsHangCheck::Verdict::Idle);
  CHECK(check.check(5, 7, s) == AdrenoCsHangCheck::Verdict::Progress);   // first look
  CHECK(check.check(6, 7, s) == AdrenoCsHangCheck::Verdict::Progress);   // fence moved
  CHECK(check.check(6, 7, s) == AdrenoCsHangCheck::Verdict::Hung);       // nothing moved
  // IB progress: three extra periods, then hung (at most 4 periods per submit).
  check.reset();
  CHECK(check.check(6, 7, s) == AdrenoCsHangCheck::Verdict::Progress);
  for (uint32_t i = 1; i <= 3; ++i) {
    s.ib1_remaining = 100 - i;
    CHECK(check.check(6, 7, s) == AdrenoCsHangCheck::Verdict::Extended);
  }
  s.ib1_remaining = 50;
  CHECK(check.check(6, 7, s) == AdrenoCsHangCheck::Verdict::Hung);
  // A fence step resets the extra periods.
  CHECK(check.check(7, 9, s) == AdrenoCsHangCheck::Verdict::Progress);
  s.ib2_base = 0x99;
  CHECK(check.check(7, 9, s) == AdrenoCsHangCheck::Verdict::Extended);
  // Wrapping fences.
  CHECK(check.check(0xFFFFFFFFu, 0xFFFFFFFFu, s) == AdrenoCsHangCheck::Verdict::Idle);
  CHECK(check.check(0xFFFFFFFFu, 1, s) == AdrenoCsHangCheck::Verdict::Progress);
  CHECK(check.check(0, 1, s) == AdrenoCsHangCheck::Verdict::Progress);
  // A4xx: no progress detection, 500 ms.
  AdrenoCsHangCheck a4(Generation::A4xx, false);
  CHECK(a4.period_ms() == 500);
  CHECK(a4.check(1, 2, s) == AdrenoCsHangCheck::Verdict::Progress);
  s.ib1_remaining = 1;
  CHECK(a4.check(1, 2, s) == AdrenoCsHangCheck::Verdict::Hung);
  // IFPC: always progress, bounded by the extra periods.
  AdrenoCsHangCheck ifpc(Generation::A6xx, true);
  CHECK(ifpc.check(1, 2, s) == AdrenoCsHangCheck::Verdict::Progress);
  for (int i = 0; i < 3; ++i) CHECK(ifpc.check(1, 2, s) == AdrenoCsHangCheck::Verdict::Extended);
  CHECK(ifpc.check(1, 2, s) == AdrenoCsHangCheck::Verdict::Hung);
  CHECK(has_progress_detection(Generation::A2xx) && !has_progress_detection(Generation::A4xx) && has_progress_detection(Generation::A8xx));
}

struct RecordingHost final : IRecoveryHost {
  std::vector<std::string> log;
  bool reinit_ok = true;
  uint64_t user_managed_cookie = ~0ull;
  std::vector<uint64_t> unusable;
  void count_fault(bool found, uint64_t cookie) override { log.push_back(found ? "fault " + std::to_string(cookie) : "fault global"); }
  bool vm_is_user_managed(uint64_t cookie) override { return cookie == user_managed_cookie; }
  void mark_vm_unusable(uint64_t cookie) override {
    unusable.push_back(cookie);
    log.push_back("unusable " + std::to_string(cookie));
  }
  void capture_crash_dump(uint32_t ring, bool, uint64_t) override { log.push_back("dump " + std::to_string(ring)); }
  bool reinitialize() override {
    log.push_back("reinit");
    return reinit_ok;
  }
  void retired(uint64_t cookie, uint32_t seqno) override { log.push_back("retired " + std::to_string(cookie) + "/" + std::to_string(seqno)); }
  void resubmit(uint32_t ring, uint64_t cookie, uint32_t seqno, bool empty) override {
    log.push_back("resubmit " + std::to_string(ring) + ":" + std::to_string(cookie) + "/" + std::to_string(seqno) + (empty ? " empty" : ""));
  }
  bool vm_unusable(uint64_t cookie) override {
    for (uint64_t c : unusable) {
      if (c == cookie) return true;
    }
    // Same VM in this test: cookies 10-19 share the VM of cookie 10.
    for (uint64_t c : unusable) {
      if (c / 10 == cookie / 10) return true;
    }
    return false;
  }
};

struct Rings {
  alignas(8) uint8_t bytes[3][kMemptrsBytes] = {};
  Memptrs m[3];
  Memptrs* p[3];
  Rings() {
    for (int i = 0; i < 3; ++i) {
      (void)m[i].attach(ByteView(bytes[i], kMemptrsBytes), 0x1000 * (i + 1));
      p[i] = &m[i];
    }
  }
};

void test_recovery() {
  AdrenoCsRingSchedule schedule(3);
  Rings rings;
  uint32_t seqno = 0;
  // Ring 2: submits 1, 2, 3 (cookies 10, 11, 12); 1 completed, 2 hung. Ring 0: submit 1 (cookie 20) completed while recovering. Ring 1: two queued.
  for (uint64_t c : {10, 11, 12}) CHECK(schedule.admit(2, c, &seqno) == AdrenoCsRingSchedule::Admit::Ok);
  CHECK(schedule.admit(0, 20, &seqno) == AdrenoCsRingSchedule::Admit::Ok);
  for (uint64_t c : {30, 31}) CHECK(schedule.admit(1, c, &seqno) == AdrenoCsRingSchedule::Admit::Ok);
  rings.m[2].set_fence(1);
  rings.m[0].set_fence(1);
  RecordingHost host;
  host.user_managed_cookie = 11;
  const RecoveryResult r = recover(schedule, ArrayView<Memptrs* const>(rings.p, 3), 2, host);
  CHECK(r.reinitialized && r.blamed_found && r.blamed_cookie == 11 && r.retired == 3 && r.resubmitted == 3);
  CHECK(rings.m[2].fence() == 2);
  const std::vector<std::string> want = {"fault 11",         "unusable 11",      "dump 2",           "reinit",
                                         "retired 20/1",     "retired 10/1",     "retired 11/2",     "resubmit 1:30/1",
                                         "resubmit 1:31/2",  "resubmit 2:12/3 empty"};
  CHECK(host.log == want);
  if (host.log != want) for (const auto& l : host.log) printf("  %s\n", l.c_str());
  // No submit at fence + 1 (the hang is not a submit's): global fault, no fence advance.
  AdrenoCsRingSchedule s2(1);
  Rings r2;
  CHECK(s2.admit(0, 5, &seqno) == AdrenoCsRingSchedule::Admit::Ok && s2.admit(0, 6, &seqno) == AdrenoCsRingSchedule::Admit::Ok);
  r2.m[0].set_fence(1);
  (void)s2.retire(0, 1, [](uint64_t, uint32_t) {});
  r2.m[0].set_fence(5);   // a fence that names no in-flight submit
  RecordingHost h2;
  const RecoveryResult rr = recover(s2, ArrayView<Memptrs* const>(r2.p, 1), 0, h2);
  CHECK(!rr.blamed_found && h2.log.front() == "fault global" && r2.m[0].fence() == 5);
  // Reinit fails: nothing retired or resubmitted.
  AdrenoCsRingSchedule s3(1);
  Rings r3;
  CHECK(s3.admit(0, 1, &seqno) == AdrenoCsRingSchedule::Admit::Ok);
  RecordingHost h3;
  h3.reinit_ok = false;
  const RecoveryResult r3r = recover(s3, ArrayView<Memptrs* const>(r3.p, 1), 0, h3);
  CHECK(!r3r.reinitialized && r3r.retired == 0 && r3r.resubmitted == 0 && h3.log.back() == "reinit" && s3.inflight(0) == 1);
  // Bad arguments.
  RecordingHost h4;
  CHECK(!recover(s3, ArrayView<Memptrs* const>(r3.p, 1), 1, h4).reinitialized && h4.log.empty());
  CHECK(!recover(schedule, ArrayView<Memptrs* const>(rings.p, 2), 0, h4).reinitialized && h4.log.empty());
  Memptrs* nulls[3] = {rings.p[0], nullptr, rings.p[2]};
  CHECK(!recover(schedule, ArrayView<Memptrs* const>(nulls, 3), 0, h4).reinitialized && h4.log.empty());
  CHECK(param_faults(3, 2) == 5);
}

}  // namespace

int main() {
  test_axxx();
  test_status_layouts();
  test_protect_and_opcode();
  test_progress_and_hang();
  test_recovery();
  if (g_failed) {
    printf("AdrenoCsFaultTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoCsFaultTest: all passed\n");
  return 0;
}
