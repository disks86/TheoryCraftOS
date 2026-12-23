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

// The command side of the Intel memory-and-submission unit (MemoryAndSubmission.md 10.1, 10.2, 10.2.1 and the Commands and CommandParser
// companions): the generated tables, every encoder in each generation's form with its failure paths, the ring buffer's space and wrap
// rules, ring-mode requests, the legacy MI_SET_CONTEXT sequence and the gen 6/7 semaphores. Expected dwords are written from the document.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandParserTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRing.hpp"

using namespace hardware::intel_mem;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

struct Buffer {
  explicit Buffer(uint32_t dwords) : data(dwords, 0xDEADBEEF), w(ArrayView<uint32_t>(data.data(), data.size())) {}
  std::vector<uint32_t> data;
  IntelMemCommandWriter w;
  bool is(std::vector<uint32_t> want) const {
    if (w.count() != want.size()) {
      printf("  count %llu, want %zu:", static_cast<unsigned long long>(w.count()), want.size());
      for (uint64_t i = 0; i < w.count(); ++i) printf(" %08x", data[i]);
      printf("\n");
      return false;
    }
    for (size_t i = 0; i < want.size(); ++i)
      if (data[i] != want[i]) {
        printf("  dword %zu: %08x, want %08x\n", i, data[i], want[i]);
        return false;
      }
    return true;
  }
};

void test_generated_tables() {
  // Spot checks of the Commands companion's values (MemoryAndSubmission.md 10.1: opcode << 23, length = dwords - 2).
  CHECK(cmd::kMiNoop == 0);
  CHECK(cmd::kMiBatchBufferStart == (0x31u << 23));
  CHECK(cmd::kMiBatchBufferStartGen8 == ((0x31u << 23) | 1));
  CHECK(cmd::kMiBatchBufferEnd == (0x0Au << 23));
  CHECK(cmd::kMiStoreDwordIndex == ((0x21u << 23) | 1));
  CHECK(cmd::kMiUserInterrupt == (0x02u << 23));
  CHECK(cmd::kMiSetContext == (0x18u << 23));
  CHECK(cmd::kMiSemaphoreMbox == ((0x16u << 23) | 1));
  CHECK(cmd::kMiSemaphoreWait == ((0x1Cu << 23) | 2) && cmd::kMiSemaphoreWaitToken == ((0x1Cu << 23) | 3));
  CHECK(cmd::kMiSemaphoreSadEqSdd == (4u << 12) && cmd::kMiSemaphorePoll == (1u << 15));
  CHECK(cmd::kMiFlushDw == ((0x26u << 23) | 1) && cmd::kMiInvalidateTlb == (1u << 18));
  CHECK(cmd::kMiStoreQwordImmGen8 == ((0x20u << 23) | 3 | (1u << 21)));
  CHECK(cmd::kMiLoadRegisterImmMaxRegs == 126);
  CHECK(cmd::kPipeControlCsStall == (1u << 20) && cmd::kPipeControlQwWrite == (1u << 14) && cmd::kPipeControlGlobalGttIvb == (1u << 24));
  CHECK(cmd::kXeMiLoadRegisterImm == (0x22u << 23) && cmd::kXeMiLrrDstCsMmio == (1u << 19) && cmd::kMiLrrSourceCsMmio == (1u << 18));
  CHECK(cmd::kXeMiSemaphoreWait == ((0x1Cu << 23) | 3));   // xe: 5 dwords
  CHECK(cmd::kXeCompareOpSadEqSdd == 4 && cmd::kXeMiSemwCompareOpMask == (7u << 12));
  CHECK(cmd::kXeMiFlushImmQw == 3 && cmd::kXeMiSdiLenDw == 0x3FF);
  CHECK(cmd::kXeInstrCmdType == 0xE0000000u);
  CHECK(cmd::kGeneratedCount > 250);

  // The command-parser companion: the table sizes, the masks, the sorted whitelists, a few rows.
  using namespace cmdparser;
  const CommandTable* tables[] = {&kGen7CommonCommandTable, &kGen7RenderCommandTable, &kHaswellRenderCommandTable, &kGen7VideoCommandTable,
                                  &kHaswellVideoEnhanceCommandTable, &kGen7BlitterCommandTable, &kHaswellBlitterCommandTable,
                                  &kGen9BlitterCommandTable};
  uint32_t rows = 0;
  for (const CommandTable* t : tables) {
    rows += t->count;
    for (uint32_t i = 0; i < t->count; ++i) {
      const Command& c = t->rows[i];
      CHECK((c.value & ~c.mask) == 0);
      CHECK((c.fixed_length == 0) != (c.length_mask == 0));
      CHECK(c.register_check == (c.action == Action::RegisterCheck || c.action == Action::RegisterAndFieldCheck));
      CHECK((c.field_count > 0) == (c.action == Action::FieldCheck || c.action == Action::RegisterAndFieldCheck));
    }
  }
  CHECK(rows == 89);
  CHECK(kGen7CommonCommandTable.count == 12);
  const Command& lri = kGen7CommonCommandTable.rows[8];
  CHECK(lri.value == 0x11000000 && lri.register_check && lri.register_dword == 1 && lri.register_mask == 0x007ffffc && lri.register_step == 2);
  const Command& bbs = kGen9BlitterCommandTable.rows[kGen9BlitterCommandTable.count - 1];
  CHECK(bbs.value == 0x18800000 && bbs.jump && bbs.field_count == 1 && bbs.fields[0].mask == 0x007fffff && bbs.fields[0].expected == 0x101);
  const RegisterTable* regs[] = {&kGen7RenderRegisterTable, &kHaswellRenderRegisterTable, &kGen7BlitterRegisterTable, &kGen9BlitterRegisterTable};
  uint32_t restricted = 0;
  for (const RegisterTable* t : regs)
    for (uint32_t i = 0; i < t->count; ++i) {
      if (i > 0) CHECK(t->rows[i - 1].offset < t->rows[i].offset);
      restricted += t->rows[i].restricted;
    }
  CHECK(restricted == 2);   // HSW_SCRATCH1 and HSW_ROW_CHICKEN3
  CHECK(kGen9BlitterRegisterTable.rows[0].offset == 0x2358);
}

