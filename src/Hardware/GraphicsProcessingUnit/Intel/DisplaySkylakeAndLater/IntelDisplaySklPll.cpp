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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPll.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {

namespace {

using P = Platform;

// Enable register bits shared by the combo, TBT, MG/Dekel and DG2 PLLs (12.4.3).
constexpr uint32_t kEnable = 1u << 31, kLock = 1u << 30, kPowerEnable = 1u << 27, kPowerState = 1u << 26;
// BXT_PORT_PLL_ENABLE.
constexpr uint32_t kPortEnable = 1u << 31, kPortLock = 1u << 30, kPortRefSel = 1u << 27, kPortPowerEnable = 1u << 26,
                   kPortPowerState = 1u << 25;
constexpr uint64_t kSklLockUs = 5000, kComboUs = 1000, kBxtUs = 200, kSnpsUs = 5000, kPollIntervalUs = 10;
constexpr uint32_t kDpclka = 0x164280;
// DDI_CLK_SEL [31:28].
constexpr uint32_t kClkSelNone = 0, kClkSelMg = 8;
// Dekel CLKTOP2_HSCLKCTL: the PHY companion names the register but not its offset; 0x20D4 follows the MG layout (HSCLKCTL 4 bytes
// below CORECLKCTL1 at 0x20D8). Status file gap.
constexpr uint32_t kDklClktop2Hsclkctl = 0x20D4;
// The ICL-style DPCLKA clock-off bit of PHY A..E.
constexpr uint8_t kIclClockOff[5] = {10, 11, 24, 4, 5};

bool skylake(const DisplayInfo& i) { return i.version == 9 && i.platform != P::Broxton && i.platform != P::GeminiLake; }
bool broxton(const DisplayInfo& i) { return i.platform == P::Broxton || i.platform == P::GeminiLake; }

// BXT/GLK port -> (PHY, channel), and the PHY register bases.
void bxt_phy(const DisplayInfo& info, uint8_t port, uint32_t* phy, uint32_t* ch) {
  static constexpr uint8_t kBxtPhy[3] = {1, 0, 0}, kBxtCh[3] = {0, 0, 1}, kGlkPhy[3] = {1, 0, 2};
  const bool glk = info.platform == P::GeminiLake;
  *phy = glk ? kGlkPhy[port] : kBxtPhy[port];
  *ch = glk ? 0 : kBxtCh[port];
}
constexpr uint32_t kBxtPhyBase[3] = {0x6C000, 0x162000, 0x163000};

uint8_t snps_phy_of(const DisplayInfo& info, uint8_t port) { return port == kPortTc1 ? uint8_t(kPhyE) : port_to_phy(info, port); }

bool snps_equal(const pll_tables::SnpsState& a, const pll_tables::SnpsState& b) {
  return a.ref_control == b.ref_control && a.cp == b.cp && a.div == b.div && a.div2 == b.div2 && a.fracn1 == b.fracn1 &&
         a.fracn2 == b.fracn2 && a.sscen == b.sscen && a.sscstep == b.sscstep;
}

uint32_t tbt_clock_select(uint32_t port_clock) {
  switch (port_clock) {
    case 162000: return 0xC;
    case 270000: return 0xD;
    case 540000: return 0xE;
    case 810000: return 0xF;
    default: return 0;
  }
}

}  // namespace

bool PllHwState::same_as(const PllHwState& o) const {
  if (kind != o.kind) return false;
  switch (kind) {
    case PllKind::SklDpll0:
    case PllKind::SklDpll: return skl == o.skl;
    case PllKind::BxtPort: return bxt == o.bxt;
    case PllKind::Combo: return combo == o.combo && afc_startup == o.afc_startup;
    case PllKind::Tbt: return true;   // one fixed state
    case PllKind::Mg:
    case PllKind::Dekel: return tc == o.tc && afc_startup == o.afc_startup;
    case PllKind::Snps: return ref_38_4 == o.ref_38_4 && snps_equal(snps, o.snps);
  }
  return false;
}

void IntelDisplaySklPll::add(PllKind kind, uint8_t id, uint32_t enable, uint32_t cfgcr0, uint32_t cfgcr1) {
  if (count_ >= kMaxPlls) [[unlikely]] return;
  plls_[count_++] = PllDesc{kind, id, enable, cfgcr0, cfgcr1};
}

bool IntelDisplaySklPll::init() {
  kernel::ScopedMutex hold(mutex_);
  count_ = 0;
  hti_plls_ = hti_phys_ = 0;
  for (uint8_t& users : users_) users = 0;
  for (uint8_t& pll : port_pll_) pll = kNoPll;
  const P p = info_.platform;
  if (skylake(info_)) {
    add(PllKind::SklDpll0, 0, reg::kLcpll1Ctl);
    add(PllKind::SklDpll, 1, reg::kLcpll2Ctl, reg::DpllCfgcr1(1), reg::DpllCfgcr2(1));
    add(PllKind::SklDpll, 2, reg::WrpllCtl(0), reg::DpllCfgcr1(2), reg::DpllCfgcr2(2));
    add(PllKind::SklDpll, 3, reg::WrpllCtl(1), reg::DpllCfgcr1(3), reg::DpllCfgcr2(3));
  } else if (broxton(info_)) {
    for (uint8_t port = 0; port < 3; ++port) add(PllKind::BxtPort, port, phy::BxtPortPllEnable(port));
  } else if (p == P::IceLake) {
    add(PllKind::Combo, 0, 0x46010, reg::IclDpllCfgcr0(0), reg::IclDpllCfgcr1(0));
    add(PllKind::Combo, 1, 0x46014, reg::IclDpllCfgcr0(1), reg::IclDpllCfgcr1(1));
    // The ICL TBT PLL's configuration registers follow the ICL CFGCR layout at index 2 (status file gap).
    add(PllKind::Tbt, 2, reg::kTbtPllEnable, reg::IclDpllCfgcr0(2), reg::IclDpllCfgcr1(2));
    for (uint8_t tc = 0; tc < 4; ++tc) add(PllKind::Mg, tc, reg::MgPllEnable(tc));
  } else if (p == P::JasperLake || p == P::ElkhartLake) {
    add(PllKind::Combo, 0, 0x46010, reg::IclDpllCfgcr0(0), reg::IclDpllCfgcr1(0));
    add(PllKind::Combo, 1, 0x46014, reg::IclDpllCfgcr0(1), reg::IclDpllCfgcr1(1));
    add(PllKind::Combo, 2, 0x46030, reg::IclDpllCfgcr0(4), reg::IclDpllCfgcr1(4));   // DPLL4
  } else if (p == P::TigerLake || p == P::AlderLakeP) {
    if (dekel_ == nullptr) [[unlikely]] return false;
    add(PllKind::Combo, 0, 0x46010, 0x164284, 0x164288);
    add(PllKind::Combo, 1, 0x46014, 0x16428C, 0x164290);
    add(PllKind::Tbt, 2, reg::kTbtPllEnable, 0x16429C, 0x1642A0);
    const uint8_t tc_ports = p == P::TigerLake ? 6 : 4;
    for (uint8_t tc = 0; tc < tc_ports; ++tc)
      add(PllKind::Dekel, tc, p == P::TigerLake ? reg::MgPllEnable(tc) : reg::AdlpPorttcPllEnable(tc));
  } else if (p == P::RocketLake) {
    add(PllKind::Combo, 0, 0x46010, reg::RklDpllCfgcr0(0), reg::RklDpllCfgcr1(0));
    add(PllKind::Combo, 1, 0x46014, reg::RklDpllCfgcr0(1), reg::RklDpllCfgcr1(1));
    add(PllKind::Combo, 2, 0x46018, reg::RklDpllCfgcr0(2), reg::RklDpllCfgcr1(2));   // DPLL4
  } else if (p == P::Dg1) {
    for (uint8_t id = 0; id < 4; ++id) add(PllKind::Combo, id, reg::Dg1DpllEnable(id), reg::Dg1DpllCfgcr0(id), reg::Dg1DpllCfgcr1(id));
  } else if (p == P::AlderLakeS) {
    static constexpr uint32_t kEnableRegs[4] = {0x46010, 0x46014, 0x46018, 0x46030};
    for (uint8_t id = 0; id < 4; ++id) add(PllKind::Combo, id, kEnableRegs[id], reg::AdlsDpllCfgcr0(id), reg::AdlsDpllCfgcr1(id));
  } else if (p == P::Dg2) {
    for (uint8_t phy = 0; phy < 5; ++phy) add(PllKind::Snps, phy, phy < 4 ? reg::Dg2PllEnable(phy) : 0x46030);
  } else [[unlikely]] {
    return false;   // version 14+: the PLL is part of the PHY (12.6.5, 12.6.6)
  }
  if (info_.version >= 12) {
    const uint32_t hti = r_.read32(reg::kHdportState);
    if (hti != 0xFFFFFFFFu && (hti & 1u) != 0) {
      const uint32_t dpll_mask = (hti >> 12) & 0xFu;
      for (uint32_t i = 0; i < count_; ++i)
        if (plls_[i].kind == PllKind::Combo && plls_[i].id < 4 && ((dpll_mask >> plls_[i].id) & 1u)) hti_plls_ |= 1u << i;
      for (uint32_t phy = 0; phy < 15; ++phy)
        if (hti & reg::HdportDdiUsed(phy)) hti_phys_ |= 1u << phy;
    }
  }
  return true;
}

PllStatus IntelDisplaySklPll::wait(uint32_t offset, uint32_t mask, uint32_t expected, uint64_t timeout_us, PllStatus timeout_status) {
  uint32_t last = 0;
  const bool done = r_.poll32(offset, mask, expected, time_, timeout_us, kPollIntervalUs, &last);
  if (last == 0xFFFFFFFFu) [[unlikely]] return PllStatus::DeviceLost;   // a vanished device reads all ones, which looks like "locked"
  return done ? PllStatus::Ok : timeout_status;
}

int IntelDisplaySklPll::find(PllKind kind, uint8_t id) const {
  for (uint32_t i = 0; i < count_; ++i)
    if (plls_[i].kind == kind && plls_[i].id == id) return int(i);
  return -1;
}

PllStatus IntelDisplaySklPll::compute(const PllRequest& q, PllHwState* out) const {
  if (!info_.has_port(q.port) || q.port_clock == 0) [[unlikely]] return PllStatus::InvalidArgument;
  PllHwState s;
  s.output = q.output;
  s.port_clock = q.port_clock;
  s.afc_startup = q.afc_startup;
  const bool dp = q.output == PllOutput::Dp || q.output == PllOutput::Edp;
  const bool hdmi = q.output == PllOutput::Hdmi;
  bool ok = false;
  if (skylake(info_)) {
    s.kind = q.output == PllOutput::Edp ? PllKind::SklDpll0 : PllKind::SklDpll;
    ok = dp ? skl_dp_state(q.port_clock, q.ssc, &s.skl) : hdmi && skl_hdmi_state(q.port_clock, info_.reference_khz ? info_.reference_khz : 24000, &s.skl);
  } else if (broxton(info_)) {
    s.kind = PllKind::BxtPort;
    ok = dp ? bxt_dp_state(q.port_clock, &s.bxt) : hdmi && bxt_hdmi_state(q.port_clock, &s.bxt);
  } else if (info_.platform == P::Dg2) {
    s.kind = PllKind::Snps;
    s.ref_38_4 = q.port == kPortTc1 && q.dp_alt && dp;
    ok = snps_state(q.output, q.port_clock, s.ref_38_4, q.ssc, &s.snps);
  } else if (info_.version >= 11 && info_.version <= 13) {
    const uint8_t phy = port_to_phy(info_, q.port);
    if (phy_is_type_c(info_, phy)) {
      if (q.tbt) {
        s.kind = PllKind::Tbt;
        ok = q.output == PllOutput::Dp && tbt_clock_select(q.port_clock) != 0 && combo_tbt_state(info_, &s.combo);
      } else {
        const bool dekel = info_.version >= 12;
        s.kind = dekel ? PllKind::Dekel : PllKind::Mg;
        ok = (q.output == PllOutput::Dp || hdmi) && tc_pll_state(dekel, info_.reference_khz, q.port_clock, hdmi, dekel ? q.afc_startup : -1, &s.tc);
      }
    } else {
      s.kind = PllKind::Combo;
      ok = dp ? combo_dp_state(info_, q.port_clock, &s.combo)
              : (hdmi || q.output == PllOutput::Dsi) && combo_hdmi_state(info_, q.port_clock, &s.combo);
    }
  } else [[unlikely]] {
    return PllStatus::InvalidArgument;
  }
  if (!ok) return PllStatus::Unsupported;
  *out = s;
  return PllStatus::Ok;
}

bool IntelDisplaySklPll::candidate(uint32_t index, const PllRequest& q) const {
  const PllDesc& d = plls_[index];
  switch (d.kind) {
    case PllKind::SklDpll0: return q.output == PllOutput::Edp;
    case PllKind::SklDpll: return q.output != PllOutput::Edp;
    case PllKind::BxtPort: return d.id == q.port;
    case PllKind::Snps: return d.id == snps_phy_of(info_, q.port);
    case PllKind::Tbt: return q.tbt && port_to_tc(info_, q.port) != 0xFF;
    case PllKind::Mg:
    case PllKind::Dekel: return !q.tbt && port_to_tc(info_, q.port) == d.id;
    case PllKind::Combo: {
      const uint8_t phy = port_to_phy(info_, q.port);
      if (!phy_is_combo(info_, phy)) return false;
      const P p = info_.platform;
      if ((p == P::JasperLake || p == P::ElkhartLake) && q.port == kPortA && d.id == 2) return false;   // no DPLL4 for port A
      if (p == P::Dg1) return (phy < kPhyC) == (d.id < 2);                                         // A/B: DPLL0/1, C/D: DPLL2/3
      return true;
    }
  }
  return false;
}

PllStatus IntelDisplaySklPll::acquire(const PllRequest& q, const PllHwState& state, uint32_t* index) {
  kernel::ScopedMutex hold(mutex_);
  if (!info_.has_port(q.port)) [[unlikely]] return PllStatus::InvalidArgument;
  if (port_pll_[q.port] != kNoPll) [[unlikely]] return PllStatus::InvalidArgument;   // release the old PLL first
  const uint8_t phy = info_.platform == P::Dg2 ? snps_phy_of(info_, q.port) : port_to_phy(info_, q.port);
  if (hti_reserved_phy(phy)) [[unlikely]] return PllStatus::Reserved;
  // A PLL that already runs the identical state is shared (two outputs at one clock, MST streams).
  for (uint32_t i = 0; i < count_; ++i) {
    if (users_[i] == 0 || plls_[i].kind != state.kind || !candidate(i, q) || !states_[i].same_as(state)) continue;
    ++users_[i];
    port_pll_[q.port] = uint8_t(i);
    port_clock_[q.port] = state.port_clock;
    *index = i;
    return PllStatus::Ok;
  }
  for (uint32_t i = 0; i < count_; ++i) {
    if (users_[i] != 0 || plls_[i].kind != state.kind || hti_reserved_pll(i) || !candidate(i, q)) continue;
    const PllStatus status = enable_locked(i, state);
    if (status != PllStatus::Ok) [[unlikely]] return status;
    states_[i] = state;
    users_[i] = 1;
    port_pll_[q.port] = uint8_t(i);
    port_clock_[q.port] = state.port_clock;
    *index = i;
    return PllStatus::Ok;
  }
  return PllStatus::NoFreePll;
}

PllStatus IntelDisplaySklPll::release(uint8_t port) {
  kernel::ScopedMutex hold(mutex_);
  if (port >= kPortCount || port_pll_[port] == kNoPll) [[unlikely]] return PllStatus::NotAcquired;
  const uint32_t i = port_pll_[port];
  port_pll_[port] = kNoPll;
  if (users_[i] > 0) --users_[i];
  return users_[i] == 0 ? disable_locked(i) : PllStatus::Ok;
}

PllStatus IntelDisplaySklPll::enable(uint32_t index, const PllHwState& state) {
  kernel::ScopedMutex hold(mutex_);
  if (index >= count_ || plls_[index].kind != state.kind) [[unlikely]] return PllStatus::InvalidArgument;
  const PllStatus status = enable_locked(index, state);
  if (status == PllStatus::Ok) states_[index] = state;
  return status;
}

PllStatus IntelDisplaySklPll::disable(uint32_t index) {
  kernel::ScopedMutex hold(mutex_);
  if (index >= count_) [[unlikely]] return PllStatus::InvalidArgument;
  return disable_locked(index);
}

PllStatus IntelDisplaySklPll::enable_locked(uint32_t index, const PllHwState& s) {
  const PllDesc& d = plls_[index];
  switch (d.kind) {
    case PllKind::SklDpll0:
    case PllKind::SklDpll: return enable_skl(d, s);
    case PllKind::BxtPort: return enable_bxt(d, s);
    case PllKind::Combo:
    case PllKind::Tbt:
    case PllKind::Mg:
    case PllKind::Dekel: return enable_combo(index, d, s);
    case PllKind::Snps: return enable_snps(d, s);
  }
  return PllStatus::InvalidArgument;
}

// 12.4.1.
PllStatus IntelDisplaySklPll::enable_skl(const PllDesc& d, const PllHwState& s) {
  const uint32_t shift = 6u * d.id;
  r_.update32(reg::kDpllCtrl1, 0x3Fu << shift, s.skl.ctrl1_bits() << shift);
  if (d.kind == PllKind::SklDpll0) return PllStatus::Ok;   // running for the CD clock: only its DPLL_CTRL1 bits
  if (s.skl.hdmi) {
    r_.write32(d.cfgcr0, s.skl.cfgcr1);
    r_.write32(d.cfgcr1, s.skl.cfgcr2);
  }
  r_.set_bits32(d.enable, 1u << 31);
  if (const PllStatus w = wait(reg::kDpllStatus, reg::DpllLock(d.id), reg::DpllLock(d.id), kSklLockUs, PllStatus::LockTimeout); w != PllStatus::Ok) [[unlikely]] return w;
  return PllStatus::Ok;
}

// 12.4.2.
PllStatus IntelDisplaySklPll::enable_bxt(const PllDesc& d, const PllHwState& s) {
  uint32_t phy_index = 0, ch = 0;
  bxt_phy(info_, d.id, &phy_index, &ch);
  const BxtPllState& b = s.bxt;
  const bool glk = info_.platform == P::GeminiLake;
  r_.set_bits32(d.enable, kPortRefSel);
  if (glk) {
    r_.set_bits32(d.enable, kPortPowerEnable);
    if (const PllStatus w = wait(d.enable, kPortPowerState, kPortPowerState, kBxtUs, PllStatus::PowerTimeout); w != PllStatus::Ok) [[unlikely]] return w;
  }
  const uint32_t ebb4 = phy::BxtPortPllEbb4(phy_index, ch);
  r_.clear_bits32(ebb4, 1u << 13);
  r_.update32(phy::BxtPortPllEbb0(phy_index, ch), 0x7u << 13 | 0x1Fu << 8, phy::PortPllP1(b.p1) | phy::PortPllP2(b.p2));
  const uint32_t m2_frac = b.m2 & 0x3FFFFFu;
  r_.update32(phy::BxtPortPll(phy_index, ch, 0), 0xFFu, phy::PortPllM2Int(b.m2 >> 22));
  r_.update32(phy::BxtPortPll(phy_index, ch, 1), 0xFu << 8, phy::PortPllN(b.n));
  r_.update32(phy::BxtPortPll(phy_index, ch, 2), 0x3FFFFFu, phy::PortPllM2Frac(m2_frac));
  r_.update32(phy::BxtPortPll(phy_index, ch, 3), 1u << 16, m2_frac != 0 ? 1u << 16 : 0u);
  r_.update32(phy::BxtPortPll(phy_index, ch, 6), 0x7u << 16 | 0x1Fu << 8 | 0xFu,
              phy::PortPllGainCtl(b.gain_ctl) | phy::PortPllIntCoeff(b.int_coef) | phy::PortPllPropCoeff(b.prop_coef));
  r_.update32(phy::BxtPortPll(phy_index, ch, 8), 0x3FFu, phy::PortPllTargetCnt(b.target_cnt));
  r_.update32(phy::BxtPortPll(phy_index, ch, 9), 0x7u << 1, phy::PortPllLockThreshold(5));
  r_.update32(phy::BxtPortPll(phy_index, ch, 10), 1u << 27 | 0xFu << 10, 1u << 27 | phy::PortPllDcoAmp(15));
  r_.set_bits32(ebb4, 1u << 14);   // recalibrate
  r_.set_bits32(ebb4, 1u << 13);   // 10-bit clock enable
  r_.set_bits32(d.enable, kPortEnable);
  if (const PllStatus w = wait(d.enable, kPortLock, kPortLock, kBxtUs, PllStatus::LockTimeout); w != PllStatus::Ok) [[unlikely]] return w;
  if (glk) {
    // BXT_PORT_TX_DW5 lane 0 (PHY base + 0x514 + 0x400 * channel, status file gap) with DCC_DELAY_RANGE_2, written to the group.
    const uint32_t lane0 = r_.read32(kBxtPhyBase[phy_index] + 0x514u + 0x400u * ch);
    r_.write32(phy::BxtPortTxDw5Grp(phy_index, ch), lane0 | 1u << 8);
  }
  const uint32_t pcs = r_.read32(phy::BxtPortPcsDw12Ln01(phy_index, ch));
  r_.write32(phy::BxtPortPcsDw12Grp(phy_index, ch), (pcs & ~(0x1Fu | 1u << 6)) | (b.lanestagger & 0x1Fu) | 1u << 6);
  return PllStatus::Ok;
}

// 12.4.3 / 12.4.4: power, configuration, enable, lock.
PllStatus IntelDisplaySklPll::enable_combo(uint32_t index, const PllDesc& d, const PllHwState& s) {
  r_.set_bits32(d.enable, kPowerEnable);
  if (const PllStatus w = wait(d.enable, kPowerState, kPowerState, kComboUs, PllStatus::PowerTimeout); w != PllStatus::Ok) [[unlikely]] return w;
  if (d.kind == PllKind::Combo || d.kind == PllKind::Tbt) {
    r_.write32(d.cfgcr0, s.combo.cfgcr0);
    r_.write32(d.cfgcr1, s.combo.cfgcr1);
    if (d.kind == PllKind::Combo && info_.version >= 12 && s.afc_startup >= 0)
      r_.update32(reg::TglDpll0Div0(d.id), 0x7u << 25, reg::TglDpll0Div0AfcStartup(uint32_t(s.afc_startup)));
  } else {
    const PllStatus status = write_tc(d, s);
    if (status != PllStatus::Ok) [[unlikely]] return status;
  }
  r_.set_bits32(d.enable, kEnable);
  if (const PllStatus w = wait(d.enable, kLock, kLock, kComboUs, PllStatus::LockTimeout); w != PllStatus::Ok) [[unlikely]] return w;
  // Wa_16011069516: ADL-P A0, DPLL0.
  if (info_.platform == P::AlderLakeP && info_.stepping.known() && info_.stepping.code() == step('A', 0).code() && d.kind == PllKind::Combo &&
      d.id == 0)
    r_.set_bits32(reg::kTransCmtgChicken, 1u << 1);
  (void)index;
  return PllStatus::Ok;
}

PllStatus IntelDisplaySklPll::write_tc(const PllDesc& d, const PllHwState& s) {
  const TcPllState& t = s.tc;
  const uint32_t tc = d.id;
  constexpr uint32_t kRefclkinMask = 0x7u << 8, kCoreMask = 0xFFu << 8, kHsMask = 1u << 16 | 3u << 14 | 3u << 12 | 0xFu << 8;
  if (d.kind == PllKind::Mg) {
    r_.update32(phy::MgRefclkinCtl(tc), kRefclkinMask, t.refclkin);
    r_.update32(phy::MgClktop2Coreclkctl1(tc), kCoreMask, t.coreclkctl1);
    r_.update32(phy::MgClktop2Hsclkctl(tc), kHsMask, t.hsclkctl);
    r_.write32(phy::MgPllDiv0(tc), t.div0);
    r_.write32(phy::MgPllDiv1(tc), t.div1_reg);
    r_.write32(phy::MgPllLf(tc), t.lf);
    r_.write32(phy::MgPllFracLock(tc), t.frac_lock);
    r_.write32(phy::MgPllSsc(tc), t.ssc);
    if (t.bias_mask != 0) r_.update32(phy::MgPllBias(tc), t.bias_mask, t.bias);
    if (t.tdc_mask != 0) r_.update32(phy::MgPllTdcColdstBias(tc), t.tdc_mask, t.tdc_coldst_bias);
    return PllStatus::Ok;
  }
  if (dekel_ == nullptr) [[unlikely]] return PllStatus::PhyAccessFailed;
  const struct {
    uint32_t offset, mask, value;
  } writes[] = {
      {phy::DklRefclkinCtl(tc), kRefclkinMask, t.refclkin},
      {phy::DklClktop2Coreclkctl1(tc), kCoreMask, t.coreclkctl1},
      {kDklClktop2Hsclkctl, kHsMask, t.hsclkctl},
      {phy::DklPllDiv0(tc), t.div0_mask, t.div0},
      {phy::DklPllDiv1(tc), t.div1_mask, t.div1_reg},
      {phy::DklPllSsc(tc), t.ssc_mask, t.ssc},
      {phy::DklPllBias(tc), t.bias_mask, t.bias},
      {phy::DklPllTdcColdstBias(tc), t.tdc_mask, t.tdc_coldst_bias},
  };
  for (const auto& w : writes)
    if (!dekel_->rmw(tc, w.offset, w.mask, w.value & w.mask)) [[unlikely]] return PllStatus::PhyAccessFailed;
  return PllStatus::Ok;
}

// 12.4.5.
PllStatus IntelDisplaySklPll::enable_snps(const PllDesc& d, const PllHwState& s) {
  const uint32_t p = d.id;
  const pll_tables::SnpsState& m = s.snps;
  r_.write32(phy::SnpsPhyMpllbCp(p), m.cp);
  r_.write32(phy::SnpsPhyMpllbDiv(p), m.div);
  r_.write32(phy::SnpsPhyMpllbDiv2(p), m.div2);
  r_.write32(phy::SnpsPhyMpllbSscen(p), m.sscen);
  r_.write32(phy::SnpsPhyMpllbSscstep(p), m.sscstep);
  r_.write32(phy::SnpsPhyMpllbFracn1(p), m.fracn1);
  r_.write32(phy::SnpsPhyMpllbFracn2(p), m.fracn2);
  r_.set_bits32(d.enable, kEnable);
  r_.write32(phy::SnpsPhyMpllbDiv(p), m.div | 1u << 31);   // FORCE_EN only after the enable (the PLL has sampled the dividers)
  if (const PllStatus w = wait(d.enable, kLock, kLock, kSnpsUs, PllStatus::LockTimeout); w != PllStatus::Ok) [[unlikely]] return w;
  return PllStatus::Ok;
}

PllStatus IntelDisplaySklPll::disable_locked(uint32_t index) {
  const PllDesc& d = plls_[index];
  switch (d.kind) {
    case PllKind::SklDpll0: return PllStatus::Ok;   // the CD clock keeps it running
    case PllKind::SklDpll: r_.clear_bits32(d.enable, 1u << 31); return PllStatus::Ok;
    case PllKind::BxtPort:
      r_.clear_bits32(d.enable, kPortEnable);
      if (info_.platform == P::GeminiLake) {
        r_.clear_bits32(d.enable, kPortPowerEnable);
        if (const PllStatus w = wait(d.enable, kPortPowerState, 0, kBxtUs, PllStatus::PowerTimeout); w != PllStatus::Ok) [[unlikely]] return w;
      }
      return PllStatus::Ok;
    case PllKind::Combo:
    case PllKind::Tbt:
    case PllKind::Mg:
    case PllKind::Dekel:
      r_.clear_bits32(d.enable, kEnable);
      if (const PllStatus w = wait(d.enable, kLock, 0, kComboUs, PllStatus::LockTimeout); w != PllStatus::Ok) [[unlikely]] return w;
      r_.clear_bits32(d.enable, kPowerEnable);
      if (const PllStatus w = wait(d.enable, kPowerState, 0, kComboUs, PllStatus::PowerTimeout); w != PllStatus::Ok) [[unlikely]] return w;
      return PllStatus::Ok;
    case PllKind::Snps:
      r_.clear_bits32(d.enable, kEnable);
      r_.clear_bits32(phy::SnpsPhyMpllbDiv(d.id), 1u << 31);
      if (const PllStatus w = wait(d.enable, kLock, 0, kSnpsUs, PllStatus::LockTimeout); w != PllStatus::Ok) [[unlikely]] return w;
      return PllStatus::Ok;
  }
  return PllStatus::InvalidArgument;
}

// ------------------------------------------------------------------ routing

bool IntelDisplaySklPll::combo_route_location(uint8_t phy, uint32_t* reg_offset, uint32_t* shift, uint32_t* off) const {
  const P p = info_.platform;
  *reg_offset = kDpclka;
  if (p == P::RocketLake) {
    static constexpr uint8_t kShift[4] = {0, 2, 4, 27};
    if (phy > kPhyD) [[unlikely]] return false;
    *shift = kShift[phy], *off = 10u + phy;
  } else if (p == P::Dg1) {
    if (phy > kPhyD) [[unlikely]] return false;
    *reg_offset = phy < kPhyC ? 0x164280u : 0x16C280u;
    *shift = 2u * (phy % 2u), *off = 10u + phy % 2u;
  } else if (p == P::AlderLakeS) {
    if (phy > kPhyE) [[unlikely]] return false;
    *reg_offset = phy < kPhyD ? 0x164280u : 0x1642BCu;
    *shift = 2u * (phy % 3u), *off = kIclClockOff[phy];
  } else {
    if (phy > kPhyE) [[unlikely]] return false;
    *shift = 2u * (phy & 3u), *off = kIclClockOff[phy];
  }
  return true;
}

PllStatus IntelDisplaySklPll::route_combo(uint8_t phy, uint8_t select) {
  uint32_t reg_offset = 0, shift = 0, off = 0;
  if (!combo_route_location(phy, &reg_offset, &shift, &off)) [[unlikely]] return PllStatus::InvalidArgument;
  if (info_.platform == P::Dg1) select %= 2;   // DG1: two DPLLs per DPCLKA register (A/B: 0/1, C/D: 2/3)
  // Select first, then ungate: two read-modify-writes, under mutex_.
  r_.update32(reg_offset, 3u << shift, uint32_t(select & 3u) << shift);
  r_.clear_bits32(reg_offset, 1u << off);
  return PllStatus::Ok;
}

PllStatus IntelDisplaySklPll::route(uint8_t port) {
  kernel::ScopedMutex hold(mutex_);
  if (!info_.has_port(port)) [[unlikely]] return PllStatus::InvalidArgument;
  if (port_pll_[port] == kNoPll) [[unlikely]] return PllStatus::NotAcquired;
  const PllDesc& d = plls_[port_pll_[port]];
  switch (d.kind) {
    case PllKind::SklDpll0:
    case PllKind::SklDpll: {
      const uint32_t n = port;
      r_.update32(reg::kDpllCtrl2, 0x7u << (3 * n) | 1u << (15 + n), 1u << (3 * n) | uint32_t(d.id) << (3 * n + 1));
      return PllStatus::Ok;
    }
    case PllKind::BxtPort:
    case PllKind::Snps: return PllStatus::Ok;   // each port (PHY) has its own PLL
    case PllKind::Combo: {
      const P p = info_.platform;
      if ((p == P::JasperLake || p == P::ElkhartLake) && port == kPortD) r_.update32(reg::DdiClkSel(port), 0xFu << 28, kClkSelMg << 28);
      return route_combo(port_to_phy(info_, port), d.id);
    }
    case PllKind::Tbt:
    case PllKind::Mg:
    case PllKind::Dekel: {
      const uint8_t tc = port_to_tc(info_, port);
      if (tc == 0xFF) [[unlikely]] return PllStatus::InvalidArgument;
      const uint32_t select = d.kind == PllKind::Tbt ? tbt_clock_select(port_clock_[port]) : kClkSelMg;
      if (select == 0) [[unlikely]] return PllStatus::Unsupported;
      r_.update32(reg::DdiClkSel(port), 0xFu << 28, select << 28);
      r_.clear_bits32(kDpclka, 1u << (tc < 3 ? 12u + tc : 21u + (tc - 3u)));
      return PllStatus::Ok;
    }
  }
  return PllStatus::InvalidArgument;
}

PllStatus IntelDisplaySklPll::unroute(uint8_t port) {
  kernel::ScopedMutex hold(mutex_);
  if (!info_.has_port(port)) [[unlikely]] return PllStatus::InvalidArgument;
  if (skylake(info_)) {
    r_.set_bits32(reg::kDpllCtrl2, 1u << (15 + port));
    return PllStatus::Ok;
  }
  if (broxton(info_) || info_.platform == P::Dg2) return PllStatus::Ok;
  if (info_.version < 11 || info_.version > 13) [[unlikely]] return PllStatus::InvalidArgument;
  const uint8_t phy = port_to_phy(info_, port);
  const uint8_t tc = port_to_tc(info_, port);
  if (tc != 0xFF) {
    r_.set_bits32(kDpclka, 1u << (tc < 3 ? 12u + tc : 21u + (tc - 3u)));
    r_.update32(reg::DdiClkSel(port), 0xFu << 28, kClkSelNone);
    return PllStatus::Ok;
  }
  const P p = info_.platform;
  uint32_t reg_offset = kDpclka, off = 0;
  if (p == P::RocketLake) off = 10u + phy;
  else if (p == P::Dg1) reg_offset = phy < kPhyC ? 0x164280u : 0x16C280u, off = 10u + phy % 2u;
  else if (p == P::AlderLakeS) reg_offset = phy < kPhyD ? 0x164280u : 0x1642BCu, off = phy <= kPhyE ? kIclClockOff[phy] : 0u;
  else off = phy <= kPhyE ? kIclClockOff[phy] : 0u;
  if (off == 0 || (p == P::RocketLake || p == P::Dg1 ? phy > kPhyD : phy > kPhyE)) [[unlikely]] return PllStatus::InvalidArgument;
  r_.set_bits32(reg_offset, 1u << off);
  if ((p == P::JasperLake || p == P::ElkhartLake) && port == kPortD) r_.update32(reg::DdiClkSel(port), 0xFu << 28, kClkSelNone);
  return PllStatus::Ok;
}

PllStatus IntelDisplaySklPll::select_transcoder_clock(uint8_t transcoder, uint8_t port) {
  if (transcoder > kTranscoderD || !info_.has_transcoder(transcoder) || !info_.has_port(port)) [[unlikely]] return PllStatus::InvalidArgument;
  kernel::ScopedMutex hold(mutex_);
  if (info_.version <= 11) r_.update32(reg::TransClkSel(transcoder), 0x7u << 29, uint32_t(port + 1) << 29);
  else if (info_.version == 12) r_.update32(reg::TransClkSel(transcoder), 0xFu << 28, uint32_t(port + 1) << 28);
  else r_.update32(reg::TransClkSel(transcoder), 0xFu << 28, uint32_t(port_to_phy(info_, port) + 1) << 28);
  return PllStatus::Ok;
}

PllStatus IntelDisplaySklPll::clear_transcoder_clock(uint8_t transcoder) {
  if (transcoder > kTranscoderD || !info_.has_transcoder(transcoder)) [[unlikely]] return PllStatus::InvalidArgument;
  kernel::ScopedMutex hold(mutex_);
  r_.update32(reg::TransClkSel(transcoder), info_.version <= 11 ? 0x7u << 29 : 0xFu << 28, 0);
  return PllStatus::Ok;
}

// ------------------------------------------------------------------ read-out

PllStatus IntelDisplaySklPll::read_tc(const PllDesc& d, TcPllState* t) {
  const uint32_t tc = d.id;
  t->dekel = d.kind == PllKind::Dekel;
  if (d.kind == PllKind::Mg) {
    t->refclkin = r_.read32(phy::MgRefclkinCtl(tc));
    t->coreclkctl1 = r_.read32(phy::MgClktop2Coreclkctl1(tc));
    t->hsclkctl = r_.read32(phy::MgClktop2Hsclkctl(tc));
    t->div0 = r_.read32(phy::MgPllDiv0(tc));
    t->div1_reg = r_.read32(phy::MgPllDiv1(tc));
    t->lf = r_.read32(phy::MgPllLf(tc));
    t->frac_lock = r_.read32(phy::MgPllFracLock(tc));
    t->ssc = r_.read32(phy::MgPllSsc(tc));
    t->bias = r_.read32(phy::MgPllBias(tc));
    t->tdc_coldst_bias = r_.read32(phy::MgPllTdcColdstBias(tc));
    return PllStatus::Ok;
  }
  if (dekel_ == nullptr) [[unlikely]] return PllStatus::PhyAccessFailed;
  const struct {
    uint32_t offset;
    uint32_t* value;
  } reads[] = {
      {phy::DklRefclkinCtl(tc), &t->refclkin}, {phy::DklClktop2Coreclkctl1(tc), &t->coreclkctl1}, {kDklClktop2Hsclkctl, &t->hsclkctl},
      {phy::DklPllDiv0(tc), &t->div0},         {phy::DklPllDiv1(tc), &t->div1_reg},               {phy::DklPllSsc(tc), &t->ssc},
      {phy::DklPllBias(tc), &t->bias},         {phy::DklPllTdcColdstBias(tc), &t->tdc_coldst_bias},
  };
  for (const auto& rd : reads)
    if (!dekel_->read(tc, rd.offset, rd.value)) [[unlikely]] return PllStatus::PhyAccessFailed;
  return PllStatus::Ok;
}

PllStatus IntelDisplaySklPll::read_routing(uint8_t port, int* index) {
  kernel::ScopedMutex hold(mutex_);
  *index = -1;
  if (!info_.has_port(port) || count_ == 0) [[unlikely]] return PllStatus::InvalidArgument;
  // The PLL a port owns outright (Broxton/Gemini Lake port PLLs, DG2 MPLLB): routed when it runs.
  const auto own = [&](int pll) {
    if (pll < 0) [[unlikely]] return PllStatus::InvalidArgument;
    const uint32_t control = r_.read32(plls_[pll].enable);
    if (control == 0xFFFFFFFFu) [[unlikely]] return PllStatus::DeviceLost;
    if (control & kEnable) *index = pll;
    return PllStatus::Ok;
  };
  if (skylake(info_)) {
    const uint32_t ctrl2 = r_.read32(reg::kDpllCtrl2);
    if (ctrl2 == 0xFFFFFFFFu) [[unlikely]] return PllStatus::DeviceLost;
    const uint32_t n = port;
    if ((ctrl2 >> (15 + n)) & 1u) return PllStatus::Ok;          // clock off
    if (((ctrl2 >> (3 * n)) & 1u) == 0) return PllStatus::Ok;    // no selection override: not routed by a driver
    const uint8_t id = uint8_t((ctrl2 >> (3 * n + 1)) & 3u);
    *index = find(id == 0 ? PllKind::SklDpll0 : PllKind::SklDpll, id);
    return PllStatus::Ok;
  }
  if (broxton(info_)) return own(find(PllKind::BxtPort, port));
  if (info_.platform == P::Dg2) return own(find(PllKind::Snps, snps_phy_of(info_, port)));
  if (info_.version < 11 || info_.version > 13) [[unlikely]] return PllStatus::Unsupported;
  const uint8_t tc = port_to_tc(info_, port);
  if (tc != 0xFF) {
    const uint32_t dpclka = r_.read32(kDpclka), clk_sel = r_.read32(reg::DdiClkSel(port));
    if (dpclka == 0xFFFFFFFFu || clk_sel == 0xFFFFFFFFu) [[unlikely]] return PllStatus::DeviceLost;
    if ((dpclka >> (tc < 3 ? 12u + tc : 21u + (tc - 3u))) & 1u) return PllStatus::Ok;   // gated
    const uint32_t select = clk_sel >> 28;
    if (select == kClkSelMg) *index = find(info_.platform == P::IceLake ? PllKind::Mg : PllKind::Dekel, tc);
    else if (select >= 0xC) *index = find(PllKind::Tbt, 2);
    return PllStatus::Ok;
  }
  uint32_t reg_offset = 0, shift = 0, off = 0;
  const uint8_t phy = port_to_phy(info_, port);
  if (!combo_route_location(phy, &reg_offset, &shift, &off)) [[unlikely]] return PllStatus::InvalidArgument;
  const uint32_t value = r_.read32(reg_offset);
  if (value == 0xFFFFFFFFu) [[unlikely]] return PllStatus::DeviceLost;
  if ((value >> off) & 1u) return PllStatus::Ok;   // gated
  uint8_t select = uint8_t((value >> shift) & 3u);
  if (info_.platform == P::Dg1 && phy >= kPhyC) select = uint8_t(select + 2u);
  *index = find(PllKind::Combo, select);
  return PllStatus::Ok;
}

PllStatus IntelDisplaySklPll::adopt(uint8_t port, uint32_t index, const PllHwState& state) {
  kernel::ScopedMutex hold(mutex_);
  if (!info_.has_port(port) || index >= count_ || plls_[index].kind != state.kind) [[unlikely]] return PllStatus::InvalidArgument;
  if (port_pll_[port] != kNoPll) [[unlikely]] return PllStatus::InvalidArgument;
  // A PLL another port already adopted must run the same state (a Thunderbolt PLL serves ports at different link rates).
  if (users_[index] != 0 && state.kind != PllKind::Tbt && !states_[index].same_as(state)) [[unlikely]] return PllStatus::InvalidArgument;
  uint32_t port_clock = state.port_clock;
  if (state.kind == PllKind::Tbt) {
    // Each Thunderbolt port runs its own link rate, the inverse of tbt_clock_select() on its DDI_CLK_SEL.
    static constexpr uint32_t kTbtClock[4] = {162000, 270000, 540000, 810000};
    const uint32_t select = r_.read32(reg::DdiClkSel(port)) >> 28;
    if (select < 0xC) [[unlikely]] return PllStatus::InvalidArgument;   // (also a device reading all-ones: 0xF is a valid select)
    port_clock = kTbtClock[select - 0xC];
  }
  if (users_[index] == 0) states_[index] = state;
  ++users_[index];
  port_pll_[port] = uint8_t(index);
  port_clock_[port] = port_clock;
  return PllStatus::Ok;
}

PllStatus IntelDisplaySklPll::disown(uint8_t port) {
  kernel::ScopedMutex hold(mutex_);
  if (port >= kPortCount || port_pll_[port] == kNoPll) [[unlikely]] return PllStatus::NotAcquired;
  const uint32_t i = port_pll_[port];
  port_pll_[port] = kNoPll;
  if (users_[i] > 0) --users_[i];
  return PllStatus::Ok;
}

uint32_t IntelDisplaySklPll::port_clock(uint8_t port) const { return port < kPortCount && port_pll_[port] != kNoPll ? port_clock_[port] : 0; }

PllStatus IntelDisplaySklPll::read_out(uint32_t index, PllHwState* out, bool* enabled) {
  kernel::ScopedMutex hold(mutex_);
  if (index >= count_) [[unlikely]] return PllStatus::InvalidArgument;
  const PllDesc& d = plls_[index];
  PllHwState s;
  s.kind = d.kind;
  const uint32_t control = r_.read32(d.enable);
  *enabled = (control >> 31) & 1u;
  switch (d.kind) {
    case PllKind::SklDpll0:
    case PllKind::SklDpll: {
      const uint32_t bits = (r_.read32(reg::kDpllCtrl1) >> (6u * d.id)) & 0x3Fu;
      const bool hdmi = (bits >> 5) & 1u;
      s.skl = skl_state_from_registers(bits, hdmi ? r_.read32(d.cfgcr0) : 0, hdmi ? r_.read32(d.cfgcr1) : 0);
      s.output = d.kind == PllKind::SklDpll0 ? PllOutput::Edp : hdmi ? PllOutput::Hdmi : PllOutput::Dp;
      s.port_clock = skl_port_clock(s.skl, info_.reference_khz ? info_.reference_khz : 24000);
      break;
    }
    case PllKind::BxtPort: {
      uint32_t phy_index = 0, ch = 0;
      bxt_phy(info_, d.id, &phy_index, &ch);
      const uint32_t ebb0 = r_.read32(phy::BxtPortPllEbb0(phy_index, ch));
      const uint32_t m2_int = r_.read32(phy::BxtPortPll(phy_index, ch, 0)) & 0xFFu;
      const uint32_t n = (r_.read32(phy::BxtPortPll(phy_index, ch, 1)) >> 8) & 0xFu;
      const uint32_t m2_frac = r_.read32(phy::BxtPortPll(phy_index, ch, 2)) & 0x3FFFFFu;
      const bool frac_en = (r_.read32(phy::BxtPortPll(phy_index, ch, 3)) >> 16) & 1u;
      const uint32_t coeff = r_.read32(phy::BxtPortPll(phy_index, ch, 6));
      s.bxt.p1 = uint8_t((ebb0 >> 13) & 7u);
      s.bxt.p2 = uint8_t((ebb0 >> 8) & 0x1Fu);
      s.bxt.n = uint8_t(n);
      s.bxt.m2 = m2_int << 22 | (frac_en ? m2_frac : 0u);
      s.bxt.prop_coef = uint8_t(coeff & 0xFu);
      s.bxt.int_coef = uint8_t((coeff >> 8) & 0x1Fu);
      s.bxt.gain_ctl = uint8_t((coeff >> 16) & 7u);
      s.bxt.target_cnt = uint16_t(r_.read32(phy::BxtPortPll(phy_index, ch, 8)) & 0x3FFu);
      s.bxt.lanestagger = uint8_t(r_.read32(phy::BxtPortPcsDw12Ln01(phy_index, ch)) & 0x1Fu);
      if (bxt_clocks(&s.bxt)) s.port_clock = s.bxt.port_clock;
      break;
    }
    case PllKind::Combo:
    case PllKind::Tbt:
      s.combo.cfgcr0 = r_.read32(d.cfgcr0);
      s.combo.cfgcr1 = r_.read32(d.cfgcr1);
      s.port_clock = combo_port_clock(info_, s.combo.cfgcr0, s.combo.cfgcr1);
      break;
    case PllKind::Mg:
    case PllKind::Dekel: {
      const PllStatus status = read_tc(d, &s.tc);
      if (status != PllStatus::Ok) [[unlikely]] return status;
      s.port_clock = tc_pll_port_clock(s.tc, info_.reference_khz);
      break;
    }
    case PllKind::Snps: {
      const uint32_t p = d.id;
      s.snps.ref_control = r_.read32(phy::SnpsPhyRefControl(p));
      s.snps.cp = r_.read32(phy::SnpsPhyMpllbCp(p));
      s.snps.div = r_.read32(phy::SnpsPhyMpllbDiv(p)) & ~(1u << 31);   // without FORCE_EN
      s.snps.div2 = r_.read32(phy::SnpsPhyMpllbDiv2(p));
      s.snps.sscen = r_.read32(phy::SnpsPhyMpllbSscen(p));
      s.snps.sscstep = r_.read32(phy::SnpsPhyMpllbSscstep(p));
      s.snps.fracn1 = r_.read32(phy::SnpsPhyMpllbFracn1(p));
      s.snps.fracn2 = r_.read32(phy::SnpsPhyMpllbFracn2(p));
      s.ref_38_4 = (s.snps.ref_control >> 27) == 1;   // REF_RANGE: 3 at 100 MHz, 1 at 38.4 MHz
      s.port_clock = snps_port_clock(s.snps, s.ref_38_4);
      s.snps.clock = s.port_clock;
      break;
    }
  }
  *out = s;
  return PllStatus::Ok;
}

}  // namespace hardware::intel_display_skl
