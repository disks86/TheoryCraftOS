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

// The checker of user GFX command streams of an R600/R700 (docs/Hardware/AMD/R600R700.md sections 10.2, 10.9 and 17, and the
// SafeRegisters companion). A user IB is untrusted: there is no per-process address space, so it names buffers through relocations
// and the kernel must see every packet before the CP does. The checker
//
//   - accepts only the packets of 10.2 that user space may send, with their counts and their per-family limits,
//   - looks up every register a SET_CONFIG_REG / SET_CONTEXT_REG writes in the generated bitmap (AmdR600SafeRegisters.inc): a safe
//     register passes, a register of companion section 1 goes to its own rule, any other is refused,
//   - resolves each relocation (a NOP with one payload word, the entry's index * 4) and adds the buffer's GPU address to the address
//     words, in the units of that word, after checking that the access lies inside the buffer,
//   - patches ARRAY_MODE / TILE_MODE from the buffer's tiling flags unless the submission keeps them, forces 8 x 8 HTILE blocks,
//   - tracks the bound colour, depth and stream-out buffers and checks their sizes against the rules of 9.4 and 9.5 before each draw,
//   - and rewrites the scan-line wait sequence for the CRTC the user names.
//
// State the stream has not written is unknown (the CP keeps the previous client's context registers, 11.1), and unknown state is
// taken at its most demanding: a colour target counts as enabled until CB_TARGET_MASK is written, stream-out as enabled until
// VGT_STRMOUT_EN is, and a draw that needs a surface whose registers the stream never set is refused (UnknownState).
//
// On any failure the IB may be partly patched and must not be run. The checker allocates nothing and touches no hardware; it is
// reentrant (all state lives on the caller's stack).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Surface.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r600 {

// Section 17: per-buffer tiling flags of the set-tiling ioctl.
inline constexpr uint32_t kCsTilingMacro = 0x1;   // 2D tiled
inline constexpr uint32_t kCsTilingMicro = 0x2;   // 1D tiled (neither: linear aligned)
// Section 10.9: flags chunk (id 3) word 0.
inline constexpr uint32_t kCsFlagKeepTiling = 0x1;

// One entry of the relocation table, resolved by the submission code: where the kernel placed the buffer, its size and its tiling
// flags. Index i is the entry the NOP payload i * 4 names.
struct AmdR600CsRelocation {
  uint64_t gpu = 0;
  uint64_t bytes = 0;
  uint32_t tiling = 0;
};

// A CRTC user space may name in a scan-line wait: its DRM object id, its display controller (0 = D1, 1 = D2) and whether it is on.
struct AmdR600CsCrtc {
  uint32_t object_id = 0;
  uint8_t controller = 0;
  bool enabled = false;
};

struct AmdR600CsOptions {
  bool keep_tiling = false;              // kCsFlagKeepTiling
  ArrayView<const AmdR600CsCrtc> crtcs;  // every CRTC of the device
};

enum class AmdR600CsStatus : uint8_t {
  Ok,
  Truncated,          // a packet runs past the end of the IB
  BadPacket,          // type 1, an opcode user streams may not send, or a payload a rule refuses
  BadCount,           // the payload count does not fit the opcode
  NotOnThisChip,      // START_3D_CMDBUF on R7xx, STRMOUT_BASE_UPDATE before RS780, SURFACE_BASE_UPDATE outside RV610..RS880
  ForbiddenRegister,  // a register neither safe nor checked, or a register form that may not name it
  BadRange,           // a SET_* range outside its space, or not a whole number of resources / samplers
  NoRelocation,       // the relocation NOP is missing, malformed or names an entry past the table
  OutOfBounds,        // an access past the end of its buffer, or an address past 40 bits after patching
  BadAlignment,       // an address not aligned as its packet requires, or a buffer not 256-byte aligned for a >> 8 word
  BadFormat,          // a colour, depth or texture format with no element size
  BadSurface,         // a bound or sampled surface that does not fit its buffer (9.4, 9.5)
  UnknownState,       // a draw that depends on state this stream never set
  BadVline,           // a scan-line wait that is not the exact sequence of 10.9, or an unknown CRTC
};
const char* cs_status_name(AmdR600CsStatus status);

struct AmdR600CsResult {
  AmdR600CsStatus status = AmdR600CsStatus::Ok;
  uint32_t word = 0;        // the index of the header of the packet that failed
  uint32_t reg = 0;         // the register concerned, when there is one
  uint32_t draws = 0;       // draw packets checked (all, when Ok)
  uint32_t relocations = 0; // relocation NOPs consumed (all, when Ok)
};

// Checks `ib` and patches it in place. `tiling` is the engine's (AmdR600Tiling::from the engine configuration).
[[nodiscard]] AmdR600CsResult check_cs_stream(const AmdR600Chip& chip, const AmdR600Tiling& tiling, ArrayView<uint32_t> ib,
                                              ArrayView<const AmdR600CsRelocation> relocations, const AmdR600CsOptions& options);

// The bitmap of the SafeRegisters companion: true for the 755 safe registers.
bool cs_register_safe(uint32_t offset);
// True for the registers of companion section 1 (each has its own rule).
bool cs_register_checked(uint32_t offset);
uint32_t cs_safe_register_count();
uint32_t cs_checked_register_count();

}  // namespace hardware::amd_r600
