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

// R600/R700 GART (R600R700/AmdR600Gart) against a register model and a byte-backed VRAM window: the entry bits and the dummy entry
// of 9.3, the table written through BAR 0, the R6xx and R7xx enable sequences with their exact values (RV740's fourth MD TLB), disable,
// the TLB flush (HDP flush write or the R7xx HDP_DEBUG1 read-back, the invalidation range, pending/failed/timeout responses), bind and
// unbind ranges, the DMA mask, the shadow rewrite on enable, refused arguments, allocation failure, and binds from several threads.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR600Vram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Gart.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kBar2 = 0x10000;
constexpr uint64_t kMiB = 1ull << 20;
constexpr uint64_t kGttStart = 256 * kMiB;
constexpr uint64_t kGttBytes = 1 * kMiB;      // 256 entries
constexpr uint64_t kTableMc = 0x0FF00000ull;
constexpr uint64_t kDummy = 0x7654000ull;
constexpr uint32_t kRw = amd_radeon::gart_flag::kValid | amd_radeon::gart_flag::kReadable | amd_radeon::gart_flag::kWritable;

// A model whose flush request answers "done" (response 1) at once.
void flush_answers(RegisterModel& bar, uint32_t response = 1) {
  bar.define(r6::kVmContext0RequestResponse).on_write([&bar, response](uint64_t) {
    bar.poke(r6::kVmContext0RequestResponse, uint64_t{response} << 4);
  });
}

void test_entries() {
  // 9.3: valid 0, system 1, snooped 2, readable 5, writable 6, fragment 11:7 (0), address 63:12.
  CHECK(AmdR600Gart::encode(0x12345000ull, kRw) == (0x12345000ull | 0x1 | 0x2 | 0x20 | 0x40));
  CHECK(AmdR600Gart::encode(0x12345000ull, kRw | amd_radeon::gart_flag::kSnooped) == (0x12345000ull | 0x67));
  CHECK(AmdR600Gart::encode(0xABCDE123ull, 0) == (0xABCDE000ull | 0x2));   // the dummy form: only the system bit
  CHECK(AmdR600Gart::encode(0xFF00000000ull, amd_radeon::gart_flag::kReadable) == (0xFF00000000ull | 0x22));
}

void test_init_and_bind() {
  FakeDriverTime time;
  RegisterModel bar("bar2", kBar2);
  flush_answers(bar);
  FakeAmdR600Vram vram(4096 * 2);
  DmaArena arena(1ull << 20);
  AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV670, 0x9501), time);
  AmdR600Gart gart(mmio, arena);
  CHECK(!gart.ready());
  CHECK(gart.flush() == AmdR600GartStatus::NotReady);
  CHECK(gart.enable() == AmdR600GartStatus::NotReady);
  const uint64_t page = 0x1000;
  CHECK(gart.bind(0, ArrayView<const uint64_t>(&page, 1), kRw) == AmdR600GartStatus::NotReady);
  CHECK(gart.init(vram, kTableMc, kGttStart, kGttBytes, kDummy, kDummy) == AmdR600GartStatus::Ok);
  CHECK(gart.ready() && gart.entry_count() == 256 && gart.gtt_end() == kGttStart + kGttBytes - 1);
  CHECK(bar.accesses().empty());   // init touches no register
  for (uint32_t i = 0; i < 256; ++i) CHECK(vram.peek64(i * 8) == (kDummy | 0x2));
  CHECK(gart.dummy_entry() == (kDummy | 0x2));

  // Bind before enable: entries and shadow written, no flush.
  const uint64_t pages[] = {0x100000, 0x200000, 0x300000};
  CHECK(gart.bind(4096 * 10, pages, kRw) == AmdR600GartStatus::Ok);
  CHECK(vram.peek64(10 * 8) == (0x100000 | 0x63) && vram.peek64(12 * 8) == (0x300000 | 0x63));
  CHECK(gart.shadow_entry(11) == (0x200000 | 0x63) && gart.shadow_entry(9) == gart.dummy_entry());
  CHECK(bar.writes_to(r6::kVmContext0RequestResponse).empty());
  // The last entries, and one past the end.
  CHECK(gart.bind(4096 * 253, pages, kRw) == AmdR600GartStatus::Ok);
  CHECK(gart.bind(4096 * 254, pages, kRw) == AmdR600GartStatus::BadRange);
  CHECK(gart.shadow_entry(254) == (0x200000 | 0x63));   // unchanged by the refused bind (it held the earlier bind's value)
  CHECK(gart.bind(4096 * 256, ArrayView<const uint64_t>(), kRw) == AmdR600GartStatus::Ok);   // empty at the end: nothing
  CHECK(gart.bind(4096 * 257, ArrayView<const uint64_t>(), kRw) == AmdR600GartStatus::BadRange);
  CHECK(gart.bind(100, pages, kRw) == AmdR600GartStatus::BadRange);   // not page aligned
  const uint64_t unaligned[] = {0x100000, 0x200800};
  CHECK(gart.bind(0, unaligned, kRw) == AmdR600GartStatus::BadRange);
  CHECK(gart.shadow_entry(0) == gart.dummy_entry());   // nothing written by a refused bind
  // The 40-bit DMA mask of a PCIe board.
  const uint64_t high[] = {0xFFFFFFF000ull};
  const uint64_t too_high[] = {0x10000000000ull};
  CHECK(gart.bind(0, high, kRw) == AmdR600GartStatus::Ok);
  CHECK(gart.bind(0, too_high, kRw) == AmdR600GartStatus::BadRange);
  CHECK(gart.shadow_entry(99999) == 0);
  // Unbind back to the dummy entry.
  CHECK(gart.unbind(4096 * 10, 3) == AmdR600GartStatus::Ok);
  CHECK(vram.peek64(11 * 8) == gart.dummy_entry() && gart.shadow_entry(12) == gart.dummy_entry());
  CHECK(gart.unbind(4096 * 255, 2) == AmdR600GartStatus::BadRange);
  CHECK(vram.out_of_range() == 0);
}

