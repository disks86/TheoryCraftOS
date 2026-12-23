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

// Host test of Adreno command submission (AdrenoCsSubmit) against docs/Hardware/Qualcomm/AdrenoCommandStream.md 9.3, 10.5, 10.7, 10.10 and 17.4: every
// sequence is compared dword for dword with a stream written out by hand from the document's step lists (headers from the PM4 encoders, which
// AdrenoCsPm4Test checks against the worked examples). Register offsets that belong to the per-generation documents (RBBM_PERFCTR_CP(0), the
// performance-counter SRAM registers, CP_CONTEXT_SWITCH_SAVE_ADDR) are test values here. Also: the skipping rules and the CP_WHERE_AM_I cadence, the
// postamble, the preemption records and SMMU-info block, conditional packets, failure on bad arguments and on memory running out at every
// allocation, the ring schedule (sequence numbers, 8 in flight, retiring, contexts, priorities) and several threads on it.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

using namespace hardware;
using namespace hardware::adreno_cs;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kSramCmd = 0x8e0, kSramStatus = 0x8e1, kSliceSramCmd = 0x8e2, kPerfCp0 = 0x400, kSaveAddr = 0x83e;
constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

struct Mem {
  alignas(8) uint8_t bytes[kMemptrsBytes] = {};
  Memptrs memptrs;
  explicit Mem(uint64_t gpu) { (void)memptrs.attach(ByteView(bytes, kMemptrsBytes), gpu); }
};

std::vector<uint32_t> to_vector(const List<uint32_t>& list) {
  std::vector<uint32_t> v;
  for (uint64_t i = 0; i < list.count(); ++i) v.push_back(list[i]);
  return v;
}

bool same(const List<uint32_t>& got, const std::vector<uint32_t>& want, int line) {
  const std::vector<uint32_t> g = to_vector(got);
  if (g == want) return true;
  printf("  stream mismatch (line %d): got %zu dwords, want %zu\n", line, g.size(), want.size());
  for (size_t i = 0; i < g.size() || i < want.size(); ++i) {
    const unsigned long long a = i < g.size() ? g[i] : 0xDEADull, b = i < want.size() ? want[i] : 0xDEADull;
    if (a != b) {
      printf("  first difference at %zu: 0x%llx vs 0x%llx\n", i, a, b);
      break;
    }
  }
  return false;
}
#define SAME(got, ...) CHECK(same(got, std::vector<uint32_t>(__VA_ARGS__), __LINE__))

void append(std::vector<uint32_t>& v, std::initializer_list<uint32_t> words) { v.insert(v.end(), words.begin(), words.end()); }

// --- 9.3 ---

std::vector<uint32_t> expected_switch_tail(uint64_t m, uint64_t ttbr, uint32_t ctx, bool threads, bool a6xx) {
  std::vector<uint32_t> v;
  append(v, {pkt7(op::kCpSmmuTableUpdate, 4), lo(ttbr), hi(ttbr) & 0xFFFF, 0, 0});
  append(v, {pkt7(op::kCpMemWrite, 5), lo(m + 2064), hi(m + 2064), lo(ttbr), hi(ttbr), ctx});
  if (threads) append(v, {pkt7(op::kCpThreadControl, 1), 0x80000001});
  append(v, {pkt7(op::kCpEventWrite, 1), 0x31});
  append(v, {pkt7(op::kCpWaitRegMem, 6), 3, kSramStatus, 0, 1, 1, 0});
  if (a6xx) append(v, {pkt7(op::kCpSetProtectedMode, 1), 1});
  return v;
}

