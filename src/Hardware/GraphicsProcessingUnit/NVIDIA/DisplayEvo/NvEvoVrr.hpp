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

// Variable refresh rate (docs/Hardware/Nvidia/DisplayEvo.md 12.19): the mode rules of 12.19.2 (the 110% rule, the G-SYNC raster, the
// minimum frame idle), the per-head methods of 12.19.1 and 12.19.4 (STALL_LOCK on 947d to 987d and c37d on, DISPLAY_RATE, MIN_FRAME_IDLE,
// the media-VRR RASTER_SIZE and _FRACTION, the cursor-immediate UPDATE with RELEASE_ELV), the DP Adaptive-Sync SDP (packet and its SF
// shared generic slot on c77d, the generic infoframe slot on ca7d), the DP MSA-ignore bit, the HDMI 2.1 VTEM (packet and the head
// infoframe methods of c87d on), and the vblank extension RM's pstate switch takes.
//
// The RM parts of 12.19.3 and 12.19.4 (the VRR display info, the pstate switch, the lightweight supervisor and the ELV block) are RM
// controls with no published register form; the caller makes them where RM runs. The core UPDATE of 10.2 always carries bit 0
// (RELEASE_ELV on NVDisplay), so nv_evo_core_update is step 4's update.
//
// Locking: the encoders are pure; NvEvoVrrPackets does read-modify-writes on the head's SF area and waits up to 2 s on GB202, so its owner
// serializes it with the HDMI code (NvEvoHdmi) that shares that area, from a context that can sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHead.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// ---- Mode rules (12.19.2) ----

// VRR is allowed for a mode whose refresh rate is at least 110% of the display's minimum. Rates in millihertz. False for a zero minimum.
constexpr bool nv_evo_vrr_mode_allowed(uint64_t refresh_mhz, uint64_t min_refresh_mhz) {
  return min_refresh_mhz != 0 && refresh_mhz * 10u >= min_refresh_mhz * 11u;
}
// A G-SYNC module display: two lines more of vertical total, blank start and blank end. BadArgument when the total would pass 16 bits.
[[nodiscard]] NvEvoStatus nv_evo_vrr_gsync_raster(NvEvoRaster& raster);

// HEAD_SET_MIN_FRAME_IDLE lines (NVDisplay, every mode set): leading = blank end + (active height - viewport out height) / 2 + the
// viewport's y adjust + 1, at least 2; trailing = total - leading - viewport out height. When that does not work out (a viewport taller
// than the active area, lines past the total, a field overflow) nvkms falls back to 2 and 1, and so does this.
struct NvEvoMinFrameIdle {
  uint32_t leading = 2, trailing = 1;
};
NvEvoMinFrameIdle nv_evo_min_frame_idle(const NvEvoRaster& raster, uint32_t viewport_out_height, int32_t viewport_y_adjust);

// The largest vblank extension in lines that RM's VRR pstate switch is given (12.19.3 step 3): (1 s / minimum refresh - frame time) /
// line time. 0 when the mode already runs at or below the minimum; BadArgument for a zero clock, total or minimum.
[[nodiscard]] NvEvoStatus nv_evo_vrr_max_vblank_extension(const NvEvoRaster& raster, uint64_t min_refresh_mhz, uint32_t& lines);

// ---- Methods (12.19.1, 12.19.4) ----

enum class NvEvoLockPinKind : uint8_t { None, Pin, InternalFlip, InternalScan };
struct NvEvoLockPin {
  NvEvoLockPinKind kind = NvEvoLockPinKind::None;
  uint8_t index = 0;   // pin 0 to 15; internal flip lock 0 to 1 (EVO) or 0 to 3; internal scan lock 0 to 3 (EVO) or 0 to 7
};
// The LOCK_PIN code: EVO none = UNSPECIFIED 0x10, pin i, scan lock 0x18 + i, flip lock 0x1e + i; NVDisplay none 0, pin 1 + i, flip lock
// 0x14 + i, scan lock 0x18 + i. BadArgument for an index the family has no code for.
[[nodiscard]] NvEvoStatus nv_evo_lock_pin_code(NvEvoFamily family, NvEvoLockPin pin, uint32_t& code);

