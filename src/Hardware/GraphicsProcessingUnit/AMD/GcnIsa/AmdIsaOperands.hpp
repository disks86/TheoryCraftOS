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

// Operands of the AMD shader instruction set, independent of the generation, and their numbers in each generation's operand space
// (docs/Hardware/AMD/GcnShaderIsa.md 5.1), with the inline constants of 5.3.
//
// An Operand names what it is (an SGPR, a VGPR, VCC, M0, an inline constant, a literal ...). encode_operand() turns it into the 8- or
// 9-bit field value of a target, applying the generation rules: M0 and NULL swap between GFX10 (124 / 125) and GFX11 (125 / 124); NULL
// does not exist before GFX10; the trap temporaries start at 108 from GFX9 on and at 112 before; TBA/TMA are operands only before GFX9;
// FLAT_SCRATCH is an operand only on GFX8/9; the aperture operands 235-238 from GFX9 (and not 237/238 on GFX12.5 and GFX13); LDS_DIRECT
// only GFX6 to GFX10.3 except gfx90a; 1/(2*pi) only from GFX8; 64-bit literals (254) only on GFX12.5 and GFX13.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaGeneration.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_isa {

enum class OperandKind : uint8_t {
  None,              // an unused source (encoded as inline 0 where a field must hold something)
  Sgpr,              // index: s<index>
  Vgpr,              // index: v<index> (up to 1023 on GFX12.5; the bits above 7 come from the VGPR MSBs in MODE)
  Ttmp,              // index: ttmp<index>
  VccLo, VccHi, ExecLo, ExecHi, M0, Null, Scc, Vccz, Execz,
  FlatScratchLo, FlatScratchHi,   // GFX8/9 only (102/103)
  XnackMaskLo, XnackMaskHi,       // GFX8/9 chips with XNACK (104/105)
  TbaLo, TbaHi, TmaLo, TmaHi,     // GFX6 to GFX8 (108-111)
  SharedBase, SharedLimit, PrivateBase, PrivateLimit,   // GFX9+ (235-238); PrivateBase/Limit not on GFX12.5/GFX13
  PopsExitingWaveId,              // GFX9 to GFX10.3 (239)
  FlatScratchBaseLo, FlatScratchBaseHi,   // GFX12.5, GFX13 (230/231)
  LdsDirect,                      // GFX6 to GFX10.3, not gfx90a (254)
  InlineInt,         // value: -16 .. 64 (as a signed integer in `value`)
  InlineFloat,       // index: 0 0.5, 1 -0.5, 2 1.0, 3 -1.0, 4 2.0, 5 -2.0, 6 4.0, 7 -4.0, 8 1/(2*pi)
  Literal,           // value: the 32-bit dword that follows the instruction
  Literal64,         // value, value_hi: the 64-bit literal of GFX12.5/GFX13 (operand 254, two dwords)
  Agpr,              // index: a<index>, a CDNA accumulation register (5.8). encode_operand refuses it: only the matrix instructions, the
                     // v_accvgpr moves and (gfx90a+) the memory instructions' acc bit name AGPRs, and those encoders handle it themselves
};

struct Operand {
  OperandKind kind = OperandKind::None;
  bool high = false;          // GFX11+ true16: the high 16-bit half of a VGPR (bit 7 of an 8-bit VGPR field)
  uint16_t index = 0;
  uint32_t value = 0;
  uint32_t value_hi = 0;
};

constexpr Operand sgpr(uint32_t n) { return Operand{OperandKind::Sgpr, false, static_cast<uint16_t>(n), 0, 0}; }
constexpr Operand vgpr(uint32_t n, bool high = false) { return Operand{OperandKind::Vgpr, high, static_cast<uint16_t>(n), 0, 0}; }
constexpr Operand agpr(uint32_t n) { return Operand{OperandKind::Agpr, false, static_cast<uint16_t>(n), 0, 0}; }
constexpr Operand ttmp(uint32_t n) { return Operand{OperandKind::Ttmp, false, static_cast<uint16_t>(n), 0, 0}; }
constexpr Operand special(OperandKind kind) { return Operand{kind, false, 0, 0, 0}; }
constexpr Operand vcc() { return special(OperandKind::VccLo); }
constexpr Operand vcc_hi() { return special(OperandKind::VccHi); }
constexpr Operand exec() { return special(OperandKind::ExecLo); }
constexpr Operand exec_hi() { return special(OperandKind::ExecHi); }
constexpr Operand m0() { return special(OperandKind::M0); }
constexpr Operand null() { return special(OperandKind::Null); }
constexpr Operand scc() { return special(OperandKind::Scc); }
constexpr Operand literal(uint32_t value) { return Operand{OperandKind::Literal, false, 0, value, 0}; }
constexpr Operand literal64(uint64_t value) {
  return Operand{OperandKind::Literal64, false, 0, static_cast<uint32_t>(value), static_cast<uint32_t>(value >> 32)};
}
constexpr Operand inline_int(int32_t value) { return Operand{OperandKind::InlineInt, false, 0, static_cast<uint32_t>(value), 0}; }
constexpr Operand inline_float(uint32_t which) { return Operand{OperandKind::InlineFloat, false, static_cast<uint16_t>(which), 0, 0}; }