void test_pagetable_switch() {
  DmaArena arena;
  const uint64_t m = 0xFFFF'0000'0010'0000ull;
  Mem mem(m);
  PageTableSwitch p;
  p.memptrs = &mem.memptrs;
  p.ttbr0 = 0x8'1234'5000ull;
  p.context_seqno = 42;
  p.submit_seqno = 100;
  p.perfctr_sram_init_cmd = kSramCmd;
  p.perfctr_sram_init_status = kSramStatus;
  p.slice_perfctr_sram_init_cmd = kSliceSramCmd;
  {  // A6xx (Linux)
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A6xx, s);
    p.generation = Generation::A6xx;
    p.has_apriv = true;
    emit_pagetable_switch(w, p);
    CHECK(w.ok());
    std::vector<uint32_t> want = {pkt7(op::kCpSetProtectedMode, 1), 0, pkt4(kSramCmd, 1), 1};
    const auto tail = expected_switch_tail(m, p.ttbr0, 42, false, true);
    want.insert(want.end(), tail.begin(), tail.end());
    SAME(s, want);
  }
  {  // A7xx
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A7xx, s);
    p.generation = Generation::A7xx;
    emit_pagetable_switch(w, p);
    std::vector<uint32_t> want = {pkt7(op::kCpWaitTimestamp, 4), 0, lo(m + 4), hi(m + 4), 99,
                                  pkt7(op::kCpThreadControl, 1), 0x80000003,
                                  pkt7(op::kCpResetContextState, 1), 0xF,
                                  pkt7(op::kCpThreadControl, 1), 0x80000003,
                                  pkt7(op::kCpEventWrite, 1), 0x26,
                                  pkt7(op::kCpThreadControl, 1), 0x80000001,
                                  pkt4(kSramCmd, 1), 1};
    const auto tail = expected_switch_tail(m, p.ttbr0, 42, true, false);
    want.insert(want.end(), tail.begin(), tail.end());
    SAME(s, want);
  }
  {  // A8xx: both SRAM registers
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A8xx, s);
    p.generation = Generation::A8xx;
    emit_pagetable_switch(w, p);
    const auto v = to_vector(s);
    CHECK(w.ok() && v.size() > 20 && v[15] == pkt4(kSramCmd, 1) && v[16] == 1 && v[17] == pkt4(kSliceSramCmd, 1) && v[18] == 1);
    p.slice_perfctr_sram_init_cmd = kNoRegister;
    List<uint32_t> bad(arena);
    StreamWriter wb(Generation::A8xx, bad);
    emit_pagetable_switch(wb, p);
    CHECK(wb.error() == WriterError::BadArgument && bad.count() == 0);
    p.slice_perfctr_sram_init_cmd = kSliceSramCmd;
  }
  {  // System profiling: steps 2 and 7 skipped. The 3-dword form with ASID.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A6xx, s);
    p.generation = Generation::A6xx;
    p.sysprof = true;
    p.form = TableUpdateForm::Kgsl3;
    p.asid = 3;
    emit_pagetable_switch(w, p);
    const uint64_t ttbr = p.ttbr0 | 3ull << 48;
    SAME(s, {pkt7(op::kCpSmmuTableUpdate, 3), lo(ttbr), hi(ttbr), 42, pkt7(op::kCpMemWrite, 5), lo(m + 2064), hi(m + 2064), lo(ttbr), hi(ttbr), 42,
             pkt7(op::kCpEventWrite, 1), 0x31});
    p.sysprof = false;
    p.asid = 0;
  }
  {  // 9.3.1: A6xx without APRIV, vendor form: privileged CP accesses around the record write.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A6xx, s);
    p.has_apriv = false;
    emit_pagetable_switch(w, p);
    SAME(s, {pkt7(op::kCpSmmuTableUpdate, 3), lo(p.ttbr0), hi(p.ttbr0), 42, pkt7(op::kCpWaitForIdle, 0), pkt7(op::kCpWaitForMe, 0), pkt4(0x840, 1), 1,
             pkt7(op::kCpMemWrite, 5), lo(m + 2064), hi(m + 2064), lo(p.ttbr0), hi(p.ttbr0), 42, pkt7(op::kCpWaitForIdle, 0),
             pkt7(op::kCpWaitForMe, 0), pkt4(0x840, 1), 0});
  }
  {  // 9.3.1 on A5xx (CP_CNTL 0x831).
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A5xx, s);
    p.generation = Generation::A5xx;
    emit_pagetable_switch(w, p);
    const auto v = to_vector(s);
    CHECK(w.ok() && v[0] == pkt7(op::kCpSmmuTableUpdate, 3) && v[6] == pkt4(0x831, 1) && v[7] == 1 && v.back() == 0);
    // With APRIV no waits and no register writes.
    List<uint32_t> s2(arena);
    StreamWriter w2(Generation::A5xx, s2);
    p.has_apriv = true;
    emit_pagetable_switch(w2, p);
    CHECK(s2.count() == 4 + 6);
    p.has_apriv = false;
  }
  {  // Refused: below A5xx, generation mismatch, no memptrs, missing registers.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A4xx, s);
    p.generation = Generation::A4xx;
    emit_pagetable_switch(w, p);
    CHECK(!w.ok() && s.count() == 0);
    List<uint32_t> s2(arena);
    StreamWriter w2(Generation::A7xx, s2);
    p.generation = Generation::A6xx;
    emit_pagetable_switch(w2, p);
    CHECK(w2.error() == WriterError::BadArgument);
    List<uint32_t> s3(arena);
    StreamWriter w3(Generation::A7xx, s3);
    p.generation = Generation::A7xx;
    p.form = TableUpdateForm::Linux4;
    p.perfctr_sram_init_status = kNoRegister;
    emit_pagetable_switch(w3, p);
    CHECK(w3.error() == WriterError::BadArgument && s3.count() == 0);
    p.perfctr_sram_init_status = kSramStatus;
    PageTableSwitch empty;
    List<uint32_t> s4(arena);
    StreamWriter w4(Generation::A6xx, s4);
    emit_pagetable_switch(w4, empty);
    CHECK(w4.error() == WriterError::BadArgument);
  }
}