struct NvEvoStallLock {
  bool enable = false;
  bool one_shot = true;
  NvEvoLockPin pin;
  bool line_lock = true;      // UNSTALL_MODE line lock; false: crash lock
  bool te_negative = false;   // NVDisplay TEPOLARITY negative-true
};
// HEAD_SET_STALL_LOCK: 947d to 987d at 0x568 + h*0x300, c37d on at 0x2034 + h*0x400 (c97d on h*0x800). Unsupported for classes without
// it (507d to 927d; NV04); BadArgument for a head, a pin, or TE polarity on EVO.
[[nodiscard]] NvEvoStatus nv_evo_stall_lock(const NvEvoChip& chip, uint32_t head, const NvEvoStallLock& lock, NvEvoMethodList& out);

// HEAD_SET_DISPLAY_RATE (c37d on): enable: one shot with MIN_REFRESH_INTERVAL = 1000000 / minimum refresh us (clamped to the 22-bit field)
// and MIN_REFRESH on unless the interval is 0; disable: continuous. Unsupported on EVO.
[[nodiscard]] NvEvoStatus nv_evo_display_rate(const NvEvoChip& chip, uint32_t head, bool vrr, uint64_t min_refresh_mhz, NvEvoMethodList& out);

// HEAD_SET_MIN_FRAME_IDLE (c37d on). BadArgument for lines wider than 15 bits.
[[nodiscard]] NvEvoStatus nv_evo_min_frame_idle_method(const NvEvoChip& chip, uint32_t head, const NvEvoMinFrameIdle& idle, NvEvoMethodList& out);

// One head's gaming-VRR state change of 12.19.4 step 3 (NVDisplay: STALL_LOCK then DISPLAY_RATE; EVO 947d to 987d: STALL_LOCK only, with
// LOCK_PIN UNSPECIFIED and line-lock unstall).
struct NvEvoVrrHead {
  bool active = false;
  uint64_t min_refresh_mhz = 0;
  NvEvoLockPin frame_lock_pin;     // the frame-lock pin when one is used
  bool frame_lock_crash = false;   // frame lock runs in crash-lock mode: unstall by crash lock
};
[[nodiscard]] NvEvoStatus nv_evo_vrr_head(const NvEvoChip& chip, uint32_t head, const NvEvoVrrHead& state, NvEvoMethodList& out);

// Media VRR (c87d on): HEAD_SET_RASTER_SIZE with the mode's width and the target vertical total (capped at the 15-bit field, fraction then
// 0) and HEAD_SET_RASTER_SIZE_FRACTION (16 bits). Unsupported before c87d.
[[nodiscard]] NvEvoStatus nv_evo_vrr_media_raster(const NvEvoChip& chip, uint32_t head, uint32_t width, uint32_t vtotal, uint32_t fraction,
                                                  NvEvoMethodList& out);

// The cursor-immediate (PIO) UPDATE that releases the stall after cursor motion (12.19.4): method 0x200 with RELEASE_ELV. c57a on (not
// c87a, c97a, whose UPDATE has no RELEASE_ELV); Unsupported otherwise.
struct NvEvoPioMethod {
  uint32_t offset = 0, data = 0;
};
[[nodiscard]] NvEvoStatus nv_evo_vrr_cursor_release(const NvEvoChip& chip, NvEvoPioMethod& out);
inline constexpr uint64_t kNvEvoVrrCursorTimeoutUs = 33'000;   // nvkms's cursor-motion timer before it releases the stall itself

// ---- DisplayPort Adaptive-Sync ----

