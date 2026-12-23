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

// DDI buffer translations (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.5.3 and the BufferTranslations companion): which table a
// port uses, the signal level a DisplayPort (voltage swing, pre-emphasis) pair or an HDMI output maps to, and the swing and
// pre-emphasis limits a table allows link training to request.
//
//   select_buf_trans      the companion's selection table, platform by platform, first matching row
//   vbt_buf_trans         the VBT block 57 replacement table (8.6.7) for Jasper Lake, Elkhart Lake, C10 and C20
//   dp_signal_level       (swing, pre-emphasis) -> level 0-9
//   hdmi_signal_level     the VBT HDMI level, else the table's default entry
//
// Pure functions of table data; the register writes are IntelDisplaySklSignalLevels.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBufTransTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

class IntelDisplaySklVbt;
struct VbtChild;

using buf_trans_tables::BufTransEntry;
using buf_trans_tables::BufTransKind;
using buf_trans_tables::BufTransTable;

// What a DDI carries (12.5): DVI takes the HDMI tables.
enum class DdiOutput : uint8_t { Hdmi, Dvi, Dp, Edp };
constexpr bool output_is_hdmi(DdiOutput o) { return o == DdiOutput::Hdmi || o == DdiOutput::Dvi; }
constexpr bool output_is_dp(DdiOutput o) { return o == DdiOutput::Dp || o == DdiOutput::Edp; }

inline constexpr uint8_t kNoHdmiDefault = 0xFF;
inline constexpr uint32_t kMaxBufTransLevels = 16;

// A table as the signal-level code uses it: the companion's table, or a VBT replacement copied into `custom`.
struct BufTransView {
  BufTransKind kind = BufTransKind::Hsw;
  uint8_t count = 0;                    // usable levels (after the Skylake-class port A/E rule)
  uint8_t default_hdmi = kNoHdmiDefault;
  bool from_vbt = false;
  BufTransTable table = BufTransTable::SklTransDp;   // the companion's table (also when from_vbt: the one it replaces)
  uint16_t first = 0;                   // the companion's first row in buf_trans_tables::kEntries
  BufTransEntry custom[kMaxBufTransLevels] = {};   // the VBT rows when from_vbt

  bool valid() const { return count != 0; }
  // The row of a level, or nullptr beyond the table. (An index, not a pointer, is kept, so a copied view stays valid.)
  const BufTransEntry* entry(uint32_t level) const {
    if (level >= count) [[unlikely]] return nullptr;
    return from_vbt ? &custom[level] : &buf_trans_tables::kEntries[first + level];
  }
};

struct BufTransRequest {
  DdiOutput output = DdiOutput::Dp;
  uint8_t port = kPortA;
  uint32_t port_clock = 0;   // kHz (162000 ... 2000000)
  bool low_vswing = false;   // VBT eDP low voltage swing
  bool hobl = false;         // VBT eDP "hours of battery life", while it is still honoured for the panel
};

// The companion's table for this part, PHY and output; false for a PHY without tables (none, DSI) or a platform not in the
// companion. `out` is filled with the companion's rows.
[[nodiscard]] bool select_buf_trans(const DisplayInfo& info, PhyKind phy, const BufTransRequest& request, BufTransView* out);
// The same with the VBT replacement of 8.6.7 applied (Jasper Lake and Elkhart Lake combo PHYs, C10 and C20) when the child sets
// `use_vbt_vswing` and block 57 has the table. `vbt`/`child` may be null (no VBT). out->from_vbt tells which one was taken.
[[nodiscard]] bool select_buf_trans_with_vbt(const DisplayInfo& info, PhyKind phy, const BufTransRequest& request, const IntelDisplaySklVbt* vbt,
                                             const VbtChild* child, BufTransView* out);
// The view of one companion table, all of its rows.
[[nodiscard]] BufTransView buf_trans_view(BufTransTable table);
const char* buf_trans_name(BufTransTable table);

// DisplayPort 8b/10b: (voltage swing 0-3, pre-emphasis 0-3) -> level 0-9 (the companion's order); kNoLevel for a pair whose sum is
// above 3.
inline constexpr uint8_t kNoLevel = 0xFF;
[[nodiscard]] constexpr uint8_t dp_signal_level(uint8_t swing, uint8_t pre_emphasis) {
  constexpr uint8_t kFirst[4] = {0, 4, 7, 9};
  return (swing <= 3 && pre_emphasis <= 3 - swing) ? uint8_t(kFirst[swing] + pre_emphasis) : kNoLevel;
}
// The highest swing a table of `levels` rows allows (the swing of its last DP level), and the highest pre-emphasis for a swing.
[[nodiscard]] uint8_t dp_max_voltage_swing(uint32_t levels);
[[nodiscard]] constexpr uint8_t dp_max_pre_emphasis(uint8_t swing) { return swing <= 3 ? uint8_t(3 - swing) : 0; }

// The HDMI level: `vbt_level` (the child's hdmi_level_shifter, valid for BDB 158+ on versions below 14; negative when there is none)
// when the table has that row, else the table's default entry (entry 0 for a table without one). *from_vbt says which.
[[nodiscard]] uint8_t hdmi_signal_level(const BufTransView& view, int32_t vbt_level, bool* from_vbt = nullptr);
// Whether the VBT HDMI level applies: BDB 158 or later and display version below 14.
[[nodiscard]] int32_t vbt_hdmi_level(const DisplayInfo& info, uint16_t bdb_version, const VbtChild* child);

}  // namespace hardware::intel_display_skl
