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

// Scratch (private memory) set-up of docs/Hardware/AMD/GcnShaderIsa.md 6.5 and 11.4: the TMPRING_SIZE value (waves in the ring, the odd
// WAVESIZE granule count), the ring size from the shader-array topology, the scratch base registers of GFX11+, the FLAT_SCRATCH set-up
// kind per level with the values and the prologue code that sets it up.
//
// Before GFX11 the scratch base is not a register: it goes into the scratch buffer descriptor that the driver passes in the first user
// SGPRs (6.5); scratch_base_registers() then returns nothing and the caller builds the descriptor.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaAssembler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaProgram.hpp"

namespace hardware::amd_isa {

// The WAVESIZE granule in bytes: 1024 before GFX11, 256 from GFX11 on (6.5).
uint32_t scratch_wave_granule(const IsaTarget& target);

// Bytes of scratch one wave needs for `per_lane_bytes` per lane (64 or 32 lanes). Empty on overflow of 32 bits.
[[nodiscard]] Optional<uint32_t> scratch_bytes_per_wave(uint32_t per_lane_bytes, bool wave32);

// WAVESIZE for a per-wave size: the size in granules, rounded up, then ORed with 1 so the count is odd (6.5: spreads waves over the
// memory channels). 0 stays 0. Empty when the count does not fit the level's WAVESIZE field (13 bits to GFX10.3, 15 on GFX11/11.5, 18
// on GFX12 and GFX12.5 compute) or the level has no layout.
[[nodiscard]] Optional<uint32_t> tmpring_wavesize(const IsaTarget& target, uint32_t bytes_per_wave);

// The shader-array topology the scratch ring is sized from.
struct ScratchTopology {
  uint32_t cus_per_sa = 0;      // compute units per shader array
  uint32_t sas_per_se = 0;      // shader arrays per shader engine
  uint32_t ses = 0;             // shader engines
};
// WAVES for the ring: max(32 * CUs per SA * SAs per SE * SEs, 32), divided by the number of shader engines on GFX11+ (where WAVES
// counts per engine). Empty for a zero count or a result above the 12-bit field.
[[nodiscard]] Optional<uint32_t> scratch_ring_waves(const IsaTarget& target, const ScratchTopology& topology);

// The ring's total size in bytes for `waves` (as WAVES counts them) of `bytes_per_wave`, the way the driver allocates the buffer: the
// WAVESIZE granules times the granule, times the waves, times the engines on GFX11+. Empty on overflow.
[[nodiscard]] Optional<uint64_t> scratch_ring_bytes(const IsaTarget& target, uint32_t waves, uint32_t wavesize_field, uint32_t ses);

// SPI_TMPRING_SIZE (graphics, 0x286E8) or COMPUTE_TMPRING_SIZE (0xB860) for `waves` and `bytes_per_wave`.
[[nodiscard]] ProgramStatus build_tmpring_size(const IsaTarget& target, bool compute, uint32_t waves, uint32_t bytes_per_wave, RegWrite* out,
                                               ProgramError* error = nullptr);

// A TMPRING_SIZE value may only grow while waves use the ring (11.4): true when `next` keeps WAVESIZE and WAVES at least as large as
// `current`, so it can be written without draining the GPU. Empty when the level has no layout.
[[nodiscard]] Optional<bool> tmpring_can_update_in_place(const IsaTarget& target, bool compute, uint32_t current, uint32_t next);

// The scratch base registers of GFX11+ (6.5): graphics writes the two registers after SPI_TMPRING_SIZE (0x286EC, 0x286F0), compute
// COMPUTE_DISPATCH_SCRATCH_BASE_LO/HI (0xB840, 0xB844), with address >> 8 and address >> 40.
struct ScratchBaseRegisters {
  RegWrite lo, hi;
};
// NotOnLevel before GFX11 (the base goes into the scratch descriptor) and on levels without a layout; Misaligned for an address that is
// not 256-byte aligned; AddressTooHigh above 48 bits.
[[nodiscard]] ProgramStatus scratch_base_registers(const IsaTarget& target, bool compute, uint64_t address, ScratchBaseRegisters* out);

// Whether the stage receives the per-wave scratch offset in an SGPR: GFX6 to GFX10.3 (from GFX11 the hardware adds it itself).
constexpr bool has_scratch_offset_sgpr(const IsaTarget& target) { return below(target, GfxLevel::Gfx11); }

// ---------------------------------------------------------------- FLAT_SCRATCH (6.5)

enum class FlatScratchKind : uint8_t {
  None,          // GFX6: no flat instructions
  Offset,        // GFX7, GFX8: FLAT_SCRATCH_HI = offset from the aperture base >> 8, FLAT_SCRATCH_LO = per-lane size
  Absolute,      // GFX9 (with gfx908/gfx90a), GFX10, GFX10.3: FLAT_SCRATCH = base address of the wave's slice
  Architected,   // GFX11 and later, gfx942/gfx950: the hardware sets it at launch
};
FlatScratchKind flat_scratch_kind(const IsaTarget& target);
const char* flat_scratch_kind_name(FlatScratchKind kind);

// The first SGPR of the flat-scratch-init pair of the offset kind: n - 4 on GFX7, n - 6 on GFX8, for an allocation of n SGPRs. Empty for
// the other kinds and for an allocation too small to hold the pair.
[[nodiscard]] Optional<uint32_t> flat_scratch_init_sgpr(const IsaTarget& target, uint32_t allocated_sgprs);

// The values of the offset kind: hi = offset >> 8 (the offset must be a multiple of 256 and below 2^40), lo = the per-lane size.
struct FlatScratchValues {
  uint32_t lo = 0, hi = 0;
};
[[nodiscard]] Optional<FlatScratchValues> flat_scratch_offset_values(uint64_t offset_from_aperture, uint32_t per_lane_bytes);

// The SGPRs the prologue reads.
struct FlatScratchInitRegs {
  uint32_t base = 0;         // Absolute: the SGPR pair holding the 64-bit scratch base (s[base], s[base + 1])
  uint32_t wave_offset = 0;  // Absolute: the scratch offset SGPR. Offset: the SGPR holding the wave's byte offset from the aperture base
  uint32_t size = 0;         // Offset: the SGPR holding the per-lane size in bytes
  uint32_t temp = 0;         // GFX10/10.3: an SGPR pair the prologue may overwrite (the sum before s_setreg)
};
enum class FlatScratchInitStatus : uint8_t {
  Ok,
  NotNeeded,     // the kind is None or Architected: no prologue
  NotOnLevel,    // GFX7: FLAT_SCRATCH has no operand number in 5.1, so the unit cannot write it
  Encoding,      // the assembler refused an instruction (its status says why)
};
// Emits the prologue that sets FLAT_SCRATCH:
//   GFX8 (offset):     s_lshr_b32 flat_scratch_hi, s[wave_offset], 8 ; s_mov_b32 flat_scratch_lo, s[size]
//   GFX9 (absolute):   s_add_u32 flat_scratch_lo, s[base], s[wave_offset] ; s_addc_u32 flat_scratch_hi, s[base + 1], 0
//   GFX10/10.3:        s_add_u32 s[temp], s[base], s[wave_offset] ; s_addc_u32 s[temp + 1], s[base + 1], 0 ;
//                      s_setreg_b32 hwreg(20), s[temp] ; s_setreg_b32 hwreg(21), s[temp + 1]
// The high word is the carry-propagated high half of the base; its bits 31:16 (address bits 63:48) are whatever the base had, which
// the hardware ignores (6.5).
[[nodiscard]] FlatScratchInitStatus emit_flat_scratch_init(AmdIsaAssembler& assembler, const FlatScratchInitRegs& regs);

}  // namespace hardware::amd_isa