enum class NvEvoAsFrameRateMode : uint8_t { VariableAvt = 0, FixedAvt = 1, FavtNotReached = 2, FavtReached = 3 };
struct NvEvoAdaptiveSyncSdp {
  NvEvoAsFrameRateMode mode = NvEvoAsFrameRateMode::VariableAvt;
  bool disable_sync_in_replay = false;
  bool rfb_update = false;
  uint32_t min_vtotal = 0;          // DB1/DB2
  uint32_t target_refresh = 0;      // 10 bits, FAVT only
  bool target_divider = false;
};
inline constexpr uint32_t kNvEvoAsSdpBytes = 13;   // HB0 to HB3 and DB0 to DB8
// The packet: header 00 22 02 09 (SDP ID, type, version 2, length 9), then DB0 to DB8. BadArgument for a vertical total above 16 bits, a
// target rate above 10 bits or a view shorter than 13 bytes.
[[nodiscard]] NvEvoStatus nv_evo_adaptive_sync_sdp(const NvEvoAdaptiveSyncSdp& sdp, ByteView out);
// Whether the chip sends the SDP (nvkms's class table: c77d, c97d and ca7d).
bool nv_evo_has_adaptive_sync_sdp(const NvEvoChip& chip);
// DPCD 0x107 (DOWNSPREAD_CTRL) bit 7 MSA_TIMING_PAR_IGNORE_EN, kept with the other bits. NoDevice when the AUX transfer fails.
[[nodiscard]] NvEvoStatus nv_evo_vrr_msa_ignore(IDpcdAux& aux, bool ignore);

// ---- HDMI 2.1 VRR (VTEM) ----

struct NvEvoVtem {
  bool enable = true;          // false: the disabling packet (end bit, data set length 0, VRR_EN 0, sent once)
  bool sync = false;           // PB1 bit 1, only when requested
  bool vfr = true;             // PB1 bit 2
  bool qms = false;            // quick media switching: M_CONST and QMS_EN instead of VRR_EN
  bool it_timing = false;      // with the base front porch and base refresh rate
  uint8_t base_vfront = 0;
  uint32_t base_refresh = 0;   // 10 bits
  bool hdmi21_rb = false;      // HDMI 2.1 (not 2.1a): metadata byte 2 bit 2 reduced blanking
};
inline constexpr uint32_t kNvEvoVtemDataBytes = 32;   // DB0 to DB31 of the head infoframe methods
// The payload DB0 to DB31 (PB1 in DB0; nvkms's 12 bytes, the rest 0). BadArgument for a base refresh above 10 bits or a short view.
[[nodiscard]] NvEvoStatus nv_evo_vtem(const NvEvoVtem& vtem, ByteView data);
// The head methods (c87d on): INFOFRAME_CTRL (EMP_OTHERS, vsync, every frame or once when disabling, MTD active), HEADER 7f c0 00 00, DATA0
// to DATA7. `data` is 32 bytes. Unsupported before c87d (the packet goes through RM's infoframe control there: status file).
[[nodiscard]] NvEvoStatus nv_evo_vtem_methods(const NvEvoChip& chip, uint32_t head, bool enable, ConstByteView data, NvEvoMethodList& out);

// ---- The SF-area packet slots ----

class NvEvoVrrPackets {
 public:
  static constexpr uint64_t kBusyTimeoutUs = 2'000'000, kPollUs = 100;
  static constexpr uint32_t kSfBase = 0x6f0000, kSfStride = 0x400;
  static constexpr uint32_t kAd102SdpSlot = 0;   // SF_SHARED_GENERIC slot "1" (register index 0)
  static constexpr uint32_t kGb202SdpSlot = 2;   // generic infoframe slot "3" (register index 2)

  NvEvoVrrPackets(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoChip& chip);

  // Sends `packet` (the 13 bytes of nv_evo_adaptive_sync_sdp) every frame at vsync on `head`, or stops it (empty packet). c77d: shared
  // generic slot 0 (disable, header, DB0 to DB31, then ENABLE | LOC vsync); ca7d: generic slot 2 with its busy wait (disable, wait, clear
  // SENT, data port slot 2 and 9 words, config 0, ENABLE | run always | LOC vsync | OFFSET 2). Unsupported on other chips (only the MSA bit
  // is set there); BadArgument for a head or a packet that is not 13 bytes; Timeout or DeviceLost from the GB202 busy wait.
  [[nodiscard]] NvEvoStatus adaptive_sync(uint32_t head, ConstByteView packet);

 private:
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvEvoChip chip_;
};

}  // namespace hardware::nv_evo
