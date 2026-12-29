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

// The instruction encodings of the NV30/NV40 vertex and fragment programs (docs/Hardware/Nvidia/NV30NV40.md section 11, "Vertex
// programs" and "Fragment programs"), one 128-bit instruction (four 32-bit words, word 0 first) at a time. The compiler
// (Nv30ShaderCompiler) builds these structures; the tests decode the words again from the document's field tables.
//
// Vertex programs (Rankine encoding on NV30-NV36, Curie encoding on every Curie chip: section 11 says NV40 accepts both and NV41 and
// later only the Curie one, and Mesa uploads the Curie one everywhere):
//   - one vector and one scalar operation per instruction; an instruction built here carries one of the two (the other slot is NOP).
//     Scalar operations read SRC2 (the slot Mesa puts their operand in; the document does not say, status file).
//   - one input register and one constant register may be read per instruction (the index fields in word 1); every source of type
//     input reads that input, every source of type constant that constant.
//   - write masks are given in TGSI order (bit 0 = X); the encoder turns them into the hardware order (X the highest bit).
//   - an unused source is encoded as type input with the identity swizzle, an unused destination as the "none" values of the tables
//     (Rankine temp 0xf, Curie temp 0x3f, scalar temp 0x1f, output 0x1f).
//   - branch instructions (scalar BRA/CAL) carry the target slot; their SRC2 fields stay zero because the target shares those bits.
// Fragment programs: four words per instruction, an inline constant (four 32-bit values) after any instruction with a constant source;
// Curie flow-control instructions (word 2 bit 31) have their own encoder.
#pragma once
#include <stdint.h>

