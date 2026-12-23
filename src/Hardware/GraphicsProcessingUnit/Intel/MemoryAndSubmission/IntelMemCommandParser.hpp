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

// The i915 command parser (docs/Hardware/Intel/MemoryAndSubmission.md 17.1 and the CommandParser companion): the validator that runs on
// a user batch before the hardware sees it, on gen 7 (Ivy Bridge, Valleyview, Haswell: every engine) and on the gen 9 blitter.
//
// The batch is copied into a kernel-owned shadow first and only the copy is parsed, so the user cannot change a command after it was
// checked. Each command is looked up in the engine's tables (IntelMemCommandParserTables.hpp, generated from the companion); a command
// in none of them is accepted with its client's default length mask, and a command of a client the engine does not know fails.
//
// What a disallowed command does differs per generation:
// - Gen 7: the shadow runs privileged from the GGTT. A disallowed command does not fail the call: the shadow's first dword becomes
//   MI_BATCH_BUFFER_END (the privileged pass does nothing) and the trampoline after the shadow becomes a non-secure
//   MI_BATCH_BUFFER_START of the user's own batch, which then runs unprivileged. Any MI_BATCH_BUFFER_START inside the batch counts as
//   disallowed. Otherwise the trampoline holds MI_BATCH_BUFFER_END.
// - Gen 9 blitter: the shadow runs unprivileged; a disallowed command fails with EACCES. MI_BATCH_BUFFER_START must be 3 dwords (PPGTT)
//   and may only jump inside the batch, to itself or to a command boundary the parser has already passed; it ends the parse.
//
// The parser is a pure function of its inputs (no allocation, no state): any number of threads may parse at once.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandParserTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {

// The engines that run the parser (the companion's "Which tables each engine uses").
enum class ParserEngine : uint8_t {
  None,                  // no parser: batches run unparsed
  IvyBridgeRender,       // Ivy Bridge and Valleyview render
  HaswellRender,
  Gen7Video,             // video decode on Ivy Bridge, Valleyview, Haswell
  HaswellVideoEnhance,
  IvyBridgeBlitter,      // Ivy Bridge and Valleyview blitter
  HaswellBlitter,
  Gen9Blitter,           // Skylake, Broxton, Kaby Lake, Geminilake, Coffee Lake, Comet Lake
};

// The parser of an engine, or None.
ParserEngine parser_engine(const IntelMemDevice& device, EngineClass engine_class);
// I915_PARAM_CMD_PARSER_VERSION: 10 when some engine of the device runs the parser, 0 otherwise (17.1).
int32_t command_parser_version(const IntelMemDevice& device);
// Whether a batch of `batch_len` bytes (the execbuffer field; 0 = to the end of the object) is parsed: gen 7 parses only when
// batch_len is non-zero (a batch submitted with 0 runs unparsed and unprivileged), the gen 9 blitter parses every batch.
bool parser_runs(ParserEngine engine, uint32_t batch_len);

// The verdict on one batch.
enum class ParseVerdict : uint8_t {
  Privileged,     // gen 7: every command allowed; the shadow runs privileged and the trampoline holds MI_BATCH_BUFFER_END
  Unprivileged,   // gen 7: a command is not allowed; shadow[0] = MI_BATCH_BUFFER_END, the trampoline starts the user batch non-secure.
                  // Gen 9 blitter: every command allowed; the shadow runs unprivileged (its normal case)
  Invalid,        // EINVAL: unknown client, a length running past the batch, no MI_BATCH_BUFFER_END, a bad jump, a bad argument
  Denied,         // EACCES (gen 9 blitter): a command is not allowed
};

struct ParseResult {
  ParseVerdict verdict = ParseVerdict::Invalid;
  uint32_t offset = 0;              // dword index of the command that decided the verdict (or where the parse ended)
  const char* command = nullptr;    // the table row of that command, when it matched one
  // The Linux error code the execbuffer call returns: 0, EINVAL (22) or EACCES (13).
  int32_t error() const { return verdict == ParseVerdict::Invalid ? 22 : verdict == ParseVerdict::Denied ? 13 : 0; }
};

// The trampoline: two dwords right after the shadow's copy of the batch (gen 7).
inline constexpr uint32_t kParserTrampolineDwords = 2;

// Parses `batch` (the dwords from batch_start_offset on, batch_len long) for `engine`.
//   shadow          receives the copy that is parsed and executed. Its size must be batch.size() + kParserTrampolineDwords on gen 7
//                   and at least batch.size() on the gen 9 blitter; else Invalid and nothing is written.
//   batch_address   the GPU address of batch[0] as the batch's own commands see it: the gen 7 trampoline starts it, and gen 9 jumps
//                   are measured from it.
// The device gives the form of the trampoline's MI_BATCH_BUFFER_START (Haswell's non-secure bit differs).
[[nodiscard]] ParseResult parse_batch(const IntelMemDevice& device, ParserEngine engine, ArrayView<const uint32_t> batch,
                                      uint64_t batch_address, ArrayView<uint32_t> shadow);
// The same for a shadow the GPU runs at `shadow_address`: a gen 9 jump that passes the checks is rewritten in the shadow to the same
// offset from `shadow_address`, so that execution never leaves the checked copy for the user's batch (which the user can still
// change). The form above is this one with the shadow at the batch's own address.
[[nodiscard]] ParseResult parse_batch(const IntelMemDevice& device, ParserEngine engine, ArrayView<const uint32_t> batch,
                                      uint64_t batch_address, ArrayView<uint32_t> shadow, uint64_t shadow_address);

// One step of the parser, for tests and for tools that show why a batch was refused: the row a header matches on `engine` (null
// when none) and the command's length in dwords (0 when the client is unknown to the engine).
struct ParsedCommand {
  const cmdparser::Command* row = nullptr;
  uint32_t length = 0;
};
ParsedCommand parser_lookup(ParserEngine engine, uint32_t header);

}  // namespace hardware::intel_mem
