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

// Display C-states (docs/Hardware/Intel/DisplaySkylakeAndLater.md 15.2): what DC_STATE_EN (0x45504) may hold per platform, the
// rewrite loop every write goes through, the DC5/DC6/DC3CO enable and disable sequences, DC9, the choice of the target state, and the
// "DC off" pseudo power well with its delayed re-allow.
//
//   write:    DC_STATE_EN = value, then read it back until 6 consecutive reads match (ignoring the read-only bits 10, 11 and 29),
//             writing again (and starting the count over) on every mismatch, at most 100 rewrites
//   DC5:      DMC loaded, PG2 (version 12: PG3) off; Skylake class: Wa #1183 (SKL_SELECT_ALTERNATE_DC_EXIT); version 20+: wakelock;
//             write; tell PSR
//   DC6:      as DC5, and the utility pin not in PWM mode
//   disable:  wakelock (20+), write [1:0] = 0; unless the old state was DC3CO, check what the DMC restored (hooks)
//   DC9:      Broxton/Gemini Lake reset the PPS first; DC5/DC6 must be off; write bit 3. Disable: clear it, BXT/GLK unlock the PPS
//
// Everything that belongs to other parts of the display (the CD clock and DBUF check after a DC exit, combo PHY re-initialisation, PSR,
// the panel power sequencers) goes through IDcStateHooks. Not synchronised: the owner (IntelDisplaySklPowerWells, which holds its
// mutex around every call) serialises access. The waits may sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWakelock.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] DcStatus : uint8_t {
  Ok,
  NotSupported,        // the platform's register may not hold that state (15.2 table), or DC3CO below version 35
  DmcNotLoaded,        // DC5/DC6/DC3CO need the DMC program (8.4)
  PowerGateOn,         // PG2 (version 12: PG3) is on: the DMC would refuse DC5 entry
  UtilityPinPwm,       // the backlight PWM runs through the utility pin: DC6 is blocked
  DeepStateOn,         // DC9 requested while DC5/DC6/DC3CO are allowed
  WriteDidNotStick,    // the rewrite loop ended with a value that differs from the one written
  Wakelock,            // the DMC wakelock did not acknowledge
  RestoreMismatch,     // after a DC exit the CD clock, DBUF or PHY state is not what the driver programmed (the hook said so)
  DeviceNotAnswering,  // DC_STATE_EN read all-ones
};
const char* dc_status_name(DcStatus status);

enum class DcTarget : uint8_t { None, Dc5, Dc6, Dc3co };

// What a platform's DC_STATE_EN may hold and the default limit (15.2 table).
struct DcCaps {
  bool dc5 = false, dc6 = false, dc3co = false, dc9 = false;   // the register may hold it
  uint8_t default_level = 0;                                   // 1 DC5, 2 DC6, 3 DC3CO + DC5, 4 DC3CO + DC6
};
[[nodiscard]] DcCaps dc_caps(const DisplayInfo& info);

// The states allowed at `level` (0: none; 1-4 as in the table; DC9 always where it exists), cut to what the register may hold. Encoding of
// the mask: bit 3 (kDc9) DC9; bit 4 + v the value v of DC_STATE_EN [1:0] (5: DC5, 6: DC6, 7: DC3CO).
[[nodiscard]] uint32_t dc_allowed_mask(const DisplayInfo& info, uint8_t level);

// What "choosing the target" (15.2) looks at.
struct DcTargetInputs {
  uint8_t active_pipes = 0;     // bit per pipe
  bool edp = false;             // the only active output is eDP
  uint8_t pipe = 0;             // that output's pipe and port (Port index)
  uint8_t port = 0;
  bool joiner = false;
  bool psr2_deep_sleep = false;
  bool dc3co_trigger = false;   // ALPM LOBF, Panel Replay with an adaptive-sync SDP, or PSR2 selective update
  bool as_sdp_frame_skip = false;
};
// The deepest state of DC6, DC5, DC3CO, none that `allowed_mask` permits; DC3CO instead of DC6/DC5 when the inputs qualify. DC3CO is
// chosen only on version 35 (the reference's rule; on 12-13 the register encoding is unverified, see the status file).
[[nodiscard]] DcTarget dc_choose_target(const DisplayInfo& info, uint32_t allowed_mask, const DcTargetInputs& in);

