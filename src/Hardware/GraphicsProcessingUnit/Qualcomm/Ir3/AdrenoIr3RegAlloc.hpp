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

// The ir3 register allocator (docs/Hardware/Qualcomm/Ir3ShaderIsa.md sections 5.1, 5.2, 11.3 and checklist item 18.3).
//
// Input: virtual registers, each a run of `width` consecutive scalar registers of one file (full GPR, half GPR, full shared, half shared)
// that is live over the closed interval [start, end] of program positions, optionally fixed to a regid (the registers of 11.3 the
// hardware places a value in or reads it from, such as the i/j pair at r0.x). Output: a regid for each.
//
// The storage model is the one of 5.2, counted in 16-bit halves so that one bitmap serves both layouts:
// - full regid r (r0.x-r47.w) occupies halves 2r and 2r + 1 of the GPR file;
// - half regid h: on A6xx+ (merged registers) half h of the same file, so hr0-hr47 alias r0-r23; on A3xx-A5xx a separate half file;
// - shared registers (A5xx+, regids 0xc0-0xdf) follow the same rule inside their own file, half shared regid 0xc0 + h being half h
//   of it on merged chips. Shared registers are allocated only when asked for: they hold one value per wave, so only the compiler knows
//   which values may live there (5.2).
// Two virtual registers whose intervals overlap (they share a position) never share storage, so an instruction's destination is never
// one of its own sources; that is the conservative reading of the hazard rules (a repeated or multi-cycle instruction reads sources
// after its first write).
//
// Fixed virtual registers are placed first; two that collide fail with Conflict. A free register is chosen lowest first (keeping the
// footprints of 5.4 small), at a regid that is a multiple of `align` components. There is no spilling: a program that does not fit fails
// with OutOfRegisters and the index of the first register that did not fit.
#pragma once

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Operands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_ir3 {

enum class RegFile : uint8_t { Full, Half, Shared, SharedHalf };

inline constexpr uint8_t kNotFixed = 0xff;

struct VirtualRegister {
  uint32_t start = 0;            // first position the value is live at (its definition, or 0 for a value placed before the program)
  uint32_t end = 0;              // last position (its last use); end >= start
  RegFile file = RegFile::Full;
  uint8_t width = 1;             // consecutive scalar registers, 1..16
  uint8_t align = 1;             // the first regid is a multiple of this (1, 2 or 4)
  uint8_t fixed = kNotFixed;     // a fixed first regid, or kNotFixed
};

enum class AllocStatus : uint8_t {
  Ok,
  OutOfMemory,
  BadRegister,       // a malformed virtual register: end < start, width 0 or above 16, align not 1/2/4, a fixed regid that is invalid
                     // for its file on the chip (or misaligned), a shared file on a chip without shared registers
  Conflict,          // two fixed registers overlap in storage and time
  OutOfRegisters,    // no room (index: the register that did not fit)
};
const char* alloc_status_name(AllocStatus status);

struct RegisterUsage {
  uint32_t full_footprint = 0;    // SP_xS_CNTL_0.FULLREGFOOTPRINT: highest full vec4 + 1 (half use folded in on merged chips)
  uint32_t half_footprint = 0;    // HALFREGFOOTPRINT: highest half vec4 + 1 on A3xx-A5xx, 0 on merged chips
  bool uses_shared = false;
  uint8_t max_shared_regid = 0;   // the highest full shared regid touched (half shared folded on merged chips)
};

struct AllocResult {
  AllocStatus status = AllocStatus::Ok;
  uint32_t index = 0;             // the virtual register a failure refers to
  RegisterUsage usage;
};

// Assigns `regids[i]` (the first regid of virtual register i) for every register of `regs`. `regids` must have regs.size() entries.
[[nodiscard]] AllocResult allocate_registers(allocators::IAllocator& allocator, const ChipInfo& chip, ArrayView<const VirtualRegister> regs,
                                             ArrayView<uint8_t> regids);

// The storage halves a placed register occupies: [first, first + count) of `file_index` (0 GPR, 1 separate half GPR file, 2 shared,
// 3 separate half shared file). Exposed for the tests, which check every pair of results against ranges_overlap().
struct StorageSpan {
  uint8_t file_index = 0;
  uint16_t first = 0;
  uint16_t count = 0;
};
StorageSpan storage_span(bool merged, RegFile file, uint8_t regid, uint8_t width);

}  // namespace hardware::adreno_ir3
