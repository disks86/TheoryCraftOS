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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMocs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;

namespace {

void fill(XeLpMocsTable& t, uint32_t global, uint16_t l3) {
  for (uint32_t i = 0; i < XeLpMocsTable::kEntries; ++i) t.global[i] = global, t.l3[i] = l3;
}

template <uint32_t N>
void apply(XeLpMocsTable& t, const tables::MocsRow (&rows)[N]) {
  for (const tables::MocsRow& row : rows) {
    if (row.index >= XeLpMocsTable::kEntries) [[unlikely]] continue;   // the generator only emits 0..63
    t.global[row.index] = row.global;
    t.l3[row.index] = row.l3;
  }
}

template <uint32_t N>
const tables::MocsRow* row_of(const tables::MocsRow (&rows)[N], uint8_t index) {
  for (const tables::MocsRow& row : rows)
    if (row.index == index) return &row;
  return nullptr;
}

}  // namespace

XeLpMocsTable mocs_table(MocsTableKind kind) {
  XeLpMocsTable t;
  switch (kind) {
    case MocsTableKind::TigerLake: {
      // Index 1 ("PTE") is TGL's own; it is also the unused value (index 0 included).
      const tables::MocsRow& unused = tables::kMocsTglIndex1;
      fill(t, unused.global, unused.l3);
      apply(t, tables::kMocsGen12);
      t.global[1] = unused.global, t.l3[1] = unused.l3;
      t.unused = tables::kMocsUnusedTgl;
      t.uncached = 3;
      break;
    }
    case MocsTableKind::Gen12: {
      const tables::MocsRow* unused = row_of(tables::kMocsGen12, tables::kMocsUnusedGen12);
      if (unused) fill(t, unused->global, unused->l3);
      apply(t, tables::kMocsGen12);
      t.unused = tables::kMocsUnusedGen12;
      t.uncached = 3;
      break;
    }
    case MocsTableKind::Dg1: {
      const tables::MocsRow* unused = row_of(tables::kMocsDg1, tables::kMocsUnusedDg1);
      if (unused) fill(t, unused->global, unused->l3);
      apply(t, tables::kMocsDg1);
      t.unused = tables::kMocsUnusedDg1;
      t.uncached = 1;
      break;
    }
  }
  return t;
}

XeLpMocsUsage mocs_usage(MocsTableKind kind) {
  if (kind == MocsTableKind::Dg1) return {5, 5, 1, 5};
  return {2, 61, 3, 48};
}

MemStatus program_mocs(intel_mem::IntelMemUncore& uncore, const XeLpMocsTable& table) {
  for (uint32_t i = 0; i < XeLpMocsTable::kEntries; ++i)
    if (!uncore.write32(reg::kGlobalMocs + i * reg::kGlobalMocsStride, table.global[i])) [[unlikely]] return MemStatus::NoWake;
  for (uint32_t i = 0; i < XeLpMocsTable::kL3Registers; ++i)
    if (!uncore.write32(reg::kLncfcmocs + i * reg::kLncfcmocsStride, table.l3_register(i))) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus verify_mocs(intel_mem::IntelMemUncore& uncore, const XeLpMocsTable& table, uint32_t* first_bad) {
  auto check = [&](uint32_t offset, uint32_t want) -> MemStatus {
    uint32_t got = 0;
    if (!uncore.read32(offset, &got)) [[unlikely]] return MemStatus::NoWake;
    if (got == want) return MemStatus::Ok;
    if (first_bad) *first_bad = offset;
    return got == 0xFFFFFFFFu ? MemStatus::Dead : MemStatus::Invalid;
  };
  for (uint32_t i = 0; i < XeLpMocsTable::kEntries; ++i) {
    const MemStatus s = check(reg::kGlobalMocs + i * reg::kGlobalMocsStride, table.global[i]);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  for (uint32_t i = 0; i < XeLpMocsTable::kL3Registers; ++i) {
    const MemStatus s = check(reg::kLncfcmocs + i * reg::kLncfcmocsStride, table.l3_register(i));
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_xelp
