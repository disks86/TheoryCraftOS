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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxParams.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxMemory.hpp"

namespace hardware::adreno_a7xx {

const char* param_name(Param param) {
  static constexpr const char* kNames[] = {"GPU_ID", "CHIP_ID", "GMEM_SIZE", "GMEM_BASE", "MAX_FREQ", "TIMESTAMP", "PRIORITIES", "FAULTS",
                                           "SUSPENDS", "VA_START", "VA_SIZE", "HIGHEST_BANK_BIT", "UBWC_SWIZZLE", "MACROTILE_MODE",
                                           "RAYTRACING", "UCHE_TRAP_BASE", "HAS_PRR"};
  static_assert(sizeof(kNames) / sizeof(kNames[0]) == kParamCount);
  const uint32_t index = static_cast<uint32_t>(param);
  return index < kParamCount ? kNames[index] : "unknown";
}

bool raytracing_usable(const ChipConfig& chip, bool raytracing_fused) {
  return chip.chip == Chip::A740 || (chip.chip == Chip::A750 && raytracing_fused);
}

ParamStatus query_param(const ParamState& state, Param param, uint64_t* value) {
  if (!state.chip) [[unlikely]] return ParamStatus::NotReady;
  if (static_cast<uint32_t>(param) >= kParamCount) [[unlikely]] return ParamStatus::Unknown;
  const ChipConfig& chip = *state.chip;
  switch (param) {
    case Param::GpuId: *value = gpu_id_parameter(chip); break;
    case Param::ChipId: {
      // The speed bin goes in bits 47:32 only for chips named by chip id alone (GPU_ID 0).
      const uint64_t bin = gpu_id_parameter(chip) == 0 ? uint64_t{state.speed_bin_fuse & 0xffff} << 32 : 0;
      *value = chip.chip_id | bin;
      break;
    }
    case Param::GmemSize: *value = chip.gmem_bytes; break;
    case Param::GmemBase: *value = 0; break;   // GMEM is addressed by offset on this generation (9.1)
    case Param::MaxFreq: *value = state.max_hz; break;
    case Param::Timestamp: {
      uint64_t ticks = 0;
      if (!state.map || !read_time_ticks(*state.map, &ticks)) [[unlikely]] return ParamStatus::Unavailable;
      // All ones is a device that lost power (the 19.2 MHz counter never gets there).
      if (ticks == ~uint64_t{0}) [[unlikely]] return ParamStatus::Unavailable;
      *value = ticks;
      break;
    }
    case Param::Priorities: *value = uint64_t{state.rings} * kSchedulerPrioritiesPerRing; break;
    case Param::Faults: *value = state.faults; break;
    case Param::Suspends: *value = state.suspends; break;
    case Param::VaStart: *value = state.process.start; break;
    case Param::VaSize: *value = state.process.bytes; break;
    case Param::HighestBankBit: *value = state.ubwc.highest_bank_bit; break;
    case Param::UbwcSwizzle: *value = state.ubwc.swizzle; break;
    case Param::MacrotileMode: *value = state.ubwc.macrotile; break;
    case Param::Raytracing: *value = raytracing_usable(chip, state.raytracing_fused) ? 1 : 0; break;
    case Param::UcheTrapBase: *value = kUcheTrapBase; break;
    case Param::HasPrr: *value = state.prr ? 1 : 0; break;
  }
  return ParamStatus::Ok;
}

}  // namespace hardware::adreno_a7xx
