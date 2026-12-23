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
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklSignalLevels.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDekel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

constexpr uint32_t kSkylakeHdmiEntry = 9;
constexpr uint32_t kBxtPhyBase[3] = {0x6C000, 0x162000, 0x163000};
// BXT TX_DW2/3/4 lane 0 and PCS_DW10 lanes 0/1 inside a PHY, per channel +0x400 (PhyRegisters companion).
constexpr uint32_t kBxtTxDw2Ln0 = 0x508, kBxtTxDw3Ln0 = 0x50C, kBxtTxDw4Ln0 = 0x510, kBxtChannelStride = 0x400;
constexpr uint32_t kComboRcompScalar = 0x98, kComboScalingMode = 2, kComboRtermSelect = 6;
constexpr uint32_t kDklLoadgenSharingPmdDisable = 1u << 12;   // DKL_TX_DPCNTL2 [12] (PhyRegisters companion)

bool is_skylake_class(const DisplayInfo& i) {
  return i.version == 9 && i.platform != Platform::Broxton && i.platform != Platform::GeminiLake;
}

BufTransKind expected_kind(PhyKind phy) {
  switch (phy) {
    case PhyKind::SkylakeDdi: return BufTransKind::Hsw;
    case PhyKind::BroxtonDpio: return BufTransKind::Bxt;
    case PhyKind::Combo: return BufTransKind::Combo;
    case PhyKind::Mg: return BufTransKind::Mg;
    case PhyKind::Dekel: return BufTransKind::Dekel;
    case PhyKind::Synopsys:
    case PhyKind::C10:
    case PhyKind::C20: return BufTransKind::Snps;
    case PhyKind::Lt: return BufTransKind::Lt;
    case PhyKind::None: break;
  }
  return BufTransKind::Hsw;
}

// Every lane level of the request is a row of the table.
bool levels_valid(const BufTransView& view, const SignalLevelRequest& q) {
  bool ok = true;
  for (const uint8_t level : q.level) ok &= level < view.count;
  return ok;
}

}  // namespace

const char* signal_status_name(SignalStatus status) {
  switch (status) {
    case SignalStatus::Ok: return "ok";
    case SignalStatus::NoSuchPort: return "no such port";
    case SignalStatus::WrongTable: return "wrong table for the PHY";
    case SignalStatus::BadLevel: return "level beyond the table";
    case SignalStatus::BadIboost: return "bad I-boost value";
    case SignalStatus::NoDekelWindow: return "no Dekel window";
    case SignalStatus::DekelRefused: return "Dekel window refused";
    case SignalStatus::NotThisLayer: return "written by the PHY sequence";
  }
  return "?";
}

void bxt_port_phy(const DisplayInfo& info, uint8_t port, uint32_t* phy, uint32_t* channel) {
  static constexpr uint8_t kBxtPhy[3] = {1, 0, 0}, kBxtCh[3] = {0, 0, 1}, kGlkPhy[3] = {1, 0, 2};
  const uint32_t p = port < 3 ? port : 0;
  const bool glk = info.platform == Platform::GeminiLake;
  *phy = glk ? kGlkPhy[p] : kBxtPhy[p];
  *channel = glk ? 0 : kBxtCh[p];
}

SignalStatus IntelDisplaySklSignalLevels::load_dp_buffers(uint8_t port, const BufTransView& view, bool vbt_iboost) {
  if (!is_skylake_class(info_) || !info_.has_port(port)) [[unlikely]] return SignalStatus::NoSuchPort;
  if (view.kind != BufTransKind::Hsw) [[unlikely]] return SignalStatus::WrongTable;
  const uint32_t balance = vbt_iboost ? reg::kDdiBufBalanceLegEnable.mask() : 0u;
  for (uint32_t i = 0; i < view.count; ++i) {
    const BufTransEntry* e = view.entry(i);
    r_.write32(reg::DdiBufTransLo(port, i), e->v[0] | balance);
    r_.write32(reg::DdiBufTransHi(port, i), e->v[1]);
  }
  return SignalStatus::Ok;
}

