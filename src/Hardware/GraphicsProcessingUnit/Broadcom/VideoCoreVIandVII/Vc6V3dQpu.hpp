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

// The QPU instruction set of V3D 4.2 and 7.1 (docs/Hardware/Broadcom/VideoCoreVIandVII.Qpu.md): an instruction model, the encoder and the
// decoder of the 64-bit words (ALU and branch, the condition/flag field, the signal combinations, small immediates, the unpack and pack
// modifiers folded into the opcodes and selectors), and the validator of the companion's restrictions 1-12. The opcode, signal and
// small-immediate tables are generated (Vc6V3dQpuTables.hpp, generate_qpu.py).
//
// The encoder refuses what one instruction cannot express (a flag combination outside the cond table, a modifier the op has no field for,
// faddnf/fmax of an operand with itself, a reserved signal combination or magic address) and checks each word by decoding it again, so a word
// it returns always decodes to the instruction it was given. Where the document leaves an encoding open, the op is refused rather than guessed:
// umul24_rtop0 shares opcode 3 with umul24 and nothing tells them apart (it decodes as umul24); vfsub and vfcmp carry their modifier bits as
// the raw opcode offset (`raw`), since their meaning is not described.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dQpuTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vc6_v3d::qpu {

enum class Version : uint8_t { V42, V71 };

// Magic write addresses (Destination addresses table).
inline constexpr uint8_t kWaddrR0 = 0, kWaddrR4 = 4, kWaddrR5 = 5, kWaddrQuad = 5, kWaddrNop = 6, kWaddrTlb = 7, kWaddrTlbu = 8, kWaddrUnifa = 9,
                         kWaddrTmud = 11, kWaddrTmua = 12, kWaddrTmuau = 13, kWaddrVpm = 14, kWaddrVpmu = 15, kWaddrSync = 16, kWaddrSyncu = 17,
                         kWaddrSyncb = 18, kWaddrRecip = 19, kWaddrRsqrt = 20, kWaddrExp = 21, kWaddrLog = 22, kWaddrSin = 23, kWaddrRsqrt2 = 24,
                         kWaddrTmuc = 32, kWaddrTmus = 33, kWaddrTmut = 34, kWaddrTmur = 35, kWaddrTmui = 36, kWaddrTmub = 37, kWaddrTmudref = 38,
                         kWaddrTmuoff = 39, kWaddrTmuscm = 40, kWaddrTmusf = 41, kWaddrTmuslod = 42, kWaddrTmuhs = 43, kWaddrTmuhscm = 44,
                         kWaddrTmuhsf = 45, kWaddrTmuhslod = 46, kWaddrR5rep = 55;

// True when the version's validator reserves the magic address (writing it is not allowed).
[[nodiscard]] bool magic_reserved(Version version, uint8_t waddr);
[[nodiscard]] inline bool magic_is_tmu(uint8_t waddr) { return (waddr >= kWaddrTmud && waddr <= kWaddrTmuau) || (waddr >= kWaddrTmuc && waddr <= kWaddrTmuhslod); }
[[nodiscard]] inline bool magic_is_sfu(uint8_t waddr) { return waddr >= kWaddrRecip && waddr <= kWaddrRsqrt2; }
[[nodiscard]] inline bool magic_is_tlb(uint8_t waddr) { return waddr == kWaddrTlb || waddr == kWaddrTlbu; }
[[nodiscard]] inline bool magic_is_vpm(uint8_t waddr) { return waddr == kWaddrVpm || waddr == kWaddrVpmu; }
[[nodiscard]] inline bool magic_is_sync(uint8_t waddr) { return waddr >= kWaddrSync && waddr <= kWaddrSyncb; }
// The magic writes that consume a uniform: vpmu, tlbu, tmuau, syncu.
[[nodiscard]] inline bool magic_consumes_uniform(uint8_t waddr) {
  return waddr == kWaddrVpmu || waddr == kWaddrTlbu || waddr == kWaddrTmuau || waddr == kWaddrSyncu;
}

enum class Cond : uint8_t { None, Ifa, Ifb, Ifna, Ifnb };
enum class PushFlag : uint8_t { None, Z, N, C };
enum class UpdateFlag : uint8_t { None, Andz, Andnz, Nornz, Norz, Andn, Andnn, Nornn, Norn, Andc, Andnc, Nornc, Norc };

// 4.2 operand mux: r0-r5, or the register (or small immediate) of raddr_a / raddr_b.
enum class Mux : uint8_t { R0, R1, R2, R3, R4, R5, A, B };

// Input unpack modes of every class (float32, int32, float16x2); each op takes the class its field has.
enum class Unpack : uint8_t { None, Abs, L, H, Sat, Nsat, Max0, Ul16, Uh16, Il16, Ih16, Replicate32, ReplicateL, ReplicateH, Swap };
enum class Pack : uint8_t { None, L, H };

struct AddAlu {
  AddOp op = AddOp::Nop;
  uint8_t waddr = kWaddrNop;
  bool magic = true;            // for ldvpm*_in/_out the ma bit selects the variant instead (the destination is a register): leave it false
  Mux a = Mux::R0, b = Mux::R0;  // 4.2
  Unpack a_unpack = Unpack::None, b_unpack = Unpack::None;
  Pack pack = Pack::None;
  uint8_t raw = 0;              // vfsub, vfcmp: the opcode offset within the op's range (modifiers not described)
};