void test_writer() {
  uint32_t space[4] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  CHECK(w.emit(1) && w.emit(2) && w.emit(3));
  const uint32_t two[2] = {4, 5};
  CHECK(!w.emit(ArrayView<const uint32_t>(two)));   // does not fit: nothing written, writer failed
  CHECK(!w.ok() && w.count() == 3 && space[3] == 0);
  CHECK(!w.emit(9) && space[3] == 0);               // sticky
  IntelMemCommandWriter p{ArrayView<uint32_t>(space)};
  CHECK(p.emit(7) && p.pad_to(4) && p.count() == 4 && space[1] == 0 && space[3] == 0);
}

void test_batch_start() {
  // 10.1's table, every generation.
  struct Case {
    Platform platform;
    BatchMode mode;
    std::vector<uint32_t> want;
  } cases[] = {
      {Platform::I830, BatchMode::Privileged, {(0x31u << 23) | (2u << 6), 0x10000}},
      {Platform::I915G, BatchMode::User, {(0x31u << 23) | (2u << 6), 0x10001}},
      {Platform::I965G, BatchMode::User, {(0x31u << 23) | (2u << 6) | (1u << 8), 0x10000}},
      {Platform::Ironlake, BatchMode::Privileged, {(0x31u << 23) | (2u << 6), 0x10000}},
      {Platform::SandyBridge, BatchMode::User, {(0x31u << 23) | (1u << 8), 0x10000}},
      {Platform::IvyBridge, BatchMode::Privileged, {0x31u << 23, 0x10000}},
      {Platform::Haswell, BatchMode::User, {(0x31u << 23) | (1u << 8) | (1u << 13), 0x10000}},
      {Platform::Haswell, BatchMode::Privileged, {0x31u << 23, 0x10000}},
      {Platform::Skylake, BatchMode::User, {(0x31u << 23) | 1 | (1u << 8), 0x10000, 0}},
      {Platform::TigerLake, BatchMode::Privileged, {(0x31u << 23) | 1, 0x10000, 0}},
  };
  for (const Case& c : cases) {
    Buffer b(8);
    CHECK(IntelMemCommands(make_device(c.platform)).batch_buffer_start(b.w, 0x10000, c.mode) == MemStatus::Ok);
    CHECK(b.is(c.want));
  }
  // Gen 8: 64-bit address and the second-level bit.
  Buffer b(8);
  const IntelMemCommands skl(make_device(Platform::Skylake));
  CHECK(skl.batch_buffer_start(b.w, 0x1234'5678'9000ull, BatchMode::User, true) == MemStatus::Ok);
  CHECK(b.is({(0x31u << 23) | 1 | (1u << 8) | (1u << 22), 0x56789000, 0x1234}));
  // Failure paths: nothing is written.
  Buffer f(8);
  const IntelMemCommands ivb(make_device(Platform::IvyBridge));
  CHECK(ivb.batch_buffer_start(f.w, 0x10000, BatchMode::User, true) == MemStatus::Unsupported);
  CHECK(ivb.batch_buffer_start(f.w, 0x1'0000'0000ull, BatchMode::User) == MemStatus::BadArgument);
  CHECK(ivb.batch_buffer_start(f.w, 0x10002, BatchMode::User) == MemStatus::BadArgument);
  CHECK(f.w.count() == 0 && f.w.ok());
  Buffer tiny(2);
  CHECK(skl.batch_buffer_start(tiny.w, 0x1000, BatchMode::User) == MemStatus::NoSpace);
  CHECK(tiny.w.count() == 0 && tiny.data[0] == 0xDEADBEEF);
}

