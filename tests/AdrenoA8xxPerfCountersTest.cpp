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

// Performance counters (AdrenoA8xx.PerfCounters.md): the generated group table against rows of the companion, countable validation, a select
// written through the group's pipe and to its slice selects, the BV select offset, the power-up-list triples that make the select survive IFPC
// (with RBBM_PERFCTR_CNTL last), release, the replay after slumber, the flushed 64-bit read, and every refusal.
#include <stdint.h>
#include <stdio.h>
#include "FakeAdrenoA8xxBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPerfCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a8xx;
using drivertest::a8xx_chip;
using drivertest::FakeAdrenoA8xxBoard;
namespace g = reg::gpu;
using ListStatus = adreno_gmu::AdrenoGmuPowerUpList::Status;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t group(const char* name) {
  const Optional<uint32_t> index = find_perf_group(name);
  return index.has_value() ? index.value() : 0xffffffffu;
}

void test_tables() {
  CHECK(perf::kGroupCount == 28);
  const perf::PerfGroup& cp = perf::kGroups[group("CP")];
  CHECK(cp.counters == 14 && cp.reserved_mask == 1 && cp.select == 0x8d0 && cp.counter == 0x1b0 && cp.pipe == Pipe::None);
  const perf::PerfGroup& bv_sp = perf::kGroups[group("BV_SP")];
  CHECK(bv_sp.pipe == Pipe::Bv && bv_sp.counters == 12 && bv_sp.select == 0xae80 && bv_sp.select_offset == 24 && bv_sp.counter == 0x2fc);
  const perf::PerfGroup& vpc = perf::kGroups[group("VPC")];
  CHECK(vpc.slice_select_count == 2 && vpc.slice_select[0] == 0x9750 && vpc.slice_select[1] == 0x9670);
  CHECK(!find_perf_group("GBIF").has_value() && !find_perf_group("").has_value());
  // Countables: CP lists 0..90, VFD 0..27, SP 0..204.
  CHECK(countable_valid(cp, 0) && countable_valid(cp, 90) && !countable_valid(cp, 91) && !countable_valid(cp, 256) && !countable_valid(cp, ~0u));
  CHECK(countable_valid(perf::kGroups[group("VFD")], 27) && !countable_valid(perf::kGroups[group("VFD")], 28));
  CHECK(countable_valid(bv_sp, 204) && !countable_valid(bv_sp, 205));
  CHECK(perf_aperture(bv_sp) == (2u << 12) && perf_aperture(cp) == 0 && perf_aperture(perf::kGroups[group("SP")]) == (1u << 12));
  for (uint32_t s = 0; s <= static_cast<uint32_t>(PerfStatus::FlushTimeout); ++s) CHECK(perf_status_name(static_cast<PerfStatus>(s))[0] != 'u');
}

struct Fixture {
  Fixture() : board(a8xx_chip(Chip::A840)), counters(board.rig.aperture, board.rig.map, board.power_up_list, board.rig.time) {
    up = board.bring_up(1);
    base = board.power_up_list.dynamic_count();
    board.rig.gpu.clear_log();
  }
  // The perf-counter triples of the dynamic list, after the static ones.
  uint32_t first_triple() const {
    const auto& l = board.power_up_list;
    return adreno_gmu::AdrenoGmuPowerUpList::kHeaderDwords + (l.ifpc_count() + l.preemption_count()) * 2 + l.static_dynamic_count() * 3;
  }
  FakeAdrenoA8xxBoard board;
  AdrenoA8xxPerfCounters counters;
  uint32_t base = 0;
  bool up = false;
};

