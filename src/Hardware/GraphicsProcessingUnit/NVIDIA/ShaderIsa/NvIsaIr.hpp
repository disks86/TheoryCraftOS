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

// The scalar intermediate form the unit's compiler back ends work on (docs/Hardware/Nvidia/ShaderIsa.md 11.2-11.6, DriverArchitecture.md 4.4):
// TGSI (the parsed form of AMD/Gcn/TgsiParse.hpp) split into one operation per 32-bit component, over numbered values, before any
// generation's encoding is chosen.
//
//   - A value is one 32-bit register, an aligned vector of 2 or 4 registers (texture results, 64-bit products, packed texture sources) or one
//     predicate. Values are not in SSA form: each TGSI temporary and output component is one value written wherever the program writes it, so
//     IF / ELSE / ENDIF need no merges. The parsed TGSI has no loops, so the code in layout order is a topological order of every path, and a
//     value's live range is the span from its first to its last appearance (allocate_registers relies on that).
//   - Operands are values (a component of a vector value), 32-bit immediates (bit patterns: nothing here computes in floating point, as the
//     AArch64 kernel requires), constant-buffer words c[cb][offset] (CONST[i].c is c[kTgsiConstantBuffer][16 i + 4 c]) and the zero register.
//     Float operations may carry negate and absolute-value modifiers on their operands; integer operations never do (the lowering applies
//     TGSI's integer modifiers with operations of their own).
//   - Inputs are read at the entry (ALD for vertex attributes, IPA for pixel inputs, at the 11.2 attribute addresses), outputs are written at
//     the end (AST, or for a pixel program the 11.3 output addresses, which the back end turns into the output GPRs).
//   - Sine and cosine take radians; a back end scales them for its MUFU. Integer division (11.6) is expanded inline (emit_udiv, emit_idiv).
//
// Register allocation (allocate_registers) is a linear scan over those live ranges within a generation's limits; a program that needs more
// registers than the limit fails with ShaderError::TooLarge (there is no spilling to local memory).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_isa {

inline constexpr uint32_t kIrNoValue = 0xffffffffu;
// The constant buffers the back ends read TGSI's constants and texture handles from (ShaderMetadata::target words name them too).
inline constexpr uint8_t kTgsiConstantBuffer = 1;
inline constexpr uint8_t kTgsiTextureHandleBuffer = 2;   // word i: the texture handle of SAMP[i] (texture header | sampler index, 11.5)

enum class IrOp : uint8_t {
  Mov,        // dst = s0 (any operand; float modifiers apply)
  FAdd,       // dst = s0 + s1
  FMul,       // dst = s0 * s1
  FFma,       // dst = s0 * s1 + s2 (fused)
  FMin,       // IEEE minNum / maxNum: a NaN operand gives the other one
  FMax,
  MuFu,       // dst = f(s0), f = IrMuFu in `sub`
  FRnd,       // dst = round(s0) as a float, IrRound in `sub`
  F2I,        // float to signed (is_signed) or unsigned integer, toward zero, saturating
  I2F,        // signed (is_signed) or unsigned integer to float, to nearest even
  FSetP,      // predicate dst = s0 <cmp> s1 (IrCmp in `sub`; Ne is unordered, the others ordered)
  ISetP,      // predicate dst = s0 <cmp> s1, signed (is_signed) or unsigned
  Sel,        // dst = pred ? s0 : s1
  IAdd,       // dst = s0 + s1 + s2 (s2 may be none); `neg` on an operand is the integer negate here
  IMul,       // dst = low 32 bits of s0 * s1
  IMulWide,   // dst (2 registers) = s0 * s1 as an unsigned 64-bit product: component 0 the low word, 1 the high word
  IMad,       // dst = low 32 bits of s0 * s1 + s2
  IMin,       // signed (is_signed) or unsigned minimum / maximum
  IMax,
  IAbs,       // dst = |s0| (two's complement; INT_MIN stays)
  Lop3,       // dst = lut(s0, s1, s2), the 8-bit table in `sub` (s0 = 0xf0, s1 = 0xcc, s2 = 0xaa)
  Shl,        // dst = s0 << (s1 & 31)
  Shr,        // dst = s0 >> (s1 & 31), arithmetic when is_signed
  LoadAttr,   // vertex: dst = a[addr]
  Interp,     // pixel: dst = the input at a[addr] interpolated as IrInterp in `sub`
  StoreAttr,  // vertex: a[addr] = s0
  PixelOut,   // pixel: the 11.3 output address `addr` (16 n + 4 c, 0x84 depth) takes s0 at the end of the program
  Tex,        // dst (4 registers) = the texel of sampler `sampler`: s0-s3 the coordinates (tex_coords of them, the array layer last),
              // s4 the bias (IrLod::Bias) or level (IrLod::Level)
  Kill,       // discard the pixel where pred holds (pred kIrNoValue: unconditionally)
  If,         // begin a region run where pred holds
  Else,
  EndIf,
};

