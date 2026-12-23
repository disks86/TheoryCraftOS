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

// Host test of the power command tables of docs/Hardware/AMD/AtomBios.md 15.2, 15.3 (EnableSpreadSpectrumOnPPLL and the AVIVO register),
// 15.5 and 15.8, run through the interpreter. Each command table of the fake image copies its first PS dwords to registers 0x100.. (so the
// test sees the parameter space the call built, as the GPU would) and then writes the outputs a real table returns into the PS. The test
// checks the inputs by register, the outputs by result field, the revision gates, and that a failing table is reported with no result.
#include <stdio.h>
#include <memory>
#include <utility>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomParams.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Out = AtomParams<48>;
constexpr uint32_t kEcho = 0x100;   // PS dword i lands in register kEcho + i

// Copies PS[0..echo) to REG[0x100 + i], then sets each non-zero dword of `out` in the PS.
std::vector<uint8_t> table_code(const Out& out, uint32_t echo = 4) {
  std::vector<uint8_t> code;
  for (uint32_t i = 0; i < echo; ++i) {
    const uint32_t reg = kEcho + i;
    code.insert(code.end(), {kMove + kDReg, attr(kSPs), lo(reg), hi(reg), static_cast<uint8_t>(i)});
  }
  for (uint32_t i = 0; i < Out::kWords; ++i) {
    const uint32_t v = out.word(i);
    if (v == 0) continue;
    code.insert(code.end(), {kMove + kDPs, attr(kSImm), static_cast<uint8_t>(i), lo(v), hi(v), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)});
  }
  code.push_back(kEot);
  return code;
}
const std::vector<uint8_t> kFailing = {0xFF};   // an invalid opcode

struct Rig {
  ImageBuilder builder;
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  FakeAtomHost host;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{1u << 20};
  std::unique_ptr<AmdAtomInterpreter> interp;

  explicit Rig(bool atomfirmware = false) {
    if (atomfirmware) builder.bytes()[ImageBuilder::kRomHeader + 2] = 2;
  }
  void command(uint8_t index, const std::vector<uint8_t>& code, uint8_t frev, uint8_t crev) { (void)builder.command(index, code, 0, 48, frev, crev); }
  bool open() {
    bytes = builder.build();
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != AtomError::None) return false;
    interp = std::make_unique<AmdAtomInterpreter>(image, host, time, arena);
    return interp->initialize(AmdAtomInterpreter::Config()) == AtomError::None;
  }
  uint32_t in(uint32_t dword) { return host.regs.count(kEcho + dword) ? host.regs[kEcho + dword] : 0xDEADBEEF; }
};

// ---------------------------------------------------------------------------------------------------------------------------------------
// 15.2

void test_compute_pll_v3_v5() {
  for (uint8_t crev : {2, 3, 5}) {
    namespace v3 = legacy::COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V3;
    Out out;
    out.set(v3::ulFbDiv, (0x64u << 16) | 5);
    out.set(v3::ucRefDiv, 2);
    out.set(v3::ucPostDiv, 4);
    out.set(v3::ucCntlFlag, 0x3);
    Rig rig;
    rig.command(command::kComputeMemoryEnginePLL, table_code(out), 1, crev);
    CHECK(rig.open());
    AtomPllRequest req;
    req.clock = AtomPllClock::Memory;
    req.clock_10khz = 80000;
    req.strobe_mode = true;
    AtomPllResult r;
    AtomRun run;
    CHECK(compute_pll(*rig.interp, rig.image, req, &r, &run) == AtomError::None && run.ok());
    CHECK(rig.in(0) == ((1u << 24) | 80000));
    CHECK(((rig.in(1) >> (8 * (legacy::COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V5::ucInputFlag.offset - 4))) & 0xFF) == 1);   // strobe
    CHECK(r.crev == crev && r.fb_div == 0x64 && r.fb_div_frac == 5 && r.ref_div == 2 && r.post_div == 4 && r.post_div_enabled() && r.mpll_vco_mode() &&
          r.dithering());
    // Engine: the type byte 2, no strobe flag.
    req.clock = AtomPllClock::Engine;
    CHECK(compute_pll(*rig.interp, rig.image, req, &r) == AtomError::None && rig.in(0) == ((2u << 24) | 80000) && rig.in(1) == 0);
    req.clock_10khz = 0x1000000;
    CHECK(compute_pll(*rig.interp, rig.image, req, &r) == AtomError::BadArgument && r.fb_div == 0);
  }
}