void test_stores_and_registers() {
  const IntelMemCommands snb(make_device(Platform::SandyBridge)), skl(make_device(Platform::Skylake)), i915(make_device(Platform::I915G));
  const IntelMemCommands icl(make_device(Platform::IceLake));
  {
    Buffer b(8);
    CHECK(snb.store_dword_index(b.w, 0x100, 42) == MemStatus::Ok);
    CHECK(b.is({(0x21u << 23) | 1, 0x100, 42}));
    CHECK(snb.store_dword_index(b.w, 0x1000, 1) == MemStatus::BadArgument);
    CHECK(snb.store_dword_index(b.w, 0x102, 1) == MemStatus::BadArgument);
  }
  {
    Buffer a(8), c(8), d(8);
    CHECK(i915.store_dword(a.w, 0x2000, 7) == MemStatus::Ok);
    CHECK(a.is({(0x20u << 23) | 1 | (1u << 22), 0x2000, 7}));
    CHECK(snb.store_dword(c.w, 0x2000, 7) == MemStatus::Ok);
    CHECK(c.is({(0x20u << 23) | 2 | (1u << 22), 0, 0x2000, 7}));
    CHECK(skl.store_dword(d.w, 0x1'0000'2000ull, 7, false) == MemStatus::Ok);
    CHECK(d.is({(0x20u << 23) | 2, 0x2000, 1, 7}));
  }
  {
    Buffer b(8);
    CHECK(skl.store_qword(b.w, 0x3000, 0x1111222233334444ull) == MemStatus::Ok);
    CHECK(b.is({(0x20u << 23) | 3 | (1u << 21) | (1u << 22), 0x3000, 0, 0x33334444, 0x11112222}));
    CHECK(snb.store_qword(b.w, 0x3000, 1) == MemStatus::Unsupported);
    CHECK(skl.store_qword(b.w, 0x3004, 1) == MemStatus::BadArgument);
  }
  {
    Buffer b(16);
    const RegisterWrite two[2] = {{0x2244, 0x00090009}, {0x2034, 0}};
    CHECK(icl.load_register_imm(b.w, ArrayView<const RegisterWrite>(two), true, true) == MemStatus::Ok);
    CHECK(b.is({(0x22u << 23) | 3 | (1u << 19) | (1u << 12), 0x2244, 0x00090009, 0x2034, 0}));
    CHECK(skl.load_register_imm(b.w, 0x2000, 1, true) == MemStatus::Unsupported);   // bit 19 is gen 11+
    CHECK(skl.load_register_imm(b.w, ArrayView<const RegisterWrite>()) == MemStatus::BadArgument);
    CHECK(skl.load_register_imm(b.w, 0x2002, 1) == MemStatus::BadArgument);
    std::vector<RegisterWrite> many(127, RegisterWrite{0x2000, 0});
    CHECK(skl.load_register_imm(b.w, ArrayView<const RegisterWrite>(many.data(), many.size())) == MemStatus::BadArgument);
  }
  {
    Buffer a(8), c(8);
    CHECK(snb.store_register_mem(a.w, 0x2228, 0x5000) == MemStatus::Ok);
    CHECK(a.is({(0x24u << 23) | 1 | (1u << 22), 0x2228, 0x5000}));
    CHECK(icl.load_register_mem(c.w, 0x600, 0x5004, RegisterCommandFlags{true, true}) == MemStatus::Ok);
    CHECK(c.is({(0x29u << 23) | 2 | (1u << 22) | (1u << 19), 0x600, 0x5004, 0}));
    CHECK(snb.store_register_mem(a.w, 0x2228, 0x5000, RegisterCommandFlags{true, true}) == MemStatus::Unsupported);
    CHECK(snb.store_register_mem(a.w, 0x2228, 0x1'0000'0000ull) == MemStatus::BadArgument);
  }
  {
    Buffer b(8);
    CHECK(icl.load_register_reg(b.w, 0x600, 0x3a8, true, true) == MemStatus::Ok);
    CHECK(b.is({(0x2Au << 23) | 1 | (1u << 18) | (1u << 19), 0x600, 0x3a8}));
    CHECK(skl.load_register_reg(b.w, 0x600, 0x3a8, true, false) == MemStatus::Unsupported);
  }
}

