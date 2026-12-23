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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklComboPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

using P = Platform;

// 12.6.1 step 3: (voltage code, process code) -> values. Voltage 0 = 0.85 V, 1 = 0.95 V, 2 = 1.05 V; process 0 = dot-0, 1 = dot-1.
struct ProcmonRow {
  uint8_t voltage, process;
  ProcmonValues values;
};
constexpr ProcmonRow kProcmon[] = {
    {0, 0, {0x00000000, 0x62AB67BB, 0x51914F96}},
    {1, 0, {0x00000000, 0x86E172C7, 0x77CA5EAB}},
    {1, 1, {0x00000000, 0x93F87FE1, 0x8AE871C5}},
    {2, 0, {0x00000000, 0x98FA82DD, 0x89E46DC1}},
    {2, 1, {0x00440000, 0x9A00AB25, 0x8AE38FF1}},
};

constexpr uint8_t kMaxComboPhy = kPhyE;

uint32_t tx_dw8_bits() { return phy::kIclPortTxDw8OdccClkSel.mask() | phy::kIclPortTxDw8OdccClkDivSelDiv2; }
uint32_t tx_dw8_mask() { return phy::kIclPortTxDw8OdccClkSel.mask() | phy::kIclPortTxDw8OdccClkDivSelMask.mask(); }

}  // namespace

ProcmonValues combo_procmon_values(uint32_t comp_dw3, bool* fallback) {
  const uint32_t voltage = phy::kVoltageInfoMask.take(comp_dw3), process = phy::kProcessInfoMask.take(comp_dw3);
  for (const ProcmonRow& row : kProcmon) {
    if (row.voltage == voltage && row.process == process) {
      *fallback = false;
      return row.values;
    }
  }
  *fallback = true;
  return kProcmon[0].values;
}

bool combo_phy_has_misc(const DisplayInfo& info, uint8_t phy) {
  if (!phy_is_combo(info, phy)) return false;
  if (info.platform == P::AlderLakeS) return phy == kPhyA;
  if (info.platform == P::JasperLake || info.platform == P::ElkhartLake || info.platform == P::RocketLake || info.platform == P::Dg1) {
    return phy <= kPhyB;
  }
  return true;
}

bool combo_phy_is_master(const DisplayInfo& info, uint8_t phy) {
  if (!phy_is_combo(info, phy)) return false;
  if (phy == kPhyA) return true;
  if (info.platform == P::AlderLakeS) return phy == kPhyD;
  if (info.platform == P::Dg1 || info.platform == P::RocketLake) return phy == kPhyC;
  return false;
}

bool combo_lane_power_down(uint32_t lanes, bool reversal, bool dsi, uint32_t* field) {
  // [lanes - 1]; 0xFF: not in the table.
  constexpr uint8_t kNormal[4] = {0xE, 0xC, 0xFF, 0x0}, kReversed[4] = {0x7, 0x3, 0xFF, 0x0}, kDsi[4] = {0xB, 0xA, 0x8, 0x0};
  if (lanes == 0 || lanes > 4) [[unlikely]] return false;
  const uint8_t value = dsi ? kDsi[lanes - 1] : reversal ? kReversed[lanes - 1] : kNormal[lanes - 1];
  if (value == 0xFF) [[unlikely]] return false;
  *field = value;
  return true;
}

bool IntelDisplaySklComboPhy::exists(uint8_t phy) const { return phy <= kMaxComboPhy && phy_is_combo(info_, phy); }

bool IntelDisplaySklComboPhy::hardware_initialised(uint8_t phy) {
  if (!exists(phy)) return false;
  if (combo_phy_has_misc(info_, phy) && (r_.read32(reg::IclPhyMisc(phy)) & reg::kIclPhyMiscDeIoCompPwrDown.mask())) return false;
  return (r_.read32(phy::IclPortCompDw0(phy)) & phy::kCompInit.mask()) != 0;
}

bool IntelDisplaySklComboPhy::verify(uint8_t phy) {
  if (!hardware_initialised(phy)) return false;
  bool ok = true;
  if (combo_phy_has_misc(info_, phy) && (info_.platform == P::JasperLake || info_.platform == P::ElkhartLake) && phy == kPhyA) {
    const bool mux = (r_.read32(reg::IclPhyMisc(phy)) & reg::kIclPhyMiscMuxDdid.mask()) != 0;
    ok &= mux == ddi_d_external_;
  }
  if (info_.version >= 12) {
    ok &= (r_.read32(phy::IclPortTxDw8Ln(0, phy)) & tx_dw8_mask()) == tx_dw8_bits();
    ok &= (r_.read32(phy::IclPortPcsDw1Ln(0, phy)) & phy::kDccModeSelectMask.mask()) == phy::kRunDccOnce;
  }
  bool fallback = false;
  const ProcmonValues want = combo_procmon_values(r_.read32(phy::IclPortCompDw3(phy)), &fallback);
  ok &= (r_.read32(phy::IclPortCompDw1(phy)) & kProcmonDw1Mask) == want.dw1;
  ok &= r_.read32(phy::IclPortCompDw9(phy)) == want.dw9;
  ok &= r_.read32(phy::IclPortCompDw10(phy)) == want.dw10;
  if (combo_phy_is_master(info_, phy)) ok &= (r_.read32(phy::IclPortCompDw8(phy)) & phy::kIrefgen.mask()) != 0;
  ok &= (r_.read32(phy::IclPortClDw5(phy)) & phy::kClPowerDownEnable.mask()) != 0;
  return ok;
}

