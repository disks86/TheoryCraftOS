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

// Render C6 and power gating (docs/Hardware/Intel/Xe2Xe3.md 15.2), the full GT reset of 15.4 step 3, and the function-level reset the
// driver triggers itself (15.5).
//
// RC6 normally belongs to the GuC (action 0x3004, mode 1). IXe2GucRc is that request; the GuC part (IntelUc's UcSlpc::setup_gucrc) sits
// behind it. Taking RC6 back (before a reset, a suspend or unload) and the manual enable without GuC power control are plain MMIO here.
//
// Per-GT registers (RC_CONTROL, RC_STATE, the hysteresis registers, POWERGATE_ENABLE, POWERGATE_DOMAIN_STATUS, GDRST) are written at the
// GT's own offset (the media GT adds 0x380000, 6.1); GT_CORE_STATUS, the residency counters and the G-unit registers are not per GT.
//
// Not for interrupt context (the resets poll for up to 3 s). The caller holds the GT forcewake domain for the per-GT registers.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"

namespace hardware::intel_xe2 {

// --- 15.2 RC6

// The GuC power-conservation request (action 0x3004): `firmware` true gives RC6 to the GuC (mode 1), false takes it back (mode 0).
class IXe2GucRc {
 public:
  [[nodiscard]] virtual bool setup_gucrc(bool firmware) = 0;

 protected:
  ~IXe2GucRc() = default;
};

inline constexpr uint32_t kRc6IdleHysteresis = 0x3B9ACA;
inline constexpr uint32_t kRc6ManualControl = (1u << 31) | (1u << 28) | (1u << 18);   // HW enable, timeout mode, RC6 enable
inline constexpr uint32_t kPowergateIdleHysteresis = 25;                              // units of 1.28 us
inline constexpr uint64_t kResidencyUnitPs = 1'280'000;                               // 1.28 us

enum class Rc6Status : uint8_t { Ok, GucRefused };
// Gives RC6 to the GuC.
[[nodiscard]] Rc6Status rc6_to_guc(IXe2GucRc& guc);
// Takes RC6 back: the GuC request with mode 0 (when `guc` is not null: the GuC is running), then RC_CONTROL = 0 and RC_STATE = 0. The
// registers are written whatever the GuC answered; GucRefused reports its answer.
[[nodiscard]] Rc6Status rc6_take_back(IntelXe2Mmio& mmio, Gt gt, IXe2GucRc* guc);
// Without GuC power control: the idle hysteresis, then RC_CONTROL bits 31, 28 and 18.
void rc6_enable_manual(IntelXe2Mmio& mmio, Gt gt);

enum class CState : uint8_t { C0, C6, Other };
// The GT's C-state: GT_CORE_STATUS bits 2:0 for the primary GT; the media GT's own copy in MTL_MIRROR_TARGET_WP1 (0x380C60) bits 12:9
// (15.1), read with the same encoding.
CState read_c_state(IntelXe2Mmio& mmio, Gt gt);
// The residency counter (GT_GFX_RC6 for the primary GT, MTL_MEDIA_MC6 for the media GT) in nanoseconds.
uint64_t read_residency_ns(IntelXe2Mmio& mmio, Gt gt);
constexpr uint64_t residency_ns(uint32_t counter) { return uint64_t{counter} * kResidencyUnitPs / 1000u; }

// --- 15.2 power gating

// The POWERGATE_ENABLE value of a GT: render on the primary GT; media when the GT has a video engine (vcs or vecs); the HCP (3 + 2n)
// and MFX/VDEnc (4 + 2n) gates of every vcs n present, except vcs0 and vcs2 under workaround 14020316580 (media 13.01).
uint32_t powergate_enable_value(Gt gt, EngineMask engines, bool wa_14020316580);
// After the firmware is up. Without GuC power control, the media and render idle hysteresis (25) are written first.
void powergate_enable(IntelXe2Mmio& mmio, Gt gt, EngineMask engines, bool wa_14020316580, bool guc_power_control);
// Before a GT reset or a suspend.
void powergate_disable(IntelXe2Mmio& mmio, Gt gt);

struct PowergateStatus {
  bool render = false;
  bool media_slice[4] = {};
  bool gsc = false;
};
PowergateStatus decode_powergate_status(uint32_t value);
PowergateStatus read_powergate_status(IntelXe2Mmio& mmio, Gt gt);

// --- 15.4 step 3: the full GT reset

inline constexpr uint64_t kGtResetTimeoutUs = 5'000;
enum class GtResetStatus : uint8_t { Ok, Timeout, Dead };
// GDRST bit 0 (GRDOM_FULL), then its poll with the 5 ms time-out. The caller holds every forcewake domain of the GT and has stopped the
// scheduler, the GuC communication, power gating and GuC RC6 (steps 1 and 2).
[[nodiscard]] GtResetStatus gt_full_reset(IntelXe2Mmio& mmio, driver::ITimeSource& time, Gt gt);

// --- 15.5: function-level reset

inline constexpr uint64_t kFlrTimeoutUs = 3'000'000;
enum class FlrStatus : uint8_t {
  Ok,
  Forbidden,       // GU_CNTL_PROTECTED bit 31: the firmware does not allow it (skipped)
  StillRunning,    // a previous reset did not end within 3 s (step 2)
  Timeout,         // the reset bit did not clear within 3 s (step 5)
  NoCompletion,    // GU_DEBUG bit 31 did not come within 3 s (step 6)
  Dead,            // the device reads all-ones
};
const char* flr_status_name(FlrStatus status);
[[nodiscard]] FlrStatus function_level_reset(IntelXe2Mmio& mmio, driver::ITimeSource& time);

}  // namespace hardware::intel_xe2
