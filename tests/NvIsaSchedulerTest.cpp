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

// Host test of the scheduler (NvIsaScheduler): stall counts, scoreboards, wait masks, the inserted NOPs and TEXDEPBARs, the serial mode
// and the failure paths (docs/Hardware/Nvidia/ShaderIsa.md 6.3, 6.4, 6.6). Small programs are checked against schedules worked out by hand;
// random straight-line programs of every generation are checked for hazards by replaying the schedule cycle by cycle.
#include <stdio.h>
#include <stdlib.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaLatency.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaScheduler.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kNop = ScheduledInstr::kNop, kBar = ScheduledInstr::kTexDepBar;

Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

SchedInstr make(SchedOp op, SchedReg dst = {}, SchedReg s0 = {}, SchedReg s1 = {}, SchedReg s2 = {}) {
  SchedInstr i;
  i.op = op;
  i.dst[0] = dst;
  i.src[0] = s0;
  i.src[1] = s1;
  i.src[2] = s2;
  return i;
}
SchedReg R(uint8_t n) { return SchedReg::gpr(n); }

struct Run {
  drivertest::DmaArena arena{8ull << 20};
  List<ScheduledInstr> out{arena};
  List<uint32_t> starts{arena};
  ScheduleError error = ScheduleError::None;
};

void run(Run& r, const Generation& g, ArrayView<const SchedInstr> program, ArrayView<const SchedBlock> blocks, ScheduleMode mode = ScheduleMode::Normal) {
  r.error = schedule_program(g, program, blocks, mode, r.arena, r.out, r.starts);
}

void one_block(Run& r, const Generation& g, ArrayView<const SchedInstr> program, ScheduleMode mode = ScheduleMode::Normal) {
  SchedBlock b;
  b.count = static_cast<uint32_t>(program.size());
  run(r, g, program, ArrayView<const SchedBlock>(&b, 1), mode);
}

bool entry(const Run& r, uint32_t k, uint32_t instruction, uint32_t stall) {
  if (k >= r.out.count()) return false;
  const ScheduledInstr& e = r.out[k];
  return e.instruction == instruction && e.stall == stall && (e.control.stall == stall || e.control.stall == 0);
}

void test_maxwell_basic() {
  const Generation m = gen(0x124);
  const SchedInstr p1[] = {make(SchedOp::FAdd, R(0), R(1), R(2)), make(SchedOp::FMul, R(3), R(0), R(0)), make(SchedOp::Exit)};
  Run r;
  one_block(r, m, p1);
  CHECK(r.error == ScheduleError::None && r.out.count() == 4 && r.starts.count() == 1 && r.starts[0] == 0);
  CHECK(entry(r, 0, 0, 6) && entry(r, 1, 1, 1) && entry(r, 2, 2, 13) && entry(r, 3, kNop, 2));   // RAW 6; EXIT 13 then the stall-2 NOP
  CHECK(r.out[0].control.write_barrier == kNoBarrier && r.out[0].control.wait_mask == 0 && r.out[0].control.stall == 6);

  // A load: write scoreboard 0, its reader waits and the load stalls 2 (the barrier takes a cycle to be set).
  const SchedInstr p2[] = {make(SchedOp::Ld, R(0), R(1)), make(SchedOp::FAdd, R(2), R(0), R(0)), make(SchedOp::Exit)};
  Run r2;
  one_block(r2, m, p2);
  CHECK(r2.error == ScheduleError::None && entry(r2, 0, 0, 2) && entry(r2, 1, 1, 1));
  CHECK(r2.out[0].control.write_barrier == 0 && r2.out[0].control.read_barrier == kNoBarrier && r2.out[1].control.wait_mask == 1);
  CHECK(r2.out[2].control.wait_mask == 0);   // released by the FADD's wait

  // A source overwritten later: read scoreboard.
  const SchedInstr p3[] = {make(SchedOp::Ld, R(0), R(1)), make(SchedOp::Mov, R(1), R(5)), make(SchedOp::Exit)};
  Run r3;
  one_block(r3, m, p3);
  CHECK(r3.error == ScheduleError::None && r3.out[0].control.write_barrier == kNoBarrier && r3.out[0].control.read_barrier == 0);
  CHECK(r3.out[1].control.wait_mask == 1 && r3.out[0].stall == 2);

  // Seven loads: the seventh frees the oldest scoreboard by waiting on it.
  SchedInstr p4[15];
  for (uint8_t i = 0; i < 7; ++i) p4[i] = make(SchedOp::Ld, R(i), R(20));
  for (uint8_t i = 0; i < 7; ++i) p4[7 + i] = make(SchedOp::Mov, R(static_cast<uint8_t>(10 + i)), R(i));
  p4[14] = make(SchedOp::Exit);
  Run r4;
  one_block(r4, m, p4);
  CHECK(r4.error == ScheduleError::None);
  CHECK(r4.out[5].control.write_barrier == 5 && r4.out[6].control.write_barrier == 0 && r4.out[6].control.wait_mask == 1);
  CHECK(r4.out[7].control.wait_mask == 0 && r4.out[8].control.wait_mask == 2 && r4.out[13].control.wait_mask == 1);
}