enum class IrCmp : uint8_t { Lt, Eq, Le, Gt, Ne, Ge };
enum class IrRound : uint8_t { Nearest, Floor, Ceil, Trunc };
enum class IrMuFu : uint8_t { Rcp, Rsq, Sqrt, Ex2, Lg2, Sin, Cos };
enum class IrInterp : uint8_t { Perspective, Flat, ScreenLinear };
enum class IrLod : uint8_t { Auto, Bias, Level };
// The texture targets of TgsiShader::sampler_target.
enum class IrTexTarget : uint8_t { T1D, T2D, T3D, Cube, Array1D, Array2D, ArrayCube };

enum class IrFile : uint8_t { Gpr, Pred };

struct IrValueInfo {
  IrFile file = IrFile::Gpr;
  uint8_t width = 1;   // registers: 1, 2 or 4 (predicates: 1)
};

struct IrOperand {
  enum class Kind : uint8_t { None, Value, Imm, Const, Zero };
  Kind kind = Kind::None;
  uint8_t comp = 0;         // the register of a vector value
  bool neg = false, abs = false;
  uint8_t cb = 0;
  uint16_t offset = 0;      // byte offset in constant buffer `cb`, a multiple of 4
  uint32_t value = kIrNoValue;
  uint32_t imm = 0;

  static constexpr IrOperand none() { return IrOperand{}; }
  static constexpr IrOperand zero() { return IrOperand{Kind::Zero}; }
  static constexpr IrOperand of(uint32_t v, uint8_t component = 0) {
    IrOperand o{Kind::Value, component};
    o.value = v;
    return o;
  }
  static constexpr IrOperand immediate(uint32_t bits) {
    IrOperand o{Kind::Imm};
    o.imm = bits;
    return o;
  }
  static constexpr IrOperand constant(uint8_t buffer, uint16_t byte_offset) {
    IrOperand o{Kind::Const};
    o.cb = buffer;
    o.offset = byte_offset;
    return o;
  }
  constexpr IrOperand negated(bool on = true) const {
    IrOperand o = *this;
    o.neg = on ? !o.neg : o.neg;
    return o;
  }
  constexpr IrOperand absolute() const {
    IrOperand o = *this;
    o.abs = true;
    o.neg = false;
    return o;
  }
  constexpr bool is_value() const { return kind == Kind::Value; }
};

inline constexpr uint32_t kIrSources = 5;

struct IrInst {
  IrOp op = IrOp::Mov;
  uint8_t sub = 0;               // IrCmp, IrRound, IrMuFu, IrInterp, the LOP3 table
  bool saturate = false;         // float results clamped to [0, 1]
  bool is_signed = false;
  uint8_t sampler = 0;           // Tex
  uint8_t tex_target = 0;        // Tex: IrTexTarget
  uint8_t tex_lod = 0;           // Tex: IrLod
  uint8_t tex_coords = 0;        // Tex: coordinate operands (layer included)
  bool pred_invert = false;
  uint8_t dst_comp = 0;          // the register of a vector destination written (Mov into a packed vector)
  uint16_t addr = 0;             // LoadAttr, Interp, StoreAttr, PixelOut
  uint32_t dst = kIrNoValue;
  uint32_t pred = kIrNoValue;    // Sel, Kill, If
  IrOperand src[kIrSources];
  uint32_t line = 0;             // TGSI line
};

// One input or output of the program as the back end links it (gpu::ShaderLink with the attribute address).
struct IrLink {
  gcn::TgsiSemantic semantic = gcn::TgsiSemantic::None;
  uint8_t semantic_index = 0;
  bool flat = false;
  uint16_t address = 0xffff;     // a[] address of component x (0xffff: not linked); pixel outputs: the 11.3 address
  uint8_t mask = 0;              // components read or written
};

struct IrProgram {
  explicit IrProgram(allocators::IAllocator& allocator) : code(allocator), values(allocator) {}
  bool fragment = false;
  List<IrInst> code;
  List<IrValueInfo> values;
  // Interface.
  uint32_t input_count = 0, output_count = 0;
  IrLink inputs[gcn::TgsiShader::kMaxInputs];
  IrLink outputs[gcn::TgsiShader::kMaxOutputs];
  uint32_t samplers_used = 0;
  uint32_t constant_rows = 0;        // rows of CONST read (highest + 1)
  uint32_t color_targets = 0;        // pixel: bit n when colour target n is written
  bool writes_depth = false, kills = false;
  uint32_t max_if_depth = 0;
};

struct IrError {
  gpu::ShaderError error = gpu::ShaderError::None;
  const char* message = "";
  uint32_t line = 0;
};

