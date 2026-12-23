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

// What the 3D state encoders of docs/Hardware/Intel/Gen4Gen5.md section 11 share: the description of an EU kernel as the unit states
// point at it (start pointer, GRF count, scratch), float bit patterns and the fixed-point conversions of the state fields, and the
// emission of a fixed-size packed command into a command writer.
//
// The unit is built for x86_64 only (Driver.unit), where the kernel keeps floating-point registers, so state descriptions carry
// `float`. Conversions never call libm.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Pack.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

namespace hardware::intel_gen4 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

inline uint32_t float_bits(float f) { return __builtin_bit_cast(uint32_t, f); }
inline float bits_float(uint32_t u) { return __builtin_bit_cast(float, u); }

// Unsigned fixed point with `frac` fraction bits, rounded to nearest, clamped to [0, max_value]. NaN gives 0.
uint32_t to_ufixed(float value, uint32_t frac, uint32_t max_value);
// Signed fixed point with `frac` fraction bits, rounded to nearest (halves away from zero), clamped to [min_value, max_value].
int32_t to_sfixed(float value, uint32_t frac, int32_t min_value, int32_t max_value);
// IEEE half from single, rounded to nearest even; infinities and NaN kept (NaN quiet).
uint16_t float_to_half(float value);

// An EU kernel as a unit state names it (11.1, 11.6, 11.10).
struct KernelRef {
  // The start pointer as the state holds it: an absolute GGTT address on 965/G4X (general state base 0), an offset from the
  // instruction base on Ironlake. 64-byte aligned.
  uint32_t start = 0;
  uint32_t grf_registers = 16;        // registers the kernel uses, 1..128
  uint32_t scratch_bytes = 0;         // per-thread scratch: 0, or a power of two from 1 KiB to 12 bits of code (1 KiB << 11)
  uint32_t scratch_base = 0;          // 1 KiB aligned general-state address of `scratch_bytes * max_threads` bytes
};
// GRF count field: ceil(registers / 16) - 1 (3 bits). False for 0 or more than 128 registers.
[[nodiscard]] bool grf_count_field(uint32_t registers, uint32_t* field);
// Per-thread scratch size code: log2(bytes) - 10 for powers of two from 1 KiB; 0 when there is no scratch (11.10). False otherwise.
[[nodiscard]] bool scratch_space_code(uint32_t bytes, uint32_t* code);

// Where state pointers are resolved from (11.1). With the reference setting the general base is 0, so pointers into general state are
// absolute GGTT addresses; the surface base is the start of the batch's state buffer; the instruction base (Ironlake) the start of the
// program cache.
struct StateBases {
  uint32_t general = 0;
  uint32_t surface = 0;
  uint32_t instruction = 0;           // Ironlake only; 0 elsewhere
};
// The kernel start pointer for a kernel at GGTT `address` (11.1): `address - general` on 965/G4X, `address - instruction` on Ironlake.
// False when the address lies below the base or is not 64-byte aligned.
[[nodiscard]] bool kernel_pointer(GenIndex gen, const StateBases& bases, uint32_t address, uint32_t* pointer);
// A pointer into general state (unit states, viewports, samplers, border colours): `address - general`, aligned to `alignment`.
[[nodiscard]] bool general_pointer(const StateBases& bases, uint32_t address, uint32_t alignment, uint32_t* pointer);
// A binding-table or surface-state offset: `address - surface`, 32-byte aligned.
[[nodiscard]] bool surface_offset(const StateBases& bases, uint32_t address, uint32_t* offset);

// Header dword of a command with the generation's DWord Length replaced by `dwords - 2`.
inline uint32_t header_with_length(uint32_t header, uint32_t dwords) { return (header & ~0xFFu) | ((dwords - 2u) & 0xFFu); }

// Emits a packed command whose packer succeeded; NoSpace if the writer is full, BadArgument if the packer failed.
template <uint32_t N>
[[nodiscard]] MemStatus emit_packed(const Packer& p, const uint32_t (&dwords)[N], uint32_t used, IntelMemCommandWriter& w) {
  if (!p.ok() || used > N) [[unlikely]] return MemStatus::BadArgument;
  if (!w.emit(ArrayView<const uint32_t>(dwords, used))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen4
