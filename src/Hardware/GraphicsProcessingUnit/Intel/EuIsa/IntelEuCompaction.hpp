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

// Instruction compaction (docs/Hardware/Intel/ExecutionUnitIsa.md 11.13, the Compaction companion and the compacted-word layouts of the
// Encoding companion; checklist items I1 to I4).
//
// A compacted instruction is 64 bits with bit 29 set: the opcode, the register numbers, the debug bit, the SWSB field (Gen12 and later) and,
// before Gen12, the condition modifier and accumulator-write bit are stored directly; the rest of the native word is replaced by indices into
// the generation's tables, each standing for a concatenation of native bit ranges (the generated IntelEuCompactionTables.hpp). An immediate is
// stored in the source 1 index and register fields when it fits.
//
//   - expand(): the decoder's side, a compacted word to its native 128 bits.
//   - compact(): the native word to a compacted one, or a refusal. Every compaction is checked by expanding the result again: an instruction
//     compacts only when the expansion gives back exactly its native bits (18.11), so a native bit with no compact home (bits 95, 47, 11
//     before Gen12, a register above what a 7-bit field holds, an immediate that does not fit) refuses it instead of being lost.
//   - compact_instruction(): the logical instruction, canonicalised first (step 2 of 11.13) so that more instructions match.
//   - compact_program(): a whole kernel: compaction decided per instruction, branch offsets recomputed from the compacted positions (a branch
//     that no longer compacts, or whose target can no longer be reached in the generation's units, stays or makes its target native, until
//     nothing changes), G45's NENOP alignment and the final NOP padding to 16 bytes.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuBits.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstruction.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_eu {

inline constexpr uint32_t kCompactedBytes = 8, kNativeBytes = 16;

// G45 and later (original Gen4 has no compaction).
inline bool compaction_supported(Generation g) { return generation_info(g).compaction; }

enum class CompactStatus : uint8_t {
  Ok,
  NotSupported,      // the generation has no compaction
  AlreadyCompacted,  // the native word has bit 29 set
  Refused,           // a kind the document never compacts: SENDG/SENDGC, a SEND with EOT, NOP, a 64-bit immediate, a three-source
                     // instruction before Gen8 or with an immediate, Gen8 mixed-precision three sources, G45/Gen5 writes to ip
  NoTableEntry,      // a key has no entry in its table
  ImmediateTooWide,  // the immediate does not fit the compact form of its type
  NotExact,          // the expansion of the result differs from the native word (a bit with no compact position is set)
  UnknownOpcode,
};
const char* compact_status_name(CompactStatus status);

enum class ExpandStatus : uint8_t {
  Ok,
  NotSupported,
  NotCompacted,      // bit 29 clear
  UnknownOpcode,     // an opcode the generation does not have, or a three-source opcode where three sources do not compact
  BadIndex,          // an index past its table
  BadImmediate,      // an immediate type that never compacts
};
const char* expand_status_name(ExpandStatus status);

// The native word a compacted one stands for.
[[nodiscard]] ExpandStatus expand(const DeviceTraits& device, uint64_t compacted, Word128& native);
// The compacted form of a native word; on success `compacted` expands back to `native` exactly.
[[nodiscard]] CompactStatus compact(const DeviceTraits& device, const Word128& native, uint64_t& compacted);

// The immediates (step 5 of 11.13). Before Gen12: 13 bits sign-extended from bit 12, the high 5 bits in the source 1 index field and the
// low 8 in the source 1 register field. Gen12 and later: 12 bits whose meaning depends on the type (the top 12 bits of an F, the top 12 of an
// HF, the low 12 of a UD, UV, V or VF, the low 12 of a UW whose halves agree, D and W sign-extended from bit 11), the low 4 bits in the
// source 1 index field and the high 8 in the source 1 register field. `bits` is the 32-bit immediate as the native word holds it (16-bit
// types replicated). Empty when it does not fit or for a type that never compacts (Q, UQ, DF, B, UB).
[[nodiscard]] Optional<uint32_t> compact_immediate(Generation g, Type type, uint32_t bits);
[[nodiscard]] Optional<uint32_t> expand_immediate(Generation g, Type type, uint32_t compact_bits);

