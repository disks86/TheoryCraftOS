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

// The power states of the BIOS as the three DPM engines of this generation keep them (docs/Hardware/AMD/R600R700.Dpm.md sections 1
// and 2). The bytes of the PowerPlay table are read by the AtomBios unit (AmdAtomPowerPlay: header, states, non-clock entries and
// the R600 / RS780 clock-info layouts, every offset checked against the table); this layer turns them into the per-engine state:
//
//   - RV6xx and R7xx: three performance levels (low, medium, high) from the first three clock entries of each state;
//   - RS780 / RS880: one clock entry with the low and high engine clocks and a voltage code;
//
// with the fix-ups of section 2 (UVD default clocks, the 0xFF01 maximum-VDDC placeholder, the RV610/RV630 gen 2 rule, the boot state's
// firmware-info clocks and voltage, the R7xx ACPI voltage and the VDDC range, the response-time defaults). The result is a plain list
// owned by the table; it is built once at DPM set-up and only read afterwards.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Chip.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::amd_r600 {

// Section 1: the DPM engine of a family (None for R600, which has only the profile method).
enum class AmdR600DpmEngine : uint8_t { None, Rv6xx, Rs780, Rv770 };
AmdR600DpmEngine dpm_engine(const AmdR600Chip& chip);

// Section 2: the clock-entry flags (ATOM_PPLIB_R600_FLAGS_*).
namespace dpm_flags {
inline constexpr uint32_t kPcieGen2 = 0x01, kUvdSafe = 0x02, kBackBias = 0x04, kMemoryOdtOff = 0x08, kMemoryDllOff = 0x10, kLowPower = 0x20;
}
// The classification bits section 2 tests (AtomBios.PowerPlay.md).
namespace dpm_class {
inline constexpr uint16_t kBoot = 0x0008, kThermal = 0x0010, kUvd = 0x0400, kAcpi = 0x1000, kHd2 = 0x2000, kHd = 0x4000, kSd = 0x8000;
inline constexpr uint16_t kMvc2 = 0x0004;   // classification 2
}
// The platform capabilities the DPM sequences test (ATOM_PP_PLATFORM_CAP_*).
namespace dpm_caps {
inline constexpr uint32_t kBackBias = 1, kAspmL0s = 8, kAspmL1 = 16, kHardwareDc = 32, kStepVddc = 128, kTurnOffPllAspmL1 = 1024;
}

// Section 2: RS780 voltage codes; Unknown for code 0 and for any code the document does not list (the voltage is then left alone).
enum class AmdR600Rs780Voltage : uint8_t { Unknown, Low, High };

struct AmdR600PowerLevel {
  uint32_t sclk = 0, mclk = 0;   // 10 kHz
  uint32_t flags = 0;            // dpm_flags
  uint16_t vddc = 0;             // mV
  uint16_t reserved = 0;
};
static_assert(sizeof(AmdR600PowerLevel) == 16);

inline constexpr uint32_t kDpmLevels = 3;   // low, medium, high
enum class AmdR600DpmLevel : uint8_t { Low = 0, Medium = 1, High = 2 };

struct AmdR600PowerState {
  // From the non-clock entry.
  uint32_t caps = 0;
  uint16_t classification = 0, classification2 = 0;
  uint32_t vclk = 0, dclk = 0;   // 10 kHz; the UVD defaults when a UVD state carries 0
  // RV6xx and R7xx: levels[0..level_count) are the low, medium and high levels; a state with fewer than three clock entries leaves the
  // missing levels 0 (level_count says how many the BIOS gave).
  uint8_t level_count = 0;
  // RS780 / RS880.
  AmdR600Rs780Voltage min_voltage = AmdR600Rs780Voltage::Unknown, max_voltage = AmdR600Rs780Voltage::Unknown;
  uint32_t sclk_low = 0, sclk_high = 0;   // 10 kHz
  uint32_t rs780_flags = 0;
  AmdR600PowerLevel levels[kDpmLevels];

  bool boot() const { return (classification & dpm_class::kBoot) != 0; }
  bool acpi() const { return (classification & dpm_class::kAcpi) != 0; }
  bool uvd_state() const { return (classification & dpm_class::kUvd) != 0; }
  // Section 2: a state that plays video (UVD, HD2, HD, SD, or MVC in classification 2).
  bool uses_uvd() const {
    return (classification & (dpm_class::kUvd | dpm_class::kHd2 | dpm_class::kHd | dpm_class::kSd)) != 0 ||
           (classification2 & dpm_class::kMvc2) != 0;
  }
  const AmdR600PowerLevel& level(AmdR600DpmLevel l) const { return levels[static_cast<uint8_t>(l)]; }
};

