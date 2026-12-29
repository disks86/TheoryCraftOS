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

// Host test of the A2xx hang dump (docs/Hardware/Qualcomm/AdrenoA2xx.md 6, 15 and the dump ranges of the Registers companion) on a register model:
// every register of each chip's ranges, the indexed pairs (index written, data read, in order), the debug-bus selectors with RBBM_PM_OVERRIDE2 forced
// to 0xff and put back, the A20x and A22x section sets, the instruction store only when hung, a register window too short for part of it, and
// memory running out at every allocation.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxSnapshot.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;
using drivertest::DmaArena;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t B(uint32_t dword) { return uint64_t{dword} * 4; }

// The debug windows answer with a value derived from the index last written, so the test sees which index each read belonged to.
struct Window {
  RegisterModel regs;
  explicit Window(uint64_t bytes = 0x20000) : regs("a2xx", bytes) {
    auto pair = [this](uint32_t index_reg, uint32_t data_reg, uint32_t tag) {
      regs.define(B(data_reg)).on_read([this, index_reg, tag](uint64_t) -> uint64_t { return tag | static_cast<uint32_t>(regs.peek(B(index_reg))); });
    };
    pair(reg::kCpStateDebugIndex, reg::kCpStateDebugData, 0x10000000u);
    pair(reg::kCpMeCntl, reg::kCpMeStatus, 0x20000000u);
    pair(reg::kRbbmDebugCntl, reg::kRbbmDebugOut, 0x30000000u);
    pair(reg::kPaSuDebugCntl, reg::kPaSuDebugData, 0x40000000u);
    pair(0x0a4e, 0x0a4f, 0x50000000u);
    pair(reg::kRbDebugCntl, reg::kRbDebugData, 0x60000000u);
    pair(reg::kRbDebugCntl, reg::kRbDebugData + 0x1000, 0x70000000u);
    pair(reg::kPcDebugCntl, reg::kPcDebugData, 0x80000000u);
    // The SQ debug registers and their second copy answer with their own offset.
    auto sq = [this](uint32_t dword) { regs.poke(B(dword), 0x90000000u | dword); };
    for (uint32_t bank : {0u, 0x1000u}) {
      sq(0x0D05 + bank);
      for (uint32_t d = 0x0DAE; d <= 0x0DC1; ++d) sq(d + bank);
    }
    sq(0x2309);
    sq(0x230A);
    if (bytes > B(0x5000)) {
      for (uint32_t i = 0; i < 4608 && B(0x5000 + i) < bytes; ++i) regs.poke(B(0x5000 + i), 0xC0000000u | i);
    }
  }
};

uint32_t range_registers(ArrayView<const reg::Range> ranges) {
  uint32_t n = 0;
  for (const reg::Range& r : ranges) n += r.last - r.first + 1;
  return n;
}

// The SQ debug section: 0x0d05, 0x0dae-0x0dc1, then (first bank) 0x2309 and 0x230a, each with its own value.
bool sq_debug_is(ArrayView<const SnapshotValue> values, uint32_t bank) {
  std::vector<uint32_t> want{0x0D05 + bank};
  for (uint32_t d = 0x0DAE; d <= 0x0DC1; ++d) want.push_back(d + bank);
  if (bank == 0) {
    want.push_back(0x2309);
    want.push_back(0x230A);
  }
  if (values.size() != want.size()) return false;
  for (size_t i = 0; i < want.size(); ++i)
    if (values[i].index != want[i] || values[i].value != (0x90000000u | want[i])) return false;
  return true;
}

bool indices_are(ArrayView<const SnapshotValue> values, uint32_t first, uint32_t count, uint32_t tag) {
  if (values.size() != count) return false;
  for (uint32_t i = 0; i < count; ++i)
    if (values[i].index != first + i || values[i].value != (tag | (first + i))) return false;
  return true;
}