void test_flushes_and_waits() {
  const IntelMemCommands ilk(make_device(Platform::Ironlake)), snb(make_device(Platform::SandyBridge)), ivb(make_device(Platform::IvyBridge));
  const IntelMemCommands skl(make_device(Platform::Skylake)), tgl(make_device(Platform::TigerLake)), dg2(make_device(Platform::Dg2));
  {
    Buffer b(4);
    CHECK(ilk.mi_flush(b.w, 1) == MemStatus::Ok && b.is({(0x04u << 23) | 1}));
    CHECK(snb.mi_flush(b.w, 0) == MemStatus::Unsupported);
    CHECK(ilk.mi_flush(b.w, 0x40) == MemStatus::BadArgument);
  }
  {
    Buffer a(8), c(8), d(8);
    CHECK(snb.flush_dw(a.w, cmd::kMiInvalidateTlb, PostSync::Dword, 0x100, 5) == MemStatus::Ok);
    CHECK(a.is({(0x26u << 23) | 1 | (1u << 18) | (1u << 14), 0x100 | 4, 5}));
    CHECK(skl.flush_dw(c.w, 0, PostSync::Dword, 0x1'0000'0100ull, 5) == MemStatus::Ok);
    CHECK(c.is({(0x26u << 23) | 2 | (1u << 14), 0x104, 1, 5}));
    CHECK(skl.flush_dw(d.w, cmd::kMiFlushDwStoreIndex, PostSync::Qword, 0x80, 0x500000006ull) == MemStatus::Ok);
    CHECK(d.is({(0x26u << 23) | 3 | (1u << 21) | (1u << 14), 0x80, 0, 6, 5}));   // a status-page index: no GTT bit
    CHECK(snb.flush_dw(a.w, 0, PostSync::Qword, 0x100, 1) == MemStatus::Unsupported);
    CHECK(skl.flush_dw(a.w, 0, PostSync::Dword, 0x104, 1) == MemStatus::BadArgument);
    CHECK(skl.flush_dw(a.w, cmd::kMiFlushDwOpStoredw, PostSync::None) == MemStatus::BadArgument);
    CHECK(ilk.flush_dw(a.w, 0) == MemStatus::Unsupported);
  }
  {
    Buffer a(8), c(8), d(8), e(8);
    const uint32_t post = cmd::kPipeControlQwWrite | cmd::kPipeControlCsStall;
    CHECK(snb.pipe_control(a.w, post, 0x200, 9) == MemStatus::Ok);
    CHECK(a.is({0x7A000003, post, 0x200 | 4, 9, 0}));                       // gen 6: GGTT in address bit 2
    CHECK(ivb.pipe_control(c.w, post, 0x200, 9) == MemStatus::Ok);
    CHECK(c.is({0x7A000003, post | (1u << 24), 0x200, 9, 0}));              // gen 7: flag bit 24
    CHECK(skl.pipe_control(d.w, post, 0x1'0000'0200ull, 0x100000009ull) == MemStatus::Ok);
    CHECK(d.is({0x7A000004, post | (1u << 24), 0x200, 1, 9, 1}));
    CHECK(dg2.pipe_control(e.w, cmd::kPipeControlCsStall, 0, 0, true, 1u << 9) == MemStatus::Ok);
    CHECK(e.is({0x7A000004 | (1u << 9), cmd::kPipeControlCsStall, 0, 0, 0, 0}));   // no post-sync: no GGTT flag
    CHECK(tgl.pipe_control(e.w, 0, 0, 0, true, 1u << 9) == MemStatus::BadArgument);   // dword-0 flags are 12.50+
    CHECK(skl.pipe_control(e.w, post, 0x204, 1) == MemStatus::BadArgument);
    CHECK(ilk.pipe_control(e.w, 0) == MemStatus::Unsupported);
  }
  {
    Buffer a(8), c(8);
    CHECK(skl.semaphore_wait(a.w, 0x40C8, 0, SemaphoreCompare::Equal) == MemStatus::Ok);
    CHECK(a.is({(0x1Cu << 23) | 2 | (1u << 22) | (1u << 15) | (4u << 12), 0, 0x40C8, 0}));
    CHECK(tgl.semaphore_wait(c.w, 0x40C8, 7, SemaphoreCompare::Greater, false, false) == MemStatus::Ok);
    CHECK(c.is({(0x1Cu << 23) | 3, 7, 0x40C8, 0, 0}));
    CHECK(ivb.semaphore_wait(c.w, 0, 0, SemaphoreCompare::Equal) == MemStatus::Unsupported);
  }
  {
    Buffer a(8);
    CHECK(snb.semaphore_mbox(a.w, 2, 99) == MemStatus::Ok);
    CHECK(a.is({(0x16u << 23) | 1 | (1u << 20) | (1u << 18) | (2u << 16), 99, 0}));
    CHECK(ivb.semaphore_mbox(a.w, 3, 1, 5) == MemStatus::Unsupported);   // general registers: Sandy Bridge and Haswell only
    CHECK(skl.semaphore_mbox(a.w, 0, 1) == MemStatus::Unsupported);
    CHECK(snb.semaphore_mbox(a.w, 0, 1, 2) == MemStatus::BadArgument);
  }
  {
    Buffer a(8), c(8);
    CHECK(ivb.arb_on_off(a.w, false) == MemStatus::Ok && ivb.arb_check(a.w) == MemStatus::Ok && ivb.user_interrupt(a.w) == MemStatus::Ok);
    CHECK(a.is({0x08u << 23, 0x05u << 23, 0x02u << 23}));
    CHECK(tgl.arb_check_pre_parser(c.w, true) == MemStatus::Ok && tgl.arb_check_pre_parser(c.w, false) == MemStatus::Ok);
    CHECK(c.is({(0x05u << 23) | 0x101, (0x05u << 23) | 0x100}));
    CHECK(skl.arb_check_pre_parser(c.w, true) == MemStatus::Unsupported);
  }
  {
    Buffer a(4);
    CHECK(ivb.set_context(a.w, 0x7000, IntelMemCommands::kSetContextRestoreInhibit) == MemStatus::Ok);
    CHECK(a.is({0x18u << 23, 0x7000 | (1u << 8) | 1}));
    CHECK(ivb.set_context(a.w, 0x7800, 0) == MemStatus::BadArgument);
    CHECK(ivb.set_context(a.w, 0x7000, 0x10) == MemStatus::BadArgument);
    CHECK(skl.set_context(a.w, 0x7000, 0) == MemStatus::Unsupported);
    CHECK(IntelMemCommands(make_device(Platform::I915G)).set_context(a.w, 0x7000, 0) == MemStatus::Unsupported);
  }
}

