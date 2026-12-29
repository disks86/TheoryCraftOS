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

// The relocation-path command checker of docs/Hardware/AMD/EvergreenNorthernIslands.CommandChecker.md: what the kernel does with a
// user command stream submitted without per-process virtual memory (every Evergreen, Fusion and BTC chip, and Cayman/Aruba with old
// user space). The VM-mode whitelist is AmdEvergreenVmCheck (10.7).
//
// GFX IBs (sections 1-4, 6): the IB is walked packet by packet. Every address field is followed by a type-3 NOP that names a
// relocation; the checker adds that buffer's GPU offset to the field (in the field's units) and checks the access against the
// buffer's size. Register writes are checked against the chip's safe list (generated, AmdEvergreenSafeRegisters.hpp); the others are
// recorded, patched or refused by the per-register handler. A tracker of the colour, depth, stencil, HTILE and stream-out state is
// validated against the bound buffers before every draw and dispatch. Type-0 packets are accepted only as the vertical-line wait,
// which is rewritten for the CRTC its NOP names.
//
// DMA IBs (section 5): each WRITE, COPY and CONSTANT_FILL takes the next relocations of the list in order (the source before the
// destination, R600R700.md 10.8), and every access is checked against its buffer.
//
// The IB is patched in place (relocated addresses, forced HTILE bits, tiling fields from the buffers' tiling flags, a clamped buffer
// size, a rewritten slice size, the CRTC registers of a vertical-line wait). On a refusal the IB may be partly patched; the caller
// throws the submission away (-EINVAL / -ENOENT to user space). Every word is read through bounds-checked accessors; nothing outside
// the IB, the relocation chunk or the buffer list is touched.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCsSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCs.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen {

// A relocated buffer as the submission layer validated and placed it (one per relocation entry, in the RELOCS chunk's order).
struct CsBuffer {
  uint64_t gpu_offset = 0;     // where the buffer lies in the GPU's address space
  uint64_t size = 0;           // bytes
  uint32_t tiling_flags = 0;   // the buffer's GEM tiling flags (RadeonKmsCore Uapi: MACRO 0x1, MICRO 0x2, EG fields from bit 8)
};

// The CRTCs a vertical-line wait may name (the DRM mode object id in the wait's NOP).
class IAmdEvergreenCsCrtcs {
 public:
  // False: no CRTC has that object id. `crtc`: the hardware CRTC (0..5); `enabled`: whether it scans out.
  [[nodiscard]] virtual bool find_crtc(uint32_t object_id, uint32_t* crtc, bool* enabled) const = 0;

 protected:
  IAmdEvergreenCsCrtcs() = default;
  ~IAmdEvergreenCsCrtcs() = default;
};

enum class CsCheckReason : uint8_t {
  None,
  Truncated,        // a packet runs past the end of the IB or is too short for its rule
  Packet,           // a type-1 packet, or a type-0 packet that is not a vertical-line wait
  Opcode,           // a type-3 opcode outside section 4
  Count,            // a packet whose count field breaks its rule
  Relocation,       // a relocation is missing or names no buffer
  Bounds,           // an access past the end of its buffer
  Alignment,        // a base not aligned as its surface needs
  RegisterRange,    // a SET_* packet outside its register range
  Register,         // a register that is neither safe nor handled (or of the other chip generation)
  Field,            // a packet field outside its allowed values (predication operation, SET_BASE index, CP_DMA selects, ...)
  ColourBuffer,     // a colour target that fails the surface check
  Depth,            // the depth surface fails the surface check
  Stencil,          // the stencil surface fails the surface check
  Htile,            // HTILE enabled without a buffer, or too small
  StreamOut,        // an enabled stream-out buffer without a relocation, or too small
  Texture,          // a texture resource that fails the texture check
  Resource,         // a SET_RESOURCE of a type other than texture or buffer
  Indirect,         // DRAW_INDIRECT without SET_BASE, or past its buffer
  Vline,            // a vertical-line wait that breaks its form
  Crtc,             // a vertical-line wait naming no CRTC (NotFound)
  DmaPacket,        // a DMA command or sub-command outside section 5 (or a Cayman-only form before Cayman)
  Geometry,         // the tile_config handed in has a code outside the table
};
const char* cs_check_reason_name(CsCheckReason reason);

struct CsCheckResult {
  amd_radeon::CsError error = amd_radeon::CsError::Ok;
  CsCheckReason reason = CsCheckReason::None;
  uint32_t word = 0;     // index of the header of the refused packet (or of the refused word)
  uint32_t reg = 0;      // Register, RegisterRange: the register
  CsSurfaceError surface = CsSurfaceError::None;   // the surface rule that failed, where one did
  bool ok() const { return error == amd_radeon::CsError::Ok; }
};

struct CsCheckInput {
  const AmdEvergreenChip* chip = nullptr;
  uint32_t tile_config = 0;                       // 9.5, as gpu_init computed it
  ArrayView<uint32_t> ib;                         // patched in place
  ArrayView<const uint32_t> relocs;               // the RELOCS chunk (4 words an entry)
  ArrayView<const CsBuffer> buffers;              // one per relocation entry
  bool keep_tiling = false;                       // RADEON_CS_KEEP_TILING_FLAGS
  const IAmdEvergreenCsCrtcs* crtcs = nullptr;    // null: a vertical-line wait is refused (no display)
};

namespace cs_check {
inline constexpr uint32_t kConfigStart = 0x8000, kConfigEnd = 0xAC00;
inline constexpr uint32_t kContextStart = 0x28000, kContextEnd = 0x29000;
inline constexpr uint32_t kResourceStart = 0x30000, kResourceEnd = 0x38000;
inline constexpr uint32_t kLoopConstStart = 0x3A200, kLoopConstEnd = 0x3A500;
inline constexpr uint32_t kBoolConstStart = 0x3A500, kBoolConstEnd = 0x3A518;
inline constexpr uint32_t kSamplerStart = 0x3C000, kSamplerEnd = 0x3C600;
inline constexpr uint32_t kCtlConstStart = 0x3CFF0, kCtlConstEnd = 0x3FF0C;
inline constexpr uint32_t kVlineStartEnd = 0x6B08, kVlineStatus = 0x6BB8, kVlineStat = 1u << 12;
inline constexpr uint32_t kPacket2 = 0x80000000u;    // a type-2 filler
inline constexpr uint32_t kColourTargets = 12, kStreamOutBuffers = 4;
}  // namespace cs_check

// Section 6: a register user space may write (or name in COPY_DW / COND_WRITE) without inspection, for the chip's register set.
bool cs_register_safe(const AmdEvergreenChip& chip, uint32_t reg);
// The safe list of the chip's register set, ascending (for the tests).
ArrayView<const uint32_t> cs_safe_registers(const AmdEvergreenChip& chip);

// Sections 1-4: a GFX IB.
[[nodiscard]] CsCheckResult cs_check_gfx_ib(const CsCheckInput& input);
// Section 5: a DMA IB.
[[nodiscard]] CsCheckResult cs_check_dma_ib(const CsCheckInput& input);

}  // namespace hardware::amd_evergreen