void test_loops_and_blocks() {
  const Generation m = gen(0x124);
  SchedInstr bra = make(SchedOp::Bra);
  bra.guard = 0;
  const SchedInstr p[] = {make(SchedOp::Mov, R(1), R(9)), make(SchedOp::FAdd, R(2), R(0), R(0)), make(SchedOp::Ld, R(0), R(1)), bra,
                          make(SchedOp::Exit)};
  SchedBlock b[3];
  b[0].first = 0, b[0].count = 1, b[0].successors[0] = 1;
  b[1].first = 1, b[1].count = 3, b[1].successors[0] = 1, b[1].successors[1] = 2;
  b[2].first = 4, b[2].count = 1;
  Run r;
  run(r, m, p, b);
  CHECK(r.error == ScheduleError::None && r.starts.count() == 3);
  uint32_t ld = 0, br = 0;
  for (uint32_t k = 0; k < r.out.count(); ++k) {
    if (r.out[k].instruction == 2) ld = k;
    if (r.out[k].instruction == 3) br = k;
  }
  const uint8_t sb = r.out[ld].control.write_barrier;
  CHECK(sb != kNoBarrier && ((r.out[br].control.wait_mask >> sb) & 1) != 0);   // the loop brings the FADD back: scoreboarded, BRA waits

  // A fixed latency that crosses a block boundary is paid with a NOP at the start of the next block.
  const SchedInstr q[] = {make(SchedOp::FAdd, R(0), R(1), R(2)), make(SchedOp::FMul, R(3), R(0), R(0)), make(SchedOp::Exit)};
  SchedBlock c[2];
  c[0].first = 0, c[0].count = 1, c[0].successors[0] = 1;
  c[1].first = 1, c[1].count = 2;
  Run r2;
  run(r2, m, q, c);
  CHECK(r2.error == ScheduleError::None && r2.starts.count() == 2 && r2.starts[1] == 1);
  CHECK(entry(r2, 0, 0, 1) && entry(r2, 1, kNop, 5) && entry(r2, 2, 1, 1) && entry(r2, 3, 2, 13) && entry(r2, 4, kNop, 2));
}

void test_turing_split() {
  const Generation t = gen(0x164);
  SchedInstr hmma = make(SchedOp::Hmma, R(0), R(4), R(6));
  hmma.mma_shape = MmaShape::M16N8K16;
  const SchedInstr p[] = {hmma, make(SchedOp::IAdd3, R(8), R(0)), make(SchedOp::Exit)};
  Run r;
  one_block(r, t, p);
  CHECK(r.error == ScheduleError::None && r.out.count() == 4);
  CHECK(entry(r, 0, 0, 15) && entry(r, 1, kNop, 7) && entry(r, 2, 1, 1) && entry(r, 3, 2, 1));   // 22 cycles split 15 + 7
  CHECK(r.out[0].control.write_barrier == 0 && r.out[2].control.wait_mask == 1);

  // Volta: yield on NANOSLEEP and BSYNC, the trailing NOP after NANOSLEEP (5 cycles).
  const SchedInstr y[] = {make(SchedOp::Nanosleep, {}, R(1)), make(SchedOp::BSync, {}, SchedReg::barrier(0)), make(SchedOp::Exit)};
  Run r2;
  one_block(r2, gen(0x140), y);
  CHECK(r2.error == ScheduleError::None && entry(r2, 0, 0, 5) && entry(r2, 1, kNop, 2) && r2.out[0].control.yield && r2.out[2].control.yield);
  CHECK(!r2.out[1].control.yield && !r2.out[3].control.yield);
}

