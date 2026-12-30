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

// The performance levels of GM107 / GM108 (docs/Hardware/Nvidia/MaxwellPascal.md 15, "GM107/GM108 use the Kepler clock and voltage code":
// NVE0Kepler.md 15.1 "Performance levels", with VideoBios.PerfTables.md 2 "Building P-states", 4, 7 and 8):
//
//   init():      the P-states of the VBIOS performance table (version 0x40, the only one with clock domains), their core domains clamped
//                by the boost table, the clock states of the cstep table that the regulator can reach, and the boot voltage and clocks;
//   set_level(): one P-state (or one of its clock states) in the order of 15.1: raise the voltage if the level needs more, the domain
//                clocks (NvMaxwellClock's seven stages), lower the voltage if the level needs less. The voltage of a level is the
//                voltage map's value for its voltage id at the chip's speedo and the present temperature.
//
// The memory clock is not changed: the GDDR5 reclock of 15.3 runs as a MEMX script on nouveau's own PMU program, which is not available
// (the status file's open gap). The memory therefore stays at its boot clock, and the voltage is never taken below the boot voltage,
// the one known to carry that memory clock: a level whose own voltage is lower runs at the boot voltage instead (report().floored).
//
// Not synchronized: the device serializes calls (its owner's lock).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellClock.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellVolt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPower.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPstate.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint32_t kNvMaxwellMaxPstates = 16;       // performance entries kept (a GM107 VBIOS has 4..6)
inline constexpr uint32_t kNvMaxwellMaxClockStates = 64;   // clock states over all P-states

struct NvMaxwellPerfInputs {
  const nv_vbios::NvVbiosRom* rom = nullptr;
  nv_vbios::NvVbiosPerfPointers pointers;   // BIT 'P': perf, vmap, boost, cstep (voltage is the regulator's)
  uint16_t chipset = 0;
  uint32_t crystal_khz = 0;
  NvMaxwellPllLimitSet limits;              // nvmaxwell_clk_pll_limits
  int32_t speedo = 0;                       // nvmaxwell_read_speedo; 0 or less: no voltage scaling (VideoBios.PerfTables.md 4)
};

// One P-state, its clocks by register index (0: the domain is not in the level) and the memory clock it names.
struct NvMaxwellPerfLevel {
  uint8_t pstate = 0;
  uint8_t voltage_id = 0;
  uint32_t khz[kNvMaxwellClockIndices] = {};
  uint32_t mem_khz = 0;
  uint8_t first_cstate = 0, cstate_count = 0;   // its clock states in cstate(), highest first
};

struct NvMaxwellClockState {
  uint8_t voltage_id = 0;
  uint32_t min_uv = 0;
  uint32_t khz[kNvMaxwellClockIndices] = {};
};

// The outcome of the last set_level().
struct NvMaxwellPerfReport {
  uint32_t level = 0;
  int32_t cstate = -1;          // -1: the P-state's own clocks
  uint32_t level_uv = 0;        // the voltage map's value for the level
  uint32_t target_uv = 0;       // after the boot-voltage floor
  bool floored = false;
  uint32_t uv_before = 0, uv_after = 0;
  bool raised = false, lowered = false;
  bool memory_kept = false;     // the level names another memory clock than the one running (not reclocked, see above)
  NvMaxwellStatus status = NvMaxwellStatus::Ok;
};

// Fills `khz` (by register index) and *mem_khz from VBIOS-position clocks (VideoBios.PerfTables.md 2, GK104 and later).
void nvmaxwell_perf_map_domains(const uint32_t* position_khz, uint32_t count, uint32_t (&khz)[kNvMaxwellClockIndices], uint32_t* mem_khz);

class NvMaxwellPerf {
 public:
  NvMaxwellPerf(driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvMaxwellVolt& volt) : bar0_(bar0), time_(time), volt_(volt) {}
  NvMaxwellPerf(const NvMaxwellPerf&) = delete;
  NvMaxwellPerf& operator=(const NvMaxwellPerf&) = delete;

  // NoFirmware without a performance table; Unsupported for a table of another version than 0x40 (no clock domains: nothing to set);
  // BadFirmware for a table the VideoBios unit refuses or one without any usable P-state; DeviceLost / PrivError on a dead read of the
  // boot clocks. An unusable boost, cstep or vmap table is left out (P-states unclamped, no clock states, id n = n x 10 mV).
  [[nodiscard]] NvMaxwellStatus init(const NvMaxwellPerfInputs& inputs);
  bool ready() const { return ready_; }

  uint32_t level_count() const { return level_count_; }
  const NvMaxwellPerfLevel* level(uint32_t index) const { return index < level_count_ ? &levels_[index] : nullptr; }
  const NvMaxwellClockState* cstate(uint32_t index) const { return index < cstate_count_ ? &cstates_[index] : nullptr; }
  uint32_t boot_uv() const { return boot_uv_; }
  bool boot_uv_known() const { return boot_uv_known_; }
  // The clocks read at init (by register index) and the memory clock.
  const uint32_t (&boot_khz() const)[kNvMaxwellClockIndices] { return boot_khz_; }
  uint32_t boot_mem_khz() const { return boot_mem_khz_; }
  bool voltage_scaling() const { return nv_vbios::speedo_usable(inputs_.speedo) && volt_.can_set() && boot_uv_known_; }

  // The voltage of `voltage_id` at the speedo and `celsius` (VideoBios.PerfTables.md 4). BadFirmware when the map cannot evaluate it.
  [[nodiscard]] NvMaxwellStatus voltage_for(uint8_t voltage_id, int32_t celsius, uint32_t* uv) const;

  // Programs level `index` (cstate -1: its own clocks; otherwise its clock state `cstate`, 0 = the highest). BadArgument for an index the
  // level does not have; Unsupported before init() or without voltage scaling (no usable speedo, no regulator that can be set, or the
  // boot voltage unknown): the clocks then stay as the VBIOS left them. Nothing is changed when the clocks cannot be computed or the
  // voltage cannot be raised; a clock or voltage step that fails later leaves the voltage at the higher of the two levels.
  [[nodiscard]] NvMaxwellStatus set_level(uint32_t index, int32_t cstate, int32_t celsius);
  const NvMaxwellPerfReport& report() const { return report_; }
  // The level last set (-1: the boot clocks).
  int32_t current_level() const { return current_; }

 private:
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvMaxwellVolt& volt_;
  NvMaxwellPerfInputs inputs_;
  bool ready_ = false;
  bool has_vmap_ = false;
  nv_vbios::NvVbiosVmapTable vmap_;
  NvMaxwellPerfLevel levels_[kNvMaxwellMaxPstates];
  uint32_t level_count_ = 0;
  NvMaxwellClockState cstates_[kNvMaxwellMaxClockStates];
  uint32_t cstate_count_ = 0;
  nv_vbios::NvVbiosClockState scratch_[kNvMaxwellMaxClockStates];   // init()'s clock states before they are mapped (kept off the stack)
  uint32_t boot_khz_[kNvMaxwellClockIndices] = {};
  uint32_t boot_mem_khz_ = 0;
  uint32_t boot_uv_ = 0;
  bool boot_uv_known_ = false;
  int32_t current_ = -1;
  NvMaxwellPerfReport report_;
};

}  // namespace hardware::nv_maxwell