void test_program_pipe() {
  Fixture f;
  CHECK(f.up && f.board.power_up_list.filled());
  const uint32_t sp = group("SP");
  CHECK(f.counters.program(sp, 3, 42) == PerfStatus::Ok);
  // Written through BR (pipe 1) only.
  bool through_br = false, elsewhere = false;
  for (const auto& a : f.board.rig.gpu.register_writes()) {
    if (a.reg != 0xae80 + 3) continue;
    through_br |= ((a.aperture >> 12) & 0xf) == 1 && a.value == 42;
    elsewhere |= ((a.aperture >> 12) & 0xf) != 1;
  }
  CHECK(through_br && !elsewhere && f.board.rig.gpu.peek(0xae83, 1) == 42);
  // The triple and RBBM_PERFCTR_CNTL = 1 behind it; the register itself was enabled.
  const uint32_t t = f.first_triple();
  CHECK(f.board.power_up_list.word(t) == (1u << 12) && f.board.power_up_list.word(t + 1) == 0xae83 && f.board.power_up_list.word(t + 2) == 42);
  CHECK(f.board.power_up_list.word(t + 4) == g::kRbbmPerfctrCntl && f.board.power_up_list.word(t + 5) == 1);
  CHECK(f.board.power_up_list.dynamic_count() == f.base + 2 && f.board.rig.gpu.peek(g::kRbbmPerfctrCntl) == 1);
  CHECK(f.counters.programmed(sp, 3).has_value() && f.counters.programmed(sp, 3).value() == 42 && f.counters.programmed_count() == 1);
  // Reprogramming replaces the triple's value.
  CHECK(f.counters.program(sp, 3, 7) == PerfStatus::Ok);
  CHECK(f.board.power_up_list.word(t + 2) == 7 && f.board.power_up_list.dynamic_count() == f.base + 2 && f.counters.programmed_count() == 1);
  // The BV copy of SP counter 0 sits at select 0xae80 + 24, through pipe BV.
  CHECK(f.counters.program(group("BV_SP"), 0, 5) == PerfStatus::Ok);
  CHECK(f.board.rig.gpu.peek(0xae80 + 24, 2) == 5);
  CHECK(f.board.power_up_list.word(t + 3) == (2u << 12) && f.board.power_up_list.word(t + 4) == 0xae80 + 24);
  CHECK(f.board.power_up_list.word(t + 7) == g::kRbbmPerfctrCntl);
  // Release keeps the order; the last one drops RBBM_PERFCTR_CNTL too.
  CHECK(f.counters.release(sp, 3) == PerfStatus::Ok);
  CHECK(f.board.power_up_list.word(t + 1) == 0xae80 + 24 && f.board.power_up_list.word(t + 4) == g::kRbbmPerfctrCntl);
  CHECK(f.counters.release(group("BV_SP"), 0) == PerfStatus::Ok);
  CHECK(f.board.power_up_list.dynamic_count() == f.base && f.board.rig.gpu.peek(g::kRbbmPerfctrCntl) == 0 && f.counters.programmed_count() == 0);
  CHECK(f.counters.release(sp, 3) == PerfStatus::NotProgrammed);
}

void test_slices_and_global() {
  Fixture f;
  // VPC: the main select and both slice select arrays, all through BR and all listed.
  CHECK(f.counters.program(group("VPC"), 2, 9) == PerfStatus::Ok);
  CHECK(f.board.rig.gpu.peek(0x9692, 1) == 9 && f.board.rig.gpu.peek(0x9752, 1) == 9 && f.board.rig.gpu.peek(0x9672, 1) == 9);
  const uint32_t t = f.first_triple();
  CHECK(f.board.power_up_list.word(t + 1) == 0x9692 && f.board.power_up_list.word(t + 4) == 0x9752 && f.board.power_up_list.word(t + 7) == 0x9672);
  CHECK(f.board.power_up_list.dynamic_count() == f.base + 4);
  // BV_VPC: the slice arrays take the select offset as well.
  CHECK(f.counters.program(group("BV_VPC"), 1, 3) == PerfStatus::Ok);
  CHECK(f.board.rig.gpu.peek(0x9690 + 7, 2) == 3 && f.board.rig.gpu.peek(0x9750 + 7, 2) == 3 && f.board.rig.gpu.peek(0x9670 + 7, 2) == 3);
  // UCHE: global (pipe NONE), aperture word 0.
  f.board.rig.gpu.clear_log();
  CHECK(f.counters.program(group("UCHE"), 23, 1) == PerfStatus::Ok);
  for (const auto& a : f.board.rig.gpu.register_writes())
    if (a.reg == 0xe20 + 23) CHECK(((a.aperture >> 12) & 0xf) == 0);
  CHECK(f.board.rig.gpu.peek(0xe20 + 23) == 1);
  // BV_CP: CP select array at offset 14, global; CP counter 0 is the kernel's.
  CHECK(f.counters.program(group("BV_CP"), 6, 4) == PerfStatus::Ok && f.board.rig.gpu.peek(0x8d0 + 20) == 4);
  CHECK(f.counters.program(group("CP"), 0, 1) == PerfStatus::Reserved);
  CHECK(f.counters.program(group("CP"), 13, 3) == PerfStatus::Ok);
}