void test_bad_init() {
  FakeDriverTime time;
  RegisterModel bar("bar2", kBar2);
  FakeAmdR600Vram vram(4096);   // room for 512 entries
  DmaArena arena(1ull << 20);
  AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV670, 0x9501), time);
  AmdR600Gart gart(mmio, arena);
  CHECK(gart.init(vram, kTableMc, kGttStart, 0, kDummy, kDummy) == AmdR600GartStatus::BadRange);
  CHECK(gart.init(vram, kTableMc + 8, kGttStart, kGttBytes, kDummy, kDummy) == AmdR600GartStatus::BadRange);
  CHECK(gart.init(vram, kTableMc, kGttStart + 1, kGttBytes, kDummy, kDummy) == AmdR600GartStatus::BadRange);
  CHECK(gart.init(vram, kTableMc, kGttStart, kGttBytes + 1, kDummy, kDummy) == AmdR600GartStatus::BadRange);
  CHECK(gart.init(vram, kTableMc, kGttStart, kGttBytes, kDummy + 4, kDummy) == AmdR600GartStatus::BadRange);
  CHECK(gart.init(vram, kTableMc, kGttStart, 4 * kMiB, kDummy, kDummy) == AmdR600GartStatus::BadRange);   // table too small
  CHECK(gart.init(vram, kTableMc, 0xFFF00000ull, 2 * kMiB, kDummy, kDummy) == AmdR600GartStatus::BadRange);   // past 4 GiB
  CHECK(gart.init(vram, 0x100000000ull, kGttStart, kGttBytes, kDummy, kDummy) == AmdR600GartStatus::BadRange);
  CHECK(!gart.ready());
  CHECK(gart.init(vram, kTableMc, 0xFFE00000ull, 2 * kMiB, kDummy, kDummy) == AmdR600GartStatus::Ok);   // exactly to the top
  DmaArena failing(1ull << 20);
  failing.fail_after(0);
  AmdR600Gart broken(mmio, failing);
  CHECK(broken.init(vram, kTableMc, kGttStart, kGttBytes, kDummy, kDummy) == AmdR600GartStatus::OutOfMemory);
  CHECK(!broken.ready());
}