namespace hardware::nv_nv30 {

enum class Nv30ShaderIsa : uint8_t { Rankine, Curie };

struct Nv30ShaderWords {
  uint32_t w0 = 0, w1 = 0, w2 = 0, w3 = 0;
};

// Condition codes (section 11, shared by both program kinds).
inline constexpr uint8_t kNv30CondFl = 0, kNv30CondLt = 1, kNv30CondEq = 2, kNv30CondLe = 3, kNv30CondGt = 4, kNv30CondNe = 5,
                         kNv30CondGe = 6, kNv30CondTr = 7;

// ---------------------------------------------------------------------------------------------------------------------------------
// Vertex programs

inline constexpr uint8_t kNv30VpVecNop = 0x00, kNv30VpVecMov = 0x01, kNv30VpVecMul = 0x02, kNv30VpVecAdd = 0x03, kNv30VpVecMad = 0x04,
                         kNv30VpVecDp3 = 0x05, kNv30VpVecDph = 0x06, kNv30VpVecDp4 = 0x07, kNv30VpVecDst = 0x08, kNv30VpVecMin = 0x09,
                         kNv30VpVecMax = 0x0a, kNv30VpVecSlt = 0x0b, kNv30VpVecSge = 0x0c, kNv30VpVecArl = 0x0d, kNv30VpVecFrc = 0x0e,
                         kNv30VpVecFlr = 0x0f, kNv30VpVecSeq = 0x10, kNv30VpVecSfl = 0x11, kNv30VpVecSgt = 0x12, kNv30VpVecSle = 0x13,
                         kNv30VpVecSne = 0x14, kNv30VpVecStr = 0x15, kNv30VpVecSsg = 0x16, kNv30VpVecArr = 0x17, kNv30VpVecAra = 0x18,
                         kNv30VpVecTxl = 0x19;
inline constexpr uint8_t kNv30VpScaNop = 0x00, kNv30VpScaMov = 0x01, kNv30VpScaRcp = 0x02, kNv30VpScaRcc = 0x03, kNv30VpScaRsq = 0x04,
                         kNv30VpScaExp = 0x05, kNv30VpScaLog = 0x06, kNv30VpScaLit = 0x07, kNv30VpScaBra = 0x09, kNv30VpScaCal = 0x0b,
                         kNv30VpScaRet = 0x0c, kNv30VpScaLg2 = 0x0d, kNv30VpScaEx2 = 0x0e, kNv30VpScaSin = 0x0f, kNv30VpScaCos = 0x10,
                         kNv30VpScaPusha = 0x13, kNv30VpScaPopa = 0x14;

// Source register types.
inline constexpr uint8_t kNv30VpTemp = 1, kNv30VpInput = 2, kNv30VpConst = 3;

// Limits of the fields (section 11 tables; the constant index is the 8-bit field of the document's table on both encodings).
inline constexpr uint32_t kNv30VpRankineTemps = 15;   // temp field 19:16 with 0xf meaning "none"
inline constexpr uint32_t kNv30VpCurieTemps = 32;     // source temp field 6:2 (destination 20:15 with 0x3f meaning "none")
inline constexpr uint32_t kNv30VpInputs = 16;
inline constexpr uint32_t kNv30VpConstants = 256;
inline constexpr uint32_t kNv30VpOutputs = 31;        // output index field 6:2 with 0x1f meaning "none" (Curie)
inline constexpr uint32_t kNv30VpRankineSlots = 256;  // what Mesa allocates (section 11)
inline constexpr uint32_t kNv30VpCurieSlots = 512;

// Output register indices (section 11 table).
inline constexpr uint8_t kNv30VpOutPosition = 0, kNv30VpOutFog = 5, kNv30VpOutPointSize = 6;
constexpr uint8_t nv30_vp_out_color(Nv30ShaderIsa isa, uint8_t n) { return isa == Nv30ShaderIsa::Rankine ? uint8_t(3 + n) : uint8_t(1 + n); }
constexpr uint8_t nv30_vp_out_back_color(Nv30ShaderIsa isa, uint8_t n) { return isa == Nv30ShaderIsa::Rankine ? uint8_t(1 + n) : uint8_t(3 + n); }
constexpr uint8_t nv30_vp_out_texcoord(Nv30ShaderIsa isa, uint8_t n) { return isa == Nv30ShaderIsa::Rankine ? uint8_t(8 + n) : uint8_t(7 + n); }
// Texture coordinates a vertex program can write: Rankine 8 (outputs 8-15, clip distances from 17), Curie 10 (VP_RESULT_EN bits 14-21
// and 12-13).
constexpr uint32_t nv30_vp_texcoords(Nv30ShaderIsa isa) { return isa == Nv30ShaderIsa::Rankine ? 8u : 10u; }
// VP_RESULT_EN (0x1ff4, Curie) bit of texture coordinate n.
constexpr uint32_t nv30_vp_result_texcoord_bit(uint32_t n) { return n < 8 ? (0x4000u << n) : (0x1000u << (n - 8)); }
inline constexpr uint32_t kNv30VpResultCol0 = 1u << 0, kNv30VpResultCol1 = 1u << 1, kNv30VpResultBfc0 = 1u << 2,
                          kNv30VpResultBfc1 = 1u << 3, kNv30VpResultFog = 1u << 4, kNv30VpResultPointSize = 1u << 5;

struct Nv30VpSource {
  uint8_t type = kNv30VpInput;            // kNv30VpTemp, kNv30VpInput, kNv30VpConst
  uint8_t temp = 0;                       // the temp index (the input and constant indices are the instruction's)
  uint8_t swizzle[4] = {0, 1, 2, 3};      // per destination component X..W: 0 X, 1 Y, 2 Z, 3 W
  bool negate = false;
  bool absolute = false;
};

enum class Nv30VpDestKind : uint8_t { None, Temp, Output };

struct Nv30VpInstruction {
  bool scalar = false;                    // the operation is the scalar slot's (the vector slot is NOP), else the vector slot's
  uint8_t opcode = 0;
  Nv30VpDestKind dest = Nv30VpDestKind::None;
  uint8_t dest_index = 0;
  uint8_t mask = 0;                       // TGSI order: bit 0 X ... bit 3 W
  bool saturate = false;                  // Curie only
  Nv30VpSource src[3];
  bool src_used[3] = {false, false, false};
  uint8_t input = 0;                      // the input register read by sources of type input
  uint16_t constant = 0;                  // the constant register read by sources of type constant
  uint8_t condition = kNv30CondTr;        // a test other than TR enables the condition test
  uint8_t condition_swizzle[4] = {0, 1, 2, 3};
  bool condition_update = false;
  uint16_t branch_target = 0;             // BRA / CAL: the absolute slot
  bool last = false;
};

// Encodes `in`. False when a field does not fit the encoding (a temp, input, constant, output or target out of range, saturate or a
// scalar output write on Rankine, a branch with a SRC2 operand, a condition code above 7).
[[nodiscard]] bool nv30_encode_vp(Nv30ShaderIsa isa, const Nv30VpInstruction& in, Nv30ShaderWords* out);

// Fields read back from encoded words (what relocation and the tests need).
struct Nv30VpFields {
  uint8_t vector_op = 0, scalar_op = 0;
  uint8_t src_type[3] = {0, 0, 0};
  uint16_t constant = 0;
  uint16_t branch_target = 0;
  bool last = false;
};
Nv30VpFields nv30_decode_vp(Nv30ShaderIsa isa, const Nv30ShaderWords& in);
// Writes a new constant index / branch target into encoded words (relocation). False when it does not fit.
[[nodiscard]] bool nv30_vp_set_constant(Nv30ShaderIsa isa, Nv30ShaderWords* words, uint32_t constant);
[[nodiscard]] bool nv30_vp_set_branch_target(Nv30ShaderIsa isa, Nv30ShaderWords* words, uint32_t target);

// ---------------------------------------------------------------------------------------------------------------------------------
// Fragment programs

inline constexpr uint8_t kNv30FpNop = 0x00, kNv30FpMov = 0x01, kNv30FpMul = 0x02, kNv30FpAdd = 0x03, kNv30FpMad = 0x04, kNv30FpDp3 = 0x05,
                         kNv30FpDp4 = 0x06, kNv30FpDst = 0x07, kNv30FpMin = 0x08, kNv30FpMax = 0x09, kNv30FpSlt = 0x0a, kNv30FpSge = 0x0b,
                         kNv30FpSle = 0x0c, kNv30FpSgt = 0x0d, kNv30FpSne = 0x0e, kNv30FpSeq = 0x0f, kNv30FpFrc = 0x10, kNv30FpFlr = 0x11,
                         kNv30FpKil = 0x12, kNv30FpPk4b = 0x13, kNv30FpUp4b = 0x14, kNv30FpDdx = 0x15, kNv30FpDdy = 0x16, kNv30FpTex = 0x17,
                         kNv30FpTxp = 0x18, kNv30FpTxd = 0x19, kNv30FpRcp = 0x1a, kNv30FpRsq = 0x1b, kNv30FpEx2 = 0x1c, kNv30FpLg2 = 0x1d,
                         kNv30FpLit = 0x1e, kNv30FpLrp = 0x1f, kNv30FpStr = 0x20, kNv30FpSfl = 0x21, kNv30FpCos = 0x22, kNv30FpSin = 0x23,
                         kNv30FpPk2h = 0x24, kNv30FpUp2h = 0x25, kNv30FpPow = 0x26, kNv30FpPk4ub = 0x27, kNv30FpUp4ub = 0x28,
                         kNv30FpPk2us = 0x29, kNv30FpUp2us = 0x2a, kNv30FpDp2a = 0x2e, kNv30FpTxl = 0x2f, kNv30FpTxb = 0x31,
                         kNv30FpRfl = 0x36, kNv30FpDp2 = 0x38, kNv30FpDiv = 0x3a, kNv30FpLitex2 = 0x3c;
// Whether `opcode` exists on `isa` (the Rankine-only and Curie-only lists of section 11; the opcodes not named are refused).
bool nv30_fp_opcode_exists(Nv30ShaderIsa isa, uint8_t opcode);

// Curie flow control (word 2 bit 31 set, the operation in the opcode field).
inline constexpr uint8_t kNv30FpBrk = 0, kNv30FpCal = 1, kNv30FpIf = 2, kNv30FpLoop = 3, kNv30FpRep = 4, kNv30FpRet = 5;

// Source types.
inline constexpr uint8_t kNv30FpTemp = 0, kNv30FpInput = 1, kNv30FpConst = 2;

// Input attributes (word 0 bits 16:13).
inline constexpr uint8_t kNv30FpAttrPosition = 0, kNv30FpAttrColor0 = 1, kNv30FpAttrColor1 = 2, kNv30FpAttrFog = 3, kNv30FpAttrFacing = 0xe;
constexpr uint8_t nv30_fp_attr_texcoord(uint8_t n) { return uint8_t(4 + n); }
// Texture coordinates a fragment program can read: Rankine 8 (TEX_UNITS_ENABLE has 8 bits), Curie 10 (attributes 4-13; 0xe is the
// facing flag).
constexpr uint32_t nv30_fp_texcoords(Nv30ShaderIsa isa) { return isa == Nv30ShaderIsa::Rankine ? 8u : 10u; }
// Registers: Rankine 5-bit index (FP_CONTROL counts them as (n - 1) / 2 in 4 bits: at most 32), Curie 6-bit.
constexpr uint32_t nv30_fp_registers(Nv30ShaderIsa isa) { return isa == Nv30ShaderIsa::Rankine ? 32u : 64u; }
inline constexpr uint32_t kNv30FpTextureUnits = 16;   // word 0 bits 20:17 (8 units have methods, section 11 "Textures")

// Output registers: colour 0 R0, depth R1 (z), colours 1-3 R2-R4.
constexpr uint8_t nv30_fp_color_register(uint8_t n) { return n == 0 ? 0 : uint8_t(1 + n); }
inline constexpr uint8_t kNv30FpDepthRegister = 1;

struct Nv30FpSource {
  uint8_t type = kNv30FpInput;            // kNv30FpTemp, kNv30FpInput, kNv30FpConst
  uint8_t index = 0;                      // register index of a temp source
  bool half = false;
  uint8_t swizzle[4] = {0, 1, 2, 3};
  bool negate = false;
  bool absolute = false;
};

struct Nv30FpInstruction {
  uint8_t opcode = kNv30FpNop;
  uint8_t dest = 0;
  bool dest_half = false;
  bool no_dest = false;                   // Curie only (word 0 bit 30)
  bool condition_update = false;
  uint8_t mask = 0xf;                     // bit 0 X ... bit 3 W (the hardware's own order)
  uint8_t input = 0;                      // the attribute read by sources of type input
  uint8_t texture_unit = 0;
  uint8_t precision = 0;                  // 0 fp32, 1 fp16, 2 fixed s1.10
  bool saturate = false;
  bool end = false;
  uint8_t condition = kNv30CondTr;
  uint8_t condition_swizzle[4] = {0, 1, 2, 3};
  uint8_t scale = 0;                      // destination scale code (0 x1)
  Nv30FpSource src[3];
};

// Encodes `in`. False when a field does not fit (register or attribute out of range, an opcode of the other ISA, no_dest on Rankine).
[[nodiscard]] bool nv30_encode_fp(Nv30ShaderIsa isa, const Nv30FpInstruction& in, Nv30ShaderWords* out);

struct Nv30FpBranch {
  uint8_t operation = kNv30FpIf;          // kNv30FpBrk ... kNv30FpRet
  uint8_t condition = kNv30CondTr;
  uint8_t condition_swizzle[4] = {0, 1, 2, 3};
  uint32_t target = 0;                    // IF: else target; CAL: call target (32-bit words from the program start)
  uint32_t end_target = 0;                // IF, LOOP, REP: end target
  uint8_t count = 0, initial = 0, increment = 0;   // LOOP (REP: the count, written to all three fields as Mesa does)
  bool end = false;
};
// Curie only. False on Rankine (no fragment flow control), or a target above 31 bits.
[[nodiscard]] bool nv30_encode_fp_branch(Nv30ShaderIsa isa, const Nv30FpBranch& in, Nv30ShaderWords* out);

// Whether encoded fragment words carry an inline constant after them: a non-branch instruction with a source of type constant.
bool nv30_fp_has_inline_constant(Nv30ShaderIsa isa, const Nv30ShaderWords& in);
// Whether encoded fragment words are a Curie flow-control instruction.
bool nv30_fp_is_branch(Nv30ShaderIsa isa, const Nv30ShaderWords& in);

}  // namespace hardware::nv_nv30
