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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGolden.hpp"

namespace hardware::amd_si {
namespace {

template <uint32_t N>
GoldenTable table(const char* name, const GoldenEntry (&entries)[N]) {
  return GoldenTable{name, ArrayView<const GoldenEntry>(entries, N)};
}

}  // namespace

GoldenSet golden_set(Chip chip) {
  using namespace tables;
  GoldenSet set;
  auto add = [&set](GoldenTable t) {
    if (set.count < kMaxGoldenTables) set.tables[set.count++] = t;
  };
  switch (chip) {
    case Chip::Tahiti:
      add(table("tahiti_golden_registers", kTahitiGoldenRegisters));
      add(table("tahiti_golden_rlc_registers", kTahitiGoldenRlcRegisters));
      add(table("tahiti_mgcg_cgcg_init", kTahitiMgcgCgcgInit));
      add(table("tahiti_golden_registers2", kTahitiGoldenRegisters2));
      break;
    case Chip::Pitcairn:
      add(table("pitcairn_golden_registers", kPitcairnGoldenRegisters));
      add(table("pitcairn_golden_rlc_registers", kPitcairnGoldenRlcRegisters));
      add(table("pitcairn_mgcg_cgcg_init", kPitcairnMgcgCgcgInit));
      break;
    case Chip::CapeVerde:
      add(table("verde_golden_registers", kVerdeGoldenRegisters));
      add(table("verde_golden_rlc_registers", kVerdeGoldenRlcRegisters));
      add(table("verde_mgcg_cgcg_init", kVerdeMgcgCgcgInit));
      add(table("verde_pg_init", kVerdePgInit));
      break;
    case Chip::Oland:
      add(table("oland_golden_registers", kOlandGoldenRegisters));
      add(table("oland_golden_rlc_registers", kOlandGoldenRlcRegisters));
      add(table("oland_mgcg_cgcg_init", kOlandMgcgCgcgInit));
      break;
    case Chip::Hainan:
      add(table("hainan_golden_registers", kHainanGoldenRegisters));
      add(table("hainan_golden_registers2", kHainanGoldenRegisters2));
      add(table("hainan_mgcg_cgcg_init", kHainanMgcgCgcgInit));
      break;
    case Chip::Bonaire:
      add(table("bonaire_mgcg_cgcg_init", kBonaireMgcgCgcgInit));
      add(table("bonaire_golden_registers", kBonaireGoldenRegisters));
      add(table("bonaire_golden_common_registers", kBonaireGoldenCommonRegisters));
      add(table("bonaire_golden_spm_registers", kBonaireGoldenSpmRegisters));
      break;
    case Chip::Kabini:
      add(table("kalindi_mgcg_cgcg_init", kKalindiMgcgCgcgInit));
      add(table("kalindi_golden_registers", kKalindiGoldenRegisters));
      add(table("kalindi_golden_common_registers", kKalindiGoldenCommonRegisters));
      add(table("kalindi_golden_spm_registers", kKalindiGoldenSpmRegisters));
      break;
    case Chip::Mullins:
      add(table("kalindi_mgcg_cgcg_init", kKalindiMgcgCgcgInit));
      add(table("godavari_golden_registers", kGodavariGoldenRegisters));
      add(table("kalindi_golden_common_registers", kKalindiGoldenCommonRegisters));
      add(table("kalindi_golden_spm_registers", kKalindiGoldenSpmRegisters));
      break;
    case Chip::Kaveri:
      add(table("spectre_mgcg_cgcg_init", kSpectreMgcgCgcgInit));
      add(table("spectre_golden_registers", kSpectreGoldenRegisters));
      add(table("spectre_golden_common_registers", kSpectreGoldenCommonRegisters));
      add(table("spectre_golden_spm_registers", kSpectreGoldenSpmRegisters));
      break;
    case Chip::Hawaii:
      add(table("hawaii_mgcg_cgcg_init", kHawaiiMgcgCgcgInit));
      add(table("hawaii_golden_registers", kHawaiiGoldenRegisters));
      add(table("hawaii_golden_common_registers", kHawaiiGoldenCommonRegisters));
      add(table("hawaii_golden_spm_registers", kHawaiiGoldenSpmRegisters));
      break;
    case Chip::Count: break;
  }
  return set;
}

void apply_golden_table(AmdSiRegisterAccess& access, ArrayView<const GoldenEntry> entries) {
  for (const GoldenEntry& entry : entries) {
    if (entry.mask == 0xFFFFFFFFu) {
      access.write(entry.offset, entry.value);
    } else {
      (void)access.update(entry.offset, entry.mask, entry.value);
    }
  }
}

void apply_golden_registers(AmdSiRegisterAccess& access, Chip chip) {
  const GoldenSet set = golden_set(chip);
  // The clock-gating tables write GRBM_GFX_INDEX themselves: hold the selection lock for the whole sequence, starting and ending at broadcast.
  AmdSiRegisterAccess::GrbmSelection broadcast(access, AmdSiRegisterAccess::kAll, AmdSiRegisterAccess::kAll);
  for (uint32_t i = 0; i < set.count; ++i) apply_golden_table(access, set.tables[i].entries);
}

ArrayView<const McIoEntry> mc_io_table(Chip chip) {
  using namespace tables;
  switch (chip) {
    case Chip::Tahiti: return ArrayView<const McIoEntry>(kTahitiIoMcRegs, kTahitiIoMcRegsCount);
    case Chip::Pitcairn: return ArrayView<const McIoEntry>(kPitcairnIoMcRegs, kPitcairnIoMcRegsCount);
    case Chip::CapeVerde: return ArrayView<const McIoEntry>(kVerdeIoMcRegs, kVerdeIoMcRegsCount);
    case Chip::Oland: return ArrayView<const McIoEntry>(kOlandIoMcRegs, kOlandIoMcRegsCount);
    case Chip::Hainan: return ArrayView<const McIoEntry>(kHainanIoMcRegs, kHainanIoMcRegsCount);
    case Chip::Bonaire: return ArrayView<const McIoEntry>(kBonaireIoMcRegs, kBonaireIoMcRegsCount);
    case Chip::Hawaii: return ArrayView<const McIoEntry>(kHawaiiIoMcRegs, kHawaiiIoMcRegsCount);
    default: return ArrayView<const McIoEntry>();
  }
}

ArrayView<const uint32_t> rlc_save_restore_list(Chip chip) {
  using namespace tables;
  switch (chip) {
    case Chip::CapeVerde: return ArrayView<const uint32_t>(kVerdeRlcSaveRestoreRegisterList, kVerdeRlcSaveRestoreRegisterListCount);
    case Chip::Kaveri: return ArrayView<const uint32_t>(kSpectreRlcSaveRestoreRegisterList, kSpectreRlcSaveRestoreRegisterListCount);
    case Chip::Kabini:
    case Chip::Mullins: return ArrayView<const uint32_t>(kKalindiRlcSaveRestoreRegisterList, kKalindiRlcSaveRestoreRegisterListCount);
    default: return ArrayView<const uint32_t>();
  }
}

}  // namespace hardware::amd_si
