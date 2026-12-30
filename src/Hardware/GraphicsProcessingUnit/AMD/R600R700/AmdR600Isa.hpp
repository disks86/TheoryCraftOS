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

// The R600/R700 shader bytecode (docs/Hardware/AMD/R600R700.md section 11.10, the Opcodes companion): the generated opcode tables
// and word fields (AmdR600Opcodes.inc), and an assembler that obeys the rules of 11.10 and the shader rows of section 16:
//
//   - program layout: the CF list from word 0, then the clauses in CF order; ADDR in 2-word units; fetch clauses on 4-word boundaries;
//     END_OF_PROGRAM on the last CF instruction (a NOP is added after a final ALU clause); the fetch shader ends with RET;
//   - ALU groups: one instruction per vector slot (by DST_CHAN) and one in the trans slot, the slot rules of each generation
//     (vector-only, trans-only, the four-slot reductions), LAST on the final slot, up to 4 distinct literals per group padded to an
//     even number of words, PV/PS only from a group that wrote that slot, bank swizzles chosen so that no GPR read port is used twice
//     in a cycle with the trans-slot constant rule, and the constant-read limits of each generation;
//   - ALU clauses: at most 128 slots including literal pairs, two kcache sets (one or two lines of 16 constants each) chosen per
//     clause, a new clause when a constant line fits neither set or the clause is full (the push stays before, the pop or else moves
//     after the split); the address register loaded once per clause in a group of its own (MOVA_INT on R7xx and RV670/RS780/RS880,
//     MOVA_GPR_INT with the loop index and USES_WATERFALL on the other R6xx chips) and loaded again after a split; a NOP group after any
//     group that writes with DST_REL on the chips of section 16;
//   - fetch clauses: TEX and VTX apart, at most 8 instructions on R6xx and 16 on R7xx (COUNT_3), and a new clause when a texture
//     instruction reads a GPR an earlier instruction of the clause writes;
//   - exports: the last export of each type becomes EXPORT_DONE; a vertex shader must export a position and a parameter, a pixel shader
//     a colour (or depth);
//   - the stack size of 11.10 (pushes, whole-quad pushes, loops; elements / 4) and NUM_GPRS (the per-clause temporaries GPR 124 to 127
//     not counted), with the SQ_PGM_RESOURCES value of the stage (UNCACHED_FIRST_INST for the R600 pixel shader).
//
// Every failure is reported by status, and the assembler stays usable only for finish() to tell the first error. It allocates through
// the IAllocator it is given and nothing else; it is not shared between threads.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Chip.hpp"
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r600 {

using IsaField = driver::RegisterField;

// Where an ALU instruction may go (Opcodes companion section 3).
enum class AmdR600Slots : uint8_t { None, Any, Vector, Trans, Reduction };

// ALU flags (companion section 3 flag key).
inline constexpr uint32_t kAluMComm = 1u << 0, kAluMAssoc = 1u << 1, kAluIeee = 1u << 2, kAluDx10 = 1u << 3, kAluSet = 1u << 4,
                          kAluPred = 1u << 5, kAluPredPush = 1u << 6, kAluKill = 1u << 7, kAluMova = 1u << 8, kAluIntDst = 1u << 9,
                          kAluUintDst = 1u << 10, kAluIntCmp = 1u << 11, kAluUintCmp = 1u << 12, kAluCcE = 1u << 13,
                          kAluCcGt = 1u << 14, kAluCcGe = 1u << 15, kAluCcNe = 1u << 16, kAluCcLt = 1u << 17, kAluCcLe = 1u << 18,
                          kAluCvt = 1u << 19, kAluCmov = 1u << 20, kAluRepl = 1u << 21, kAluDouble = 1u << 22;
// Fetch flags (section 4) and control-flow flags (section 5).
inline constexpr uint32_t kFetchVtx = 1u << 0, kFetchMem = 1u << 1, kFetchTex = 1u << 2, kFetchUsegrad = 1u << 3,
                          kFetchGetgrad = 1u << 4, kFetchSetgrad = 1u << 5;
inline constexpr uint32_t kCfClause = 1u << 0, kCfFetch = 1u << 1, kCfAlu = 1u << 2, kCfUncond = 1u << 3, kCfBranch = 1u << 4,
                          kCfLoop = 1u << 5, kCfLoopStart = 1u << 6, kCfCall = 1u << 7, kCfExp = 1u << 8, kCfMem = 1u << 9,
                          kCfStrm = 1u << 10, kCfEmit = 1u << 11, kCfAck = 1u << 12;

struct AmdR600AluOpInfo {
  const char* name;
  uint8_t sources;
  uint8_t opcode;        // OP2 (sources <= 2) or OP3 value; the same on both generations
  AmdR600Slots r6xx;
  AmdR600Slots r7xx;
  uint32_t flags;
};
struct AmdR600FetchOpInfo {
  const char* name;
  int32_t r6xx;          // -1: not on that generation
  int32_t r7xx;
  uint32_t flags;
};
struct AmdR600CfOpInfo {
  const char* name;
  int32_t r6xx;
  int32_t r7xx;
  uint32_t flags;
};

using Field = driver::RegisterField;
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Opcodes.inc"

const AmdR600AluOpInfo& alu_op_info(AmdR600AluOp op);
const AmdR600FetchOpInfo& fetch_op_info(AmdR600FetchOp op);
const AmdR600CfOpInfo& cf_op_info(AmdR600CfOp op);
// Where an ALU op may go on a generation (None: not on that generation).
AmdR600Slots alu_op_slots(AmdR600AluOp op, AmdR600Generation generation);
// The CF_INST / fetch instruction value on a generation; false when the instruction does not exist there.
[[nodiscard]] bool cf_op_value(AmdR600CfOp op, AmdR600Generation generation, uint32_t* out);
[[nodiscard]] bool fetch_op_value(AmdR600FetchOp op, AmdR600Generation generation, uint32_t* out);

// --- Operands and instructions ---------------------------------------------------------------------------------------------
// Source selects (11.10).
inline constexpr uint32_t kSelKcache0 = 128, kSelKcache1 = 160, kSelZero = 248, kSelOne = 249, kSelOneInt = 250,
                          kSelMinusOneInt = 251, kSelHalf = 252, kSelLiteral = 253, kSelPv = 254, kSelPs = 255, kSelParam = 0x1C0;
inline constexpr uint32_t kGprCount = 128;
inline constexpr uint32_t kClauseTempGprs = 4;   // 11.1: the "clause temp" pool of every chip; GPR 124 to 127
inline constexpr uint32_t kMaxAluClauseSlots = 128;

enum class AmdR600SrcKind : uint8_t { None, Gpr, Constant, Literal, Inline, PreviousVector, PreviousScalar, Param };
struct AmdR600AluSrc {
  AmdR600SrcKind kind = AmdR600SrcKind::None;
  uint16_t index = 0;    // Gpr: 0..127; Constant: constant 0..4095 of the buffer; Inline: one of kSelZero..kSelHalf; Param: 0..63
  uint8_t bank = 0;      // Constant: the constant buffer 0..15
  uint8_t chan = 0;      // 0..3 (PreviousVector: the slot)
  bool neg = false;
  bool abs = false;      // two-source instructions only
  bool rel = false;      // Gpr only: add the index register of the instruction's index mode
  uint32_t literal = 0;

  static AmdR600AluSrc gpr(uint32_t reg, uint32_t chan) { AmdR600AluSrc s; s.kind = AmdR600SrcKind::Gpr; s.index = static_cast<uint16_t>(reg); s.chan = static_cast<uint8_t>(chan); return s; }
  static AmdR600AluSrc constant(uint32_t bank, uint32_t index, uint32_t chan) { AmdR600AluSrc s; s.kind = AmdR600SrcKind::Constant; s.bank = static_cast<uint8_t>(bank); s.index = static_cast<uint16_t>(index); s.chan = static_cast<uint8_t>(chan); return s; }
  static AmdR600AluSrc lit(uint32_t value) { AmdR600AluSrc s; s.kind = AmdR600SrcKind::Literal; s.literal = value; return s; }
  static AmdR600AluSrc inline_constant(uint32_t sel) { AmdR600AluSrc s; s.kind = AmdR600SrcKind::Inline; s.index = static_cast<uint16_t>(sel); return s; }
  static AmdR600AluSrc pv(uint32_t slot) { AmdR600AluSrc s; s.kind = AmdR600SrcKind::PreviousVector; s.chan = static_cast<uint8_t>(slot); return s; }
  static AmdR600AluSrc ps() { AmdR600AluSrc s; s.kind = AmdR600SrcKind::PreviousScalar; return s; }
  static AmdR600AluSrc param(uint32_t index, uint32_t chan) { AmdR600AluSrc s; s.kind = AmdR600SrcKind::Param; s.index = static_cast<uint16_t>(index); s.chan = static_cast<uint8_t>(chan); return s; }
};

// Relative-addressing index of an instruction (INDEX_MODE).
inline constexpr uint8_t kIndexArX = 0, kIndexArY = 1, kIndexArZ = 2, kIndexArW = 3, kIndexLoop = 4;

struct AmdR600AluInstr {
  AmdR600AluOp op = AmdR600AluOp::AluNop;
  AmdR600AluSrc src[3];
  uint8_t dst_gpr = 0;
  uint8_t dst_chan = 0;
  bool dst_rel = false;
  bool write = true;               // WRITE_MASK (two-source form; three-source instructions always write)
  bool clamp = false;
  uint8_t omod = 0;                // 0 none, 1 * 2, 2 * 4, 3 / 2
  uint8_t pred_sel = 0;            // 0 off, 2 zero, 3 one
  bool update_execute_mask = false;
  bool update_pred = false;
  uint8_t index_mode = kIndexArX;
};

// ALU clause CF instructions (11.10, companion section 5).
enum class AmdR600AluClauseKind : uint8_t { Alu, PushBefore, PopAfter, Pop2After, Continue, Break, ElseAfter };

struct AmdR600VtxInstr {
  AmdR600FetchOp op = AmdR600FetchOp::Vfetch;
  uint8_t fetch_type = 0;          // 0 per vertex, 1 per instance, 2 no index offset
  uint8_t buffer_id = 0;
  uint8_t src_gpr = 0;
  uint8_t src_sel_x = 0;
  bool src_rel = false;
  uint8_t mega_fetch_count = 0;    // bytes - 1
  uint8_t dst_gpr = 0;
  bool dst_rel = false;
  uint8_t semantic_id = 0;         // SEMFETCH
  uint8_t dst_sel[4] = {0, 1, 2, 3};
  bool use_const_fields = false;
  uint8_t data_format = 0;
  uint8_t num_format = 0;          // 0 normalised, 1 integer, 2 scaled
  bool format_comp_signed = false;
  bool srf_mode_all = false;
  uint16_t offset = 0;
  uint8_t endian_swap = 0;
  bool mega_fetch = true;
};

struct AmdR600TexInstr {
  AmdR600FetchOp op = AmdR600FetchOp::Sample;
  uint8_t resource_id = 0;
  uint8_t sampler_id = 0;
  uint8_t src_gpr = 0;
  bool src_rel = false;
  uint8_t src_sel[4] = {0, 1, 2, 3};
  uint8_t dst_gpr = 0;
  bool dst_rel = false;
  uint8_t dst_sel[4] = {0, 1, 2, 3};
  int8_t lod_bias = 0;             // 7-bit signed, 1/2 steps
  bool coord_normalized[4] = {true, true, true, true};
  int8_t offset[3] = {0, 0, 0};    // signed, one fractional bit (5 bits)
  bool fetch_whole_quad = false;
};

enum class AmdR600ExportType : uint8_t { Pixel = 0, Position = 1, Parameter = 2 };
struct AmdR600Export {
  AmdR600ExportType type = AmdR600ExportType::Pixel;
  uint16_t array_base = 0;         // pixel: colour 0..7 or 61; position 60..63; parameter 0..
  uint8_t gpr = 0;
  bool rel = false;
  uint8_t swizzle[4] = {0, 1, 2, 3};   // 0..3 x..w, 4 = 0, 5 = 1, 7 = masked
  uint8_t burst = 1;               // consecutive GPRs / targets (1..16)
};

// Memory writes of the CF list (MEM_STREAM0..3, MEM_SCRATCH, MEM_REDUCT, MEM_RING, MEM_EXPORT).
struct AmdR600MemExport {
  AmdR600CfOp op = AmdR600CfOp::MemStream0;
  uint8_t type = 0;                // 0 write, 1 write indexed, 2 read, 3 read indexed
  uint16_t array_base = 0;
  uint16_t array_size = 0;
  uint8_t comp_mask = 0xF;
  uint8_t gpr = 0;
  bool rel = false;
  uint8_t index_gpr = 0;
  uint8_t elem_size = 0;
  uint8_t burst = 1;
};

// A plain CF instruction (flow control, calls, emits, NOP, KILL).
struct AmdR600CfFlow {
  AmdR600CfOp op = AmdR600CfOp::Nop;
  uint32_t target = 0;             // CF index (JUMP, ELSE, LOOP_*, CALL, ...); set later with set_target() if not known yet
  uint8_t pop_count = 0;
  uint8_t cf_const = 0;
  uint8_t cond = 0;                // 0 active, 1 false, 2 bool, 3 not bool
  uint8_t call_count = 0;
  bool whole_quad_mode = false;
  bool valid_pixel_mode = false;
};

enum class AmdR600ShaderStage : uint8_t { Vertex, Pixel, Geometry, Export, Fetch };

enum class AmdR600AsmStatus : uint8_t {
  Ok,
  BadOperand,       // a register, channel, select, bank or field out of range, or a source the form cannot take
  NotOnThisChip,    // an instruction or index mode the generation does not have
  BadSlot,          // no slot of the group can take the instruction, or a reduction without its four copies
  SlotTaken,        // two instructions for one slot
  TooManyLiterals,  // more than 4 distinct literals in a group
  ConstantReads,    // the constant-read limit of the generation
  KcacheLines,      // the group alone needs more constant lines than two kcache sets hold
  BankSwizzle,      // no bank swizzle reads every source without a port conflict
  NoAddressRegister,// a relative access with no address-register load in the clause, or its source overwritten since
  PreviousResult,   // PV/PS of a slot the previous group did not write, or across a clause boundary
  StackUnbalanced,  // a pop without a push, a LOOP_END without a loop, or open constructs at the end
  BadTarget,        // a CF target past the end of the program
  MissingExport,    // the stage's required exports are missing
  TooLarge,         // the program does not fit the address fields
  OutOfMemory,
};
const char* asm_status_name(AmdR600AsmStatus status);

// The finished program.
struct AmdR600ProgramInfo {
  uint32_t words = 0;
  uint32_t num_gprs = 0;
  uint32_t stack_size = 0;
  uint32_t resources = 0;          // SQ_PGM_RESOURCES_x: NUM_GPRS, STACK_SIZE, DX10_CLAMP, UNCACHED_FIRST_INST
  uint32_t cf_count = 0;
  uint32_t alu_clauses = 0;
  uint32_t fetch_clauses = 0;
  uint8_t pixel_exports = 0;       // colour targets exported (SQ_PGM_EXPORTS_PS.EXPORT_COLORS)
  bool exports_depth = false;      // ARRAY_BASE 61 of a pixel shader
  bool kills = false;
};

class AmdR600Assembler {
 public:
  AmdR600Assembler(const AmdR600Chip& chip, AmdR600ShaderStage stage, allocators::IAllocator& allocator);

  // One ALU group (1 to 5 instructions, a reduction as its four copies). Joins the current ALU clause or starts one.
  [[nodiscard]] AmdR600AsmStatus alu_group(ArrayView<const AmdR600AluInstr> group);
  // Whether alu_group() would take `group` as one group: the slot, literal, constant-read, bank-swizzle and (for the group alone)
  // kcache rules, without the clause it would join. Pure: nothing is recorded, a refusal is not sticky. A compiler uses it to decide
  // between one group and a split into smaller ones.
  [[nodiscard]] AmdR600AsmStatus check_group(ArrayView<const AmdR600AluInstr> group) const;
  // Closes the current ALU clause and makes the next group start a clause of this kind.
  [[nodiscard]] AmdR600AsmStatus begin_alu_clause(AmdR600AluClauseKind kind, bool whole_quad_mode = false);
  // Loads the address register from a GPR channel in a group of its own (the per-chip instruction of 11.10).
  [[nodiscard]] AmdR600AsmStatus load_address_register(uint32_t gpr, uint32_t chan);
  [[nodiscard]] AmdR600AsmStatus vertex_fetch(const AmdR600VtxInstr& instr);
  [[nodiscard]] AmdR600AsmStatus texture(const AmdR600TexInstr& instr);
  [[nodiscard]] AmdR600AsmStatus export_(const AmdR600Export& exp);
  [[nodiscard]] AmdR600AsmStatus mem_export(const AmdR600MemExport& mem);
  // A plain CF instruction; *index (optional) receives its CF index for set_target().
  [[nodiscard]] AmdR600AsmStatus flow(const AmdR600CfFlow& cf, uint32_t* index = nullptr);
  [[nodiscard]] AmdR600AsmStatus set_target(uint32_t cf_index, uint32_t target);
  // The CF index the next CF instruction will get (a jump target "here").
  uint32_t next_cf_index() const;

  // Lays out and encodes the program into `out` (cleared first).
  [[nodiscard]] AmdR600AsmStatus finish(List<uint32_t>& out, AmdR600ProgramInfo* info);

  AmdR600AsmStatus status() const { return status_; }

 private:
  enum class CfKind : uint8_t { Plain, Alu, Tex, Vtx, Export, Mem };
  struct Cf {
    CfKind kind;
    AmdR600CfOp op;
    uint32_t first = 0;        // Alu: first word in alu_words_; Tex/Vtx: first instruction in fetch_words_ / 4
    uint32_t count = 0;        // Alu: slots (64-bit units); fetch: instructions
    AmdR600CfFlow flow;
    AmdR600Export exp;
    AmdR600MemExport mem;
    uint8_t kcache_mode[2] = {0, 0};
    uint8_t kcache_bank[2] = {0, 0};
    uint8_t kcache_addr[2] = {0, 0};
    bool waterfall = false;
    bool whole_quad_mode = false;
    bool eop = false;
    bool done = false;         // export: becomes EXPORT_DONE
  };
  struct KcachePatch {
    uint32_t word;             // index in alu_words_ of the word holding the select
    uint8_t shift;             // bit position of the 9-bit select
    uint8_t set;
    uint16_t index;            // constant index in the bank
    uint32_t cf;               // the clause
  };
  struct Kcache {
    uint8_t mode[2];
    uint8_t bank[2];
    uint8_t addr[2];
  };

  // What plan_group() works out for a group: the instruction of each slot, the literals, the bank swizzles and the facts the clause
  // placement needs.
  struct GroupPlan {
    int8_t at[5];
    uint8_t used;
    uint32_t literals[4];
    uint32_t literal_count;
    uint32_t literal_chan[5][3];
    uint8_t swizzle[5];
    bool any_ar_index, writes_rel, kills, uses_previous;
  };

  AmdR600AsmStatus fail(AmdR600AsmStatus status);
  AmdR600AsmStatus plan_group(ArrayView<const AmdR600AluInstr> group, GroupPlan* plan) const;
  bool r7xx() const { return generation_ == AmdR600Generation::R7xx; }
  bool uses_mova_gpr() const;
  bool needs_rel_nop() const;
  AmdR600AsmStatus open_alu_clause(AmdR600AluClauseKind kind, bool wqm);
  AmdR600AsmStatus split_alu_clause();
  AmdR600AsmStatus place_group(ArrayView<const AmdR600AluInstr> group, bool allow_split);
  AmdR600AsmStatus push_cf(const Cf& cf);
  AmdR600AsmStatus track_stack(AmdR600CfOp op, uint32_t pop_count, bool wqm);
  uint32_t cf_value(AmdR600CfOp op) const;

  const AmdR600Chip& chip_;
  AmdR600Generation generation_;
  AmdR600ShaderStage stage_;
  allocators::IAllocator& allocator_;
  List<Cf> cfs_;
  List<uint32_t> alu_words_;
  List<uint32_t> fetch_words_;
  List<KcachePatch> patches_;
  AmdR600AsmStatus status_ = AmdR600AsmStatus::Ok;

  // The open ALU clause (index in cfs_, or -1) and its state.
  int64_t alu_cf_ = -1;
  AmdR600AluClauseKind next_kind_ = AmdR600AluClauseKind::Alu;
  bool next_wqm_ = false;
  // Previous group: slots written (bit 0..3 vector, bit 4 trans), valid only inside the same clause.
  uint8_t prev_slots_ = 0;
  // Address register: loaded in the open clause, and from where (for the reload after a split).
  bool ar_loaded_ = false;
  bool ar_known_ = false;
  uint8_t ar_gpr_ = 0, ar_chan_ = 0;
  // The open fetch clause (index in cfs_, or -1) and the GPRs its instructions write.
  int64_t fetch_cf_ = -1;
  uint64_t fetch_written_[2] = {0, 0};
  // Stack tracking (11.10).
  uint32_t pushes_ = 0, wqm_pushes_ = 0, loops_ = 0;
  uint32_t max_entries_ = 0;
  bool flow_seen_ = false;
  List<uint8_t> push_kinds_;   // 0 non-WQM push, 1 WQM push
  uint32_t max_gpr_ = 0;       // highest regular GPR used + 1
  bool kills_ = false;
};

// --- Word encoders (exposed for tests and for code that patches programs) -----------------------------------------------------
// The two ALU words of one instruction in its slot. `bank_swizzle` is the cycle code; `sel` the resolved select of each source.
struct AmdR600AluEncoded {
  uint32_t word0;
  uint32_t word1;
};
[[nodiscard]] bool encode_alu(AmdR600Generation generation, const AmdR600AluInstr& instr, const uint32_t sel[3], uint32_t literal_chan[3],
                              uint32_t bank_swizzle, bool last, AmdR600AluEncoded* out);

}  // namespace hardware::amd_r600