// Step 2 of 11.13 on the logical instruction: on Gen12.5 and later a source region <N;N,1> becomes <1;1,0> (source 0, and source 1 before
// Xe3P); before Gen12 a MOV of the float immediate 0.0 to an F destination of stride 1 takes the VF immediate of the same bits, and a MOV of a
// D immediate to a D destination without condition modifier or saturation becomes UD to UD. Instructions it does not apply to come back
// unchanged.
Instruction canonicalize_for_compaction(Generation g, const Instruction& inst);
// The compacted word of a logical instruction: canonicalised, encoded, then compacted; on Gen12 and later with an immediate source 0 the
// unused source 1 type field is also cleared when the decoder reads the word the same way. A one-source instruction that does not compact
// exactly may still compact with its unused source 1 fields (type and file, and its operand and region when source 0 is not an immediate)
// taken from a table entry, when the expansion decodes to the same instruction; the tables were built from encodings that fill those fields.
// The plain encoding is tried when the canonical one does not compact.
[[nodiscard]] CompactStatus compact_instruction(const DeviceTraits& device, const Instruction& inst, uint64_t& compacted);

// --- Whole kernels (step 6 and 7 of 11.13, section 10) ----------------------------------------------------------------------------------

enum class CompactProgramStatus : uint8_t {
  Ok,
  EncodeFailed,      // an instruction does not encode natively (the failing index is in `failed_index`)
  BadBranchTarget,   // a branch offset that does not point at an instruction of the program (or its end)
  OffsetTooFar,      // a branch that no longer reaches its target even with everything native
  BadOptions,        // keep_native with a size other than the program's
  OutOfMemory,
};
const char* compact_program_status_name(CompactProgramStatus status);

struct CompactProgramOptions {
  bool compact = true;               // false: the native program with the same padding rules (the "compaction off" variant of 18.12)
  // 1 for an instruction that must stay native whatever it compacts to (a relocatable constant, section 10); empty, or one element per
  // instruction.
  ArrayView<const uint8_t> keep_native;
  // No native instruction straddles a 64-byte line: when one would start 8 bytes before a line boundary, the nearest earlier compacted
  // instruction is made native instead (what Intel's compiler asks of IGA on Xe2, Xe3 and Xe3P, section 10; a preference, not a
  // requirement: Mesa-built kernels do without). The kernel must then start on a 64-byte boundary, as every kernel does.
  bool native_within_line = false;
};

struct CompactedProgram {
  explicit CompactedProgram(allocators::IAllocator& allocator)
      : allocator(allocator), qwords(allocator), offsets(allocator), compacted(allocator) {}
  allocators::IAllocator& allocator;   // also for the pass's own working lists
  List<uint64_t> qwords;             // the kernel, 8 bytes per element (a native instruction is two elements, low half first)
  List<uint32_t> offsets;            // byte offset of each input instruction
  List<uint8_t> compacted;           // 1 where the input instruction was compacted
  uint32_t padding_instructions = 0; // NENOPs (G45) and the final NOP added
  uint32_t failed_index = 0;
  uint32_t bytes() const { return static_cast<uint32_t>(qwords.count() * kCompactedBytes); }
};

// Lays out `program` (logical instructions whose branch offsets are byte distances in the uncompacted program, as link_control_flow writes
// them). JMPI, CALL, CALLA, RET, BRD and BRC stay native (their offsets or return addresses count from the next native instruction); so does
// every instruction of a program that writes ip with an ordinary instruction (Gen4/5 single program flow arithmetic), whose distances this
// pass cannot see. The result is a multiple of 16 bytes.
[[nodiscard]] CompactProgramStatus compact_program(const DeviceTraits& device, ArrayView<const Instruction> program, CompactedProgram& out,
                                                   const CompactProgramOptions& options = {});

}  // namespace hardware::intel_eu
