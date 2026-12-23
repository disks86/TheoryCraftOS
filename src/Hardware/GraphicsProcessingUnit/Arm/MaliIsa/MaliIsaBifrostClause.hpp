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

// The Bifrost (v6, v7) clause layer of docs/Hardware/Arm/MaliShaderIsa.md sections 8.1 to 8.6: the 45-bit clause header, the 35-bit register block of
// a tuple and its write-mode table, the 3-bit source selectors and the FAU index, the 78-bit tuple, the 14 quadword formats that pack a clause of 1 to 8
// tuples, and the embedded constants with their PC-relative markers.
//
// Layers:
//   - pack_header / unpack_header: the header fields (bits 4:0 and 14 are zero).
//   - encode_block / decode_block: the register block as reads (ports 0, 1, 2) and the two writes of the previous tuple's results (FMA, ADD), with the
//     control value, the 63 - x trick for two reads, the "+16 when reg2 == reg3" rule and the first tuple's bit moves.
//   - pack_clause / unpack_clause: a Clause (header, tuples as raw bits, constants as stored) as quadwords. The decoder refuses every word the table of
//     section 8.6 does not produce: it finds the tuple count from the tags, reads the fields and packs them again, so a reserved bit, a wrong literal or
//     a wrong position nibble is an invalid encoding (INSTR_INVALID_ENC on hardware).
//   - arrange_constants / constant_modes / logical_constant: the constant procedure of section 8.6. arrange_constants places the clause's constants (as
//     the tuples number them) so that every pair decodes as intended (swapping pairs whose markers would read as PC-relative, the pc_hi nibble, the
//     padding nibble, moving a PC-relative constant out of EC0 for 5 and 8 tuples) and renumbers the tuples' FAU indices; constant_modes reads the
//     markers back.
//
// A quadword is 128 bits, little-endian in memory: `lo` holds bytes 0 to 7. No allocation; reentrant.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_isa::bifrost {

// ---- clause header (section 8.2)

namespace flow {
inline constexpr uint8_t kEnd = 0;                        // end of shader
inline constexpr uint8_t kPcReconverge = 1;               // not back-to-back, PC-encoded reconvergence
inline constexpr uint8_t kReconverge = 2;                 // not back-to-back, unconditional reconvergence
inline constexpr uint8_t kContinue = 3;                   // not back-to-back, no reconvergence
inline constexpr uint8_t kBackToBackReconverge = 4;
inline constexpr uint8_t kBackToBack = 5;
inline constexpr uint8_t kWriteElisionReconverge = 6;     // back-to-back, the slot-3 write of the clause dropped
inline constexpr uint8_t kWriteElision = 7;
}  // namespace flow

struct ClauseHeader {
  uint8_t flush_to_zero = 0;        // 2 bits: 0 disable, 1 DX11 rules, 2 always, 3 abrupt
  bool suppress_inf = false;
  bool suppress_nan = false;
  uint8_t float_exceptions = 0;     // 2 bits: 0 enabled, 1 disabled, 2 precise division, 3 precise square root
  uint8_t flow_control = flow::kContinue;   // 3 bits
  bool terminate_discarded_threads = false;
  bool next_clause_prefetch = false;
  bool staging_barrier = false;
  uint8_t staging_register = 0;     // 6 bits: first register of the staging range
  uint8_t dependency_wait = 0;      // slots the next clause waits for
  uint8_t dependency_slot = 0;      // 3 bits: the slot this clause's message signals
  uint8_t message_type = 0;         // 5 bits (the values of bifrost::message)
  uint8_t next_message_type = 0;    // 5 bits

  bool operator==(const ClauseHeader& o) const {
    return flush_to_zero == o.flush_to_zero && suppress_inf == o.suppress_inf && suppress_nan == o.suppress_nan &&
           float_exceptions == o.float_exceptions && flow_control == o.flow_control && terminate_discarded_threads == o.terminate_discarded_threads &&
           next_clause_prefetch == o.next_clause_prefetch && staging_barrier == o.staging_barrier && staging_register == o.staging_register &&
           dependency_wait == o.dependency_wait && dependency_slot == o.dependency_slot && message_type == o.message_type &&
           next_message_type == o.next_message_type;
  }
};