void IntelDisplaySklComboPhy::init_phy(uint8_t phy) {
  if (!exists(phy)) return;
  if (combo_phy_has_misc(info_, phy)) {
    uint32_t misc = r_.read32(reg::IclPhyMisc(phy));
    if ((info_.platform == P::JasperLake || info_.platform == P::ElkhartLake) && phy == kPhyA) {
      misc = ddi_d_external_ ? misc | reg::kIclPhyMiscMuxDdid.mask() : misc & ~reg::kIclPhyMiscMuxDdid.mask();
    }
    r_.write32(reg::IclPhyMisc(phy), misc & ~reg::kIclPhyMiscDeIoCompPwrDown.mask());
  }
  if (info_.version >= 12) {
    // The group registers are write-only broadcasts: read lane 0, write the group.
    const uint32_t dw8 = r_.read32(phy::IclPortTxDw8Ln(0, phy));
    r_.write32(phy::IclPortTxDw8Grp(phy), (dw8 & ~tx_dw8_mask()) | tx_dw8_bits());
    const uint32_t pcs = r_.read32(phy::IclPortPcsDw1Ln(0, phy));
    r_.write32(phy::IclPortPcsDw1Grp(phy), (pcs & ~phy::kDccModeSelectMask.mask()) | phy::kRunDccOnce);
  }
  bool fallback = false;
  const ProcmonValues values = combo_procmon_values(r_.read32(phy::IclPortCompDw3(phy)), &fallback);
  procmon_fallbacks_ += fallback;
  r_.update32(phy::IclPortCompDw1(phy), kProcmonDw1Mask, values.dw1);
  r_.write32(phy::IclPortCompDw9(phy), values.dw9);
  r_.write32(phy::IclPortCompDw10(phy), values.dw10);
  if (combo_phy_is_master(info_, phy)) r_.set_bits32(phy::IclPortCompDw8(phy), phy::kIrefgen.mask());
  r_.set_bits32(phy::IclPortCompDw0(phy), phy::kCompInit.mask());
  r_.set_bits32(phy::IclPortClDw5(phy), phy::kClPowerDownEnable.mask());
}

void IntelDisplaySklComboPhy::uninit_phy(uint8_t phy) {
  if (!exists(phy)) return;
  if (combo_phy_has_misc(info_, phy)) {
    uint32_t misc = r_.read32(reg::IclPhyMisc(phy));
    if ((info_.platform == P::JasperLake || info_.platform == P::ElkhartLake) && phy == kPhyA) misc &= ~reg::kIclPhyMiscMuxDdid.mask();
    r_.write32(reg::IclPhyMisc(phy), misc | reg::kIclPhyMiscDeIoCompPwrDown.mask());
  }
  r_.clear_bits32(phy::IclPortCompDw0(phy), phy::kCompInit.mask());
}

uint32_t IntelDisplaySklComboPhy::init_all(uint32_t skip) {
  uint32_t done = 0;
  // Two passes: masters, then slaves.
  for (uint32_t pass = 0; pass < 2; ++pass) {
    for (uint8_t phy = 0; phy <= kMaxComboPhy; ++phy) {
      if (!exists(phy) || ((skip >> phy) & 1u) || combo_phy_is_master(info_, phy) != (pass == 0)) continue;
      if (verify(phy)) continue;
      init_phy(phy);
      done |= 1u << phy;
    }
  }
  return done;
}

void IntelDisplaySklComboPhy::uninit_all() {
  for (uint32_t pass = 0; pass < 2; ++pass) {
    for (uint8_t phy = 0; phy <= kMaxComboPhy; ++phy) {
      if (!exists(phy) || combo_phy_is_master(info_, phy) != (pass == 1)) continue;
      uninit_phy(phy);
    }
  }
}

bool IntelDisplaySklComboPhy::power_down_lanes(uint8_t phy, uint32_t lanes, bool reversal, bool dsi) {
  uint32_t field = 0;
  if (!exists(phy) || !combo_lane_power_down(lanes, reversal, dsi, &field)) [[unlikely]] return false;
  r_.update32(phy::IclPortClDw10(phy), phy::kPwrDownLnMask.mask(), phy::kPwrDownLnMask.place(field));
  return true;
}

}  // namespace hardware::intel_display_skl