void test_enable_r6xx() {
  FakeDriverTime time;
  RegisterModel bar("bar2", kBar2);
  flush_answers(bar);
  FakeAmdR600Vram vram(4096 * 2);
  DmaArena arena(1ull << 20);
  AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV670, 0x9501), time);
  AmdR600Gart gart(mmio, arena);
  CHECK(gart.init(vram, kTableMc, kGttStart, kGttBytes, kDummy, 0x0FFFF000ull) == AmdR600GartStatus::Ok);
  CHECK(gart.enable() == AmdR600GartStatus::Ok && gart.enabled());
  // VM_L2_CNTL: L2 cache, fragment processing, LRU update by write, queue size 7 at bits 15:13.
  CHECK(bar.peek(r6::kVmL2Cntl) == (0x1 | 0x2 | (1u << 9) | (7u << 13)));
  CHECK(bar.peek(r6::kVmL2Cntl2) == 0 && bar.peek(r6::kVmL2Cntl3) == (1u << 5));
  // t = L1 TLB | fragment | NOT_IN_SYS (3 << 6) | TLB size 5 << 12 | queue size 5 << 15 | wait L2 query (bit 11).
  const uint32_t t = 0x1 | 0x2 | (3u << 6) | (5u << 12) | (5u << 15) | (1u << 11);
  for (uint32_t reg : {r6::kMcVmL1TlbMcbRdSysCntl, r6::kMcVmL1TlbMcbWrSysCntl, r6::kMcVmL1TlbMcbRdGfxCntl, r6::kMcVmL1TlbMcbWrGfxCntl,
                       r6::kMcVmL1TlbMcbRdPdmaCntl, r6::kMcVmL1TlbMcbWrPdmaCntl, r6::kMcVmL1TlbMcbRdUvdCntl, r6::kMcVmL1TlbMcbWrUvdCntl,
                       r6::kMcVmL1TlbMcbWrHdpCntl, r6::kMcVmL1TlbMcdRdACntl, r6::kMcVmL1TlbMcdWrACntl, r6::kMcVmL1TlbMcdRdBCntl,
                       r6::kMcVmL1TlbMcdWrBCntl}) {
    CHECK(bar.peek(reg) == t);
  }
  CHECK(bar.peek(r6::kMcVmL1TlbMcbRdHdpCntl) == (t | (1u << 2)));    // strict ordering
  CHECK(bar.peek(r6::kMcVmL1TlbMcbRdSemCntl) == (t | (1u << 10)));   // semaphore mode
  CHECK(bar.peek(r6::kMcVmL1TlbMcbWrSemCntl) == (t | (1u << 10)));
  const AmdR600GenerationRegisters& regs = generation_registers(AmdR600Generation::R6xx);
  CHECK(bar.peek(regs.vm_context0_table_start) == (kGttStart >> 12));
  CHECK(bar.peek(regs.vm_context0_table_end) == ((kGttStart + kGttBytes - 1) >> 12));
  CHECK(bar.peek(regs.vm_context0_table_base) == (kTableMc >> 12));
  CHECK(bar.peek(r6::kVmContext0Cntl) == (0x1 | (1u << 4)));
  CHECK(bar.peek(regs.vm_context0_fault_default) == 0x0FFFF);
  for (uint32_t c = 1; c < 7; ++c) CHECK(bar.writes_to(0x1410 + 4 * c) == std::vector<uint64_t>({0}));
  // Flush: HDP flush write (R6xx), then the range and the request, after the context set-up.
  CHECK(bar.wrote_in_order({{r6::kVmContext0Cntl, 0x11}, {r6::kHdpMemCoherencyFlushCntl, 1},
                            {r6::kVmContext0InvalidationLowAddr, kGttStart >> 12},
                            {r6::kVmContext0InvalidationHighAddr, (kGttStart + kGttBytes - 2) >> 12},
                            {r6::kVmContext0RequestResponse, 1}}));
  CHECK(bar.writes_to(r6::kHdpDebug1).empty());

  // Bind after enable flushes once per call.
  bar.clear_log();
  const uint64_t pages[] = {0x5000, 0x6000};
  CHECK(gart.bind(0, pages, kRw) == AmdR600GartStatus::Ok);
  CHECK(bar.writes_to(r6::kVmContext0RequestResponse).size() == 1);
  CHECK(gart.unbind(0, 1) == AmdR600GartStatus::Ok);
  CHECK(bar.writes_to(r6::kVmContext0RequestResponse).size() == 2);

  // Disable: every context off, L2 without the cache, L1 TLBs with only the size fields.
  bar.clear_log();
  gart.disable();
  CHECK(!gart.enabled());
  for (uint32_t c = 0; c < 7; ++c) CHECK(bar.writes_to(0x1410 + 4 * c) == std::vector<uint64_t>({0}));
  CHECK(bar.peek(r6::kVmL2Cntl) == (0x2 | (7u << 13)));
  CHECK(bar.peek(r6::kMcVmL1TlbMcbRdHdpCntl) == ((5u << 12) | (5u << 15)));
  CHECK(bar.peek(r6::kMcVmL1TlbMcdWrBCntl) == ((5u << 12) | (5u << 15)));
  CHECK(bar.writes_to(r6::kVmContext0RequestResponse).empty());
  // After disable a bind does not flush; the shadow survives and enable writes it back into a lost table.
  CHECK(gart.bind(4096, pages, kRw) == AmdR600GartStatus::Ok);
  CHECK(bar.writes_to(r6::kVmContext0RequestResponse).empty());
  for (uint32_t i = 0; i < 256; ++i) vram.write64(i * 8, 0);
  CHECK(gart.enable() == AmdR600GartStatus::Ok);
  CHECK(vram.peek64(1 * 8) == (0x5000 | 0x63) && vram.peek64(2 * 8) == (0x6000 | 0x63) && vram.peek64(0) == gart.dummy_entry());
  CHECK(vram.peek64(200 * 8) == gart.dummy_entry());
}