// The early-exit line of the DC3CO allow sequence: ceil(200 µs / line time) + 1, for TRANS_EXITLINE [12:0]. 0 for a line time of 0.
[[nodiscard]] constexpr uint32_t dc3co_exit_line(uint32_t line_time_ns) {
  return line_time_ns == 0 ? 0u : (200'000u + line_time_ns - 1u) / line_time_ns + 1u;
}

class IDcStateHooks {
 public:
  // Disable step 3, after a DC5/DC6 exit: true when the CD clock and the DBUF slices are what the driver programmed and (Broxton/Gemini
  // Lake) the DPIO PHYs are still initialised. Version 11+: it also re-runs combo PHY initialisation for every PHY except A.
  virtual bool verify_after_dc_exit() = 0;
  // DC5/DC6 became possible (true) or not (false): PSR adapts its idle frames.
  virtual void psr_dc_possible(bool possible) = 0;
  // Broxton/Gemini Lake: reset every panel power sequencer state before DC9 / unlock the PPS registers after it.
  virtual void pps_reset_all() = 0;
  virtual void pps_unlock() = 0;

 protected:
  ~IDcStateHooks() = default;
};

class IntelDisplaySklDcStates {
 public:
  static constexpr uint32_t kReadOnlyBits = (1u << 10) | (1u << 11) | (1u << 29);
  static constexpr uint32_t kStateMask = 3u, kDc9 = 1u << 3;
  static constexpr uint32_t kMatchingReads = 6, kMaxRewrites = 100;
  static constexpr uint64_t kDc6AllowDelayUs = 17'000, kDc3coAllowDelayUs = 1'000, kDc3coExitUs = 200;

  // `raw`: the register space without the wakelock wrapper. `level` limits the allowed states (as dc_allowed_mask); pass
  // dc_caps(info).default_level for the default.
  IntelDisplaySklDcStates(driver::IRegisterSpace& raw, driver::ITimeSource& time, const DisplayInfo& info, IntelDisplaySklWakelock& wakelock,
                          IDcStateHooks& hooks, uint8_t level);

  uint32_t allowed_mask() const { return allowed_; }
  // Reads what DC_STATE_EN holds now ([1:0] and bit 3) as the last written state (driver load, resume). DeviceNotAnswering on all-ones.
  [[nodiscard]] DcStatus sync();
  // The DMC program is loaded (8.4) / was lost (DC9, reset). DC5/DC6/DC3CO need it.
  void set_dmc_loaded(bool loaded) { dmc_loaded_ = loaded; }
  bool dmc_loaded() const { return dmc_loaded_; }
  // The state the DC-off well re-allows when its last user goes away (15.2 "choosing the target"). Cut to the allowed mask.
  void set_target(DcTarget target);
  DcTarget target() const { return target_; }
  // What was last written ([1:0] and bit 3).
  uint32_t current() const { return saved_; }
  // How often DC_STATE_EN held something else than the driver last wrote (the DMC ignored a request).
  uint32_t mismatches() const { return mismatches_; }

  // The rewrite loop for DC_STATE_EN: [1:0] and bit 3 take `state`, every other writable bit keeps its value.
  [[nodiscard]] DcStatus set_state(uint32_t state);

  [[nodiscard]] DcStatus enable_dc5();
  [[nodiscard]] DcStatus enable_dc6();
  [[nodiscard]] DcStatus enable_dc3co();
  // DC states off (the DC-off well on). Takes the wakelock around the write, then checks the restored state through the hooks.
  [[nodiscard]] DcStatus disable();
  [[nodiscard]] DcStatus enable_dc9();
  [[nodiscard]] DcStatus disable_dc9();

  // The DC-off pseudo well. on(): DC states off at once (cancels a pending re-allow). off(): the target state is allowed again after
  // 17 ms (DC6/DC5) or 1 ms (DC3CO); run_pending() does it when the time has come.
  [[nodiscard]] DcStatus well_on();
  void well_off();
  bool allow_pending() const { return pending_; }
  // Allows the target if a re-allow is due. *due_in_us (if given) gets the time left when it is not due yet (0 when nothing is pending).
  [[nodiscard]] DcStatus run_pending(uint64_t* due_in_us = nullptr);
  // Allows the target state now (no delay): DC5, DC6 or DC3CO by target(), nothing for None or without the DMC.
  [[nodiscard]] DcStatus allow_target();

  // DC3CO allow (PRM) step 3: TRANS_EXITLINE of `transcoder` = EXITLINE_ENABLE | exit line; `enable` false clears it.
  [[nodiscard]] bool program_exit_line(uint8_t transcoder, uint32_t line_time_ns, bool enable);

 private:
  [[nodiscard]] DcStatus enable_dc(uint32_t value);
  bool power_gate_on() const;

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IntelDisplaySklWakelock& wakelock_;
  IDcStateHooks& hooks_;
  uint32_t allowed_ = 0;
  uint32_t saved_ = 0;
  uint32_t mismatches_ = 0;
  DcTarget target_ = DcTarget::None;
  bool dmc_loaded_ = false;
  bool pending_ = false;
  uint64_t pending_at_us_ = 0;
};

}  // namespace hardware::intel_display_skl
