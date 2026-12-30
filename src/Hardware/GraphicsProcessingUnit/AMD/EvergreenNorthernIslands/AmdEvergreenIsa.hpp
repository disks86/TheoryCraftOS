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

// The Evergreen (VLIW5) and Cayman (VLIW4) shader bytecode assembler: docs/Hardware/AMD/EvergreenNorthernIslands.md 11.10 on top of the
// R700 clause model of R600R700.md 11.10, with the words and opcodes of the Opcodes companion (generated into AmdEvergreenOpcodes.hpp).
//
//   - program layout: the CF list from word 0, then the clauses in CF order; ADDR in 2-word units; fetch clauses on 4-word boundaries;
//     Evergreen ends with END_OF_PROGRAM on the last CF instruction (a NOP is added after a final ALU clause, whose word has no such
//     bit), Cayman with a CF_END instruction (the CF table has it only on Cayman); the last export of each type becomes EXPORT_DONE;
//   - ALU groups: one instruction per vector slot (by DST_CHAN) and, on Evergreen, one in the trans slot; the slot rules of each family
//     (vector-only, trans-only, the four-slot and two-slot instructions); on Cayman the transcendental instructions as three copies in
//     x, y, z (four when the result goes to w) with the same sources, and MULLO/MULHI as four copies with the same sources; LAST on
//     the final slot; up to 4 distinct literals padded to an even number of words; bank swizzles chosen so that no GPR read port is
//     used twice in a cycle, with the trans-slot constant rule; at most 2 distinct (constant, channel pair) reads per group;
//   - ALU clauses: at most 128 slots including literal pairs, two kcache sets (one or two lines of 16 constants of one constant
//     buffer each), a new clause when a constant line fits neither set or the clause is full;
//   - fetch clauses: at most 16 instructions, a new clause when an instruction reads a GPR an earlier one of the clause writes; vertex
//     fetches in VTX clauses on Evergreen chips with a vertex cache, in TEX clauses ("TC") on the others and on Cayman, which also drops
//     the mega-fetch fields;
//   - flow: IF as an ALU_PUSH_BEFORE clause holding the predicate group and a JUMP, ELSE, ENDIF as POP, with the jump addresses and pop
//     counts of the R700 model; the stack size of R600R700.md 11.10 for these pushes (Evergreen one extra element, Cayman three);
//   - NUM_GPRS: the highest GPR used + 1 (124-127 are the clause temporaries and may not be used).
//
// alu() is transactional: a group that does not fit (literals, read ports, constant reads, slots) leaves the program unchanged and
// says why, so that the caller can split it. Every other failure is sticky and finish() reports the first. Not shared between threads;
// it allocates through the IAllocator it is given.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenOpcodes.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_evergreen::isa {

enum class IsaGeneration : uint8_t { Evergreen, Cayman };   // VLIW5 (Cedar .. Caicos, Palm, Sumo, Sumo2), VLIW4 (Cayman, Aruba)

enum class IsaStatus : uint8_t {
  Ok,
  BadOperand,        // a field out of range, a source the instruction does not have, an LDS instruction, PV/PS
  NotOnFamily,       // the opcode does not exist on this family
  SlotTaken,         // two instructions want the same slot
  BadGroup,          // a four-slot or two-slot instruction without its copies, Cayman copies with different sources, an empty group
  TooManyLiterals,   // more than 4 distinct literals in a group
  ConstantReads,     // more than 2 distinct (constant, channel pair) reads, or constants of more lines than a clause can lock
  ReadPorts,         // no bank swizzle without a GPR read-port conflict, or more than 2 constants in the trans slot
  TooLarge,          // a GPR above 123, flow nested deeper than kMaxFlowDepth, a program beyond 2^22 words
  BadFlow,           // ELSE or ENDIF without IF, two ELSEs, an export inside IF, IF still open at finish
  OutOfMemory,
};
const char* isa_status_name(IsaStatus status);
// The statuses after which alu() changed nothing and a smaller group may succeed.
constexpr bool isa_status_retryable(IsaStatus s) {
  return s == IsaStatus::SlotTaken || s == IsaStatus::TooManyLiterals || s == IsaStatus::ConstantReads || s == IsaStatus::ReadPorts ||
         s == IsaStatus::BadGroup;
}

inline constexpr uint32_t kGprCount = 124;            // GPRs 0..123 for programs; 124..127 are the clause temporaries
inline constexpr uint32_t kMaxClauseSlots = 128;      // CF_ALU_WORD1.COUNT is 7 bits
inline constexpr uint32_t kMaxFetchClause = 16;       // 11.10
inline constexpr uint32_t kMaxGroupLiterals = 4;
inline constexpr uint32_t kMaxFlowDepth = 32;
inline constexpr uint32_t kParamBase = 0x1C0;         // ALU source select of interpolation parameter 0 (R600R700.md 11.10)
inline constexpr uint8_t kNoForcedSwizzle = 0xFF;