void test_enable_r7xx() {
  FakeDriverTime time;
  for (Family family : {Family::RV770, Family::RV740}) {
    RegisterModel bar("bar2", kBar2);
    flush_answers(bar, 3);   // any nonzero value other than 2 is done
    FakeAmdR600Vram vram(4096 * 2);
    DmaArena arena(1ull << 20);
    AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(family, 0x9440), time);
    AmdR600Gart gart(mmio, arena);
    CHECK(gart.init(vram, kTableMc, kGttStart, kGttBytes, kDummy, kDummy) == AmdR600GartStatus::Ok);
    const uint64_t vram_reads = vram.reads();
    CHECK(gart.enable() == AmdR600GartStatus::Ok);
    CHECK(bar.peek(r7::kVmL2Cntl) == (0x1 | 0x2 | (1u << 9) | (7u << 14)));   // queue size at bits 16:14
    CHECK(bar.peek(r7::kVmL2Cntl3) == (2u << 6));                              // BANK_SELECT(0) | CACHE_UPDATE_MODE(2)
    // t = L1 TLB | fragment | NOT_IN_SYS (3 << 3) | pass-through (0) | TLB size 5 << 15 | queue size 5 << 18.
    const uint32_t t = 0x1 | 0x2 | (3u << 3) | (5u << 15) | (5u << 18);
    for (uint32_t reg : {r7::kMcVmMdL1Tlb0Cntl, r7::kMcVmMdL1Tlb1Cntl, r7::kMcVmMdL1Tlb2Cntl, r7::kMcVmMbL1Tlb0Cntl,
                         r7::kMcVmMbL1Tlb1Cntl, r7::kMcVmMbL1Tlb2Cntl, r7::kMcVmMbL1Tlb3Cntl}) {
      CHECK(bar.peek(reg) == t);
    }
    CHECK(bar.writes_to(r7::kMcVmMdL1Tlb3Cntl).size() == (family == Family::RV740 ? 1u : 0u));
    const AmdR600GenerationRegisters& regs = generation_registers(AmdR600Generation::R7xx);
    CHECK(bar.peek(regs.vm_context0_table_base) == (kTableMc >> 12));
    CHECK(bar.peek(regs.vm_context0_table_start) == (kGttStart >> 12));
    // R7xx without AGP: HDP_DEBUG1 = 0 and a read of the table through BAR 0 instead of the HDP flush register.
    CHECK(bar.writes_to(r6::kHdpDebug1) == std::vector<uint64_t>({0}));
    CHECK(bar.writes_to(r6::kHdpMemCoherencyFlushCntl).empty());
    CHECK(vram.reads() == vram_reads + 1);
    gart.disable();
    CHECK(bar.peek(r7::kVmL2Cntl) == (0x2 | (7u << 14)));
    CHECK(bar.peek(r7::kMcVmMbL1Tlb3Cntl) == ((5u << 15) | (5u << 18)));
  }
  // R7xx on AGP: the HDP flush register as on R6xx.
  RegisterModel bar("bar2", kBar2);
  flush_answers(bar);
  FakeAmdR600Vram vram(4096 * 2);
  DmaArena arena(1ull << 20);
  AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV730, 0x9495, false, true, false), time);
  AmdR600Gart gart(mmio, arena);
  CHECK(gart.init(vram, kTableMc, kGttStart, kGttBytes, kDummy, kDummy) == AmdR600GartStatus::Ok);
  CHECK(gart.enable() == AmdR600GartStatus::Ok);
  CHECK(bar.writes_to(r6::kHdpMemCoherencyFlushCntl) == std::vector<uint64_t>({1}) && bar.writes_to(r6::kHdpDebug1).empty());
  // The 32-bit DMA mask of an AGP board.
  const uint64_t high[] = {0x100000000ull};
  CHECK(gart.bind(0, high, kRw) == AmdR600GartStatus::BadRange);
}