// The firmware-info and voltage facts section 2 needs, read by the caller from the same image (AtomBios FirmwareInfo, voltage objects).
struct AmdR600PowerInputs {
  uint32_t default_sclk = 0, default_mclk = 0;   // 10 kHz (FirmwareInfo default engine and memory clocks)
  uint16_t default_vddc = 0;                     // mV (the board's default VDDC: R7xx boot state)
  uint16_t max_vddc = 0;                         // mV; 0 when ATOM reports no maximum (0xFF01 is then kept as it is)
};

enum class AmdR600PowerStatus : uint8_t {
  Ok,
  NoDpm,           // R600: no DPM engine (section 1)
  TableError,      // the PowerPlay table refused a state, a non-clock entry or a clock entry (atom_error() says which)
  NoStates,        // the table has no state
  EmptyState,      // a state refers to no clock entry
  NoBootState,     // no state is classed BOOT: DPM cannot start (falls back to the profile method)
  OutOfMemory,
};

inline constexpr uint32_t kDpmDefaultResponseUs = 1000;   // R600_VOLTAGERESPONSETIME_DFLT, R600_BACKBIASRESPONSETIME_DFLT

class AmdR600PowerTable {
 public:
  explicit AmdR600PowerTable(allocators::IAllocator& allocator) : states_(allocator) {}
  AmdR600PowerTable(const AmdR600PowerTable&) = delete;
  AmdR600PowerTable& operator=(const AmdR600PowerTable&) = delete;

  // Reads every state of an opened PowerPlay table for `chip` (section 2). On any failure the table is left empty. The VDDC fix-ups
  // apply on RV6xx and R7xx, the RS780 voltage codes on RS780 / RS880.
  [[nodiscard]] AmdR600PowerStatus parse(const AmdR600Chip& chip, const amd_atom::AmdAtomPowerPlay& powerplay, const AmdR600PowerInputs& inputs);

  uint32_t count() const { return static_cast<uint32_t>(states_.count()); }
  const AmdR600PowerState& state(uint32_t index) const { return states_[index]; }
  AmdR600DpmEngine engine() const { return engine_; }
  uint32_t boot_index() const { return boot_index_; }
  const AmdR600PowerState& boot_state() const { return states_[boot_index_]; }
  // The state classed UVDSTATE (the last one when several are), if any.
  bool has_uvd_state() const { return has_uvd_; }
  uint32_t uvd_index() const { return uvd_index_; }

  // From the PowerPlay header.
  uint32_t platform_caps() const { return platform_caps_; }
  bool has_cap(uint32_t cap) const { return (platform_caps_ & cap) != 0; }
  uint32_t voltage_response_us() const { return voltage_response_us_; }
  uint32_t backbias_response_us() const { return backbias_response_us_; }

  // R7xx: the ACPI state's VDDC and gen 2 (from its last level), and the VDDC range over every level of every state.
  bool has_acpi() const { return has_acpi_; }
  uint16_t acpi_vddc() const { return acpi_vddc_; }
  bool acpi_pcie_gen2() const { return acpi_pcie_gen2_; }
  uint16_t min_vddc_in_table() const { return min_vddc_; }
  uint16_t max_vddc_in_table() const { return max_vddc_; }

  // The PowerPlay error behind a TableError.
  amd_atom::AtomError atom_error() const { return atom_error_; }

 private:
  void clear();
  void apply_level(const AmdR600Chip& chip, const amd_atom::AtomPplibClockInfo& info, const AmdR600PowerInputs& inputs, AmdR600PowerState& s,
                   uint32_t level);
  void apply_rs780(const amd_atom::AtomPplibClockInfo& info, const AmdR600PowerInputs& inputs, AmdR600PowerState& s);

  List<AmdR600PowerState> states_;
  AmdR600DpmEngine engine_ = AmdR600DpmEngine::None;
  uint32_t boot_index_ = 0, uvd_index_ = 0;
  bool has_uvd_ = false, has_acpi_ = false, acpi_pcie_gen2_ = false;
  uint16_t acpi_vddc_ = 0, min_vddc_ = 0, max_vddc_ = 0;
  uint32_t platform_caps_ = 0, voltage_response_us_ = 0, backbias_response_us_ = 0;
  amd_atom::AtomError atom_error_ = amd_atom::AtomError::None;
};

}  // namespace hardware::amd_r600
