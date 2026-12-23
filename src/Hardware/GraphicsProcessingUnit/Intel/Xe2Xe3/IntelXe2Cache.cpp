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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Cache.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2CacheTables.hpp"

namespace hardware::intel_xe2 {

namespace {

constexpr bool is_xpc(uint16_t version) { return version == 3511; }

}  // namespace

bool pat_table(uint16_t graphics_version, Xe2PatTable* out) {
  if (graphics_version < 2000) [[unlikely]] return false;
  Xe2PatTable table;
  if (is_xpc(graphics_version)) {
    table.count = kPatEntries;
    table.has_compression = false;
    for (const cache::PatRowXpc& row : cache::kXe3pXpcPat) {
      table.value[row.index] = pat_value(0, 0, row.l3_class, row.l3_policy, row.l4_policy, row.coherency);
      table.listed[row.index] = true;
    }
    *out = table;
    return true;
  }
  const uint8_t version_bit = graphics_version >= 3500 ? cache::kPatV3510 : graphics_version >= 3000 ? cache::kPatV30 : cache::kPatV20;
  table.count = graphics_version == 2001 ? 28u : kPatEntries;   // 20.01: class of service 3 (28 to 31) neither programmed nor accepted
  for (const cache::PatRow& row : cache::kXe2Pat) {
    if ((row.versions & version_bit) == 0 || row.index >= table.count) continue;
    table.value[row.index] = pat_value(row.no_promote, row.compression, row.l3_class, row.l3_policy, row.l4_policy, row.coherency);
    table.listed[row.index] = true;
  }
  *out = table;
  return true;
}

Xe2PatSpecial pat_special(uint16_t graphics_version, Gt gt, bool discrete) {
  Xe2PatSpecial s;
  if (is_xpc(graphics_version)) {
    s.write_ats = true;
    s.ats = pat_value(0, 0, 0, 0, 0, 3);   // two-way coherent
    s.write_pta = true;
    s.pta = 0;
    return s;
  }
  s.write_ats = true;
  s.ats = pat_value(0, 0, 0, 0, 3, 3);   // L4 uncached, two-way coherent: 0x0F
  if (graphics_version >= 3500) {
    // 35.10: PTA two-way coherent, L4 write-back on the primary GT; one-way coherent, L4 write-back on the media GT; TR_PTA 0.
    s.write_pta = true;
    s.pta = gt == Gt::Primary ? pat_value(0, 0, 0, 0, 0, 3) : pat_value(0, 0, 0, 0, 0, 2);
    s.write_tr_pta = true;
    s.tr_pta = 0;
    return s;
  }
  if (discrete) {
    s.write_pta = true;
    s.pta = pat_value(0, 0, 0, 0, 3, 0);   // L4 uncached, no coherency: 0x0C
  }
  return s;
}

bool program_pat(IntelXe2Mmio& mmio, IntelXe2Steering& steering, Gt gt, uint16_t graphics_version, bool discrete) {
  Xe2PatTable table;
  if (!pat_table(graphics_version, &table)) [[unlikely]] return false;
  auto write = [&](uint32_t offset, uint32_t value) {
    if (gt == Gt::Primary) {
      steering.write_multicast(gt, offset, value);   // replicated on the primary GT
    } else {
      mmio.write_gt(gt, offset, value);              // plain at + 0x380000 on the media GT
    }
  };
  for (uint32_t index = 0; index < table.count; ++index) write(pat_register(index), table.value[index]);
  const Xe2PatSpecial special = pat_special(graphics_version, gt, discrete);
  if (special.write_ats) write(kPatAts, special.ats);
  if (special.write_pta) write(kPatPta, special.pta);
  if (special.write_tr_pta) write(kPatTrPta, special.tr_pta);
  return true;
}

Xe2PatIndices pat_indices(uint16_t graphics_version) {
  if (is_xpc(graphics_version)) return {3, 3, 2, kNoPatIndex, kNoPatIndex};
  if (graphics_version >= 3000) return {3, 15, 2, 12, 16};
  return {3, 15, 2, 12, kNoPatIndex};
}

PatCheck check_user_pat_index(const Xe2PatTable& table, uint32_t index, bool cpu_cached, bool has_flat_ccs, bool no_compression_flag) {
  if (index >= table.count) [[unlikely]] return PatCheck::OutOfRange;
  const uint32_t value = table.value[index];
  if (cpu_cached && pat_coherency(value) == Coherency::None) [[unlikely]] return PatCheck::NoCoherencyCached;
  if (table.has_compression && pat_compressed(value) && (!has_flat_ccs || no_compression_flag)) [[unlikely]] {
    return PatCheck::CompressionRefused;
  }
  return PatCheck::Ok;
}

// --- MOCS

const uint16_t (&mocs_table(Xe2Platform platform))[kMocsEntries] {
  return platform == Xe2Platform::CrescentIsland ? cache::kCrescentIslandMocs : cache::kXe2Mocs;
}

Xe2MocsIndices mocs_indices(Xe2Platform platform) {
  return platform == Xe2Platform::CrescentIsland ? Xe2MocsIndices{1, 4} : Xe2MocsIndices{3, 4};
}

void program_mocs(IntelXe2Steering& steering, Gt gt, Xe2Platform platform) {
  const uint16_t (&table)[kMocsEntries] = mocs_table(platform);
  // Replicated on the primary GT; on the media GT 0x384000 lies in an instance-0 range of 6.3, where a write reaches the register
  // the same way (the steering register rests at multicast), so both GTs take the steering protocol's multicast write.
  for (uint32_t n = 0; n < kMocsEntries; ++n) steering.write_multicast(gt, kMocsBase + 4 * n, table[n]);
}

}  // namespace hardware::intel_xe2
