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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayTables.hpp"

namespace hardware::vc4_display {

namespace {

using R = HdmiRegister;

constexpr uint64_t kGHz = 1'000'000'000;
constexpr uint64_t kBcm2711VcoMin = 3 * kGHz;
constexpr uint64_t kBcm2711VcoSelAbove = 4'500'000'000;
constexpr uint64_t kBcm2712VcoMin = 8 * kGHz, kBcm2712VcoMax = 12 * kGHz;   // VC6_VCO_MIN_FREQ / VC6_VCO_MAX_FREQ
constexpr uint64_t kTmdsWordSelAbove = 340'000'000;
constexpr uint32_t kBcm2835PhyResetAll = 0xfu << 16;
constexpr uint32_t kBcm2711PhyResetAll = 0x0f;
constexpr uint32_t kBcm2711PowerdownCtlBit10 = 1u << 10;
constexpr uint32_t kBcm2712PhyResetAll = 0x7f;
constexpr uint32_t kBcm2712PllMisc[9] = {0x810c6000, 0x00b8c451, 0x46402e31, 0x00b8c005, 0x42410261, 0xcc021001, 0xc8301c80, 0xb0804444, 0xf80f8000};
constexpr R kBcm2712PllMiscRegs[9] = {R::TxPhyPllMisc0, R::TxPhyPllMisc1, R::TxPhyPllMisc2, R::TxPhyPllMisc3, R::TxPhyPllMisc4,
                                      R::TxPhyPllMisc5, R::TxPhyPllMisc6, R::TxPhyPllMisc7, R::TxPhyPllMisc8};
constexpr uint32_t kRefclkMhz = 54;

bool bcm2711_family(HdmiVariant v) { return v == HdmiVariant::Bcm2711Hdmi0 || v == HdmiVariant::Bcm2711Hdmi1; }
bool bcm2712_family(HdmiVariant v) { return v == HdmiVariant::Bcm2712Hdmi0 || v == HdmiVariant::Bcm2712Hdmi1; }

const table::Bcm2711PhyRow& bcm2711_row(uint64_t tmds_hz) {
  for (const table::Bcm2711PhyRow& row : table::kBcm2711PhyLanes)
    if (tmds_hz >= row.min_rate && tmds_hz <= row.max_rate) return row;
  return table::kBcm2711PhyLanes[sizeof(table::kBcm2711PhyLanes) / sizeof(table::kBcm2711PhyLanes[0]) - 1];
}

const table::Bcm2712PhyRow& bcm2712_row(uint64_t tmds_hz) {
  for (const table::Bcm2712PhyRow& row : table::kBcm2712PhyLanes)
    if (tmds_hz >= row.min_rate && tmds_hz <= row.max_rate) return row;
  return table::kBcm2712PhyLanes[sizeof(table::kBcm2712PhyLanes) / sizeof(table::kBcm2712PhyLanes[0]) - 1];
}

}  // namespace

Optional<PhyVco> bcm2711_phy_vco(uint64_t tmds_hz) {
  if (tmds_hz == 0) [[unlikely]] return {};
  // div = ceil(3 GHz / (tmds * 10)).
  const uint64_t step = tmds_hz * 10;
  const uint64_t div = (kBcm2711VcoMin + step - 1) / step;
  const uint64_t divider = div ? div : 1;
  if (divider > 0xff) [[unlikely]] return {};   // TX_PHY_CLK_DIV.VCO is 8 bits
  return PhyVco{static_cast<uint32_t>(divider), step * divider};
}

Optional<PhyVco> bcm2712_phy_vco(uint64_t tmds_hz) {
  if (tmds_hz == 0) [[unlikely]] return {};
  const uint64_t step = tmds_hz * 10;
  uint64_t min_div = (kBcm2712VcoMin + step - 1) / step;
  if (min_div == 0) min_div = 1;
  if (step * min_div >= kBcm2712VcoMax) [[unlikely]] return {};   // no divider puts the VCO inside the range
  uint64_t max_div = min_div;
  while (step * (max_div + 1) < kBcm2712VcoMax) ++max_div;
  const uint64_t div = min_div + (max_div - min_div) / 2;
  if (div > 0x3ff) [[unlikely]] return {};   // VCODIV is 10 bits
  return PhyVco{static_cast<uint32_t>(div), step * div};
}

uint32_t phy_rm_offset(uint64_t vco_hz) {
  const uint64_t offset = ((vco_hz * 2) << 22) / reg::kOscillatorFrequency;
  return static_cast<uint32_t>((offset >> 2) & reg::kVc4HdmiRmOffsetOffset.mask());
}

uint32_t bcm2711_vco_gain(uint64_t vco_hz) {
  if (vco_hz < 3'350'000'000) return 0xf;
  if (vco_hz < 3'700'000'000) return 0xc;
  if (vco_hz < 4'050'000'000) return 0x6;
  if (vco_hz < 4'800'000'000) return 0x5;
  if (vco_hz < 5'200'000'000) return 0x7;
  return 0x2;
}

uint32_t bcm2711_icp(uint64_t vco_hz) { return vco_hz < 3'700'000'000 ? 0x1c : 0x18; }

void phy_lane_map(HdmiVariant variant, uint8_t (&lanes)[4]) {
  if (variant == HdmiVariant::Bcm2711Hdmi1) {
    lanes[0] = 1, lanes[1] = 0, lanes[2] = kPhyLaneClock, lanes[3] = 2;
  } else {
    lanes[0] = 0, lanes[1] = 1, lanes[2] = 2, lanes[3] = kPhyLaneClock;
  }
}

bool HdmiPhy::init(uint64_t tmds_hz) {
  const HdmiVariant variant = regs_.variant();
  if (bcm2711_family(variant)) {
    const Optional<PhyVco> vco = bcm2711_phy_vco(tmds_hz);
    if (!vco) [[unlikely]] return false;
    init_bcm2711(tmds_hz, *vco);
    return true;
  }
  if (bcm2712_family(variant)) {
    const Optional<PhyVco> vco = bcm2712_phy_vco(tmds_hz);
    if (!vco) [[unlikely]] return false;
    init_bcm2712(tmds_hz, *vco);
    return true;
  }
  init_bcm2835();
  return true;
}

void HdmiPhy::init_bcm2835() {
  regs_.write(R::TxPhyResetCtl, kBcm2835PhyResetAll);
  regs_.write(R::TxPhyResetCtl, 0);
}

void HdmiPhy::init_bcm2711(uint64_t tmds_hz, const PhyVco& vco) {
  using namespace reg;
  // 2, 3, 4
  regs_.write(R::TxPhyResetCtl, kBcm2711PhyResetAll);
  regs_.write(R::TxPhyPowerdownCtl, kBcm2711PowerdownCtlBit10);
  regs_.write(R::TxPhyPowerdownCtl, kVc4HdmiTxPhyPowerdownCtlRndgenPwrdn);
  regs_.clear_bits(R::TxPhyResetCtl, kVc4HdmiTxPhyResetCtlTx0Reset | kVc4HdmiTxPhyResetCtlTx1Reset | kVc4HdmiTxPhyResetCtlTx2Reset |
                                         kVc4HdmiTxPhyResetCtlTxCkReset);
  // 5, 6
  regs_.set_bits(R::RmControl, kVc4HdmiRmControlEnFreezeCounters | kVc4HdmiRmControlEnLoadIntegrator | kVc4HdmiRmControlFreeRun);
  (void)regs_.update(R::TxPhyPllCalibrationConfig1, kVc4HdmiTxPhyPllCalibrationConfig1MinLimit.mask(), 0);
  (void)regs_.update(R::TxPhyPllCalibrationConfig2, kVc4HdmiTxPhyPllCalibrationConfig2MaxLimit.mask(), 0);
  // 7, 8, 9
  regs_.write(R::RmOffset, kVc4HdmiRmOffsetOnly | kVc4HdmiRmOffsetOffset.place(phy_rm_offset(vco.vco_hz)));
  (void)regs_.update(R::TxPhyClkDiv, kVc4HdmiTxPhyClkDivVco.mask(), kVc4HdmiTxPhyClkDivVco.place(vco.divider));
  regs_.write(R::TxPhyPllCalibrationConfig4,
              kVc4HdmiTxPhyPllCalibrationConfig4StableThreshold.place(0xe14) | kVc4HdmiTxPhyPllCalibrationConfig4HoldThreshold.place(0xe147));
  // 10, 11
  regs_.write(R::TxPhyPllCtl0, kVc4HdmiTxPhyPllCtl0EnaVcoClk | kVc4HdmiTxPhyPllCtl0VcoContEn | kVc4HdmiTxPhyPllCtl0Mash11Mode |
                                   kVc4HdmiTxPhyPllCtl0VcoSel.place(vco.vco_hz > kBcm2711VcoSelAbove ? 1 : 0));
  regs_.set_bits(R::TxPhyPllCtl1, kVc4HdmiTxPhyPllCtl1FreqDoublerEnable | kVc4HdmiTxPhyPllCtl1PostRstSel.place(3) |
                                      kVc4HdmiTxPhyPllCtl1FreqDoublerDelay.place(1) | kVc4HdmiTxPhyPllCtl1Cpp.place(0x8a));
  // 12, 13: OR into the fields, as the document says.
  regs_.set_bits(R::RmFormat, kVc4HdmiRmFormatShift.place(2));
  regs_.set_bits(R::TxPhyPllCfg, kVc4HdmiTxPhyPllCfgPdiv.place(1));
  // 14, 15
  regs_.write(R::TxPhyTmdsClkWordSel, tmds_hz >= kTmdsWordSelAbove ? 3 : 0);
  regs_.write(R::TxPhyCtl3, kVc4HdmiTxPhyCtl3Icp.place(bcm2711_icp(vco.vco_hz)) | kVc4HdmiTxPhyCtl3Cp.place(1) | kVc4HdmiTxPhyCtl3Cp1.place(1) |
                                kVc4HdmiTxPhyCtl3Cz.place(3) | kVc4HdmiTxPhyCtl3Rp.place(4) | kVc4HdmiTxPhyCtl3Rz.place(6));
  // 16: per logical lane, the settings of the physical lane it drives.
  uint8_t lanes[4];
  phy_lane_map(regs_.variant(), lanes);
  const table::Bcm2711PhyRow& row = bcm2711_row(tmds_hz);
  const auto settings = [&](uint32_t logical) -> const table::Bcm2711PhyLane& { return lanes[logical] == kPhyLaneClock ? row.clock : row.data; };
  const table::Bcm2711PhyLane &l0 = settings(0), &l1 = settings(1), &l2 = settings(2), &ck = settings(3);
  regs_.write(R::TxPhyCtl0, kVc4HdmiTxPhyCtl0Preemp0Preemp.place(l0.preemphasis) | kVc4HdmiTxPhyCtl0Preemp0Maindrv.place(l0.main_driver) |
                                kVc4HdmiTxPhyCtl0Preemp1Preemp.place(l1.preemphasis) | kVc4HdmiTxPhyCtl0Preemp1Maindrv.place(l1.main_driver) |
                                kVc4HdmiTxPhyCtl0Preemp2Preemp.place(l2.preemphasis) | kVc4HdmiTxPhyCtl0Preemp2Maindrv.place(l2.main_driver) |
                                kVc4HdmiTxPhyCtl0PreempCkPreemp.place(ck.preemphasis) | kVc4HdmiTxPhyCtl0PreempCkMaindrv.place(ck.main_driver));
  regs_.set_bits(R::TxPhyCtl1, kVc4HdmiTxPhyCtl1ResSelData0.place(l0.resistor_select) | kVc4HdmiTxPhyCtl1ResSelData1.place(l1.resistor_select) |
                                   kVc4HdmiTxPhyCtl1ResSelData2.place(l2.resistor_select) | kVc4HdmiTxPhyCtl1ResSelCk.place(ck.resistor_select));
  regs_.write(R::TxPhyCtl2, kVc4HdmiTxPhyCtl2TermResSeldata0.place(l0.termination) | kVc4HdmiTxPhyCtl2TermResSeldata1.place(l1.termination) |
                                kVc4HdmiTxPhyCtl2TermResSeldata2.place(l2.termination) | kVc4HdmiTxPhyCtl2TermResSelck.place(ck.termination) |
                                kVc4HdmiTxPhyCtl2VcoGain.place(bcm2711_vco_gain(vco.vco_hz)));
  // 17
  regs_.write(R::TxPhyChannelSwap, kVc4HdmiTxPhyChannelSwapTx0OutSel.place(lanes[0]) | kVc4HdmiTxPhyChannelSwapTx1OutSel.place(lanes[1]) |
                                       kVc4HdmiTxPhyChannelSwapTx2OutSel.place(lanes[2]) | kVc4HdmiTxPhyChannelSwapTxckOutSel.place(lanes[3]));
  // 18: release the PLL.
  regs_.clear_bits(R::TxPhyResetCtl, kVc4HdmiTxPhyResetCtlPllResetb | kVc4HdmiTxPhyResetCtlPlldivResetb);
  regs_.set_bits(R::TxPhyResetCtl, kVc4HdmiTxPhyResetCtlPllResetb | kVc4HdmiTxPhyResetCtlPlldivResetb);
}

void HdmiPhy::init_bcm2712(uint64_t tmds_hz, const PhyVco& vco) {
  using namespace reg;
  // 2
  regs_.write(R::TxPhyResetCtl, 0);
  regs_.write(R::TxPhyPowerupCtl, 0);
  // 3, 4, 5
  for (uint32_t i = 0; i < 9; ++i) regs_.write(kBcm2712PllMiscRegs[i], kBcm2712PllMisc[i]);
  regs_.write(R::TxPhyPllRefclk, kVc6HdmiTxPhyPllRefclkRefclkSelCmos | kVc6HdmiTxPhyPllRefclkReffrq.place(kRefclkMhz));
  regs_.write(R::TxPhyResetCtl, kBcm2712PhyResetAll);
  // 6, 7, 8, 9
  regs_.write(R::RmOffset, kVc4HdmiRmOffsetOnly | kVc4HdmiRmOffsetOffset.place(phy_rm_offset(vco.vco_hz)));
  regs_.write(R::TxPhyPllVcoclkDiv, kVc6HdmiTxPhyPllVcoclkDivVcodivEn | kVc6HdmiTxPhyPllVcoclkDivVcodiv.place(vco.divider));
  regs_.write(R::TxPhyPllCfg, kVc4HdmiTxPhyPllCfgPdiv.place(0));
  regs_.write(R::TxPhyPllPostKdiv, kVc6HdmiTxPhyPllPostKdivClk0Sel.place(2) | kVc6HdmiTxPhyPllPostKdivKdiv.place(1));
  // 10: identity lane map on both BCM2712 controllers.
  const table::Bcm2712PhyRow& row = bcm2712_row(tmds_hz);
  regs_.write(R::TxPhyCtl0, row.data);
  regs_.write(R::TxPhyCtl1, row.data);
  regs_.write(R::TxPhyCtl2, row.data);
  regs_.write(R::TxPhyCtlCk, row.clock);
  // 11, 12, 13, 14
  regs_.write(R::TxPhyTmdsClkWordSel, tmds_hz >= kTmdsWordSelAbove ? 3 : 0);
  regs_.write(R::TxPhyPowerupCtl, kVc6HdmiTxPhyHdmiPowerupCtlBgPwrup | kVc6HdmiTxPhyHdmiPowerupCtlLdoPwrup | kVc6HdmiTxPhyHdmiPowerupCtlBiasPwrup |
                                      kVc6HdmiTxPhyHdmiPowerupCtlTxCkPwrup | kVc6HdmiTxPhyHdmiPowerupCtlTx2Pwrup | kVc6HdmiTxPhyHdmiPowerupCtlTx1Pwrup |
                                      kVc6HdmiTxPhyHdmiPowerupCtlTx0Pwrup);
  regs_.write(R::TxPhyPllPowerupCtl, kVc6HdmiTxPhyPllPowerupCtlPllPwrup);
  regs_.clear_bits(R::TxPhyPllResetCtl, kVc6HdmiTxPhyPllResetCtlPllResetb);
  regs_.set_bits(R::TxPhyPllResetCtl, kVc6HdmiTxPhyPllResetCtlPllResetb);
}

void HdmiPhy::disable() {
  const HdmiVariant variant = regs_.variant();
  if (bcm2711_family(variant)) {
    regs_.write(R::TxPhyResetCtl, kBcm2711PhyResetAll);
    regs_.write(R::TxPhyPowerdownCtl, kBcm2711PowerdownCtlBit10);
  } else if (bcm2712_family(variant)) {
    regs_.write(R::TxPhyResetCtl, 0);
    regs_.write(R::TxPhyPowerupCtl, 0);
  } else {
    regs_.write(R::TxPhyResetCtl, kBcm2835PhyResetAll);
  }
}

void HdmiPhy::rng_enable() {
  const HdmiVariant variant = regs_.variant();
  if (bcm2711_family(variant)) regs_.clear_bits(R::TxPhyPowerdownCtl, reg::kVc4HdmiTxPhyPowerdownCtlRndgenPwrdn);
  else if (variant == HdmiVariant::Bcm2835) regs_.clear_bits(R::TxPhyCtl0, reg::kVc4HdmiTxPhyRngPwrdn);
}

void HdmiPhy::rng_disable() {
  const HdmiVariant variant = regs_.variant();
  if (bcm2711_family(variant)) regs_.set_bits(R::TxPhyPowerdownCtl, reg::kVc4HdmiTxPhyPowerdownCtlRndgenPwrdn);
  else if (variant == HdmiVariant::Bcm2835) regs_.set_bits(R::TxPhyCtl0, reg::kVc4HdmiTxPhyRngPwrdn);
}

}  // namespace hardware::vc4_display