// R600R700.md 11.10: the bank swizzle encodings.
enum : uint8_t { kVec012 = 0, kVec021 = 1, kVec120 = 2, kVec102 = 3, kVec201 = 4, kVec210 = 5 };
enum : uint8_t { kScl210 = 0, kScl122 = 1, kScl212 = 2, kScl221 = 3 };
// Export and fetch selects: 0..3 the channels x..w, 4 the value 0, 5 the value 1, 7 masked (not written).
inline constexpr uint8_t kSelZero = 4, kSelOne = 5, kSelMasked = 7;

struct AluSrc {
  enum class Kind : uint8_t { Gpr, Constant, Literal, Inline, Param };
  Kind kind = Kind::Inline;
  uint8_t chan = 0;          // Gpr, Constant, Param: the channel read
  bool neg = false;
  bool abs = false;          // only sources 0 and 1 of a two-operand instruction
  uint8_t bank = 0;          // Constant: the constant buffer (0..15)
  uint16_t index = kSqAluSrc0;   // Gpr: the register; Constant: the constant; Param: the parameter; Inline: the select (0xF8..0xFC)
  uint32_t bits = 0;         // Literal: the value

  static constexpr AluSrc gpr(uint32_t reg, uint32_t c) { return {Kind::Gpr, static_cast<uint8_t>(c), false, false, 0, static_cast<uint16_t>(reg), 0}; }
  static constexpr AluSrc constant(uint32_t buffer, uint32_t index, uint32_t c) {
    return {Kind::Constant, static_cast<uint8_t>(c), false, false, static_cast<uint8_t>(buffer), static_cast<uint16_t>(index), 0};
  }
  static constexpr AluSrc literal(uint32_t value) { return {Kind::Literal, 0, false, false, 0, 0, value}; }
  static constexpr AluSrc inline_value(uint32_t sel) { return {Kind::Inline, 0, false, false, 0, static_cast<uint16_t>(sel), 0}; }
  static constexpr AluSrc zero() { return inline_value(kSqAluSrc0); }
  static constexpr AluSrc one() { return inline_value(kSqAluSrc1); }
  static constexpr AluSrc half() { return inline_value(kSqAluSrc05); }
  static constexpr AluSrc int_one() { return inline_value(kSqAluSrc1Int); }
  static constexpr AluSrc param(uint32_t p, uint32_t c) { return {Kind::Param, static_cast<uint8_t>(c), false, false, 0, static_cast<uint16_t>(p), 0}; }
  constexpr AluSrc negated() const { AluSrc s = *this; s.neg = !s.neg; return s; }
  constexpr AluSrc absolute() const { AluSrc s = *this; s.abs = true; s.neg = false; return s; }
  constexpr bool same_value(const AluSrc& o) const {
    return kind == o.kind && neg == o.neg && abs == o.abs && index == o.index &&
           (kind == Kind::Literal ? bits == o.bits : true) && (kind == Kind::Inline || kind == Kind::Literal || chan == o.chan) &&
           (kind != Kind::Constant || bank == o.bank);
  }
};

struct AluInst {
  AluOp op = AluOp::Mov;
  uint8_t dst_gpr = 0;
  uint8_t dst_chan = 0;      // also the vector slot it occupies (trans-capable instructions may move to the trans slot)
  bool write = true;         // two-operand form WRITE_MASK; three-operand instructions always write
  bool clamp = false;
  AluSrc src[3];
  uint8_t omod = 0;
  uint8_t pred_sel = 0;
  bool update_exec_mask = false;
  bool update_pred = false;
  uint8_t force_swizzle = kNoForcedSwizzle;   // a bank swizzle the hardware requires for this instruction
};

// A texture-clause instruction (SQ_TEX_WORD0..2). `op` must be a texture-kind fetch opcode of the family.
struct TexInst {
  FetchOp op = FetchOp::Sample;
  uint8_t resource = 0;
  uint8_t sampler = 0;
  uint8_t src_gpr = 0;
  uint8_t src_sel[4] = {0, 1, 2, 3};       // 0..3 channels, 4 zero, 5 one
  uint8_t dst_gpr = 0;
  uint8_t dst_sel[4] = {0, 1, 2, 3};       // 0..3, 4, 5, 7 masked
  bool normalized[4] = {true, true, true, true};
  int8_t offset[3] = {0, 0, 0};            // signed, one fractional bit (5-bit fields)
  int8_t lod_bias = 0;                     // 7-bit field
};

// A vertex fetch (SQ_VTX_WORD0..2).
struct VtxInst {
  uint8_t buffer = 0;          // the resource in the stage's block
  uint8_t fetch_type = 0;      // 0 per vertex, 1 per instance, 2 no index offset
  uint8_t src_gpr = 0;
  uint8_t src_chan = 0;        // the channel holding the index
  uint8_t dst_gpr = 0;
  uint8_t dst_sel[4] = {0, 1, 2, 3};
  bool use_const_fields = true;   // take the format from the resource
  uint8_t data_format = 0;
  uint8_t num_format = 0;
  bool format_signed = false;
  bool srf_mode = false;
  uint16_t offset = 0;
  uint8_t endian_swap = 0;
  uint8_t mega_fetch_bytes = 16;  // Evergreen only: MEGA_FETCH_COUNT = bytes - 1 (1..64)
};