void test_refusals() {
  Fixture f;
  CHECK(f.counters.program(perf::kGroupCount, 0, 0) == PerfStatus::BadGroup);
  CHECK(f.counters.program(group("VSC"), 2, 0) == PerfStatus::BadCounter);
  CHECK(f.counters.program(group("VSC"), 1, 8) == PerfStatus::BadCountable);
  CHECK(f.counters.release(perf::kGroupCount, 0) == PerfStatus::BadGroup && f.counters.release(group("CP"), 0) == PerfStatus::Reserved);
  uint64_t value = 0;
  CHECK(f.counters.read(perf::kGroupCount, 0, &value) == PerfStatus::BadGroup && f.counters.read(group("RB"), 8, &value) == PerfStatus::BadCounter);
  CHECK(!f.counters.programmed(perf::kGroupCount, 0).has_value() && !f.counters.programmed(0, 99).has_value());
  CHECK(f.board.rig.gpu.register_writes().empty());
  // A list that was never filled: nothing is written to the selects, nothing recorded.
  FakeAdrenoA8xxBoard bare(a8xx_chip(Chip::A840));
  CHECK(bare.prepare(1));
  AdrenoA8xxPerfCounters c(bare.rig.aperture, bare.rig.map, bare.power_up_list, bare.rig.time);
  CHECK(c.program(group("SP"), 0, 1) == PerfStatus::ListFailed && c.list_status() == ListStatus::NotFilled && c.programmed_count() == 0);
  CHECK(bare.rig.gpu.peek(0xae80, 1) == 0);
  // The CP holds the list's lock for the whole second: refused, the record unchanged.
  Fixture busy;
  uint8_t* words = busy.board.resolve(busy.board.power_up_list.gpu_address(), 16);
  CHECK(words != nullptr);
  if (words != nullptr) {
    const uint32_t one = 1;
    __builtin_memcpy(words, &one, 4);   // gpu_req = 1: the CP is editing
    busy.board.rig.gpu.clear_log();
    CHECK(busy.counters.program(group("VPC"), 0, 1) == PerfStatus::ListFailed && busy.counters.list_status() == ListStatus::Busy);
    CHECK(busy.counters.programmed_count() == 0 && busy.board.power_up_list.dynamic_count() == busy.base);
    bool selected = false;
    for (const auto& a : busy.board.rig.gpu.register_writes()) selected |= a.reg == 0x9690;
    CHECK(!selected);
    const uint32_t zero = 0;
    __builtin_memcpy(words, &zero, 4);
    CHECK(busy.counters.program(group("VPC"), 0, 1) == PerfStatus::Ok && busy.board.power_up_list.dynamic_count() == busy.base + 4);
  }
}

void test_restore_and_read() {
  Fixture f;
  CHECK(f.counters.program(group("SP"), 1, 11) == PerfStatus::Ok && f.counters.program(group("VPC"), 0, 2) == PerfStatus::Ok &&
        f.counters.program(group("UCHE"), 4, 6) == PerfStatus::Ok);
  // Slumber: GX lost every register.
  f.board.rig.gpu.power_cycle();
  CHECK(f.board.rig.gpu.peek(0xae81, 1) == 0 && f.board.rig.gpu.peek(g::kRbbmPerfctrCntl) == 0);
  CHECK(f.counters.restore_after_power_up() == 3);
  CHECK(f.board.rig.gpu.peek(0xae81, 1) == 11 && f.board.rig.gpu.peek(0x9690, 1) == 2 && f.board.rig.gpu.peek(0x9750, 1) == 2 &&
        f.board.rig.gpu.peek(0x9670, 1) == 2 && f.board.rig.gpu.peek(0xe24) == 6 && f.board.rig.gpu.peek(g::kRbbmPerfctrCntl) == 1);
  // The 64-bit read after a flush: low word first.
  f.board.rig.gpu.poke(g::kRbbmPerfctrFlushHostStatus, 1);
  f.board.rig.gpu.poke(0x26e + 2, 0x89abcdef);
  f.board.rig.gpu.poke(0x26e + 3, 0x01234567);
  f.board.rig.gpu.clear_log();
  uint64_t value = 0;
  CHECK(f.counters.read(group("SP"), 1, &value) == PerfStatus::Ok && value == 0x0123456789abcdefull);
  bool flushed = false;
  for (const auto& a : f.board.rig.gpu.register_writes()) flushed |= a.reg == g::kRbbmPerfctrFlushHostCmd && a.value == 1;
  CHECK(flushed);
  f.board.rig.gpu.poke(g::kRbbmPerfctrFlushHostStatus, 0);
  CHECK(f.counters.read(group("SP"), 1, &value) == PerfStatus::FlushTimeout);
  // Nothing programmed: nothing to restore.
  Fixture empty;
  CHECK(empty.counters.restore_after_power_up() == 0 && empty.board.rig.gpu.register_writes().empty());
}

}  // namespace

int main() {
  test_tables();
  test_program_pipe();
  test_slices_and_global();
  test_refusals();
  test_restore_and_read();
  if (g_failed != 0) {
    printf("AdrenoA8xxPerfCountersTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxPerfCountersTest: all passed\n");
  return 0;
}