inline constexpr uint32_t kHeaderBits = 45;
// The 45 header bits; empty when a field does not fit its width.
[[nodiscard]] Optional<uint64_t> pack_header(const ClauseHeader& header);
// Empty when a zero bit (4:0, 14) or a bit above 44 is set.
[[nodiscard]] Optional<ClauseHeader> unpack_header(uint64_t bits);

// ---- register block (section 8.4)

inline constexpr uint8_t kNoRegister = 0xFF;
inline constexpr uint32_t kRegisters = 64;
inline constexpr uint32_t kBlockBits = 35;

enum class Part : uint8_t { Full, Low, High };   // a whole register, or its low or high 16 bits

struct RegisterWrite {
  uint8_t reg = kNoRegister;
  Part part = Part::Full;
  bool used() const { return reg != kNoRegister; }
  bool operator==(const RegisterWrite& o) const { return reg == o.reg && (reg == kNoRegister || part == o.part); }
};

// The meaning of one register block. The writes are the results of the previous tuple of the clause (in the first tuple: of the last tuple).
struct RegisterBlock {
  uint8_t read[3] = {kNoRegister, kNoRegister, kNoRegister};   // ports 0, 1, 2
  RegisterWrite fma;     // the FMA result (through slot 2, or slot 3 when slot 2 reads)
  RegisterWrite add;     // the ADD result (slot 3)
  uint8_t fau_idx = 0;

  bool operator==(const RegisterBlock& o) const {
    return read[0] == o.read[0] && read[1] == o.read[1] && read[2] == o.read[2] && fma == o.fma && add == o.add && fau_idx == o.fau_idx;
  }
};

// The six fields of the 35 bits, low bit first: fau_idx 8, reg3 6, reg2 6, reg0 5, reg1 6, ctrl 4.
struct RawBlock {
  uint8_t fau_idx = 0, reg3 = 0, reg2 = 0, reg0 = 0, reg1 = 0, ctrl = 0;
};
uint64_t pack_raw_block(const RawBlock& raw);
RawBlock unpack_raw_block(uint64_t bits);

// One row of the mode table of section 8.4.
enum class SlotOp : uint8_t { Idle, Read, Write, WriteLow, WriteHigh };
struct BlockMode {
  bool valid;
  SlotOp slot2, slot3;
  bool slot3_fma;           // slot 3 holds the FMA result (otherwise the ADD result)
};
// Modes 0 to 31; the reserved ones have valid == false.
BlockMode block_mode(uint8_t mode);

enum class BlockError : uint8_t {
  None,
  BadRegister,       // a register number of 64 or more
  PortOrder,         // port 1 without port 0, or port 0 above port 1, or the same register twice at r32 or above (use one port)
  ReadAndTwoWrites,  // port 2 read while both results are written: slot 2 cannot do both
  SameRegister,      // the block cannot name the same register in slots 2 and 3 for this combination (it reads as another mode)
  FirstTupleWrites,  // the first tuple writes both results of the last tuple: its block has room for one write
  ReservedMode,      // a decoded control value names a reserved mode
  FirstTupleSlots,   // the first tuple uses one of slots 2 and 3 with reg2 != reg3 (INSTR_INVALID_ENC)
};
const char* block_error_name(BlockError error);

// `first`: the block of the first tuple of the clause.
[[nodiscard]] BlockError encode_block(const RegisterBlock& block, bool first, uint64_t* bits);
[[nodiscard]] BlockError decode_block(uint64_t bits, bool first, RegisterBlock* out);

// ---- source selectors and the FAU index (section 8.5)

