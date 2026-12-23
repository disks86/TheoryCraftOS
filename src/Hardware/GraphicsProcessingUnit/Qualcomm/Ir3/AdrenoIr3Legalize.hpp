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

// The ir3 legaliser: it turns a list of instruction words that are correct as a program but not yet as hardware input into the words the
// GPU can run, applying docs/Hardware/Qualcomm/Ir3ShaderIsa.md sections 6.1-6.3, 11.5 and 16:
//
// 1. Structure (6.2, 6.3, 11.5, 16), on the program as the compiler wrote it:
//    - fragment shaders: (ei) on the last varying fetch when it is a bary.f in uniform control flow, otherwise the dummy
//      (ss)bary.f (ei)r63.x, 0, r0.x at the first uniform point after it (ldlv last; flat.b last on the QCTDD10204462 chips; a last
//      fetch inside divergent control flow), and that dummy first when the shader has texture prefetch and no fetch;
//    - A6xx+ fragment shaders: an (eq)nop at the first uniform point after the last instruction that needs helper invocations (sam, samb,
//      getlod, the derivatives, quad shuffles) outside the preamble; with none, the result asks for ENDOFQUAD when texture prefetch is
//      used (not on the prefetch_sam_helpers_quirk chips, where helpers stay to the end);
//    - A7xx+ fragment and compute shaders: (eolm) on a nop after the last cat6 and (eogm) after the last cat5/cat6 instruction;
//    - shpe carries (ss)(sy); a (sy)nop before shpe for the A8xx shared-register and A7xx gen2 ldc.k (QCTDD11168486) cases; the last
//      stsc of the preamble repeated after an (ss)nop on A7xx gen2 (QCTDD08901551);
//    - samgq split into samgp0-samgp3 with (sy) on samgp2/samgp3 outside fragment and compute shaders on A6xx+;
//    - 4 nop slots after predf (predtf_nop_quirk) and 6 after prede (prede_nop_quirk);
//    - A7xx gen1 compute shaders end with (ss)(sy)(jp)lock; unlock; end (QCTDD08407086);
//    - a dummy mov.f32f32 r0.x, r0.x before end when the main shader has exactly one cat2/cat3 instruction and it reads a constant
//      (QCTDD13523866);
//    - refused (QuirkViolation): alias.tex between a mova and the (ul) that ends its use (QCTDD11147232), inside predt/predf...prede
//      (QCTDD11183148), a half and a full alias register with the same number in one table on A7xx gen1 (QCTDD07824087), a0.x in an
//      early preamble on 750/753 (QCTDD10789828); an early preamble that uses normal GPRs, texture or memory instructions other than the
//      constant loads and stores (EarlyPreamble).
// 2. Hazards (6.1): a forward data-flow over the basic blocks (merging at joins, iterated to a fixed point over loops) tracks, for every
//    register, when an ALU result was written and which scoreboard results are outstanding. Before each instruction it inserts the
//    delay slots the producer/consumer pair needs ((nopN) on the previous cat2/cat3 instruction on A6xx+ when it fits, else (rptN)nop),
//    and sets (ss)/(sy) for read-after-write, write-after-read and write-after-write of scoreboard results (on a preceding (ss)nop for
//    cat5/cat6, which have no (ss) bit), and for constants written by stc/stsc ((ss)) or ldc.k/ldg.k ((sy)). The repeat cycles of
//    (rptN) and of gat/swz/sct shift the delay per register. end/chsh/chmask wait for every outstanding result. Branch targets get (jp)
//    (on A5xx a nop before an end that would take it).
// 3. Layout (16, A7xx/A8xx): an alias table and the cat5 instruction it applies to are padded with nops into one 16-instruction cache line.
//
// Branch offsets are rewritten for every inserted instruction. The input must end with end or chsh, decode on the chip, and have its
// branch targets inside the program.
#pragma once

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Hazards.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Isa.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_ir3 {

// --- what an instruction reads and writes ----------------------------------------------------------------------------------------------

// `count` consecutive registers from `reg`; with `advance` register k is accessed at `cycle + k` (an (rptN) operand, gat/swz/sct),
// otherwise all at `cycle` (cycles counted from the instruction's first issue slot). `source` is the operand number of a read (1-3, for
// the late third source of mad*), 0 for a write.
struct RegRun {
  uint8_t reg = 0;
  uint8_t count = 0;
  bool half = false;
  bool advance = false;
  uint8_t cycle = 0;
  uint8_t source = 0;
};

struct InstrEffects {
  Encoding encoding = Encoding::Nop;
  uint8_t category = 0;
  uint8_t cycles = 1;            // issue slots: (rptN) + 1, 2 for swz, 4 for gat/sct
  uint8_t nops_after = 0;        // the (nopN) modifier
  uint8_t write_count = 0;
  uint8_t read_count = 0;
  RegRun writes[4];
  RegRun reads[8];
  bool reads_any_gpr = false;    // a source relative to a0.x (any GPR may be read)
  bool writes_any_gpr = false;   // a destination relative to a0.x
  bool reads_const = false;
  bool writes_const = false;     // stc, stsc, ldc.k, ldg.k
  Sync result = Sync::None;      // the scoreboard its register or constant result is tracked by
  Sync war = Sync::None;         // reads its sources late (write-after-read needs this flag)
  bool scalar_alu = false;       // cat1-cat3 writing a shared register from shared registers, constants and immediates only
};

// The registers and scoreboard behaviour of one word (6.1). False when the word does not decode on the chip's generation.
[[nodiscard]] bool instruction_effects(const ChipInfo& chip, uint64_t word, InstrEffects* out);

// --- the legaliser ---------------------------------------------------------------------------------------------------------------------

enum class ShaderStage : uint8_t { Vertex, TessControl, TessEval, Geometry, Fragment, Compute };

struct LegalizeOptions {
  ShaderStage stage = ShaderStage::Vertex;
  bool texture_prefetch = false;   // fragment: the shader is preceded by texture prefetches (SP_PS_INITIAL_TEX_LOAD)
};

enum class LegalizeStatus : uint8_t {
  Ok,
  OutOfMemory,
  BadInstruction,     // a word that does not decode on the chip
  BadBranch,          // a branch whose target lies outside the program
  NoEnd,              // the program does not end with end or chsh
  BranchOutOfRange,   // a rewritten branch offset no longer fits the generation's field
  QuirkViolation,     // an instruction placement section 16 forbids (see above)
  EarlyPreamble,      // an early preamble the chip does not have, or one that uses what an early preamble may not
  AliasTooLong,       // an alias table plus its cat5 instruction longer than one cache line
  NoFixedPoint,       // the hazard data-flow did not settle (not expected: the state lattice is finite)
};
const char* legalize_status_name(LegalizeStatus status);

struct LegalizeResult {
  LegalizeStatus status = LegalizeStatus::Ok;
  uint32_t index = 0;           // the input instruction a failure refers to
  bool end_of_quad = false;     // set SP_PS_INITIAL_TEX_LOAD_CNTL.ENDOFQUAD (6.3)
  uint32_t inserted = 0;        // instructions added in all
};

// Legalises `in` into `out` (cleared first). `out` is unspecified when the status is not Ok.
[[nodiscard]] LegalizeResult legalize(allocators::IAllocator& allocator, const ChipInfo& chip, const LegalizeOptions& options,
                                      ArrayView<const uint64_t> in, List<uint64_t>& out);

}  // namespace hardware::adreno_ir3
