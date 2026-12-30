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

// What the Cypress DPM of docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7 meets on a Cedar .. Hemlock board, for the tests that run it
// through AmdEvergreenCypressPm (AmdEvergreenCypressPmTest, AmdEvergreenDeviceTest):
//   - CypressDpmModel: on the register model, the SMC SRAM window (FakeAmdEvergreenSmc), the SMC mailbox (every message answered 1
//     unless refused; Halt sets SMC_IO stop mode, Resume clears it), the MC sequencer handshake (CG_SEQ_RESP follows CG_SEQ_REQ; S1
//     sets PMG_PWRSTATE, S0 clears it), GDDR5 in MC_SEQ_MISC0, and the clock registers as a posted board leaves them;
//   - smc_table_locations: the SMC firmware header's table locations (state table, soft registers, MC register table);
//   - cypress_bios: an ATOM image with FirmwareInfo 2.1 (references, capability, default clocks, boot VDDC), the PowerPlay table of the
//     tests below, VRAM_Info 1.4 and the GPIO voltage objects of VDDC and VDDCI;
//   - answer_cypress_atom: the command tables the DPM runs (ComputeMemoryEnginePLL crev 3, DynamicMemorySettings writing the AC timings
//     into the MC sequencer, SetVoltage crev 3 answering the 0xFF01 virtual id with 1150 mV).
#pragma once
#include <stdint.h>
#include <mutex>
#include <set>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdEvergreenFirmware.hpp"
#include "FakeAmdEvergreenPowerPlay.hpp"
#include "FakeAmdEvergreenSmc.hpp"
#include "FakeAmdRadeonAtom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRv7xxRegisters.hpp"
#include "RegisterModel.hpp"