namespace selector {
inline constexpr uint8_t kPort0 = 0, kPort1 = 1, kPort2 = 2;
inline constexpr uint8_t kZeroOrT = 3;     // FMA: zero; ADD: T, this tuple's FMA result
inline constexpr uint8_t kFauLow = 4, kFauHigh = 5;
inline constexpr uint8_t kT0 = 6, kT1 = 7; // the previous tuple's FMA and ADD results
}  // namespace selector

// Whether a selector reads a passthrough (T, T0 or T1).
inline bool is_temporary(table::Unit unit, uint8_t sel) { return sel >= selector::kT0 || (unit == table::Unit::Add && sel == selector::kZeroOrT); }

namespace special {
inline constexpr uint8_t kZero = 0, kLaneId = 1, kWarpId = 2, kCoreId = 3, kFramebufferSize = 4, kAtestDatum = 5, kSamplePositions = 6;
inline constexpr uint8_t kBlendDescriptor0 = 8;   // 8 to 15: blend descriptors 0 to 7
}  // namespace special

enum class FauKind : uint8_t { Special, Constant, Uniform };
struct FauRef {
  FauKind kind = FauKind::Special;
  uint8_t index = 0;        // Special: the value; Constant: the constant number 0 to 5; Uniform: the 64-bit slot 0 to 127
  uint8_t low_nibble = 0;   // Constant: ORed into the constant's low 4 bits
  bool operator==(const FauRef& o) const { return kind == o.kind && index == o.index && low_nibble == o.low_nibble; }
};
// Empty for a reserved special value (7, 16 to 31).
[[nodiscard]] Optional<FauRef> decode_fau(uint8_t fau_idx);
// Empty for a value out of range (a reserved special, a constant above 5, a nibble above 15, a uniform above 127).
[[nodiscard]] Optional<uint8_t> encode_fau(const FauRef& ref);
// The fau_idx high nibble that selects constant `number` (0 to 5): 4, 5, 6, 7, 2, 3.
uint8_t constant_nibble(uint8_t number);

// ---- tuples (section 8.4)

inline constexpr uint32_t kFmaBits = 23, kAddBits = 20, kTupleBits = 78;

struct Bits128 {
  uint64_t lo = 0, hi = 0;
  uint64_t get(uint32_t pos, uint32_t width) const;          // width <= 64
  void set(uint32_t pos, uint32_t width, uint64_t value);     // the low `width` bits of value
  bool operator==(const Bits128& o) const { return lo == o.lo && hi == o.hi; }
};

struct Tuple {
  uint64_t regs = 0;   // 35 bits
  uint32_t fma = 0;    // 23 bits
  uint32_t add = 0;    // 20 bits
  bool operator==(const Tuple& o) const { return regs == o.regs && fma == o.fma && add == o.add; }
};
Bits128 tuple_bits(const Tuple& tuple);
Tuple tuple_from_bits(const Bits128& bits);

// ---- clauses (sections 8.1, 8.6)

using Quadword = Bits128;

inline constexpr uint32_t kMaxTuples = 8;
inline constexpr uint32_t kMaxQuadwords = 13;
inline constexpr uint32_t kMaxConstantSlots = 7;    // EC0 and three constant quadwords (6 tuples); the constant numbers stop at 5
inline constexpr uint32_t kMaxConstants = 6;

struct Clause {
  ClauseHeader header;
  uint8_t tuple_count = 0;           // 1 to 8
  Tuple tuples[kMaxTuples];
  // The constants as stored, by constant number: bits 63:4 (the low 4 bits are zero; the reading tuple supplies them). Slot 0 is EC0 for 3, 5, 6 and 8
  // tuples. constant_count: EC0 (when the tuple count carries one) plus two per constant quadword; 0 for none (EC0 then reads zero).
  uint8_t constant_count = 0;
  uint64_t constants[kMaxConstantSlots] = {};
  uint16_t ec0_marker = 0;           // the 15-bit M sub-field of 3 and 6 tuples: M1 in bits 3:0, M2 in bits 7:4

  bool operator==(const Clause& o) const;
};