void test_ring() {
  const IntelMemDevice ivb = make_device(Platform::IvyBridge);
  std::vector<uint32_t> memory(4096 / 4, 0xDEADBEEF);
  IntelMemRing ring;
  CHECK(ring.init(ArrayView<uint32_t>(memory.data(), 512), 0x10000, ivb) == MemStatus::BadArgument);   // 2 KiB: below the minimum
  CHECK(ring.init(ArrayView<uint32_t>(memory.data(), memory.size()), 0x10800, ivb) == MemStatus::BadArgument);   // GGTT not page aligned
  CHECK(ring.init(ArrayView<uint32_t>(memory.data(), memory.size()), 0x10000, ivb) == MemStatus::Ok);
  CHECK(ring.size() == 4096 && ring.control_value() == 1 && ring.space() == 4096 - 64);
  IntelMemCommandWriter w;
  CHECK(ring.begin(0, &w) == MemStatus::BadArgument);
  CHECK(ring.begin(3, &w) == MemStatus::Ok);   // 3 dwords: an 8-byte multiple is reserved
  CHECK(w.capacity() == 4);
  IntelMemCommandWriter second;
  CHECK(ring.begin(2, &second) == MemStatus::BadArgument);   // one reservation at a time
  CHECK(w.emit(1) && w.emit(2) && w.emit(3));
  CHECK(ring.commit(w) == MemStatus::Ok);
  CHECK(ring.tail() == 16 && memory[3] == 0);   // padded with MI_NOOP
  CHECK(ring.space() == 4096 - 64 - 16);
  // Fill until HEAD is too close: NoSpace, nothing changes.
  CHECK(ring.begin(1010, &w) == MemStatus::BadArgument);   // can never fit (4096 - 64 bytes is the most)
  CHECK(ring.begin(1000 - 16, &w) == MemStatus::Ok && ring.commit(w) == MemStatus::Ok);   // 3936 bytes: tail at 3952
  CHECK(ring.tail() == 3952 && ring.space() == 4096 - 64 - 3952);
  CHECK(ring.begin(30, &w) == MemStatus::NoSpace && ring.tail() == 3952);
  // The engine moved on: HEAD at 3000. 160 bytes do not fit before the end: the 144 bytes to the end become MI_NOOP and the command starts at 0.
  CHECK(ring.set_head(3001) == MemStatus::BadArgument);
  CHECK(ring.set_head(3000) == MemStatus::Ok);
  CHECK(ring.space() == 3000 + 4096 - 3952 - 64);
  CHECK(ring.begin(40, &w) == MemStatus::Ok && ring.reservation_offset() == 0);
  ring.abandon();
  CHECK(!ring.reserving());
}

