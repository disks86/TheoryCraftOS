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

// System suspend and resume, runtime suspend and resume with DC9, the FIFO underrun reaction and the full display reset
// (docs/Hardware/Intel/DisplaySkylakeAndLater.md 15.3 and 15.6):
//
//   suspend()          outputs off, DMC/PSR work flushed, interrupts and hot-plug off, Type-C early disconnect; the core kept as it
//                      is (S0ix, DC9 not allowed, DMC loaded: the DMC keeps it in DC6) or uninitialised (7.1 reverse) and then DC9
//                      (version 11+ and Broxton/Gemini Lake) with Wa_14010685332's SBCLK_RUN_REFCLK_DIS first
//   resume()           Wa_14010685332 cleared, DC9 off, the wells the firmware left on without a user off (sanitize), the core
//                      initialised again with the DMC reload, interrupts and hot-plug (with the live-state check), the outputs
//                      restored by a full mode set
//   runtime_suspend()  the core uninitialised and DC9, hot-plug polling unless the device wakes with PME, the OpRegion told "D1"
//   runtime_resume()   DC9 off, the core initialised, DC6 (or DC5) allowed again with the DMC, interrupts and polling back
//   fifo_underrun()    15.6 step 1 for the caller's IDisplayInterruptSink: FBC on that pipe off until the next mode set
//   display_reset()    15.6: outputs off, the core (7.1), clock gating (15.5), hot-plug and interrupts, Wa_14022081154 on version
//                      30, the saved state restored by a full mode set
//
// The output-level steps (atomic commits, hot-plug, Type-C flows, the OpRegion, C10 PLLs) belong to the layers above and are reached
// through ISuspendHooks. The transitions are not synchronised: the PM core calls one at a time. fifo_underrun() comes from the interrupt
// layer's thread half at any time: its counters are atomic and the FBC instance has its own lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklClockGating.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDcStates.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklFbc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPowerWells.hpp"

namespace hardware::intel_display_skl {

class ISuspendHooks {
 public:
  virtual void disable_outputs() = 0;              // an atomic commit that turns every pipe off
  virtual void flush_work() = 0;                   // pending DMC and PSR work
  virtual void interrupts_off() = 0;               // hot-plug detection and the display interrupts
  // HOTPLUG_CTL and the interrupt registers first, then the live state of every port (Type-C: the DFLEXDP registers), processing
  // what was missed (15.3, TGL PRM).
  virtual void interrupts_on() = 0;
  virtual void type_c_early_disconnect() = 0;      // abort a Type-C connect in progress, early disconnect of every connected port
  [[nodiscard]] virtual bool restore_outputs() = 0;  // a full mode set from the saved state
  virtual void hotplug_polling(bool on) = 0;       // every hot-plug connector polled every 10 s instead of interrupts
  virtual void opregion_adapter_state(bool runtime_suspended) = 0;   // "D1" at runtime suspend, D0 at resume (8.6)
  // Wa_14022081154 (16.2): every C10 PHY whose PLL is off has it enabled with the eDP RBR 4-lane state and disabled again (12.6.5).
  [[nodiscard]] virtual bool c10_pll_sanitize() = 0;

 protected:
  ISuspendHooks() = default;
  ~ISuspendHooks() = default;
};

struct SuspendOptions {
  bool s0ix = false;          // the platform suspends to S0ix (suspend-to-idle)
  bool dc9_allowed = true;    // DC9 may be used for this suspend
};

enum class [[nodiscard]] SuspendStatus : uint8_t { Ok, WrongState, Core, Dc9, PowerWells, Outputs, C10Pll, DeviceNotAnswering };
const char* suspend_status_name(SuspendStatus status);

struct SuspendParts {
  IntelDisplaySklCore& core;
  IntelDisplaySklDcStates& dc;
  IntelDisplaySklPowerWells& wells;
  IntelDisplaySklClockGating& gating;
};

class IntelDisplaySklSuspend {
 public:
  IntelDisplaySklSuspend(driver::IRegisterSpace& registers, const DisplayInfo& info, PchType pch, const SuspendParts& parts, ISuspendHooks& hooks)
      : r_(registers), info_(info), pch_(pch), p_(parts), hooks_(hooks) {}

  [[nodiscard]] SuspendStatus suspend(const SuspendOptions& options);
  // `init` is the core initialisation of 7.1 (resume is set here). The core status that failed, if one did, goes to *core_status.
  [[nodiscard]] SuspendStatus resume(const CoreInitOptions& init, CoreStatus* core_status = nullptr);
  // `pme_wakes`: the PCI device can wake the system with PME, so hot-plug interrupts may stay.
  [[nodiscard]] SuspendStatus runtime_suspend(bool pme_wakes);
  [[nodiscard]] SuspendStatus runtime_resume(const CoreInitOptions& init, CoreStatus* core_status = nullptr);
  [[nodiscard]] SuspendStatus display_reset(const CoreInitOptions& init, CoreStatus* core_status = nullptr);
  // 15.6 step 1 (after the interrupt layer masked the pipe's reporting): `fbc` is the pipe's FBC instance, or null.
  void fifo_underrun(uint8_t pipe, IntelDisplaySklFbc* fbc);
  uint32_t underruns(uint8_t pipe) const { return pipe < 4 ? __atomic_load_n(&underruns_[pipe], __ATOMIC_RELAXED) : 0; }

  bool suspended() const { return state_ != State::Running; }
  bool core_kept() const { return core_kept_; }
  bool in_dc9() const { return in_dc9_; }

 private:
  enum class State : uint8_t { Running, Suspended, RuntimeSuspended };
  [[nodiscard]] bool dc9_supported() const;
  [[nodiscard]] SuspendStatus enter_dc9();
  [[nodiscard]] SuspendStatus leave_dc9();
  [[nodiscard]] SuspendStatus uninit_core();
  [[nodiscard]] SuspendStatus init_core(const CoreInitOptions& init, CoreStatus* core_status);
  [[nodiscard]] bool refclk_workaround() const;

  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  PchType pch_;
  SuspendParts p_;
  ISuspendHooks& hooks_;
  State state_ = State::Running;
  bool core_kept_ = false, in_dc9_ = false, polling_ = false;
  uint32_t underruns_[4] = {};   // atomic accesses only
};

}  // namespace hardware::intel_display_skl
