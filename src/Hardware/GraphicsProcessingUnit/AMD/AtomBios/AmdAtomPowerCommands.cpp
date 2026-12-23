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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomParams.hpp"

namespace hardware::amd_atom {

namespace {

using namespace legacy;   // the atombios.h constants

constexpr uint32_t kClockMask = 0x00FFFFFFu;   // SET_CLOCK_FREQ_MASK
static_assert(kClockMask == SET_CLOCK_FREQ_MASK);
static_assert(static_cast<uint8_t>(AtomPllClock::Memory) == COMPUTE_MEMORY_PLL_PARAM && static_cast<uint8_t>(AtomPllClock::Engine) == COMPUTE_ENGINE_PLL_PARAM);

// Every PS below is the table's largest documented _PS_ALLOCATION or more (8.7): extra zeroed dwords are harmless, a short PS is not.
constexpr uint32_t kPsBytes = 48;
using Params = AtomParams<kPsBytes>;

AtomError command_or_error(const AmdAtomImage& image, uint32_t index, AtomTable* table) {
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  *table = image.command_table(index);
  return table->present() ? AtomError::None : table->error;
}

AtomError execute(AmdAtomInterpreter& interpreter, uint32_t index, Params& ps, AtomRun* run) {
  if (!ps.ok()) [[unlikely]] return AtomError::BadArgument;
  const AtomRun result = interpreter.execute(index, ps.view());
  if (run) *run = result;
  return result.error;
}

// ATOM_S_MPLL_FB_DIVIDER: fraction in the low half, integer in the high half.
void split_fb_div(uint32_t value, AtomPllResult* r) {
  r->fb_div_frac = static_cast<uint16_t>(value & 0xFFFF);
  r->fb_div = static_cast<uint16_t>(value >> 16);
}

}  // namespace

AtomError compute_pll(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomPllRequest& request, AtomPllResult* result, AtomRun* run) {
  *result = AtomPllResult();
  AtomTable table;
  if (const AtomError e = command_or_error(image, command::kComputeMemoryEnginePLL, &table); e != AtomError::None) [[unlikely]] return e;
  if (request.clock_10khz > kClockMask) [[unlikely]] return AtomError::BadArgument;
  if (table.frev != 1) [[unlikely]] return AtomError::BadRevision;
  Params ps;
  AtomPllResult r;
  r.crev = table.crev;
  switch (table.crev) {
    case 2:
    case 3:
    case 5: {
      // Engine: V3 layout; memory: V5 with the optional strobe flag. Both take clock type << 24 | clock.
      namespace v3 = legacy::COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V3;
      namespace v5 = legacy::COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V5;
      static_assert(v3::ulClockParams.offset == v5::ulClockParams.offset && v3::ucRefDiv.offset == v5::ucRefDiv.offset &&
                    v3::ucPostDiv.offset == v5::ucPostDiv.offset && v3::ucCntlFlag.offset == v5::ucCntlFlag.offset);
      ps.set(v3::ulClockParams, (uint32_t{static_cast<uint8_t>(request.clock)} << 24) | request.clock_10khz);
      if (request.clock == AtomPllClock::Memory && request.strobe_mode) ps.set(v5::ucInputFlag, MPLL_INPUT_FLAG_STROBE_MODE_EN);
      if (const AtomError e = execute(interpreter, command::kComputeMemoryEnginePLL, ps, run); e != AtomError::None) [[unlikely]] return e;
      split_fb_div(ps.get(v3::ulFbDiv), &r);
      r.ref_div = static_cast<uint8_t>(ps.get(v3::ucRefDiv));
      r.post_div = static_cast<uint8_t>(ps.get(v3::ucPostDiv));
      r.control_flags = static_cast<uint8_t>(ps.get(v3::ucCntlFlag));
      break;
    }
    case 4: {
      namespace v4 = legacy::COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V4;
      ps.set(v4::ulClock, request.clock_10khz);
      if (const AtomError e = execute(interpreter, command::kComputeMemoryEnginePLL, ps, run); e != AtomError::None) [[unlikely]] return e;
      r.actual_clock_10khz = ps.get(v4::ulClock);
      r.clock_post_div = static_cast<uint8_t>(ps.get(v4::ucPostDiv));
      r.post_div = r.clock_post_div;
      break;
    }
    case 6:
    case 7: {
      namespace in = legacy::ATOM_COMPUTE_CLOCK_FREQ;
      namespace v4 = legacy::COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V4;
      ps.set(in::ulClockFreq, request.clock_10khz);
      ps.set(in::ulComputeClockFlag, request.gpu_clock_flag);
      if (const AtomError e = execute(interpreter, command::kComputeMemoryEnginePLL, ps, run); e != AtomError::None) [[unlikely]] return e;
      r.actual_clock_10khz = ps.get(v4::ulClock);
      r.clock_post_div = static_cast<uint8_t>(ps.get(v4::ucPostDiv));
      if (table.crev == 6) {
        namespace o = legacy::COMPUTE_GPU_CLOCK_OUTPUT_PARAMETERS_V1_6;
        split_fb_div(ps.get(o::ulFbDiv), &r);
        r.ref_div = static_cast<uint8_t>(ps.get(o::ucPllRefDiv));
        r.post_div = static_cast<uint8_t>(ps.get(o::ucPllPostDiv));
        r.control_flags = static_cast<uint8_t>(ps.get(o::ucPllCntlFlag));
      } else {
        namespace o = legacy::COMPUTE_GPU_CLOCK_OUTPUT_PARAMETERS_V1_7;
        r.fcw_frac = static_cast<uint16_t>(ps.get(o::usSclk_fcw_frac));
        r.fcw_int = static_cast<uint16_t>(ps.get(o::usSclk_fcw_int));
        r.post_div = static_cast<uint8_t>(ps.get(o::ucSclkPostDiv));
        r.vco_mode = static_cast<uint8_t>(ps.get(o::ucSclkVcoMode));
        r.pll_range = static_cast<uint8_t>(ps.get(o::ucSclkPllRange));
        r.ssc_enable = static_cast<uint8_t>(ps.get(o::ucSscEnable));
        r.ssc_fcw1_frac = static_cast<uint16_t>(ps.get(o::usSsc_fcw1_frac));
        r.ssc_fcw1_int = static_cast<uint16_t>(ps.get(o::usSsc_fcw1_int));
        r.pcc_fcw_int = static_cast<uint16_t>(ps.get(o::usPcc_fcw_int));
        r.ssc_fcw_slew_frac = static_cast<uint16_t>(ps.get(o::usSsc_fcw_slew_frac));
        r.pcc_fcw_slew_frac = static_cast<uint16_t>(ps.get(o::usPcc_fcw_slew_frac));
      }
      break;
    }
    case 8: {
      namespace in = fw::compute_gpu_clock_input_parameter_v1_8;
      namespace o = fw::compute_gpu_clock_output_parameter_v1_8;
      ps.set(in::gpuclock_10khz, request.clock_10khz);
      ps.set(in::gpu_clock_type, request.gpu_clock_flag);
      if (const AtomError e = execute(interpreter, command::kComputeMemoryEnginePLL, ps, run); e != AtomError::None) [[unlikely]] return e;
      r.actual_clock_10khz = ps.get(o::gpuclock_10khz);
      r.dfs_did = static_cast<uint8_t>(ps.get(o::dfs_did));
      r.pll_fb_mult = ps.get(o::pll_fb_mult);
      r.pll_ss_fbsmult = ps.get(o::pll_ss_fbsmult);
      r.pll_ss_slew_frac = static_cast<uint16_t>(ps.get(o::pll_ss_slew_frac));
      r.pll_ss_enable = static_cast<uint8_t>(ps.get(o::pll_ss_enable));
      break;
    }
    default:
      return AtomError::BadRevision;
  }
  *result = r;
  return AtomError::None;
}

AtomError compute_memory_clock_param(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t mclk_10khz, bool strobe_mode,
                                     AtomMemoryClockParam* result, AtomRun* run) {
  *result = AtomMemoryClockParam();
  AtomTable table;
  if (const AtomError e = command_or_error(image, command::kComputeMemoryClockParam, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 2 || table.crev != 1) [[unlikely]] return AtomError::BadRevision;
  if (mclk_10khz > kClockMask) [[unlikely]] return AtomError::BadArgument;
  namespace p = legacy::COMPUTE_MEMORY_CLOCK_PARAM_PARAMETERS_V2_1;
  Params ps;
  ps.set(p::ulClock, mclk_10khz);
  if (strobe_mode) ps.set(p::ucInputFlag, MPLL_INPUT_FLAG_STROBE_MODE_EN);
  if (const AtomError e = execute(interpreter, command::kComputeMemoryClockParam, ps, run); e != AtomError::None) [[unlikely]] return e;
  const uint32_t fb = ps.get(p::ulFbDiv);
  AtomMemoryClockParam m;
  m.fb_div_frac = static_cast<uint16_t>(fb & 0xFFFF);
  m.fb_div = static_cast<uint16_t>(fb >> 16);
  m.dll_speed = static_cast<uint8_t>(ps.get(p::ucDllSpeed));
  m.post_div = static_cast<uint8_t>(ps.get(p::ucPostDiv));
  m.control_flags = static_cast<uint8_t>(ps.get(p::ucPllCntlFlag));
  m.bw_control = static_cast<uint8_t>(ps.get(p::ucBWCntl));
  *result = m;
  return AtomError::None;
}

namespace {
AtomError dynamic_memory(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t first, uint32_t second, uint8_t dpm_level, bool mc_dpm,
                         AtomRun* run) {
  AtomTable table;
  if (const AtomError e = command_or_error(image, command::kDynamicMemorySettings, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 1 && table.frev != 2) [[unlikely]] return AtomError::BadRevision;
  namespace e = legacy::DYNAMICE_ENGINE_SETTINGS_PARAMETER;
  namespace d = legacy::DYNAMICE_MC_DPM_SETTINGS_PARAMETER;
  static_assert(e::ulClock.offset == d::ulClock.offset && fw::dynamic_sclk_settings_parameters_v2_1::mclk_10khz.offset == e::ulMemoryClock.offset);
  Params ps;
  ps.set(e::ulClock, first);
  if (mc_dpm) {
    ps.set(d::ucMclkDPMState, dpm_level);
  } else {
    ps.set(e::ulMemoryClock, second);
  }
  return execute(interpreter, command::kDynamicMemorySettings, ps, run);
}
}  // namespace

AtomError dynamic_memory_settings_engine(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t sclk_10khz, uint32_t mclk_10khz,
                                         AtomRun* run) {
  if (sclk_10khz > kClockMask) [[unlikely]] return AtomError::BadArgument;
  return dynamic_memory(interpreter, image, sclk_10khz | (COMPUTE_ENGINE_PLL_PARAM << 24), mclk_10khz, 0, false, run);
}

AtomError dynamic_memory_settings_memory(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t mclk_10khz, AtomRun* run) {
  if (mclk_10khz > kClockMask) [[unlikely]] return AtomError::BadArgument;
  return dynamic_memory(interpreter, image, mclk_10khz | (COMPUTE_MEMORY_PLL_PARAM << 24), 0, 0, false, run);
}

AtomError dynamic_memory_settings_mc_dpm(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t mclk_10khz, uint8_t dpm_level,
                                         AtomRun* run) {
  if (mclk_10khz > kClockMask) [[unlikely]] return AtomError::BadArgument;
  return dynamic_memory(interpreter, image, mclk_10khz | (ADJUST_MC_SETTING_PARAM << 24), 0, dpm_level, true, run);
}

namespace {
AtomError set_clock(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t index, uint32_t clock_10khz, uint8_t flags, AtomRun* run) {
  AtomTable table;
  if (const AtomError e = command_or_error(image, index, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 1 && table.frev != 2) [[unlikely]] return AtomError::BadRevision;
  if (clock_10khz > kClockMask) [[unlikely]] return AtomError::BadArgument;
  namespace s = fw::set_engine_clock_parameters_v2_1;
  static_assert(s::sclkfreqin10khz.offset == fw::set_memory_clock_parameters_v2_1::mclkfreqin10khz.offset &&
                s::sclkflag.shift == fw::set_memory_clock_parameters_v2_1::mclkflag.shift && s::sclkflag.shift == 24);
  Params ps;
  ps.set(s::sclkfreqin10khz, clock_10khz);
  ps.set(s::sclkflag, flags);
  return execute(interpreter, index, ps, run);
}
}  // namespace

AtomError set_engine_clock(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t sclk_10khz, uint8_t flags, AtomRun* run) {
  return set_clock(interpreter, image, command::kSetEngineClock, sclk_10khz, flags, run);
}

AtomError set_memory_clock(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t mclk_10khz, uint8_t flags, AtomRun* run) {
  return set_clock(interpreter, image, command::kSetMemoryClock, mclk_10khz, flags, run);
}

AtomError smu_clock_info(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t syspll_id, uint8_t clock_id, AtomSmuClockQuery query,
                         uint8_t dfs_did, AtomSmuClockResult* result, AtomRun* run) {
  *result = AtomSmuClockResult();
  AtomTable table;
  if (const AtomError e = command_or_error(image, command::kgetsmuclockinfo, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 3 || table.crev != 1) [[unlikely]] return AtomError::BadRevision;
  if (static_cast<uint8_t>(query) > 2) [[unlikely]] return AtomError::BadArgument;
  namespace in = fw::atom_get_smu_clock_info_parameters_v3_1;
  namespace out = fw::atom_get_smu_clock_info_output_parameters_v3_1;
  Params ps;
  ps.set(in::syspll_id, syspll_id);
  ps.set(in::clk_id, clock_id);
  ps.set(in::command, static_cast<uint8_t>(query));
  ps.set(in::dfsdid, dfs_did);
  if (const AtomError e = execute(interpreter, command::kgetsmuclockinfo, ps, run); e != AtomError::None) [[unlikely]] return e;
  result->value = ps.get(out::atom_smu_outputclkfreq);
  result->in_hz = query == AtomSmuClockQuery::ClockFrequency;
  return AtomError::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

namespace {
namespace sv2 = legacy::SET_VOLTAGE_PARAMETERS_V2;
namespace sv3 = legacy::SET_VOLTAGE_PARAMETERS_V1_3;
namespace sv4 = fw::set_voltage_parameters_v1_4;
static_assert(sv2::usVoltageLevel.offset == sv3::usVoltageLevel.offset && sv3::usVoltageLevel.offset == sv4::vlevel_mv.offset &&
              sv2::ucVoltageMode.offset == sv4::command.offset && sv2::ucVoltageType.offset == sv4::voltagetype.offset);

AtomError set_voltage_table(const AmdAtomImage& image, AtomTable* table) {
  if (const AtomError e = command_or_error(image, command::kSetVoltage, table); e != AtomError::None) [[unlikely]] return e;
  return table->frev == 1 && table->crev >= 1 && table->crev <= 4 ? AtomError::None : AtomError::BadRevision;
}

// A SetVoltage query: type, mode, level in, usVoltageLevel out.
AtomError voltage_query(AmdAtomInterpreter& interpreter, uint8_t type, uint8_t mode, uint16_t level, uint16_t* out, AtomRun* run) {
  Params ps;
  ps.set(sv3::ucVoltageType, type);
  ps.set(sv3::ucVoltageMode, mode);
  ps.set(sv3::usVoltageLevel, level);
  if (const AtomError e = execute(interpreter, command::kSetVoltage, ps, run); e != AtomError::None) [[unlikely]] return e;
  *out = static_cast<uint16_t>(ps.get(sv3::usVoltageLevel));
  return AtomError::None;
}
}  // namespace

AtomError set_voltage(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t type, uint8_t mode, uint16_t level, AtomRun* run) {
  AtomTable table;
  if (const AtomError e = set_voltage_table(image, &table); e != AtomError::None) [[unlikely]] return e;
  Params ps;
  if (table.crev == 1) {
    namespace v1 = legacy::SET_VOLTAGE_PARAMETERS;
    if (level > 0xFF) [[unlikely]] return AtomError::BadArgument;
    ps.set(v1::ucVoltageType, type);
    ps.set(v1::ucVoltageMode, mode);
    ps.set(v1::ucVoltageIndex, level);
  } else {
    ps.set(sv2::ucVoltageType, type);
    ps.set(sv2::ucVoltageMode, mode);
    ps.set(sv2::usVoltageLevel, level);
  }
  return execute(interpreter, command::kSetVoltage, ps, run);
}

AtomError max_vddc(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint16_t* mv, AtomRun* run) {
  *mv = 0;
  AtomTable table;
  if (const AtomError e = set_voltage_table(image, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.crev != 2) [[unlikely]] return AtomError::BadRevision;
  return voltage_query(interpreter, VOLTAGE_TYPE_VDDC, SET_VOLTAGE_GET_MAX_VOLTAGE, 0, mv, run);
}

AtomError voltage_of_id(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint8_t type, uint16_t id, uint16_t* mv, AtomRun* run) {
  *mv = 0;
  AtomTable table;
  if (const AtomError e = set_voltage_table(image, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.crev != 3) [[unlikely]] return AtomError::BadRevision;
  return voltage_query(interpreter, type, ATOM_GET_VOLTAGE_LEVEL, id, mv, run);
}

AtomError leakage_id(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint16_t* id, AtomRun* run) {
  *id = 0;
  AtomTable table;
  if (const AtomError e = set_voltage_table(image, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.crev != 3 && table.crev != 4) [[unlikely]] return AtomError::BadRevision;
  return voltage_query(interpreter, 0, ATOM_GET_LEAKAGE_ID, 0, id, run);
}

AtomError evv_voltage(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint16_t virtual_id, uint32_t sclk_10khz,
                      AtomEvvVoltageResult* result, AtomRun* run) {
  *result = AtomEvvVoltageResult();
  AtomTable table;
  if (const AtomError e = command_or_error(image, command::kGetVoltageInfo, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 1 || table.crev != 2) [[unlikely]] return AtomError::BadRevision;
  namespace in = legacy::GET_VOLTAGE_INFO_INPUT_PARAMETER_V1_2;
  namespace out = legacy::GET_EVV_VOLTAGE_INFO_OUTPUT_PARAMETER_V1_2;
  Params ps;
  ps.set(in::ucVoltageType, VOLTAGE_TYPE_VDDC);
  ps.set(in::ucVoltageMode, ATOM_GET_VOLTAGE_EVV_VOLTAGE);
  ps.set(in::usVoltageLevel, virtual_id);
  ps.set(in::ulSCLKFreq, sclk_10khz);
  if (const AtomError e = execute(interpreter, command::kGetVoltageInfo, ps, run); e != AtomError::None) [[unlikely]] return e;
  result->mv = static_cast<uint16_t>(ps.get(out::usVoltageLevel));
  result->vid = static_cast<uint16_t>(ps.get(out::usVoltageId));
  result->tdp_current = static_cast<uint16_t>(ps.get(out::usTDP_Current));
  result->tdp_power = static_cast<uint16_t>(ps.get(out::usTDP_Power));
  return AtomError::None;
}

AtomError read_efuse(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t first_bit, uint32_t last_bit, uint32_t* value, AtomRun* run) {
  *value = 0;
  if (last_bit < first_bit || last_bit - first_bit >= 32) [[unlikely]] return AtomError::BadArgument;
  const uint32_t length = last_bit - first_bit + 1;
  AtomTable table;
  if (const AtomError e = command_or_error(image, command::kReadEfuseValue, &table); e != AtomError::None) [[unlikely]] return e;
  Params ps;
  if (table.frev == 3 && table.crev == 1) {
    namespace in = fw::read_efuse_input_parameters_v3_1;
    if (first_bit > 0xFFFF) [[unlikely]] return AtomError::BadArgument;
    ps.set(in::efuse_start_index, first_bit);
    ps.set(in::bitslen, length);
  } else if (table.frev == 1) {
    namespace in = legacy::EFUSE_INPUT_PARAMETER;
    const uint32_t index = (first_bit / 32) * 4;
    if (index > 0xFFFF) [[unlikely]] return AtomError::BadArgument;
    ps.set(in::usEfuseIndex, index);
    ps.set(in::ucBitShift, first_bit % 32);
    ps.set(in::ucBitLength, length);
  } else [[unlikely]] {
    return AtomError::BadRevision;
  }
  if (const AtomError e = execute(interpreter, command::kReadEfuseValue, ps, run); e != AtomError::None) [[unlikely]] return e;
  static_assert(legacy::READ_EFUSE_VALUE_PARAMETER::ulEfuseValue.offset == fw::read_efuse_value_parameters_v3_1::efusevalue.offset);
  const uint32_t mask = length >= 32 ? 0xFFFFFFFFu : (1u << length) - 1u;
  *value = ps.get(legacy::READ_EFUSE_VALUE_PARAMETER::ulEfuseValue) & mask;
  return AtomError::None;
}

}  // namespace hardware::amd_atom
