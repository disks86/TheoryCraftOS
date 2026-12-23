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

// A pixel valve (docs/Hardware/Broadcom/Vc4Display.md sections 5, 12.3, 12.4, 12.6, 14): the timing generator between an HVS output and an encoder.
// It turns a display mode into the PV timing registers, starts and stops the video, and raises the vblank (VFP_START) interrupt.
// Not synchronized: the display device serializes the calls; handle_interrupt() touches only PV_INTSTAT.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"

namespace hardware::vc4_display {

// A display mode in the frame values DRM uses (the "crtc" per-field values are derived here).
struct DisplayMode {
  uint32_t clock_khz = 0;
  uint32_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint32_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  bool interlaced = false;
  bool double_clock = false;   // each pixel sent twice (pixel repetition)
  bool hsync_negative = false, vsync_negative = false;   // sync polarities (the HDMI encoder needs them; the pixel valve does not)
};
// The mode's vertical timings for one field: halved for an interlaced mode.
struct FieldTiming {
  uint32_t vdisplay, vsync_start, vsync_end, vtotal;
};
FieldTiming field_timing(const DisplayMode& mode);
// False for a mode whose values are not ordered (display <= sync start <= sync end <= total, non-zero display and total).
[[nodiscard]] bool mode_is_ordered(const DisplayMode& mode);

// The PV_CONTROL FORMAT this unit uses: DSIV_24 for DSI1, 24-bit otherwise (12.3 step 9).
uint32_t pv_format_for(Encoder encoder);
// The FIFO_LEVEL of 12.3 (bytes, up to 8 bits).
uint32_t fifo_level(Generation generation, const PixelValveInfo& pv, uint32_t pv_format);
// PV_CONTROL's FIFO_LEVEL and, on GEN5+, FIFO_LEVEL_HIGH for a level.
uint32_t fifo_level_bits(Generation generation, uint32_t level);

enum class PvStatus : uint8_t {
  Ok,
  BadMode,          // values out of order, zero, or a field too narrow for a value
  NoSuchEncoder,    // the pixel valve cannot drive that encoder
  Smi,              // SMI has no public source (status file): refused
};
const char* pv_status_name(PvStatus status);

inline constexpr uint64_t kVidenPollUs = 1000;
inline constexpr uint64_t kVidenPollIntervalUs = 10;
inline constexpr uint64_t kAfterVideoOffUs = 20000;

class PixelValve {
 public:
  PixelValve(driver::IRegisterSpace& regs, const ChipInfo& chip, const PixelValveInfo& info, driver::ITimeSource& time)
      : regs_(regs), chip_(chip), info_(info), time_(time) {}

  const PixelValveInfo& info() const { return info_; }

  // 12.3 steps 1 to 9. Nothing is written when the mode or the encoder is refused.
  [[nodiscard]] PvStatus configure(const DisplayMode& mode, Encoder encoder);
  // What configure() would answer, without writing anything (the CRTC checks a mode before it touches any block).
  [[nodiscard]] PvStatus check(const DisplayMode& mode, Encoder encoder) const;
  // 12.3 step 1 / 12.6 step 4: clear EN, then set FIFO_CLR.
  void reset();
  // 12.4 step 5.
  void enable();
  // 12.4 step 7.
  void video_on();
  // 12.6 steps 1 and 2: clear VIDEN, poll up to 1 ms for it to read 0, then wait 20 ms. False if VIDEN never cleared (the sequence continues anyway, as
  // in Linux).
  bool video_off();

  // 14: the vblank interrupt (VFP_START only).
  void enable_vblank();
  void disable_vblank();
  // Acknowledges VFP_START; true if it was pending.
  bool handle_interrupt();

  // Section 8 step 3: left running by the firmware on the HDMI encoder (EN, VIDEN, CLK_SELECT 0).
  bool running_for_handover();

 private:
  struct Plan;
  [[nodiscard]] PvStatus plan(const DisplayMode& mode, Encoder encoder, Plan& out) const;

  driver::IRegisterSpace& regs_;
  const ChipInfo& chip_;
  const PixelValveInfo& info_;
  driver::ITimeSource& time_;
};

}  // namespace hardware::vc4_display