SignalStatus IntelDisplaySklSignalLevels::load_hdmi_buffer(uint8_t port, const BufTransView& view, uint8_t level, bool vbt_iboost) {
  if (!is_skylake_class(info_) || !info_.has_port(port)) [[unlikely]] return SignalStatus::NoSuchPort;
  if (view.kind != BufTransKind::Hsw) [[unlikely]] return SignalStatus::WrongTable;
  const BufTransEntry* e = view.entry(level);
  if (e == nullptr) [[unlikely]] return SignalStatus::BadLevel;
  const uint32_t balance = vbt_iboost ? reg::kDdiBufBalanceLegEnable.mask() : 0u;
  r_.write32(reg::DdiBufTransLo(port, kSkylakeHdmiEntry), e->v[0] | balance);
  r_.write32(reg::DdiBufTransHi(port, kSkylakeHdmiEntry), e->v[1]);
  return SignalStatus::Ok;
}

SignalStatus IntelDisplaySklSignalLevels::apply(const BufTransView& view, const SignalLevelRequest& q) {
  if (!info_.has_port(q.port)) [[unlikely]] return SignalStatus::NoSuchPort;
  const PhyKind phy = port_phy_kind(info_, q.port);
  if (phy == PhyKind::None) [[unlikely]] return SignalStatus::NoSuchPort;
  if (phy == PhyKind::C10 || phy == PhyKind::C20 || phy == PhyKind::Lt) return SignalStatus::NotThisLayer;
  if (view.kind != expected_kind(phy)) [[unlikely]] return SignalStatus::WrongTable;
  if (!levels_valid(view, q)) [[unlikely]] return SignalStatus::BadLevel;
  switch (phy) {
    case PhyKind::SkylakeDdi: return skylake(view, q);
    case PhyKind::BroxtonDpio: return broxton(view, q);
    case PhyKind::Combo: return combo(view, q);
    case PhyKind::Mg: return mg(view, q);
    case PhyKind::Dekel: return dekel(view, q);
    case PhyKind::Synopsys: return synopsys(view, q);
    default: break;
  }
  return SignalStatus::NoSuchPort;
}

void IntelDisplaySklSignalLevels::set_iboost(uint8_t port, uint32_t value) {
  const uint32_t clear = balance_leg_mask(port) | balance_leg_disable(port);
  const uint32_t set = value != 0 ? (value << balance_leg_shift(port)) : balance_leg_disable(port);
  r_.update32(reg::kDispioCrTxBmuCr0, clear, set);
}

// Version 9 (not Broxton): the level selects one of the DDI_BUF_TRANS entries loaded before the enable; HDMI always uses entry 9.
// Only one select exists for the port, so the first lane's level is the port's (the trainer asks for the maximum of all lanes).
SignalStatus IntelDisplaySklSignalLevels::skylake(const BufTransView& view, const SignalLevelRequest& q) {
  const BufTransEntry* e = view.entry(q.level[0]);
  // I-boost: the VBT's value when it asks for one, else the table row's (12.4.1).
  const uint32_t iboost = (q.vbt_iboost && q.vbt_iboost_value != 0) ? q.vbt_iboost_value : e->v[2];
  if (iboost != 0 && iboost != 1 && iboost != 3 && iboost != 7) [[unlikely]] return SignalStatus::BadIboost;
  set_iboost(q.port, iboost);
  if (q.port == kPortA && q.ddi_a_4_lanes) set_iboost(kPortE, iboost);
  if (output_is_dp(q.output)) r_.update32(reg::DdiBufCtl(q.port), reg::kDdiBufEmpMask.mask(), reg::kDdiBufEmpMask.place(q.level[0]));
  return SignalStatus::Ok;
}

SignalStatus IntelDisplaySklSignalLevels::broxton(const BufTransView& view, const SignalLevelRequest& q) {
  uint32_t phy_index = 0, ch = 0;
  bxt_port_phy(info_, q.port, &phy_index, &ch);
  if (phy_index >= 3) [[unlikely]] return SignalStatus::NoSuchPort;
  const uint32_t calc_init = phy::kTx1SwingCalcInit.mask() | phy::kTx2SwingCalcInit.mask();
  // The group registers are write-only: read lanes 0/1, write the group.
  const uint32_t pcs_ln01 = phy::BxtPortPcsDw10Ln01(phy_index, ch), pcs_grp = phy::BxtPortPcsDw10Grp(phy_index, ch);
  r_.write32(pcs_grp, r_.read32(pcs_ln01) & ~calc_init);
  const uint32_t base = kBxtPhyBase[phy_index] + ch * kBxtChannelStride;
  const uint32_t lanes = q.lanes <= 4 ? q.lanes : 4;
  for (uint32_t lane = 0; lane < lanes; ++lane) {
    const BufTransEntry* e = view.entry(q.level[lane]);
    const uint32_t lane_base = base + bxt_lane_offset(lane);
    r_.update32(lane_base + kBxtTxDw2Ln0, phy::kMargin000Mask.mask() | phy::kUniqTransScaleMask.mask(),
                phy::Margin000(e->v[0]) | phy::UniqTransScale(e->v[1]));
    r_.update32(lane_base + kBxtTxDw3Ln0, phy::kScaleDcompMethod.mask(), e->v[2] ? phy::kScaleDcompMethod.mask() : 0u);
    r_.update32(lane_base + kBxtTxDw4Ln0, phy::kDeEmphasisMask.mask(), phy::DeEmphasis(e->v[3]));
  }
  r_.write32(pcs_grp, r_.read32(pcs_ln01) | calc_init);
  return SignalStatus::Ok;
}