void test_kepler() {
  const Generation k = gen(0xf0);
  const SchedInstr p[] = {make(SchedOp::Tex, R(0), R(4)), make(SchedOp::Tex, R(1), R(5)), make(SchedOp::FAdd, R(2), R(0), R(0)), make(SchedOp::Exit)};
  Run r;
  one_block(r, k, p);
  CHECK(r.error == ScheduleError::None && r.out.count() == 6);
  CHECK(entry(r, 0, 0, 17) && entry(r, 1, 1, 17) && entry(r, 2, kBar, 5) && r.out[2].texdepbar == 1);
  CHECK(entry(r, 3, 2, 1) && entry(r, 4, kBar, 5) && r.out[4].texdepbar == 0 && entry(r, 5, 3, 15));
  uint8_t byte = 0;
  ArrayView<const SchedInstr> program(p);
  CHECK(kepler_schedule_byte(r.out[0], program, &byte) && byte == 0x30);
  CHECK(kepler_schedule_byte(r.out[2], program, &byte) && byte == 0xc2);
  CHECK(kepler_schedule_byte(r.out[3], program, &byte) && byte == 0x20);
  CHECK(kepler_schedule_byte(r.out[5], program, &byte) && byte == 0x2e);
  ScheduledInstr bad;
  bad.instruction = 9;
  CHECK(!kepler_schedule_byte(bad, program, &byte));
  bad.instruction = kNop;
  bad.stall = 33;
  CHECK(!kepler_schedule_byte(bad, program, &byte));
  const SchedInstr ast[] = {make(SchedOp::ASt, {}, R(0), R(1)), make(SchedOp::Sync), make(SchedOp::Exit)};
  ScheduledInstr e;
  e.instruction = 0;
  e.stall = 3;
  CHECK(kepler_schedule_byte(e, ArrayView<const SchedInstr>(ast), &byte) && byte == 0x42);
  e.instruction = 1;
  CHECK(kepler_schedule_byte(e, ArrayView<const SchedInstr>(ast), &byte) && byte == 0x00);

  // SM 3.0: MEMBAR waits for the predicate write; SM 3.5 does not.
  const SchedInstr mb[] = {make(SchedOp::ISetP, SchedReg::pred(0), R(1), R(2)), make(SchedOp::MemBar), make(SchedOp::Exit)};
  Run r30, r35;
  one_block(r30, gen(0xe4), mb);
  one_block(r35, k, mb);
  CHECK(r30.error == ScheduleError::None && entry(r30, 0, 0, 13) && entry(r30, 1, 1, 16));
  CHECK(r35.error == ScheduleError::None && entry(r35, 0, 0, 1));

  // A texture result outstanding when control falls into a merge block is drained there.
  const SchedInstr d[] = {make(SchedOp::Tex, R(0), R(4)), make(SchedOp::FAdd, R(2), R(3), R(3)), make(SchedOp::FAdd, R(5), R(0), R(0)),
                          make(SchedOp::Exit)};
  SchedBlock db[3];
  db[0].first = 0, db[0].count = 1, db[0].successors[0] = 1, db[0].successors[1] = 2;
  db[1].first = 1, db[1].count = 1, db[1].successors[0] = 2;
  db[2].first = 2, db[2].count = 2;
  Run rd;
  run(rd, k, d, db);
  CHECK(rd.error == ScheduleError::None && entry(rd, 1, kBar, 5) && rd.out[1].texdepbar == 0);
}

