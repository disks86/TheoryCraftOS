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

// What the R600/R700 power management asks the video BIOS (docs/Hardware/AMD/R600R700.md 15.5 and R600R700.Dpm.md 5.1-5.6, 5.9; the
// tables are those of docs/Hardware/AMD/AtomBios.md 15.2, 15.3 and 15.5):
//
//   - the engine and memory PLL dividers of a clock (ComputeMemoryEnginePLL), the DRAM timings for an engine clock (DynamicMemorySettings),
//     and the engine and memory clocks themselves (SetEngineClock / SetMemoryClock, 15.5 "through ATOM", the profile method);
//   - whether a voltage is GPIO-controlled, the GPIO pins and values of a voltage (SetVoltage crev 2, GET_GPIOMASK / GET_GPIOVAL), the
//     regulator step and the voltage range (VoltageObjectInfo), and setting a voltage (SetVoltage);
//   - the internal engine and memory spread-spectrum entries (ASIC_InternalSS_Info).
//
// IAmdR600DpmBios is what the DPM sequences use, so that their tests can answer for the BIOS; AmdR600AtomDpmBios answers through the
// AtomBios unit's interpreter. VoltageObjectInfo frev 1 / 2 (crev 1: ATOM_VOLTAGE_OBJECT with a formula, crev 2: ATOM_VOLTAGE_OBJECT_V2 with
// a lookup table; AtomBios.DataTables.md) is decoded here: the AtomBios unit reads only the 3.1 and 4.1 forms. See the status file for the
// facts these decoders take from the reference.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DpmMath.hpp"

namespace hardware::amd_r600 {

// SET_VOLTAGE_TYPE_ASIC_VDDC / _MVDDC.
enum class AmdR600VoltageType : uint8_t { Vddc = 1, Mvddc = 2 };

// What COMPUTE_MEMORY_PLL_PARAM returns, written to an MPLL_FREQ_LEVEL entry as it is (Dpm 5.3), and the fractional feedback divider,
// the MPLL VCO mode and the dither flag the R7xx memory clock forms take (Dpm 7.4).
struct AmdR600MemoryDividers {
  uint32_t ref_div = 0, fb_div = 0, post_div = 0;
  uint32_t fb_div_frac = 0;
  bool post_div_enabled = false;
  bool vco_mode = false;    // ATOM_PLL_CNTL_FLAG_MPLL_VCO_MODE
  bool dithering = false;   // ATOM_PLL_CNTL_FLAG_FRACTION_DISABLE clear
};

// The memory type of a VRAM module: the high nibble of its ucMemoryType, coded as MC_MISC0's memory type (AtomBios.Constants.md).
enum class AmdR600MemoryType : uint8_t { Unknown = 0, Gddr1 = 1, Ddr2 = 2, Gddr3 = 3, Gddr4 = 4, Gddr5 = 5, Hbm = 6, Ddr3 = 0xB };
AmdR600MemoryType memory_type_from_code(uint8_t uc_memory_type);

// An internal spread-spectrum entry: percentage and rate as ASIC_InternalSS_Info gives them (15.3).
struct AmdR600SpreadSpectrum {
  uint32_t percentage = 0, rate = 0;
};
enum class AmdR600SsClock : uint8_t { Engine, Memory };

// The voltage GPIOs of one voltage: the pins the regulator uses and the value that selects the voltage. Pins 0-31 come from the BIOS;
// the CG block has three more (32-34, Dpm 4), which the 32-bit SetVoltage answer cannot name.
struct AmdR600VoltageGpio {
  uint64_t value = 0, mask = 0;
};

class IAmdR600DpmBios {
 public:
  // False when the BIOS has no answer (table missing, wrong revision, the table failed).
  [[nodiscard]] virtual bool engine_dividers(uint32_t sclk_10khz, AmdR600EngineDividers* out) = 0;
  [[nodiscard]] virtual bool memory_dividers(uint32_t mclk_10khz, AmdR600MemoryDividers* out) = 0;
  // Dpm 5.4 step 2: DynamicMemorySettings for an engine clock and memory clock (the RV6xx sequence passes memory clock 0).
  [[nodiscard]] virtual bool engine_dram_timings(uint32_t sclk_10khz, uint32_t mclk_10khz) = 0;
  // 15.5: SetEngineClock / SetMemoryClock.
  [[nodiscard]] virtual bool set_engine_clock(uint32_t sclk_10khz) = 0;
  [[nodiscard]] virtual bool set_memory_clock(uint32_t mclk_10khz) = 0;