SignalStatus IntelDisplaySklSignalLevels::combo(const BufTransView& view, const SignalLevelRequest& q) {
  const uint8_t p = port_to_phy(info_, q.port);
  if (phy::IclPortClDw10(p) == phy::kNoRegister) [[unlikely]] return SignalStatus::NoSuchPort;
  const bool dp = output_is_dp(q.output);
  // (1) common keeper for DP/eDP.
  r_.write32(phy::IclPortPcsDw1Grp(p), (r_.read32(phy::IclPortPcsDw1Ln(0, p)) & ~phy::kCommonKeeperEn.mask()) |
                                           (dp ? phy::kCommonKeeperEn.mask() : 0u));
  // (2) the load generator of each lane.
  for (uint32_t ln = 0; ln < 4; ++ln) {
    const bool select = q.port_clock <= 600000 && (q.lanes == 4 ? ln >= 1 : (ln == 1 || ln == 2));
    r_.update32(phy::IclPortTxDw4Ln(ln, p), phy::kLoadgenSelect.mask(), select ? phy::kLoadgenSelect.mask() : 0u);
  }
  // (3) SUS clock configuration.
  r_.update32(phy::IclPortClDw5(p), phy::kSusClockConfig.mask(), phy::kSusClockConfig.place(3));
  // (4) training off while the values change.
  r_.write32(phy::IclPortTxDw5Grp(p), r_.read32(phy::IclPortTxDw5Ln(0, p)) & ~phy::kTxTrainingEn.mask());
  // (5) the values.
  if (q.output == DdiOutput::Edp) {
    const uint32_t ovrd = phy::kEdp4k2kModeOvrdEn.mask() | phy::kEdp4k2kModeOvrdOptimized.mask();
    r_.update32(phy::IclPortClDw10(p), ovrd, q.hobl ? ovrd : 0u);
  }
  const uint32_t dw5_clear = phy::kScalingModeSelMask.mask() | phy::kRtermSelectMask.mask() | phy::kTap2Disable.mask() |
                             phy::kTap3Disable.mask() | phy::kCursorProgram.mask() | phy::kCoeffPolarity.mask();
  const uint32_t dw5 = (r_.read32(phy::IclPortTxDw5Ln(0, p)) & ~dw5_clear) | phy::ScalingModeSel(kComboScalingMode) |
                       phy::RtermSelect(kComboRtermSelect) | phy::kTap3Disable.mask();
  r_.write32(phy::IclPortTxDw5Grp(p), dw5);
  const uint32_t lanes = q.lanes <= 4 ? q.lanes : 4;
  for (uint32_t ln = 0; ln < lanes; ++ln) {
    const BufTransEntry* e = view.entry(q.level[ln]);
    const uint32_t swing = e->v[0];
    r_.update32(phy::IclPortTxDw2Ln(ln, p), phy::kSwingSelUpperMask.mask() | phy::kSwingSelLowerMask.mask() | phy::kRcompScalarMask.mask(),
                phy::kSwingSelUpperMask.place(swing >> 3) | phy::kSwingSelLowerMask.place(swing & 7u) | phy::RcompScalar(kComboRcompScalar));
  }
  // Per lane: a group write would clobber the load generator bits set above.
  for (uint32_t ln = 0; ln < lanes; ++ln) {
    const BufTransEntry* e = view.entry(q.level[ln]);
    r_.update32(phy::IclPortTxDw4Ln(ln, p), phy::kPostCursor1Mask.mask() | phy::kPostCursor2Mask.mask() | phy::kCursorCoeffMask.mask(),
                phy::PostCursor1(e->v[4]) | phy::PostCursor2(e->v[3]) | phy::CursorCoeff(e->v[2]));
  }
  for (uint32_t ln = 0; ln < lanes; ++ln) {
    const BufTransEntry* e = view.entry(q.level[ln]);
    r_.update32(phy::IclPortTxDw7Ln(ln, p), phy::kNScalarMask.mask(), phy::NScalar(e->v[1]));
  }
  // (6) training on: the PHY takes the new values.
  r_.write32(phy::IclPortTxDw5Grp(p), r_.read32(phy::IclPortTxDw5Ln(0, p)) | phy::kTxTrainingEn.mask());
  return SignalStatus::Ok;
}