void test_serial() {
  const SchedInstr p[] = {make(SchedOp::FAdd, R(0), R(1), R(2)), make(SchedOp::Ld, R(3), R(0)), make(SchedOp::Bar),
                          make(SchedOp::FMul, R(4), R(3), R(3)), make(SchedOp::Exit)};
  Run r;
  one_block(r, gen(0x124), p, ScheduleMode::Serial);
  CHECK(r.error == ScheduleError::None && r.out.count() == 5);
  CHECK(entry(r, 0, 0, 2) && r.out[0].control.wait_mask == 0 && r.out[0].control.write_barrier == 0 && r.out[0].control.read_barrier == 1);
  CHECK(entry(r, 1, 1, 2) && r.out[1].control.wait_mask == 3);
  CHECK(entry(r, 2, 2, 13) && r.out[2].control.yield && r.out[2].control.wait_mask == 0 && r.out[2].control.write_barrier == kNoBarrier);
  CHECK(entry(r, 3, 3, 2) && r.out[3].control.wait_mask == 3 && entry(r, 4, 4, 13) && r.out[4].control.wait_mask == 0x3f);

  // Guards and BAR in normal mode on Maxwell.
  SchedInstr guarded = make(SchedOp::FAdd, R(3), R(4), R(5));
  guarded.guard = 0;
  const SchedInstr q[] = {make(SchedOp::ISetP, SchedReg::pred(0), R(1), R(2)), guarded, make(SchedOp::Bar), make(SchedOp::Exit)};
  Run r2;
  one_block(r2, gen(0x124), q);
  CHECK(r2.error == ScheduleError::None && entry(r2, 0, 0, 13) && entry(r2, 1, 1, 1) && entry(r2, 2, 2, 13) && r2.out[2].control.yield);
  CHECK(entry(r2, 3, kNop, 2) && entry(r2, 4, 3, 13) && entry(r2, 5, kNop, 2));
}

void test_errors() {
  const SchedInstr p[] = {make(SchedOp::FAdd, R(0), R(1), R(2)), make(SchedOp::Exit)};
  Run r;
  one_block(r, gen(0xc0), p);
  CHECK(r.error == ScheduleError::NotScheduled && r.out.count() == 0);
  one_block(r, gen(0x50), p);
  CHECK(r.error == ScheduleError::NotScheduled);
  SchedBlock gap[2];
  gap[0].count = 1;
  gap[1].first = 2, gap[1].count = 1;
  run(r, gen(0x124), p, gap);
  CHECK(r.error == ScheduleError::BadProgram && r.out.count() == 0 && r.starts.count() == 0);
  SchedBlock bad_succ;
  bad_succ.count = 2;
  bad_succ.successors[0] = 1;
  run(r, gen(0x124), p, ArrayView<const SchedBlock>(&bad_succ, 1));
  CHECK(r.error == ScheduleError::BadProgram);
  SchedBlock short_block;
  short_block.count = 1;
  run(r, gen(0x124), p, ArrayView<const SchedBlock>(&short_block, 1));
  CHECK(r.error == ScheduleError::BadProgram);
  const SchedInstr bad_pred[] = {make(SchedOp::ISetP, SchedReg{SchedFile::Pred, 7, 2}, R(1))};
  one_block(r, gen(0x124), bad_pred);
  CHECK(r.error == ScheduleError::BadProgram);
  const SchedInstr ugpr_on_maxwell[] = {make(SchedOp::Mov, SchedReg::ugpr(1), R(1))};
  one_block(r, gen(0x124), ugpr_on_maxwell);
  CHECK(r.error == ScheduleError::BadProgram);
  const SchedInstr gpr_range[] = {make(SchedOp::Mov, SchedReg::gpr(254, 4), R(1))};
  one_block(r, gen(0x124), gpr_range);
  CHECK(r.error == ScheduleError::BadProgram);
  SchedInstr bad_guard = make(SchedOp::Mov, R(0), R(1));
  bad_guard.guard = 9;
  const SchedInstr bg[] = {bad_guard};
  one_block(r, gen(0x124), bg);
  CHECK(r.error == ScheduleError::BadProgram);
  SchedBlock none;
  CHECK(schedule_program(gen(0x124), ArrayView<const SchedInstr>(), ArrayView<const SchedBlock>(), ScheduleMode::Normal, r.arena, r.out, r.starts) ==
        ScheduleError::None && r.out.count() == 0);
  (void)none;

  // Out of memory at every allocation: an error, nothing left allocated.
  const SchedInstr big[] = {make(SchedOp::Tex, R(0), R(4)), make(SchedOp::Ld, R(1), R(0)), make(SchedOp::FAdd, R(2), R(1), R(0)), make(SchedOp::Exit)};
  for (const uint32_t chipset : {0xf0u, 0x124u, 0x172u}) {
    bool done = false;
    for (uint32_t n = 0; n < 200 && !done; ++n) {
      drivertest::DmaArena arena(4ull << 20);
      const uint64_t before = arena.live_heap_allocations();
      {
        List<ScheduledInstr> out(arena);
        List<uint32_t> starts(arena);
        SchedBlock b;
        b.count = 4;
        arena.fail_after(n);
        const ScheduleError e = schedule_program(gen(chipset), big, ArrayView<const SchedBlock>(&b, 1), ScheduleMode::Normal, arena, out, starts);
        arena.clear_failures();
        if (e == ScheduleError::None) done = true;
        else CHECK(e == ScheduleError::OutOfMemory && out.count() == 0 && starts.count() == 0);
      }
      CHECK(arena.live_heap_allocations() == before);
    }
    CHECK(done);
  }
}

