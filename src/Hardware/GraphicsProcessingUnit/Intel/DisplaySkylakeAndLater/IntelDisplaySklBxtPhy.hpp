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

// The Broxton / Gemini Lake DPIO PHYs (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.6.2):
//
//   Broxton      PHY0 dual channel (channel 0 = port B, channel 1 = port C), RCOMP from PHY1; PHY1 single channel (port A)
//   Gemini Lake  PHY0 = port B, PHY1 = port A, PHY2 = port C, all single channel; PHY0 and PHY2 take RCOMP from PHY1
//
//   enabled:  BXT_P_CR_GT_DISP_PWRON bit set, CL1CM_DW0 PHY_POWER_GOOD set and PHY_RESERVED clear, COMMON_RESET_DIS set
//   init:     power-on bit, PHY_POWER_GOOD (1 ms), IREF offsets 0xE4, CL1CM_DW28 power-down bits (+ CL2CM_DW6 on a dual-channel PHY),
//             GRC code copied from the RCOMP source (GRC_DONE within 10 ms; the source is initialised for the copy and
//             uninitialised again if it was off), Gemini Lake 20 us, COMMON_RESET_DIS. A PHY found enabled is verified and left
//             alone if it passes.
//   uninit:   COMMON_RESET_DIS cleared, power-on bit cleared
//   lanes:    TX_DW14_LN LATENCY_OPTIM per lane before the port PLL is enabled; the lane status bits of BXT_PHY_CTL
//
// The power-well layer calls this through its DPIO common lane hooks (IPowerWellHooks::dpio_common_power / dpio_common_enabled),
// whose well instances count ports (0 = A, 1 = BC or B, 2 = C): power_well() and well_enabled() take that numbering. Not
// synchronised: the power-well layer serialises the wells under its own lock, and the lane-optimisation writes belong to the
// mode set of one port.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] BxtPhyStatus : uint8_t {
  Ok,
  NoSuchPhy,          // not a Broxton/Gemini Lake part, or a PHY / port it does not have
  PowerGoodTimeout,   // CL1CM_DW0.PHY_POWER_GOOD did not set within 1 ms of the power-on bit
  GrcTimeout,         // the RCOMP source's REF_DW3.GRC_DONE did not set within 10 ms
  SourceFailed,       // the RCOMP source PHY could not be initialised for the GRC copy
};
const char* bxt_phy_status_name(BxtPhyStatus status);

// The lane status bits of BXT_PHY_CTL(port).
struct BxtLaneStatus {
  bool lane_enabled = false;
  bool lane_powerdown_ack = false;
  bool common_lane_powerdown_ack = false;
};

class IntelDisplaySklBxtPhy {
 public:
  static constexpr uint64_t kPowerGoodTimeoutUs = 1'000, kGrcTimeoutUs = 10'000, kGlkResetDelayUs = 20, kPollUs = 10;
  static constexpr uint32_t kIrefOffset = 0xE4;
  static constexpr uint8_t kNoPhy = 0xFF;

  IntelDisplaySklBxtPhy(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info)
      : r_(registers), time_(time), info_(info) {}

  // PHYs of the part (2 on Broxton, 3 on Gemini Lake, 0 elsewhere), and their properties.
  [[nodiscard]] uint8_t phy_count() const;
  [[nodiscard]] bool dual_channel(uint8_t phy) const;
  [[nodiscard]] uint8_t rcomp_source(uint8_t phy) const;   // kNoPhy when it has none
  [[nodiscard]] uint32_t power_on_bit(uint8_t phy) const;  // in BXT_P_CR_GT_DISP_PWRON; 0 for a PHY the part lacks
  // The PHY behind a DPIO common lane well instance (0 = A, 1 = BC or B, 2 = C); kNoPhy when there is none.
  [[nodiscard]] uint8_t phy_of_well(uint8_t well_instance) const;

  [[nodiscard]] bool is_enabled(uint8_t phy);
  // The GRC and power-down settings init programs, read back (12.6.2: "verify ... and reinitialise on mismatch").
  [[nodiscard]] bool verify(uint8_t phy);
  // Initialise (a PHY found enabled that verifies is left alone) and uninitialise.
  [[nodiscard]] BxtPhyStatus init(uint8_t phy);
  BxtPhyStatus uninit(uint8_t phy);

  // The power-well hooks: initialise / uninitialise the PHY of a well instance, and whether it is up.
  [[nodiscard]] BxtPhyStatus power_well(uint8_t well_instance, bool on);
  [[nodiscard]] bool well_enabled(uint8_t well_instance);

  // TX_DW14_LN.LATENCY_OPTIM by lane mask (bit per lane 0-3) for a port, before its PLL is enabled; read back the same mask.
  [[nodiscard]] static uint8_t lane_optim_mask(uint32_t lane_count);
  [[nodiscard]] BxtPhyStatus set_lane_optim(uint8_t port, uint8_t mask);
  [[nodiscard]] BxtPhyStatus lane_optim(uint8_t port, uint8_t* mask);
  [[nodiscard]] BxtPhyStatus lane_status(uint8_t port, BxtLaneStatus* status);

  // The GRC code last copied from an RCOMP source (0 before the first copy), and how many times a PHY found enabled failed its check.
  uint8_t grc_code() const { return grc_code_; }
  uint32_t reprogrammed() const { return reprogrammed_; }

 private:
  [[nodiscard]] bool broxton_class() const { return info_.platform == Platform::Broxton || info_.platform == Platform::GeminiLake; }
  [[nodiscard]] bool port_phy(uint8_t port, uint32_t* phy, uint32_t* channel) const;
  [[nodiscard]] BxtPhyStatus program(uint8_t phy);

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  uint8_t grc_code_ = 0;
  bool grc_known_ = false;
  uint32_t reprogrammed_ = 0;
};

}  // namespace hardware::intel_display_skl
