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

// Buffer translations and signal levels (12.5.3 and the BufferTranslations companion) on a register model: the generated tables'
// shape, the table each platform/PHY/output/rate picks, the Skylake port A/E rule, DP and HDMI levels, and the levels written per
// PHY (Skylake DDI_BUF_TRANS and I-boost, Broxton DPIO, combo, MG, Dekel through the window, DG2 Synopsys), with the failures:
// wrong table, bad level, bad I-boost, no Dekel window, a refused window access, C10/C20/LT left to the PHY layer.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBufTrans.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDekel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklSignalLevels.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbtPanel.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;
namespace bt = hardware::intel_display_skl::buf_trans_tables;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_for(uint16_t id, uint8_t version) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, 0, Stepping{}, &info);
  CHECK(ok);
  return info;
}

uint8_t port_of(const DisplayInfo& info, PhyKind kind) {
  for (uint8_t p = 0; p < kPortCount; ++p)
    if (info.has_port(p) && port_phy_kind(info, p) == kind) return p;
  return 0xFF;
}

BufTransTable pick(const DisplayInfo& info, PhyKind phy, DdiOutput output, uint32_t clock, uint8_t port = kPortB, bool low = false,
                   bool hobl = false) {
  BufTransRequest q;
  q.output = output, q.port = port, q.port_clock = clock, q.low_vswing = low, q.hobl = hobl;
  BufTransView v;
  CHECK(select_buf_trans(info, phy, q, &v));
  return v.table;
}

void test_tables() {
  // Every table's rows lie inside the row array and do not overlap the next table.
  uint32_t next = 0;
  for (uint32_t t = 0; t < bt::kTableCount; ++t) {
    const bt::BufTransTableInfo& info = bt::kTables[t];
    CHECK(info.first == next && info.count > 0 && info.count <= kMaxBufTransLevels);
    CHECK(info.default_hdmi == kNoHdmiDefault || info.default_hdmi < info.count);
    next += info.count;
  }
  CHECK(next == sizeof(bt::kEntries) / sizeof(bt::kEntries[0]));
  // The companion's first Skylake row.
  const BufTransView skl = buf_trans_view(BufTransTable::SklTransDp);
  CHECK(skl.count == 9 && skl.entry(0)->v[0] == 0x2016 && skl.entry(0)->v[1] == 0xA0 && skl.entry(9) == nullptr);
  CHECK(buf_trans_name(BufTransTable::SklTransDp)[0] == 's' && buf_trans_name(BufTransTable(200))[0] == '?');
  CHECK(!buf_trans_view(BufTransTable(200)).valid());
  // A copied view still points at its rows.
  const BufTransView copy = skl;
  CHECK(copy.entry(3) == &bt::kEntries[3]);
  // Levels.
  CHECK(dp_signal_level(0, 0) == 0 && dp_signal_level(0, 3) == 3 && dp_signal_level(1, 2) == 6 && dp_signal_level(2, 1) == 8 &&
        dp_signal_level(3, 0) == 9 && dp_signal_level(3, 1) == kNoLevel && dp_signal_level(4, 0) == kNoLevel);
  CHECK(dp_max_voltage_swing(9) == 2 && dp_max_voltage_swing(10) == 3 && dp_max_voltage_swing(16) == 3 && dp_max_voltage_swing(0) == 0);
  CHECK(dp_max_pre_emphasis(1) == 2 && dp_max_pre_emphasis(5) == 0);
  bool from_vbt = true;
  const BufTransView hdmi = buf_trans_view(BufTransTable::SklTransHdmi);
  CHECK(hdmi_signal_level(hdmi, -1, &from_vbt) == hdmi.default_hdmi && !from_vbt);
  CHECK(hdmi_signal_level(hdmi, 2, &from_vbt) == 2 && from_vbt);
  CHECK(hdmi_signal_level(hdmi, 99, &from_vbt) == hdmi.default_hdmi && !from_vbt);
  CHECK(vbt_hdmi_level(info_for(0x1916, 9), 200, nullptr) == -1);
}