  virtual bool voltage_is_gpio(AmdR600VoltageType type) = 0;
  [[nodiscard]] virtual bool voltage_gpio(AmdR600VoltageType type, uint16_t mv, AmdR600VoltageGpio* out) = 0;
  // The regulator step (mV) and the range; round_voltage puts a voltage on the regulator's grid (Dpm 5.6 step 8).
  [[nodiscard]] virtual bool voltage_step(AmdR600VoltageType type, uint16_t* mv) = 0;
  [[nodiscard]] virtual bool voltage_range(AmdR600VoltageType type, uint16_t* min_mv, uint16_t* max_mv) = 0;
  [[nodiscard]] virtual bool set_voltage(AmdR600VoltageType type, uint16_t mv) = 0;

  // The first internal entry for `clock` whose range covers `clock_10khz` (0: any entry). False when there is none.
  [[nodiscard]] virtual bool internal_ss(AmdR600SsClock clock, uint32_t clock_10khz, AmdR600SpreadSpectrum* out) = 0;

  // Dpm 7.1 step 4 / 7.2: the memory type of VRAM module `module_index` (BIOS_SCRATCH_4 bits 23:16). False when the BIOS does not say.
  [[nodiscard]] virtual bool memory_module_type(uint8_t module_index, AmdR600MemoryType* out) = 0;

 protected:
  IAmdR600DpmBios() = default;
  ~IAmdR600DpmBios() = default;
};

// ---------------------------------------------------------------------------------------------------------------------------------------
// VoltageObjectInfo frev 1 / 2 (crev 1 and 2).

inline constexpr uint8_t kVoltageControlledByGpio = 0x80;   // ucVoltageControlId
inline constexpr uint32_t kMaxVoltageLutEntries = 32;       // ATOM_VOLTAGE_FORMULA_V2 holds 32 entries

struct AmdR600VoltageObject {
  uint8_t type = 0;
  uint8_t control_id = 0;
  bool lut = false;   // crev 2: entries[]; crev 1: the formula
  // crev 1 (ATOM_VOLTAGE_FORMULA).
  uint16_t base_mv = 0, step_mv = 0;
  uint8_t entry_count = 0, flag = 0;
  // crev 2 (ATOM_VOLTAGE_FORMULA_V2).
  struct Entry {
    uint16_t code = 0, mv = 0;
  } entries[kMaxVoltageLutEntries];

