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

// The R7xx SMC tables (docs/Hardware/AMD/R600R700.md section 8.4 "Tables in SMC RAM", R600R700.Dpm.md 7.1, 7.6, 7.8, 7.10 step 4):
// the state table as the host fills it, its byte layout in SMC RAM (big-endian, 1304 bytes: the header with the SMIO and voltage mask
// tables, then the initial, ACPI, driver and ULV software states of 280 bytes, each three performance levels of 92 bytes), its upload
// to 0xB000, the copy of one software state over its slot (7.10 step 4), the soft registers at 0x0104 and the response-time values
// written there (7.8).
//
// The memory clock block of a level has two forms: RV770 and RV740 (MPLL_AD/DQ pairs) and RV730 and RV710 (CG_MPLL triple); the
// union in SMC RAM has the size of the larger (36 bytes) and the smaller form leaves its last word 0.
//
// Every RAM access goes through AmdR600Smc (its lock) with the SMC RAM limit of 7.1 (SMC_RAM_END, 0xC000).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Smc.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r600 {

inline constexpr uint32_t kSmcRamEnd = 0xC000;   // 7.1: the bound of every SMC RAM access

// 8.4 sizes and offsets of the state table.
inline constexpr uint32_t kSmcLevelBytes = 92;
inline constexpr uint32_t kSmcSwStateBytes = 4 + 3 * kSmcLevelBytes;   // 280
inline constexpr uint32_t kSmcTableHeaderBytes = 184;
inline constexpr uint32_t kSmcStateTableBytes = kSmcTableHeaderBytes + 4 * kSmcSwStateBytes;   // 1304
static_assert(kSmcSwStateBytes == 280 && kSmcStateTableBytes == 1304);
inline constexpr uint32_t kSmcSmioEntries = 32;

enum class AmdR600SmcSlot : uint8_t { Initial = 0, Acpi = 1, Driver = 2, Ulv = 3 };
// The SMC address of a software state's slot.
constexpr uint32_t smc_slot_address(AmdR600SmcSlot slot) {
  return kSmcStateTable + kSmcTableHeaderBytes + static_cast<uint32_t>(slot) * kSmcSwStateBytes;
}

// The memory clock form of a chip: RV770 and RV740, or RV730 and RV710. No form on R6xx (false).
enum class AmdR600SmcMclkForm : uint8_t { Rv770, Rv730 };
[[nodiscard]] bool smc_mclk_form(const AmdR600Chip& chip, AmdR600SmcMclkForm* out);

// 8.4 the thermal protection types and the system and extra flags of the header (Dpm 7.6).
namespace smc_table {
inline constexpr uint8_t kThermalInternal = 0x00, kThermalExternal = 0x01, kThermalNone = 0xFF;
inline constexpr uint8_t kSystemGpioDc = 0x01, kSystemStepVddc = 0x02, kSystemGddr5 = 0x04;
inline constexpr uint8_t kExtraGotoInitialOnAlert = 0x01, kExtraDontWaitForVblank = 0x08;
inline constexpr uint8_t kSwStateDc = 0x01;   // the software state's DC flag (Dpm 7.6 "flags = DC")
}  // namespace smc_table

struct AmdR600SmcVoltage {
  uint16_t value = 0;
  uint8_t index = 0;
};

struct AmdR600SmcEngineClock {
  uint32_t spll_func_cntl = 0, spll_func_cntl_2 = 0, spll_func_cntl_3 = 0;
  uint32_t spll_spread_spectrum = 0, spll_spread_spectrum_2 = 0;
  uint32_t sclk_value = 0;
};

// RV770 and RV740 form.
struct AmdR600SmcMclk770 {
  uint32_t mpll_ad_func_cntl = 0, mpll_ad_func_cntl_2 = 0, mpll_dq_func_cntl = 0, mpll_dq_func_cntl_2 = 0;
  uint32_t mclk_pwrmgt_cntl = 0, dll_cntl = 0, mpll_ss = 0, mpll_ss2 = 0;
  uint32_t mclk_value = 0;
};
// RV730 and RV710 form.
struct AmdR600SmcMclk730 {
  uint32_t mclk_pwrmgt_cntl = 0, dll_cntl = 0, mpll_func_cntl = 0, mpll_func_cntl_2 = 0, mpll_func_cntl_3 = 0;
  uint32_t mpll_ss = 0, mpll_ss2 = 0;
  uint32_t mclk_value = 0;
};

struct AmdR600SmcLevel {
  uint8_t arb_value = 0, seq_value = 0, display_watermark = 0, gen2_pcie = 0, gen2_xsp = 0, backbias = 0, strobe_mode = 0, mc_flags = 0;
  uint32_t a_t = 0, b_sp = 0;
  AmdR600SmcEngineClock sclk;
  AmdR600SmcMclk770 mclk770;   // used by the Rv770 form
  AmdR600SmcMclk730 mclk730;   // used by the Rv730 form
  AmdR600SmcVoltage vddc, mvdd, vddci;
  uint8_t state_flags = 0;
};