enum class ExportType : uint8_t { Pixel = 0, Position = 1, Parameter = 2 };

struct IsaProgramInfo {
  uint32_t num_gprs = 0;       // SQ_PGM_RESOURCES.NUM_GPRS
  uint32_t stack_size = 0;     // SQ_PGM_RESOURCES.STACK_SIZE
  uint32_t cf_count = 0;       // CF instructions, the end included
  uint32_t code_words = 0;
};

class AmdEvergreenAssembler {
 public:
  // `vertex_stage`: the stack-size rule of 11.10 (a vertex-type program without flow gets 1). `vertex_cache`: vertex fetches go into
  // VTX clauses (Evergreen chips that have one); otherwise into TEX clauses.
  AmdEvergreenAssembler(allocators::IAllocator& allocator, IsaGeneration generation, bool vertex_cache, bool vertex_stage);
  AmdEvergreenAssembler(const AmdEvergreenAssembler&) = delete;
  AmdEvergreenAssembler& operator=(const AmdEvergreenAssembler&) = delete;

  IsaGeneration generation() const { return generation_; }
  // The first sticky failure (Ok while none).
  IsaStatus status() const { return status_; }

  // One ALU group in the current ALU clause (a new one when there is none, it is full or its kcache sets cannot take the group).
  [[nodiscard]] IsaStatus alu(ArrayView<const AluInst> group);
  // A texture-clause instruction / a vertex fetch.
  [[nodiscard]] IsaStatus tex(const TexInst& inst);
  [[nodiscard]] IsaStatus vtx(const VtxInst& inst);
  // IF: an ALU_PUSH_BEFORE clause holding `predicate` (a group of one PRED_SET* instruction with UPDATE_EXEC_MASK and UPDATE_PRED), then
  // a JUMP to the ELSE or past the ENDIF. ELSE and ENDIF close it.
  [[nodiscard]] IsaStatus if_begin(const AluInst& predicate);
  [[nodiscard]] IsaStatus if_else();
  [[nodiscard]] IsaStatus if_end();
  // An export (one register, BURST_COUNT 0). The last of each type becomes EXPORT_DONE at finish().
  [[nodiscard]] IsaStatus exp(ExportType type, uint32_t array_base, uint32_t gpr, const uint8_t sel[4]);
  // Lays the program out and appends its words to `code` (little-endian dwords). Fails with the first sticky status.
  [[nodiscard]] IsaStatus finish(ByteBuffer& code, IsaProgramInfo* info);

 private:
  enum class CfKind : uint8_t { Alu, AluPushBefore, Tex, Vtx, Jump, Else, Pop, Export, Nop, CfEnd };
  struct Kcache {
    uint8_t mode = 0;      // 0 unused, 1 one line, 2 two lines
    uint8_t bank = 0;
    uint8_t line = 0;
  };
  struct Cf {
    CfKind kind = CfKind::Nop;
    uint32_t body = 0;         // first word of the clause in body_
    uint32_t words = 0;        // words of the clause
    uint32_t count = 0;        // ALU slots / fetch instructions
    Kcache kcache[2];
    uint32_t target = 0;       // flow: the CF index jumped to
    uint8_t pop_count = 0;
    bool done = false;         // export: EXPORT_DONE
    bool end = false;
    ExportType type = ExportType::Pixel;
    uint16_t array_base = 0;
    uint8_t gpr = 0;
    uint8_t sel[4] = {0, 1, 2, 3};
  };
  struct Flow {
    uint32_t jump = 0;
    uint32_t else_cf = 0;
    bool has_else = false;
  };
  struct Placed;

  void fail(IsaStatus s) {
    if (status_ == IsaStatus::Ok) status_ = s;
  }
  bool use_gpr(uint32_t gpr);
  [[nodiscard]] IsaStatus place(ArrayView<const AluInst> group, const Kcache (&sets)[2], Kcache (&out_sets)[2], Placed* placed) const;
  [[nodiscard]] IsaStatus fetch_clause(CfKind kind, uint32_t src_gpr, uint32_t dst_gpr, Cf** out);
  void close_clause() { open_ = -1; }
  [[nodiscard]] bool push_cf(const Cf& cf);
  [[nodiscard]] IsaStatus group_into(CfKind kind, ArrayView<const AluInst> group, bool new_clause);

  allocators::IAllocator& allocator_;
  IsaGeneration generation_;
  bool vertex_cache_;
  bool vertex_stage_;
  IsaStatus status_ = IsaStatus::Ok;
  List<Cf> cfs_;
  List<uint32_t> body_;
  int32_t open_ = -1;              // the clause being filled (index into cfs_), -1 none
  uint32_t fetch_written_[4] = {}; // GPRs written by the open fetch clause (bit per GPR)
  Flow flow_[kMaxFlowDepth];
  uint32_t depth_ = 0;
  uint32_t max_elements_ = 0;
  uint32_t max_gpr_ = 0;
  bool any_gpr_ = false;
};

}  // namespace hardware::amd_evergreen::isa
