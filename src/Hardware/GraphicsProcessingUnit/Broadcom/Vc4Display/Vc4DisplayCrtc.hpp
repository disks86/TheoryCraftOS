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

// One display CRTC: an HVS channel, the pixel valve behind its output and the encoder the pixel valve drives (docs/Hardware/Broadcom/Vc4Display.md
// sections 12.4 and 12.6), and the firmware handover of section 8 step 3. The steps of the HVS and the pixel valve are their classes'; this class only
// puts them and the encoder's steps in the documented order, and undoes what was done when a step fails.
//
// Not synchronized: the display device serializes calls (its lock is held around a commit). disable() sleeps (the 1 ms VIDEN poll and the 20 ms wait).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHvs.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayPixelValve.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_display {

// The encoder steps the CRTC calls (12.4, 12.6). HDMI implements every step; an encoder with nothing to do in a step returns true from it.
class ICrtcEncoder {
 public:
  virtual Encoder kind() const = 0;
  // 12.4 step 3 (HDMI: runtime reference, clocks, PHY, timings). On failure the encoder is left as before the call (no reference kept).
  [[nodiscard]] virtual bool pre_configure(const DisplayMode& mode) = 0;
  // 12.4 step 6 (HDMI: CSC, FIFO master).
  [[nodiscard]] virtual bool pre_enable(const DisplayMode& mode) = 0;
  // 12.4 step 8 (HDMI: video on, HDMI/DVI mode, infoframes, FIFO recentre).
  [[nodiscard]] virtual bool post_enable(const DisplayMode& mode) = 0;
  // 12.6 step 3.
  virtual void post_disable() = 0;
  // 12.6 step 6: drops the reference pre_configure() or take_over() took.
  virtual void power_down() = 0;
  // Section 8 step 3: powers the controller up (a runtime reference, and on BCM2711/2712 the clocks the running hardware uses) so that the disable path
  // can run on an output the firmware left running. False if it could not be powered; nothing is then held.
  [[nodiscard]] virtual bool take_over() = 0;

 protected:
  ICrtcEncoder() = default;
  ~ICrtcEncoder() = default;
};

enum class CrtcStatus : uint8_t {
  Ok,
  BadMode,             // the pixel valve refuses the mode or the encoder (PvStatus)
  HvsRefused,          // the HVS channel refuses the FIFO, the list head or the size
  EncoderConfigure,    // the encoder's pre-configure step failed
  EncoderEnable,       // the encoder's pre-enable step failed
  EncoderPostEnable,   // the encoder's post-enable step failed (the CRTC was disabled again)
  Busy,                // enable() on a running CRTC
};
const char* crtc_status_name(CrtcStatus status);

enum class Handover : uint8_t {
  NotHdmi,       // not one of the HDMI pixel valves of section 8 step 3: left alone
  NotRunning,    // EN, VIDEN or CLK_SELECT 0 not all set: nothing to do
  NoFifo,        // the muxes connect no FIFO to its output: left alone, as Linux does
  PowerFailed,   // the encoder could not be powered up: left running
  ShutDown,      // the full disable sequence ran on the FIFO the muxes named
};
const char* handover_name(Handover handover);

class Crtc {
 public:
  Crtc(Hvs& hvs, PixelValve& pixel_valve, ICrtcEncoder& encoder) : hvs_(hvs), pv_(pixel_valve), encoder_(encoder) {}

  // 12.4 on `fifo` (assigned beforehand, 12.1) with the channel list at `list_head`. Every check that needs no hardware runs first; a failing step undoes
  // the steps before it in the 12.6 order.
  [[nodiscard]] CrtcStatus enable(const DisplayMode& mode, uint8_t fifo, uint32_t list_head);
  // 12.6. Nothing to do when the CRTC is off. Returns whether VIDEN cleared in time (the sequence runs to the end either way).
  bool disable();
  // Section 8 step 3 for this CRTC.
  Handover take_over_from_firmware();

  bool enabled() const { return fifo_.has_value(); }
  Optional<uint8_t> fifo() const { return fifo_; }
  const DisplayMode& mode() const { return mode_; }
  PixelValve& pixel_valve() { return pv_; }
  ICrtcEncoder& encoder() { return encoder_; }

 private:
  bool run_disable(uint8_t fifo);

  Hvs& hvs_;
  PixelValve& pv_;
  ICrtcEncoder& encoder_;
  Optional<uint8_t> fifo_;
  DisplayMode mode_;
};

}  // namespace hardware::vc4_display
