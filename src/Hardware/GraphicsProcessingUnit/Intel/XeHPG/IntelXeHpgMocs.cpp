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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgMocs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr MocsTable make_dg2() {
  MocsTable t{};
  t.count = 63;
  t.lncf_registers = 32;
  t.has_global = false;
  const MocsEntry others{0, static_cast<uint16_t>(kL3WriteBack | kL3Lookup)};   // index 3
  for (MocsEntry& e : t.entries) e = others;
  t.entries[0] = {0, static_cast<uint16_t>(kL3Uncached | kL3Lookup)};                  // 0x90: reserved / error catch
  t.entries[1] = {0, static_cast<uint16_t>(kL3Uncached | kL3GlobalGo | kL3Lookup)};    // 0xd0: uncached
  t.entries[2] = {0, static_cast<uint16_t>(kL3Uncached | kL3GlobalGo)};                // 0x50: uncached, no lookup
  t.entries[3] = others;                                                               // 0xb0: L3 cached
  return t;
}

constexpr MocsTable make_mtl() {
  MocsTable t{};
  t.count = 16;
  t.lncf_registers = 8;
  t.has_global = true;
  constexpr uint16_t wb_lkup = kL3WriteBack | kL3Lookup;
  constexpr uint16_t uc_lkup = kL3Uncached | kL3Lookup;
  constexpr uint16_t uc_glbgo_lkup = kL3Uncached | kL3GlobalGo | kL3Lookup;
  constexpr uint16_t uc = kL3Uncached;
  constexpr uint16_t uc_glbgo = kL3Uncached | kL3GlobalGo;
  const MocsEntry index1{kGlobalIgnorePat, wb_lkup};
  for (MocsEntry& e : t.entries) e = index1;   // 10-13 ("same as index 1"), and the unused indices above 15
  t.entries[0] = {0, wb_lkup};
  t.entries[1] = index1;
  t.entries[2] = {kGlobalIgnorePat, uc_lkup};
  t.entries[3] = {kGlobalIgnorePat | kGlobalL4Uncached, uc_lkup};
  t.entries[4] = {kGlobalIgnorePat, uc_glbgo_lkup};
  t.entries[5] = {kGlobalIgnorePat | kGlobalL4Uncached, uc_glbgo_lkup};
  t.entries[6] = {kGlobalIgnorePat, uc};
  t.entries[7] = {kGlobalIgnorePat | kGlobalL4Uncached, uc};
  t.entries[8] = {kGlobalIgnorePat, uc_glbgo};
  t.entries[9] = {kGlobalIgnorePat | kGlobalL4Uncached, uc_glbgo};   // the uncached index
  t.entries[14] = {kGlobalIgnorePat | kGlobalL4WriteThrough, wb_lkup};   // display
  t.entries[15] = {kGlobalIgnorePat, uc_glbgo};
  return t;
}

constexpr MocsTable kDg2Mocs = make_dg2();
constexpr MocsTable kMtlMocs = make_mtl();

static_assert(kDg2Mocs.entries[0].l3 == 0x90 && kDg2Mocs.entries[1].l3 == 0xd0 && kDg2Mocs.entries[2].l3 == 0x50 &&
              kDg2Mocs.entries[3].l3 == 0xb0, "9.6 DG2 values");

}  // namespace

const MocsTable& mocs_table(Family family) {
  return family == Family::Dg2 || family == Family::AtsM ? kDg2Mocs : kMtlMocs;
}

XeHpgStatus program_mocs(const XeHpgIdentity& identity, intel_mem::IntelMemMcr& mcr, bool media_gt) {
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (media_gt && !identity.mtl_class()) [[unlikely]] return XeHpgStatus::BadArgument;
  const MocsTable& table = mocs_table(identity.family());
  auto write_and_check = [&](uint32_t offset, uint32_t value) -> XeHpgStatus {
    intel_mem::MemStatus st = mcr.write_multicast(offset, value);
    if (st != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(st);
    uint32_t back = 0;
    st = mcr.read(offset, &back);
    if (st != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(st);
    if (back == 0xFFFFFFFFu && value != 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
    if (back != value) [[unlikely]] return XeHpgStatus::Invalid;
    return XeHpgStatus::Ok;
  };
  if (table.has_global) {
    for (uint32_t i = 0; i < table.count; ++i) {
      const XeHpgStatus st = write_and_check(kGlobalMocsBase + 4 * i, table.entries[i].global);
      if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    }
  }
  for (uint32_t j = 0; j < table.lncf_registers; ++j) {
    const XeHpgStatus st = write_and_check(kLncfMocsBase + 4 * j, lncf_register_value(table, j));
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  return XeHpgStatus::Ok;
}

}  // namespace hardware::intel_xehpg