  bool gpio() const { return control_id == kVoltageControlledByGpio; }
  // The step and the range (the reference's formulas: a crev 1 formula with flag bit 0 has half-size steps and entries / 2 of them;
  // crev 2 has no step and its range is the first and last entry). False when the object cannot answer.
  [[nodiscard]] bool step(uint16_t* mv) const;
  [[nodiscard]] bool range(uint16_t* min_mv, uint16_t* max_mv) const;
};

enum class AmdR600VoltageTableStatus : uint8_t {
  Ok,
  NotFound,      // no object of that type (or no table)
  BadRevision,   // not frev 1/2 with crev 1/2
  Malformed,     // an object leaves the table, or a crev 2 object has more than 32 entries
};
// Walks the table at image offset `table` (its 4-byte header first) for the first object of `type`. Each crev 1 object is 0x1A + its
// entry count bytes long (the formula's adjust entries are bytes), each crev 2 object 0x16 + 4 x its entry count.
[[nodiscard]] AmdR600VoltageTableStatus find_voltage_object(ConstByteView image, uint32_t table, uint8_t type, AmdR600VoltageObject* out);

// ---------------------------------------------------------------------------------------------------------------------------------------
// VRAM_Info frev 1 crev 3 (ATOM_VRAM_INFO_V3, modules ATOM_VRAM_MODULE_V3: walked by usSize, type in asMemory.ucMemoryType at +0x18)
// and crev 4 (ATOM_VRAM_INFO_V4, modules ATOM_VRAM_MODULE_V4: walked by usModuleSize, type ucMemoryType at +0x0B); the module count is
// ucNumOfVRAMModule (+0x13), the modules start at +0x14 (AtomBios.DataTables.md). The other revisions are the AtomBios unit's
// (AmdAtomMemoryInfo, vram_info 2.3 and later).

enum class AmdR600VramInfoStatus : uint8_t {
  Ok,
  BadRevision,   // not frev 1 with crev 3 or 4
  NoModule,      // the module index is not below the module count
  Malformed,     // the table or a module leaves the image, or a module's size is too small to hold its type byte
};
[[nodiscard]] AmdR600VramInfoStatus find_memory_type(ConstByteView image, uint32_t table, uint8_t module_index, AmdR600MemoryType* out);

// ---------------------------------------------------------------------------------------------------------------------------------------

class AmdR600AtomDpmBios final : public IAmdR600DpmBios {
 public:
  // `firmware_capability`: FirmwareInfo's usFirmwareCapability (it gates the engine and memory spread-spectrum entries, 15.3).
  AmdR600AtomDpmBios(amd_atom::AmdAtomInterpreter& interpreter, const amd_atom::AmdAtomImage& image, uint32_t firmware_capability)
      : interpreter_(interpreter), image_(image), firmware_capability_(firmware_capability) {}

  [[nodiscard]] bool engine_dividers(uint32_t sclk_10khz, AmdR600EngineDividers* out) override;
  [[nodiscard]] bool memory_dividers(uint32_t mclk_10khz, AmdR600MemoryDividers* out) override;
  [[nodiscard]] bool engine_dram_timings(uint32_t sclk_10khz, uint32_t mclk_10khz) override;
  [[nodiscard]] bool set_engine_clock(uint32_t sclk_10khz) override;
  [[nodiscard]] bool set_memory_clock(uint32_t mclk_10khz) override;
  bool voltage_is_gpio(AmdR600VoltageType type) override;
  [[nodiscard]] bool voltage_gpio(AmdR600VoltageType type, uint16_t mv, AmdR600VoltageGpio* out) override;
  [[nodiscard]] bool voltage_step(AmdR600VoltageType type, uint16_t* mv) override;
  [[nodiscard]] bool voltage_range(AmdR600VoltageType type, uint16_t* min_mv, uint16_t* max_mv) override;
  [[nodiscard]] bool set_voltage(AmdR600VoltageType type, uint16_t mv) override;
  [[nodiscard]] bool internal_ss(AmdR600SsClock clock, uint32_t clock_10khz, AmdR600SpreadSpectrum* out) override;
  [[nodiscard]] bool memory_module_type(uint8_t module_index, AmdR600MemoryType* out) override;

 private:
  [[nodiscard]] AmdR600VoltageTableStatus legacy_object(AmdR600VoltageType type, AmdR600VoltageObject* out) const;
  [[nodiscard]] bool voltage_query(AmdR600VoltageType type, uint8_t mode, uint16_t mv, uint32_t* out);

  amd_atom::AmdAtomInterpreter& interpreter_;
  const amd_atom::AmdAtomImage& image_;
  uint32_t firmware_capability_;
};

}  // namespace hardware::amd_r600
