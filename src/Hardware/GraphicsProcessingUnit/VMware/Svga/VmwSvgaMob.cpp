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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaMob.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint64_t entries_per_page(bool wide) { return wide ? 512 : 1024; }
constexpr uint64_t div_up(uint64_t a, uint64_t b) { return a / b + (a % b != 0); }
uint32_t format(uint32_t depth, bool wide) {
  static constexpr uint32_t kWide[3] = {def::kMobfmtPt640, def::kMobfmtPt641, def::kMobfmtPt642};
  static constexpr uint32_t kNarrow[3] = {def::kMobfmtPt0, def::kMobfmtPt1, def::kMobfmtPt2};
  return wide ? kWide[depth] : kNarrow[depth];
}
uint32_t low32(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t high32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// Writes `count` entries (entry i = ppn(i)) into consecutive pages of `memory`, starting at page `first_page`. Returns the number of pages written.
template <class Ppn>
uint64_t write_level(uint64_t count, Ppn ppn, ByteView memory, uint64_t first_page, bool wide) {
  const uint64_t per_page = entries_per_page(wide);
  const uint64_t pages = div_up(count, per_page);
  ByteWriter writer(memory.subview(first_page * kMobPageBytes, pages * kMobPageBytes));
  for (uint64_t i = 0; i < count; ++i) {
    if (wide) writer.le64(ppn(i));
    else writer.le32(static_cast<uint32_t>(ppn(i)));
  }
  // The rest of the last page: zero, so the device never reads a stale entry.
  writer.zeros(writer.space());
  return pages;
}

// The table over `pages` data pages (data(i): the i-th data PPN) in `table_memory`, whose pages are table(i). `highest_data`/`highest_table`: the
// largest PPNs (for the narrow-format check).
template <class Data, class Table>
MobStatus build_impl(uint64_t pages, Data data, uint64_t table_count, Table table, uint64_t highest_data, uint64_t highest_table, ByteView table_memory,
                     bool wide, uint32_t max_depth, MobTable& out) {
  out = MobTable();
  if (pages == 0) [[unlikely]] return MobStatus::Empty;
  const uint32_t depth = mob_depth(pages, wide);
  if (depth > 2 || depth > max_depth) [[unlikely]] return MobStatus::TooLarge;
  if (!wide && (highest_data > 0xFFFFFFFFu || highest_table > 0xFFFFFFFFu)) [[unlikely]] return MobStatus::PpnTooLarge;
  const uint64_t needed = mob_table_pages(pages, wide);
  if (table_count != needed || table_memory.size() != needed * kMobPageBytes) [[unlikely]] return MobStatus::TableSpaceWrong;

  out.pt_depth = format(depth, wide);
  out.size_bytes = pages * kMobPageBytes;
  if (depth == 0) {
    out.base = data(0);
    return MobStatus::Ok;
  }
  const uint64_t level1 = write_level(pages, data, table_memory, 0, wide);
  if (depth == 1) {
    out.base = table(0);
    return MobStatus::Ok;
  }
  (void)write_level(level1, table, table_memory, level1, wide);
  out.base = table(level1);
  return MobStatus::Ok;
}

uint64_t highest(ArrayView<const uint64_t> ppns) {
  uint64_t top = 0;
  for (const uint64_t ppn : ppns) top = ppn > top ? ppn : top;
  return top;
}
}  // namespace

const char* mob_status_name(MobStatus status) {
  switch (status) {
    case MobStatus::Ok: return "ok";
    case MobStatus::Empty: return "empty MOB";
    case MobStatus::TooLarge: return "MOB too large for its page table";
    case MobStatus::PpnTooLarge: return "page above 16 TiB for a 32-bit page table";
    case MobStatus::TableSpaceWrong: return "page-table memory of the wrong size";
  }
  return "unknown";
}

uint32_t mob_depth(uint64_t data_pages, bool wide) {
  const uint64_t per_page = entries_per_page(wide);
  if (data_pages <= 1) return 0;
  if (data_pages <= per_page) return 1;
  if (data_pages <= per_page * per_page) return 2;
  return 3;
}

uint64_t mob_table_pages(uint64_t data_pages, bool wide) {
  const uint32_t depth = mob_depth(data_pages, wide);
  if (depth == 0) return 0;
  const uint64_t level1 = div_up(data_pages, entries_per_page(wide));
  return depth == 1 ? level1 : level1 + 1;   // (depth 3 is refused before anyone allocates for it)
}

MobStatus build_mob_table(ArrayView<const uint64_t> data_ppns, ByteView table_memory, ArrayView<const uint64_t> table_ppns, bool wide,
                          uint32_t max_depth, MobTable& out) {
  return build_impl(
      data_ppns.size(), [&](uint64_t i) { return data_ppns[i]; }, table_ppns.size(), [&](uint64_t i) { return table_ppns[i]; }, highest(data_ppns),
      highest(table_ppns), table_memory, wide, max_depth, out);
}

