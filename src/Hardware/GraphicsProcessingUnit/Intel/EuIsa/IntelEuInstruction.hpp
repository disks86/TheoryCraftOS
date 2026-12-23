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

// The logical form of one EU instruction, independent of the encoding family, and the native encoder and decoder
// (docs/Hardware/Intel/ExecutionUnitIsa.md sections 11.1, 11.2, 11.3, 11.5, 11.6, 11.8; checklist items C5 to C13).
//
// Operands are given in the units of the assembly language: register and subregister (in bytes), the region in elements, immediates as
// raw bits. The encoder turns them into the fields of the device's encoding family and refuses whatever that family cannot express; the
// decoder is its exact inverse, so encode(decode(w)) == w for every word the encoder can produce.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuBits.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuTypes.hpp"

namespace hardware::intel_eu {

// Register files (5.1). Mrf exists on Gen4 to Gen6 only; Immediate is a source that is an immediate.
enum class RegFile : uint8_t { Arf, Grf, Mrf, Immediate };

// ARF register numbers (5.2): the kind in the high nibble, the instance in the low nibble.
namespace arf {
inline constexpr uint16_t kNull = 0x00, kAddress = 0x10, kAcc0 = 0x20, kFlag0 = 0x30, kMask = 0x40, kMsg = 0x50, kSp = 0x60, kScalar = 0x60,
                          kState = 0x70, kControl = 0x80, kNotification = 0x90, kIp = 0xA0, kTdr = 0xB0, kTimestamp = 0xC0, kFlowControl = 0xD0,
                          kDebug = 0xF0;
}

// A source region in elements (6.1). vstride kVxH is the one-dimensional indirect form.
struct Region {
  uint8_t vstride = 0, width = 1, hstride = 0;
  constexpr bool operator==(const Region&) const = default;
};
inline constexpr Region kScalarRegion{0, 1, 0};

struct Operand {
  RegFile file = RegFile::Arf;
  Type type = Type::UD;
  uint16_t nr = 0;              // register number (ARF: kind | instance); for an MRF, bit 7 is COMPR4 (Gen4/5)
  uint8_t subnr = 0;            // byte offset in the register (direct); the a0 subregister in words (indirect)
  Region region;                // sources
  uint8_t hstride = 1;          // destination horizontal stride, in elements (1, 2 or 4)
  bool negate = false, abs = false;
  bool indirect = false;
  int16_t addr_imm = 0;         // indirect: signed byte offset added to a0.subnr
  uint64_t imm = 0;             // Immediate: the raw bits (16-bit types replicated by the encoder, never by the caller)
  // Align16 (Gen4 to Gen9): per-component swizzle (2 bits each, x in bits 1:0), destination write mask, three-source replicate.
  uint8_t swizzle = 0xE4;
  uint8_t writemask = 0xF;
  bool replicate = false;
  constexpr bool operator==(const Operand&) const = default;
};

inline constexpr Operand null_operand(Type type = Type::UD) {
  Operand o;
  o.file = RegFile::Arf;
  o.nr = arf::kNull;
  o.type = type;
  return o;
}
inline constexpr Operand grf(uint16_t nr, uint8_t subnr, Type type, Region region = {8, 8, 1}) {
  Operand o;
  o.file = RegFile::Grf;
  o.nr = nr;
  o.subnr = subnr;
  o.type = type;
  o.region = region;
  return o;
}
inline constexpr Operand grf_dst(uint16_t nr, uint8_t subnr, Type type, uint8_t hstride = 1) {
  Operand o;
  o.file = RegFile::Grf;
  o.nr = nr;
  o.subnr = subnr;
  o.type = type;
  o.hstride = hstride;
  return o;
}
inline constexpr Operand arf_reg(uint16_t nr, uint8_t subnr, Type type, Region region = {0, 1, 0}) {
  Operand o = grf(nr, subnr, type, region);
  o.file = RegFile::Arf;
  return o;
}
inline constexpr Operand immediate(Type type, uint64_t bits) {
  Operand o;
  o.file = RegFile::Immediate;
  o.type = type;
  o.imm = bits;
  return o;
}

// The SEND-family fields (11.10). Payload and response registers are the instruction's operands: dst is the first response register (or
// null), src[0] the first payload register (Gen4/5: the GRF of the implied move or null; Gen6: an MRF; Xe3 and later: the scalar register
// s0 for a gather send, with the list's byte offset as subnr), src[1] the second payload block of a split send (null otherwise). SEND
// operands are plain register numbers: no subregister (except the 16-byte Gen9-to-Gen11 SENDS forms), no modifiers, no indirect address.
// Where a family stores no type or region for an operand (SENDS sources, Gen12 and later) the decoder reports type UD, region <0;1,0>
// and destination stride 1, and the encoder ignores what the caller gave.
struct SendFields {
  uint8_t sfid = 0;                 // shared function ID (Opcodes companion, "Shared function IDs")
  bool eot = false;                 // end of thread
  // The 32-bit message descriptor (11.10.2) as an immediate. Before Gen12 bit 31 is the EOT bit and must be 0 here (use `eot`); on
  // Gen4/G45 bits 27:24 hold the SFID and must be 0 here (use `sfid`).
  uint32_t desc = 0;
  bool desc_is_reg = false;         // the descriptor is a0.0 (Gen7 and later); `desc` must then be 0, except bits 30:29 on Gen9 (11.10.3)
  // The extended descriptor (11.10.3), Gen9 and later, as an immediate. Bits 3:0 (the Gen9-to-Gen11 SFID) are 0 here; ex_mlen is bits 9:6
  // (10:6 from Xe2).
  uint32_t ex_desc = 0;
  bool ex_desc_is_reg = false;      // the extended descriptor is a0.n (SENDS on Gen9 to Gen11; Gen12 and later); `ex_desc` must then be 0
  uint8_t ex_desc_subnr = 0;        // that a0 subregister, in bytes (a multiple of 4)
  uint32_t ex_desc_extra = 0;       // Xe2 and later with a register extended descriptor: the LSC base offset immediate (11.10.3)
  bool ex_bso = false;              // Gen12.5 and later with a register extended descriptor: extended bindless surface offset
  uint8_t src1_len = 0;             // source 1 length in registers where the instruction holds it (ExBSO, Xe2 UGM, SENDG)
  bool fusion_control = false;      // Gen12 and Gen12.5: serialise across the fused EU pair
  uint8_t base_mrf = 0;             // Gen4, Gen5: the first message register (target of the implied move)
  // SENDG and SENDGC (Xe3P, 11.10.4).
  uint64_t desc64 = 0;              // the 64-bit descriptor (bits 46:0)
  uint8_t src0_len = 0;             // source 0 length in registers
  bool ind_desc_present[2] = {false, false};
  uint8_t ind_desc_index[2] = {0, 0};   // the 64-bit element of s0 holding each indirect descriptor (byte offset / 8)
  constexpr bool operator==(const SendFields&) const = default;
};

struct Instruction {
  Mnemonic op = Mnemonic::Nop;
  uint8_t exec_size = 8;           // channels: 1, 2, 4, 8, 16, 32
  uint8_t channel_offset = 0;      // first channel (multiple of 4 up to Gen12.5, of 8 from Xe2); Gen7 and later
  uint8_t compression = 0;         // Gen4 to Gen6 compression control: 0 none, 1 second half, 2 compressed (16 wide, two registers)
  bool no_mask = false;
  bool saturate = false;
  bool acc_wr_control = false;     // up to Gen12.5
  bool branch_control = false;     // Gen8 and later branches
  bool debug = false;
  bool align16 = false;            // Gen4 to Gen9
  bool atomic = false;             // Gen12 and later: atomic control
  bool no_dd_clear = false, no_dd_check = false;   // up to Gen11
  uint8_t thread_control = 0;      // up to Gen11: 0 normal, 1 atomic, 2 switch, 3 no preempt (Gen10/11)
  uint8_t pred_control = 0;        // 0 none, 1 normal, others as 6.5
  bool pred_inv = false;
  uint8_t flag_nr = 0, flag_subnr = 0;
  uint8_t cond_modifier = 0;       // 6.5; BFN: 0 none, 1 zero, 2 greater, 3 less
  uint8_t math_function = 0;       // MATH (11.5)
  uint8_t sync_function = 0;       // SYNC (11.8)
  uint8_t bfn_function = 0;        // BFN truth table (Gen12.5 and later)
  uint16_t swsb = 0;               // Gen12 and later: the raw SWSB field (8 bits Gen12/12.5, 10 bits from Xe2); see IntelEuScoreboard
  // Branch offsets in bytes, from this instruction (converted to the generation's units by the encoder). Gen4 to Gen6 IF, ELSE, ENDIF and
  // WHILE (and Gen4/5 BREAK, CONTINUE, HALT) keep their single jump count in `jip`. JMPI: `jip` is the target of the immediate form, also
  // from the JMPI itself (the encoder subtracts the 16 bytes of the JMPI where the generation counts from the next instruction); the
  // register form instead names a GRF of type D holding the distance in `src[0]` (Gen7 and later), and `jip` is 0.
  int32_t jip = 0, uip = 0;
  uint8_t pop_count = 0;           // Gen4, Gen5: mask-stack entries popped by ELSE, ENDIF, BREAK, CONTINUE (11.6.2), 0 to 15
  uint8_t dpas_repeat = 1, dpas_depth = 8, dpas_src1_subbyte = 0, dpas_src2_subbyte = 0;
  Operand dst;
  Operand src[3];
  SendFields send;                 // SEND family only; zero otherwise
  constexpr bool operator==(const Instruction&) const = default;
};

enum class EncodeStatus : uint8_t {
  Ok,
  NotInGeneration,      // the instruction does not exist on this generation (11.4)
  NeedsMessageEncoder,  // SEND-family: built by the message encoder (IntelEuSend), not here
  NotSupportedYet,      // a form of this unit that is not written yet (status file names which)
  BadExecSize,
  BadType,              // a type the generation or device does not have, or that the operand position cannot take
  BadRegion,
  BadOperand,           // a register file, number or subregister the encoding cannot hold
  BadImmediate,         // an immediate in a position that cannot take one, or one that does not fit
  BadControl,           // predicate, flag, condition, thread control, channel offset or SWSB value out of range
  BadBranchOffset,      // misaligned or too far for the generation's jump unit
};

enum class DecodeStatus : uint8_t {
  Ok,
  Compacted,            // a 64-bit compacted word: expand it first (IntelEuCompaction)
  UnknownOpcode,
  NeedsMessageDecoder,  // a SEND-family instruction
  NotSupportedYet,
  BadType,              // a type code the generation does not define
  BadRegion,            // a reserved region code
  BadField,             // a reserved value elsewhere
};

const char* encode_status_name(EncodeStatus status);
const char* decode_status_name(DecodeStatus status);

// Encodes one native (128-bit) instruction for `device`. Fields the instruction does not use are zero (11.1 rule 1).
[[nodiscard]] EncodeStatus encode(const DeviceTraits& device, const Instruction& inst, Word128& out);
// Decodes one native instruction.
[[nodiscard]] DecodeStatus decode(const DeviceTraits& device, const Word128& word, Instruction& out);

// The number of sources an instruction takes on `g` (format and, for MATH, the function).
uint32_t source_count(Generation g, const Instruction& inst);

}  // namespace hardware::intel_eu
