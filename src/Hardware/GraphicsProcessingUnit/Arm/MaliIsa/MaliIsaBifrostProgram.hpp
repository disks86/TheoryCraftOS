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

// Bifrost (v6, v7) programs made of clauses (docs/Hardware/Arm/MaliShaderIsa.md sections 4, 8.2 to 8.9, 11.1 and 16):
//
//   - analyze_tuple(): one tuple's register block, its FMA and ADD instructions (decoded with the tables), their source selectors and what each
//     source reads, the message row of each half;
//   - decode_program() / layout_program(): the bytes in GPU memory as clauses, and clauses as bytes with the 128 bytes of prefetch padding (an empty
//     program stays empty);
//   - format_clause() / disassemble_program(): text (header, then each tuple's register block and both halves, then the constants with their modes);
//   - validate_program(): the scheduling rules of sections 8.3 to 8.5 and 8.7 over a straight-line clause sequence: one message per clause and its
//     header type, slot and staging range, last-tuple-only instructions, sources a port or FAU index does not supply, passthrough sources where the
//     instruction cannot take them or where there is no previous tuple, the CLPER and ATEST source rules, the G72+ temporary swizzle limits, the slot
//     6/7 waits before BLEND, ATEST and ST_TILE, the wait after BARRIER, serialised varying loads, the dependency scoreboard (reading or overwriting a
//     pending message's registers without waiting, overwriting staging registers a pending message reads without a staging barrier), the next
//     message type, the end flow on the last clause, and the v6 first clause;
//   - first_clause_waits(): the slot 6/7 waits the first clause needs, which the v7 renderer state carries (section 11.1);
//   - per-chip encoding selection (section 16): the instructions a chip has, the CLPER form it takes.
//
// The scoreboard model follows the clauses in address order; it does not follow branches (a program with branches is checked as if every clause
// ran after the one before it, which holds for the waits Mesa's scheduler places: it waits at every block end).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostClause.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaCodec.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaText.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_isa::bifrost {

// ---- one tuple

inline constexpr uint32_t kMaxHalfSources = 4;

struct HalfInfo {
  bool valid = false;               // the word decodes on the architecture
  DecodedWord decoded;
  const MessageRow* row = nullptr;  // null: a plain operation
  uint8_t source_count = 0;
  uint8_t selector[kMaxHalfSources] = {};   // the 3-bit selector of each source operand, in syntax order
  uint8_t operand[kMaxHalfSources] = {};    // the operand index of each source (for its modifiers)
  bool has_staging = false;                 // the syntax names the staging range (`sr`)
  uint8_t format_registers = 0;             // registers the vector size and register format give (0: the instruction has no vecsize)
};

struct TupleInfo {
  BlockError block_error = BlockError::None;
  RegisterBlock block;
  HalfInfo fma, add;
};

[[nodiscard]] TupleInfo analyze_tuple(const Codec& codec, uint8_t arch, const Tuple& tuple, bool first);

// The staging registers of a message half: fixed counts and the vecsize/format counts from the encoding; the sr_count rows (atomics, BLEND, TEXC and
// relatives) take the count from the compiler, so `sr_count` supplies it (0: unknown).
uint8_t staging_count(const HalfInfo& half, uint8_t sr_count);

// ---- programs in memory

inline constexpr uint32_t kPrefetchPadding = 128;   // zero bytes after the start of the last clause (section 4)

struct ProgramClause {
  uint32_t offset = 0;      // bytes from the start of the program
  uint32_t quadwords = 0;
  Clause clause;
};

enum class ProgramStatus : uint8_t {
  Ok,
  OutOfMemory,
  Misaligned,     // a size that is not a multiple of 16 bytes
  BadClause,      // a clause does not decode (ProgramDecode::clause says why)
  NonZeroPadding, // bytes after the zero quadword that ends the clauses are not zero
  NoPadding,      // layout_program: decode_program found fewer than 128 bytes of padding after the last clause start
  TooLarge,
};
const char* program_status_name(ProgramStatus status);

struct ProgramDecode {
  ProgramStatus status = ProgramStatus::Ok;
  ClauseError clause = ClauseError::None;
  uint32_t offset = 0;      // where the failing clause starts
};

// The clauses of `bytes`, until the end or the first all-zero quadword (the prefetch padding, which must be zero to the end).
[[nodiscard]] ProgramDecode decode_program(ArrayView<const uint8_t> bytes, List<ProgramClause>& out);

// Packs the clauses back to back and adds zeros so that at least 128 bytes follow the start of the last clause; an empty list gives an empty program.
[[nodiscard]] ProgramStatus layout_program(ArrayView<const Clause> clauses, List<uint8_t>& out, ClauseError* clause_error = nullptr);

// ---- text

