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

// The power-management command tables (docs/Hardware/AMD/AtomBios.md 15.2, 15.5, 15.8): the parameter space each revision takes and what it
// returns, run through the interpreter.
//
//   - ComputeMemoryEnginePLL (60) crev 2, 3, 4, 5, 6, 7 and compute_gpu_clock 1.8; ComputeMemoryClockParam (70) 2.1;
//     DynamicMemorySettings (63) in its engine, memory and MC-DPM forms; SetEngineClock / SetMemoryClock (10, 11), legacy and 2.1;
//     getsmuclockinfo 3.1 (41);
//   - SetVoltage (67) crev 1-3 and 1.4: set, the maximum VDDC query, the voltage of a leakage id, the die's leakage id;
//   - GetVoltageInfo (80) 1.2 EVV voltage; ReadEfuseValue (69) legacy and 3.1.
//
// Every call checks the table's revision first (BadRevision when the image's table is not one the call knows; TableMissing when the image has
// none) and returns the interpreter's error when the table fails. `run`, when given, receives the run.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"

namespace hardware::amd_atom {

// ---------------------------------------------------------------------------------------------------------------------------------------
// 15.2 clock dividers

enum class AtomPllClock : uint8_t { Memory = 1, Engine = 2 };   // COMPUTE_MEMORY_PLL_PARAM / COMPUTE_ENGINE_PLL_PARAM

struct AtomPllRequest {
  AtomPllClock clock = AtomPllClock::Engine;
  uint32_t clock_10khz = 0;          // at most 24 bits
  bool strobe_mode = false;          // crev 2/3/5 memory (V5 ucInputFlag), ComputeMemoryClockParam
  uint8_t gpu_clock_flag = 0;        // crev 6/7: COMPUTE_GPUCLK_INPUT_FLAG_* (0 default GPU clock, 1 SCLK); 1.8: 0 default, 1 GFXCLK, 2 UCLK
};

struct AtomPllResult {
  uint8_t crev = 0;
  // crev 2, 3, 5, 6.
  uint16_t fb_div = 0, fb_div_frac = 0;
  uint8_t ref_div = 0, post_div = 0, control_flags = 0;
  // crev 4, 6, 7, 1.8: the clock the dividers give (10 kHz), and crev 4/6's post divider in the clock dword.
  uint32_t actual_clock_10khz = 0;
  uint8_t clock_post_div = 0;
  // crev 7 (fractional SCLK PLL).
  uint16_t fcw_int = 0, fcw_frac = 0, ssc_fcw1_int = 0, ssc_fcw1_frac = 0, pcc_fcw_int = 0, ssc_fcw_slew_frac = 0, pcc_fcw_slew_frac = 0;
  uint8_t vco_mode = 0, pll_range = 0, ssc_enable = 0;
  // 1.8.
  uint8_t dfs_did = 0;
  uint32_t pll_fb_mult = 0, pll_ss_fbsmult = 0;
  uint16_t pll_ss_slew_frac = 0;
  uint8_t pll_ss_enable = 0;