SignalStatus IntelDisplaySklSignalLevels::mg(const BufTransView& view, const SignalLevelRequest& q) {
  if (q.thunderbolt) return SignalStatus::Ok;
  const uint8_t tc = port_to_tc(info_, q.port);
  if (tc == 0xFF) [[unlikely]] return SignalStatus::NoSuchPort;
  for (uint32_t ln = 0; ln < 2; ++ln) {
    r_.update32(phy::MgTx1LinkParams(ln, tc), phy::kCriUseFs32.mask(), 0);
    r_.update32(phy::MgTx2LinkParams(ln, tc), phy::kCriUseFs32.mask(), 0);
  }
  // PHY lane ln carries DDI lanes 2ln (TX1) and 2ln+1 (TX2).
  for (uint32_t ln = 0; ln < 2; ++ln) {
    const BufTransEntry* tx1 = view.entry(q.level[2 * ln]);
    const BufTransEntry* tx2 = view.entry(q.level[2 * ln + 1]);
    r_.update32(phy::MgTx1Swingctrl(ln, tc), phy::kCriTxdeemphOverride1712Mask.mask(), phy::kCriTxdeemphOverride1712Mask.place(tx1->v[2]));
    r_.update32(phy::MgTx2Swingctrl(ln, tc), phy::kCriTxdeemphOverride1712Mask.mask(), phy::kCriTxdeemphOverride1712Mask.place(tx2->v[2]));
  }
  const uint32_t drv_mask = phy::kCriTxdeemphOverride116Mask.mask() | phy::kCriTxdeemphOverride50Mask.mask() | phy::kCriTxdeemphOverrideEn.mask();
  for (uint32_t ln = 0; ln < 2; ++ln) {
    const BufTransEntry* tx1 = view.entry(q.level[2 * ln]);
    const BufTransEntry* tx2 = view.entry(q.level[2 * ln + 1]);
    r_.update32(phy::MgTx1Drvctrl(ln, tc), drv_mask,
                phy::kCriTxdeemphOverride116Mask.place(tx1->v[0]) | phy::kCriTxdeemphOverride50Mask.place(tx1->v[1]) |
                    phy::kCriTxdeemphOverrideEn.mask());
    r_.update32(phy::MgTx2Drvctrl(ln, tc), drv_mask,
                phy::kCriTxdeemphOverride116Mask.place(tx2->v[0]) | phy::kCriTxdeemphOverride50Mask.place(tx2->v[1]) |
                    phy::kCriTxdeemphOverrideEn.mask());
  }
  const bool low_rate = q.port_clock < 300000;
  for (uint32_t ln = 0; ln < 2; ++ln)
    r_.update32(phy::MgClkhub(ln, tc), phy::kCfgLowRateLkrenEn.mask(), low_rate ? phy::kCfgLowRateLkrenEn.mask() : 0u);
  const uint32_t dcc_mask = phy::kCfgAmiCkDivOverrideValMask.mask() | phy::kCfgAmiCkDivOverrideEn.mask();
  const uint32_t dcc = q.port_clock > 500000 ? phy::kCfgAmiCkDivOverrideValMask.place(1) | phy::kCfgAmiCkDivOverrideEn.mask() : 0u;
  for (uint32_t ln = 0; ln < 2; ++ln) {
    r_.update32(phy::MgTx1Dcc(ln, tc), dcc_mask, dcc);
    r_.update32(phy::MgTx2Dcc(ln, tc), dcc_mask, dcc);
  }
  for (uint32_t ln = 0; ln < 2; ++ln) {
    r_.set_bits32(phy::MgTx1PisoReadload(ln, tc), phy::kCriCalcinit.mask());
    r_.set_bits32(phy::MgTx2PisoReadload(ln, tc), phy::kCriCalcinit.mask());
  }
  return SignalStatus::Ok;
}

bool IntelDisplaySklSignalLevels::dekel_rmw(uint32_t tc, uint32_t offset, uint32_t clear, uint32_t set) {
  return dekel_->rmw(tc, offset, clear, set);
}