void test_legacy_switch() {
  DmaArena arena;
  LegacySmmuSwitch p;
  p.nop_ib_address = 0x10'0000;
  p.default_ttbr0 = 0x0000'FF00'0000'0007ull | (0x55ull << 5);
  p.table = 0x00'8765'4000ull;
  p.write_high = true;
  const uint32_t bank = 0xa000 / 4;
  const uint64_t ttbr0 = (p.default_ttbr0 & ~kLegacyTtbr0TableMask) | p.table;
  {  // A3xx
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A3xx, s);
    p.generation = Generation::A3xx;
    emit_legacy_smmu_switch(w, p);
    CHECK(w.ok());
    SAME(s, {pkt3(op::kCpWaitForMe, 1), 0, pkt3(op::kCpIndirectBufferPfe, 2), 0x10'0000, 2, pkt3(op::kCpWaitForIdle, 1), 0, pkt3(op::kCpWaitForIdle, 1), 0,
             pkt3(op::kCpWaitForMe, 1), 0,
             pkt3(op::kCpWaitRegEq, 4), 0x1f5, 1, 0xFFFFFFFF, 0xf,
             pkt3(op::kCpRegRmw, 3), 0x3800, ~1u, 1, pkt3(op::kCpWaitRegEq, 4), 0x3801, 1, 0xFFFFFFFF, 0xf,
             pkt3(op::kCpRegWrNoCtxt, 2), bank + 8, lo(ttbr0), pkt3(op::kCpRegWrNoCtxt, 2), bank + 9, hi(ttbr0),
             pkt3(op::kCpRegRmw, 3), 0x3800, ~1u, 0, pkt3(op::kCpWaitForMe, 1), 0,
             pkt3(op::kCpRegWrNoCtxt, 2), bank + 0x186, 1, pkt3(op::kCpRegWrNoCtxt, 2), bank + 0x1fc, 0,
             pkt3(op::kCpWaitRegEq, 4), bank + 0x1fd, 0, 1, 0xf, pkt3(op::kCpWaitForMe, 1), 0,
             pkt3(op::kCpWaitForIdle, 1), 0, pkt3(op::kCpWaitForMe, 1), 0, pkt3(op::kCpInvalidateState, 1), 0x7fff});
  }
  {  // A4xx: CP_CNTL around it, CP_WAIT_REG_MEM + protected mode off, CP_WIDE_REG_WRITE, bank 1 of a window at 0x48000, low word only.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A4xx, s);
    p.generation = Generation::A4xx;
    p.window_base_bytes = 0x48000;
    p.context_bank = 1;
    p.write_high = false;
    emit_legacy_smmu_switch(w, p);
    CHECK(w.ok());
    const uint32_t b4 = (0x48000 + 0x1000) / 4;
    SAME(s, {pkt3(op::kCpWaitForIdle, 1), 0, pkt3(op::kCpWaitForMe, 1), 0, pkt0(0x22c, 1), 1,
             pkt3(op::kCpWaitForMe, 1), 0, pkt3(op::kCpIndirectBufferPfe, 2), 0x10'0000, 2, pkt3(op::kCpWaitForIdle, 1), 0, pkt3(op::kCpWaitForIdle, 1), 0,
             pkt3(op::kCpWaitRegMem, 5), 3, 0x4d2, 1, 0xFFFFFFFF, 0xf, pkt3(op::kCpSetProtectedMode, 1), 0,
             pkt3(op::kCpRegRmw, 3), 0x3800, ~1u, 1, pkt3(op::kCpWaitRegMem, 5), 3, 0x3801, 1, 0xFFFFFFFF, 0xf, pkt3(op::kCpSetProtectedMode, 1), 0,
             pkt3(op::kCpWideRegWrite, 2), b4 + 8, lo(ttbr0),
             pkt3(op::kCpRegRmw, 3), 0x3800, ~1u, 0, pkt3(op::kCpWaitForMe, 1), 0,
             pkt3(op::kCpWideRegWrite, 2), b4 + 0x186, 1, pkt3(op::kCpWideRegWrite, 2), b4 + 0x1fc, 0,
             pkt3(op::kCpWaitRegMem, 5), 3, b4 + 0x1fd, 0, 1, 0xf, pkt3(op::kCpSetProtectedMode, 1), 0, pkt3(op::kCpWaitForMe, 1), 0,
             pkt3(op::kCpWaitForIdle, 1), 0, pkt3(op::kCpInvalidateState, 1), 0x7fff,
             pkt3(op::kCpWaitForIdle, 1), 0, pkt3(op::kCpWaitForMe, 1), 0, pkt0(0x22c, 1), 0});
  }
  {  // Refused on A5xx, and without the NOP buffer.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A5xx, s);
    p.generation = Generation::A5xx;
    emit_legacy_smmu_switch(w, p);
    CHECK(!w.ok());
    List<uint32_t> s2(arena);
    StreamWriter w2(Generation::A3xx, s2);
    p.generation = Generation::A3xx;
    p.nop_ib_address = 0;
    emit_legacy_smmu_switch(w2, p);
    CHECK(w2.error() == WriterError::BadArgument && s2.count() == 0);
  }
}

// --- 10.5 ---