void test_compute_pll_v4_v6_v7_v8() {
  {
    namespace v4 = legacy::COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V4;
    Out out;
    out.set(v4::ulClock, 29900);
    out.set(v4::ucPostDiv, 3);
    Rig rig;
    rig.command(command::kComputeMemoryEnginePLL, table_code(out), 1, 4);
    CHECK(rig.open());
    AtomPllRequest req;
    req.clock_10khz = 30000;
    AtomPllResult r;
    CHECK(compute_pll(*rig.interp, rig.image, req, &r) == AtomError::None && rig.in(0) == 30000);
    CHECK(r.actual_clock_10khz == 29900 && r.clock_post_div == 3 && r.post_div == 3);
  }
  {
    namespace o = legacy::COMPUTE_GPU_CLOCK_OUTPUT_PARAMETERS_V1_6;
    Out out;
    out.set(legacy::COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V4::ulClock, 59900);
    out.set(legacy::COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V4::ucPostDiv, 2);
    out.set(o::ulFbDiv, (77u << 16) | 9);
    out.set(o::ucPllRefDiv, 1);
    out.set(o::ucPllPostDiv, 6);
    out.set(o::ucPllCntlFlag, 0x4);
    Rig rig;
    rig.command(command::kComputeMemoryEnginePLL, table_code(out), 1, 6);
    CHECK(rig.open());
    AtomPllRequest req;
    req.clock_10khz = 60000;
    req.gpu_clock_flag = 1;
    AtomPllResult r;
    CHECK(compute_pll(*rig.interp, rig.image, req, &r) == AtomError::None && rig.in(0) == (60000u | (1u << 24)));
    CHECK(r.actual_clock_10khz == 59900 && r.clock_post_div == 2 && r.fb_div == 77 && r.fb_div_frac == 9 && r.ref_div == 1 && r.post_div == 6 &&
          !r.dithering());
  }
  {
    namespace o = legacy::COMPUTE_GPU_CLOCK_OUTPUT_PARAMETERS_V1_7;
    Out out;
    out.set(o::usSclk_fcw_frac, 0x1234);
    out.set(o::usSclk_fcw_int, 0x56);
    out.set(o::ucSclkPostDiv, 3);
    out.set(o::ucSclkVcoMode, 1);
    out.set(o::ucSclkPllRange, 2);
    out.set(o::ucSscEnable, 1);
    out.set(o::usSsc_fcw1_frac, 0x11);
    out.set(o::usSsc_fcw1_int, 0x22);
    out.set(o::usPcc_fcw_int, 0x33);
    out.set(o::usSsc_fcw_slew_frac, 0x44);
    out.set(o::usPcc_fcw_slew_frac, 0x55);
    Rig rig;
    rig.command(command::kComputeMemoryEnginePLL, table_code(out), 1, 7);
    CHECK(rig.open());
    AtomPllRequest req;
    req.clock_10khz = 100000;
    AtomPllResult r;
    CHECK(compute_pll(*rig.interp, rig.image, req, &r) == AtomError::None && rig.in(0) == 100000);
    CHECK(r.fcw_frac == 0x1234 && r.fcw_int == 0x56 && r.post_div == 3 && r.vco_mode == 1 && r.pll_range == 2 && r.ssc_enable == 1 &&
          r.ssc_fcw1_frac == 0x11 && r.ssc_fcw1_int == 0x22 && r.pcc_fcw_int == 0x33 && r.ssc_fcw_slew_frac == 0x44 && r.pcc_fcw_slew_frac == 0x55);
  }
  {
    namespace o = fw::compute_gpu_clock_output_parameter_v1_8;
    Out out;
    out.set(o::gpuclock_10khz, 140000);
    out.set(o::dfs_did, 7);
    out.set(o::pll_fb_mult, 0xABCDE);
    out.set(o::pll_ss_fbsmult, 0x123);
    out.set(o::pll_ss_slew_frac, 0x77);
    out.set(o::pll_ss_enable, 1);
    Rig rig(true);
    rig.command(command::kComputeMemoryEnginePLL, table_code(out), 1, 8);
    CHECK(rig.open());
    AtomPllRequest req;
    req.clock_10khz = 140000;
    req.gpu_clock_flag = 2;   // UCLK
    AtomPllResult r;
    CHECK(compute_pll(*rig.interp, rig.image, req, &r) == AtomError::None && rig.in(0) == (140000u | (2u << 24)));
    CHECK(r.actual_clock_10khz == 140000 && r.dfs_did == 7 && r.pll_fb_mult == 0xABCDE && r.pll_ss_fbsmult == 0x123 && r.pll_ss_slew_frac == 0x77 &&
          r.pll_ss_enable == 1);
  }
  // Revisions and failures.
  for (std::pair<uint8_t, uint8_t> rev : {std::pair<uint8_t, uint8_t>{1, 1}, {1, 9}, {2, 3}}) {
    Rig rig;
    rig.command(command::kComputeMemoryEnginePLL, table_code(Out()), rev.first, rev.second);
    CHECK(rig.open());
    AtomPllResult r;
    CHECK(compute_pll(*rig.interp, rig.image, AtomPllRequest(), &r) == AtomError::BadRevision);
    CHECK(rig.host.log.empty());   // nothing ran
  }
  {
    Rig rig;
    rig.command(command::kComputeMemoryEnginePLL, kFailing, 1, 3);
    CHECK(rig.open());
    AtomPllResult r;
    r.fb_div = 99;
    AtomRun run;
    CHECK(compute_pll(*rig.interp, rig.image, AtomPllRequest(), &r, &run) == AtomError::InvalidOpcode && run.error == AtomError::InvalidOpcode &&
          r.fb_div == 0);
  }
  {
    Rig rig;
    CHECK(rig.open());
    AtomPllResult r;
    CHECK(compute_pll(*rig.interp, rig.image, AtomPllRequest(), &r) == AtomError::TableMissing);
    AmdAtomImage closed;
    CHECK(compute_pll(*rig.interp, closed, AtomPllRequest(), &r) == AtomError::NotOpen);
  }
}