inline constexpr uint16_t kOperandLiteral = 255, kOperandLiteral64 = 254, kOperandVgpr0 = 256;
inline constexpr uint16_t kOperandDpp16 = 250, kOperandSdwa = 249, kOperandDpp8 = 233, kOperandDpp8Fi = 234;

enum class OperandStatus : uint8_t {
  Ok,
  NotOnTarget,     // the operand does not exist on this generation (NULL on GFX9, TBA on GFX9, LDS_DIRECT on GFX11 ...)
  OutOfRange,      // a register number beyond the operand space (s106, v256 without MSBs, ttmp16, an inline integer outside -16..64)
  WrongSlot,       // a VGPR in a scalar field, a constant in a destination, LDS_DIRECT outside src0
};
const char* operand_status_name(OperandStatus status);

// Where an operand goes: a scalar destination (7 bits), a scalar source (8 bits), a vector source (9 bits) or a VGPR-only field (8 bits).
enum class Slot : uint8_t { ScalarDst, ScalarSrc, VectorSrc, VgprOnly };

struct EncodedOperand {
  uint16_t code = 0;          // the field value
  uint8_t literal_dwords = 0; // 1 or 2 when a literal follows
};

// The field value of `operand` in `slot` on `target`. For VGPRs the result holds the low eight bits of the register number (plus 256 in
// a 9-bit source field, plus 128 for a true16 high half in an 8-bit field); the VGPR MSB of GFX12.5 is the caller's (vgpr_msb()).
[[nodiscard]] OperandStatus encode_operand(const IsaTarget& target, const Operand& operand, Slot slot, EncodedOperand* out);
// The two high bits of a GFX12.5 VGPR number (0 for v0-v255).
constexpr uint32_t vgpr_msb(const Operand& operand) { return operand.kind == OperandKind::Vgpr ? (operand.index >> 8) & 3u : 0u; }

// The operand a field value names on `target` (the inverse of encode_operand, for the decoder). Literals come back as Literal with
// value 0: the caller reads the dword. False for a value that names nothing on the target.
[[nodiscard]] bool decode_operand(const IsaTarget& target, uint16_t code, bool nine_bits, Operand* out);

// Inline constants (5.3). The operand size decides the float format: 16 (f16), 32 (f32) or 64 (f64; the 32-bit literal then supplies the
// high half of a double, as before GFX12.5).
enum class OperandSize : uint8_t { Bits16, Bits32, Bits64 };
// The inline constant whose value is `bits` for an operand of `size` read as a float or integer instruction operand: integers -16..64
// sign-extended to the size, then the float constants in the size's format, then 1/(2*pi) from GFX8 on. Empty when none is.
[[nodiscard]] Optional<Operand> inline_constant(const IsaTarget& target, uint64_t bits, OperandSize size, bool float_operand);
// The smallest source for `bits`: an inline constant, else a 32-bit literal, else (GFX12.5, GFX13, 64-bit operands of non-VOP3 formats)
// a 64-bit literal. A 64-bit float whose low 32 bits are zero takes a 32-bit literal (the high half); a 64-bit integer that is a sign- or
// zero-extended 32-bit value takes a 32-bit literal. Empty when only a 64-bit literal would do and the target or format has none.
[[nodiscard]] Optional<Operand> constant_operand(const IsaTarget& target, uint64_t bits, OperandSize size, bool float_operand, bool allow_literal64);

// Packed 16-bit operands (VOP3P, GFX9+; 5.3). An inline constant supplies one 32-bit value and opsel/opsel_hi pick the half each lane
// half reads.
enum class PackedType : uint8_t { F16, Bf16, I16 };
struct PackedConstant {
  Operand operand;
  bool high_reads_low = false;   // the instruction must clear this source's opsel_hi bit, so that the high half also reads bits [15:0]
};
// The inline constant that gives the packed pair `bits` (low half [15:0], high half [31:16]) to an instruction of `type`; empty when none
// does. `vop2_fmac` is the VOP2 v_pk_fmac_f16 of GFX11+, which receives an f16 constant in both halves and has no opsel.
[[nodiscard]] Optional<PackedConstant> packed_constant(const IsaTarget& target, uint32_t bits, PackedType type, bool vop2_fmac = false);

// The bit patterns of the float inline constants (index as InlineFloat; 8 is 1/(2*pi)).
uint64_t inline_float_bits(uint32_t which, OperandSize size);
uint16_t inline_bf16_bits(uint32_t which);

}  // namespace hardware::amd_isa
