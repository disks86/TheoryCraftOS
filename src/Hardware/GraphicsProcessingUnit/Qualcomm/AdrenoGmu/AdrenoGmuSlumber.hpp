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

// Stopping the GMU (docs/Hardware/Qualcomm/AdrenoGmu.md sections 15.5 and 15.6):
//
// - the wait for the GMU to reach its idle level (Linux spins up to 1 s);
// - slumber, the orderly runtime suspend: the dummy OOB handshake when the GPU was never initialized, the perf-counter OOB released, the idle
//   wait, the bus halt, the slumber notification (PREPARE_SLUMBER, or the legacy BOOT_SLUMBER handshake), the CX busy wait, then the queues,
//   interrupts, core and RSC stopped;
// - forced off, used when the GMU hung or any of those slumber steps failed (KGSL's fallbacks: a bus-halt timeout and a CX busy timeout send
//   slumber here too, where Linux only logs them).
//
// The register-level work only: dropping the bandwidth vote, GX, the clocks and CX afterwards is AdrenoGmuResume's power-down. The interrupt
// lines themselves belong to the GMU instance, which hands an IAdrenoGmuLines to switch them. Not locked: the GMU instance serializes these
// with its other boot and power steps, and never runs them from an interrupt routine (they wait through the ITimeSource).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfi.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRpmh.hpp"

namespace hardware::adreno_gmu {

// The two GMU interrupt lines (section 4.1). The GMU instance attached them; these sequences only switch them on and off.
enum class GmuLine : uint8_t { Gmu, Hfi };
class IAdrenoGmuLines {
 public:
  virtual void set_enabled(GmuLine line, bool enabled) = 0;

 protected:
  IAdrenoGmuLines() = default;
  ~IAdrenoGmuLines() = default;
};

// Everything the stop sequences touch. The GMU instance owns every object; null where the chip has none (no HFI channel on legacy chips is
// not allowed: legacy chips use the channel for nothing here, but the OOB is required on every GMU chip).
struct GmuControl {
  AdrenoGmuRegisterMap* map = nullptr;
  const ChipInfo* chip = nullptr;
  PowerControl power = PowerControl::Gmu;
  IdleLevel idle = IdleLevel::Active;
  driver::ITimeSource* time = nullptr;
  AdrenoGmuHfiChannel* hfi = nullptr;      // HFI v2 chips: PREPARE_SLUMBER
  AdrenoGmuHfiQueues* queues = nullptr;
  AdrenoGmuOob* oob = nullptr;
  AdrenoGmuRpmh* rpmh = nullptr;
  AdrenoGmuInterrupts* interrupts = nullptr;
  IAdrenoGmuLines* lines = nullptr;
  bool complete() const { return map && chip && time && queues && oob && rpmh && interrupts && lines; }
};

// The idle wait of section 15.5 step 3: idle_level_reached() polled every kIdlePollUs for up to 1 s.
inline constexpr uint64_t kIdleWaitUs = 1'000'000;
inline constexpr uint64_t kIdlePollUs = 10;
[[nodiscard]] bool wait_for_idle(AdrenoGmuRegisterMap& map, const ChipInfo& chip, PowerControl power, IdleLevel idle, driver::ITimeSource& time);

// GPU_CX_BUSY_STATUS bit 30 (section 15.5 step 5), polled every 100 us for up to 100 ms.
inline constexpr uint32_t kCxBusyGpuBusy = 1u << 30;
inline constexpr uint64_t kCxBusyPollUs = 100, kCxBusyTimeoutUs = 100'000;
// The legacy slumber handshake must leave RPMH_POWER_STATE at 0xf.
inline constexpr uint32_t kLegacySlumberPowerState = 0xf;

// ------------------------------------------------------------------------------------------------------------------------------ forced off

struct ForcedOffReport {
  RpmhStatus tcs = RpmhStatus::Ok;     // the TCS idle wait (step 4); a timeout is reported, the sequence goes on
  uint32_t first_busy_tcs = 0;
  HaltReport halt{};                   // step 7; a timeout is reported, the sequence goes on
  bool sptprac_disabled = true;        // legacy chips: false when SPTPRAC did not report off
  RpmhStatus rsc = RpmhStatus::Ok;     // step 8
  bool reset_asserted = false;         // step 7: the GPU software reset is held (not on the A610 and A8xx)
};
// Section 15.6. Every step runs even after an earlier one timed out: this is the path of last resort, and the caller follows it with a CX GDSC
// collapse on recovery. The interrupt lines are disabled and fully masked.
ForcedOffReport forced_off(const GmuControl& control);

// ------------------------------------------------------------------------------------------------------------------------------ slumber

struct SlumberInput {
  bool gpu_initialized = true;   // false: GPU init never ran in this power cycle (step 1's dummy OOB handshake is needed)
  bool gmu_hung = false;         // the GMU hung (watchdog, CM3 fault, a failed HFI exchange): forced off directly
  bool gpu_hung = false;         // the GPU hung: the bus halt of step 3 also halts GX
};

enum class SlumberStep : uint8_t {
  None,                // slumber completed normally
  Input,               // the control is incomplete or the chip has no GMU firmware (wrapper chips power down without these steps)
  GmuHung,             // the caller flagged the GMU as hung: forced off directly
  DummyOob,            // step 1: the GPU OOB set or clear failed
  IdleWait,            // step 3: the GMU did not reach its idle level within 1 s
  BusHalt,             // step 3: a halt acknowledgement did not come (KGSL)
  Notify,              // step 4: PREPARE_SLUMBER failed, the legacy BOOT_SLUMBER OOB failed, or RPMH_POWER_STATE was not 0xf
  CxBusy,              // step 5: GPU_CX_BUSY_STATUS bit 30 stayed set (KGSL)
};
const char* slumber_step_name(SlumberStep step);

struct SlumberReport {
  SlumberStep failed = SlumberStep::None;   // the step that sent the sequence to forced off (None: the orderly path ran to the end)
  bool forced = false;                      // forced_off() ran instead of steps 4-6 (or after step 5)
  ForcedOffReport forced_off{};
  HfiResult hfi = HfiResult::Ok;            // PREPARE_SLUMBER's result (HFI v2)
  OobStatus oob = OobStatus::Ok;            // the failed OOB handshake, if any
  uint32_t power_state = 0;                 // legacy: RPMH_POWER_STATE after the handshake
  uint32_t cx_busy_status2 = 0;             // step 5 timeout: GPU_CX_BUSY_STATUS2 for the log (KGSL)
  HaltReport halt{};
  bool sptprac_disabled = false;            // legacy chips at ACTIVE: SPTPRAC was switched off by the host
  bool perf_counter_released = false;
  RpmhStatus rsc = RpmhStatus::Ok;          // the RSC stop of step 6
  // The GMU is stopped either way; true when it stopped the orderly way.
  bool ok() const { return failed == SlumberStep::None; }
};
// Section 15.5 "slumber", with KGSL's fallbacks. The perf-counter OOB holders are forgotten (the firmware has no request after the stop); the
// GMU instance sets it again at the next GPU init if system profiling is still active.
SlumberReport slumber(const GmuControl& control, const SlumberInput& input);

}  // namespace hardware::adreno_gmu