// Writes one clause:
//   clause flow=3 slot=0 msg=none next=none wait=0x40 sr=r4 [staging_barrier] [ftz=1] ...
//     t0 r0 r1 r2 > fma:r5 add:r6.h1 fau=k0+0x4 : FMA.text ; ADD.text
//     k0 = 0x3F80000000000000 pc_hi
[[nodiscard]] bool format_clause(const Codec& codec, uint8_t arch, const Clause& clause, TextWriter& out);
[[nodiscard]] ProgramDecode disassemble_program(const Codec& codec, uint8_t arch, ArrayView<const uint8_t> bytes, allocators::IAllocator& allocator,
                                                TextWriter& out);

// ---- scheduling rules

enum class ScheduleError : uint8_t {
  None,
  RegisterBlock,      // the block does not decode (ScheduleCheck::block)
  NotDecodable,       // an FMA or ADD word does not decode on the architecture
  SelectorPort,       // a source names a port the block does not read, or a reserved FAU value, or a constant the clause does not hold
  PassthroughFirst,   // T0 or T1 in the first tuple: there is no previous tuple in the clause
  PassthroughSource,  // a passthrough where the instruction takes none (table-based, branch offsets, CLPER source 0)
  AtestCoverage,      // ATEST's coverage (source 0) not from a register
  TemporarySwizzle,   // G72 and later: a swizzle on a passthrough the hardware does not support (section 8.5)
  TwoMessages,        // more than one message instruction (DISCARD.f32 included) in one clause
  MessageType,        // the header's message type is not the message instruction's (0 without one), or is reserved
  UnknownMessage,     // a job-management instruction: its message type is unknown (section 19)
  LastTupleOnly,      // a branch, JUMP, BLEND, BARRIER or split-atomic FMA half outside the last tuple
  MessageSlot,        // ATEST and ZS_EMIT signal slot 0, BARRIER 7, other messages 0 to 5, clauses without a message 0
  StagingRange,       // the staging range runs past r63
  MissingWait,        // a register a pending message writes is read or written before its slot is waited for
  StagingBarrier,     // a register a pending message still reads is overwritten without a staging barrier or wait
  DepthStencilWait,   // BLEND or ATEST without the slot 6 wait
  ColourWait,         // BLEND or ST_TILE without the slot 7 wait
  BarrierWait,        // the clause after BARRIER does not wait on slot 7
  VaryingOrder,       // a varying load issued while another is pending
  FirstClauseWait,    // v6: the first clause needs a slot 6/7 wait the renderer state cannot carry (put a NOP clause first)
  NextMessageType,    // next_message_type is not the next clause's message type
  EndFlow,            // the last clause does not end the shader (flow 0)
};
const char* schedule_error_name(ScheduleError error);

struct ScheduleCheck {
  ScheduleError error = ScheduleError::None;
  BlockError block = BlockError::None;
  uint32_t clause = 0;
  uint32_t tuple = 0;
};

struct ValidateOptions {
  uint32_t quirks = 0;               // the chip's quirk:: flags (temporary swizzle limits)
  bool blend_shader = false;         // BLEND, ATEST and ST_TILE need no slot 6/7 wait (the calling shader waited)
  uint8_t first_clause_waits = 0;    // slots waited for before the first clause (v7: the renderer state bits)
  // Staging register counts of the sr_count instructions (index: clause), from the compiler. Empty, or 0 for a clause: unknown, and the staging range
  // of that clause's message is not checked.
  ArrayView<const uint8_t> sr_counts;
};

[[nodiscard]] ScheduleCheck validate_program(const Codec& codec, uint8_t arch, ArrayView<const Clause> clauses, const ValidateOptions& options);

// The slots (bit 6 and bit 7) the first clause waits for: slot 6 before BLEND or ATEST, slot 7 before BLEND or ST_TILE. 0 for an empty program.
uint8_t first_clause_waits(const Codec& codec, uint8_t arch, ArrayView<const Clause> clauses);
// The v7 renderer state properties bits for those waits: bit 30 slot 6, bit 31 slot 7. Empty on v6, which has no such fields (section 8.3).
[[nodiscard]] Optional<uint32_t> renderer_state_wait_bits(uint8_t arch, uint8_t waits);

// ---- per-chip encoding selection (section 16)

// Whether the chip has instruction `index` of the Bifrost tables: it exists on the chip's table architecture, and the chip's quirks allow it
// (NO_FP32_TRANSCENDENTALS: no fast FP32 forms on G71; LIMITED_CLPER: only the old CLPER form).
[[nodiscard]] bool instruction_allowed(const Codec& codec, const GpuId& gpu, uint16_t index);
// The CLPER.i32 encoding the chip takes: the old form (match 0x3F0C0) on LIMITED_CLPER chips, the full form from v7.2. Empty when the chip has none
// in the tables (Mali-G71: the companion file starts the old form at 6.2).
[[nodiscard]] Optional<uint16_t> clper_instruction(const Codec& codec, const GpuId& gpu);

}  // namespace hardware::mali_isa::bifrost