void test_a200(DmaArena& arena) {
  Window m;
  m.regs.poke(B(reg::kRbbmPmOverride2), 0x80);
  m.regs.poke(B(reg::kCpScratchReg3), 0x3333);
  AdrenoA2xxSnapshot s(arena);
  CHECK(s.capture(m.regs, chip_info(Model::A200), false));
  CHECK(s.taken() && s.complete());
  CHECK_EQ(s.section(SnapshotSection::Registers).size(), range_registers(ArrayView<const reg::Range>(reg::kDumpA200, 100)));
  uint32_t v = 0;
  CHECK(s.register_value(reg::kCpScratchReg3, &v) && v == 0x3333);
  CHECK(!s.register_value(0x0003, &v));   // not in the A200 ranges
  CHECK(indices_are(s.section(SnapshotSection::CpStateDebug), 0, 0x14, 0x10000000u));
  CHECK(indices_are(s.section(SnapshotSection::MeStatus), 64, 44, 0x20000000u));
  CHECK(indices_are(s.section(SnapshotSection::SxDebug), 0x1B00, 0x1B, 0x30000000u));
  CHECK(indices_are(s.section(SnapshotSection::PaSuDebug), 0, 0x1B, 0x40000000u));
  CHECK(indices_are(s.section(SnapshotSection::MhDebug), 0, 0x40, 0x50000000u));
  const auto cp = s.section(SnapshotSection::CpDebug);
  CHECK_EQ(cp.size(), 32);
  bool same = true;
  for (const SnapshotValue& x : cp) same &= x.index == 0x1628 && x.value == (0x30000000u | 0x1628);
  CHECK(same);
  // A22x only, and the store only when hung.
  CHECK(s.section(SnapshotSection::RbDebug).empty() && s.section(SnapshotSection::PcDebug).empty() && s.section(SnapshotSection::GrasDebug).empty());
  CHECK(s.section(SnapshotSection::MiuDebug).empty() && s.section(SnapshotSection::InstructionStore).empty());
  // The SQ debug registers on every chip (0x0d05 and SQ_DEBUG_MISC_0/1 are outside the A200 ranges); the second copy on A22x only.
  CHECK_EQ(s.section(SnapshotSection::SqDebug).size(), kSqDebugCount);
  CHECK_EQ(kSqDebugCount, 23);
  CHECK(sq_debug_is(s.section(SnapshotSection::SqDebug), 0));
  CHECK(s.section(SnapshotSection::SqDebugBank2).empty());
  // The debug bus with the clocks forced on, then the old value; RBBM_DEBUG_CNTL back to 0 after each selector group.
  const std::vector<uint64_t> pm = m.regs.writes_to(B(reg::kRbbmPmOverride2));
  CHECK(pm.size() == 2 && pm[0] == 0xFF && pm[1] == 0x80);
  const std::vector<uint64_t> cntl = m.regs.writes_to(B(reg::kRbbmDebugCntl));
  CHECK(cntl.size() == 0x1B + 1 + 32 + 1 && cntl[0] == 0x1B00 && cntl[0x1A] == 0x1B1A && cntl[0x1B] == 0 && cntl.back() == 0);
  // Order: the SX selectors come before the PA_SU indices, which come before the CP selector.
  const auto writes = m.regs.writes();
  int64_t sx = -1, pasu = -1, cpsel = -1;
  for (size_t i = 0; i < writes.size(); ++i) {
    if (sx < 0 && writes[i].offset == B(reg::kRbbmDebugCntl) && writes[i].value == 0x1B00) sx = static_cast<int64_t>(i);
    if (pasu < 0 && writes[i].offset == B(reg::kPaSuDebugCntl)) pasu = static_cast<int64_t>(i);
    if (cpsel < 0 && writes[i].offset == B(reg::kRbbmDebugCntl) && writes[i].value == 0x1628) cpsel = static_cast<int64_t>(i);
  }
  CHECK(sx >= 0 && sx < pasu && pasu < cpsel);
  // Copies.
  AdrenoA2xxSnapshot copy(arena);
  CHECK(copy.copy_from(s));
  CHECK(copy.values().size() == s.values().size() && copy.parts().size() == s.parts().size() && copy.complete());
  s.clear();
  CHECK(!s.taken() && s.values().empty());
}