void test_flush_failures() {
  FakeDriverTime time;
  RegisterModel bar("bar2", kBar2);
  FakeAmdR600Vram vram(4096 * 2);
  DmaArena arena(1ull << 20);
  AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV670, 0x9501), time);
  AmdR600Gart gart(mmio, arena);
  CHECK(gart.init(vram, kTableMc, kGttStart, kGttBytes, kDummy, kDummy) == AmdR600GartStatus::Ok);
  // Never answered: timeout after the bound.
  const uint64_t before = time.now_us();
  CHECK(gart.enable() == AmdR600GartStatus::FlushTimeout);
  CHECK(time.now_us() - before >= kGartFlushTimeoutUs);
  // Answered with 2: failure.
  flush_answers(bar, 2);
  CHECK(gart.flush() == AmdR600GartStatus::FlushFailed);
  // Pending for a while, then done.
  bar.define(r6::kVmContext0RequestResponse).on_write(nullptr).script({0x0, 0x0, 0x0, 0x10});
  CHECK(gart.flush() == AmdR600GartStatus::Ok);
  // A dead device reads all-ones: not taken for an answer.
  bar.set_dead(true);
  CHECK(gart.flush() == AmdR600GartStatus::DeviceLost);
  for (AmdR600GartStatus s : {AmdR600GartStatus::Ok, AmdR600GartStatus::OutOfMemory, AmdR600GartStatus::BadRange,
                              AmdR600GartStatus::NotReady, AmdR600GartStatus::FlushTimeout, AmdR600GartStatus::FlushFailed, AmdR600GartStatus::DeviceLost}) {
    CHECK(gart_status_name(s)[0] != '\0');
  }
}

void test_threads() {
  FakeDriverTime time;
  RegisterModel bar("bar2", kBar2);
  flush_answers(bar);
  FakeAmdR600Vram vram(4096 * 2);
  DmaArena arena(1ull << 20);
  AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV770, 0x9440), time);
  AmdR600Gart gart(mmio, arena);
  CHECK(gart.init(vram, kTableMc, kGttStart, kGttBytes, kDummy, kDummy) == AmdR600GartStatus::Ok);
  CHECK(gart.enable() == AmdR600GartStatus::Ok);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&gart, t] {
      for (uint32_t round = 0; round < 50; ++round) {
        uint64_t pages[16];
        for (uint32_t i = 0; i < 16; ++i) pages[i] = (uint64_t{t + 1} << 24) + uint64_t{round * 16 + i} * 4096;
        if (gart.bind(uint64_t{t} * 64 * 4096, pages, kRw) != AmdR600GartStatus::Ok) CHECK(false);
        if (gart.unbind(uint64_t{t} * 64 * 4096 + 8 * 4096, 8) != AmdR600GartStatus::Ok) CHECK(false);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  for (uint32_t t = 0; t < 4; ++t) {
    for (uint32_t i = 0; i < 8; ++i) {
      const uint64_t want = AmdR600Gart::encode((uint64_t{t + 1} << 24) + uint64_t{49 * 16 + i} * 4096, kRw);
      CHECK(gart.shadow_entry(t * 64 + i) == want && vram.peek64((t * 64 + i) * 8) == want);
    }
    for (uint32_t i = 8; i < 16; ++i) CHECK(gart.shadow_entry(t * 64 + i) == gart.dummy_entry());
  }
}

}  // namespace

int main() {
  test_entries();
  test_init_and_bind();
  test_bad_init();
  test_enable_r6xx();
  test_enable_r7xx();
  test_flush_failures();
  test_threads();
  if (g_failed) {
    printf("AmdR600GartTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600GartTest: all passed\n");
  return 0;
}