namespace drivertest::evergreen_cypress {

constexpr uint32_t kStateTable = 0x6400, kSoftRegisters = 0x6A00, kMcTable = 0x6C00;
constexpr uint8_t kMsgHalt = 0x10, kMsgResume = 0x11, kMsgSwitch = 0x20, kMsgThermal = 0x16, kMsgNoDisplay = 0x5D, kMsgHasDisplay = 0x5E;
constexpr uint32_t kMcArbDramTiming = 0x2774, kMcArbDramTiming2 = 0x2778;
constexpr uint32_t kReference = 2700;                 // 27 MHz engine and memory references
constexpr uint32_t kDefaultSclk = 72500, kDefaultMclk = 100000;
constexpr uint16_t kBootVddc = 1100, kMaxVddc = 1150;

class CypressDpmModel {
 public:
  CypressDpmModel(RegisterModel& m, uint32_t sram_bytes) : mmio_(m), sram(m, sram_bytes) {
    namespace eg = hardware::amd_evergreen::reg::eg;
    namespace r7 = hardware::amd_evergreen::reg::r7;
    namespace defs = hardware::amd_evergreen::defs;
    m.poke(eg::kCgSpllFuncCntl, 0x01000000);
    m.poke(eg::kCgSpllFuncCntl2, 0x00000005);
    m.poke(eg::kMpllAdFuncCntl, 0x80000000);
    m.poke(eg::kMpllDqFuncCntl, 0x80000000);
    m.poke(eg::kMclkPwrmgtCntl, 0x0000FF00 | eg::kMclkPwrmgtCntl_MpllPwrmgtOff.mask());
    m.poke(eg::kSclkPwrmgtCntl, eg::kSclkPwrmgtCntl_SclkPwrmgtOff.mask());
    m.poke(r7::kMcSeqMisc0, 0x50000000);   // GDDR5
    m.poke(eg::kMcSeqMisc5, 0x2);
    m.poke(r7::kMcArbRamcfg, 2u << 3);
    m.poke(kMcArbDramTiming, 0xB007);
    m.poke(kMcArbDramTiming2, 0xB008);
    m.define(eg::kMcSeqCg).on_write([this](uint64_t v) {
      namespace egi = hardware::amd_evergreen::reg::eg;
      const uint32_t req = static_cast<uint32_t>(v) & 0xFF;
      mmio_.poke(egi::kMcSeqCg, (v & ~0xFF00ull) | (uint64_t{req} << 8));
      if (req == hardware::amd_evergreen::cy_dpm::kSeqDramconfS1) mmio_.poke_bits(egi::kMcSeqStatusM, 1u << 16);
      if (req == hardware::amd_evergreen::cy_dpm::kSeqDramconfS0) mmio_.poke_bits(egi::kMcSeqStatusM, 0, 1u << 16);
    });
    m.define(defs::kSmcMsg).on_write([this](uint64_t v) {
      namespace d = hardware::amd_evergreen::defs;
      const uint8_t msg = static_cast<uint8_t>(v);
      bool refused;
      {
        std::lock_guard<std::mutex> g(mutex_);
        messages_.push_back(msg);
        refused = refuse.count(msg) != 0;
      }
      if (msg == kMsgHalt) mmio_.poke_bits(d::kSmcIo, d::kSmcIoStopMode);
      if (msg == kMsgResume) mmio_.poke_bits(d::kSmcIo, 0, d::kSmcIoStopMode);
      mmio_.poke(d::kSmcMsg, (v & 0xFFFF00FF) | (refused ? 0xFF00u : 0x0100u));
    });
  }
  std::vector<uint8_t> messages() {
    std::lock_guard<std::mutex> g(mutex_);
    return messages_;
  }
  void clear_messages() {
    std::lock_guard<std::mutex> g(mutex_);
    messages_.clear();
  }
  size_t count(uint8_t msg) {
    std::lock_guard<std::mutex> g(mutex_);
    size_t n = 0;
    for (uint8_t m : messages_) n += m == msg;
    return n;
  }
  // The level the SMC runs (TARGET_AND_CURRENT_PROFILE_INDEX.CURRENT_PROFILE_INDEX).
  void set_level(uint32_t level) {
    namespace r7 = hardware::amd_evergreen::reg::r7;
    mmio_.poke(r7::kTargetAndCurrentProfileIndex, uint64_t{level} << 4);
  }
  bool refused(uint8_t msg) {
    std::lock_guard<std::mutex> g(mutex_);
    return refuse.count(msg) != 0;
  }
  void set_refuse(uint8_t msg, bool on) {
    std::lock_guard<std::mutex> g(mutex_);
    if (on) refuse.insert(msg);
    else refuse.erase(msg);
  }

 private:
  RegisterModel& mmio_;
  std::mutex mutex_;
  std::vector<uint8_t> messages_;
  std::set<uint8_t> refuse;

