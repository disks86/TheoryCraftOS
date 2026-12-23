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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGolden.hpp"

namespace hardware::amd_navi1x {

using golden::TableId;

GoldenPlan golden_plan(Chip chip, bool virtual_function) {
  GoldenPlan plan;
  switch (chip) {
    case Chip::kNavi10:
      plan.graphics[0] = TableId::kGc101, plan.graphics[1] = TableId::kGc100Nv10, plan.graphics_count = 2;
      plan.has_spm = true, plan.spm = TableId::kGcRlcSpm100Nv10;
      plan.sdma[0] = TableId::kSdma5, plan.sdma[1] = TableId::kSdmaNv10, plan.sdma_count = 2;
      break;
    case Chip::kNavi14:
      plan.graphics[0] = TableId::kGc1011, plan.graphics[1] = TableId::kGc101Nv14, plan.graphics_count = 2;
      plan.has_spm = true, plan.spm = TableId::kGcRlcSpm101Nv14;
      plan.sdma[0] = TableId::kSdma5, plan.sdma[1] = TableId::kSdmaNv14, plan.sdma_count = 2;
      break;
    case Chip::kNavi12:
      plan.graphics[0] = TableId::kGc1012, plan.graphics[1] = TableId::kGc1012Nv12, plan.graphics_count = 2;
      plan.has_spm = true, plan.spm = TableId::kGcRlcSpm1012Nv12;
      plan.sdma[0] = virtual_function ? TableId::kSdma5Sriov : TableId::kSdma5, plan.sdma[1] = TableId::kSdmaNv12, plan.sdma_count = 2;
      break;
    case Chip::kCyanSkillfish:
      plan.graphics[0] = TableId::kGc100CyanSkillfish, plan.graphics_count = 1;
      plan.sdma[0] = TableId::kSdmaCyanSkillfish, plan.sdma_count = 1;
      break;
  }
  return plan;
}

ArrayView<const golden::Entry> golden_rows(TableId table) {
  const golden::Table& t = golden::kTables[static_cast<uint8_t>(table)];
  if (t.spm) [[unlikely]] return {};
  return ArrayView<const golden::Entry>(golden::kEntries).subview(t.first, t.count);
}

ArrayView<const golden::SpmEntry> golden_spm_rows(TableId table) {
  const golden::Table& t = golden::kTables[static_cast<uint8_t>(table)];
  if (!t.spm) [[unlikely]] return {};
  return ArrayView<const golden::SpmEntry>(golden::kSpmEntries).subview(t.first, t.count);
}

namespace {

// The value to write for a row, reading the register only when the mask is not all-ones.
uint32_t golden_value(AmdNavi1xGc& gc, const golden::Entry& entry) {
  if (entry.mask == 0xFFFFFFFFu) return entry.value;
  return (gc.read(entry.mmio) & ~entry.mask) | (entry.value & entry.mask);
}

}  // namespace

GoldenStatus apply_golden_entry(AmdNavi1xGc& gc, const golden::Entry& entry) {
  if (!entry.safe_mode) {
    gc.write(entry.mmio, golden_value(gc, entry));
    return GoldenStatus::kOk;
  }
  bool written = true;
  const SafeModeStatus safe = gc.in_safe_mode([&] { written = gc.write_guarded(entry.mmio, golden_value(gc, entry)); });
  if (!written) [[unlikely]] return GoldenStatus::kGuardedWriteFailed;
  if (safe == SafeModeStatus::kTimeout) [[unlikely]] return GoldenStatus::kSafeModeTimeout;
  return GoldenStatus::kOk;
}

GoldenStatus apply_golden_table(AmdNavi1xGc& gc, TableId table) {
  GoldenStatus result = GoldenStatus::kOk;
  for (const golden::Entry& entry : golden_rows(table)) {
    const GoldenStatus status = apply_golden_entry(gc, entry);
    if (status == GoldenStatus::kGuardedWriteFailed) [[unlikely]] return status;
    if (status != GoldenStatus::kOk) [[unlikely]] result = status;
  }
  return result;
}

void apply_spm_table(AmdNavi1xGc& gc, TableId table) {
  constexpr uint32_t kIndexBits = 0x00FFFFFFu, kBroadcastBits = 0xE0000000u;
  gc.with_gfx_index([&] {
    uint32_t index = gc.read(reg::gc::kGrbmGfxIndex) & ~kBroadcastBits;
    gc.write(reg::gc::kGrbmGfxIndex, index);
    const auto select = [&](uint32_t value) {
      index = (index & ~kIndexBits) | (value & kIndexBits);
      gc.write(reg::gc::kGrbmGfxIndex, index);
    };
    for (const golden::SpmEntry& row : golden_spm_rows(table)) {
      switch (row.target) {
        case golden::SpmTarget::kGlbPair:
        case golden::SpmTarget::kSePair: {
          const bool global = row.target == golden::SpmTarget::kGlbPair;
          select(row.gfx_index);
          gc.write(global ? golden::kSpmGlbAddress : golden::kSpmSeAddress, row.address);
          select(row.gfx_index);
          gc.write(global ? golden::kSpmGlbData : golden::kSpmSeData, row.data);
          break;
        }
        case golden::SpmTarget::kMasked:
          select(row.gfx_index);
          gc.write(row.mmio, (gc.read(row.mmio) & ~row.address) | (row.data & row.address));
          break;
      }
    }
    gc.write(reg::gc::kGrbmGfxIndex, kGfxIndexBroadcast);
  });
}

GoldenStatus apply_graphics_golden(AmdNavi1xGc& gc, Chip chip, bool with_spm) {
  const GoldenPlan plan = golden_plan(chip, gc.virtual_function());
  GoldenStatus result = GoldenStatus::kOk;
  for (uint8_t i = 0; i < plan.graphics_count; ++i) {
    const GoldenStatus status = apply_golden_table(gc, plan.graphics[i]);
    if (status == GoldenStatus::kGuardedWriteFailed) [[unlikely]] return status;
    if (status != GoldenStatus::kOk) [[unlikely]] result = status;
  }
  if (with_spm && plan.has_spm) apply_spm_table(gc, plan.spm);
  return result;
}

GoldenStatus apply_sdma_golden(AmdNavi1xGc& gc, Chip chip) {
  const GoldenPlan plan = golden_plan(chip, gc.virtual_function());
  GoldenStatus result = GoldenStatus::kOk;
  for (uint8_t i = 0; i < plan.sdma_count; ++i) {
    const GoldenStatus status = apply_golden_table(gc, plan.sdma[i]);
    if (status == GoldenStatus::kGuardedWriteFailed) [[unlikely]] return status;
    if (status != GoldenStatus::kOk) [[unlikely]] result = status;
  }
  return result;
}

}  // namespace hardware::amd_navi1x
