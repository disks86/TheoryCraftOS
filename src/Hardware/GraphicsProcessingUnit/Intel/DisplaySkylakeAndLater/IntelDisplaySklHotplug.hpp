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

// Hot-plug detection (docs/Hardware/Intel/DisplaySkylakeAndLater.md 14.3):
//
//   pins       the pin of each port per platform (14.3.1)
//   bits       which interrupt bit a pin raises in the south display (SDE), DE_PORT (Broxton/Gemini Lake), DE_HPD (11-13) and PICA (14+)
//   enable     14.3.2 per PCH: Wa #1179, the pulse filter, the invert bits, the enable bits of the pins in use
//   decode     14.3.3 step 1-2, for the interrupt handler: read the pins' control register, write it back (the status is
//              write-one-to-clear), and classify each pin long or short. Register accesses only: safe in the fast interrupt routine.
//   storm      14.3.3 step 3, in the thread half: per pin, a long pulse counts 10 and a short one 1 (not on MST ports) within 1000 ms;
//              above 50 the pin is disabled (masked, polled instead) and enabled again after 2 minutes
//   live       14.3.3 step 5: the pin's live state (SDEISR, or GEN8_DE_PORT_ISR on Broxton/Gemini Lake)
//
// Pins are numbered as the document's tables: kHpdA..kHpdE (the DDI / PCH pins), kHpdTc1..kHpdTc6. Masks are bit per pin. The
// interrupt masks themselves belong to IntelDisplaySklInterrupts, which asks this object for the bits.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

enum HpdPin : uint8_t { kHpdA = 0, kHpdB, kHpdC, kHpdD, kHpdE, kHpdTc1, kHpdTc2, kHpdTc3, kHpdTc4, kHpdTc5, kHpdTc6, kHpdCount, kHpdNone = 0xFF };
inline constexpr uint32_t kHpdDdiPins = 0x1Fu, kHpdTcPins = 0x7E0u;

// 14.3.1: the pin of a port (kHpdNone for a port the part does not have).
[[nodiscard]] uint8_t hpd_pin_of_port(const DisplayInfo& info, PchType pch, uint8_t port);

// The interrupt bits the pins of `pins` raise in each group (0 where the group does not report them on this part).
[[nodiscard]] uint32_t hpd_sde_bits(const DisplayInfo& info, PchType pch, uint32_t pins);
[[nodiscard]] uint32_t hpd_de_port_bits(const DisplayInfo& info, uint32_t pins);
[[nodiscard]] uint32_t hpd_de_hpd_bits(const DisplayInfo& info, uint32_t pins);    // DP-alt and Thunderbolt, versions 11-13
[[nodiscard]] uint32_t hpd_pica_bits(const DisplayInfo& info, uint32_t pins);      // DP-alt and Thunderbolt, version 14+
// The other way: the pins behind interrupt bits of a group.
[[nodiscard]] uint32_t hpd_pins_of_sde(const DisplayInfo& info, PchType pch, uint32_t bits);
[[nodiscard]] uint32_t hpd_pins_of_de_port(const DisplayInfo& info, uint32_t bits);
[[nodiscard]] uint32_t hpd_pins_of_tc(uint32_t bits);   // DE_HPD and PICA share the layout: [16 + t] DP-alt, [t] Thunderbolt

struct HpdPulses {
  uint32_t long_pins = 0, short_pins = 0;
};

class IntelDisplaySklHotplug {
 public:
  static constexpr uint32_t kStormThreshold = 50, kLongWeight = 10, kShortWeight = 1;
  static constexpr uint64_t kStormWindowUs = 1'000'000, kStormReenableUs = 120'000'000, kRetryDetectUs = 1'000'000;
  static constexpr uint32_t kFilterCnp = 0x1D9, kFilterIcp = 0xF8, kChassisClkReqDuration = 0xF;

  IntelDisplaySklHotplug(driver::IRegisterSpace& registers, const DisplayInfo& info, PchType pch) : r_(registers), info_(info), pch_(pch) {}

  // 14.3.2 without the interrupt masks: `pins` are the pins with an encoder; `invert` the Broxton pins the VBT marks inverted.
  void enable_detection(uint32_t pins, uint32_t invert = 0);
  // Every pin's detection off (suspend, unload).
  void disable_detection();

  // 14.3.3 steps 1-2 for the bits one group reported. Fast-routine safe.
  [[nodiscard]] HpdPulses decode_sde(uint32_t iir);
  [[nodiscard]] HpdPulses decode_de_port(uint32_t iir);   // Broxton / Gemini Lake
  [[nodiscard]] HpdPulses decode_tc(uint32_t iir);        // DE_HPD (11-13) or PICA (14+)

  // 14.3.3 step 3 in the thread half at time `now_us`: the pins to detect (a storming pin is left out), and *storm the pins that just
  // crossed the threshold (now disabled). `mst_pins`: pins whose port runs MST (their short pulses do not count).
  [[nodiscard]] uint32_t filter_storm(const HpdPulses& pulses, uint32_t mst_pins, uint64_t now_us, uint32_t* storm);
  // Pins disabled by a storm whose 2 minutes are over: enabled again (returned). *next_us gets the time until the next one (0: none).
  [[nodiscard]] uint32_t reenable_due(uint64_t now_us, uint64_t* next_us = nullptr);
  // Pins currently disabled by a storm (masked, to be polled).
  uint32_t storm_disabled() const { return disabled_; }
  // Pins with detection enabled and not storm-disabled: what the interrupt masks open.
  uint32_t active_pins() const { return enabled_ & ~disabled_; }

  // Live state of a pin's connection (step 5) for the pins the south display or DE_PORT reports. Type-C DP-alt pins: 12.7.
  [[nodiscard]] bool live(uint8_t pin);

 private:
  void enable_spt(uint32_t pins, uint32_t invert);
  void enable_icp(uint32_t pins);
  void enable_north(uint32_t pins);
  [[nodiscard]] bool south_icp() const;
  [[nodiscard]] HpdPulses decode_nibbles(uint32_t offset, uint32_t pins, uint32_t first_pin);

  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  PchType pch_;
  uint32_t enabled_ = 0, disabled_ = 0;
  struct Storm {
    uint64_t window_start_us = 0, disabled_at_us = 0;
    uint32_t count = 0;
  };
  Storm storm_[kHpdCount] = {};
};

}  // namespace hardware::intel_display_skl