struct MulAlu {
  MulOp op = MulOp::Nop;
  uint8_t waddr = kWaddrNop;
  bool magic = true;
  Mux a = Mux::R0, b = Mux::R0;
  Unpack a_unpack = Unpack::None, b_unpack = Unpack::None;
  Pack pack = Pack::None;
};

enum class BranchCond : uint8_t { Always = 0, A0 = 2, Na0 = 3, Alla = 4, Anyna = 5, Anya = 6, Allna = 7 };
enum class MsfIgn : uint8_t { None, P, Q };
enum class BranchDest : uint8_t { Absolute, Relative, LinkRegister, Register };

struct Instruction {
  bool branch = false;
  // ALU
  uint32_t sig = 0;             // Signal bits (kSig*)
  uint8_t sig_addr = 0;         // the destination of ldunifrf, ldunifarf, ldvary, ldtmu, ldtlb, ldtlbu
  bool sig_magic = false;
  Cond ac = Cond::None, mc = Cond::None;
  PushFlag apf = PushFlag::None, mpf = PushFlag::None;
  UpdateFlag auf = UpdateFlag::None, muf = UpdateFlag::None;
  // Read addresses: [0] raddr_a, [1] raddr_b on both versions; [2] raddr_c, [3] raddr_d on 7.1. 7.1 operands: add A/B = [0]/[1], mul A/B = [2]/[3].
  // With a small-immediate signal the matching address is an index into kSmallImmediates.
  uint8_t raddr[4] = {};
  AddAlu add;
  MulAlu mul;
  // branch
  BranchCond bcond = BranchCond::Always;
  MsfIgn msfign = MsfIgn::None;
  BranchDest bdi = BranchDest::Relative, bdu = BranchDest::Relative;
  bool ub = false;
  uint8_t branch_raddr = 0;
  uint32_t offset = 0;          // byte offset or address (bits 2:0 zero)
};

// True when the signals write the address in the cond field.
[[nodiscard]] inline bool sig_writes_address(uint32_t sig) {
  return (sig & (kSigLdunifrf | kSigLdunifarf | kSigLdvary | kSigLdtmu | kSigLdtlb | kSigLdtlbu)) != 0;
}

enum class EncodeError : uint8_t {
  None,
  BadSignal,     // a combination the version's signal table does not have
  BadFlags,      // conditions and flag updates outside the cond table, or flags with a signal that writes an address
  BadOp,         // an op the version does not have, or one whose encoding the document does not give (umul24_rtop0)
  BadModifier,   // an unpack or pack the op has no field for, or faddnf/fmax with the same operand twice
  BadAddress,    // a reserved magic address, a read address above 63, a 4.2 operand that names a missing field
  BadImmediate,  // a small-immediate index above 47, or (7.1) more than one, or on an operand whose ALU has no op
  BadBranch,     // an invalid branch condition or msfign, an offset with bits 2:0 set
  NotRoundTrip,  // the word does not decode back to the instruction (an ambiguous selector)
};
[[nodiscard]] const char* encode_error_name(EncodeError error);

[[nodiscard]] EncodeError encode(Version version, const Instruction& instruction, uint64_t* word);
// False for a word that is not a valid instruction of the version (reserved signal, opcode or selector, invalid cond or branch fields).
[[nodiscard]] bool decode(Version version, uint64_t word, Instruction* instruction);
// The same instruction in the sense of the encoding (operands that an op does not read, and the order of commutative fadd/fmin operands, ignored).
[[nodiscard]] bool equivalent(Version version, const Instruction& a, const Instruction& b);

// The cond field (bits 52:46) of a set of conditions and flag updates; false when they cannot share one instruction.
[[nodiscard]] bool pack_cond(Cond ac, Cond mc, PushFlag apf, PushFlag mpf, UpdateFlag auf, UpdateFlag muf, uint8_t* field);
[[nodiscard]] bool unpack_cond(uint8_t field, Cond* ac, Cond* mc, PushFlag* apf, PushFlag* mpf, UpdateFlag* auf, UpdateFlag* muf);

// The small-immediate index of a 32-bit value; false when the table does not have it.
[[nodiscard]] bool small_immediate_index(uint32_t value, uint8_t* index);

// Restrictions 1-12 of the companion over a whole program.
enum class ProgramStage : uint8_t { Vertex, Coordinate, Fragment, Compute, Geometry };
struct ValidateOptions {
  ProgramStage stage = ProgramStage::Fragment;
  bool fragment_writes_z = false;   // the first TLB write of the fragment shader is its depth write (restriction 7)
};
enum class ValidateError : uint8_t {
  None,
  Undecodable,       // a word that is not an instruction
  BranchDelay,       // 1
  ThrswDelay,        // 2
  ThreadEndWrite,    // 3
  SfuHazard,         // 4
  LdvaryLdunif,      // 5
  TooManyUnits,      // 6
  MsfAfterZ,         // 7
  SmallImmediate,    // 8
  RtopClobbered,     // 9
  TmuwtLast,         // 10 (GFXH-1625)
  NoVpmwt,           // 11 (GFXH-1684)
  NoThreadEnd,       // 12
  ReservedMagic,     // a write to a reserved magic address
};
struct ValidateResult {
  ValidateError error = ValidateError::None;
  uint32_t index = 0;    // the instruction the error is at
};
[[nodiscard]] const char* validate_error_name(ValidateError error);
[[nodiscard]] ValidateResult validate(Version version, ArrayView<const uint64_t> program, const ValidateOptions& options);

}  // namespace hardware::vc6_v3d::qpu