void test_ring_wrap() {
  const IntelMemDevice ivb = make_device(Platform::IvyBridge);
  std::vector<uint32_t> memory(4096 / 4, 0xDEADBEEF);
  IntelMemRing ring;
  CHECK(ring.init(ArrayView<uint32_t>(memory.data(), memory.size()), 0x10000, ivb) == MemStatus::Ok);
  CHECK(ring.reset(4000) == MemStatus::Ok);
  CHECK(ring.reset(4001) == MemStatus::BadArgument);
  IntelMemCommandWriter w;
  // 40 dwords (160 bytes) from 4000 would pass the end: the last 96 bytes become MI_NOOP and the command starts at 0.
  CHECK(ring.begin(40, &w) == MemStatus::Ok);
  CHECK(ring.reservation_offset() == 0 && w.space().data() == memory.data());
  bool noops = true;
  for (uint32_t i = 4000 / 4; i < 1024; ++i) noops = noops && memory[i] == 0;
  CHECK(noops);
  for (uint32_t i = 0; i < 40; ++i) CHECK(w.emit(i + 1));
  CHECK(ring.commit(w) == MemStatus::Ok && ring.tail() == 160);
  // Not enough space for the wrap fill plus the command: NoSpace before anything is written.
  CHECK(ring.reset(4000) == MemStatus::Ok && ring.set_head(64) == MemStatus::Ok);
  memory.assign(memory.size(), 0xDEADBEEF);
  CHECK(ring.begin(40, &w) == MemStatus::NoSpace);
  CHECK(memory[4000 / 4] == 0xDEADBEEF);
  // A commit with a writer that overflowed drops the reservation.
  CHECK(ring.reset(0) == MemStatus::Ok);
  CHECK(ring.begin(2, &w) == MemStatus::Ok);
  CHECK(w.emit(1) && w.emit(2) && !w.emit(3));
  CHECK(ring.commit(w) == MemStatus::BadArgument && ring.tail() == 0 && !ring.reserving());
  // A writer that is not the reservation's.
  CHECK(ring.begin(2, &w) == MemStatus::Ok);
  uint32_t other[2];
  IntelMemCommandWriter stranger{ArrayView<uint32_t>(other)};
  CHECK(ring.commit(stranger) == MemStatus::BadArgument && ring.tail() == 0);
  // HEAD from RING_HEAD: wrap count and low bits dropped.
  ring.set_head_from_register(0x00600000 | 0x123 * 4 | 1);
  CHECK(ring.head() == 0x123 * 4);

  // i830 and i845G: the last 128 bytes are never used for commands; the wrap fill covers them.
  IntelMemRing old;
  std::vector<uint32_t> m2(4096 / 4, 0xDEADBEEF);
  CHECK(old.init(ArrayView<uint32_t>(m2.data(), m2.size()), 0x20000, make_device(Platform::I830)) == MemStatus::Ok);
  CHECK(old.usable_end() == 4096 - 128);
  CHECK(old.reset(3936) == MemStatus::Ok);
  CHECK(old.begin(8, &w) == MemStatus::Ok && w.space().data() == m2.data() + 3936 / 4);   // 3936 + 32 = 3968: exactly the usable end
  CHECK(old.commit(w) == MemStatus::Ok && old.tail() == 3968);
  CHECK(old.set_head(1024) == MemStatus::Ok);
  CHECK(old.begin(2, &w) == MemStatus::Ok && old.reservation_offset() == 0);   // even 8 bytes wrap now
  bool filled = true;
  for (uint32_t i = 3968 / 4; i < 1024; ++i) filled = filled && m2[i] == 0;
  CHECK(filled);
  CHECK(old.commit(w) == MemStatus::Ok);
  CHECK(IntelMemRing().begin(2, &w) == MemStatus::NotReady);
}

void test_ring_request() {
  const IntelMemDevice snb = make_device(Platform::SandyBridge), skl = make_device(Platform::Skylake);
  const uint32_t flush[2] = {0x11111111, 0x22222222};
  RingRequest r;
  r.flush_before = ArrayView<const uint32_t>(flush, 1);
  r.flush_after = ArrayView<const uint32_t>(flush + 1, 1);
  r.batch = 0x40000;
  r.mode = BatchMode::User;
  r.sequence_offset = 0x80;
  r.sequence = 77;
  Buffer b(32);
  CHECK(ring_request_dwords(snb, r) == 8);
  CHECK(emit_ring_request(snb, r, b.w) == MemStatus::Ok);
  CHECK(b.is({0x11111111, (0x31u << 23) | (1u << 8), 0x40000, 0x22222222, (0x21u << 23) | 1, 0x80, 77, 0x02u << 23}));
  Buffer c(32);
  CHECK(ring_request_dwords(skl, r) == 10);
  CHECK(emit_ring_request(skl, r, c.w) == MemStatus::Ok && c.w.count() == 10 && c.data[9] == 0);   // padded to an even count
  Buffer small(7);
  CHECK(emit_ring_request(snb, r, small.w) == MemStatus::NoSpace && small.w.count() == 0);
  CHECK(sequence_passed(5, 5) && sequence_passed(6, 5) && !sequence_passed(4, 5));
  CHECK(sequence_passed(2, 0xFFFFFFF0u) && !sequence_passed(0xFFFFFFF0u, 2));   // across the wrap
}