void test_selection() {
  const DisplayInfo skl = info_for(0x1916, 9), bxt = info_for(0x5A84, 9), icl = info_for(0x8A52, 11), tgl = info_for(0x9A49, 12);
  const DisplayInfo adlp = info_for(0x46A6, 13), dg2 = info_for(0x56A0, 13), mtl = info_for(0x7D41, 14);
  // Skylake class: the ULT/ULX subsets and the port A/E tenth slot.
  BufTransRequest q;
  q.output = DdiOutput::Dp, q.port_clock = 270000, q.port = kPortB;
  BufTransView v;
  DisplayInfo plain = skl;
  plain.ult = plain.ulx = false;
  CHECK(select_buf_trans(plain, PhyKind::SkylakeDdi, q, &v) && v.table == BufTransTable::SklTransDp && v.count == 9);
  DisplayInfo y = skl;
  y.ulx = true;
  CHECK(pick(y, PhyKind::SkylakeDdi, DdiOutput::Dp, 270000) == BufTransTable::SklYTransDp);
  CHECK(pick(y, PhyKind::SkylakeDdi, DdiOutput::Hdmi, 148500) == BufTransTable::SklYTransHdmi);
  q.output = DdiOutput::Edp, q.low_vswing = true, q.port = kPortA;
  CHECK(select_buf_trans(plain, PhyKind::SkylakeDdi, q, &v) && v.table == BufTransTable::SklTransEdp && v.count == 10);
  q.port = kPortB;
  CHECK(select_buf_trans(plain, PhyKind::SkylakeDdi, q, &v) && v.count == 9);
  // Broxton.
  CHECK(pick(bxt, PhyKind::BroxtonDpio, DdiOutput::Edp, 270000, kPortA, true) == BufTransTable::BxtTransEdp);
  CHECK(pick(bxt, PhyKind::BroxtonDpio, DdiOutput::Hdmi, 148500) == BufTransTable::BxtTransHdmi);
  // Combo.
  CHECK(pick(icl, PhyKind::Combo, DdiOutput::Hdmi, 594000) == BufTransTable::IclComboPhyTransHdmi);
  CHECK(pick(icl, PhyKind::Combo, DdiOutput::Edp, 270000, kPortA, true) == BufTransTable::IclComboPhyTransEdpHbr2);
  CHECK(pick(tgl, PhyKind::Combo, DdiOutput::Dp, 162000) == BufTransTable::TglComboPhyTransDpHbr);
  DisplayInfo tgl_h = tgl, tgl_uy = tgl;
  tgl_h.subplatform = Subplatform::None, tgl_uy.subplatform = Subplatform::TigerLakeUy;
  CHECK(pick(tgl_h, PhyKind::Combo, DdiOutput::Dp, 540000) == BufTransTable::TglComboPhyTransDpHbr2);
  CHECK(pick(tgl_uy, PhyKind::Combo, DdiOutput::Dp, 540000) == BufTransTable::TglUyComboPhyTransDpHbr2);
  CHECK(pick(tgl, PhyKind::Combo, DdiOutput::Edp, 540000, kPortA, false, true) == BufTransTable::TglComboPhyTransEdpHbr2Hobl);
  CHECK(pick(adlp, PhyKind::Combo, DdiOutput::Edp, 810000, kPortA) == BufTransTable::AdlpComboPhyTransEdpHbr3);
  // Type-C.
  CHECK(pick(icl, PhyKind::Mg, DdiOutput::Dp, 540000) == BufTransTable::IclMgPhyTransHbr2Hbr3);
  CHECK(pick(tgl, PhyKind::Dekel, DdiOutput::Dp, 270000) == BufTransTable::TglDklPhyTransDpHbr);
  CHECK(pick(adlp, PhyKind::Dekel, DdiOutput::Dp, 810000) == BufTransTable::AdlpDklPhyTransDpHbr2Hbr3);
  CHECK(pick(adlp, PhyKind::Dekel, DdiOutput::Hdmi, 594000) == BufTransTable::TglDklPhyTransHdmi);
  // DG2 and the 14+ PHYs.
  CHECK(pick(dg2, PhyKind::Synopsys, DdiOutput::Dp, 1000000) == BufTransTable::Dg2SnpsTransUhbr);
  CHECK(pick(mtl, PhyKind::C20, DdiOutput::Hdmi, 594000) == BufTransTable::MtlC20TransHdmi);
  CHECK(pick(mtl, PhyKind::C10, DdiOutput::Edp, 810000) == BufTransTable::MtlC10TransDp14);
  CHECK(pick(mtl, PhyKind::Lt, DdiOutput::Edp, 810000) == BufTransTable::Xe3plpdLtTransEdp);
  // A PHY the platform does not have.
  CHECK(!select_buf_trans(skl, PhyKind::Combo, q, &v) && !select_buf_trans(icl, PhyKind::Dekel, q, &v) &&
        !select_buf_trans(icl, PhyKind::None, q, &v));
  // Without a VBT child the companion's table stays.
  q.output = DdiOutput::Dp;
  CHECK(select_buf_trans_with_vbt(tgl, PhyKind::Combo, q, nullptr, nullptr, &v) && !v.from_vbt);
}

