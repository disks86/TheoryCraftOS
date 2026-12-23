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

// One-time display initialisation of docs/Hardware/Intel/DisplayLegacy.md section 7: the clock gating and chicken bits per platform and
// PCH (7.2, with the trickle feed disable of the primary planes), and turning off the legacy VGA plane (7.3) through the VGA I/O ports.
// Both run at load and again after every resume that lost display power.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"

namespace hardware::intel_display_legacy {

// CHICKEN_PIPESL_1(pipe) of Haswell/Broadwell (section 7.2). The document names the register but gives no address; 0x420B0 + 4 * pipe
// was taken from the reference driver's register header (an open gap of the status file).
inline constexpr uint32_t kChickenPipesl1 = 0x420B0;
inline constexpr uint32_t kChickenPipesl1Stride = 4;
inline constexpr uint32_t kHswFbcqDis = 1u << 22;
inline constexpr uint32_t kHswUnmaskVblToRegsInSrd = 1u << 15;
inline constexpr uint32_t kBdwUnmaskVblToRegsInSrd = 1u << 0;
// DISP_ARB_CTL (section 12.19): bit 15 DISP_FBC_WM_DIS.
inline constexpr uint32_t kDispArbCtl = 0x45000;
inline constexpr uint32_t kDispFbcWmDis = 1u << 15;

struct ClockGatingInputs {
  bool fdi_rx_polarity_reversed = false;   // VBT (Cougar Point TRANS_CHICKEN2_FDI_POLARITY_REVERSED)
};

// Section 7.2 for the CPU display of the platform and for its PCH. Platforms the table does not list (Gen2, Gen3, i965G) have nothing
// to set; Valleyview and Cherryview do theirs in the display well initialisation (IntelDisplayLegacyPower.hpp).
[[nodiscard]] DisplayStatus apply_clock_gating(const DisplayIo& io, const ClockGatingInputs& inputs = {});
// "Trickle feed disable": DISP_TRICKLE_FEED_DISABLE in DSPCNTR of every primary plane, and DSPSURF rewritten with its value to latch it.
void disable_trickle_feed(const DisplayIo& io);

// The VGA I/O ports of the display device (sequencer 0x3C4/0x3C5, miscellaneous output 0x3CC read / 0x3C2 write). Lent by the bus
// layer, which also routes legacy VGA decoding to this device for as long as it is held.
class IVgaPorts {
 public:
  // Whether legacy VGA I/O decoding is currently routed to the display device.
  [[nodiscard]] virtual bool decoding_enabled() = 0;
  // Routes VGA I/O decoding to the display device. False when that is not possible (another device owns VGA, no arbiter).
  [[nodiscard]] virtual bool acquire() = 0;
  virtual void release() = 0;
  [[nodiscard]] virtual uint8_t in8(uint16_t port) = 0;
  virtual void out8(uint16_t port, uint8_t value) = 0;

 protected:
  constexpr IVgaPorts() = default;
  ~IVgaPorts() = default;
};

// The VGA control register of the platform: VGACNTRL (Gen2 to Gen4), CPU_VGACNTRL (Ironlake and later), VLV_VGACNTRL.
[[nodiscard]] const reg::Reg& vga_control_register(Platform platform);

// Section 7.3 steps 1 to 5. Without ports (or when acquire() fails) steps 2 to 4 cannot run: the plane is still disabled (step 5) and
// `screen_off_skipped` says so; the caller logs it, since the VGA screen may show garbage until the first mode set.
[[nodiscard]] DisplayStatus disable_vga_plane(const DisplayIo& io, IVgaPorts* ports, bool* screen_off_skipped = nullptr);
// Step 5 alone, for the rewrite after a power well came back (section 7.3 last paragraph).
void rewrite_vga_disable(const DisplayIo& io);

}  // namespace hardware::intel_display_legacy