void test_legacy_contexts() {
  // Sizes (10.2).
  CHECK(legacy_context_size_from(make_device(Platform::Ironlake), 0x3F) == 4096);            // (63 + 1) x 64
  CHECK(legacy_context_size_from(make_device(Platform::I965G), 0x40) == 8192);               // 65 x 64 = 4160 -> 8 KiB
  CHECK(legacy_context_size_from(make_device(Platform::SandyBridge), (10u << 18) | (20u << 6) | 30u | (63u << 24) | (63u << 12)) == 4096);
  CHECK(legacy_context_size_from(make_device(Platform::SandyBridge), (63u << 18) | (63u << 6) | 63u) == 12288);   // 189 x 64 = 12096
  CHECK(legacy_context_size_from(make_device(Platform::IvyBridge), (100u << 9) | 30u | (7u << 22)) == 12288);     // 130 x 64 = 8320
  CHECK(legacy_context_size_from(make_device(Platform::Haswell), 0) == 17 * 4096);
  CHECK(legacy_context_size_from(make_device(Platform::I915G), 5) == 0);
  CHECK(legacy_context_size_from(make_device(Platform::Skylake), 5) == 0);
  CHECK(legacy_context_size_from(make_device(Platform::SandyBridge), 0) == 0);

  // Ivy Bridge switch with a directory reload (10.2 steps 1 to 5).
  const uint32_t flush[1] = {0xF1F1F1F1}, inval[1] = {0xA1A1A1A1};
  LegacyContextSwitch sw;
  sw.image = 0x80000;
  sw.restore_inhibit = true;
  sw.reload_directory = true;
  sw.directory_base = 0x12340000;
  sw.scratch = 0x9000;
  sw.flush = ArrayView<const uint32_t>(flush);
  sw.invalidate = ArrayView<const uint32_t>(inval);
  const IntelMemDevice ivb = make_device(Platform::IvyBridge);
  Buffer b(64);
  CHECK(emit_legacy_context_switch(ivb, sw, b.w) == MemStatus::Ok);
  const uint32_t lri1 = (0x22u << 23) | 1;
  CHECK(b.is({0xF1F1F1F1, lri1, 0x2220, 0xFFFFFFFF, lri1, 0x2228, 0x12340000, (0x24u << 23) | 1 | (1u << 22), 0x2228, 0x9000, lri1, 0x20c0,
              0x02000200, 0xA1A1A1A1, 0x08u << 23, 0, 0x18u << 23, 0x80000 | 0x100 | 1, 0, (0x08u << 23) | 1}));
  CHECK(b.w.count() == legacy_context_switch_dwords(ivb, sw));

  // Haswell: the other engines' PSMI writes around the switch, and the store that makes them land.
  const uint32_t others[2] = {0x12000, 0x22000};
  LegacyContextSwitch hsw;
  hsw.image = 0x80000;
  hsw.save_extended = hsw.restore_extended = true;
  hsw.scratch = 0x9000;
  hsw.other_engines = ArrayView<const uint32_t>(others);
  const IntelMemDevice hd = make_device(Platform::Haswell);
  Buffer h(64);
  CHECK(emit_legacy_context_switch(hd, hsw, h.w) == MemStatus::Ok);
  const uint32_t lri2 = (0x22u << 23) | 3;
  CHECK(h.is({0x08u << 23, lri2, 0x12050, 0x00010001, 0x22050, 0x00010001, 0, 0x18u << 23, 0x80000 | 0x100 | 0xC, 0, lri2, 0x12050, 0x00010000,
              0x22050, 0x00010000, (0x24u << 23) | 1 | (1u << 22), 0x22050, 0x9000, (0x08u << 23) | 1}));
  CHECK(h.w.count() == legacy_context_switch_dwords(hd, hsw));

  // Ironlake: MI_SUSPEND_FLUSH around it.
  LegacyContextSwitch ilk;
  ilk.image = 0x3000;
  Buffer i(16);
  CHECK(emit_legacy_context_switch(make_device(Platform::Ironlake), ilk, i.w) == MemStatus::Ok);
  CHECK(i.is({(0x0Bu << 23) | 1, 0, 0x18u << 23, 0x3100, 0, 0x0Bu << 23}));

  // Failures.
  Buffer f(64);
  LegacyContextSwitch bad = sw;
  bad.scratch = 0;
  CHECK(emit_legacy_context_switch(ivb, bad, f.w) == MemStatus::BadArgument);
  CHECK(emit_legacy_context_switch(make_device(Platform::Ironlake), sw, f.w) == MemStatus::Unsupported);   // no PPGTT before gen 6
  CHECK(emit_legacy_context_switch(make_device(Platform::I945G), ilk, f.w) == MemStatus::Unsupported);
  CHECK(emit_legacy_context_switch(make_device(Platform::Broadwell), ilk, f.w) == MemStatus::Unsupported);
  Buffer tiny(5);
  CHECK(emit_legacy_context_switch(ivb, sw, tiny.w) == MemStatus::NoSpace && tiny.w.count() == 0);
}

