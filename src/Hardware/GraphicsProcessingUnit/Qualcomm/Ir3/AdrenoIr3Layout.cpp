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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Layout.hpp"

namespace hardware::adreno_ir3 {
namespace {

// Rounds up to a multiple of a power of two; false when the result does not fit in 64 bits.
[[nodiscard]] bool align_up(uint64_t value, uint64_t alignment, uint64_t* out) {
  if (value > UINT64_MAX - (alignment - 1)) [[unlikely]] return false;
  *out = (value + alignment - 1) & ~(alignment - 1);
  return true;
}

uint64_t next_power_of_two(uint64_t value) {
  if (value <= 1) return value;
  return uint64_t{1} << (64 - __builtin_clzll(value - 1));
}

constexpr bool is_geometry_stage(Stage s) { return s == Stage::Vertex || s == Stage::Hull || s == Stage::Domain || s == Stage::Geometry; }

}  // namespace

Optional<ObjectLayout> object_layout(const ChipInfo& chip, uint32_t instruction_count, uint32_t const_data_bytes) {
  if (instruction_count == 0 || chip.instruction_align == 0 || chip.const_upload_unit == 0) [[unlikely]] return {};
  const uint64_t align = chip.instruction_align;
  const uint64_t instrlen = (uint64_t{instruction_count} + align - 1) / align;
  const uint64_t padded = instrlen * align;
  const uint64_t minimum = uint64_t{instruction_count} + 4;   // at least 4 nops after the last instruction (9.1)
  const uint64_t code_bytes = (padded > minimum ? padded : minimum) * 8;
  uint64_t const_offset = 0, total = 0;
  if (!align_up(code_bytes, uint64_t{chip.const_upload_unit} * 16, &const_offset)) [[unlikely]] return {};
  if (!align_up(const_offset + const_data_bytes, align * 8, &total)) [[unlikely]] return {};
  if (total > UINT32_MAX || instrlen > UINT32_MAX) [[unlikely]] return {};
  ObjectLayout layout;
  layout.instrlen = static_cast<uint32_t>(instrlen);
  layout.code_bytes = static_cast<uint32_t>(code_bytes);
  layout.const_offset = static_cast<uint32_t>(const_offset);
  layout.total_bytes = static_cast<uint32_t>(total);
  return layout;
}

bool write_object(const ChipInfo& chip, ArrayView<const uint64_t> instructions, ConstByteView const_data, ByteBuffer& out, ObjectLayout* layout) {
  if (instructions.size() > UINT32_MAX || const_data.size() > UINT32_MAX) [[unlikely]] return false;
  const Optional<ObjectLayout> computed = object_layout(chip, static_cast<uint32_t>(instructions.size()), static_cast<uint32_t>(const_data.size()));
  if (!computed.has_value()) [[unlikely]] return false;
  const ObjectLayout& l = computed.value();
  const uint64_t start = out.size();
  for (const uint64_t word : instructions)
    if (!out.put32(static_cast<uint32_t>(word)) || !out.put32(static_cast<uint32_t>(word >> 32))) [[unlikely]] return false;
  // nop padding (all-zero words), then zeroes up to the constant data, the data, and zeroes to the end of the last unit.
  if (!out.put_zeros(l.const_offset - (out.size() - start))) [[unlikely]] return false;
  if (!out.append(const_data)) [[unlikely]] return false;
  if (!out.put_zeros(l.total_bytes - (out.size() - start))) [[unlikely]] return false;
  if (layout) *layout = l;
  return true;
}

Optional<PrivateMemory> private_memory(const ChipInfo& chip, uint32_t private_bytes_per_fiber, bool per_wave_layout) {
  PrivateMemory memory;
  memory.per_wave_layout = per_wave_layout;
  if (private_bytes_per_fiber == 0) return memory;
  if (chip.sp_count == 0 || chip.private_unit_bytes == 0 || chip.fibers_per_sp == 0) [[unlikely]] return {};
  uint64_t aligned = 0;
  if (!align_up(private_bytes_per_fiber, chip.private_unit_bytes, &aligned)) [[unlikely]] return {};
  const uint64_t per_fiber = next_power_of_two(aligned);
  uint64_t per_sp = 0;
  if (!align_up(per_fiber * chip.fibers_per_sp, 4096, &per_sp)) [[unlikely]] return {};
  if (per_wave_layout && chip.quirk(kQuirkPerWavePvtDouble)) per_sp *= 2;
  // The register fields (A6xx+ layout; earlier generations use the same per-fiber rounding with their own registers).
  if ((per_fiber >> 9) > 0xFF || (per_sp >> 12) > 0x3FFFF) [[unlikely]] return {};
  memory.per_fiber_bytes = static_cast<uint32_t>(per_fiber);
  memory.per_sp_bytes = static_cast<uint32_t>(per_sp);
  memory.total_bytes = per_sp * chip.sp_count;
  memory.mem_size_per_item = static_cast<uint32_t>(per_fiber >> 9);
  memory.total_pvt_mem_size = static_cast<uint32_t>(per_sp >> 12);
  memory.stack_offset = static_cast<uint32_t>(per_sp >> 11);
  return memory;
}

Optional<uint32_t> hw_stack_size_per_thread(uint32_t call_depth) {
  const uint64_t units = (uint64_t{call_depth} + 3) / 4;
  if (units > 0xFF) [[unlikely]] return {};
  return static_cast<uint32_t>(units);
}

Optional<uint32_t> shared_size_field(const ChipInfo& chip, uint32_t shared_bytes) {
  if (shared_bytes > chip.cs_shared_mem_size) [[unlikely]] return {};
  const uint32_t field = shared_bytes <= 1024 ? 1 : (shared_bytes - 1) / 1024;
  const uint32_t value = field < 1 ? 1 : field;
  if (value > 31) [[unlikely]] return {};
  return value;
}

bool double_wave_possible(const ChipInfo& chip, Stage stage, uint32_t full_regs_vec4, uint32_t branch_stack) {
  if (!chip.has(kFeatureDoubleWave)) return false;
  if (stage != Stage::Fragment && stage != Stage::Compute) return false;
  if (branch_stack > 64) return false;
  return uint64_t{full_regs_vec4} * 2 <= chip.reg_size_vec4;
}

Occupancy occupancy(const ChipInfo& chip, const OccupancyInput& input) {
  Occupancy result;
  uint32_t regs = input.full_regs_vec4 == 0 ? 1 : input.full_regs_vec4;
  const uint32_t factor = input.double_wave ? 2 : 1;
  const uint32_t granularity = chip.wave_granularity == 0 ? 1 : chip.wave_granularity;
  uint32_t max_waves = chip.max_waves;
  const bool round_robin = input.stage == Stage::Compute && input.needs_forward_progress && chip.quirk(kQuirkRoundRobin);
  if (round_robin) {
    // Raise the register count so that no more than 8 waves fit (9.5).
    const uint32_t minimum = chip.reg_size_vec4 / ((8 / granularity) * factor + 1) + 1;
    regs = regs > minimum ? regs : minimum;
    max_waves = max_waves < 8 ? max_waves : 8;
  }
  result.full_regs_vec4 = regs;
  const uint32_t by_regs = (chip.reg_size_vec4 / (regs * factor)) * granularity;
  uint32_t waves = by_regs < max_waves ? by_regs : max_waves;
  if (input.wave_pair && input.stage == Stage::Fragment && chip.generation == Generation::A8xx) waves &= ~1u;
  if (input.branch_stack != 0) {
    const uint32_t per_sp = chip.has(kFeatureDualWaveDispatch) ? 512 : 256;
    const uint32_t by_stack = per_sp / input.branch_stack;
    waves = waves < by_stack ? waves : by_stack;
  }
  if (input.stage == Stage::Compute) {
    const uint32_t wave_fibers = uint32_t{chip.wave_size} * factor;
    const uint32_t per_group = input.workgroup_size == 0 ? 1 : (input.workgroup_size + wave_fibers - 1) / wave_fibers;
    result.waves_per_workgroup = per_group;
    if (input.shared_bytes != 0) {
      const uint32_t granule = (input.shared_bytes + 1023) & ~1023u;
      const uint32_t by_shared = (chip.cs_shared_mem_size / granule) * per_group;
      waves = waves < by_shared ? waves : by_shared;
    }
    if (input.uses_barrier && waves < per_group) waves = 0;   // the work group would hang at the barrier
  }
  result.waves = waves;
  return result;
}

uint32_t compute_constant_limit(const ChipInfo& chip, uint32_t shared_bytes) {
  if (chip.compute_lb_size == 0 || chip.wave_granularity == 0) return 0;
  const uint32_t shared = shared_bytes == 0xFFFFFFFFu ? chip.cs_shared_mem_size : shared_bytes;
  if (shared >= chip.compute_lb_size) return 0;
  const uint32_t lb_const = (chip.compute_lb_size - shared) / chip.wave_granularity / 16;
  if (lb_const >= chip.max_const_compute_vec4) return chip.max_const_compute_vec4;
  static constexpr uint32_t kSteps[] = {512, 256, 192, 128};
  for (const uint32_t step : kSteps)
    if (lb_const >= step) return step;
  return 0;
}

Optional<uint32_t> constant_ram_mode(const ChipInfo& chip, uint32_t constlen_vec4) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return {};
  if (constlen_vec4 > 512) [[unlikely]] return {};
  const uint32_t mode = constlen_vec4 > 256 ? 3 : constlen_vec4 > 192 ? 2 : constlen_vec4 > 128 ? 1 : 0;
  if (mode == 3 && chip.generation == Generation::A6xx) [[unlikely]] return {};   // CONSTLEN_512 is not valid on A6xx
  return mode;
}

Optional<uint32_t> constlen(const ChipInfo& chip, const ConstlenInput& input) {
  const uint32_t granule = chip.generation == Generation::A3xx ? 8 : 4;
  uint32_t value = (input.used_vec4 + granule - 1) & ~(granule - 1);
  if (input.used_vec4 > 0xFFFF) [[unlikely]] return {};
  if (input.stage == Stage::Fragment && chip.quirk(kQuirkFsMinConstlen) && value < 4) value = 4;
  if (input.stage == Stage::Vertex && chip.generation >= Generation::A6xx && value < 8) value = 8;
  uint32_t limit = input.stage == Stage::Compute ? chip.max_const_compute_vec4 : chip.max_const_vec4;
  if (input.shared_constants && chip.generation == Generation::A6xx) {
    const uint32_t reserved_limit = is_geometry_stage(input.stage) ? 496 : 504;
    limit = limit < reserved_limit ? limit : reserved_limit;
  }
  if (input.safe && input.stage != Stage::Compute) limit = limit < chip.safe_constlen ? limit : chip.safe_constlen;
  if (value > limit) [[unlikely]] return {};
  return value;
}

}  // namespace hardware::adreno_ir3
