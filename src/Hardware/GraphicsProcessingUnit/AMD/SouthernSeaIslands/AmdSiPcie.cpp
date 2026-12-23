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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPcie.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {

namespace {

namespace r6 = reg::gfx6;
namespace r7 = reg::gfx7;

// The PCIE_LC_* and PCIE registers by generation (the GFX6 PCIE port and PCIE spaces; the GFX7 PCIE space).
struct PcieIndices {
  uint32_t lc_cntl, lc_link_width_cntl, lc_n_fts_cntl, lc_speed_cntl, lc_cntl2, lc_cntl3, lc_cntl4;
  uint32_t pcie_cntl2, lc_status1, p_cntl;
};
constexpr PcieIndices kGfx6Indices = {r6::kPcieLcCntl,  r6::kPcieLcLinkWidthCntl, r6::kPcieLcNFtsCntl, r6::kPcieLcSpeedCntl,
                                      r6::kPcieLcCntl2, r6::kPcieLcCntl3,         r6::kPcieLcCntl4,    r6::kPcieCntl2,
                                      r6::kPcieLcStatus1, r6::kPciePCntl};
constexpr PcieIndices kGfx7Indices = {r7::kPcieLcCntl,  r7::kPcieLcLinkWidthCntl, r7::kPcieLcNFtsCntl, r7::kPcieLcSpeedCntl,
                                      r7::kPcieLcCntl2, r7::kPcieLcCntl3,         r7::kPcieLcCntl4,    r7::kPcieCntl2,
                                      r7::kPcieLcStatus1, r7::kPciePCntl};
const PcieIndices& indices(Generation generation) { return generation == Generation::Gfx6 ? kGfx6Indices : kGfx7Indices; }

// PCIE_LC_SPEED_CNTL.
constexpr uint32_t kForceEnSwSpeedChange = 1u << 5;
constexpr uint32_t kForceDisSwSpeedChange = 1u << 6;
constexpr uint32_t kForceDisHwSpeedChange = 1u << 8;
constexpr uint32_t kInitiateLinkSpeedChange = 1u << 9;
constexpr uint32_t kCurrentDataRateShift = 13;
constexpr uint32_t kCurrentDataRateMask = 3u << 13;
// PCIE_LC_LINK_WIDTH_CNTL.
constexpr uint32_t kLinkWidthMask = 7;
constexpr uint32_t kReconfigNow = 1u << 8;
constexpr uint32_t kRenegotiationSupport = 1u << 9;
constexpr uint32_t kRenegotiateEn = 1u << 10;
constexpr uint32_t kUpconfigureSupport = 1u << 12;
constexpr uint32_t kUpconfigureDis = 1u << 13;
constexpr uint32_t kDynLanesPwrStateMask = 3u << 21;
// PCIE_LC_STATUS1.
constexpr uint32_t kReverseRcvr = 1u << 0;
constexpr uint32_t kReverseXmit = 1u << 1;
constexpr uint32_t kOperatingWidthShift = 2;
constexpr uint32_t kDetectedWidthShift = 5;
// PCIE_LC_CNTL4.
constexpr uint32_t kRedoEq = 1u << 5;
constexpr uint32_t kSetQuiesce = 1u << 13;
// PCIE_LC_N_FTS_CNTL.
constexpr uint32_t kXmitNFtsMask = 0xFF;
constexpr uint32_t kXmitNFts = 0x24;
constexpr uint32_t kXmitNFtsOverrideEn = 1u << 8;
constexpr uint32_t kNFtsMask = 0xFFu << 24;
// PCIE_LC_CNTL3, PCIE_P_CNTL, PCIE_LC_CNTL, PCIE_LC_CNTL2, PCIE_CNTL2.
constexpr uint32_t kGoToRecovery = 1u << 30;
constexpr uint32_t kIgnoreEdbErr = 1u << 6;
constexpr uint32_t kL0sInactivityMask = 0xFu << 8;
constexpr uint32_t kL1InactivityMask = 0xFu << 12;
constexpr uint32_t kPmiToL1Dis = 1u << 16;
constexpr uint32_t kInactivity7L0s = 7u << 8;
constexpr uint32_t kInactivity7L1 = 7u << 12;
constexpr uint32_t kAllowPdwnInL1 = 1u << 17;
constexpr uint32_t kAllowPdwnInL23 = 1u << 18;
constexpr uint32_t kMemLightSleep = (1u << 16) | (1u << 18) | (1u << 19);  // SLV_MEM_LS_EN, MST_MEM_LS_EN, REPLAY_MEM_LS_EN
// PIF registers.
constexpr uint32_t kPllTxs2Mask = 7u << 7;
constexpr uint32_t kPllOffMask = 7u << 10;
constexpr uint32_t kPllRampUpMask = 7u << 24;
constexpr uint32_t kLs2ExitTimeMask = 7u << 17;
constexpr uint32_t kLs2ExitTimeOlandHainan = 5u << 17;
// Clock registers of step 7.
constexpr uint32_t kSelByteMask0 = 0xFF;
constexpr uint32_t kSelByteMask1 = 0xFF00;
constexpr uint32_t kBclkAsXclk = 1u << 2;
constexpr uint32_t kForceBifRefclkEn = 1u << 3;
constexpr uint32_t kMpllClkoutSel4 = 4u << 8;
constexpr uint32_t kSpllRefclkSelMask = 3u << 26;

bool same(PciAddress a, PciAddress b) { return a.bus == b.bus && a.device == b.device && a.function == b.function; }

}  // namespace

const char* pcie_speed_status_name(PcieSpeedStatus status) {
  switch (status) {
    case PcieSpeedStatus::Raised: return "raised";
    case PcieSpeedStatus::AlreadyAtTarget: return "already at the bridge's rate";
    case PcieSpeedStatus::SkippedApu: return "skipped (APU)";
    case PcieSpeedStatus::SkippedOption: return "skipped (option)";
    case PcieSpeedStatus::SkippedRootBus: return "skipped (root bus)";
    case PcieSpeedStatus::SkippedNotPcie: return "skipped (not PCI Express)";
    case PcieSpeedStatus::SkippedBridgeSpeed: return "skipped (bridge speed)";
    case PcieSpeedStatus::Timeout: return "speed change timed out";
  }
  return "?";
}

Optional<PciAddress> AmdSiPcie::upstream_bridge() const {
  PciDeviceInfo device;
  for (uint32_t index = 0; pci_.pci_device(index, &device); ++index) {
    if (same(device.address, gpu_)) continue;
    const uint32_t header = (pci_.read32(device.address, kPciHeaderTypeDword) >> 16) & 0x7F;
    if (header != 1) continue;
    const uint32_t secondary = (pci_.read32(device.address, kPciBusNumbers) >> 8) & 0xFF;
    if (secondary == gpu_.bus) return device.address;
  }
  return {};
}

uint16_t AmdSiPcie::express_read(PciAddress function, uint16_t cap, uint16_t offset) const {
  return static_cast<uint16_t>(pci_.read32(function, static_cast<uint16_t>(cap + offset)) & 0xFFFF);
}

void AmdSiPcie::express_write(PciAddress function, uint16_t cap, uint16_t offset, uint16_t value) const {
  // The status half is written 0: its bits are read-only or write-one-to-clear.
  pci_.write32(function, static_cast<uint16_t>(cap + offset), value);
}

uint32_t AmdSiPcie::max_link_speed(PciAddress function) const {
  const uint16_t cap = pci_.find_capability(function, kPciCapExpress);
  if (cap == 0) [[unlikely]] return 0;
  const uint32_t vector = (pci_.read32(function, static_cast<uint16_t>(cap + kPcieLinkCapabilities2)) >> 1) & 0x7F;
  if (vector != 0) return 32 - static_cast<uint32_t>(__builtin_clz(vector));  // the highest supported speed
  return pci_.read32(function, static_cast<uint16_t>(cap + kPcieLinkCapabilities)) & kPcieLinkCapMaxSpeedMask;
}

AmdSiPcie::Spaces AmdSiPcie::spaces() const {
  if (info_.generation == Generation::Gfx6) return {IndirectSpace::PciePort, IndirectSpace::Pcie};
  return {IndirectSpace::Pcie, IndirectSpace::Pcie};
}

uint32_t AmdSiPcie::lc_read(uint32_t index) {
  uint32_t value = 0;
  if (!access_.indirect_read(spaces().lc, index, &value)) [[unlikely]] return 0;
  return value;
}

void AmdSiPcie::lc_write(uint32_t index, uint32_t value) { (void)access_.indirect_write(spaces().lc, index, value); }

void AmdSiPcie::space_update(IndirectSpace space, uint32_t index, uint32_t clear, uint32_t set) {
  uint32_t value = 0;
  if (!access_.indirect_read(space, index, &value)) [[unlikely]] return;
  const uint32_t next = (value & ~clear) | set;
  if (next != value) (void)access_.indirect_write(space, index, next);
}

void AmdSiPcie::mmio_update(uint32_t offset, uint32_t clear, uint32_t set) {
  const uint32_t value = access_.read(offset);
  const uint32_t next = (value & ~clear) | set;
  if (next != value) access_.write(offset, next);
}

void AmdSiPcie::smc_update_if_changed(uint32_t address, uint32_t clear, uint32_t set) {
  const uint32_t value = access_.smc_read(address);
  const uint32_t next = (value & ~clear) | set;
  if (next != value) access_.smc_write(address, next);
}

void AmdSiPcie::equalise(PciAddress bridge, uint16_t bridge_cap, uint16_t gpu_cap, PcieSpeedResult* result) {
  const PcieIndices& r = indices(info_.generation);
  const Spaces s = spaces();
  // 2.1: hardware autonomous width disable on both ends.
  express_write(bridge, bridge_cap, kPcieLinkControl,
                static_cast<uint16_t>(express_read(bridge, bridge_cap, kPcieLinkControl) | kPcieLinkControlHawd));
  express_write(gpu_, gpu_cap, kPcieLinkControl,
                static_cast<uint16_t>(express_read(gpu_, gpu_cap, kPcieLinkControl) | kPcieLinkControlHawd));
  // 2.2: renegotiate the width up to the detected width.
  uint32_t status1 = 0;
  if (access_.indirect_read(s.pcie, r.lc_status1, &status1)) {
    const uint32_t operating = (status1 >> kOperatingWidthShift) & 7;
    const uint32_t detected = (status1 >> kDetectedWidthShift) & 7;
    uint32_t width = lc_read(r.lc_link_width_cntl);
    if (operating < detected && (width & kRenegotiationSupport) != 0) {
      width &= ~(kLinkWidthMask | kUpconfigureDis);
      width |= detected | kUpconfigureSupport | kRenegotiateEn | kReconfigNow;
      lc_write(r.lc_link_width_cntl, width);
      result->width_renegotiated = true;
    }
  }
  // 2.3: up to 10 rounds of redo equalisation.
  for (uint32_t round = 0; round < kPcieEqualisationRounds; ++round) {
    if ((pci_.read32(gpu_, static_cast<uint16_t>(gpu_cap + kPcieDeviceControl)) & kPcieDeviceStatusTransactionsPending) != 0) {
      result->stopped_on_pending = true;
      break;
    }
    const uint16_t bridge_ctl = express_read(bridge, bridge_cap, kPcieLinkControl);
    const uint16_t gpu_ctl = express_read(gpu_, gpu_cap, kPcieLinkControl);
    const uint16_t bridge_ctl2 = express_read(bridge, bridge_cap, kPcieLinkControl2);
    const uint16_t gpu_ctl2 = express_read(gpu_, gpu_cap, kPcieLinkControl2);
    lc_write(r.lc_cntl4, lc_read(r.lc_cntl4) | kSetQuiesce);
    lc_write(r.lc_cntl4, lc_read(r.lc_cntl4) | kRedoEq);
    access_.time().delay_us(kPcieEqualisationWaitUs);
    // Restore the saved autonomous-width bit and the Enter Compliance / Transmit Margin fields on both ends (amdgpu's form, 7.3).
    const auto restore_ctl = [this](PciAddress f, uint16_t cap, uint16_t saved) {
      const uint16_t now = express_read(f, cap, kPcieLinkControl);
      express_write(f, cap, kPcieLinkControl, static_cast<uint16_t>((now & ~kPcieLinkControlHawd) | (saved & kPcieLinkControlHawd)));
    };
    const auto restore_ctl2 = [this](PciAddress f, uint16_t cap, uint16_t saved) {
      constexpr uint32_t kFields = kPcieLinkControl2EnterCompliance | kPcieLinkControl2TransmitMarginMask;
      const uint16_t now = express_read(f, cap, kPcieLinkControl2);
      express_write(f, cap, kPcieLinkControl2, static_cast<uint16_t>((now & ~kFields) | (saved & kFields)));
    };
    restore_ctl(bridge, bridge_cap, bridge_ctl);
    restore_ctl(gpu_, gpu_cap, gpu_ctl);
    restore_ctl2(bridge, bridge_cap, bridge_ctl2);
    restore_ctl2(gpu_, gpu_cap, gpu_ctl2);
    lc_write(r.lc_cntl4, lc_read(r.lc_cntl4) & ~kSetQuiesce);
    ++result->equalisation_rounds;
  }
}

PcieSpeedResult AmdSiPcie::raise_link_speed(const PcieOptions& options) {
  PcieSpeedResult result;
  if (info_.apu) {
    result.status = PcieSpeedStatus::SkippedApu;
    return result;
  }
  if (!options.raise_speed) {
    result.status = PcieSpeedStatus::SkippedOption;
    return result;
  }
  Optional<PciAddress> bridge = upstream_bridge();
  if (!bridge) {
    result.status = PcieSpeedStatus::SkippedRootBus;
    return result;
  }
  const uint16_t gpu_cap = pci_.find_capability(gpu_, kPciCapExpress);
  const uint16_t bridge_cap = pci_.find_capability(*bridge, kPciCapExpress);
  if (gpu_cap == 0 || bridge_cap == 0) {
    result.status = PcieSpeedStatus::SkippedNotPcie;
    return result;
  }
  const uint32_t bridge_speed = max_link_speed(*bridge);   // PCIe code: 2 = 5 GT/s, 3 = 8 GT/s
  if (bridge_speed != 2 && bridge_speed != 3) {
    result.status = PcieSpeedStatus::SkippedBridgeSpeed;
    return result;
  }
  const PcieIndices& r = indices(info_.generation);
  // Step 1.
  const uint32_t speed = lc_read(r.lc_speed_cntl);
  result.previous_rate = (speed & kCurrentDataRateMask) >> kCurrentDataRateShift;
  result.target_rate = bridge_speed == 3 ? kPcieRate8 : kPcieRate5;
  if (result.previous_rate == result.target_rate) {
    result.status = PcieSpeedStatus::AlreadyAtTarget;
    return result;
  }
  // Step 2.
  if (bridge_speed == 3) equalise(*bridge, bridge_cap, gpu_cap, &result);
  // Step 3.
  uint32_t value = lc_read(r.lc_speed_cntl);
  value |= kForceEnSwSpeedChange | kForceDisHwSpeedChange;
  value &= ~kForceDisSwSpeedChange;
  lc_write(r.lc_speed_cntl, value);
  // Step 4: target link speed in the GPU's link control 2 (1, 2, 3 = 2.5, 5, 8 GT/s).
  const uint16_t ctl2 = express_read(gpu_, gpu_cap, kPcieLinkControl2);
  express_write(gpu_, gpu_cap, kPcieLinkControl2,
                static_cast<uint16_t>((ctl2 & ~kPcieLinkControl2TargetSpeedMask) | bridge_speed));
  // Step 5.
  lc_write(r.lc_speed_cntl, lc_read(r.lc_speed_cntl) | kInitiateLinkSpeedChange);
  for (uint32_t poll = 0; poll <= kRegisterTimeoutPolls; ++poll) {
    if ((lc_read(r.lc_speed_cntl) & kInitiateLinkSpeedChange) == 0) {
      result.status = PcieSpeedStatus::Raised;
      return result;
    }
    access_.time().delay_us(1);
  }
  result.status = PcieSpeedStatus::Timeout;
  return result;
}

PcieAspmResult AmdSiPcie::program_aspm(const PcieOptions& options) {
  PcieAspmResult result;
  if (!options.aspm || info_.apu || pci_.find_capability(gpu_, kPciCapExpress) == 0) return result;
  const PcieIndices& r = indices(info_.generation);
  const Spaces s = spaces();
  const bool gfx6 = info_.generation == Generation::Gfx6;
  const bool oland_hainan = info_.chip == Chip::Oland || info_.chip == Chip::Hainan;
  result.done = true;
  result.l0s = options.l0s;
  result.l1 = options.l1;
  // Steps 1 to 3.
  space_update(s.lc, r.lc_n_fts_cntl, kXmitNFtsMask | kXmitNFtsOverrideEn, kXmitNFts | kXmitNFtsOverrideEn);
  space_update(s.lc, r.lc_cntl3, 0, kGoToRecovery);
  space_update(s.pcie, r.p_cntl, 0, kIgnoreEdbErr);
  // Step 4.
  uint32_t lc = 0;
  if (!access_.indirect_read(s.lc, r.lc_cntl, &lc)) [[unlikely]] return result;
  uint32_t next = (lc & ~(kL0sInactivityMask | kL1InactivityMask)) | kPmiToL1Dis;
  if (options.l0s) next |= kInactivity7L0s;
  if (options.l1) {
    next = (next | kInactivity7L1) & ~kPmiToL1Dis;
  }
  if (next != lc) (void)access_.indirect_write(s.lc, r.lc_cntl, next);
  if (options.l1 && options.pll_off_in_l1) {
    result.pll_off = true;
    // Step 5: PLL power states in TXS2 and OFF on both PHYs; GFX6 chips other than Oland and Hainan also clear the ramp-up times.
    const uint32_t power = kPllTxs2Mask | kPllOffMask;
    const uint32_t ramp = gfx6 && !oland_hainan ? kPllRampUpMask : 0;
    if (gfx6) {
      const IndirectSpace phys[2] = {IndirectSpace::PifPhy0, IndirectSpace::PifPhy1};
      for (IndirectSpace phy : phys) {
        space_update(phy, r6::kPb0PifPwrdown0, power | ramp, power);
        space_update(phy, r6::kPb0PifPwrdown1, power | ramp, power);
      }
      if (ramp != 0) {
        for (IndirectSpace phy : phys) {
          space_update(phy, r6::kPb0PifPwrdown2, ramp, 0);
          space_update(phy, r6::kPb0PifPwrdown3, ramp, 0);
        }
      }
    } else {
      space_update(IndirectSpace::Pcie, r7::kPb0PifPwrdown0, power, power);
      space_update(IndirectSpace::Pcie, r7::kPb0PifPwrdown1, power, power);
      space_update(IndirectSpace::Pcie, r7::kPb1PifPwrdown0, power, power);
      space_update(IndirectSpace::Pcie, r7::kPb1PifPwrdown1, power, power);
    }
    // Step 6: dynamic lanes; GFX6 LS2 exit time (5 on Oland and Hainan, else 0).
    space_update(s.lc, r.lc_link_width_cntl, kDynLanesPwrStateMask, kDynLanesPwrStateMask);
    if (gfx6) {
      const uint32_t ls2 = oland_hainan ? kLs2ExitTimeOlandHainan : 0;
      space_update(IndirectSpace::PifPhy0, r6::kPb0PifCntl, kLs2ExitTimeMask, ls2);
      space_update(IndirectSpace::PifPhy1, r6::kPb1PifCntl, kLs2ExitTimeMask, ls2);
    }
    // Step 7: CLKREQ when the bridge advertises clock power management.
    Optional<PciAddress> bridge = upstream_bridge();
    bool clock_pm = false;
    if (options.clkreq && bridge) {
      const uint16_t bridge_cap = pci_.find_capability(*bridge, kPciCapExpress);
      clock_pm = bridge_cap != 0 &&
                 (pci_.read32(*bridge, static_cast<uint16_t>(bridge_cap + kPcieLinkCapabilities)) & kPcieLinkCapClockPm) != 0;
    }
    if (clock_pm) {
      result.clkreq = true;
      space_update(s.lc, r.lc_cntl2, 0, kAllowPdwnInL1 | kAllowPdwnInL23);
      if (gfx6) {
        mmio_update(r6::kThmClkCntl, kSelByteMask0 | kSelByteMask1, (1u << 0) | (1u << 8));
        mmio_update(r6::kMiscClkCntl, kSelByteMask0 | kSelByteMask1, (1u << 0) | (1u << 8));
        mmio_update(r6::kCgClkpinCntl, kBclkAsXclk, 0);
        mmio_update(r6::kCgClkpinCntl2, kForceBifRefclkEn, 0);
        mmio_update(r6::kMpllBypassclkSel, kSelByteMask1, kMpllClkoutSel4);
        mmio_update(r6::kSpllCntlMode, kSpllRefclkSelMask, 0);
      } else {
        smc_update_if_changed(r7::kThmClkCntl, kSelByteMask0 | kSelByteMask1, (1u << 0) | (1u << 8));
        smc_update_if_changed(r7::kMiscClkCtrl, kSelByteMask0 | kSelByteMask1, (1u << 0) | (1u << 8));
        smc_update_if_changed(r7::kCgClkpinCntl, kBclkAsXclk, 0);
        smc_update_if_changed(r7::kCgClkpinCntl2, kForceBifRefclkEn, 0);
        smc_update_if_changed(r7::kMpllBypassclkSel, kSelByteMask1, kMpllClkoutSel4);
      }
    }
  }
  // Step 8.
  space_update(s.pcie, r.pcie_cntl2, 0, kMemLightSleep);
  // Step 9.
  if (options.l0s) {
    uint32_t nfts = 0, status1 = 0;
    if (access_.indirect_read(s.lc, r.lc_n_fts_cntl, &nfts) && access_.indirect_read(s.pcie, r.lc_status1, &status1) &&
        (nfts & kNFtsMask) == kNFtsMask && (status1 & (kReverseXmit | kReverseRcvr)) == (kReverseXmit | kReverseRcvr)) {
      space_update(s.lc, r.lc_cntl, kL0sInactivityMask, 0);
      result.l0s_reverted = true;
    }
  }
  return result;
}

}  // namespace hardware::amd_si