// --- random programs replayed for hazards -------------------------------------------------------------------------------------------------

uint32_t g_seed = 12345;
uint32_t rnd(uint32_t n) {
  g_seed = g_seed * 1103515245u + 12345u;
  return (g_seed >> 8) % n;
}

SchedInstr random_instr(const LatencyModel& model) {
  static constexpr SchedOp kOps[] = {SchedOp::FAdd, SchedOp::IAdd3, SchedOp::Ld, SchedOp::DAdd, SchedOp::MuFu, SchedOp::HFma2, SchedOp::ISetP,
                                     SchedOp::Mov, SchedOp::St, SchedOp::FFma, SchedOp::PopC, SchedOp::Sel};
  SchedInstr i;
  i.op = kOps[rnd(sizeof(kOps) / sizeof(kOps[0]))];
  if (i.op == SchedOp::ISetP) i.dst[0] = SchedReg::pred(static_cast<uint8_t>(rnd(3)));
  else if (i.op != SchedOp::St) i.dst[0] = SchedReg::gpr(static_cast<uint8_t>(rnd(8)));
  const uint32_t sources = 1 + rnd(3);
  for (uint32_t s = 0; s < sources; ++s) i.src[s] = SchedReg::gpr(static_cast<uint8_t>(rnd(8)));
  if (i.op == SchedOp::Sel) i.src[2] = SchedReg::pred(static_cast<uint8_t>(rnd(3)));
  if (rnd(5) == 0) i.guard = static_cast<uint8_t>(rnd(3));
  (void)model;
  return i;
}

struct Access {
  uint32_t entry;
  uint32_t idx;   // dst or src index (kSchedSrcs: the guard)
};

// After producer entry p (which set barrier `sb`), the first entry that waits on sb or sets it again must be at or before c and must wait.
bool barrier_covers(const Run& r, uint32_t p, uint8_t sb, uint32_t c) {
  for (uint32_t k = p + 1; k <= c; ++k) {
    const ControlFields& f = r.out[k].control;
    if ((f.wait_mask >> sb) & 1) return true;
    if (f.write_barrier == sb || f.read_barrier == sb) return false;
  }
  return false;
}

