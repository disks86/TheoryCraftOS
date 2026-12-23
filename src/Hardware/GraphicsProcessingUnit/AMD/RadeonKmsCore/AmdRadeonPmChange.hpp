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

// The clock change of the "profile" and "dynpm" power-management methods (docs/Hardware/AMD/RadeonKmsCore.md 15.2, "Changing
// clocks"), and the dynpm decisions (15.2 "dynpm"): idle rings and no CPU access to VRAM, vertical-blank interrupts held and a wait
// for the blank (dynpm only inside it), the clamp to the BIOS defaults, the voltage/misc step before or after the engine clock by
// direction, the memory clock where the family can change it, the Barts-to-Cayman multi-head memory clock rule, the watermarks; and the
// dynpm state machine (100 ms ticks counting pending fences, the planned up- or downclock acted on after 200 ms, paused with more than
// one active CRTC, the minimum state with none).
//
// The family's clock and voltage writes, the fence counting and the vertical-blank queries are IAmdRadeonPmHooks.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPmProfile.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_radeon {

namespace pm_change {
inline constexpr uint64_t kVblankWaitUs = 200'000;
inline constexpr uint64_t kDynpmTickUs = 100'000;
inline constexpr uint64_t kReclockDelayUs = 200'000;
inline constexpr uint32_t kUpclockFences = 3;
}  // namespace pm_change

enum class PmMethod : uint8_t { Profile, Dynpm };

class IAmdRadeonPmHooks {
 public:
  // Step 1: every fence of every ring signalled (false: a ring did not go idle; nothing is changed), then no CPU mapping of VRAM.
  [[nodiscard]] virtual bool wait_rings_idle() = 0;
  virtual void unmap_vram() = 0;
  // Step 2: vertical-blank interrupts held on (and released) for the CRTCs of `crtc_mask`; a wait for the next blank on them (false:
  // none came within `timeout_us`); whether one of them is inside its blank now.
  virtual void vblank_hold(uint32_t crtc_mask, bool hold) = 0;
  [[nodiscard]] virtual bool wait_vblank(uint32_t crtc_mask, uint64_t timeout_us) = 0;
  [[nodiscard]] virtual bool in_vblank(uint32_t crtc_mask) = 0;
  // Step 3: the state's voltage and other settings, the engine clock, the memory clock (10 kHz units).
  virtual void set_voltage_misc(uint32_t state, uint32_t mode) = 0;
  [[nodiscard]] virtual bool set_engine_clock(uint32_t clock) = 0;
  [[nodiscard]] virtual bool set_memory_clock(uint32_t clock) = 0;
  // Step 5: the display watermarks.
  virtual void bandwidth_update() = 0;

 protected:
  IAmdRadeonPmHooks() = default;
  ~IAmdRadeonPmHooks() = default;
};

struct PmClockState {
  uint32_t engine = 0, memory = 0;   // 10 kHz
  uint32_t state = 0, mode = 0;      // the BIOS power state and clock mode
};

struct PmChangeRequest {
  PmMethod method = PmMethod::Profile;
  PmClockState target;                       // the requested state's clocks
  PmProfileIndex profile = PmProfileIndex::Default;   // the profile method's profile
  uint32_t high_mh_memory = 0;               // the memory clock of the high multi-head profile (step 4)
  uint32_t crtc_mask = 0;                    // the active CRTCs
};

struct PmChangeLimits {
  uint32_t default_engine = 0, default_memory = 0;   // the BIOS defaults
  bool memory_clock_changeable = true;               // the family can change the memory clock
  bool mc_firmware = false;                          // memory-controller firmware loaded (Barts to Cayman)
};

enum class PmChangeStatus : uint8_t {
  Ok,
  Unchanged,       // the clamped clocks are the current ones and the state is the same
  RingsBusy,       // step 1 failed: nothing changed
  NotInVblank,     // dynpm: outside the vertical blank, nothing changed
  EngineFailed,
  MemoryFailed,
};
const char* pm_change_status_name(PmChangeStatus status);

// Steps 3 and 4 without the hardware: the clocks to program.
PmClockState pm_clamp_target(const AmdRadeonChip& chip, const PmChangeRequest& request, const PmChangeLimits& limits);

// Steps 1 to 5. `*current` is updated with what was programmed (also partly, on a clock failure).
[[nodiscard]] PmChangeStatus pm_change_clocks(const AmdRadeonChip& chip, IAmdRadeonPmHooks& hooks, const PmChangeRequest& request,
                                              const PmChangeLimits& limits, PmClockState* current);

// 15.2: after resume, and when DPM fails to start, Barts to Cayman with MC firmware program the default core voltage, memory-interface
// voltage, engine clock and memory clock explicitly (the family writes them; this says when).
bool pm_restore_btc_defaults(const AmdRadeonChip& chip, bool mc_firmware);

enum class DynpmState : uint8_t { Disabled, Minimum, Paused, Active };
enum class DynpmAction : uint8_t { None, Minimum, Downclock, Upclock, Default };

// The dynpm decisions. Times in microseconds. Thread-safe (one mutex).
class AmdRadeonDynpm {
 public:
  // The CRTC count changed (and at start): more than one pauses dynpm and asks for the default clocks, none asks for the minimum,
  // one (re)starts it with an upclock. Returns the action to apply now.
  [[nodiscard]] DynpmAction set_active_crtcs(uint32_t active, uint64_t now_us);
  // The 100 ms tick: `pending_fences` on all rings; `can_upclock`/`can_downclock` whether a higher/lower state exists. Returns the action
  // to take now (None until a planned action is 200 ms old).
  [[nodiscard]] DynpmAction tick(uint64_t now_us, uint32_t pending_fences, bool can_upclock, bool can_downclock);
  void disable();
  DynpmState state() const;
  DynpmAction planned() const;

 private:
  mutable kernel::Mutex lock_;
  DynpmState state_ = DynpmState::Disabled;
  DynpmAction planned_ = DynpmAction::None;
  uint64_t deadline_us_ = 0;
};

}  // namespace hardware::amd_radeon