SignalStatus IntelDisplaySklSignalLevels::dekel(const BufTransView& view, const SignalLevelRequest& q) {
  if (q.thunderbolt) return SignalStatus::Ok;
  if (dekel_ == nullptr) [[unlikely]] return SignalStatus::NoDekelWindow;
  const uint8_t tc = port_to_tc(info_, q.port);
  if (tc == 0xFF) [[unlikely]] return SignalStatus::NoSuchPort;
  const bool adlp = info_.platform == Platform::AlderLakeP;
  const bool hdmi = output_is_hdmi(q.output);
  const uint32_t ctl_mask = phy::kDklTxPreshootCoeffMask.mask() | phy::kDklTxDeEmpahsisCoeffMask.mask() | phy::kDklTxVswingControlMask.mask();
  bool ok = true;
  for (uint32_t ln = 0; ln < 2; ++ln) {
    if (adlp) {
      // Wa_16011342517: HDMI at 594 MHz or DP at RBR keep the load generator out of PMD sharing.
      const bool wa = (hdmi && q.port_clock == 594000) || (!hdmi && q.port_clock == 162000);
      ok &= dekel_rmw(tc, phy::DklTxDpcntl2(tc, ln), kDklLoadgenSharingPmdDisable, wa ? kDklLoadgenSharingPmdDisable : 0u);
    }
    ok &= dekel_->write(tc, phy::DklTxPmdLaneSus(tc, ln), 0);
    const BufTransEntry* tx1 = view.entry(q.level[2 * ln]);
    const BufTransEntry* tx2 = view.entry(q.level[2 * ln + 1]);
    ok &= dekel_rmw(tc, phy::DklTxDpcntl0(tc, ln), ctl_mask,
                    phy::kDklTxVswingControlMask.place(tx1->v[0]) | phy::kDklTxPreshootCoeffMask.place(tx1->v[1]) |
                        phy::kDklTxDeEmpahsisCoeffMask.place(tx1->v[2]));
    ok &= dekel_rmw(tc, phy::DklTxDpcntl1(tc, ln), ctl_mask,
                    phy::kDklTxVswingControlMask.place(tx2->v[0]) | phy::kDklTxPreshootCoeffMask.place(tx2->v[1]) |
                        phy::kDklTxDeEmpahsisCoeffMask.place(tx2->v[2]));
    ok &= dekel_rmw(tc, phy::DklTxDpcntl2(tc, ln), phy::kDklTxDp20bitmode.mask(), 0);
    if (adlp) {
      // HDMI: lane 0 TX1 = 0, TX2 = 2; lane 1 both 3. DP: all 0.
      const uint32_t tx1_sel = hdmi ? (ln == 0 ? 0u : 3u) : 0u, tx2_sel = hdmi ? (ln == 0 ? 2u : 3u) : 0u;
      ok &= dekel_rmw(tc, phy::DklTxDpcntl2(tc, ln),
                      phy::kDklTxDpcntl2CfgLoadgenselectTx1Mask.mask() | phy::kDklTxDpcntl2CfgLoadgenselectTx2Mask.mask(),
                      phy::DklTxDpcntl2CfgLoadgenselectTx1(tx1_sel) | phy::DklTxDpcntl2CfgLoadgenselectTx2(tx2_sel));
    }
  }
  return ok ? SignalStatus::Ok : SignalStatus::DekelRefused;
}

SignalStatus IntelDisplaySklSignalLevels::synopsys(const BufTransView& view, const SignalLevelRequest& q) {
  // DG2: the Type-C port TC1 is PHY E (12.4.5); the other ports their own PHY.
  const uint8_t p = q.port == kPortTc1 ? uint8_t(kPhyE) : port_to_phy(info_, q.port);
  if (p == kPhyNone) [[unlikely]] return SignalStatus::NoSuchPort;
  const uint32_t mask = phy::kSnpsPhyTxEqMain.mask() | phy::kSnpsPhyTxEqPre.mask() | phy::kSnpsPhyTxEqPost.mask();
  for (uint32_t ln = 0; ln < 4; ++ln) {
    const BufTransEntry* e = view.entry(q.level[ln]);
    r_.update32(phy::SnpsPhyTxEq(ln, p), mask,
                phy::kSnpsPhyTxEqMain.place(e->v[0]) | phy::kSnpsPhyTxEqPre.place(e->v[1]) | phy::kSnpsPhyTxEqPost.place(e->v[2]));
  }
  return SignalStatus::Ok;
}

}  // namespace hardware::intel_display_skl