void test_memory_clock_param() {
  namespace p = legacy::COMPUTE_MEMORY_CLOCK_PARAM_PARAMETERS_V2_1;
  Out out;
  out.set(p::ulFbDiv, (40u << 16) | 3);
  out.set(p::ucDllSpeed, 9);
  out.set(p::ucPostDiv, 2);
  out.set(p::ucPllCntlFlag, 0x1D);
  out.set(p::ucBWCntl, 5);
  Rig rig;
  rig.command(command::kComputeMemoryClockParam, table_code(out), 2, 1);
  CHECK(rig.open());
  AtomMemoryClockParam m;
  CHECK(compute_memory_clock_param(*rig.interp, rig.image, 125000, true, &m) == AtomError::None);
  CHECK(rig.in(0) == 125000 && ((rig.in(p::ucInputFlag.offset / 4) >> (8 * (p::ucInputFlag.offset % 4))) & 0xFF) == 1);
  CHECK(m.fb_div == 40 && m.fb_div_frac == 3 && m.dll_speed == 9 && m.post_div == 2 && m.bw_control == 5);
  CHECK(m.vco_mode() == 1 && m.yclk_bypass_dq_pll() && m.qdr() && m.half_rate());
  CHECK(compute_memory_clock_param(*rig.interp, rig.image, 0x1000000, false, &m) == AtomError::BadArgument);
  Rig other;
  other.command(command::kComputeMemoryClockParam, table_code(out), 1, 1);
  CHECK(other.open());
  CHECK(compute_memory_clock_param(*other.interp, other.image, 125000, false, &m) == AtomError::BadRevision);
}