// Block 57 with `tables` tables of rows x columns values 1000 + 100 x table + 8 x row + column.
std::vector<uint8_t> vswing_vbt(uint32_t tables, uint32_t columns, uint32_t rows) {
  std::vector<uint8_t> block = {uint8_t(tables), uint8_t(columns)};
  for (uint32_t t = 0; t < tables; ++t)
    for (uint32_t r = 0; r < rows; ++r)
      for (uint32_t c = 0; c < columns; ++c) {
        const uint32_t v = 1000 + 100 * t + 8 * r + c;
        for (int i = 0; i < 4; ++i) block.push_back(uint8_t(v >> (8 * i)));
      }
  drivertest::FakeVbt fake;
  fake.bdb_version = 240;
  fake.extra_blocks.push_back(drivertest::FakeVbt::block(kBdbVswingOverride, block));
  return fake.build();
}

void test_vbt_override() {
  drivertest::DmaArena arena;
  // Jasper/Elkhart Lake combo: five columns, the table index from 8.6.7.
  const DisplayInfo jsl = info_for(0x4E71, 11);
  const bool ehl = jsl.platform == Platform::ElkhartLake;
  const std::vector<uint8_t> bytes = vswing_vbt(8, 5, 10);
  IntelDisplaySklVbt vbt(arena, jsl, PchType::None);
  CHECK(vbt.take(ConstByteView(bytes.data(), bytes.size())) == VbtError::None);
  VbtChild child;
  child.use_vbt_vswing = true;
  BufTransRequest q;
  q.output = DdiOutput::Dp, q.port = kPortB, q.port_clock = 540000;
  BufTransView v;
  CHECK(select_buf_trans_with_vbt(jsl, PhyKind::Combo, q, &vbt, &child, &v) && v.from_vbt && v.count == 10);
  const uint32_t index = vbt_vswing_table_index(ehl ? VswingPhy::ElkhartLakeCombo : VswingPhy::JasperLakeCombo, false, false, 540000, false);
  CHECK(v.entry(0)->v[0] == 1000 + 100 * index && v.entry(9)->v[4] == 1000 + 100 * index + 72 + 4 && v.entry(10) == nullptr);
  // A copy keeps its own rows.
  const BufTransView copy = v;
  CHECK(copy.entry(3)->v[1] == v.entry(3)->v[1] && copy.entry(3) != v.entry(3));
  // HDMI, no override flag, a table the block lacks, too few columns: the companion's table stays.
  q.output = DdiOutput::Hdmi;
  CHECK(select_buf_trans_with_vbt(jsl, PhyKind::Combo, q, &vbt, &child, &v) && !v.from_vbt);
  q.output = DdiOutput::Dp;
  child.use_vbt_vswing = false;
  CHECK(select_buf_trans_with_vbt(jsl, PhyKind::Combo, q, &vbt, &child, &v) && !v.from_vbt);
  child.use_vbt_vswing = true;
  const std::vector<uint8_t> one = vswing_vbt(1, 5, 10);
  IntelDisplaySklVbt small(arena, jsl, PchType::None);
  CHECK(small.take(ConstByteView(one.data(), one.size())) == VbtError::None);
  CHECK(select_buf_trans_with_vbt(jsl, PhyKind::Combo, q, &small, &child, &v) && v.from_vbt == (index == 0));
  const std::vector<uint8_t> narrow = vswing_vbt(8, 3, 10);
  IntelDisplaySklVbt three(arena, jsl, PchType::None);
  CHECK(three.take(ConstByteView(narrow.data(), narrow.size())) == VbtError::None);
  CHECK(select_buf_trans_with_vbt(jsl, PhyKind::Combo, q, &three, &child, &v) && !v.from_vbt);
  // Tiger Lake combo has no override.
  const DisplayInfo tgl = info_for(0x9A49, 12);
  CHECK(select_buf_trans_with_vbt(tgl, PhyKind::Combo, q, &vbt, &child, &v) && !v.from_vbt);
  // Every truncation of the block: the selection succeeds and never reads past it.
  for (size_t cut = 0; cut < bytes.size(); cut += 7) {
    std::vector<uint8_t> t(bytes.begin(), bytes.begin() + long(cut));
    IntelDisplaySklVbt part(arena, jsl, PchType::None);
    if (part.take(ConstByteView(t.data(), t.size())) != VbtError::None) continue;
    CHECK(select_buf_trans_with_vbt(jsl, PhyKind::Combo, q, &part, &child, &v));
  }
}