MobStatus build_mob_table_contiguous_table(ArrayView<const uint64_t> data_ppns, ByteView table_memory, uint64_t table_first_ppn, bool wide,
                                           uint32_t max_depth, MobTable& out) {
  const uint64_t table_count = table_memory.size() / kMobPageBytes;
  return build_impl(
      data_ppns.size(), [&](uint64_t i) { return data_ppns[i]; }, table_count, [&](uint64_t i) { return table_first_ppn + i; }, highest(data_ppns),
      table_count == 0 ? 0 : table_first_ppn + table_count - 1, table_memory, wide, max_depth, out);
}

MobStatus build_mob_table_range(uint64_t first_data_ppn, uint64_t data_pages, ByteView table_memory, uint64_t table_first_ppn, bool wide,
                                uint32_t max_depth, MobTable& out) {
  const uint64_t table_count = table_memory.size() / kMobPageBytes;
  if (data_pages != 0 && first_data_ppn > ~uint64_t{0} - data_pages) [[unlikely]] return MobStatus::PpnTooLarge;
  return build_impl(
      data_pages, [&](uint64_t i) { return first_data_ppn + i; }, table_count, [&](uint64_t i) { return table_first_ppn + i; },
      data_pages == 0 ? 0 : first_data_ppn + data_pages - 1, table_count == 0 ? 0 : table_first_ppn + table_count - 1, table_memory, wide, max_depth,
      out);
}

bool write_define_mob64(VmwSvgaCommandWriter& writer, uint32_t mob_id, const MobTable& table) {
  static_assert(layout::SVGA3dCmdDefineGBMob64::kBytes == 20);
  const uint32_t body[5] = {mob_id, table.pt_depth, low32(table.base), high32(table.base), low32(table.size_bytes)};
  if (table.size_bytes > 0xFFFFFFFFu) [[unlikely]] return false;
  return writer.command_3d(cmd::k3dDefineGbMob64, ArrayView<const uint32_t>(body, 5));
}

bool write_destroy_mob(VmwSvgaCommandWriter& writer, uint32_t mob_id) {
  static_assert(layout::SVGA3dCmdDestroyGBMob::kBytes == 4);
  const uint32_t body[1] = {mob_id};
  return writer.command_3d(cmd::k3dDestroyGbMob, ArrayView<const uint32_t>(body, 1));
}

bool write_set_otable_base64(VmwSvgaCommandWriter& writer, uint32_t type, const MobTable& table, uint32_t valid_bytes) {
  static_assert(layout::SVGA3dCmdSetOTableBase64::kBytes == 24);
  if (table.size_bytes > 0xFFFFFFFFu) [[unlikely]] return false;
  const uint32_t body[6] = {type, low32(table.base), high32(table.base), low32(table.size_bytes), valid_bytes, table.pt_depth};
  return writer.command_3d(cmd::k3dSetOtableBase64, ArrayView<const uint32_t>(body, 6));
}

bool write_clear_otable(VmwSvgaCommandWriter& writer, uint32_t type) {
  static_assert(layout::SVGA3dCmdSetOTableBase::kBytes == 20);
  const uint32_t body[5] = {type, 0, 0, 0, def::kMobfmtInvalid};
  return writer.command_3d(cmd::k3dSetOtableBase, ArrayView<const uint32_t>(body, 5));
}

bool write_grow_otable(VmwSvgaCommandWriter& writer, uint32_t type, const MobTable& table, uint32_t valid_bytes) {
  static_assert(layout::SVGA3dCmdGrowOTable::kBytes == 24);
  if (table.size_bytes > 0xFFFFFFFFu || valid_bytes > table.size_bytes) [[unlikely]] return false;
  const uint32_t body[6] = {type, low32(table.base), high32(table.base), low32(table.size_bytes), valid_bytes, table.pt_depth};
  return writer.command_3d(cmd::k3dGrowOtable, ArrayView<const uint32_t>(body, 6));
}

OTablePlan plan_otables(const VmwSvgaDeviceInfo& info) {
  struct Row {
    uint32_t type, entry_bytes, entries;
  };
  static constexpr Row kRows[OTablePlan::kMaxTables] = {
      {def::kOtableMob, 16, 53032},         {def::kOtableSurface, 64, 32768},  {def::kOtableContext, 8, 256},
      {def::kOtableShader, 16, 20000},      {def::kOtableScreentarget, 64, 8}, {def::kOtableDxcontext, 8, 256},
  };
  OTablePlan plan;
  const uint32_t count = info.shader_model != ShaderModel::None ? 6 : 5;
  for (uint32_t i = 0; i < count; ++i) {
    OTableEntry& entry = plan.tables[i];
    entry.type = kRows[i].type;
    entry.entry_bytes = kRows[i].entry_bytes;
    entry.entries = kRows[i].entries;
    entry.offset = plan.total_bytes;
    entry.size_bytes = div_up(uint64_t{entry.entry_bytes} * entry.entries, kMobPageBytes) * kMobPageBytes;
    plan.total_bytes += entry.size_bytes;
  }
  plan.count = count;
  return plan;
}

uint32_t otable_max_depth(const VmwSvgaDeviceInfo& info) { return info.has2(reg::kCap2OtablePtdepth2) ? 2 : 1; }

}  // namespace hardware::vmw_svga