void test_dynamic_memory_and_set_clocks() {
  Rig rig;
  rig.command(command::kDynamicMemorySettings, table_code(Out()), 1, 3);
  rig.command(command::kSetEngineClock, table_code(Out()), 1, 1);
  rig.command(command::kSetMemoryClock, table_code(Out()), 1, 1);
  CHECK(rig.open());
  CHECK(dynamic_memory_settings_engine(*rig.interp, rig.image, 60000, 80000) == AtomError::None);
  CHECK(rig.in(0) == ((2u << 24) | 60000) && rig.in(1) == 80000);
  CHECK(dynamic_memory_settings_memory(*rig.interp, rig.image, 80000) == AtomError::None);
  CHECK(rig.in(0) == ((1u << 24) | 80000) && rig.in(1) == 0);
  CHECK(dynamic_memory_settings_mc_dpm(*rig.interp, rig.image, 80000, 2) == AtomError::None);
  CHECK(rig.in(0) == ((3u << 24) | 80000) && (rig.in(1) & 0xFF) == 2);
  CHECK(dynamic_memory_settings_engine(*rig.interp, rig.image, 0x1000000, 1) == AtomError::BadArgument);
  CHECK(set_engine_clock(*rig.interp, rig.image, 70000, 0x10) == AtomError::None && rig.in(0) == ((0x10u << 24) | 70000));
  CHECK(set_memory_clock(*rig.interp, rig.image, 90000, 0) == AtomError::None && rig.in(0) == 90000);
  CHECK(set_memory_clock(*rig.interp, rig.image, 0x1000000, 0) == AtomError::BadArgument);
  Rig bad;
  bad.command(command::kSetEngineClock, kFailing, 1, 1);
  bad.command(command::kDynamicMemorySettings, table_code(Out()), 3, 1);
  CHECK(bad.open());
  CHECK(set_engine_clock(*bad.interp, bad.image, 1, 0) == AtomError::InvalidOpcode);
  CHECK(set_memory_clock(*bad.interp, bad.image, 1, 0) == AtomError::TableMissing);
  CHECK(dynamic_memory_settings_memory(*bad.interp, bad.image, 1) == AtomError::BadRevision);
}

