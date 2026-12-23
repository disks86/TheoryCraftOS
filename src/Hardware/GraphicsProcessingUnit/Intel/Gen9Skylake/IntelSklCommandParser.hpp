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

// The blitter command parser of a Gen9 GT (docs/Hardware/Intel/Gen9Skylake.md 10.7), through the memory-and-submission unit's
// IntelMemCommandParser (its Gen9 blitter tables: the command list and the register list of 10.7).
//
//   needs_parser()        which engines of the family need a batch scanned before an unprivileged submission: the blitter only.
//   parse_blitter_batch() copies the batch into the kernel-owned shadow and checks the copy: the commands of 10.7's list, the 2D blit
//                         commands, register commands only on the blitter's whitelist, MI_BATCH_BUFFER_START only to a target inside
//                         the same batch (rewritten to the shadow). Gen9Skylake.md lists MI_UPDATE_GTT as rejected; the shared tables
//                         let it through (the hardware drops it in an unprivileged batch), so this unit refuses it itself before the
//                         shared parse (status file, Open gaps).
//
// Pure functions of their inputs: no state, no allocation; any number of threads may parse at once.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandParser.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_skl {

namespace cmdparse {
inline constexpr uint32_t kMiUpdateGtt = 0x11800000u;        // MI opcode 0x23
inline constexpr uint32_t kMiOpcodeMask = 0xFF800000u;       // client and MI opcode
}  // namespace cmdparse

// 10.7: only the blitter engine has the checking weakness; batches on the other engines run without a software scan.
bool needs_parser(Engine engine);

// Parses a blitter batch for `identity`'s GT. `batch` holds the user's dwords, `batch_address` is where its commands see it, the
// shadow (at least batch.size() dwords) receives the checked copy that the engine runs at `shadow_address`. The verdict is the shared
// parser's (Unprivileged: run the shadow non-secure; Invalid: EINVAL; Denied: EACCES), with MI_UPDATE_GTT anywhere before the end of
// the batch Denied as 10.7 says. Invalid for a device the family table does not describe.
[[nodiscard]] intel_mem::ParseResult parse_blitter_batch(const IntelSklIdentity& identity, ArrayView<const uint32_t> batch,
                                                         uint64_t batch_address, ArrayView<uint32_t> shadow, uint64_t shadow_address);

}  // namespace hardware::intel_skl
