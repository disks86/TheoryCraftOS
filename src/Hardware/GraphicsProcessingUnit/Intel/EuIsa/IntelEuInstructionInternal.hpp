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

// Shared pieces of the per-family encoders (IntelEuEncodePreXe.cpp, IntelEuEncodeXe.cpp). Not part of the unit's interface.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstruction.hpp"

namespace hardware::intel_eu::detail {

// Opcode, execution size code and the checks every family shares.
[[nodiscard]] EncodeStatus common_checks(const DeviceTraits& device, const Instruction& inst, uint8_t& opcode, uint8_t& exec_code);
// The checks every SEND form shares (11.10.1 to 11.10.4): fields of other formats zero, plain register operands, the generation's SEND
// fields only.
[[nodiscard]] EncodeStatus send_checks(const DeviceTraits& device, const Instruction& inst);
// IF, ELSE, ENDIF, WHILE, BREAK, CONTINUE, HALT, GOTO, JOIN: the branches whose operands are JIP and UIP only.
bool branch_with_offsets(Mnemonic m);

// The ip operands of the branch encodings that name ip (Gen4/5 flow control, JMPI before Gen12; 11.6): ip:UD, sources with the region
// <4;1,0> (the convention given for Gen9 to Gen11, used for every generation that writes ip operands).
inline constexpr Operand ip_destination() {
  Operand o = arf_reg(arf::kIp, 0, Type::UD);
  o.hstride = 1;
  return o;
}
inline constexpr Operand ip_source() { return arf_reg(arf::kIp, 0, Type::UD, Region{4, 1, 0}); }

// Whether two register operands name the same register the same way (file, number, subregister, type, addressing, modifiers; the region
// of sources and the stride of destinations).
inline bool same_register(const Operand& a, const Operand& b, bool destination) {
  const bool base = a.file == b.file && a.nr == b.nr && a.subnr == b.subnr && a.type == b.type && a.indirect == b.indirect &&
                    a.negate == b.negate && a.abs == b.abs;
  return base && (destination ? a.hstride == b.hstride : a.region == b.region);
}

// The JMPI immediate (11.6): Gen4 and G45 count 16-byte instructions and Gen5 and Gen6 8-byte units, both from the next instruction (a 16-bit
// count on Gen4 and Gen5); Gen7 to Gen11 count bytes from the next instruction; Gen12 and later bytes from the JMPI itself. `jip` is always
// from the JMPI (16 bytes long: the native encoder writes uncompacted words). False when misaligned or out of range.
inline bool jmpi_stored_distance(Generation g, int32_t jip, int32_t& stored) {
  const int64_t from_next = g >= Generation::Gen12 ? int64_t(jip) : int64_t(jip) - 16;
  const int64_t unit = g <= Generation::G45 ? 16 : (g <= Generation::Gen6 ? 8 : 1);
  if ((jip & 7) != 0 || from_next % unit != 0) return false;
  const int64_t count = from_next / unit;
  const int64_t lo = g <= Generation::Gen5 ? -32768 : INT32_MIN, hi = g <= Generation::Gen5 ? 32767 : INT32_MAX;
  if (count < lo || count > hi) return false;
  // The target itself must stay representable as a byte offset from the JMPI.
  const int64_t back = count * unit + (g >= Generation::Gen12 ? 0 : 16);
  if (back < INT32_MIN || back > INT32_MAX) return false;
  stored = static_cast<int32_t>(count);
  return true;
}
// The inverse; false when the stored value names a target that is not a byte offset an int32_t holds.
inline bool jmpi_target_from_stored(Generation g, int32_t stored, int32_t& jip) {
  const int64_t unit = g <= Generation::G45 ? 16 : (g <= Generation::Gen6 ? 8 : 1);
  const int64_t back = int64_t(stored) * unit + (g >= Generation::Gen12 ? 0 : 16);
  if (back < INT32_MIN || back > INT32_MAX || (back & 7) != 0) return false;
  jip = static_cast<int32_t>(back);
  return true;
}
// The register form of JMPI (Gen7 and later): a direct GRF of type D, no modifiers (11.6 rule 4).
inline bool jmpi_register_ok(Generation g, const Operand& o) {
  return g >= Generation::Gen7 && o.file == RegFile::Grf && o.type == Type::D && !o.indirect && !o.negate && !o.abs;
}

// CALL, CALLA, RET, BRD, BRC (11.6; operand layout from IGA's encoder as the document cites it). Before Gen12: CALL and CALLA write the
// return information to their destination and take the target in source 1 (an immediate D: bytes from the CALL, or for CALLA from the start
// of the instruction heap; or for CALL a GRF of type D), source 0 null with the region below; RET has a null UD destination and the return
// information in source 0; BRD and BRC have the destination ip:D and the offset in source 0 (an immediate W before Gen8 and D from Gen8,
// with JIP and, for BRC, UIP where the other branches keep them; or a GRF). Gen12 and later: the target or register is source 0, CALL and
// CALLA keep their destination, the others have none.
inline bool is_call_family(Mnemonic m) { return m == Mnemonic::Call || m == Mnemonic::Calla || m == Mnemonic::Ret; }
inline bool is_diverge_branch(Mnemonic m) { return m == Mnemonic::Brd || m == Mnemonic::Brc; }
// The source 0 region CALL and CALLA write before Gen12: <2;2,1> for CALL before Gen8 and on Gen9 and for CALLA up to Gen10, <2;4,1> for
// CALL on Gen11, no region (all codes zero: <0;1,0>) otherwise.
inline constexpr Region call_source0_region(Generation g, Mnemonic m) {
  if (m == Mnemonic::Call && (g < Generation::Gen8 || g == Generation::Gen9)) return Region{2, 2, 1};
  if (m == Mnemonic::Calla && g <= Generation::Gen9) return Region{2, 2, 1};
  if (m == Mnemonic::Call && g == Generation::Gen11) return Region{2, 4, 1};
  return kScalarRegion;
}
inline constexpr Operand call_source0(Generation g, Mnemonic m) {
  Operand o = null_operand(Type::UD);
  o.region = call_source0_region(g, m);
  return o;
}
// The return-information register of CALL, CALLA (destination) and RET (source 0): a direct GRF of type D or UD without modifiers.
inline bool return_register_ok(const Operand& o) {
  return o.file == RegFile::Grf && (o.type == Type::D || o.type == Type::UD) && !o.indirect && !o.negate && !o.abs;
}
// The ip destination of BRD and BRC: ip:D.
inline constexpr Operand ip_destination_d() {
  Operand o = arf_reg(arf::kIp, 0, Type::D);
  o.hstride = 1;
  return o;
}

// The operands CALL, CALLA, RET, BRD and BRC are written with, and the logical form they decode to. In the logical form CALL and CALLA keep
// the return register in `dst` and the target in `jip` (bytes from the CALL; CALLA: from the start of the instruction heap, not negative)
// or, for CALL, a GRF of type D in src[0]; RET has the return register in src[0]; BRD and BRC have JIP (and BRC UIP) in bytes from the
// branch or a register in src[0] (type W before Gen8, D from Gen8; a register BRC has no UIP). `stored` is the source 0 or source 1
// immediate the word holds: the JIP in the generation's unit (8 bytes for BRD and BRC before Gen8). `uip_stored` is the BRC UIP in the
// same unit, which the family writes to its UIP field.
struct SubroutineWire {
  Instruction x;
  bool two_sources = false;
  bool immediate = false;
  int32_t uip_stored = 0;
};
[[nodiscard]] EncodeStatus subroutine_wire(Generation g, bool simplified, const Instruction& inst, SubroutineWire& out);
// Turns a decoded word (its operands as decode_basic read them) into the logical form; `uip_stored` is what the family's UIP field holds
// (BRC with an immediate only) and `high_ok` whether bits the form leaves unused were zero (or, for Gen7 BRD, the replicated half matched).
[[nodiscard]] DecodeStatus subroutine_logical(Generation g, bool simplified, int32_t uip_stored, Instruction& inst);
inline int32_t subroutine_unit(Generation g, Mnemonic m) { return is_diverge_branch(m) && g < Generation::Gen8 ? 8 : 1; }

// Sign-extends the low `bits` bits of `value`.
constexpr int32_t sign_extend(uint64_t value, uint32_t bits) {
  const uint64_t m = uint64_t(1) << (bits - 1);
  const uint64_t v = value & ((m << 1) - 1);
  return static_cast<int32_t>(static_cast<int64_t>(v ^ m) - static_cast<int64_t>(m));
}

// Stores a field and reports whether it fitted; the encoders turn a miss into the status of the operand being written.
struct Writer {
  Word128& word;
  [[nodiscard]] bool put(const Field& f, uint64_t v) { return set_field(word, f, v); }
};

[[nodiscard]] EncodeStatus encode_legacy(const DeviceTraits& device, const Instruction& inst, Word128& out);
[[nodiscard]] DecodeStatus decode_legacy(const DeviceTraits& device, const Word128& word, Instruction& out);
[[nodiscard]] EncodeStatus encode_prexe(const DeviceTraits& device, const Instruction& inst, Word128& out);
[[nodiscard]] DecodeStatus decode_prexe(const DeviceTraits& device, const Word128& word, Instruction& out);
[[nodiscard]] EncodeStatus encode_xe(const DeviceTraits& device, const Instruction& inst, Word128& out);
[[nodiscard]] DecodeStatus decode_xe(const DeviceTraits& device, const Word128& word, Instruction& out);

}  // namespace hardware::intel_eu::detail
