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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiLeakage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerCommands.hpp"

namespace hardware::amd_si {
namespace {

using amd_atom::AtomError;

void patch_voltage(uint16_t* v, const LeakageList& list) {
  uint16_t mv = 0;
  if (list.find(*v, &mv)) *v = mv;
}

void patch_table(CiDependencyTable* t, const LeakageList& list) {
  const uint32_t n = t->count < kCiDependencyEntries ? t->count : kCiDependencyEntries;
  for (uint32_t i = 0; i < n; ++i) patch_voltage(&t->entries[i].voltage_mv, list);
}

}  // namespace

bool LeakageList::find(uint16_t id, uint16_t* mv) const {
  for (uint32_t i = 0; i < count; ++i) {
    if (entries[i].id == id) {
      *mv = entries[i].mv;
      return true;
    }
  }
  return false;
}

void LeakageList::keep(uint16_t id, uint16_t mv) {
  if (mv == 0 || mv == id || count >= kCiLeakageIds) return;
  entries[count++] = {id, mv};
}

uint16_t LeakageList::highest() const {
  uint16_t h = 0;
  for (uint32_t i = 0; i < count; ++i) h = entries[i].mv > h ? entries[i].mv : h;
  return h;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The video BIOS

bool AmdSiAtomLeakageBios::max_vddc(uint16_t* mv) {
  if (interpreter_ == nullptr) [[unlikely]] return false;
  return amd_atom::max_vddc(*interpreter_, image_, mv) == AtomError::None;
}

bool AmdSiAtomLeakageBios::vddc_of_id(uint16_t id, uint16_t* mv) {
  if (interpreter_ == nullptr) [[unlikely]] return false;
  return amd_atom::voltage_of_id(*interpreter_, image_, amd_atom::kVoltageTypeVddc, id, mv) == AtomError::None;
}

bool AmdSiAtomLeakageBios::leakage_id(uint16_t* id) {
  if (interpreter_ == nullptr) [[unlikely]] return false;
  return amd_atom::leakage_id(*interpreter_, image_, id) == AtomError::None;
}

bool AmdSiAtomLeakageBios::profiled_voltage(amd_atom::AtomLeakageRail rail, uint16_t virtual_id, uint16_t leakage_id, uint16_t* mv) {
  return amd_atom::leakage_voltage(image_, rail, virtual_id, leakage_id, mv) == AtomError::None;
}

bool AmdSiAtomLeakageBios::evv_voltage(uint16_t virtual_id, uint32_t sclk_10khz, uint16_t* mv) {
  if (interpreter_ == nullptr) [[unlikely]] return false;
  amd_atom::AtomEvvVoltageResult r;
  if (amd_atom::evv_voltage(*interpreter_, image_, virtual_id, sclk_10khz, &r) != AtomError::None) [[unlikely]] return false;
  *mv = r.mv;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// GFX6

LeakageList si_leakage_vddc(IAmdSiLeakageBios& bios) {
  LeakageList list;
  for (uint32_t i = 0; i < kSiLeakageIds; ++i) {
    const uint16_t id = static_cast<uint16_t>(kLeakageIdFirst + i);
    uint16_t mv = 0;
    // Revision 2 answers the maximum query (the id is not passed); revision 3 the voltage of the id; any other revision neither.
    if (!bios.max_vddc(&mv) && !bios.vddc_of_id(id, &mv)) continue;
    list.keep(id, mv);
  }
  return list;
}

bool si_patch_dependency_table(CiDependencyTable* t, const LeakageList& list) {
  const uint32_t n = t->count < kCiDependencyEntries ? t->count : kCiDependencyEntries;
  for (uint32_t i = 0; i < n; ++i) {
    uint16_t& v = t->entries[i].voltage_mv;
    if (!si_is_leakage_id(v)) continue;
    uint16_t mv = 0;
    if (!list.find(v, &mv)) [[unlikely]] return false;
    v = mv;
  }
  for (uint32_t j = n >= 2 ? n - 1 : 0; j-- > 0;) {
    const uint16_t a = t->entries[j].voltage_mv, b = t->entries[j + 1].voltage_mv;
    t->entries[j].voltage_mv = a < b ? a : b;
  }
  return true;
}

uint16_t si_vce_min_vddc(uint16_t vce_voltage_mv, const LeakageList& list) {
  if (list.count == 0) return vce_voltage_mv;
  const uint16_t h = list.highest();
  return vce_voltage_mv < h ? vce_voltage_mv : h;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// GFX7

CiLeakage ci_leakage_voltages(IAmdSiLeakageBios& bios, const CiPowerPlay& pp, bool evv) {
  CiLeakage out;
  if (evv) {
    const uint32_t n = pp.vddc_on_sclk.count < kCiDependencyEntries ? pp.vddc_on_sclk.count : kCiDependencyEntries;
    for (uint32_t k = 0; k < kCiLeakageIds; ++k) {
      const uint16_t id = static_cast<uint16_t>(kLeakageIdFirst + k);
      for (uint32_t i = 0; i < n; ++i) {
        if (pp.vddc_on_sclk.entries[i].voltage_mv != id) continue;
        uint16_t mv = 0;
        if (bios.evv_voltage(id, pp.vddc_on_sclk.entries[i].clock_10khz, &mv)) out.vddc.keep(id, mv);
        break;
      }
    }
    return out;
  }
  uint16_t leakage = 0;
  if (!bios.leakage_id(&leakage)) return out;
  for (uint32_t k = 0; k < kCiLeakageIds; ++k) {
    const uint16_t id = static_cast<uint16_t>(kLeakageIdFirst + k);
    uint16_t mv = 0;
    if (bios.profiled_voltage(amd_atom::AtomLeakageRail::Vddc, id, leakage, &mv)) out.vddc.keep(id, mv);
    mv = 0;
    if (bios.profiled_voltage(amd_atom::AtomLeakageRail::Vddci, id, leakage, &mv)) out.vddci.keep(id, mv);
  }
  return out;
}

void ci_patch_leakage(CiPowerPlay* pp, const CiLeakage& leakage) {
  const LeakageList& v = leakage.vddc;
  patch_table(&pp->vddc_on_sclk, v);
  patch_table(&pp->vddc_on_mclk, v);
  const uint32_t uvd = pp->uvd_count < kCiMultimediaLevels ? pp->uvd_count : kCiMultimediaLevels;
  for (uint32_t i = 0; i < uvd; ++i) patch_voltage(&pp->uvd[i].voltage_mv, v);
  patch_table(&pp->vce, v);
  patch_table(&pp->samu, v);
  patch_table(&pp->acp, v);
  const uint32_t phases = pp->phase_count < kCiDependencyEntries ? pp->phase_count : kCiDependencyEntries;
  for (uint32_t i = 0; i < phases; ++i) patch_voltage(&pp->phase[i].voltage_mv, v);
  patch_voltage(&pp->dc_max_vddc, v);
  const uint32_t cac = pp->cac_count < kCiDependencyEntries ? pp->cac_count : kCiDependencyEntries;
  for (uint32_t i = 0; i < cac; ++i) patch_voltage(&pp->cac[i].vddc, v);
  // 5.5: the VDDCI list patches the VDDCI-on-memory-clock table and the DC maximum VDDCI (the AC maximum is that table's top entry).
  patch_table(&pp->vddci_on_mclk, leakage.vddci);
  patch_voltage(&pp->dc_max_vddci, leakage.vddci);
}

}  // namespace hardware::amd_si
