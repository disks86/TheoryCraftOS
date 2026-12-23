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

// Power and recovery around the falcons (docs/Hardware/Nvidia/Falcon.md section 15): the recovery of a hung falcon (15.1), the PMU DVFS
// sampling and level decision of GK20A (15.2), and the graphics power-gating switch of Kepler, PGOB (15.3).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"

namespace hardware::nv_falcon {

// --- 15.1 Reset and recovery ----------------------------------------------------------------------------------------------------------

// Whether the WPR is set up for LS bootstraps: after the HS load image ran and until the HS unload image runs (8.4). The owner records
// both runs here (nv_falcon_acr_load / nv_falcon_acr_unload succeeded).
class NvFalconAcrState {
 public:
  void loaded() { loaded_ = true; }
  void unloaded() { loaded_ = false; }
  bool ls_bootstrap_allowed() const { return loaded_; }

 private:
  bool loaded_ = false;
};

// How a falcon's firmware got there, and so how it must be reloaded after a reset.
enum class NvFalconLoadKind : uint8_t {
  Host,   // the host loads it itself: legacy firmware by PIO or DMA, an HS image run by the host (7.3, 7.4, 7.6, 7.7)
  Ls,     // a light-secure image in the WPR, bootstrapped by the ACR (8.4, 8.8)
};
enum class NvFalconReload : uint8_t {
  Host,                // load and start the firmware again as the first time
  AcrBootstrap,        // ask the ACR (HS ACR, PMU or SEC2 RTOS) to bootstrap it from the WPR again
  AcrLoadThenBootstrap,   // the HS unload image ran: the HS load image must run again before the bootstrap
};

struct NvFalconRecovery {
  bool halted = false;               // CPUCTL bit 4 at the time of the recovery (false: the falcon hung while running)
  NvFalconTrace trace;               // the PC trace and SCTL (14 step 3)
  NvFalconException exception;
  NvFalconExternalError external;    // read and cleared
  NvFalconReload reload = NvFalconReload::Host;
};

// 15.1: records why the falcon stopped (PC trace, exception, external error), masks its interrupts (IRQMCLR = 0xffffffff, 14) and runs the
// reset of 7.1; `out` says how its firmware must come back. BadArgument for FECS/GPCCS (NvFalconGr::reset is theirs) and for an LS falcon
// on a chip without secure boot; the reset's failure otherwise.
[[nodiscard]] NvFalconStatus nv_falcon_recover(NvFalcon& falcon, const NvFalconChip& chip, NvFalconLoadKind kind, const NvFalconAcrState& acr,
                                               NvFalconRecovery* out);

// --- 15.2 PMU DVFS on GK20A -----------------------------------------------------------------------------------------------------------

// The clock subdevice's performance states, as the DVFS loop sees them (the family unit's GK20A clock driver).
class INvFalconDvfsClock {
 public:
  virtual uint32_t state_count() = 0;
  virtual uint32_t current_state() = 0;
  [[nodiscard]] virtual NvFalconStatus set_state(uint32_t state) = 0;

 protected:
  INvFalconDvfsClock() = default;
  ~INvFalconDvfsClock() = default;
};

inline constexpr uint64_t kDvfsFirstSampleUs = 2'000'000;   // the first alarm, after PMU init
inline constexpr uint64_t kDvfsPeriodUs = 100'000;          // then every 100 ms
inline constexpr uint32_t kDvfsBusyMask = 0x00200001;       // slot 0 counts GR or CE2 busy
inline constexpr uint32_t kDvfsTargetPercent = 70, kDvfsMaxLoadPercent = 90;

struct NvFalconDvfsSample {
  uint32_t busy = 0, total = 0;     // the counts read (bits 30:0)
  uint32_t utilization = 0;         // percent of this period
  uint32_t average = 0;             // the smoothed load after this sample
  bool decided = false;             // false: no clock, or no cycles counted
  uint32_t level = 0;               // the state chosen (when decided)
  bool changed = false;             // the state was applied
};

// The level decision of 15.2 step 5 for `count` states (count 0: `level` unchanged).
uint32_t nv_falcon_dvfs_decide(uint32_t average, uint32_t level, uint32_t count);

class NvFalconGk20aDvfs {
 public:
  explicit NvFalconGk20aDvfs(NvFalcon& pmu) : pmu_(pmu) {}
  // Step 1: slot 0 counts busy cycles of GR or CE2, slot 7 every cycle. Unsupported unless the chip is GK20A and `pmu` its PMU.
  [[nodiscard]] NvFalconStatus init(const NvFalconChip& chip);
  // One alarm (steps 2 to 6): read and reset both counters; without a clock (null) skip the decision. The set_state failure is returned.
  [[nodiscard]] NvFalconStatus sample(INvFalconDvfsClock* clock, NvFalconDvfsSample* out);
  // When the next alarm is due, in microseconds from now: 2 s before the first sample, then 100 ms.
  uint64_t next_delay_us() const { return sampled_ ? kDvfsPeriodUs : kDvfsFirstSampleUs; }
  uint32_t average() const { return average_; }

 private:
  NvFalcon& pmu_;
  bool ready_ = false, sampled_ = false;
  uint32_t average_ = 0;
};

// --- 15.3 Graphics power-gating on Kepler (PGOB) --------------------------------------------------------------------------------------

enum class NvFalconPgobKind : uint8_t { None, Gk104, Gk110 };
NvFalconPgobKind nv_falcon_pgob_kind(const NvFalconChip& chip);   // GK104/GK106/GK107; GK110, GK110B, GK208, GK208B

struct NvFalconPgobResult {
  bool applied = false;     // GK104: false when fuse 0x31c bit 0 is clear and nothing was switched
  uint32_t timeouts = 0;    // polls that ran out (the sequence goes on after them, as nouveau's does)
};
inline constexpr uint64_t kPgobSettleUs = 50'000;
inline constexpr uint64_t kPgobPollTimeoutUs = 2'000'000;

// Switches PGOB (enable = power-gated). GK104: the fuse check, the sequence and, with `war00c800`, the chip's 0x00c800 writes; GK110 and
// GK208: the table (the argument is ignored). Unsupported on other chips, DeviceLost when PMC_ENABLE or the fuse reads all-ones.
[[nodiscard]] NvFalconStatus nv_falcon_pgob(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvFalconChip& chip, bool enable,
                                            bool war00c800, NvFalconPgobResult* out);

}  // namespace hardware::nv_falcon