void test_a225_hung(DmaArena& arena) {
  Window m;
  AdrenoA2xxSnapshot s(arena);
  CHECK(s.capture(m.regs, chip_info(Model::A225), true));
  CHECK(s.complete());
  CHECK_EQ(s.section(SnapshotSection::Registers).size(), range_registers(ArrayView<const reg::Range>(reg::kDumpA225, 109)));
  CHECK(s.section(SnapshotSection::PaSuDebug).empty());
  CHECK(indices_are(s.section(SnapshotSection::RbDebug), 0, 8, 0x60000000u));
  CHECK(indices_are(s.section(SnapshotSection::RbDebugBank2), 0, 8, 0x70000000u));
  CHECK(indices_are(s.section(SnapshotSection::PcDebug), 0, 8, 0x80000000u));
  CHECK(indices_are(s.section(SnapshotSection::GrasDebug), 0, 4, 0x40000000u));   // the PA_SU offsets on A22x
  CHECK(indices_are(s.section(SnapshotSection::MiuDebug), 0x1600, 16, 0x30000000u));
  CHECK(sq_debug_is(s.section(SnapshotSection::SqDebug), 0));
  CHECK_EQ(s.section(SnapshotSection::SqDebugBank2).size(), kSqDebugBank2Count);
  CHECK(sq_debug_is(s.section(SnapshotSection::SqDebugBank2), 0x1000));
  const auto store = s.section(SnapshotSection::InstructionStore);
  CHECK_EQ(store.size(), 1536 * 3);
  CHECK(store.size() == 4608 && store[4607].index == 4607 && store[4607].value == (0xC0000000u | 4607));
  // A220: the 512-instruction store.
  AdrenoA2xxSnapshot a220(arena);
  CHECK(a220.capture(m.regs, chip_info(Model::A220), true));
  CHECK_EQ(a220.section(SnapshotSection::InstructionStore).size(), 512 * 3);
  CHECK_EQ(a220.section(SnapshotSection::Registers).size(), range_registers(ArrayView<const reg::Range>(reg::kDumpA220, 102)));
  for (uint32_t i = 0; i < kSnapshotSections; ++i) CHECK(snapshot_section_name(static_cast<SnapshotSection>(i))[0] != '?');
}

void test_short_window(DmaArena& arena) {
  // A window that ends at 0x4000 (the constant files and the store are beyond it): those reads are skipped, the rest is there.
  Window m(B(0x4000));
  AdrenoA2xxSnapshot s(arena);
  CHECK(s.capture(m.regs, chip_info(Model::A225), true));
  CHECK(!s.complete());
  uint32_t v = 0;
  CHECK(!s.register_value(0x4000, &v));
  CHECK(s.register_value(reg::kRbbmStatus, &v));
  CHECK(s.section(SnapshotSection::InstructionStore).empty());
  CHECK_EQ(s.section(SnapshotSection::RbDebugBank2).size(), 8);   // 0x1f27 is inside
  CHECK(sq_debug_is(s.section(SnapshotSection::SqDebug), 0) && sq_debug_is(s.section(SnapshotSection::SqDebugBank2), 0x1000));
  CHECK(m.regs.violations().empty());
  // Too short for the RB bank 2 data register.
  Window tiny(B(0x1000));
  AdrenoA2xxSnapshot t(arena);
  CHECK(t.capture(tiny.regs, chip_info(Model::A220), false));
  CHECK(!t.complete());
  CHECK(t.section(SnapshotSection::RbDebugBank2).empty());
  // The first SQ bank's 0x0d05 and 0x0dae-0x0dc1 are inside; SQ_DEBUG_MISC_0/1 and the second copy are not.
  CHECK_EQ(t.section(SnapshotSection::SqDebug).size(), kSqDebugBank2Count);
  CHECK(t.section(SnapshotSection::SqDebugBank2).empty());
  CHECK(tiny.regs.violations().empty());
}

void test_out_of_memory(DmaArena& arena) {
  const uint64_t heap = arena.live_heap_allocations();
  Window m;
  for (uint32_t n = 0;; ++n) {
    AdrenoA2xxSnapshot s(arena);
    arena.fail_after(n);
    const bool any = s.capture(m.regs, chip_info(Model::A220), true);
    arena.clear_failures();
    // Whatever was kept is consistent: every part lies inside the values.
    for (const SnapshotPart& p : s.parts()) CHECK(p.first + p.count <= s.values().size());
    if (s.complete()) {
      CHECK(any);
      break;
    }
    if (n > 200) {
      CHECK(false);
      break;
    }
  }
  CHECK_EQ(arena.live_heap_allocations(), heap);
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  test_a200(arena);
  test_a225_hung(arena);
  test_short_window(arena);
  test_out_of_memory(arena);
  CHECK_EQ(arena.live_heap_allocations(), heap);
  if (g_failed) {
    printf("AdrenoA2xxSnapshotTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxSnapshotTest: all passed\n");
  return 0;
}
