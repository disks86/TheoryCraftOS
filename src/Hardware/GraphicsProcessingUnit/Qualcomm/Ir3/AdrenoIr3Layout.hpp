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

// Sizes and limits a driver derives from a compiled ir3 shader (docs/Hardware/Qualcomm/Ir3ShaderIsa.md): the shader object layout of
// section 9.1, the private-memory sizes of 9.2, the compute shared-memory encoding of 9.3, wave occupancy, the branch stack and the
// compute local buffer of 9.5, and the constant-length rules of 5.3. All are pure functions of the chip (AdrenoIr3Chip.hpp) and the
// shader's numbers; every result that goes into a register field is checked against that field's width.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_ir3 {

enum class Stage : uint8_t { Vertex, Hull, Domain, Geometry, Fragment, Compute };
inline constexpr uint32_t kStageCount = 6;

// --- 9.1 shader object -----------------------------------------------------------------------------------------------------------------

struct ObjectLayout {
  uint32_t instrlen = 0;        // code size in instruction_align units (SP_xS_INSTR_SIZE)
  uint32_t code_bytes = 0;      // instructions plus nop padding
  uint32_t const_offset = 0;    // where the constant data starts
  uint32_t total_bytes = 0;     // the whole object
};

// Empty when there are no instructions or a size would not fit in 32 bits.
[[nodiscard]] Optional<ObjectLayout> object_layout(const ChipInfo& chip, uint32_t instruction_count, uint32_t const_data_bytes);

// Writes the object: the instructions (two little-endian dwords each), all-zero `nop` padding to code_bytes, zeroes to const_offset,
// the constant data, zeroes to total_bytes. Appends to `out`; false when memory ran out or the layout cannot be formed.
[[nodiscard]] bool write_object(const ChipInfo& chip, ArrayView<const uint64_t> instructions, ConstByteView const_data, ByteBuffer& out,
                                ObjectLayout* layout);

// --- 9.2 private memory ----------------------------------------------------------------------------------------------------------------

struct PrivateMemory {
  uint32_t per_fiber_bytes = 0;     // rounded as Mesa does: next power of two of the size aligned to the private unit
  uint32_t per_sp_bytes = 0;        // aligned to 4 KiB; doubled in the per-wave layout on A8xx gen1 (QCTDD10982019)
  uint64_t total_bytes = 0;         // per_sp_bytes * number of SPs: the one buffer at SP_xS_PVT_MEM_BASE
  uint32_t mem_size_per_item = 0;   // SP_xS_PVT_MEM_PARAM.MEMSIZEPERITEM (per_fiber >> 9)
  uint32_t total_pvt_mem_size = 0;  // SP_xS_PVT_MEM_SIZE.TOTALPVTMEMSIZE (per_sp >> 12)
  uint32_t stack_offset = 0;        // SP_xS_PVT_MEM_STACK_OFFSET (per_sp >> 11): the hardware stack follows the spill area
  bool per_wave_layout = false;     // SP_xS_PVT_MEM_SIZE.PERWAVEMEMLAYOUT
};

// Mesa's choice of layout: per-wave for compute shaders unless a private access is wider than one dword.
constexpr bool choose_per_wave_layout(Stage stage, uint32_t widest_private_access_bytes) {
  return stage == Stage::Compute && widest_private_access_bytes <= 4;
}

// Empty when the chip's SP count is unknown, or a value overflows its register field (MEMSIZEPERITEM 8 bits, TOTALPVTMEMSIZE 18 bits).
// 0 bytes gives all-zero sizes.
[[nodiscard]] Optional<PrivateMemory> private_memory(const ChipInfo& chip, uint32_t private_bytes_per_fiber, bool per_wave_layout);

// SP_xS_PVT_MEM_PARAM.HWSTACKSIZEPERTHREAD: call-stack depth in units of 4 nested calls. Empty above the 8-bit field.
[[nodiscard]] Optional<uint32_t> hw_stack_size_per_thread(uint32_t call_depth);

// --- 9.3 local memory ------------------------------------------------------------------------------------------------------------------

