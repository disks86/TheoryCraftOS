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
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBufTrans.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbtPanel.hpp"

namespace hardware::intel_display_skl {
namespace {

using T = BufTransTable;
namespace bt = buf_trans_tables;

constexpr uint32_t kTotalRows = sizeof(bt::kEntries) / sizeof(bt::kEntries[0]);

// The rows of one platform's group of the companion: the output, the eDP/HOBL/low-swing condition and the rate threshold have been
// folded into the functions below, which follow the companion top to bottom (first match wins).
T skylake_class(const DisplayInfo& info, const BufTransRequest& q) {
  const bool kaby = info.platform == Platform::KabyLake || info.platform == Platform::CoffeeLake || info.platform == Platform::CometLake;
  const bool edp_low = q.output == DdiOutput::Edp && q.low_vswing;
  if (info.ulx) {
    if (output_is_hdmi(q.output)) return T::SklYTransHdmi;
    if (edp_low) return T::SklYTransEdp;
    return kaby ? T::KblYTransDp : T::SklYTransDp;
  }
  if (info.ult) {
    if (output_is_hdmi(q.output)) return T::SklTransHdmi;
    if (edp_low) return T::SklUTransEdp;
    return kaby ? T::KblUTransDp : T::SklUTransDp;
  }
  if (output_is_hdmi(q.output)) return T::SklTransHdmi;
  if (edp_low) return T::SklTransEdp;
  return kaby ? T::KblTransDp : T::SklTransDp;
}

T broxton(const BufTransRequest& q) {
  if (output_is_hdmi(q.output)) return T::BxtTransHdmi;
  if (q.output == DdiOutput::Edp && q.low_vswing) return T::BxtTransEdp;
  return T::BxtTransDp;
}

// The combo PHY rows: HDMI first, then the eDP rows (rate above HBR2, HOBL, low swing), then DP.
struct ComboRows {
  T hdmi, edp_hbr3, edp_hobl, edp_low, dp_hbr2, dp_hbr;
  bool has_hobl;
};
T combo_from(const ComboRows& rows, const BufTransRequest& q) {
  if (output_is_hdmi(q.output)) return rows.hdmi;
  if (q.output == DdiOutput::Edp) {
    if (q.port_clock > 540000) return rows.edp_hbr3;
    if (rows.has_hobl && q.hobl) return rows.edp_hobl;
    if (q.low_vswing) return rows.edp_low;
  }
  return q.port_clock > 270000 ? rows.dp_hbr2 : rows.dp_hbr;
}

bool combo(const DisplayInfo& info, const BufTransRequest& q, T* out) {
  const bool hdmi = output_is_hdmi(q.output);
  const bool edp_low = q.output == DdiOutput::Edp && q.low_vswing;
  switch (info.platform) {
    case Platform::IceLake:
      if (hdmi) *out = T::IclComboPhyTransHdmi;
      else if (q.output == DdiOutput::Edp && q.port_clock > 540000) *out = T::IclComboPhyTransDpHbr2EdpHbr3;
      else if (edp_low) *out = T::IclComboPhyTransEdpHbr2;
      else *out = T::IclComboPhyTransDpHbr2EdpHbr3;
      return true;
    case Platform::ElkhartLake:
      if (hdmi) *out = T::IclComboPhyTransHdmi;
      else if (edp_low) *out = q.port_clock > 270000 ? T::EhlComboPhyTransEdpHbr2 : T::IclComboPhyTransEdpHbr2;
      else *out = T::EhlComboPhyTransDp;
      return true;
    case Platform::JasperLake:
      if (hdmi) *out = T::IclComboPhyTransHdmi;
      else if (edp_low) *out = q.port_clock > 270000 ? T::JslComboPhyTransEdpHbr2 : T::JslComboPhyTransEdpHbr;
      else *out = T::IclComboPhyTransDpHbr2EdpHbr3;
      return true;
    case Platform::TigerLake: {
      const bool uy = info.subplatform == Subplatform::TigerLakeUy;
      *out = combo_from({T::IclComboPhyTransHdmi, T::IclComboPhyTransDpHbr2EdpHbr3, T::TglComboPhyTransEdpHbr2Hobl,
                         T::IclComboPhyTransEdpHbr2, uy ? T::TglUyComboPhyTransDpHbr2 : T::TglComboPhyTransDpHbr2,
                         T::TglComboPhyTransDpHbr, true},
                        q);
      return true;
    }
    case Platform::Dg1:
      *out = combo_from({T::IclComboPhyTransHdmi, T::IclComboPhyTransDpHbr2EdpHbr3, T::TglComboPhyTransEdpHbr2Hobl,
                         T::IclComboPhyTransEdpHbr2, T::Dg1ComboPhyTransDpHbr2Hbr3, T::Dg1ComboPhyTransDpRbrHbr, true},
                        q);
      return true;
    case Platform::RocketLake:
      *out = combo_from({T::IclComboPhyTransHdmi, T::IclComboPhyTransDpHbr2EdpHbr3, T::TglComboPhyTransEdpHbr2Hobl,
                         T::IclComboPhyTransEdpHbr2, T::RklComboPhyTransDpHbr2Hbr3, T::RklComboPhyTransDpHbr, true},
                        q);
      return true;
    case Platform::AlderLakeS:
      *out = combo_from({T::IclComboPhyTransHdmi, T::AdlsComboPhyTransEdpHbr3, T::TglComboPhyTransEdpHbr2Hobl,
                         T::AdlsComboPhyTransEdpHbr2, T::AdlsComboPhyTransDpHbr2Hbr3, T::TglComboPhyTransDpHbr, true},
                        q);
      return true;
    case Platform::AlderLakeP:
      *out = combo_from({T::IclComboPhyTransHdmi, T::AdlpComboPhyTransEdpHbr3, T::TglComboPhyTransEdpHbr2Hobl,
                         T::AdlpComboPhyTransEdpUpToHbr2, T::AdlpComboPhyTransDpHbr2Hbr3, T::AdlpComboPhyTransDpHbr, true},
                        q);
      return true;
    default:
      return false;
  }
}

bool type_c(const DisplayInfo& info, PhyKind phy, const BufTransRequest& q, T* out) {
  const bool hdmi = output_is_hdmi(q.output);
  const bool fast = q.port_clock > 270000;
  if (phy == PhyKind::Mg && info.platform == Platform::IceLake) {
    *out = hdmi ? T::IclMgPhyTransHdmi : fast ? T::IclMgPhyTransHbr2Hbr3 : T::IclMgPhyTransRbrHbr;
    return true;
  }
  if (phy != PhyKind::Dekel) return false;
  if (info.platform == Platform::TigerLake) {
    *out = hdmi ? T::TglDklPhyTransHdmi : fast ? T::TglDklPhyTransDpHbr2 : T::TglDklPhyTransDpHbr;
    return true;
  }
  if (info.platform == Platform::AlderLakeP) {
    *out = hdmi ? T::TglDklPhyTransHdmi : fast ? T::AdlpDklPhyTransDpHbr2Hbr3 : T::AdlpDklPhyTransDpHbr;
    return true;
  }
  return false;
}

bool uhbr(const BufTransRequest& q) { return output_is_dp(q.output) && q.port_clock >= 1000000; }

void fill_from_table(BufTransView* out, T table) {
  const bt::BufTransTableInfo& t = bt::kTables[uint32_t(table)];
  out->kind = t.kind;
  out->count = t.count;
  out->default_hdmi = t.default_hdmi;
  out->first = t.first;
  out->table = table;
  out->from_vbt = false;
}

}  // namespace

BufTransView buf_trans_view(BufTransTable table) {
  BufTransView view;
  if (uint32_t(table) < bt::kTableCount) [[likely]] fill_from_table(&view, table);
  return view;
}

const char* buf_trans_name(BufTransTable table) {
  return uint32_t(table) < bt::kTableCount ? bt::kTables[uint32_t(table)].name : "?";
}

bool select_buf_trans(const DisplayInfo& info, PhyKind phy, const BufTransRequest& q, BufTransView* out) {
  T table = T::SklTransDp;
  bool found = false;
  switch (phy) {
    case PhyKind::SkylakeDdi:
      table = skylake_class(info, q);
      found = true;
      break;
    case PhyKind::BroxtonDpio:
      table = broxton(q);
      found = true;
      break;
    case PhyKind::Combo:
      found = combo(info, q, &table);
      break;
    case PhyKind::Mg:
    case PhyKind::Dekel:
      found = type_c(info, phy, q, &table);
      break;
    case PhyKind::Synopsys:
      table = uhbr(q) ? T::Dg2SnpsTransUhbr : T::Dg2SnpsTrans;
      found = true;
      break;
    case PhyKind::C10:
      table = T::MtlC10TransDp14;
      found = true;
      break;
    case PhyKind::C20:
      table = uhbr(q) ? T::MtlC20TransUhbr : output_is_hdmi(q.output) ? T::MtlC20TransHdmi : T::MtlC20TransDp14;
      found = true;
      break;
    case PhyKind::Lt:
      table = uhbr(q) ? T::Xe3plpdLtTransUhbr : q.output == DdiOutput::Edp ? T::Xe3plpdLtTransEdp : T::Xe3plpdLtTransDp14;
      found = true;
      break;
    case PhyKind::None:
      break;
  }
  if (!found) [[unlikely]] return false;
  fill_from_table(out, table);
  // Skylake-class DisplayPort: only ports A and E can select the tenth DDI_BUF_TRANS slot (companion, additional rules).
  if (phy == PhyKind::SkylakeDdi && output_is_dp(q.output)) {
    const uint8_t limit = (q.port == kPortA || q.port == kPortE) ? 10 : 9;
    out->count = out->count < limit ? out->count : limit;
  }
  return true;
}

bool select_buf_trans_with_vbt(const DisplayInfo& info, PhyKind phy, const BufTransRequest& q, const IntelDisplaySklVbt* vbt, const VbtChild* child,
                               BufTransView* out) {
  if (!select_buf_trans(info, phy, q, out)) [[unlikely]] return false;
  if (vbt == nullptr || child == nullptr || !child->use_vbt_vswing || !output_is_dp(q.output)) return true;
  VswingPhy vphy;
  uint32_t columns = 3;
  if (phy == PhyKind::C10) {
    vphy = VswingPhy::C10;
  } else if (phy == PhyKind::C20) {
    vphy = VswingPhy::C20;
  } else if (phy == PhyKind::Combo && info.platform == Platform::ElkhartLake) {
    vphy = VswingPhy::ElkhartLakeCombo;
    columns = 5;
  } else if (phy == PhyKind::Combo && info.platform == Platform::JasperLake) {
    vphy = VswingPhy::JasperLakeCombo;
    columns = 5;
  } else {
    return true;   // the override exists for these PHYs only (companion, additional rules)
  }
  const bool is_uhbr = q.port_clock >= 1000000;
  // 8.6.7's thresholds ("above 5.4 Gbps", "above 2.7 Gbps") compared in port-clock units (540000, 270000).
  const uint32_t index = vbt_vswing_table_index(vphy, q.output == DdiOutput::Edp, q.low_vswing, q.port_clock, is_uhbr);
  VbtVswingTable table;
  if (!vbt_vswing_table(*vbt, info, index, &table)) return true;   // no such table in the block: the companion's stays
  if (table.columns < columns || table.rows == 0) [[unlikely]] return true;
  const uint32_t rows = table.rows < kMaxBufTransLevels ? table.rows : kMaxBufTransLevels;
  // A replacement has as many levels as the table it replaces (a UHBR table 16 presets, DP 10 levels).
  const uint32_t count = out->count < rows ? out->count : rows;
  for (uint32_t row = 0; row < count; ++row) {
    BufTransEntry& e = out->custom[row];
    for (uint32_t c = 0; c < 5; ++c) e.v[c] = c < columns ? table.value(row, c) : 0;
  }
  out->count = uint8_t(count);
  out->from_vbt = true;
  return true;
}

uint8_t dp_max_voltage_swing(uint32_t levels) {
  // The swing of the last DP level a table has: levels 0-3 swing 0, 4-6 swing 1, 7-8 swing 2, 9 swing 3.
  constexpr uint8_t kSwingOfLevel[10] = {0, 0, 0, 0, 1, 1, 1, 2, 2, 3};
  if (levels == 0) [[unlikely]] return 0;
  const uint32_t last = levels > 10 ? 9 : levels - 1;
  return kSwingOfLevel[last];
}

uint8_t hdmi_signal_level(const BufTransView& view, int32_t vbt_level, bool* from_vbt) {
  const bool use_vbt = vbt_level >= 0 && uint32_t(vbt_level) < view.count;
  if (from_vbt) *from_vbt = use_vbt;
  if (use_vbt) return uint8_t(vbt_level);
  return view.default_hdmi != kNoHdmiDefault && view.default_hdmi < view.count ? view.default_hdmi : 0;
}

int32_t vbt_hdmi_level(const DisplayInfo& info, uint16_t bdb_version, const VbtChild* child) {
  if (child == nullptr || bdb_version < 158 || info.version >= 14) return -1;
  return child->hdmi_level_shifter;
}

static_assert(kTotalRows < 0x10000, "row index must fit BufTransView::first");

}  // namespace hardware::intel_display_skl