void test_semaphores() {
  const IntelMemSemaphores snb(make_device(Platform::SandyBridge)), hsw(make_device(Platform::Haswell));
  using E = SemaphoreEngine;
  CHECK(!snb.present(E::VideoEnhance) && hsw.present(E::VideoEnhance));
  CHECK(!IntelMemSemaphores(make_device(Platform::Skylake)).present(E::Render));
  // The RING_SYNC_n table.
  struct M {
    E waiter, signaller;
    uint32_t offset;
  } mailboxes[] = {
      {E::Render, E::Video, 0x2040},        {E::Render, E::Blitter, 0x2044},       {E::Render, E::VideoEnhance, 0x2048},
      {E::Video, E::Blitter, 0x12040},      {E::Video, E::Render, 0x12044},        {E::Video, E::VideoEnhance, 0x12048},
      {E::Blitter, E::Render, 0x22040},     {E::Blitter, E::Video, 0x22044},       {E::Blitter, E::VideoEnhance, 0x22048},
      {E::VideoEnhance, E::Blitter, 0x1a040}, {E::VideoEnhance, E::Render, 0x1a044}, {E::VideoEnhance, E::Video, 0x1a048},
  };
  for (const M& m : mailboxes) {
    uint32_t offset = 0;
    CHECK(hsw.mailbox(m.waiter, m.signaller, &offset) && offset == m.offset);
  }
  // The select table.
  struct S {
    E waiter, signaller;
    uint32_t select;
  } selects[] = {
      {E::Render, E::Video, 0},       {E::Render, E::VideoEnhance, 1}, {E::Render, E::Blitter, 2},
      {E::Video, E::Blitter, 0},      {E::Video, E::VideoEnhance, 1},  {E::Video, E::Render, 2},
      {E::Blitter, E::Render, 0},     {E::Blitter, E::VideoEnhance, 1}, {E::Blitter, E::Video, 2},
      {E::VideoEnhance, E::Blitter, 0}, {E::VideoEnhance, E::Video, 1}, {E::VideoEnhance, E::Render, 2},
  };
  for (const S& s : selects) {
    uint32_t value = 9;
    CHECK(hsw.select(s.waiter, s.signaller, &value) && value == s.select);
  }
  uint32_t x = 0;
  CHECK(!snb.select(E::Render, E::VideoEnhance, &x) && !snb.mailbox(E::Render, E::Render, &x));
  // Signals: one LRI per other engine.
  Buffer b(16);
  CHECK(snb.signal_dwords(E::Render) == 6);
  CHECK(snb.emit_signals(E::Render, 55, b.w) == MemStatus::Ok);
  const uint32_t lri = (0x22u << 23) | 1;
  CHECK(b.is({lri, 0x12044, 55, lri, 0x22040, 55}));
  // Wait: compare + register mode with the select, sequence - 1, then MI_NOOP; four MI_NOOP after a wrap.
  Buffer c(8), d(8);
  CHECK(hsw.emit_wait(E::Blitter, E::Video, 100, false, c.w) == MemStatus::Ok);
  CHECK(c.is({(0x16u << 23) | 1 | (1u << 20) | (1u << 18) | (2u << 16), 99, 0, 0}));
  CHECK(hsw.emit_wait(E::Blitter, E::Video, 100, true, d.w) == MemStatus::Ok && d.is({0, 0, 0, 0}));
  CHECK(snb.emit_wait(E::Render, E::VideoEnhance, 1, false, d.w) == MemStatus::Unsupported);
}

}  // namespace

int main() {
  test_generated_tables();
  test_writer();
  test_batch_start();
  test_stores_and_registers();
  test_flushes_and_waits();
  test_ring();
  test_ring_wrap();
  test_ring_request();
  test_legacy_contexts();
  test_semaphores();
  if (g_failed) {
    printf("IntelMemCommandsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemCommandsTest: all passed\n");
  return 0;
}