// SP_CS_CNTL_1.SHARED_SIZE for a work group's shared memory in bytes (A6xx+): max((size - 1) / 1024, 1), so 0 to 2 KiB give 1 (2 KiB)
// and 32 KiB gives 31; 0 ("all 32 KiB") is never produced. Empty above the chip's compute shared memory.
[[nodiscard]] Optional<uint32_t> shared_size_field(const ChipInfo& chip, uint32_t shared_bytes);
// The bytes SHARED_SIZE value n enables: 0 = all 32 KiB, n = n + 1 KiB.
constexpr uint32_t shared_size_bytes(uint32_t field) { return field == 0 ? 32 * 1024 : (field + 1) * 1024; }

// --- 9.5 occupancy, branch stack, compute local buffer ---------------------------------------------------------------------------------

// SP_xS_CNTL_0.BRANCHSTACK for a divergent-branch nesting depth: the raw depth before A5xx, align(min(depth, 64), 2) on A5xx+.
constexpr uint32_t branch_stack_field(const ChipInfo& chip, uint32_t depth) {
  if (chip.generation < Generation::A5xx) return depth;
  const uint32_t clamped = depth < 64 ? depth : 64;
  return (clamped + 1) & ~1u;
}

struct OccupancyInput {
  Stage stage = Stage::Fragment;
  uint32_t full_regs_vec4 = 1;        // highest full vec4 used + 1 (at least 1)
  bool double_wave = false;           // 128-fiber waves (FS/CS on chips that have them)
  uint32_t branch_stack = 0;          // the BRANCHSTACK value programmed
  uint32_t shared_bytes = 0;          // compute: work-group shared memory
  uint32_t workgroup_size = 0;        // compute: fibers per work group (0: unknown)
  bool uses_barrier = false;          // compute: a barrier, so the whole work group must be resident
  bool needs_forward_progress = false;// compute: relies on fair round-robin between waves (round_robin_errata)
  bool wave_pair = false;             // A8xx fragment wave-pair mode
};

struct Occupancy {
  uint32_t waves = 0;                 // resident waves per SP; 0 when the shader cannot run (a work group with a barrier does not fit)
  uint32_t full_regs_vec4 = 0;        // the register count to program (raised for the round-robin erratum)
  uint32_t waves_per_workgroup = 0;
};

[[nodiscard]] Occupancy occupancy(const ChipInfo& chip, const OccupancyInput& input);

// Whether the double wave size may be used: FS and CS only, chips with it, a branch stack of at most 64 per wave, and regs * 2 within
// the register budget (the hardware rules; Mesa's extra fragment tuning is not applied).
bool double_wave_possible(const ChipInfo& chip, Stage stage, uint32_t full_regs_vec4, uint32_t branch_stack);

// The constants each compute wave can keep resident (vec4), quantised as the hardware takes it: lb_const_size, rounded down to 512, 256,
// 192 or 128 when it is below the compute constant limit. `shared_bytes`: the work group's shared memory, or 0xFFFFFFFF when the
// work-group size is only known at dispatch (then all of cs_shared_mem_size is assumed). 0 before A6xx or when nothing fits.
uint32_t compute_constant_limit(const ChipInfo& chip, uint32_t shared_bytes);

// SP_CS_CNTL_1.CONSTANTRAMMODE for a compute constlen: > 256 -> 3 (512, A7xx and later only), > 192 -> 2, > 128 -> 1, else 0.
[[nodiscard]] Optional<uint32_t> constant_ram_mode(const ChipInfo& chip, uint32_t constlen_vec4);

// --- 5.3 constant length ---------------------------------------------------------------------------------------------------------------

struct ConstlenInput {
  Stage stage = Stage::Vertex;
  uint32_t used_vec4 = 0;             // highest constant vec4 read + 1
  bool shared_constants = false;      // A6xx shared constants (c504-c511) in use
  bool safe = false;                  // the other stages are unknown: keep to the chip's safe limit
};

// The constlen to program: rounded up to the upload granule (8 vec4 on A3xx, 4 later), at least 4 for a fragment shader on chips with
// QCTDD08517960 and at least 8 for a vertex shader on A6xx+. Empty when the shader needs more than the stage may have: the usable
// constants of the generation (compute separately), 496 for a geometry stage using A6xx shared constants, or the safe limit.
[[nodiscard]] Optional<uint32_t> constlen(const ChipInfo& chip, const ConstlenInput& input);

}  // namespace hardware::adreno_ir3
