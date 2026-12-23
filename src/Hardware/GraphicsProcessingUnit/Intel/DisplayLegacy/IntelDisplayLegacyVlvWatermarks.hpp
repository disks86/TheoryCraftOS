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

// Valleyview and Cherryview display FIFO watermarks (docs/Hardware/Intel/DisplayLegacy.md section 12.19 "Valleyview, Cherryview" and
// 15.3): the FIFO split between the primary plane and the two sprites of each pipe (DSPARB), the plane, cursor and self-refresh values
// of the PM2 level and, on Cherryview, the PM5 and DDR DVFS levels, the drain latencies, the register writes, and the Cherryview level
// transitions through the Punit (DDR DVFS in DDR_SETUP2, PM5 in DSPSSPM) around CxSR.
//
// compute_vlv_watermarks() is pure. write_vlv_watermarks() programs the values; apply_vlv_watermarks() runs the whole transition:
// lower the power levels the new values do not allow, wait a vblank if CxSR went off, write, raise the levels they allow.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

struct VlvPlane {
  bool enabled = false;
  uint32_t width = 0;    // source width in pixels
  uint8_t cpp = 4;
};

struct VlvPipe {
  bool active = false;
  uint32_t pixel_rate_khz = 0;
  uint32_t htotal = 0;
  VlvPlane primary, sprite0, sprite1, cursor;
};

enum class VlvLevel : uint8_t { Pm2, Pm5, DdrDvfs };

namespace vlv_wm {
inline constexpr uint16_t kFifoSize = 511;      // entries per pipe for the primary and the two sprites
inline constexpr uint16_t kCursorFifo = 63;
inline constexpr uint16_t kMaxPlaneWm = 511;
inline constexpr uint32_t kCachelineBytes = 64;
inline constexpr uint32_t kDrainLatency = 0x82;  // DDL_PRECISION_HIGH | 2, per plane
// Latency of each level in 0.1 us: PM2 3 us, PM5 12 us, DDR DVFS 33 us.
inline constexpr uint32_t kLatency01us[3] = {30, 120, 330};
inline constexpr uint64_t kDdrAckTimeoutUs = 3000;
inline constexpr uint64_t kDdrAckPollUs = 100;
// The levels a platform has (Valleyview PM2 only).
[[nodiscard]] uint8_t levels(Platform platform);
// ceil(method2 / 64) at the level's latency; 0 for a disabled plane.
[[nodiscard]] uint32_t plane_wm(const VlvPipe& pipe, const VlvPlane& plane, VlvLevel level);
// The self-refresh FIFO: pipes * 512 - 1.
[[nodiscard]] uint16_t sr_fifo(Platform platform);
}  // namespace vlv_wm

struct VlvFifoSplit {
  uint16_t primary = vlv_wm::kFifoSize, sprite0 = 0, sprite1 = 0;
};
// The split of one pipe's 511 entries (12.19): in proportion to clock * cpp of the enabled planes, sprite 0 one entry when only sprite 1
// is enabled, the remainder spread over the enabled planes; everything to the primary when no plane is enabled.
[[nodiscard]] VlvFifoSplit vlv_fifo_split(const VlvPipe& pipe);

struct VlvPipeWatermarks {
  // Register values: the free FIFO entries at which a request starts (fifo - wm).
  uint16_t primary = 0, sprite0 = 0, sprite1 = 0, cursor = 0;
};

struct VlvWatermarks {
  VlvFifoSplit fifo[3];
  VlvPipeWatermarks pipe[3];
  uint16_t sr_plane = 0;       // register value (self-refresh FIFO - wm), 11 bits
  uint16_t sr_cursor = 0;      // register value (63 - wm)
  VlvLevel level = VlvLevel::Pm2;
  bool cxsr = false;           // one active pipe (not C), one plane besides the cursor, and every value fits
  bool pm5 = false;            // Cherryview: the PM5 level fits on the one active pipe
  bool ddr_dvfs = false;       // Cherryview: the DDR DVFS level fits on the one active pipe
  bool overflow = false;       // a PM2 value did not fit its FIFO and was clamped (the mode should be refused)
};

// Empty for a platform other than Valleyview/Cherryview or more pipes than it has.
[[nodiscard]] Optional<VlvWatermarks> compute_vlv_watermarks(Platform platform, ArrayView<const VlvPipe> pipes);

// Writes DSPARB/DSPARB2/DSPARB3 (the sprite start offsets of every pipe), VLV_DDL, zeroes DSPHOWM, DSPHOWM1, DSPFW4, DSPFW5, DSPFW6,
// then DSPFW1, DSPFW2, DSPFW3, DSPFW7 (Valleyview) or DSPFW7_CHV/DSPFW8_CHV/DSPFW9_CHV (Cherryview), and DSPHOWM with the high bits.
// The power levels are not changed. WrongPlatform elsewhere.
[[nodiscard]] DisplayStatus write_vlv_watermarks(const DisplayIo& io, const VlvWatermarks& watermarks);

struct VlvPowerState {
  bool cxsr = false;
  bool pm5 = false;        // Cherryview DSPSSPM DSP_MAXFIFO_PM5_ENABLE
  bool ddr_dvfs = false;   // Cherryview: DDR_SETUP2 FORCE_DDR_HIGH_FREQ clear
};
// Valleyview reads only CxSR (no sideband needed). Cherryview: NoSideband without a sideband, SidebandFailed when the Punit fails.
[[nodiscard]] DisplayStatus read_vlv_power_state(const DisplayIo& io, VlvPowerState* state);
// Cherryview DDR DVFS (12.19): disable = FORCE_DDR_HIGH_FREQ set, FORCE_DDR_LOW_FREQ clear, FORCE_DDR_FREQ_REQ_ACK set, then wait up to
// 3 ms for the ACK bit to clear; enable = FORCE_DDR_HIGH_FREQ clear with the ACK bit, same wait. Timeout when the ACK stays.
[[nodiscard]] DisplayStatus chv_set_ddr_dvfs(const DisplayIo& io, bool enable);
[[nodiscard]] DisplayStatus chv_set_pm5(const DisplayIo& io, bool enable);

class IVblankWaiter {
 public:
  // Waits for the next vblank of the active pipes (section 15.3: after CxSR is turned off and before a FIFO shrinks).
  virtual void wait_vblank() = 0;

 protected:
  constexpr IVblankWaiter() = default;
  ~IVblankWaiter() = default;
};

// The whole transition of 12.19: DDR DVFS off, PM5 off, CxSR off where the new values do not allow them (a vblank wait through
// `vblank` after CxSR went off; without a waiter WrongState is returned and nothing is written), the values, then CxSR, PM5, DDR DVFS on
// where allowed. `state` (optional) receives the levels in force afterwards.
[[nodiscard]] DisplayStatus apply_vlv_watermarks(const DisplayIo& io, const VlvWatermarks& watermarks, IVblankWaiter* vblank,
                                                 VlvPowerState* state = nullptr);

}  // namespace hardware::intel_display_legacy