struct AmdR600SmcSwState {
  uint8_t flags = 0;
  AmdR600SmcLevel levels[3];   // low, medium, high
};

struct AmdR600SmcStateTable {
  uint8_t thermal_protect_type = smc_table::kThermalNone, system_flags = 0, max_vddc_index = 0, extra_flags = 0;
  uint8_t high_smio[kSmcSmioEntries] = {};
  uint32_t low_smio[kSmcSmioEntries] = {};
  uint8_t high_mask[4] = {};
  uint32_t low_mask[4] = {};
  AmdR600SmcSwState states[4];   // by AmdR600SmcSlot
};

// The SMC RAM bytes of a software state (`out` at least kSmcSwStateBytes) and of the whole table (at least kSmcStateTableBytes).
// False when `out` is too short.
[[nodiscard]] bool encode_sw_state(const AmdR600SmcSwState& state, AmdR600SmcMclkForm form, ByteView out);
[[nodiscard]] bool encode_state_table(const AmdR600SmcStateTable& table, AmdR600SmcMclkForm form, ByteView out);
// The reverse (for read-back checks): false when `in` is too short.
[[nodiscard]] bool decode_sw_state(ConstByteView in, AmdR600SmcMclkForm form, AmdR600SmcSwState* out);
[[nodiscard]] bool decode_state_table(ConstByteView in, AmdR600SmcMclkForm form, AmdR600SmcStateTable* out);

// 8.4 the soft registers (offsets from 0x0104).
namespace smc_soft {
inline constexpr uint32_t kMclkChangeTimeout = 0x00, kBabyStepTimer = 0x08, kBackBiasDelay = 0x0C, kVoltageDelay = 0x10,
                          kAcpiDelay = 0x2C, kSequencerIndex = 0x64, kMvddChangeTime = 0x68, kMclkSwitchLimit = 0x78,
                          kMcBlockDelay = 0x90, kUvdEnabled = 0x9C, kIsLombok = 0xA0;
}

// Dpm 7.8: the response-time counts for an engine reference clock `xclk` in 10 kHz units: time (us) x xclk / 1600.
struct AmdR600SmcResponseTimes {
  uint32_t voltage_delay = 0, backbias_delay = 0, acpi_delay = 0, mclk_change_timeout = 0;
};
inline constexpr uint32_t kDefaultVoltageResponseUs = 1000, kDefaultBackbiasResponseUs = 1000, kAcpiResponseUs = 15000,
                          kMclkChangeTimeoutUs = 100000;
AmdR600SmcResponseTimes smc_response_times(uint32_t xclk, uint32_t voltage_response_us = kDefaultVoltageResponseUs,
                                           uint32_t backbias_response_us = kDefaultBackbiasResponseUs);

class AmdR600SmcTables {
 public:
  // `chip` chooses the memory clock form (R6xx: every call answers NoSmc).
  AmdR600SmcTables(AmdR600Smc& smc, const AmdR600Chip& chip) : smc_(smc), present_(smc_mclk_form(chip, &form_)) {}
  AmdR600SmcTables(const AmdR600SmcTables&) = delete;
  AmdR600SmcTables& operator=(const AmdR600SmcTables&) = delete;

  // Dpm 7.9 step 15: the whole table to 0xB000. NoSmc on R6xx.
  [[nodiscard]] AmdR600SmcStatus upload(const AmdR600SmcStateTable& table);
  // Dpm 7.10 step 4: one software state over its slot (280 bytes).
  [[nodiscard]] AmdR600SmcStatus upload_state(AmdR600SmcSlot slot, const AmdR600SmcSwState& state);
  // The table as SMC RAM holds it now.
  [[nodiscard]] AmdR600SmcStatus read_back(AmdR600SmcStateTable* out);
  bool present() const { return present_; }
  AmdR600SmcMclkForm form() const { return form_; }

  // A soft register: one big-endian 32-bit word at 0x0104 + `offset` (a multiple of 4).
  [[nodiscard]] AmdR600SmcStatus write_soft(uint32_t offset, uint32_t value);
  [[nodiscard]] AmdR600SmcStatus read_soft(uint32_t offset, uint32_t* value);
  // Dpm 7.9 step 16: the four response-time soft registers.
  [[nodiscard]] AmdR600SmcStatus write_response_times(const AmdR600SmcResponseTimes& times);

 private:
  AmdR600Smc& smc_;
  AmdR600SmcMclkForm form_ = AmdR600SmcMclkForm::Rv770;
  bool present_;
};

}  // namespace hardware::amd_r600