 public:
  FakeAmdEvergreenSmc sram;
};

// The three table locations in the SMC firmware header (bytes 8, 12 and 0x20 of the image).
inline void smc_table_locations(FakeAmdEvergreenFirmwareFiles& files, const hardware::amd_evergreen::AmdEvergreenChip& c) {
  std::vector<uint8_t>* smc = files.file(c.firmware_name(hardware::amd_evergreen::FirmwareImage::Smc));
  if (smc == nullptr) return;
  auto put = [&](uint32_t at, uint32_t v) {
    (*smc)[at] = 0, (*smc)[at + 1] = 0, (*smc)[at + 2] = static_cast<uint8_t>(v >> 8), (*smc)[at + 3] = static_cast<uint8_t>(v);
  };
  put(0x08, kSoftRegisters);
  put(0x0C, kStateTable);
  put(0x20, kMcTable);
}

// The PowerPlay table of these tests (clock infos, non-clock infos, states).
namespace pp = drivertest::evergreen_powerplay;
inline const std::vector<pp::Clock> kClocks = {
    {15700, 30000, 950, 1000},      // 0
    {45000, 90000, 1050, 1000},     // 1
    {85000, 120000, 0xFF01, 1100},  // 2: the board's maximum VDDC
    {30000, 60000, 1000, 1000},     // 3
    {50000, 80000, 1000, 1000},     // 4
    {15700, 30000, 900, 0},         // 5: ACPI
};
inline const std::vector<pp::NonClock> kNonClocks = {
    {0x0008, 0},                       // 0: boot
    {0x0001, 0},                       // 1: battery
    {0x0003, 0},                       // 2: balanced
    {0x0005, 0x4000},                  // 3: performance, disallowed on DC
    {0x0003 | 0x0400, 0, 53300, 40000},   // 4: UVD (balanced UI bits)
    {0x1000, 0},                       // 5: ACPI
    {0x0003, 0x1},                     // 6: balanced, single display only
};
// State index -> (non-clock, three clock infos).
inline const std::vector<pp::State> kStates = {
    {0, {0, 0, 0}},   // 0 boot
    {6, {0, 3, 1}},   // 1 balanced single display only
    {2, {0, 4, 1}},   // 2 balanced
    {1, {0, 0, 3}},   // 3 battery
    {3, {0, 1, 2}},   // 4 performance (DC disallowed)
    {4, {3, 4, 4}},   // 5 UVD
    {5, {5, 5, 5}},   // 6 ACPI
};

// VRAM_Info 1.4 with one GDDR5 module of three timing ranges.
inline std::vector<uint8_t> vram_info() {
  const uint32_t entry = 36, module_size = 0x20 + 5 * entry;
  std::vector<uint8_t> t(0x14 + module_size, 0);
  t[0x13] = 1;
  const uint32_t at = 0x14;
  t[at + 4] = static_cast<uint8_t>(module_size), t[at + 5] = static_cast<uint8_t>(module_size >> 8);
  t[at + 0xB] = 0x51;
  for (uint32_t e = 0; e < 3; ++e) {
    const uint32_t clk = (e + 1) * 40000;
    for (uint32_t k = 0; k < 4; ++k) t[at + 0x20 + e * entry + k] = static_cast<uint8_t>(clk >> (8 * k));
  }
  return std::vector<uint8_t>(t.begin() + 4, t.end());   // the builder adds the header
}

inline std::vector<uint8_t> gpio_lut(uint8_t type, const std::vector<std::pair<uint32_t, uint16_t>>& entries, uint32_t mask) {
  std::vector<uint8_t> o = {type, hardware::amd_atom::kVoltageObjGpioLut, 0, 0, 7, static_cast<uint8_t>(entries.size()), 10, 0};
  for (uint32_t k = 0; k < 4; ++k) o.push_back(static_cast<uint8_t>(mask >> (8 * k)));
  for (const auto& e : entries) {
    for (uint32_t k = 0; k < 4; ++k) o.push_back(static_cast<uint8_t>(e.first >> (8 * k)));
    o.push_back(static_cast<uint8_t>(e.second));
    o.push_back(static_cast<uint8_t>(e.second >> 8));
  }
  o[2] = static_cast<uint8_t>(o.size());
  return o;
}

struct BiosOptions {
  bool firmware_info = true;
  uint8_t firmware_info_frev = 2;
  uint16_t memory_reference = kReference;
  uint16_t boot_vddc = kBootVddc;
  bool voltage_objects = true;
  bool broken_voltage_object = false;
  bool powerplay = true;
  bool vram_info = true;
  // BTC (15.7.1): the PowerPlay table with the version 4 header (dependency tables, DC limits, the extended header) and a ULV state;
  // VRAM_Info 2.1 with the memory-clock register table instead of VRAM_Info 1.4.
  bool btc = false;
  bool btc_ulv = true;
  bool btc_mc_table = true;
  uint32_t btc_vddc_on_sclk_entries = 3;   // more than 32 is refused by the controller
  // Cayman (15.7.2): the BTC table with the version 5 header (TDP 100 W, near TDP 90 W, SQ ramping from 40000, leakage current 2000,
  // overdrive limit 20 %) and a CAC leakage table of `cayman_leakage_entries` records (0: none). Implies `btc`.
  bool cayman = false;
  uint32_t cayman_leakage_entries = 4;
};

// The BTC additions of the PowerPlay table: a ULV state (class 2 ULV) whose clocks are the boot low level at 900 mV.
inline const std::vector<pp::Clock> kBtcClocks = {
    {15700, 30000, 950, 1000},      // 0
    {45000, 90000, 1050, 1000},     // 1
    {85000, 120000, 0xFF01, 1100},  // 2: the board's maximum VDDC
    {30000, 60000, 1000, 1000},     // 3
    {50000, 80000, 1000, 1000},     // 4
    {15700, 30000, 900, 0},         // 5: ACPI
    {15700, 30000, 900, 1000},      // 6: ULV
};
inline std::vector<pp::NonClock> btc_non_clocks(bool ulv) {
  std::vector<pp::NonClock> n = {
      {0x0008, 0}, {0x0001, 0}, {0x0003, 0}, {0x0005, 0x4000}, {0x0003 | 0x0400, 0, 53300, 40000}, {0x1000, 0}, {0x0003, 0x1},
  };
  if (ulv) n.push_back({0x0000, 0, 0, 0, 0x0002});   // 7: ULV (UI class none, ATOM_PPLIB_CLASSIFICATION2_ULV)
  return n;
}
inline std::vector<pp::State> btc_states(bool ulv) {
  std::vector<pp::State> s = {{0, {0, 0, 0}}, {6, {0, 3, 1}}, {2, {0, 4, 1}}, {1, {0, 0, 3}}, {3, {0, 1, 2}}, {4, {3, 4, 4}}, {5, {5, 5, 5}}};
  if (ulv) s.push_back({7, {6, 6, 6}});
  return s;
}

// VRAM_Info 2.1 (ATOM_VRAM_INFO_HEADER_V2_1): one module, the memory-clock patch table of three registers (RAS varies, MISC1 varies, CAS
// constant) over three ranges of module 0.
inline std::vector<uint8_t> vram_info_v21() {
  namespace btc = hardware::amd_evergreen::reg::btc;
  constexpr uint32_t kBlock = 0x20, kRegisters = 3;
  std::vector<uint8_t> t(kBlock, 0);
  auto put16 = [&](uint32_t v) { t.push_back(static_cast<uint8_t>(v)), t.push_back(static_cast<uint8_t>(v >> 8)); };
  auto put32 = [&](uint32_t v) { put16(v & 0xFFFF), put16(v >> 16); };
  t[0x06] = kBlock;   // usMemClkPatchTblOffset
  t[0x10] = 1;        // ucNumOfVRAMModule
  put16((kRegisters + 1) * 3);    // usRegIndexTblSize (the last entry ends the list)
  put16(4 + 4 * kRegisters);      // usRegDataBlkSize
  const uint32_t regs[kRegisters] = {btc::kMcSeqRasTiming, btc::kMcSeqMisc1, btc::kMcSeqCasTiming};
  for (const uint32_t r : regs) {
    put16(r >> 2);
    t.push_back(4);   // DATA_FROM_TABLE
  }
  put16(0), t.push_back(0x80);
  const uint32_t mclk[3] = {40000, 80000, 125000};
  for (uint32_t e = 0; e < 3; ++e) {
    put32(mclk[e]);   // module 0 in bits 31:24
    put32(0x1000 + e);
    put32(((0x10u + e) << 16) | (0x20u + e));
    put32(0x7777);
  }
  put32(0);   // END_OF_REG_DATA_BLOCK
  return std::vector<uint8_t>(t.begin() + 4, t.end());   // the builder adds the header
}

// FirmwareInfo 2.1 (ATOM_FIRMWARE_INFO_V2_1, 92 bytes): the body after the 4-byte header.
inline std::vector<uint8_t> firmware_info_body(const BiosOptions& o) {
  std::vector<uint8_t> t(92, 0);
  auto u16 = [&](uint32_t at, uint32_t v) { t[at] = static_cast<uint8_t>(v), t[at + 1] = static_cast<uint8_t>(v >> 8); };
  auto u32 = [&](uint32_t at, uint32_t v) { u16(at, v & 0xFFFF), u16(at + 2, v >> 16); };
  u32(0x08, kDefaultSclk);           // ulDefaultEngineClock
  u32(0x0C, kDefaultMclk);           // ulDefaultMemoryClock
  u16(0x2E, o.boot_vddc);            // usBootUpVDDCVoltage
  u16(0x50, 0);                      // usFirmwareCapability
  u16(0x52, kReference);             // usCoreReferenceClock
  u16(0x54, o.memory_reference);     // usMemoryReferenceClock
  return std::vector<uint8_t>(t.begin() + 4, t.end());
}

inline std::vector<uint8_t> cypress_bios(const BiosOptions& options = BiosOptions()) {
  namespace data = hardware::amd_atom::data;
  BiosOptions o = options;
  o.btc |= o.cayman;
  amdatomtest::ImageBuilder ib;
  if (o.firmware_info) (void)ib.data(data::kFirmwareInfo, firmware_info_body(o), o.firmware_info_frev, 1);
  if (o.powerplay && !o.btc) (void)ib.data(data::kPowerPlayInfo, pp::pplib(kStates, kClocks, kNonClocks), 4, 1);
  if (o.powerplay && o.btc) {
    pp::V4Extras x;
    x.max_sclk = 90000, x.max_mclk = 125000;
    for (uint32_t i = 0; i < o.btc_vddc_on_sclk_entries; ++i) x.vddc_on_sclk.push_back({30000 + 30000 * i, static_cast<uint16_t>(i < 2 ? 950 + 100 * i : 1150)});
    x.vddci_on_mclk = {{60000, 1000}, {120000, 1100}};
    x.vddc_on_mclk = {{120000, 1000}};
    x.max_on_dc = true;
    x.dc = {50000, 80000, 1050, 1000};
    if (o.cayman) {
      x.v5 = true;
      x.tdp = 100, x.near_tdp = 90, x.sq_ramping = 40000, x.cac_leakage = 2000, x.tdp_od = 20;
      const uint16_t mv[4] = {900, 1000, 1100, 1150};
      for (uint32_t i = 0; i < o.cayman_leakage_entries; ++i) x.leakage.push_back({static_cast<uint16_t>(mv[i % 4] + 5), 10 * (i + 1)});
    }
    (void)ib.data(data::kPowerPlayInfo, pp::pplib_v4(btc_states(o.btc_ulv), kBtcClocks, btc_non_clocks(o.btc_ulv), x), 5, 1);
  }
  if (o.vram_info && !(o.btc && o.btc_mc_table)) (void)ib.data(data::kVRAM_Info, vram_info(), 1, 4);
  if (o.vram_info && o.btc && o.btc_mc_table) (void)ib.data(data::kVRAM_Info, vram_info_v21(), 2, 1);
  if (o.voltage_objects) {
    std::vector<uint8_t> objects = gpio_lut(hardware::amd_atom::kVoltageTypeVddc, {{0x0, 900}, {0x1, 1000}, {0x2, 1100}, {0x3, 1150}}, 0x3);
    const std::vector<uint8_t> vddci = gpio_lut(hardware::amd_atom::kVoltageTypeVddci, {{0x0, 1000}, {0x4, 1100}}, 0x4);
    objects.insert(objects.end(), vddci.begin(), vddci.end());
    if (o.broken_voltage_object) objects[5] = 9;   // more entries than the object holds
    (void)ib.data(data::kVoltageObjectInfo, objects, 3, 1);
  }
  return ib.build();
}

// The six table locations of the Cayman SMC firmware header (15.7.2: state table 0xC, soft registers 0x8, CAC table 0x14, MC register
// table 0x20, MC arbiter table 0x2C, SPLL table 0x30).
constexpr uint32_t kNiStateTable = 0x8000, kNiSoftRegisters = 0x8C00, kNiMcTable = 0x8D00, kNiArbTable = 0x9800, kNiCacTable = 0x9900,
                   kNiSpllTable = 0x9E00;
inline void ni_smc_table_locations(FakeAmdEvergreenFirmwareFiles& files, const hardware::amd_evergreen::AmdEvergreenChip& c) {
  std::vector<uint8_t>* smc = files.file(c.firmware_name(hardware::amd_evergreen::FirmwareImage::Smc));
  if (smc == nullptr) return;
  auto put = [&](uint32_t at, uint32_t v) {
    (*smc)[at] = 0, (*smc)[at + 1] = 0, (*smc)[at + 2] = static_cast<uint8_t>(v >> 8), (*smc)[at + 3] = static_cast<uint8_t>(v);
  };
  put(0x08, kNiSoftRegisters);
  put(0x0C, kNiStateTable);
  put(0x14, kNiCacTable);
  put(0x20, kNiMcTable);
  put(0x2C, kNiArbTable);
  put(0x30, kNiSpllTable);
}

// The command tables of the DPM on a runner (added to whatever the test set up; `previous` keeps another answer working).
inline void answer_cypress_atom(FakeAmdRadeonAtom& atom, RegisterModel& mmio) {
  namespace cmd = hardware::amd_radeon::atom::cmd;
  namespace eg = hardware::amd_evergreen::reg::eg;
  atom.table(cmd::kComputeMemoryEnginePLL, 1, 3);
  atom.table(cmd::kDynamicMemorySettings, 1, 1);
  atom.table(cmd::kSetVoltage, 1, 3);
  auto previous = atom.answer;
  atom.answer = [previous, &mmio](uint32_t index, hardware::amd_radeon::AtomArgs& args, std::vector<uint8_t>& scratch) {
    if (index == cmd::kComputeMemoryEnginePLL) {
      const uint32_t word = static_cast<uint32_t>(args.get32(0));
      const uint32_t type = word >> 24, clock = word & 0xFFFFFF;
      if (type == 2) {   // engine
        args.put16(0, 0), args.put16(2, 0), args.put8(4, 0), args.put8(5, 2), args.put8(6, 0x01);
      } else {           // memory
        args.put16(0, 3), args.put16(2, clock / 2500), args.put8(4, 0), args.put8(5, 3), args.put8(6, clock >= 100000 ? 0x02 : 0);
      }
      return;
    }
    if (index == cmd::kDynamicMemorySettings) {
      const uint32_t word = static_cast<uint32_t>(args.get32(0));
      const uint32_t type = word >> 24, clock = word & 0xFFFFFF;
      if (type == 1) {   // the AC timings of a memory clock
        mmio.write32(eg::kMcSeqRasTiming, 0x1000 + clock / 1000);
        mmio.write32(eg::kMcSeqCasTiming, 0x2000 + clock / 1000);
        mmio.write32(eg::kMcSeqMisc3, 0x3000 + clock / 1000);
      } else {           // the DRAM timings of an engine / memory clock pair
        mmio.write32(kMcArbDramTiming, clock ^ 0x5A5A0000);
        mmio.write32(kMcArbDramTiming2, static_cast<uint32_t>(args.get32(4)) ^ 0x00A5A500);
      }
      return;
    }
    if (index == cmd::kSetVoltage && args.get8(1) == 6) {   // ATOM_GET_VOLTAGE_LEVEL
      args.put16(2, args.get16(2) == 0xFF01 ? kMaxVddc : 0);
      return;
    }
    if (previous) previous(index, args, scratch);
  };
}

}  // namespace drivertest::evergreen_cypress