void test_submit_a3xx() {
  DmaArena arena;
  Mem mem(0x20'0000);
  const SubmitCmd cmds[] = {{0x1000, 16, CmdType::Buffer}, {0x2000, 4, CmdType::IbTarget}, {0x3000, 8, CmdType::ContextRestore}};
  SubmitParams p;
  p.generation = Generation::A3xx;
  p.memptrs = &mem.memptrs;
  p.seqno = 77;
  p.cmds = ArrayView<const SubmitCmd>(cmds, 3);
  p.same_context = true;
  List<uint32_t> s(arena);
  StreamWriter w(Generation::A3xx, s);
  const SubmitEmitted e = emit_submit(w, p);
  CHECK(w.ok() && !e.where_am_i_on_flush && !e.check_preemption);
  SAME(s, {pkt3(op::kCpIndirectBufferPfd, 2), 0x1000, 16, kPkt2, pkt0(0x57a, 1), 77, pkt3(op::kCpEventWrite, 1), 7, pkt3(op::kCpWaitForIdle, 1), 0,
           pkt3(op::kCpEventWrite, 3), 4u | 0x80000000u, 0x20'0004, 77});
  // Another context ran last: the context-restore buffer is called. A2xx: no filler, no HLSQ_FLUSH.
  p.same_context = false;
  p.generation = Generation::A2xx;
  List<uint32_t> s2(arena);
  StreamWriter w2(Generation::A2xx, s2);
  (void)emit_submit(w2, p);
  SAME(s2, {pkt3(op::kCpIndirectBufferPfd, 2), 0x1000, 16, pkt3(op::kCpIndirectBufferPfd, 2), 0x3000, 8, pkt0(0x57a, 1), 77, pkt3(op::kCpWaitForIdle, 1), 0,
            pkt3(op::kCpEventWrite, 3), 4u | 0x80000000u, 0x20'0004, 77});
  CHECK(cmd_is_called(CmdType::Buffer, true) && !cmd_is_called(CmdType::IbTarget, false) && cmd_is_called(CmdType::ContextRestore, false) &&
        !cmd_is_called(CmdType::ContextRestore, true));
}

void test_submit_a5xx() {
  DmaArena arena;
  const uint64_t m = 0x1'0000'0000ull;
  Mem mem(m);
  const SubmitCmd cmds[] = {{0x4'0000'1000ull, 32, CmdType::Buffer}};
  SubmitParams p;
  p.generation = Generation::A5xx;
  p.memptrs = &mem.memptrs;
  p.seqno = 5;
  p.cmds = ArrayView<const SubmitCmd>(cmds, 1);
  p.context_switch_save_addr = kSaveAddr;
  p.preempt_record = 0x2'0000'0000ull;
  p.firmware_where_am_i = true;
  p.rptr_shadow = m;
  List<uint32_t> s(arena);
  StreamWriter w(Generation::A5xx, s);
  const SubmitEmitted e = emit_submit(w, p);
  CHECK(w.ok() && !e.where_am_i_on_flush && e.check_preemption);
  SAME(s, {pkt7(op::kCpPreemptEnableGlobal, 1), 2, pkt7(op::kCpSetProtectedMode, 1), 0, pkt4(kSaveAddr, 2), 0, 2, pkt7(op::kCpSetProtectedMode, 1), 1,
           pkt7(op::kCpPreemptEnableLocal, 1), 0, pkt7(op::kCpYieldEnable, 1), 2, pkt7(op::kCpIndirectBuffer, 3), 0x1000, 4, 32,
           pkt7(op::kCpSetRenderMode, 5), 0, 0, 0, 0, 0, pkt7(op::kCpYieldEnable, 1), 1, pkt4(0xb7a, 1), 5,
           pkt7(op::kCpEventWrite, 4), 4u | 0x80000000u, lo(m + 4), hi(m + 4), 5, pkt7(op::kCpContextSwitchYield, 4), 0, 0, 1, 1});
  p.context_switch_save_addr = kNoRegister;
  List<uint32_t> s2(arena);
  StreamWriter w2(Generation::A5xx, s2);
  (void)emit_submit(w2, p);
  CHECK(w2.error() == WriterError::BadArgument && s2.count() == 0);
}

void test_submit_a6xx() {
  DmaArena arena;
  const uint64_t m = 0xFFFF'0000'0000'2000ull;
  Mem mem(m);
  PageTableSwitch pt;
  pt.generation = Generation::A6xx;
  pt.has_apriv = true;
  pt.memptrs = &mem.memptrs;
  pt.ttbr0 = 0x1000;
  pt.context_seqno = 9;
  pt.perfctr_sram_init_cmd = kSramCmd;
  pt.perfctr_sram_init_status = kSramStatus;
  const SubmitCmd cmds[] = {{0x5'0000'0000ull, 100, CmdType::Buffer}};
  SubmitParams p;
  p.generation = Generation::A6xx;
  p.has_apriv = true;
  p.memptrs = &mem.memptrs;
  p.seqno = 65;   // stats slot 1
  p.cmds = ArrayView<const SubmitCmd>(cmds, 1);
  p.perfctr_cp0 = kPerfCp0;
  p.pagetable = &pt;
  p.same_context = true;
  List<uint32_t> s(arena);
  StreamWriter w(Generation::A6xx, s);
  const SubmitEmitted e = emit_submit(w, p);
  CHECK(w.ok() && !e.where_am_i_on_flush && !e.check_preemption);
  const uint64_t stats = m + 16 + 32;
  auto reg_to_mem = [](uint32_t reg, uint64_t a) { return std::vector<uint32_t>{pkt7(op::kCpRegToMem, 3), reg | (2u << 18) | (1u << 30), lo(a), hi(a)}; };
  std::vector<uint32_t> want;
  for (auto part : {reg_to_mem(kPerfCp0, stats), reg_to_mem(0x982, stats + 16)}) want.insert(want.end(), part.begin(), part.end());
  append(want, {pkt7(op::kCpEventWrite, 1), 0x18, pkt7(op::kCpEventWrite, 1), 0x19, pkt7(op::kCpIndirectBuffer, 3), 0, 5, 100});
  for (auto part : {reg_to_mem(kPerfCp0, stats + 8), reg_to_mem(0x982, stats + 24)}) want.insert(want.end(), part.begin(), part.end());
  append(want, {pkt4(0x885, 1), 65, pkt7(op::kCpEventWrite, 4), 4u | 0x80000000u, lo(m + 4), hi(m + 4), 65});
  SAME(s, want);
  // A new context: the switch comes first.
  p.same_context = false;
  List<uint32_t> s2(arena);
  StreamWriter w2(Generation::A6xx, s2);
  (void)emit_submit(w2, p);
  CHECK(w2.ok() && s2.count() == want.size() + 4 + 5 + 6 + 2 + 7 + 2 && s2[0] == pkt7(op::kCpSetProtectedMode, 1));
  // Without APRIV but with CP_WHERE_AM_I firmware: one after every 32 IBs, and one at the flush.
  std::vector<SubmitCmd> many(65, SubmitCmd{0x6000, 4, CmdType::Buffer});
  p.cmds = ArrayView<const SubmitCmd>(many.data(), many.size());
  p.has_apriv = false;
  p.firmware_where_am_i = true;
  p.rptr_shadow = 0x7000;
  p.same_context = true;
  List<uint32_t> s3(arena);
  StreamWriter w3(Generation::A6xx, s3);
  const SubmitEmitted e3 = emit_submit(w3, p);
  CHECK(w3.ok() && e3.where_am_i_on_flush);
  const auto v = to_vector(s3);
  uint32_t ibs = 0, where = 0;
  bool cadence = true;
  for (size_t i = 0; i < v.size(); ++i) {
    if (v[i] == pkt7(op::kCpIndirectBuffer, 3)) ++ibs;
    if (v[i] == pkt7(op::kCpWhereAmI, 2)) {
      ++where;
      cadence = cadence && ibs % 32 == 0 && v[i + 1] == 0x7000;
    }
  }
  CHECK(ibs == 65 && where == 2 && cadence);
  // Bad command buffers, missing stats register.
  const SubmitCmd odd[] = {{0x6002, 4, CmdType::Buffer}};
  p.cmds = ArrayView<const SubmitCmd>(odd, 1);
  List<uint32_t> s4(arena);
  StreamWriter w4(Generation::A6xx, s4);
  (void)emit_submit(w4, p);
  CHECK(w4.error() == WriterError::BadArgument && s4.count() == 0);
  const SubmitCmd empty[] = {{0x6000, 0, CmdType::Buffer}};
  p.cmds = ArrayView<const SubmitCmd>(empty, 1);
  List<uint32_t> s5(arena);
  StreamWriter w5(Generation::A6xx, s5);
  (void)emit_submit(w5, p);
  CHECK(w5.error() == WriterError::BadArgument);
  p.cmds = ArrayView<const SubmitCmd>(cmds, 1);
  p.perfctr_cp0 = kNoRegister;
  List<uint32_t> s6(arena);
  StreamWriter w6(Generation::A6xx, s6);
  (void)emit_submit(w6, p);
  CHECK(w6.error() == WriterError::BadArgument);
}

void test_submit_a7xx() {
  DmaArena arena;
  const uint64_t m = 0xFFFF'0000'0000'4000ull;
  Mem mem(m);
  const SubmitCmd cmds[] = {{0x5'0000'0000ull, 100, CmdType::Buffer}, {0x5'0000'1000ull, 10, CmdType::IbTarget}};
  SubmitParams p;
  p.generation = Generation::A7xx;
  p.has_apriv = true;
  p.memptrs = &mem.memptrs;
  p.seqno = 3;
  p.cmds = ArrayView<const SubmitCmd>(cmds, 2);
  p.perfctr_cp0 = kPerfCp0;
  p.same_context = true;
  p.ring_count = 4;
  p.preempt_record = 0xFFFF'0000'0100'0000ull;
  p.kernel_postamble = 0xFFFF'0000'0200'0000ull;
  p.allow_preempt = true;
  List<uint32_t> s(arena);
  StreamWriter w(Generation::A7xx, s);
  const SubmitEmitted e = emit_submit(w, p);
  CHECK(w.ok() && e.check_preemption && !e.where_am_i_on_flush);
  const uint64_t stats = m + 16 + 3 * 32;
  auto reg_to_mem = [](uint32_t reg, uint64_t a) { return std::vector<uint32_t>{pkt7(op::kCpRegToMem, 3), reg | (2u << 18) | (1u << 30), lo(a), hi(a)}; };
  std::vector<uint32_t> want = {pkt7(op::kCpThreadControl, 1), 0x80000001,
                                pkt7(op::kCpSetPseudoReg, 12), 0, 0, 0, 1, lo(p.preempt_record), hi(p.preempt_record), 3, 0, 0, 4, 0, 0,
                                pkt7(op::kCpSetAmble, 3), lo(p.kernel_postamble), hi(p.kernel_postamble), 11u | (3u << 20)};
  for (auto part : {reg_to_mem(kPerfCp0, stats), reg_to_mem(0x982, stats + 16)}) want.insert(want.end(), part.begin(), part.end());
  append(want, {pkt7(op::kCpThreadControl, 1), 3, pkt7(op::kCpSetMarker, 1), 0x101, pkt7(op::kCpSetMarker, 1), 0xd,
                pkt7(op::kCpIndirectBuffer, 3), 0, 5, 100, pkt7(op::kCpSetMarker, 1), 0xe});
  for (auto part : {reg_to_mem(kPerfCp0, stats + 8), reg_to_mem(0x982, stats + 24)}) want.insert(want.end(), part.begin(), part.end());
  append(want, {pkt4(0x885, 1), 3,
                pkt7(op::kCpThreadControl, 1), 1, pkt7(op::kCpEventWrite, 1), 0x18, pkt7(op::kCpEventWrite, 1), 0x19,
                pkt7(op::kCpThreadControl, 1), 2, pkt7(op::kCpEventWrite7, 4), 0x31u | (1u << 27), lo(m + 12), hi(m + 12), 3,
                pkt7(op::kCpThreadControl, 1), 1, pkt7(op::kCpWaitTimestamp, 4), 0, lo(m + 12), hi(m + 12), 3,
                pkt7(op::kCpEventWrite7, 4), 0x31u | (1u << 27) | (1u << 31), lo(m + 4), hi(m + 4), 3,
                pkt7(op::kCpThreadControl, 1), 3, pkt7(op::kCpSetMarker, 1), 0x100,
                pkt7(op::kCpContextSwitchYield, 4), 0, 0, 1, 0});
  SAME(s, want);
  // One ring, no preemption flag: no pseudo registers, no list markers, no yield.
  p.ring_count = 1;
  p.allow_preempt = false;
  List<uint32_t> s2(arena);
  StreamWriter w2(Generation::A7xx, s2);
  const SubmitEmitted e2 = emit_submit(w2, p);
  CHECK(w2.ok() && !e2.check_preemption && s2.count() == want.size() - 17 - 4 - 5);
  // A8xx uses CP_SCRATCH_GLOBAL(2) and its own always-on register.
  p.generation = Generation::A8xx;
  List<uint32_t> s3(arena);
  StreamWriter w3(Generation::A8xx, s3);
  (void)emit_submit(w3, p);
  const auto v = to_vector(s3);
  bool scratch = false, always_on = false;
  for (size_t i = 0; i + 1 < v.size(); ++i) {
    scratch = scratch || (v[i] == pkt4(0x82c, 1) && v[i + 1] == 3);
    always_on = always_on || (v[i] == pkt7(op::kCpRegToMem, 3) && (v[i + 1] & 0x3FFFF) == 0x8e9);
  }
  CHECK(w3.ok() && scratch && always_on);
  // Several rings without a postamble: refused.
  p.generation = Generation::A7xx;
  p.ring_count = 2;
  p.kernel_postamble = 0;
  List<uint32_t> s4(arena);
  StreamWriter w4(Generation::A7xx, s4);
  (void)emit_submit(w4, p);
  CHECK(w4.error() == WriterError::BadArgument);
}

void test_out_of_memory() {
  const uint64_t m = 0xFFFF'0000'0000'4000ull;
  Mem mem(m);
  const SubmitCmd cmds[] = {{0x5'0000'0000ull, 100, CmdType::Buffer}};
  SubmitParams p;
  p.generation = Generation::A7xx;
  p.memptrs = &mem.memptrs;
  p.seqno = 3;
  p.cmds = ArrayView<const SubmitCmd>(cmds, 1);
  p.perfctr_cp0 = kPerfCp0;
  p.ring_count = 4;
  p.preempt_record = 0x1000;
  p.kernel_postamble = 0x2000;
  for (uint32_t n = 0;; ++n) {
    DmaArena arena;
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A7xx, s);
    arena.fail_after(n);
    (void)emit_submit(w, p);
    if (w.ok()) {
      CHECK(n > 0);
      break;
    }
    CHECK(w.error() == WriterError::OutOfMemory);
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
}

void test_postamble_and_records() {
  uint32_t post[kKernelPostambleDwords];
  CHECK(build_kernel_postamble(kSramCmd, kSramStatus, false, post));
  const uint32_t want[] = {pkt7(op::kCpRegRmw, 3), kSramCmd, 0, 1, pkt7(op::kCpWaitRegMem, 6), 3, kSramStatus, 0, 1, 1, 0};
  CHECK(memcmp(post, want, sizeof(want)) == 0);
  CHECK(build_kernel_postamble(kSramCmd, kSramStatus, true, post) && post[0] == pkt7(op::kCpNop, 10) && post[1] == kSramCmd);
  CHECK(!build_kernel_postamble(kNoRegister, kSramStatus, false, post) && !build_kernel_postamble(kSramCmd, 0x40000, false, post));
  // Sizes (10.10).
  CHECK(preempt_buffer_bytes(Generation::A4xx, 0, 0) == 0);
  CHECK(preempt_buffer_bytes(Generation::A5xx, 0x05030000, 0) == 64 * 1024 + 64);
  CHECK(preempt_buffer_bytes(Generation::A7xx, 0x07030001, 0) == 2860ull * 1024 + 64);
  CHECK(preempt_buffer_bytes(Generation::A7xx, 0x43050a01, 0) == 4192ull * 1024 + 64);
  CHECK(preempt_buffer_bytes(Generation::A8xx, 0x44070001, 0) == 23088ull * 1024 + 64);
  CHECK(preempt_buffer_bytes(Generation::A8xx, 0x44070001, 1000 * 1024) == 1000 * 1024 + 64);
  CHECK(preempt_buffer_bytes(Generation::A6xx, 0x06030001, 0) == 4192ull * 1024 + 64);
  // Record headers, little-endian.
  std::vector<uint8_t> record(128, 0xEE);
  PreemptRecordInit init;
  init.cntl = 0x0800020c;
  init.rptr_shadow = 0x1122'3344'5566'7788ull;
  init.ring_base = 0xFFFF'0000'0001'0000ull;
  init.counter = 0xAAAA'BBBB'CCCC'DDDDull;
  init.bv_rptr_shadow = 0x0102'0304'0506'0708ull;
  auto r32 = [&](size_t o) { return uint32_t(record[o]) | uint32_t(record[o + 1]) << 8 | uint32_t(record[o + 2]) << 16 | uint32_t(record[o + 3]) << 24; };
  auto r64 = [&](size_t o) { return uint64_t(r32(o)) | uint64_t(r32(o + 4)) << 32; };
  CHECK(write_preempt_record(Generation::A5xx, ByteView(record.data(), record.size()), init));
  CHECK(r32(0) == 0x27C4BAFC && r32(4) == 0 && r32(8) == 0 && r32(12) == 0x0800020c && r32(16) == 0 && r32(20) == 0 && r64(24) == init.rptr_shadow &&
        r64(32) == init.ring_base && r64(40) == init.counter && r32(48) == 0 && record[127] == 0);
  CHECK(write_preempt_record(Generation::A7xx, ByteView(record.data(), record.size()), init));
  CHECK(r32(0) == 0xAE399D6E && r32(16) == 0x0800020c && r32(20) == 0 && r32(28) == 0 && r64(32) == init.rptr_shadow && r64(40) == init.ring_base &&
        r64(48) == init.counter && r64(56) == init.bv_rptr_shadow);
  CHECK(!write_preempt_record(Generation::A7xx, ByteView(record.data(), 63), init));
  CHECK(!write_preempt_record(Generation::A5xx, ByteView(record.data(), 47), init));
  CHECK(!write_preempt_record(Generation::A4xx, ByteView(record.data(), 128), init));
  CHECK(write_smmu_info(ByteView(record.data(), 28), 0xFFFF'1234'5678'9000ull, kSmmuInfoInitialAsid, 0));
  CHECK(r32(0) == 0x241350d5 && r32(4) == 0 && r64(8) == 0xFFFF'1234'5678'9000ull && r32(16) == 0xdecafbad && r32(20) == 0 && r32(24) == 0);
  CHECK(!write_smmu_info(ByteView(record.data(), 27), 0, 0, 0));
  // Preemption start (7 step 10).
  DmaArena arena;
  List<uint32_t> s(arena);
  StreamWriter w(Generation::A7xx, s);
  PreemptStart start;
  start.preempt_record = 0x1000;
  start.kernel_postamble = 0x2000;
  emit_preemption_start(w, start);
  SAME(s, {pkt7(op::kCpSetProtectedMode, 1), 0, pkt7(op::kCpSetPseudoReg, 12), 0, 0, 0, 1, 0x1000, 0, 3, 0, 0, 4, 0, 0, pkt7(op::kCpSetAmble, 3), 0x2000, 0,
           11u | (3u << 20), pkt7(op::kCpContextSwitchYield, 4), 0, 0, 1, 0});
  // A6xx: pseudo registers, no amble.
  List<uint32_t> s2(arena);
  StreamWriter w2(Generation::A6xx, s2);
  start.generation = Generation::A6xx;
  start.kernel_postamble = 0;
  emit_preemption_start(w2, start);
  CHECK(w2.ok() && s2.count() == 2 + 13 + 5);
  List<uint32_t> s3(arena);
  StreamWriter w3(Generation::A5xx, s3);
  start.generation = Generation::A5xx;
  emit_preemption_start(w3, start);
  CHECK(!w3.ok());
}

void test_conditional_packets() {
  DmaArena arena;
  List<uint32_t> s(arena);
  StreamWriter w(Generation::A7xx, s);
  cond_exec(w, 0x1'0000'1000ull, 0x2'0000'2000ull, 7, 12);
  cond_reg_exec_predicate(w, 3, 9);
  cond_reg_exec_compare(w, 0x100, 0x200, 4);
  cond_reg_exec_render_mode(w, true, false, true, 6);
  cond_reg_exec_thread(w, kThreadBv, 5);
  reg_test(w, 0x123, 7);
  cond_write(w, Compare::GreaterEqual, false, 0x0c00, 0x400 - 64, 0xFFFFFFFF, 0x3'0000'0000ull, 0x441);
  set_amble(w, 0x5000, 20, 2);
  const PseudoReg regs[] = {{8, 0x1'0000'0000ull}, {9, 0x20}};
  set_pseudo_regs(w, ArrayView<const PseudoReg>(regs, 2));
  CHECK(w.ok());
  SAME(s, {pkt7(op::kCpCondExec, 6), 0x1000, 1, 0x2000, 2, 7, 12,
           pkt7(op::kCpCondRegExec, 2), (3u << 18) | (1u << 28), 9,
           pkt7(op::kCpCondRegExec, 3), 0x100 | (2u << 28), 0x200, 4,
           pkt7(op::kCpCondRegExec, 2), (1u << 25) | (1u << 27) | (3u << 28), 6,
           pkt7(op::kCpCondRegExec, 2), (1u << 25) | (5u << 28), 5,
           pkt7(op::kCpRegTest, 1), 0x123 | (7u << 20),
           pkt7(op::kCpCondWrite5, 8), 5 | (1u << 8), 0x0c00, 0, 0x400 - 64, 0xFFFFFFFF, 0, 3, 0x441,
           pkt7(op::kCpSetAmble, 3), 0x5000, 0, 20 | (2u << 20),
           pkt7(op::kCpSetPseudoReg, 6), 8, 0, 1, 9, 0x20, 0});
  // A3xx forms.
  List<uint32_t> s2(arena);
  StreamWriter w2(Generation::A3xx, s2);
  cond_exec_a3xx(w2, 0x1000, 0x1000, 1, 20);
  cond_write(w2, Compare::Equal, true, 0x2000, 1, 1, 0x3000, 5);
  cond_reg_exec_compare(w2, 0x57e, 0x57f, 30);
  SAME(s2, {pkt3(op::kCpCondExec, 4), 0x1000, 0x1000, 1, 20, pkt3(op::kCpCondWrite, 6), 3 | (1u << 4) | (1u << 8), 0x2000, 1, 1, 0x3000, 5,
            pkt3(op::kCpCondRegExec, 3), 0x57e | (2u << 28), 0x57f, 30});
  // A6xx wait.
  List<uint32_t> s3(arena);
  StreamWriter w3(Generation::A6xx, s3);
  wait_mem_gte(w3, 0x1'0000'0010ull, 99);
  SAME(s3, {pkt7(op::kCpWaitMemGte, 4), 0, 0x10, 1, 99});
  // Refusals: each leaves nothing behind and records the error.
  struct Case {
    Generation generation;
    void (*emit)(StreamWriter&);
  };
  const Case refused[] = {
      {Generation::A6xx, [](StreamWriter& o) { cond_reg_exec_thread(o, kThreadBr, 1); }},
      {Generation::A7xx, [](StreamWriter& o) { cond_reg_exec_thread(o, 0, 1); }},
      {Generation::A5xx, [](StreamWriter& o) { cond_reg_exec_render_mode(o, true, true, true, 1); }},
      {Generation::A7xx, [](StreamWriter& o) { wait_mem_gte(o, 0x10, 1); }},
      {Generation::A7xx, [](StreamWriter& o) { cond_exec(o, 0x2, 0, 0, 1); }},
      {Generation::A7xx, [](StreamWriter& o) { set_amble(o, 0x1000, 1u << 20, 0); }},
      {Generation::A7xx, [](StreamWriter& o) { set_amble(o, 0x1000, 1, 4); }},
      {Generation::A7xx, [](StreamWriter& o) { set_pseudo_regs(o, ArrayView<const PseudoReg>()); }},
      {Generation::A7xx, [](StreamWriter& o) { const PseudoReg r[] = {{0x800, 0}}; set_pseudo_regs(o, ArrayView<const PseudoReg>(r, 1)); }},
      {Generation::A3xx, [](StreamWriter& o) { cond_write(o, Compare::Equal, true, 0x1'0000'0000ull, 1, 1, 0x3000, 5); }},
      {Generation::A4xx, [](StreamWriter& o) { reg_test(o, 0x10, 1); }},
      {Generation::A2xx, [](StreamWriter& o) { cond_exec_a3xx(o, 0x10, 0x10, 1, 1); }},
      {Generation::A7xx, [](StreamWriter& o) { reg_test(o, 0x40000, 1); }},
  };
  for (const Case& c : refused) {
    List<uint32_t> out(arena);
    StreamWriter writer(c.generation, out);
    c.emit(writer);
    CHECK(!writer.ok() && out.count() == 0);
  }
}

void test_schedule() {
  AdrenoCsRingSchedule schedule(4);
  CHECK(schedule.rings() == 4 && AdrenoCsRingSchedule(9).rings() == kMaxRings && AdrenoCsRingSchedule(0).rings() == 1);
  uint32_t seqno = 0;
  for (uint32_t i = 1; i <= 8; ++i) CHECK(schedule.admit(1, 100 + i, &seqno) == AdrenoCsRingSchedule::Admit::Ok && seqno == i);
  CHECK(schedule.admit(1, 200, &seqno) == AdrenoCsRingSchedule::Admit::Full && schedule.inflight(1) == 8);
  CHECK(schedule.admit(4, 1, &seqno) == AdrenoCsRingSchedule::Admit::BadRing);
  uint64_t cookie = 0;
  CHECK(schedule.oldest(1, &cookie, &seqno) && cookie == 101 && seqno == 1);
  CHECK(!schedule.oldest(0, &cookie, &seqno));
  CHECK(schedule.ring_to_run(3) == 1);
  std::vector<std::pair<uint64_t, uint32_t>> done;
  CHECK(schedule.retire(1, 3, [&](uint64_t c, uint32_t s) { done.push_back({c, s}); }) == 3);
  CHECK(done.size() == 3 && done[0] == std::make_pair(uint64_t{101}, 1u) && done[2] == std::make_pair(uint64_t{103}, 3u));
  CHECK(schedule.inflight(1) == 5 && schedule.last_completed(1) == 3 && schedule.last_issued(1) == 8);
  CHECK(schedule.admit(1, 109, &seqno) == AdrenoCsRingSchedule::Admit::Ok && seqno == 9);
  CHECK(schedule.retire(1, 2, [&](uint64_t, uint32_t) {}) == 0);   // an older fence retires nothing
  CHECK(schedule.retire(1, 9, [&](uint64_t, uint32_t) {}) == 6 && schedule.inflight(1) == 0);
  CHECK(schedule.ring_to_run(3) == 3);
  CHECK(schedule.admit(2, 1, &seqno) == AdrenoCsRingSchedule::Admit::Ok && schedule.admit(0, 1, &seqno) == AdrenoCsRingSchedule::Admit::Ok);
  CHECK(schedule.ring_to_run(2) == 0);
  // Contexts: the first submit always switches, a repeat does not, a reset forgets.
  CHECK(!schedule.switch_context(0, 7) && schedule.switch_context(0, 7) && !schedule.switch_context(0, 8));
  schedule.forget_contexts();
  CHECK(!schedule.switch_context(0, 8) && !schedule.switch_context(0, 0) && !schedule.switch_context(0, 0));
  // Priorities (17.4).
  uint32_t ring = 0, sched = 0;
  CHECK(priority_to_ring(0, 4, &ring, &sched) && ring == 0 && sched == 0);
  CHECK(priority_to_ring(7, 4, &ring, &sched) && ring == 2 && sched == 1);
  CHECK(priority_to_ring(11, 4, &ring, &sched) && ring == 3 && sched == 2);
  CHECK(!priority_to_ring(12, 4, &ring, &sched) && !priority_to_ring(3, 1, &ring, &sched) && !priority_to_ring(0, 0, &ring, &sched));
  CHECK(default_priority(1) == 1 && default_priority(4) == 6 && default_priority(3) == 4);
}

void test_schedule_threads() {
  AdrenoCsRingSchedule schedule(2);
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> admitted{0}, retired{0};
  std::atomic<uint32_t> errors{0};
  std::vector<std::thread> submitters;
  for (int t = 0; t < 3; ++t) {
    submitters.emplace_back([&, t] {
      for (int i = 0; i < 2000; ++i) {
        uint32_t seqno = 0;
        const auto result = schedule.admit(t % 2, uint64_t(t) << 32 | uint32_t(i), &seqno);
        if (result == AdrenoCsRingSchedule::Admit::Ok) ++admitted;
        else if (result != AdrenoCsRingSchedule::Admit::Full) ++errors;
        else std::this_thread::yield();
      }
    });
  }
  std::thread retirer([&] {
    uint32_t last[2] = {0, 0};
    while (!stop) {
      for (uint32_t r = 0; r < 2; ++r) {
        const uint32_t issued = schedule.last_issued(r);
        retired += schedule.retire(r, issued, [&](uint64_t, uint32_t s) {
          if (fence_before(s, last[r]) || s == last[r]) ++errors;   // strictly in order
          last[r] = s;
        });
      }
    }
  });
  for (auto& t : submitters) t.join();
  stop = true;
  retirer.join();
  for (uint32_t r = 0; r < 2; ++r) retired += schedule.retire(r, schedule.last_issued(r), [](uint64_t, uint32_t) {});
  CHECK(errors == 0 && admitted == retired && schedule.inflight(0) == 0 && schedule.inflight(1) == 0);
}

}  // namespace

int main() {
  test_pagetable_switch();
  test_legacy_switch();
  test_submit_a3xx();
  test_submit_a5xx();
  test_submit_a6xx();
  test_submit_a7xx();
  test_out_of_memory();
  test_postamble_and_records();
  test_conditional_packets();
  test_schedule();
  test_schedule_threads();
  if (g_failed) {
    printf("AdrenoCsSubmitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoCsSubmitTest: all passed\n");
  return 0;
}
