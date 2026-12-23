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

// The kernel-to-user parameters of an Adreno A7xx (docs/Hardware/Qualcomm/AdrenoA7xx.md section 17), as the reference (Linux MSM) interface
// names them. query_param() answers from the device's state; the device instance fills ParamState once at start and keeps the counters
// current. TIMESTAMP reads the always-on counter (section 15.5) and needs the GPU's register map.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxUbwc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_a7xx {

enum class Param : uint8_t {
  GpuId, ChipId, GmemSize, GmemBase, MaxFreq, Timestamp, Priorities, Faults, Suspends, VaStart, VaSize, HighestBankBit, UbwcSwizzle,
  MacrotileMode, Raytracing, UcheTrapBase, HasPrr,
};
inline constexpr uint32_t kParamCount = static_cast<uint32_t>(Param::HasPrr) + 1;
const char* param_name(Param param);

// Scheduler priorities per ring (the reference's NR_SCHED_PRIORITIES; section 17 gives only the product).
inline constexpr uint32_t kSchedulerPrioritiesPerRing = 3;

struct ParamState {
  const ChipConfig* chip = nullptr;
  uint32_t speed_bin_fuse = 0;           // the raw `speed_bin` fuse value (section 1.2), 0 without one
  uint64_t max_hz = 0;                   // the highest GPU frequency of the frequency table
  uint32_t rings = 1;
  uint64_t faults = 0;                   // GPU faults and hangs recovered so far
  uint32_t suspends = 0;                 // slumbers so far (AdrenoGmuPowerCycle::suspends)
  adreno_cs::VaRange process{};          // the per-process range (AdrenoA7xxGpuMemory::process_range)
  UbwcValues ubwc{};
  bool raytracing_fused = false;         // A750: RAYTRACING in CX_MISC_SW_FUSE_VALUE (section 7.2)
  bool prr = false;                      // the SMMU supports PRR and the page was set up
  adreno_gmu::AdrenoGmuRegisterMap* map = nullptr;   // for TIMESTAMP; null while the GPU is off
};

enum class ParamStatus : uint8_t {
  Ok,
  NotReady,      // no chip in the state
  Unavailable,   // TIMESTAMP while the GPU is off, or the counter read failed (a dead device)
  Unknown,       // not a parameter of this list
};

// RAYTRACING (section 17): the A740 always, the A750 when the software fuse grants it, no other chip.
bool raytracing_usable(const ChipConfig& chip, bool raytracing_fused);

[[nodiscard]] ParamStatus query_param(const ParamState& state, Param param, uint64_t* value);

}  // namespace hardware::adreno_a7xx
