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

// Typed instruction builders for every category of the ir3 instruction set (docs/Hardware/Qualcomm/Ir3ShaderIsa.md sections 11.1-11.2,
// 1.2 and 16). Each builder takes the operands of one instruction as the compiler thinks of them (registers, Source operands, types,
// flags), checks them against the chip (the generation and feature table of 1.2, the register files of 5.1, the quirks of 16 that a
// single instruction can break) and produces the word through encode(), so every word it returns decodes as the intended encoding.
//
// What a builder refuses, and why (BuildStatus):
// - WrongCategory: the encoding is not of the builder's category (or not of the sub-family, for example build_cat5 with tcinv).
// - WrongGeneration: the encoding does not exist on the chip's generation.
// - MissingFeature: the encoding exists on the generation but the chip lacks the feature (dp2acc, dp4acc, signed dp4acc, movs, isam.v,
//   flat.b, (eq), (eolm)/(eogm), (last), bindless descriptors, mad32.bf16, the A8xx ldc shared-register source).
// - Quirk: the instruction is one section 16 says the chip executes wrongly: (sat) on cat4 (A6xx), mgen.b on A3xx, cat3 source 3
//   relative with offset 0 (A3xx-A5xx), movs folding into a half destination from a half source (A6xx, QCTDD06363318) and movs.u8 (all),
//   unsigned dp4acc with (sat), integer narrowing from a GPR into a shared register (A8xx).
// - BadRegister: a register the chip does not have (regid_valid), or a predicate component the chip lacks.
// - BadOperand: an operand the instruction does not accept: a flag or modifier its encoding has no field for, an integer immediate on a
//   float operation or a float-table entry on an integer one, (sat) where it is not defined, a source modifier on an opcode that takes
//   none, a write to a0.x/a1.x that is not mova/mova1, a predicate destination on a non-compare, (rptN) together with (nopN).
// - OutOfRange: a value that does not fit its field (branch offset for the generation, (rptN), offsets, sizes).
// - NotEncodable: encode() refused the combination for another reason (a variant rule).
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Isa.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Operands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_ir3 {

enum class BuildStatus : uint8_t {
  Ok,
  WrongCategory,
  WrongGeneration,
  MissingFeature,
  Quirk,
  BadRegister,
  BadOperand,
  OutOfRange,
  NotEncodable,
};
const char* build_status_name(BuildStatus status);

// Type codes of the shared enumeration (11.1).
inline constexpr uint8_t kTypeF16 = 0, kTypeF32 = 1, kTypeU16 = 2, kTypeU32 = 3, kTypeS16 = 4, kTypeS32 = 5, kTypeU8 = 6, kTypeU8In32 = 7;
// Compare conditions (11.1).
inline constexpr uint8_t kCondLt = 0, kCondLe = 1, kCondGt = 2, kCondGe = 3, kCondEq = 4, kCondNe = 5;
// The cat5 TYPE value of the residency check (.rck).
inline constexpr uint8_t kCat5TypeRck = 7;

// The flags every category shares (bits 60, 59, 44, 45 and the repeat count). A flag the encoding has no field for is refused.
struct InstrFlags {
  bool sy = false;
  bool ss = false;
  bool jp = false;
  bool ul = false;
  uint8_t repeat = 0;   // (rptN): cat0 nop 0..7, cat1-cat4 0..3
};

// --- category 0 ------------------------------------------------------------------------------------------------------------------------

struct Cat0 {
  Encoding op = Encoding::Nop;
  InstrFlags flags;
  int32_t offset = 0;          // branch offset in instructions (br*, jump, call, getone, getlast, shps, bkt); must be 0 otherwise
  uint8_t comp1 = 0;           // p0 component of the first condition (br, brao, braa, bany, ball, kill)
  bool inv1 = false;
  uint8_t comp2 = 0;           // second condition (brao, braa)
  bool inv2 = false;
  uint8_t index = 0;           // brac: bit of SP_xS_BOOLEAN_CF_MASK
  uint8_t cluster = 0;         // getlast: W (cluster size 2 << W)
  bool eq = false;             // (eq): A6xx+
  bool eolm = false, eogm = false, eostsc = false;   // A7xx+ end flags, on the cat0 forms without a condition
};
[[nodiscard]] BuildStatus build_cat0(const ChipInfo& chip, const Cat0& spec, uint64_t* word);

// Whether an encoding's IMMED is a branch offset (and so rewritten when code moves).
bool is_branch(Encoding e);
// The p0 components each cat0 condition form reads (bit c for p0.c); 0 for the forms without a condition.
uint8_t cat0_condition_components(Encoding e, uint64_t word);

// --- category 1 ------------------------------------------------------------------------------------------------------------------------

struct Cat1Mov {
  uint8_t dst = 0;             // regid, or the 8-bit offset from a0.x when dst_relative
  bool dst_relative = false;
  Source src;                  // GPR (with (last) from A7xx), constant, immediate (16 bits for half source types), relative
  uint8_t src_type = kTypeF32;
  uint8_t dst_type = kTypeF32;
  uint8_t round = 0;           // 0 toward zero, 1 nearest even, 2 +inf, 3 -inf
  bool saturate = false;       // DM, printed (sat): clamp to the destination type's range
  bool src_r = false;          // the source advances with (rptN)
  InstrFlags flags;
};
// mov/cov; also mova (dst a0.x, both types s16) and mova1 (dst a1.x, both types u16, A5xx+). A destination of a0.x or a1.x with other
// types is refused (BadOperand).
[[nodiscard]] BuildStatus build_mov(const ChipInfo& chip, const Cat1Mov& spec, uint64_t* word);
[[nodiscard]] BuildStatus build_mova(const ChipInfo& chip, const Source& src, const InstrFlags& flags, uint64_t* word);
[[nodiscard]] BuildStatus build_mova1(const ChipInfo& chip, const Source& src, const InstrFlags& flags, uint64_t* word);

struct Cat1Movs {
  uint8_t dst = 0;
  uint8_t src = 0;             // GPR
  bool from_a0 = false;        // the fiber index comes from a0.x instead of `invocation`
  uint8_t invocation = 0;      // 0..127
  uint8_t src_type = kTypeU32;
  uint8_t dst_type = kTypeU32;
  InstrFlags flags;
};
// movs (A6xx gen4+): read a register of another fiber.
[[nodiscard]] BuildStatus build_movs(const ChipInfo& chip, const Cat1Movs& spec, uint64_t* word);

// mova.r (A8xx): a0.x from a GPR or a 14-bit immediate, with the two 9-bit values R0 and R1 (meaning unknown, section 19).
[[nodiscard]] BuildStatus build_mova_r(const ChipInfo& chip, const Source& src, uint16_t r0, uint16_t r1, bool saturate, const InstrFlags& flags,
                                       uint64_t* word);

// movmsk: the active-fiber mask into (repeat + 1) consecutive u32 registers.
[[nodiscard]] BuildStatus build_movmsk(const ChipInfo& chip, uint8_t dst, const InstrFlags& flags, uint64_t* word);

struct Cat1Multi {
  Encoding op = Encoding::Gat;   // Swz, Gat or Sct (A5xx+)
  uint8_t dst[4] = {};           // swz: 2, gat: 1, sct: 4
  uint8_t src[4] = {};           // swz: 2, gat: 4, sct: 1
  uint8_t src_type = kTypeU32;
  uint8_t dst_type = kTypeU32;
  InstrFlags flags;              // repeat must be 0 (the field holds the sub-opcode)
};
[[nodiscard]] BuildStatus build_cat1_multi(const ChipInfo& chip, const Cat1Multi& spec, uint64_t* word);

// --- category 2 ------------------------------------------------------------------------------------------------------------------------

struct Cat2 {
  Encoding op = Encoding::AddF;
  uint8_t dst = 0;             // regid; p0.c only for compares
  bool half = false;           // the sources are half (FULL = 0)
  bool dst_convert = false;    // the destination has the other size (DST_CONV)
  Source src1;
  Source src2;                 // ignored by the one-source opcodes
  uint8_t cond = 0;            // compares only
  bool saturate = false;
  bool ei = false;             // bary.f / flat.b only
  bool src1_r = false, src2_r = false;
  uint8_t nop = 0;             // (nopN) 0..3, A6xx+, not with (rptN) or (r) sources
  InstrFlags flags;
};
[[nodiscard]] BuildStatus build_cat2(const ChipInfo& chip, const Cat2& spec, uint64_t* word);
bool is_float_alu(Encoding e);       // the cat2/cat3/cat4 float opcodes (immediates only through the float table)
bool cat2_has_src2(Encoding e);

// --- category 3 ------------------------------------------------------------------------------------------------------------------------

struct Cat3 {
  Encoding op = Encoding::MadF32;
  uint8_t dst = 0;
  bool half = false;            // the alternate bitwise forms' FULL = !half; wmm's FULL = !half
  bool dst_convert = false;     // DST_CONV (wmm: DST_FULL = !(half != dst_convert))
  Source src1;                  // cat3-src forms (no absneg: negation through mod1)
  uint8_t src2 = 0;             // always a GPR
  Source src3;
  // The per-source modifier bits 14, 30 and 31: negate on the float opcodes, (high) on mad32.u16, signed on dp2acc/dp4acc sources 1
  // (and 2 on dp4acc), (high) on dp2acc source 2.
  bool mod1 = false, mod2 = false, mod3 = false;
  bool saturate = false;
  bool src1_r = false, src2_r = false, src3_r = false;
  uint8_t nop = 0;
  InstrFlags flags;
};
[[nodiscard]] BuildStatus build_cat3(const ChipInfo& chip, const Cat3& spec, uint64_t* word);

// --- category 4 ------------------------------------------------------------------------------------------------------------------------

struct Cat4 {
  Encoding op = Encoding::Rcp;
  uint8_t dst = 0;
  bool half = false;
  bool dst_convert = false;
  Source src;
  bool saturate = false;
  bool src_r = false;
  InstrFlags flags;
};
[[nodiscard]] BuildStatus build_cat4(const ChipInfo& chip, const Cat4& spec, uint64_t* word);

// --- category 5 ------------------------------------------------------------------------------------------------------------------------

struct Cat5 {
  Encoding op = Encoding::Sam;
  uint8_t dst = 0;
  uint8_t wrmask = 0xF;
  uint8_t type = kTypeF32;
  bool rck = false;             // residency check (A6xx+): TYPE 7, write mask x
  bool full = true;             // coordinate sources full
  bool has_src1 = true, has_src2 = false;
  uint8_t src1 = 0, src2 = 0;   // regids
  bool is_3d = false, array = false, offset = false, projected = false, sv = false, clp = false;
  bool one_d = false;           // isam's 1D bit (stored inverted)
  TextureSelect select;         // SAMP/TEX, or S2EN_BINDLESS with a descriptor mode
  InstrFlags flags;             // sy, jp only
};
// The sampling, query, derivative and quad/subgroup forms (every cat5 encoding but tcinv, which build_tcinv makes, and the
// image-processing forms, which go through build_raw).
[[nodiscard]] BuildStatus build_cat5(const ChipInfo& chip, const Cat5& spec, uint64_t* word);
[[nodiscard]] BuildStatus build_tcinv(const ChipInfo& chip, const InstrFlags& flags, uint64_t* word);

// --- category 6 ------------------------------------------------------------------------------------------------------------------------

// ldg dst, [src1 + off], size: src1 a 64-bit address in a register pair.
[[nodiscard]] BuildStatus build_ldg(const ChipInfo& chip, uint8_t dst, uint8_t address, int32_t offset, uint8_t type, uint8_t components,
                                    const InstrFlags& flags, uint64_t* word);
// stg [src1 + off], src3, size.
[[nodiscard]] BuildStatus build_stg(const ChipInfo& chip, uint8_t address, int32_t offset, uint8_t src, uint8_t type, uint8_t components,
                                    const InstrFlags& flags, uint64_t* word);
// ldl, ldp, ldlw: dst <- [address + offset] (local, private, local linkage).
[[nodiscard]] BuildStatus build_local_load(const ChipInfo& chip, Encoding op, uint8_t dst, uint8_t address, int32_t offset, uint8_t type,
                                           uint8_t components, const InstrFlags& flags, uint64_t* word);
// stl, stp, stlw: [address + offset] <- src.
[[nodiscard]] BuildStatus build_local_store(const ChipInfo& chip, Encoding op, uint8_t address, int32_t offset, uint8_t src, uint8_t type,
                                            uint8_t components, const InstrFlags& flags, uint64_t* word);
// ldlv dst, offset (load a varying from local memory).
[[nodiscard]] BuildStatus build_ldlv(const ChipInfo& chip, uint8_t dst, uint16_t offset, uint8_t type, uint8_t components,
                                     const InstrFlags& flags, uint64_t* word);

// The A6xx+ ldc/ldc.k operands.
struct Cat6Ldc {
  uint8_t dst = 0;             // ldc: destination GPR
  bool to_constants = false;   // ldc.k: load into c[a1.x], `load_size` vec4
  uint8_t load_size = 1;       // ldc.k: 1..256
  uint8_t ubo = 0;             // UBO index (immediate in descriptor mode 0) or the register holding it
  uint8_t mode = 0;            // 0 immediate, 1 uniform register, 2 non-uniform register
  bool bindless = false;
  uint8_t base = 0;            // bindless descriptor set
  bool offset_immediate = true;
  uint8_t offset = 0;          // vec4 offset (immediate) or the register holding it
  bool offset_shared = false;  // SP: the offset register is a shared register (A8xx)
  uint8_t component = 0;       // ldc: OFFSET[10:9], first component
  uint8_t components = 4;      // 1..4
  bool uniform = false;        // ldc: U
  InstrFlags flags;
};
[[nodiscard]] BuildStatus build_ldc(const ChipInfo& chip, const Cat6Ldc& spec, uint64_t* word);
// ldg.k (A6xx+): `load_size` vec4 from [address + offset] into the constant file at `dst`.
[[nodiscard]] BuildStatus build_ldg_k(const ChipInfo& chip, const ConstDst& dst, uint8_t address, int32_t offset, uint8_t load_size,
                                      const InstrFlags& flags, uint64_t* word);
// stc (A6xx+): `components` (1..4) values from src into the constant file.
[[nodiscard]] BuildStatus build_stc(const ChipInfo& chip, const ConstDst& dst, uint8_t src, uint8_t type, uint8_t components,
                                    const InstrFlags& flags, uint64_t* word);
// stsc (A7xx+): into the shared-constant store at `dst` (13 bits).
[[nodiscard]] BuildStatus build_stsc(const ChipInfo& chip, uint16_t dst, uint8_t src, uint8_t type, uint8_t size, const InstrFlags& flags,
                                     uint64_t* word);
// shfl (A6xx+): mode 1 xor, 2 up, 3 down, 6 rotate up, 7 rotate down; the lane from `src2` (a register or, with src2_immediate, a number).
[[nodiscard]] BuildStatus build_shfl(const ChipInfo& chip, uint8_t dst, uint8_t src1, uint8_t src2, bool src2_immediate, uint8_t mode,
                                     uint8_t type, const InstrFlags& flags, uint64_t* word);
// getspid, getwid (A5xx+), getfiberid (A6xx gen4).
[[nodiscard]] BuildStatus build_get_id(const ChipInfo& chip, Encoding op, uint8_t dst, const InstrFlags& flags, uint64_t* word);

// --- category 7 ------------------------------------------------------------------------------------------------------------------------

struct Cat7 {
  Encoding op = Encoding::Bar;
  bool w = false, r = false, l = false, g = false;   // bar, fence
  bool long_sleep = false;                           // sleep: .l
  bool all = false;                                  // dccln, dcinv, dcflu: .all instead of .shr
  InstrFlags flags;
};
// bar, fence, sleep, icinv, dccln, dcinv, dcflu, ccinv (A7xx), lock, unlock (A7xx).
[[nodiscard]] BuildStatus build_cat7(const ChipInfo& chip, const Cat7& spec, uint64_t* word);

struct Alias {
  uint8_t scope = 0;            // 0 tex, 1 rt (A7xx gen3, the render-target destination form), 2 mem
  bool bits = false;            // TYPE: 0 float, 1 bits
  bool size32 = true;           // TYPE_SIZE
  Source src;                   // GPR, constant or immediate (16 bits when !size32)
  uint8_t dst = 0;              // regid, or for scope rt: RT << 2 | component
  uint8_t table_size = 1;       // the number of alias entries of the table (1..16), written on the first entry
  InstrFlags flags;
};
[[nodiscard]] BuildStatus build_alias(const ChipInfo& chip, const Alias& spec, uint64_t* word);

// --- any encoding --------------------------------------------------------------------------------------------------------------------

// Builds any encoding from raw field values, with the checks every builder makes: the generation, the register fields (reg-gpr and the
// cat6 register sources when not immediate) against the chip, and the flags. Used for the encodings without a typed builder (the
// atomics, ldib.b/stib.b, resinfo, the image-processing instructions).
[[nodiscard]] BuildStatus build_raw(const ChipInfo& chip, Encoding e, ArrayView<const FieldValue> values, uint64_t* word);

}  // namespace hardware::adreno_ir3