void replay(const Generation& g, ArrayView<const SchedInstr> program, const Run& r) {
  const LatencyModel model(g);
  const uint32_t max = model.max_stall();
  // Cycles of every entry.
  uint64_t cycle[512];
  uint64_t now = 0;
  int32_t entry_of[128];
  for (int32_t& e : entry_of) e = -1;
  CHECK(r.out.count() <= 512);
  for (uint32_t k = 0; k < r.out.count(); ++k) {
    const ScheduledInstr& e = r.out[k];
    CHECK(e.stall >= 1 && e.stall <= max && (e.control.stall == e.stall || !model.uses_scoreboards()));
    cycle[k] = now;
    now += e.stall;
    if (e.instruction < program.size()) entry_of[e.instruction] = static_cast<int32_t>(k);
  }
  // Every dependency between real instructions.
  for (uint32_t c = 0; c < program.size(); ++c) {
    const SchedInstr& ci = program[c];
    CHECK(entry_of[c] >= 0);
    const uint32_t ce = static_cast<uint32_t>(entry_of[c]);
    auto check_pair = [&](uint32_t p, uint32_t pd, bool p_writes, SchedFile f, uint32_t cidx, bool c_writes) {
      const SchedInstr& pi = program[p];
      const uint32_t pe = static_cast<uint32_t>(entry_of[p]);
      const ControlFields& pf = r.out[pe].control;
      if (p_writes) {
        if (pf.write_barrier != kNoBarrier) {
          CHECK(barrier_covers(r, pe, pf.write_barrier, ce));
        }
        const uint32_t need = c_writes ? model.waw(pi, pd, ci, cidx, f)
                                       : model.raw(pi, pd, f, cidx == kSchedSrcs ? nullptr : &ci, cidx == kSchedSrcs ? 0 : cidx);
        if (cycle[ce] - cycle[pe] < need) {
          printf("  %s: entry %u -> %u needs %u cycles, has %u\n", c_writes ? "WAW" : "RAW", pe, ce, need, static_cast<uint32_t>(cycle[ce] - cycle[pe]));
          CHECK(false);
        }
      } else {
        // WAR: p reads, c writes.
        if (pf.read_barrier != kNoBarrier) CHECK(barrier_covers(r, pe, pf.read_barrier, ce));
        else CHECK(cycle[ce] - cycle[pe] >= model.war(pi, pd, ci, cidx, f));   // a covered read needs only the scoreboard wait
      }
    };
    auto same = [](const SchedReg& a, const SchedReg& b) {
      return a.count != 0 && b.count != 0 && a.file == b.file && a.first < b.first + b.count && b.first < a.first + a.count &&
             !(a.file == SchedFile::Pred && (a.first == 7 || b.first == 7));
    };
    for (uint32_t p = 0; p < c; ++p) {
      const SchedInstr& pi = program[p];
      for (uint32_t pd = 0; pd < kSchedDsts; ++pd) {
        const SchedReg& w = pi.dst[pd];
        // Only the last unconditional writer before c matters (a later unconditional writer hides this one).
        bool hidden = false;
        for (uint32_t q = p + 1; q < c && !hidden; ++q)
          if (!program[q].has_guard() && same(program[q].dst[0], w)) hidden = true;
        if (hidden) continue;
        for (uint32_t s = 0; s < kSchedSrcs; ++s)
          if (same(w, ci.src[s])) check_pair(p, pd, true, w.file, s, false);
        if (ci.has_guard() && same(w, SchedReg::pred(ci.guard))) check_pair(p, pd, true, SchedFile::Pred, kSchedSrcs, false);
        for (uint32_t d = 0; d < kSchedDsts; ++d)
          if (same(w, ci.dst[d])) check_pair(p, pd, true, w.file, d, true);
      }
      for (uint32_t s = 0; s < kSchedSrcs; ++s)
        for (uint32_t d = 0; d < kSchedDsts; ++d)
          if (same(pi.src[s], ci.dst[d])) check_pair(p, s, false, pi.src[s].file, d, true);
    }
  }
}

void test_random() {
  for (const uint32_t chipset : {0xe4u, 0xf0u, 0x124u, 0x134u, 0x140u, 0x180u, 0x164u, 0x172u, 0x194u, 0x1a0u, 0x1b0u}) {
    const Generation g = gen(chipset);
    const LatencyModel model(g);
    for (uint32_t trial = 0; trial < 40; ++trial) {
      SchedInstr program[41];
      const uint32_t n = 8 + rnd(32);
      for (uint32_t i = 0; i < n; ++i) program[i] = random_instr(model);
      program[n] = make(SchedOp::Exit);
      Run r;
      one_block(r, g, ArrayView<const SchedInstr>(program, n + 1));
      CHECK(r.error == ScheduleError::None);
      if (r.error == ScheduleError::None) replay(g, ArrayView<const SchedInstr>(program, n + 1), r);
    }
  }
}

}  // namespace

int main() {
  test_maxwell_basic();
  test_loops_and_blocks();
  test_turing_split();
  test_kepler();
  test_serial();
  test_errors();
  test_random();
  if (g_failed != 0) {
    printf("NvIsaSchedulerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaSchedulerTest: all passed\n");
  return 0;
}
