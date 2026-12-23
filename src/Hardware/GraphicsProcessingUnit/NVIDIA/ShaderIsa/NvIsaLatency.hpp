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

// The latency model of each generation (docs/Hardware/Nvidia/ShaderIsa.md 6.3, 6.6, ShaderIsa.Latencies.md): which instructions are
// variable-latency and need a scoreboard, how many cycles must separate a producer from its consumer (RAW), a reader from a later writer of
// the same register (WAR) and two writers (WAW), the execution latency that is the least stall after an instruction, and the limits of the
// stall field.
//
//   Kepler (SM 3.x)          NAK's fixed numbers (RAW 9, IPA 15, LD/ALD 24, IMUL 15, ISETP/PSETP/IADD.CC 13, texture 17, FP64 20; WAR 4);
//                            no scoreboards (the hardware interlocks; texture results go through TEXDEPBAR)
//   Maxwell, Pascal          RAW 6 (FP64, FP16 13), predicates 13 (14), carry 6, guards 13; WAR 4; scoreboards from the variable-latency list
//   Volta, Hopper            RAW 6 (FP64, FP16 13 on Volta), predicates 13 (15), uniform GPRs 12, uniform predicates 11, guards 13 (15 after
//                            DSETP/HSETP2 on Volta)
//   Turing, Ampere/Ada,      the category tables generated from ShaderIsa.Latencies.md (NvIsaLatencyTables.inc); Blackwell (SM 10.x and
//   Blackwell                12.x) with the SM 12.x correction on every lookup
//
// A pair the tables mark "not allowed" (a combination NAK never produces) is given the generation's upper bound, and a writer with no
// category is treated as variable-latency, so a description the tables do not cover is scheduled slowly, never wrongly.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSchedIr.hpp"

namespace hardware::nv_isa {

enum class LatencyFamily : uint8_t { None, Kepler, Maxwell, Volta, Turing, Ampere, Blackwell };

class LatencyModel {
 public:
  explicit LatencyModel(const Generation& generation);

  LatencyFamily family() const { return family_; }
  // The generation encodes scheduling information at all (Kepler and later).
  bool scheduled() const { return family_ != LatencyFamily::None; }
  bool uses_scoreboards() const { return family_ != LatencyFamily::None && family_ != LatencyFamily::Kepler; }
  // The largest stall one instruction can carry: 32 cycles on Kepler, 15 from Maxwell.
  uint32_t max_stall() const { return family_ == LatencyFamily::Kepler ? 32u : 15u; }
  // NAK's upper bound on any latency: 24 Kepler, 14 Maxwell/Pascal, 15 Volta/Hopper, 25 Turing, 30 Ampere to Blackwell.
  uint32_t upper_bound() const;

  // S1: the instruction is variable-latency and gets scoreboards (before the exemptions below).
  bool variable_latency(const SchedInstr& instr) const;
  // Variable-latency instructions whose effect is ordered otherwise and that never get a scoreboard: BCLEAR, BREAK, BSSY, BSYNC, SSY, SYNC,
  // BRK, PBK, CONT, PCNT, BRA, NANOSLEEP, EXIT, TTUOPEN, TTUGO.
  static bool scoreboard_exempt(SchedOp op);
  bool needs_scoreboards(const SchedInstr& instr) const { return uses_scoreboards() && variable_latency(instr) && !scoreboard_exempt(instr.op); }
  // The least number of cycles after the instruction before the next one may issue.
  uint32_t exec_latency(const SchedInstr& instr) const;
  // Step 5 of 6.6: a NOP with stall 2 follows the instruction (execution latency above one cycle, from Maxwell; not after TTUMACROFUSE).
  bool needs_trailing_nop(const SchedInstr& instr) const;
  // Step 6: BAR, BSYNC and NANOSLEEP set the yield bit.
  static bool sets_yield(SchedOp op) { return op == SchedOp::Bar || op == SchedOp::BSync || op == SchedOp::Nanosleep; }

  // Issue distances in cycles. `reader` null: a guard-predicate read, or a reader that is not known (a block boundary), for which the
  // tables' stand-in reader category is used. `file` is the register file of the dependency.
  uint32_t raw(const SchedInstr& writer, uint32_t dst_idx, SchedFile file, const SchedInstr* reader, uint32_t src_idx) const;
  uint32_t war(const SchedInstr& reader, uint32_t src_idx, const SchedInstr& writer, uint32_t dst_idx, SchedFile file) const;
  uint32_t waw(const SchedInstr& first, uint32_t first_dst, const SchedInstr& second, uint32_t second_dst, SchedFile file) const;
  // The largest WAR distance any writer can need after `reader` reads source `src_idx` (used when the writer is not known yet).
  uint32_t war_bound(const SchedInstr& reader, uint32_t src_idx, SchedFile file) const;
  // The largest WAW distance any later writer can need after `writer` (block boundaries).
  uint32_t waw_bound(const SchedInstr& writer, uint32_t dst_idx, SchedFile file) const;

  // The table category of an instruction (Turing and later), for tests: its name in ShaderIsa.Latencies.md, or null when the tables have
  // no category for it ("not allowed").
  const char* category_name(const SchedInstr& instr, SchedFile file, bool reader, uint32_t idx) const;

 private:
  uint32_t fixed_raw(const SchedInstr& writer, SchedFile file, const SchedInstr* reader) const;

  Generation generation_;
  LatencyFamily family_ = LatencyFamily::None;
};

}  // namespace hardware::nv_isa
