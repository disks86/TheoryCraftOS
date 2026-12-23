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

// PCIe link speed and ASPM of docs/Hardware/AMD/SouthernSeaIslands.md section 7.3 (discrete cards):
//   - raising the link speed to the upstream bridge's maximum (5 or 8 GT/s): the skip rules, link equalisation for 8 GT/s (autonomous width
//     disable, width renegotiation, up to 10 redo-equalisation rounds with the link-control fields restored as amdgpu does), the software
//     speed change through PCIE_LC_SPEED_CNTL and the GPU's link control 2;
//   - ASPM: N_FTS, recovery, EDB errors, L0s / L1 inactivity, the PIF PLL power states (GFX6 PHY spaces, GFX7 PCIE space), dynamic lanes,
//     LS2 exit time, CLKREQ with the clock moves off the reference clock (GFX6 MMIO, GFX7 SMC space), memory light sleep, the reverse-lane
//     L0s rule.
// The registers are in the PCIE port space on GFX6 (PCIE_LC_*) and its PCIE space (PCIE_LC_STATUS1, PCIE_P_CNTL, PCIE_CNTL2); on GFX7 all
// are in the one PCIE space. Every ASPM step writes only when the value changes.
//
// The upstream bridge is found through IPciBus: the type-1 function whose secondary bus is the GPU's bus. When none is found the GPU is taken
// to sit on the root bus. The PCI Express capability registers of both ends are 16 bits wide and shared a dword with their status halves;
// they are written as dwords with the status half 0, which clears none of the write-one-to-clear status bits.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_si {

// The module options of the Linux drivers (radeon `pcie_gen2`, `aspm`) and the ASPM states radeon allows once ASPM is on.
struct PcieOptions {
  bool raise_speed = true;    // `pcie_gen2` != 0
  bool aspm = true;           // ASPM enabled for the device
  bool l0s = true;
  bool l1 = true;
  bool pll_off_in_l1 = true;
  bool clkreq = true;
};

// PCI Express capability (PCIe base specification) offsets and bits used by 7.3.
inline constexpr uint8_t kPciCapExpress = 0x10;
inline constexpr uint16_t kPcieDeviceControl = 0x08;   // device status in the upper half
inline constexpr uint32_t kPcieDeviceStatusTransactionsPending = 1u << (16 + 5);
inline constexpr uint16_t kPcieLinkCapabilities = 0x0C;
inline constexpr uint32_t kPcieLinkCapMaxSpeedMask = 0xF;
inline constexpr uint32_t kPcieLinkCapClockPm = 1u << 18;
inline constexpr uint16_t kPcieLinkControl = 0x10;
inline constexpr uint32_t kPcieLinkControlHawd = 1u << 9;   // hardware autonomous width disable
inline constexpr uint16_t kPcieLinkCapabilities2 = 0x2C;  // supported link speeds vector, bits 7:1
inline constexpr uint16_t kPcieLinkControl2 = 0x30;
inline constexpr uint32_t kPcieLinkControl2TargetSpeedMask = 0xF;
inline constexpr uint32_t kPcieLinkControl2EnterCompliance = 1u << 4;
inline constexpr uint32_t kPcieLinkControl2TransmitMarginMask = 7u << 7;
// The PCI type-1 header fields used to find the upstream bridge.
inline constexpr uint16_t kPciHeaderTypeDword = 0x0C;   // header type in bits 23:16
inline constexpr uint16_t kPciBusNumbers = 0x18;        // secondary bus in bits 15:8

// LC_CURRENT_DATA_RATE values.
inline constexpr uint32_t kPcieRate2_5 = 0;
inline constexpr uint32_t kPcieRate5 = 1;
inline constexpr uint32_t kPcieRate8 = 2;
inline constexpr uint32_t kPcieEqualisationRounds = 10;
inline constexpr uint64_t kPcieEqualisationWaitUs = 100000;

enum class PcieSpeedStatus : uint8_t {
  Raised,             // the speed change was initiated and the initiate bit cleared
  AlreadyAtTarget,    // step 1: the bridge's rate is in use
  SkippedApu,
  SkippedOption,
  SkippedRootBus,
  SkippedNotPcie,     // the GPU or the bridge has no PCI Express capability
  SkippedBridgeSpeed, // the bridge's maximum is neither 5 nor 8 GT/s
  Timeout,            // LC_INITIATE_LINK_SPEED_CHANGE did not clear
};
const char* pcie_speed_status_name(PcieSpeedStatus status);

struct PcieSpeedResult {
  PcieSpeedStatus status = PcieSpeedStatus::SkippedOption;
  uint32_t previous_rate = 0;        // LC_CURRENT_DATA_RATE before
  uint32_t target_rate = 0;          // 1 (5 GT/s) or 2 (8 GT/s)
  bool width_renegotiated = false;   // step 2.2
  uint32_t equalisation_rounds = 0;  // step 2.3 rounds run
  bool stopped_on_pending = false;   // step 2.3 ended on "transactions pending"
};

struct PcieAspmResult {
  bool done = false;      // false: skipped (option, APU, not PCIe)
  bool l0s = false;
  bool l1 = false;
  bool pll_off = false;   // steps 5 and 6 ran
  bool clkreq = false;    // step 7 ran
  bool l0s_reverted = false;  // step 9 cleared the L0s inactivity again
};

class AmdSiPcie {
 public:
  AmdSiPcie(AmdSiRegisterAccess& access, const ChipInfo& info, const IPciBus& pci, PciAddress gpu)
      : access_(access), info_(info), pci_(pci), gpu_(gpu) {}
  AmdSiPcie(const AmdSiPcie&) = delete;
  AmdSiPcie& operator=(const AmdSiPcie&) = delete;

  // The type-1 function whose secondary bus is the GPU's bus; empty when the GPU is on the root bus.
  [[nodiscard]] Optional<PciAddress> upstream_bridge() const;
  // The highest link speed a function supports, as the PCIe link-speed code (1 = 2.5, 2 = 5, 3 = 8, 4 = 16 GT/s ...), from the supported
  // speeds vector of link capabilities 2 or, when that is 0, the maximum link speed of link capabilities; 0 without the capability.
  uint32_t max_link_speed(PciAddress function) const;

  PcieSpeedResult raise_link_speed(const PcieOptions& options);
  PcieAspmResult program_aspm(const PcieOptions& options);

 private:
  struct Spaces {
    IndirectSpace lc;     // PCIE_LC_*
    IndirectSpace pcie;   // PCIE_LC_STATUS1, PCIE_P_CNTL, PCIE_CNTL2
  };
  Spaces spaces() const;
  uint32_t lc_read(uint32_t index);
  void lc_write(uint32_t index, uint32_t value);
  // Read-modify-write that writes only when the value changes.
  void space_update(IndirectSpace space, uint32_t index, uint32_t clear, uint32_t set);
  void mmio_update(uint32_t offset, uint32_t clear, uint32_t set);
  void smc_update_if_changed(uint32_t address, uint32_t clear, uint32_t set);
  uint16_t express_read(PciAddress function, uint16_t cap, uint16_t offset) const;
  void express_write(PciAddress function, uint16_t cap, uint16_t offset, uint16_t value) const;
  void equalise(PciAddress bridge, uint16_t bridge_cap, uint16_t gpu_cap, PcieSpeedResult* result);

  AmdSiRegisterAccess& access_;
  const ChipInfo& info_;
  const IPciBus& pci_;
  PciAddress gpu_;
};

}  // namespace hardware::amd_si