SignalLevelRequest levels(uint8_t port, DdiOutput output, uint32_t clock, uint8_t l0, uint8_t l1, uint8_t l2, uint8_t l3) {
  SignalLevelRequest q;
  q.port = port, q.output = output, q.port_clock = clock;
  q.level[0] = l0, q.level[1] = l1, q.level[2] = l2, q.level[3] = l3;
  return q;
}

void test_skylake() {
  RegisterModel r{"display", 0x200000};
  const DisplayInfo skl = info_for(0x1916, 9);
  IntelDisplaySklSignalLevels s(r, skl, nullptr);
  const BufTransView dp = buf_trans_view(BufTransTable::SklTransDp), hdmi = buf_trans_view(BufTransTable::SklTransHdmi);
  CHECK(s.load_dp_buffers(kPortB, dp, true) == SignalStatus::Ok);
  for (uint32_t i = 0; i < dp.count; ++i) {
    CHECK(r.peek(reg::DdiBufTransLo(kPortB, i)) == (dp.entry(i)->v[0] | 1u << 31));
    CHECK(r.peek(reg::DdiBufTransLo(kPortB, i) + 4) == dp.entry(i)->v[1]);
  }
  CHECK(s.load_hdmi_buffer(kPortB, hdmi, 3, false) == SignalStatus::Ok && r.peek(reg::DdiBufTransLo(kPortB, 9)) == hdmi.entry(3)->v[0]);
  CHECK(s.load_hdmi_buffer(kPortB, hdmi, 40, false) == SignalStatus::BadLevel);
  CHECK(s.load_dp_buffers(kPortB, buf_trans_view(BufTransTable::BxtTransDp), false) == SignalStatus::WrongTable);
  // DP level 5 on port B: TRANS_SELECT 5, the I-boost of the row (or the VBT's).
  SignalLevelRequest q = levels(kPortB, DdiOutput::Dp, 270000, 5, 5, 5, 5);
  CHECK(s.apply(dp, q) == SignalStatus::Ok && ((r.peek(reg::DdiBufCtl(kPortB)) >> 24) & 0xF) == 5);
  const uint32_t row_boost = dp.entry(5)->v[2];
  const uint32_t bmu = uint32_t(r.peek(reg::kDispioCrTxBmuCr0));
  CHECK(row_boost == 0 ? (bmu & balance_leg_disable(kPortB)) != 0 : ((bmu & balance_leg_mask(kPortB)) >> balance_leg_shift(kPortB)) == row_boost);
  q.vbt_iboost = true, q.vbt_iboost_value = 3;
  CHECK(s.apply(dp, q) == SignalStatus::Ok && ((r.peek(reg::kDispioCrTxBmuCr0) & balance_leg_mask(kPortB)) >> balance_leg_shift(kPortB)) == 3);
  CHECK(!(r.peek(reg::kDispioCrTxBmuCr0) & balance_leg_disable(kPortB)));
  q.vbt_iboost_value = 2;
  CHECK(s.apply(dp, q) == SignalStatus::BadIboost);
  // Port A with four lanes gives port E the same boost.
  q = levels(kPortA, DdiOutput::Dp, 270000, 1, 1, 1, 1);
  q.vbt_iboost = true, q.vbt_iboost_value = 7, q.ddi_a_4_lanes = true;
  CHECK(s.apply(dp, q) == SignalStatus::Ok && ((r.peek(reg::kDispioCrTxBmuCr0) >> balance_leg_shift(kPortE)) & 7u) == 7);
  // HDMI does not touch TRANS_SELECT; a level past the table and an unknown port fail.
  r.poke(reg::DdiBufCtl(kPortC), 0);
  CHECK(s.apply(hdmi, levels(kPortC, DdiOutput::Hdmi, 148500, 2, 2, 2, 2)) == SignalStatus::Ok && r.peek(reg::DdiBufCtl(kPortC)) == 0);
  CHECK(s.apply(dp, levels(kPortB, DdiOutput::Dp, 270000, 9, 0, 0, 0)) == SignalStatus::BadLevel);
  CHECK(s.apply(dp, levels(8, DdiOutput::Dp, 270000, 0, 0, 0, 0)) == SignalStatus::NoSuchPort);
}