// Builds instructions into a program, allocating values. Every call checks for memory and returns false when it ran out (the error is then
// IrError::error == OutOfMemory).
class IrBuilder {
 public:
  explicit IrBuilder(IrProgram& program) : p_(program) {}
  [[nodiscard]] bool new_value(IrFile file, uint8_t width, uint32_t* out);
  [[nodiscard]] bool emit(const IrInst& inst);
  // An instruction with a fresh one-register (or predicate) destination: *out is the value.
  [[nodiscard]] bool op(IrOp op, IrOperand a, IrOperand b, IrOperand c, uint32_t* out, uint8_t sub = 0, bool is_signed = false);
  [[nodiscard]] bool setp(IrOp op, IrCmp cmp, IrOperand a, IrOperand b, bool is_signed, uint32_t* out);
  [[nodiscard]] bool sel(uint32_t pred, bool invert, IrOperand a, IrOperand b, uint32_t* out);
  [[nodiscard]] bool mov(IrOperand a, uint32_t* out) { return op(IrOp::Mov, a, IrOperand::none(), IrOperand::none(), out); }
  IrProgram& program() { return p_; }
  uint32_t line = 0;

 private:
  IrProgram& p_;
};

// 11.6: the unsigned quotient (or remainder when `modulo`) of a / b. The reciprocal recurrence: z, an estimate of 2^32 / b from the float
// reciprocal scaled by 4294966784 (0x4f7ffffe, just below 2^32, so that z never exceeds it), refined once by z += hi(z * (0 - b * z)); then
// q = hi(a * z) and r = a - q * b, corrected twice by "r >= b: q + 1, r - b" (the float estimate leaves q up to two below the quotient; the
// document's single compare assumes an exact z). Division by zero gives 0xffffffff for the quotient and the remainder, as Direct3D defines.
[[nodiscard]] bool emit_udiv(IrBuilder& b, IrOperand a, IrOperand d, bool modulo, uint32_t* out);
// The signed forms: the quotient truncated toward zero, the remainder with the sign of the dividend (C); INT_MIN / -1 wraps to INT_MIN.
// Division by zero gives 0xffffffff (-1) for both.
[[nodiscard]] bool emit_idiv(IrBuilder& b, IrOperand a, IrOperand d, bool modulo, uint32_t* out);

// Lowers a parsed TGSI program. False with `*error` filled: Parse-class problems in the program (an undeclared register, ELSE without IF:
// BadArgument), what the attribute space cannot carry (Unsupported: a generic index of 30 or more, the FACE input, a Kill in a vertex
// program), or OutOfMemory.
struct IrLowerOptions {
  uint32_t color_targets = 1;   // pixel: with FS_COLOR0_WRITES_ALL_CBUFS, COLOR[0] goes to targets 0 .. color_targets - 1
};
[[nodiscard]] bool lower_tgsi(const gcn::TgsiShader& shader, const IrLowerOptions& options, IrProgram& out, IrError* error);

// Generic attribute slots of the TGSI semantics (11.2): GENERIC[n] is generic n (n below 30), COLOR[k] generic 30 + k, FOG the fog coordinate,
// PSIZE the point size, POSITION the position. False for a semantic with no a[] place.
[[nodiscard]] bool tgsi_attribute_address(gcn::TgsiSemantic semantic, uint32_t index, uint32_t component, uint32_t* address);

// --- register allocation ------------------------------------------------------------------------------------------------------------------

struct IrRegisterLimits {
  uint32_t gprs = 0;           // R0 .. gprs - 1 usable
  uint32_t predicates = 0;     // P0 .. predicates - 1
  uint32_t reserved_low = 0;   // R0 .. reserved_low - 1 are never given to a value (pixel outputs)
};

struct IrAllocation {
  explicit IrAllocation(allocators::IAllocator& allocator) : location(allocator) {}
  List<uint16_t> location;     // per value: its first register, or its predicate; kIrUnallocated for a value that never appears
  uint32_t gprs_used = 0;      // the highest register given + 1 (reserved_low at least)
  uint32_t predicates_used = 0;
};
inline constexpr uint16_t kIrUnallocated = 0xffff;

// The first register of every value: aligned to its width (1, 2, 4: register_alignment), kept from the first to the last instruction the
// value appears in (a register freed by a value whose last use is instruction i is given again from i + 1, so a destination never shares a
// register with a source of the same instruction). False with ShaderError::TooLarge when the live values do not fit the limits, or
// BadArgument for an instruction that names a value the program does not have.
[[nodiscard]] bool allocate_registers(const IrProgram& program, const IrRegisterLimits& limits, allocators::IAllocator& allocator, IrAllocation& out,
                                      IrError* error);

}  // namespace hardware::nv_isa