void test_smu_clock_info() {
  Out out;
  out.set(fw::atom_get_smu_clock_info_output_parameters_v3_1::atom_smu_outputclkfreq, 600000000);
  Rig rig(true);
  rig.command(command::kgetsmuclockinfo, table_code(out), 3, 1);
  CHECK(rig.open());
  AtomSmuClockResult r;
  CHECK(smu_clock_info(*rig.interp, rig.image, 1, 4, AtomSmuClockQuery::ClockFrequency, 6, &r) == AtomError::None);
  namespace in = fw::atom_get_smu_clock_info_parameters_v3_1;
  Out expected;
  expected.set(in::syspll_id, 1);
  expected.set(in::clk_id, 4);
  expected.set(in::command, 0);
  expected.set(in::dfsdid, 6);
  CHECK(rig.in(0) == expected.word(0));
  CHECK(r.value == 600000000 && r.in_hz && r.to_10khz() == 60000);
  CHECK(smu_clock_info(*rig.interp, rig.image, 1, 4, AtomSmuClockQuery::PllVcoFrequency, 0, &r) == AtomError::None && !r.in_hz &&
        r.to_10khz() == 600000000);
  CHECK(smu_clock_info(*rig.interp, rig.image, 1, 4, static_cast<AtomSmuClockQuery>(3), 0, &r) == AtomError::BadArgument);
  Rig old;
  old.command(command::kgetsmuclockinfo, table_code(out), 1, 1);
  CHECK(old.open());
  CHECK(smu_clock_info(*old.interp, old.image, 1, 4, AtomSmuClockQuery::ClockFrequency, 0, &r) == AtomError::BadRevision && r.value == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 15.5, 15.8

void test_set_voltage() {
  {
    Rig rig;
    rig.command(command::kSetVoltage, table_code(Out()), 1, 1);
    CHECK(rig.open());
    CHECK(set_voltage(*rig.interp, rig.image, 1, 1, 7) == AtomError::None);
    Out e;
    e.set(legacy::SET_VOLTAGE_PARAMETERS::ucVoltageType, 1);
    e.set(legacy::SET_VOLTAGE_PARAMETERS::ucVoltageMode, 1);
    e.set(legacy::SET_VOLTAGE_PARAMETERS::ucVoltageIndex, 7);
    CHECK(rig.in(0) == e.word(0));
    CHECK(set_voltage(*rig.interp, rig.image, 1, 1, 0x100) == AtomError::BadArgument);
    uint16_t v = 1;
    CHECK(max_vddc(*rig.interp, rig.image, &v) == AtomError::BadRevision && v == 0);   // crev 1 has no query
    CHECK(leakage_id(*rig.interp, rig.image, &v) == AtomError::BadRevision);
  }
  {
    Out out;
    out.set(legacy::SET_VOLTAGE_PARAMETERS_V2::usVoltageLevel, 1250);
    Rig rig;
    rig.command(command::kSetVoltage, table_code(out), 1, 2);
    CHECK(rig.open());
    uint16_t mv = 0;
    CHECK(max_vddc(*rig.interp, rig.image, &mv) == AtomError::None && mv == 1250);
    Out e;
    e.set(legacy::SET_VOLTAGE_PARAMETERS_V2::ucVoltageType, 1);
    e.set(legacy::SET_VOLTAGE_PARAMETERS_V2::ucVoltageMode, 6);
    CHECK(rig.in(0) == e.word(0));
    CHECK(set_voltage(*rig.interp, rig.image, 4, 0, 1100) == AtomError::None);
    Out s;
    s.set(legacy::SET_VOLTAGE_PARAMETERS_V2::ucVoltageType, 4);
    s.set(legacy::SET_VOLTAGE_PARAMETERS_V2::usVoltageLevel, 1100);
    CHECK(rig.in(0) == s.word(0));
    CHECK(voltage_of_id(*rig.interp, rig.image, 1, 0xFF01, &mv) == AtomError::BadRevision && mv == 0);
  }
  {
    Out out;
    out.set(legacy::SET_VOLTAGE_PARAMETERS_V1_3::usVoltageLevel, 1130);
    Rig rig;
    rig.command(command::kSetVoltage, table_code(out), 1, 3);
    CHECK(rig.open());
    uint16_t mv = 0;
    CHECK(voltage_of_id(*rig.interp, rig.image, 1, 0xFF03, &mv) == AtomError::None && mv == 1130);
    Out e;
    e.set(legacy::SET_VOLTAGE_PARAMETERS_V1_3::ucVoltageType, 1);
    e.set(legacy::SET_VOLTAGE_PARAMETERS_V1_3::ucVoltageMode, 6);
    e.set(legacy::SET_VOLTAGE_PARAMETERS_V1_3::usVoltageLevel, 0xFF03);
    CHECK(rig.in(0) == e.word(0));
    uint16_t id = 0;
    CHECK(leakage_id(*rig.interp, rig.image, &id) == AtomError::None && id == 1130);
    Out l;
    l.set(legacy::SET_VOLTAGE_PARAMETERS_V1_3::ucVoltageMode, 8);
    CHECK(rig.in(0) == l.word(0));
    CHECK(max_vddc(*rig.interp, rig.image, &mv) == AtomError::BadRevision);
  }
  {
    Rig rig(true);
    rig.command(command::kSetVoltage, kFailing, 1, 4);
    CHECK(rig.open());
    uint16_t id = 5;
    CHECK(leakage_id(*rig.interp, rig.image, &id) == AtomError::InvalidOpcode && id == 0);
    Rig five;
    five.command(command::kSetVoltage, table_code(Out()), 1, 5);
    CHECK(five.open());
    CHECK(set_voltage(*five.interp, five.image, 1, 0, 900) == AtomError::BadRevision);
  }
}

void test_evv_voltage() {
  namespace out_l = legacy::GET_EVV_VOLTAGE_INFO_OUTPUT_PARAMETER_V1_2;
  Out out;
  out.set(out_l::usVoltageLevel, 1062);
  out.set(out_l::usVoltageId, 0x55);
  out.set(out_l::usTDP_Current, 4000);
  out.set(out_l::usTDP_Power, 1500);
  Rig rig;
  rig.command(command::kGetVoltageInfo, table_code(out), 1, 2);
  CHECK(rig.open());
  AtomEvvVoltageResult r;
  CHECK(evv_voltage(*rig.interp, rig.image, 0xFF02, 95000, &r) == AtomError::None);
  namespace in = legacy::GET_VOLTAGE_INFO_INPUT_PARAMETER_V1_2;
  Out e;
  e.set(in::ucVoltageType, 1);
  e.set(in::ucVoltageMode, 9);
  e.set(in::usVoltageLevel, 0xFF02);
  e.set(in::ulSCLKFreq, 95000);
  CHECK(rig.in(0) == e.word(0) && rig.in(1) == e.word(1));
  CHECK(r.mv == 1062 && r.vid == 0x55 && r.tdp_current == 4000 && r.tdp_power == 1500);
  Rig old;
  old.command(command::kGetVoltageInfo, table_code(out), 1, 1);
  CHECK(old.open());
  CHECK(evv_voltage(*old.interp, old.image, 0xFF02, 95000, &r) == AtomError::BadRevision && r.mv == 0);
}

void test_read_efuse() {
  {
    Out out;
    out.set(legacy::READ_EFUSE_VALUE_PARAMETER::ulEfuseValue, 0xFFFFFFFF);
    Rig rig;
    rig.command(command::kReadEfuseValue, table_code(out), 1, 1);
    CHECK(rig.open());
    uint32_t v = 0;
    CHECK(read_efuse(*rig.interp, rig.image, 70, 75, &v) == AtomError::None && v == 0x3F);   // masked to six bits
    Out e;
    e.set(legacy::EFUSE_INPUT_PARAMETER::usEfuseIndex, 8);
    e.set(legacy::EFUSE_INPUT_PARAMETER::ucBitShift, 6);
    e.set(legacy::EFUSE_INPUT_PARAMETER::ucBitLength, 6);
    CHECK(rig.in(0) == e.word(0));
    CHECK(read_efuse(*rig.interp, rig.image, 0, 31, &v) == AtomError::None && v == 0xFFFFFFFF);
    CHECK(read_efuse(*rig.interp, rig.image, 5, 4, &v) == AtomError::BadArgument && v == 0);
    CHECK(read_efuse(*rig.interp, rig.image, 0, 32, &v) == AtomError::BadArgument);
  }
  {
    Out out;
    out.set(fw::read_efuse_value_parameters_v3_1::efusevalue, 0x1234);
    Rig rig(true);
    rig.command(command::kReadEfuseValue, table_code(out), 3, 1);
    CHECK(rig.open());
    uint32_t v = 0;
    CHECK(read_efuse(*rig.interp, rig.image, 300, 315, &v) == AtomError::None && v == 0x1234);
    Out e;
    e.set(fw::read_efuse_input_parameters_v3_1::efuse_start_index, 300);
    e.set(fw::read_efuse_input_parameters_v3_1::bitslen, 16);
    CHECK(rig.in(0) == e.word(0));
  }
  {
    Rig rig;
    rig.command(command::kReadEfuseValue, kFailing, 1, 1);
    CHECK(rig.open());
    uint32_t v = 7;
    CHECK(read_efuse(*rig.interp, rig.image, 0, 3, &v) == AtomError::InvalidOpcode && v == 0);
    Rig two;
    two.command(command::kReadEfuseValue, table_code(Out()), 2, 1);
    CHECK(two.open());
    CHECK(read_efuse(*two.interp, two.image, 0, 3, &v) == AtomError::BadRevision);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 15.3 step 5 through the interpreter and the AVIVO register.

void test_program_ss() {
  AtomSpreadSpectrum ss;
  ss.percentage = 50;
  ss.rate = 3000;
  ss.step = 2;
  ss.delay = 3;
  ss.range = 4;
  AtomSsPll pll;
  pll.pll = 1;
  pll.fb_div = 100;
  pll.ref_div = 2;
  pll.reference_clock = 2700;
  {
    Rig rig;
    rig.command(command::kEnableSpreadSpectrumOnPPLL, table_code(Out()), 1, 1);
    CHECK(rig.open());
    AtomSsAction action = AtomSsAction::Nothing;
    AtomRun run;
    CHECK(program_ss(*rig.interp, rig.host, AtomSsGeneration::Avivo, true, ss, pll, false, &action, &run) == AtomError::None);
    uint32_t ps[2];
    CHECK(build_ss_parameters(AtomSsGeneration::Avivo, true, ss, pll, ps) == AtomError::None);
    CHECK(action == AtomSsAction::CallTable && run.ok() && rig.in(0) == ps[0] && rig.in(1) == ps[1]);
    // Disabling on AVIVO: bit 0 of the PLL's register cleared, the other bits kept, no table run.
    rig.host.regs.clear();
    rig.host.regs[kAvivoP2PllIntSsCntl >> 2] = 0xF0F1;
    rig.host.log.clear();
    CHECK(program_ss(*rig.interp, rig.host, AtomSsGeneration::Avivo, false, ss, pll, false, &action) == AtomError::None);
    CHECK(action == AtomSsAction::ClearAvivoRegister && rig.host.regs[kAvivoP2PllIntSsCntl >> 2] == 0xF0F0 && !rig.host.regs.count(kEcho));
    pll.pll = 0;
    rig.host.regs[kAvivoP1PllIntSsCntl >> 2] = 0x3;
    CHECK(program_ss(*rig.interp, rig.host, AtomSsGeneration::Avivo, false, ss, pll, false, &action) == AtomError::None);
    CHECK(rig.host.regs[kAvivoP1PllIntSsCntl >> 2] == 0x2);
    // A shared PLL is left alone.
    rig.host.log.clear();
    CHECK(program_ss(*rig.interp, rig.host, AtomSsGeneration::Dce4, false, ss, pll, true, &action) == AtomError::None);
    CHECK(action == AtomSsAction::Nothing && rig.host.log.empty());
    // DCE4 disable runs the table with the enable byte 0.
    CHECK(program_ss(*rig.interp, rig.host, AtomSsGeneration::Dce4, false, ss, pll, false, &action) == AtomError::None);
    CHECK(action == AtomSsAction::CallTable && ((rig.in(0) >> 24) & 0xFF) == 0);
  }
  {
    Rig rig;
    rig.command(command::kEnableSpreadSpectrumOnPPLL, kFailing, 1, 2);
    CHECK(rig.open());
    AtomSsAction action = AtomSsAction::Nothing;
    pll.pll = 1;
    CHECK(program_ss(*rig.interp, rig.host, AtomSsGeneration::Dce4, true, ss, pll, false, &action) == AtomError::InvalidOpcode);
    // Arguments the parameters cannot carry fail before anything runs.
    pll.reference_clock = 0;
    rig.host.log.clear();
    CHECK(program_ss(*rig.interp, rig.host, AtomSsGeneration::Dce4, true, ss, pll, false, &action) == AtomError::BadArgument && rig.host.log.empty());
  }
}

}  // namespace

int main() {
  test_compute_pll_v3_v5();
  test_compute_pll_v4_v6_v7_v8();
  test_memory_clock_param();
  test_dynamic_memory_and_set_clocks();
  test_smu_clock_info();
  test_set_voltage();
  test_evv_voltage();
  test_read_efuse();
  test_program_ss();
  if (g_failed) {
    printf("AmdAtomPowerCommandsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomPowerCommandsTest: all passed\n");
  return 0;
}