void test_broxton() {
  RegisterModel r{"display", 0x200000};
  const DisplayInfo bxt = info_for(0x5A84, 9);
  IntelDisplaySklSignalLevels s(r, bxt, nullptr);
  const BufTransView dp = buf_trans_view(BufTransTable::BxtTransDp);
  uint32_t phy_index = 9, ch = 9;
  bxt_port_phy(bxt, kPortC, &phy_index, &ch);
  CHECK(phy_index == 0 && ch == 1);
  r.poke(phy::BxtPortPcsDw10Ln01(phy_index, ch), 0xC0000000u);
  CHECK(s.apply(dp, levels(kPortC, DdiOutput::Dp, 270000, 0, 3, 6, 9)) == SignalStatus::Ok);
  // Calc-init cleared then set through the group register.
  const auto grp = r.writes_to(phy::BxtPortPcsDw10Grp(phy_index, ch));
  CHECK(grp.size() == 2 && (grp[0] & 0xC0000000u) == 0 && (grp[1] & 0xC0000000u) == 0xC0000000u);
  // Lane 3 (level 9): DW2 margin and scale at PHY0 + ch 1 + lane 3.
  const uint32_t base = 0x6C000 + 0x400 + bxt_lane_offset(3);
  CHECK((r.peek(base + 0x508) & phy::kMargin000Mask.mask()) == phy::Margin000(dp.entry(9)->v[0]));
  CHECK((r.peek(base + 0x510) & phy::kDeEmphasisMask.mask()) == phy::DeEmphasis(dp.entry(9)->v[3]));
  CHECK(s.apply(buf_trans_view(BufTransTable::SklTransDp), levels(kPortC, DdiOutput::Dp, 270000, 0, 0, 0, 0)) == SignalStatus::WrongTable);
}

void test_combo() {
  RegisterModel r{"display", 0x200000};
  const DisplayInfo tgl = info_for(0x9A49, 12);
  IntelDisplaySklSignalLevels s(r, tgl, nullptr);
  const BufTransView dp = buf_trans_view(BufTransTable::TglComboPhyTransDpHbr2);
  const uint8_t port = port_of(tgl, PhyKind::Combo);
  CHECK(port != 0xFF);
  const uint8_t p = port_to_phy(tgl, port);
  CHECK(s.apply(dp, levels(port, DdiOutput::Dp, 540000, 0, 4, 7, 9)) == SignalStatus::Ok);
  for (uint32_t ln = 0; ln < 4; ++ln) {
    const uint32_t level = ln == 0 ? 0 : ln == 1 ? 4 : ln == 2 ? 7 : 9;
    const uint32_t swing = dp.entry(level)->v[0];
    const uint32_t dw2 = uint32_t(r.peek(phy::IclPortTxDw2Ln(ln, p)));
    CHECK(((dw2 >> 15) & 1u) == (swing >> 3) && ((dw2 >> 11) & 7u) == (swing & 7u));
    // Load generator: four lanes at <= 6 GHz -> lanes 1-3.
    CHECK(((r.peek(phy::IclPortTxDw4Ln(ln, p)) & phy::kLoadgenSelect.mask()) != 0) == (ln >= 1));
  }
  // Training enable last: the final group write has it set, an earlier one cleared it.
  const auto dw5 = r.writes_to(phy::IclPortTxDw5Grp(p));
  CHECK(dw5.size() == 3 && !(dw5[0] & phy::kTxTrainingEn.mask()) && (dw5[2] & phy::kTxTrainingEn.mask()));
  CHECK(s.apply(buf_trans_view(BufTransTable::TglDklPhyTransDpHbr), levels(port, DdiOutput::Dp, 540000, 0, 0, 0, 0)) == SignalStatus::WrongTable);
}