  bool post_div_enabled() const { return (control_flags & 0x1) != 0; }    // ATOM_PLL_CNTL_FLAG_PLL_POST_DIV_EN
  bool mpll_vco_mode() const { return (control_flags & 0x2) != 0; }       // ATOM_PLL_CNTL_FLAG_MPLL_VCO_MODE
  bool dithering() const { return (control_flags & 0x4) == 0; }           // ATOM_PLL_CNTL_FLAG_FRACTION_DISABLE clear
};
[[nodiscard]] AtomError compute_pll(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomPllRequest& request, AtomPllResult* result,
                                    AtomRun* run = nullptr);

// ComputeMemoryClockParam 2.1 (SI).
struct AtomMemoryClockParam {
  uint16_t fb_div = 0, fb_div_frac = 0;
  uint8_t post_div = 0, dll_speed = 0, bw_control = 0, control_flags = 0;
  uint8_t vco_mode() const { return control_flags & 0x3; }                // MPLL_CNTL_FLAG_VCO_MODE_MASK
  bool yclk_bypass_dq_pll() const { return (control_flags & 0x4) != 0; }  // MPLL_CNTL_FLAG_BYPASS_DQ_PLL
  bool qdr() const { return (control_flags & 0x8) != 0; }                 // MPLL_CNTL_FLAG_QDR_ENABLE
  bool half_rate() const { return (control_flags & 0x10) != 0; }          // MPLL_CNTL_FLAG_AD_HALF_RATE
};
[[nodiscard]] AtomError compute_memory_clock_param(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t mclk_10khz, bool strobe_mode,
                                                   AtomMemoryClockParam* result, AtomRun* run = nullptr);

// DynamicMemorySettings: the memory timings for an engine/memory clock pair (sclk | COMPUTE_ENGINE_PLL_PARAM << 24, mclk), for a memory clock
// alone (mclk | COMPUTE_MEMORY_PLL_PARAM << 24) or, smu7's form, for a memory clock and its DPM level (mclk | ADJUST_MC_SETTING_PARAM << 24,
// ucMclkDPMState).
[[nodiscard]] AtomError dynamic_memory_settings_engine(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t sclk_10khz,
                                                       uint32_t mclk_10khz, AtomRun* run = nullptr);
[[nodiscard]] AtomError dynamic_memory_settings_memory(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t mclk_10khz,
                                                       AtomRun* run = nullptr);
[[nodiscard]] AtomError dynamic_memory_settings_mc_dpm(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t mclk_10khz,
                                                       uint8_t dpm_level, AtomRun* run = nullptr);

// SetEngineClock / SetMemoryClock: one dword, the clock (10 kHz) in bits 23:0 and the flag byte (b3* of atombios.h / setengineclock 2.1) in
// bits 31:24.
[[nodiscard]] AtomError set_engine_clock(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t sclk_10khz, uint8_t flags,
                                         AtomRun* run = nullptr);
[[nodiscard]] AtomError set_memory_clock(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t mclk_10khz, uint8_t flags,
                                         AtomRun* run = nullptr);

// getsmuclockinfo 3.1.
enum class AtomSmuClockQuery : uint8_t { ClockFrequency = 0, PllVcoFrequency = 1, PllReferenceFrequency = 2 };
struct AtomSmuClockResult {
  uint32_t value = 0;
  bool in_hz = false;   // ClockFrequency: Hz; the PLL queries: 10 kHz
  uint32_t to_10khz() const { return in_hz ? value / 10000 : value; }
};
[[nodiscard]] AtomError smu_clock_info(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t syspll_id, uint8_t clock_id,
                                       AtomSmuClockQuery query, uint8_t dfs_did, AtomSmuClockResult* result, AtomRun* run = nullptr);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 15.5 SetVoltage, 15.8 GetVoltageInfo and ReadEfuseValue

// Sets a voltage: crev 1 takes `level` as the voltage index byte; crev 2, 3 and 1.4 as a u16 (mV or id by mode).
[[nodiscard]] AtomError set_voltage(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t type, uint8_t mode, uint16_t level,
                                    AtomRun* run = nullptr);
// crev 2, SET_VOLTAGE_GET_MAX_VOLTAGE: the maximum VDDC (mV). BadRevision on other revisions (crev 1 has no query).
[[nodiscard]] AtomError max_vddc(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint16_t* mv, AtomRun* run = nullptr);
// crev 3, ATOM_GET_VOLTAGE_LEVEL: the real voltage (mV) of a voltage / leakage id of `type`.
[[nodiscard]] AtomError voltage_of_id(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t type, uint16_t id, uint16_t* mv,
                                      AtomRun* run = nullptr);
// crev 3 or 4, ATOM_GET_LEAKAGE_ID with type 0 and level 0: the die's leakage id.
[[nodiscard]] AtomError leakage_id(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint16_t* id, AtomRun* run = nullptr);

// GetVoltageInfo 1.2, ATOM_GET_VOLTAGE_EVV_VOLTAGE for VDDC: the voltage of virtual id `virtual_id` at engine clock `sclk_10khz`.
struct AtomEvvVoltageResult {
  uint16_t mv = 0;
  uint16_t vid = 0;           // regulator VID
  uint16_t tdp_current = 0;   // 0.01 A
  uint16_t tdp_power = 0;     // 0.1 W
};
[[nodiscard]] AtomError evv_voltage(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint16_t virtual_id, uint32_t sclk_10khz,
                                    AtomEvvVoltageResult* result, AtomRun* run = nullptr);

// ReadEfuseValue: bits [first_bit, last_bit] (at most 32), masked to their length. Legacy form: usEfuseIndex = (first / 32) x 4, ucBitShift =
// first mod 32, ucBitLength = last - first + 1. 3.1 form (table frev 3): efuse_start_index = first_bit, bitslen = the length. *value is 0
// whenever the call fails (15.8: a table failure means "value 0"). BadArgument for last < first or more than 32 bits.
[[nodiscard]] AtomError read_efuse(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t first_bit, uint32_t last_bit, uint32_t* value,
                                   AtomRun* run = nullptr);

}  // namespace hardware::amd_atom