// Whether the instruction words of a clause of `tuples` carry the free constant EC0 (3, 5, 6, 8), and whether it has the M field (3, 6).
bool carries_ec0(uint32_t tuples);
bool ec0_has_marker(uint32_t tuples);
uint32_t instruction_quadwords(uint32_t tuples);   // 0 for a count outside 1 to 8
uint32_t constant_word_limit(uint32_t tuples);     // constant quadwords the position table allows
// The position nibble of constant word `word` of a clause of `tuples`; empty past the table.
[[nodiscard]] Optional<uint8_t> constant_position(uint32_t tuples, uint32_t word);
// The constant number of the first constant and the tuple count a position nibble names; empty for 15.
struct PositionInfo {
  uint8_t first_constant, tuples;
};
[[nodiscard]] Optional<PositionInfo> position_info(uint8_t position);

enum class ClauseError : uint8_t {
  None,
  TupleCount,      // not 1 to 8
  ConstantCount,   // more constants than the tuple count holds, or a count that does not fill whole quadwords
  Header,          // a header field too wide, or reserved header bits set
  ConstantBits,    // a constant with its low 4 bits set
  Truncated,       // the words end inside the clause
  BadTag,          // the tags name no clause the table of section 8.6 produces
  BadPosition,     // a constant quadword whose position nibble or tag is wrong for the clause
  Reserved,        // a reserved or literal bit differs from what the format writes
  Marker,          // arrange_constants: a PC-relative constant that does not fit 28 bits of high half, or no place for it
  BadReference,    // arrange_constants: a tuple names a constant that does not exist
};
const char* clause_error_name(ClauseError error);

// Packs the clause into `out` and sets `*quadwords` to the count used (at most 13).
[[nodiscard]] ClauseError pack_clause(const Clause& clause, Quadword (&out)[kMaxQuadwords], uint32_t* quadwords);
// Reads one clause from the start of `words`; `*used` is the quadwords it takes.
[[nodiscard]] ClauseError unpack_clause(ArrayView<const Quadword> words, Clause* out, uint32_t* used);

// ---- embedded constants (section 8.6)

enum class ConstantMode : uint8_t {
  Absolute,   // the value as stored
  PcLo,       // the 60 stored bits sign-extended, plus the clause address (decoded only; no encoder needs it)
  PcHi,       // the low 32 bits as stored; the high half sign-extended from 28 bits, plus the clause address shifted left by 32
  LoHi,       // each 32-bit half relative (decoded only; what the hardware adds is a section 19 gap)
};

// The modes the markers give each constant slot. False for an invalid marker (M1 = 3, or M1 = 7 with M2 above 3).
[[nodiscard]] bool constant_modes(const Clause& clause, ConstantMode (&out)[kMaxConstantSlots]);
// M1 and M2 of a stored pair.
inline uint8_t pair_m1(uint64_t first, uint64_t second) { return static_cast<uint8_t>(((first >> 60) - (second >> 60)) & 15); }
inline uint8_t pair_m2(uint64_t first, uint64_t second) { return static_cast<uint8_t>((((first >> 28) & 15) - ((second >> 28) & 15)) & 15); }

// A constant as the tuples see it, before the PC is added: PcHi gets its high half sign-extended from 28 bits; the others are returned as stored.
uint64_t logical_constant(uint64_t stored, ConstantMode mode);

struct LogicalConstant {
  uint64_t value = 0;         // low 4 bits zero. pc_relative: the low word, and the high word as a signed 28-bit offset from the clause address
  bool pc_relative = false;   // pc_hi
};

// Places `constants` (numbered as the tuples' FAU indices name them) into the clause: constants, constant_count and ec0_marker are set, pairs swapped
// where section 8.6 requires it, and every tuple's fau_idx renumbered to match. The tuple count must be set first. A clause whose tuples read no
// constant may pass none.
[[nodiscard]] ClauseError arrange_constants(Clause& clause, ArrayView<const LogicalConstant> constants);

}  // namespace hardware::mali_isa::bifrost