void test_mg_dekel_snps() {
  {
    RegisterModel r{"display", 0x200000};
    const DisplayInfo icl = info_for(0x8A52, 11);
    IntelDisplaySklSignalLevels s(r, icl, nullptr);
    const uint8_t port = port_of(icl, PhyKind::Mg);
    CHECK(port != 0xFF);
    const uint8_t tc = port_to_tc(icl, port);
    const BufTransView mg = buf_trans_view(BufTransTable::IclMgPhyTransHbr2Hbr3);
    CHECK(s.apply(mg, levels(port, DdiOutput::Dp, 810000, 1, 2, 3, 4)) == SignalStatus::Ok);
    // PHY lane 1 TX2 carries DDI lane 3.
    CHECK(((r.peek(phy::MgTx2Drvctrl(1, tc)) >> 24) & 0x3F) == mg.entry(4)->v[0]);
    CHECK(r.peek(phy::MgTx1PisoReadload(0, tc)) & phy::kCriCalcinit.mask());
    // Thunderbolt: nothing written.
    r.clear_log();
    SignalLevelRequest q = levels(port, DdiOutput::Dp, 810000, 0, 0, 0, 0);
    q.thunderbolt = true;
    CHECK(s.apply(mg, q) == SignalStatus::Ok && r.write_count() == 0);
  }
  {
    RegisterModel r{"display", 0x200000};
    const DisplayInfo adlp = info_for(0x46A6, 13);
    const uint8_t port = port_of(adlp, PhyKind::Dekel);
    CHECK(port != 0xFF);
    const BufTransView dkl = buf_trans_view(BufTransTable::AdlpDklPhyTransDpHbr);
    IntelDisplaySklSignalLevels none(r, adlp, nullptr);
    CHECK(none.apply(dkl, levels(port, DdiOutput::Dp, 162000, 0, 0, 0, 0)) == SignalStatus::NoDekelWindow);
    IntelDisplaySklDekel dekel(r);
    IntelDisplaySklSignalLevels s(r, adlp, &dekel);
    const uint8_t tc = port_to_tc(adlp, port);
    CHECK(s.apply(dkl, levels(port, DdiOutput::Dp, 162000, 2, 2, 2, 2)) == SignalStatus::Ok);
    const uint32_t cntl0 = uint32_t(r.peek(IntelDisplaySklDekel::window_address(tc, phy::DklTxDpcntl0(tc, 1))));
    CHECK((cntl0 & phy::kDklTxVswingControlMask.mask()) == phy::kDklTxVswingControlMask.place(dkl.entry(2)->v[0]));
    // Wa_16011342517 at RBR: the PMD-sharing disable bit.
    CHECK(r.peek(IntelDisplaySklDekel::window_address(tc, phy::DklTxDpcntl2(tc, 1))) & (1u << 12));
    // A window outside a small register space refuses.
    RegisterModel small{"small", 0x1000};
    IntelDisplaySklDekel bad(small);
    IntelDisplaySklSignalLevels refused(small, adlp, &bad);
    CHECK(refused.apply(dkl, levels(port, DdiOutput::Dp, 162000, 0, 0, 0, 0)) == SignalStatus::DekelRefused);
  }
  {
    RegisterModel r{"display", 0x200000};
    const DisplayInfo dg2 = info_for(0x56A0, 13);
    IntelDisplaySklSignalLevels s(r, dg2, nullptr);
    const BufTransView snps = buf_trans_view(BufTransTable::Dg2SnpsTrans);
    CHECK(s.apply(snps, levels(kPortA, DdiOutput::Dp, 270000, 9, 0, 1, 2)) == SignalStatus::Ok);
    const uint32_t eq = uint32_t(r.peek(phy::SnpsPhyTxEq(0, port_to_phy(dg2, kPortA))));
    CHECK(((eq >> 18) & 0x3F) == snps.entry(9)->v[0] && ((eq >> 2) & 0x3F) == snps.entry(9)->v[1]);
  }
  {
    RegisterModel r{"display", 0x200000};
    const DisplayInfo mtl = info_for(0x7D41, 14);
    IntelDisplaySklSignalLevels s(r, mtl, nullptr);
    CHECK(s.apply(buf_trans_view(BufTransTable::MtlC10TransDp14), levels(kPortA, DdiOutput::Dp, 270000, 0, 0, 0, 0)) == SignalStatus::NotThisLayer);
    CHECK(r.write_count() == 0);
  }
  CHECK(signal_status_name(SignalStatus::BadIboost)[0] != '?');
}

}  // namespace

int main() {
  test_tables();
  test_selection();
  test_vbt_override();
  test_skylake();
  test_broxton();
  test_combo();
  test_mg_dekel_snps();
  if (g_failed != 0) {
    printf("IntelDisplaySklBufTransTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklBufTransTest: all passed\n");
  return 0;
}
