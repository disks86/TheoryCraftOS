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

// Leakage voltages: PowerPlay voltage entries that are not millivolts but virtual ids (0xFF01 and up) whose real voltage depends on the
// chip's fused leakage bin, and the patching of the dependency tables with the real voltages
// (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 4.9 for GFX6, 5.5 for the GFX7 discrete parts).
//
//   - GFX6 (si_leakage_vddc): ids 0xFF01..0xFF04 through SetVoltage (revision 2: the chip's maximum VDDC for every id; revision 3: the
//     voltage of the id); the patch of a table stops at an id the list does not have and then skips the non-decreasing pass; the VCE minimum.
//   - GFX7 (ci_leakage_voltages): ids 0xFF01..0xFF08, from GetVoltageInfo's EVV voltage at the engine clock of the VDDC-on-engine-clock entry
//     carrying the id (EVV platform cap), else from the die's leakage id (SetVoltage ATOM_GET_LEAKAGE_ID) and the ASIC_ProfilingInfo bins, for
//     VDDC and VDDCI; ci_patch_leakage replaces the ids in every table 5.5 names.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCiDpm.hpp"

namespace hardware::amd_si {

inline constexpr uint16_t kLeakageIdFirst = 0xFF01;
inline constexpr uint32_t kSiLeakageIds = 4;   // 4.9: i = 0..3
inline constexpr uint32_t kCiLeakageIds = 8;   // 5.5: 0xFF01..0xFF08

struct LeakageVoltage {
  uint16_t id = 0, mv = 0;
};
struct LeakageList {
  uint32_t count = 0;
  LeakageVoltage entries[kCiLeakageIds];
  // The voltage of `id`; false when the list does not have it.
  [[nodiscard]] bool find(uint16_t id, uint16_t* mv) const;
  // A result is kept when it is not 0 and not the id itself (both sections); no more than the array holds.
  void keep(uint16_t id, uint16_t mv);
  uint16_t highest() const;
};

// The video BIOS calls the lists come from. Each returns false when the call fails or the table has another revision.
class IAmdSiLeakageBios {
 public:
  virtual ~IAmdSiLeakageBios() = default;
  // SetVoltage revision 2, SET_VOLTAGE_GET_MAX_VOLTAGE.
  [[nodiscard]] virtual bool max_vddc(uint16_t* mv) = 0;
  // SetVoltage revision 3, ATOM_GET_VOLTAGE_LEVEL for VDDC.
  [[nodiscard]] virtual bool vddc_of_id(uint16_t id, uint16_t* mv) = 0;
  // SetVoltage revision 3 or 4, ATOM_GET_LEAKAGE_ID.
  [[nodiscard]] virtual bool leakage_id(uint16_t* id) = 0;
  // ASIC_ProfilingInfo 2.1 bins: the level for `virtual_id` on a die with `leakage_id` (0 when no bin matches).
  [[nodiscard]] virtual bool profiled_voltage(amd_atom::AtomLeakageRail rail, uint16_t virtual_id, uint16_t leakage_id, uint16_t* mv) = 0;
  // GetVoltageInfo 1.2, ATOM_GET_VOLTAGE_EVV_VOLTAGE of VDDC.
  [[nodiscard]] virtual bool evv_voltage(uint16_t virtual_id, uint32_t sclk_10khz, uint16_t* mv) = 0;
};

// The implementation over the AtomBios unit's commands (a null interpreter fails every call; the bins need only the image).
class AmdSiAtomLeakageBios final : public IAmdSiLeakageBios {
 public:
  AmdSiAtomLeakageBios(amd_atom::AmdAtomInterpreter* interpreter, const amd_atom::AmdAtomImage& image) : interpreter_(interpreter), image_(image) {}
  [[nodiscard]] bool max_vddc(uint16_t* mv) override;
  [[nodiscard]] bool vddc_of_id(uint16_t id, uint16_t* mv) override;
  [[nodiscard]] bool leakage_id(uint16_t* id) override;
  [[nodiscard]] bool profiled_voltage(amd_atom::AtomLeakageRail rail, uint16_t virtual_id, uint16_t leakage_id, uint16_t* mv) override;
  [[nodiscard]] bool evv_voltage(uint16_t virtual_id, uint32_t sclk_10khz, uint16_t* mv) override;

 private:
  amd_atom::AmdAtomInterpreter* interpreter_;
  const amd_atom::AmdAtomImage& image_;
};

// ---------------------------------------------------------------------------------------------------------------------------------------
// GFX6 (4.9)

// si_get_leakage_vddc: for each of the four ids, the revision 2 maximum (tried first) or the revision 3 voltage of the id.
LeakageList si_leakage_vddc(IAmdSiLeakageBios& bios);
// 4.9: v is a leakage id when bits 15:8 are 0xFF, bits 7:0 at most 5 and v >= 0xFF01.
constexpr bool si_is_leakage_id(uint16_t v) { return (v >> 8) == 0xFF && (v & 0xFF) <= 5 && v >= kLeakageIdFirst; }
// si_patch_dependency_tables_based_on_leakage for one table: each leakage id replaced by its voltage; an id the list does not have stops the
// table (false; the entries before it stay patched) and the non-decreasing pass is skipped; otherwise each entry from count - 2 down to 0
// becomes min(v[j], v[j + 1]).
[[nodiscard]] bool si_patch_dependency_table(CiDependencyTable* table, const LeakageList& list);
// 4.9 VCE: the lower of the VCE table's voltage and the highest leakage voltage found (the VCE voltage when none was found).
uint16_t si_vce_min_vddc(uint16_t vce_voltage_mv, const LeakageList& list);

// ---------------------------------------------------------------------------------------------------------------------------------------
// GFX7 discrete (5.5)

struct CiLeakage {
  LeakageList vddc, vddci;
};
// ci_get_leakage_voltages. With the EVV platform cap (`evv`), VDDC only: for each id carried by a VDDC-on-engine-clock entry, the EVV voltage
// at that entry's engine clock. Otherwise the die's leakage id and the bins for VDDC and VDDCI; no leakage id gives empty lists.
CiLeakage ci_leakage_voltages(IAmdSiLeakageBios& bios, const CiPowerPlay& powerplay, bool evv);
// ci_patch_dependency_tables_with_leakage: the VDDC list into the VDDC-on-engine-clock and VDDC-on-memory-clock tables, the UVD, VCE, SAMU
// and ACP tables, the phase-shedding limits, the DC maximum VDDC and the CAC leakage table's vddc; the VDDCI list into the VDDCI-on-memory-
// clock table. A voltage that is not a listed id is left as it is. (The AC maxima are taken from the patched tables afterwards: see
// AmdSiCiDpm::upload.)
void ci_patch_leakage(CiPowerPlay* powerplay, const CiLeakage& leakage);

}  // namespace hardware::amd_si
