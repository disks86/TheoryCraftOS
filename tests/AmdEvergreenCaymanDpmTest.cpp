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

// The Cayman DPM of docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7.2 against a register model of a Cayman XT board: the rules
// written again from the document (CAC weight sets, EDC threshold, strobe byte, the SPLL feedback divider and table entry, the activity
// thresholds, TDP adjustment, the power boost limit, the scaling factor, the DPM2 values, SQ ramping, the leakage formula and table), the
// byte images at the offsets of the Dpm companion (performance level, driver state, state table, DPM2 parameters, CAC table, MC
// register table and sets), the enable order (arbiter F0 -> F1, the tables in SRAM, the CAC weights, the soft registers, NoDisplay,
// GLOBAL_PWRMGT_EN), the switch order and its messages, a UVD state, forcing, the display change, late enable, disable (ResetToDefaults,
// arbiter back on F0), the failure paths (not set up, not a Cayman, DPM on, no VDDC control, a missing table, a refused message, an SMC
// that does not stop, the TDP adjustment above the limit, no divider, more than sixteen levels), and several threads on one DPM.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <set>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdEvergreenFirmware.hpp"
#include "FakeAmdEvergreenGpu.hpp"
#include "FakeAmdEvergreenSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCaymanDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMicrocode.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerStates.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRv7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTrinityDpm.hpp"

using namespace hardware::amd_evergreen;
namespace amd_atom = hardware::amd_atom;
using drivertest::FakeAmdEvergreenFirmwareFiles;
using drivertest::FakeAmdEvergreenGpu;
using drivertest::FakeIndexPair;
namespace eg = reg::eg;
namespace ni = reg::ni;
namespace r7 = reg::r7;
namespace sl = smc_layout;
namespace pt = power_tables;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kCaymanXt = 0x6718, kCypress = 0x6898;
constexpr uint32_t kRef = 2700;
constexpr uint32_t kStateTable = 0x8000, kSoftRegs = 0x8C00, kMcTable = 0x8D00, kArbTable = 0x9800, kCacTable = 0x9900, kSpllTable = 0x9E00;
constexpr uint8_t kMsgHalt = 0x10, kMsgResume = 0x11, kMsgThermal = 0x16, kMsgSwitch = 0x20, kMsgNoForced = 0x41, kMsgEnableCac = 0x53,
                  kMsgDisableCac = 0x54, kMsgPcOn = 0x59, kMsgPcOff = 0x5A, kMsgNoDisplay = 0x5D, kMsgHasDisplay = 0x5E,
                  kMsgLtaOn = 0x6E, kMsgLtaOff = 0x6F, kMsgCollect = 0x7A, kMsgEnabledLevels = 0x82, kMsgForcedLevels = 0x83,
                  kMsgReset = 0x84;
constexpr uint32_t kTiming = 0x2774, kTiming2 = 0x2778, kTiming1 = 0x27F0, kTiming21 = 0x27FC;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

// The SMC firmware with the six table locations of the Cayman header (bytes 8, 12, 0x14, 0x20, 0x2C, 0x30 of the image).
struct Firmware {
  Firmware(const AmdEvergreenChip& c, uint32_t spll) : files(c), firmware(allocator) {
    std::vector<uint8_t>* smc = files.file(c.firmware_name(FirmwareImage::Smc));
    CHECK(smc != nullptr);
    if (smc == nullptr) return;
    auto put = [&](uint32_t at, uint32_t v) {
      (*smc)[at] = 0, (*smc)[at + 1] = 0, (*smc)[at + 2] = static_cast<uint8_t>(v >> 8), (*smc)[at + 3] = static_cast<uint8_t>(v);
    };
    put(0x08, kSoftRegs);
    put(0x0C, kStateTable);
    put(0x14, kCacTable);
    put(0x20, kMcTable);
    put(0x2C, kArbTable);
    put(0x30, spll);
    auto source = files.source();
    CHECK(firmware.load(source, c) == FirmwareError::None);
  }
  FakeAmdEvergreenFirmwareFiles files;
  drivertest::DmaArena allocator{16ull << 20};
  AmdEvergreenFirmware firmware;
};

class FakeAtom final : public IAmdEvergreenCypressAtom {
 public:
  explicit FakeAtom(drivertest::RegisterModel& mmio) : mmio_(mmio) {}
  bool engine_dividers(uint32_t sclk, CyDividers* out) override {
    std::lock_guard<std::mutex> g(mutex);
    *out = CyDividers();
    ++engine_calls;
    if (fail_engine) return false;
    out->ref_div = 0, out->post_div = 2, out->enable_post_div = true;
    return true;
  }
  bool memory_dividers(uint32_t mclk, bool strobe, CyDividers* out) override {
    std::lock_guard<std::mutex> g(mutex);
    *out = CyDividers();
    if (fail_memory) return false;
    out->ref_div = 0, out->post_div = 3, out->whole_fb_div = mclk / 2500, out->frac_fb_div = 3, out->vco_mode = mclk >= 100000;
    return true;
  }
  bool engine_spread(uint32_t, CySpread*) override { return false; }
  bool memory_spread(uint32_t, CySpread*) override { return false; }
  bool set_engine_dram_timings(uint32_t sclk, uint32_t mclk) override {
    mmio_.write32(kTiming, sclk ^ 0x5A5A0000);
    mmio_.write32(kTiming2, mclk ^ 0x00A5A500);
    return true;
  }
  bool set_ac_timing(uint32_t) override { return true; }
  std::mutex mutex;
  bool fail_engine = false, fail_memory = false;
  uint32_t engine_calls = 0;

 private:
  drivertest::RegisterModel& mmio_;
};

class FakeUvd final : public hardware::amd_radeon::IAmdRadeonUvdClocks {
 public:
  bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) override {
    std::lock_guard<std::mutex> g(mutex);
    calls.push_back({vclk, dclk});
    return true;
  }
  std::mutex mutex;
  std::vector<std::pair<uint32_t, uint32_t>> calls;
};

// The VBIOS memory-clock table: RAS (varies), MISC1 (varies), CAS (constant), RESERVE_M (varies) over three ranges.
amd_atom::AtomMcRegisterTable vbios_mc() {
  amd_atom::AtomMcRegisterTable t;
  t.register_count = 4;
  const uint32_t regs[4] = {ni::kMcSeqRasTiming, ni::kMcSeqMisc1, ni::kMcSeqCasTiming, ni::kMcSeqReserveM};
  for (uint32_t r = 0; r < 4; ++r) t.registers[r].index = static_cast<uint16_t>(regs[r] >> 2), t.registers[r].pre_reg_data = 4;
  t.range_count = 3;
  const uint32_t mclk[3] = {40000, 80000, 125000};
  for (uint32_t e = 0; e < 3; ++e) {
    t.ranges[e].max_mclk_10khz = mclk[e];
    t.ranges[e].values[0] = 0x1000 + e;
    t.ranges[e].values[1] = ((0x10u + e) << 16) | (0x20u + e);
    t.ranges[e].values[2] = 0x7777;
    t.ranges[e].values[3] = 0x300 + e;
  }
  return t;
}

// A Cayman XT board: GDDR5, a gen-2 capable link that booted in gen 1, the clock and MC registers, the SMC mailbox (every message
// answered 1 unless listed in `refuse`, the parameter in SMC_SCRATCH0 logged; Halt sets SMC_IO stop mode unless `stays_busy`, Resume
// clears it), the SMC SRAM, the line buffer out of sync reset.
struct Board {
  explicit Board(uint16_t device = kCaymanXt, uint32_t spll = kSpllTable)
      : c(chip(device)),
        fw(c, spll),
        gpu(c),
        port(gpu.mmio, 0x38, 0x3C),
        sram_model(gpu.mmio, c.smc_sram_bytes()),
        sram(gpu.mmio, c.smc_sram_bytes()),
        smc(gpu.hw, sram),
        atom(gpu.mmio),
        dpm(gpu.hw, smc, sram, atom),
        mc(vbios_mc()) {
    drivertest::RegisterModel& m = gpu.mmio;
    m.poke(eg::kCgSpllFuncCntl, 0x01000000);
    m.poke(eg::kCgSpllFuncCntl2, 0x00000005);
    m.poke(eg::kMpllAdFuncCntl, 0x80000000);
    m.poke(eg::kMpllDqFuncCntl, 0x80000000);
    m.poke(eg::kMclkPwrmgtCntl, 0x0000FF00 | eg::kMclkPwrmgtCntl_MpllPwrmgtOff.mask());
    m.poke(eg::kSclkPwrmgtCntl, eg::kSclkPwrmgtCntl_SclkPwrmgtOff.mask());
    m.poke(r7::kMcSeqMisc0, 0x50000000);   // GDDR5
    m.poke(ni::kMcSeqMisc7, 5u << 16);     // strobe ratios from 5 take MISC5
    m.poke(eg::kMcSeqMisc5, 0x2);          // DLL on
    m.poke(r7::kMcArbRamcfg, 2u << 3);
    m.poke(kTiming, 0xB007);
    m.poke(kTiming2, 0xB008);
    m.poke(ni::kMcArbBurstTime, 0x3);      // STATE0 3
    m.poke(ni::kMcSeqRasTiming, 0x4242);
    m.poke(ni::kMcPmgCmdEmrs, 0xAAAA0001);
    m.poke(ni::kMcPmgCmdMrs, 0xBBBB0002);
    m.poke(ni::kMcPmgCmdMrs1, 0xCCCC0003);
    port.set(eg::kPcieLcSpeedCntl, eg::kPcieLcSpeedCntl_LcOtherSideEverSentGen2.mask() | eg::kPcieLcSpeedCntl_LcOtherSideSupportsGen2.mask());
    m.define(defs::kSmcMsg).on_write([this](uint64_t v) {
      const uint8_t msg = static_cast<uint8_t>(v);
      bool refused;
      {
        std::lock_guard<std::mutex> g(mutex);
        messages.push_back(msg);
        params.push_back(static_cast<uint32_t>(gpu.mmio.peek(ni::kSmcScratch0)));
        refused = refuse.count(msg) != 0;
      }
      if (msg == kMsgHalt && !stays_busy) gpu.mmio.poke_bits(defs::kSmcIo, defs::kSmcIoStopMode);
      if (msg == kMsgResume) gpu.mmio.poke_bits(defs::kSmcIo, 0, defs::kSmcIoStopMode);
      gpu.mmio.poke(defs::kSmcMsg, (v & 0xFFFF00FF) | (refused ? 0xFF00u : 0x0100u));
    });
  }

  NiBoard board() const {
    NiBoard b;
    CyBoard& base = b.base;
    base.spll_reference_10khz = kRef;
    base.mpll_reference_10khz = kRef;
    base.vddc_control = true;
    base.vddc.count = 4;
    base.vddc.mask_low = 0x3;
    const uint16_t mv[4] = {900, 1000, 1100, 1150};
    for (uint32_t i = 0; i < 4; ++i) base.vddc.entries[i] = {mv[i], i};
    base.vddci_control = true;
    base.vddci.count = 2;
    base.vddci.mask_low = 0xC;
    base.vddci.entries[0] = {1000, 0x4};
    base.vddci.entries[1] = {1100, 0x8};
    base.memory_info = true;
    base.memory_type = 0x50;
    base.thermal_controller = ni_dpm::kThermalNislands;
    base.platform_caps = power_state::kPlatformHardwareDc | power_state::kPlatformStepVddc;
    base.voltage_response_us = 1500;
    base.acpi_vddc = 900;
    base.min_vddc = 900;
    base.max_vddc = 1150;
    b.tdp_limit = 100, b.near_tdp_limit = 90, b.sq_ramping_threshold = 40000, b.cac_leakage = 2000, b.tdp_od_limit = 20;
    b.leakage.count = 4;
    for (uint32_t i = 0; i < 4; ++i) b.leakage.entries[i] = {static_cast<uint16_t>(mv[i] + 5), 10 * (i + 1)};
    b.vbios_mc = &mc;
    return b;
  }
  static NiState boot() {
    NiState s;
    s.count = 1;
    s.levels[0] = {15700, 30000, 1000, 1000, 0};
    return s;
  }
  static NiState performance() {
    NiState s;
    s.count = 3;
    s.levels[0] = {15700, 30000, 950, 1000, 0};
    s.levels[1] = {45000, 90000, 1050, 1000, power_state::kFlagPcieGen2};
    s.levels[2] = {85000, 120000, 1150, 1100, power_state::kFlagPcieGen2};
    return s;
  }
  static NiState uvd_state() {
    NiState s;
    s.count = 2;
    s.levels[0] = {30000, 60000, 1000, 1000, 0};
    s.levels[1] = {50000, 80000, 1000, 1000, 0};
    s.uvd = true;
    s.vclk_10khz = 53300, s.dclk_10khz = 40000;
    return s;
  }
  NiDpmStatus enable(const NiBoard& b) {
    dpm.setup(b, &uvd);
    return dpm.enable(fw.firmware, boot());
  }
  NiDpmStatus enable() { return enable(board()); }
  std::vector<uint8_t> messages_copy() {
    std::lock_guard<std::mutex> g(mutex);
    return messages;
  }
  std::vector<uint32_t> params_copy() {
    std::lock_guard<std::mutex> g(mutex);
    return params;
  }
  void clear_messages() {
    std::lock_guard<std::mutex> g(mutex);
    messages.clear();
    params.clear();
  }
  uint8_t byte(uint32_t address) { return static_cast<uint8_t>(sram_model.word(address & ~3u) >> (8 * (3 - (address & 3)))); }
  uint16_t be16(uint32_t a) { return static_cast<uint16_t>((byte(a) << 8) | byte(a + 1)); }
  uint32_t be32(uint32_t a) { return (uint32_t{be16(a)} << 16) | be16(a + 2); }
  size_t first_write(uint64_t offset, uint64_t mask, uint64_t value) {
    const auto writes = gpu.mmio.writes();
    for (size_t i = 0; i < writes.size(); ++i)
      if (writes[i].offset == offset && (writes[i].value & mask) == value) return i;
    return SIZE_MAX;
  }

  AmdEvergreenChip c;
  Firmware fw;
  FakeAmdEvergreenGpu gpu;
  FakeIndexPair port;
  drivertest::FakeAmdEvergreenSmc sram_model;
  AmdEvergreenSmcSram sram;
  AmdEvergreenSmc smc;
  FakeAtom atom;
  FakeUvd uvd;
  AmdEvergreenCaymanDpm dpm;
  amd_atom::AtomMcRegisterTable mc;
  std::mutex mutex;
  std::vector<uint8_t> messages;
  std::vector<uint32_t> params;
  std::set<uint8_t> refuse;
  bool stays_busy = false;
};

namespace pl = sl::nislands_smc_hw_performance_level;
constexpr uint32_t kLevelBytes = pl::kSize;
uint32_t driver_level(uint32_t i) { return kStateTable + sl::nislands_smc_statetable::kDpmLevels + i * kLevelBytes; }

// ---------------------------------------------------------------------------------------------------------------------------------
// The rules.

void rules() {
  // CAC weight sets by device.
  CHECK(&ni_cac_weights(0x6718) == &pt::kCaymanCacWeightsXt && &ni_cac_weights(0x6700) == &pt::kCaymanCacWeightsXt);
  CHECK(&ni_cac_weights(0x6703) == &pt::kCaymanCacWeightsXt);
  CHECK(&ni_cac_weights(0x6704) == &pt::kCaymanCacWeightsLe && &ni_cac_weights(0x6709) == &pt::kCaymanCacWeightsLe);
  CHECK(&ni_cac_weights(0x6705) == &pt::kCaymanCacWeightsPro && &ni_cac_weights(0x6719) == &pt::kCaymanCacWeightsPro);
  // EDC threshold, strobe byte.
  CHECK(ni_edc_threshold(0x6707) == 55000 && ni_edc_threshold(0x6718) == 40000);
  CHECK(ni_strobe_mode(30000, 40000) == (0x10 | 8) && ni_strobe_mode(40000, 40000) == (0x10 | 12));
  CHECK(ni_strobe_mode(40001, 40000) == 0 && ni_strobe_mode(90000, 40000) == 6 && ni_strobe_mode(140000, 40000) == 0xF);
  CHECK(ni_strobe_mode(50000, 55000) == (0x10 | 0xF));
  // Feedback divider: sclk x refdiv x postdiv x 16834 / reference.
  CHECK(ni_spll_feedback_divider(85000, 1, 2, 2700) == 1059918 && ni_spll_feedback_divider(85000, 1, 2, 0) == 0);
  CHECK(ni_spll_feedback_divider(51200, 1, 2, 2700) == 638445);
  // SPLL table entry.
  uint32_t freq = 0, ss = 0;
  CHECK(ni_spll_entry(eg::kCgSpllFuncCntl_SpllPdivA.place(2), 0x123456, ni::kCgSpllSpreadSpectrum_ClkS.place(0x10),
                      ni::kCgSpllSpreadSpectrum2_ClkV.place(0x4000), &freq, &ss));
  CHECK(freq == (0x91000u | 2u << 25) && ss == (0x100u | 0x10u << 20));
  CHECK(ni_spll_entry(eg::kCgSpllFuncCntl_SpllPdivA.place(0x7F), 0x3FFFFFF, ni::kCgSpllSpreadSpectrum_ClkS.place(0xFFF),
                      ni::kCgSpllSpreadSpectrum2_ClkV.place(0x3FFFFFF), &freq, &ss));
  CHECK(freq == (0x1FFF000u | 0x7Fu << 25) && ss == (0xFFFFFu | 0xFFFu << 20));
  // Activity thresholds.
  uint32_t tl = 0, th = 0;
  CHECK(ni_calculate_at(1000, 500, 45000, 15700, &tl, &th) && tl == 2791 && th == 801);
  CHECK(ni_calculate_at(2000, 500, 85000, 45000, &tl, &th) && tl == 3538 && th == 1616);
  CHECK(!ni_calculate_at(1000, 500, 45000, 0, &tl, &th) && !ni_calculate_at(1000, 500, 0, 10, &tl, &th));
  CHECK(!ni_calculate_at(1000, 500, 10000, 10001, &tl, &th));
  NiState one;
  one.count = 1;
  one.levels[0].sclk_10khz = 10000;
  uint32_t at[ni_dpm::kMaxLevels];
  CHECK(ni_thresholds(one, 100, 400, false, true, at) && at[0] == 0xFFFF);
  NiState s = Board::performance();
  CHECK(ni_thresholds(s, 100, 400, false, true, at));
  CHECK(at[0] == 2791 * 100 / 20000);
  CHECK(at[1] == ((3538 * 100 / 20000) | ((801 * 100 / 20000) << 16)));
  CHECK(at[2] == (0xFFFFu | ((1616u * 400 / 20000) << 16)));
  // Equal clocks: k = 100, t1 = 0, a = 1000 x 50000 / 10000 = 5000 -> 500, ah 50, al 450: tl 1450.
  NiState flat = s;
  flat.levels[1].sclk_10khz = flat.levels[0].sclk_10khz;
  CHECK(ni_thresholds(flat, 100, 400, false, true, at) && at[0] == 1450u * 100 / 20000);
  // A pair the helper refuses (fl > fh) takes the fallback (i + 1) x 1000 -/+ 250.
  NiState down = s;
  down.levels[1].sclk_10khz = 10000;
  CHECK(ni_thresholds(down, 100, 400, false, true, at) && at[0] == 1250u * 100 / 20000 && (at[1] >> 16) == 750u * 100 / 20000);
  // UVD targets: 1000 x (i x 2 + 2) with the high-speed spacing, x 8 otherwise.
  CHECK(ni_thresholds(s, 100, 400, true, true, at));
  uint32_t a2 = 0, b2 = 0;
  CHECK(ni_calculate_at(4000, 500, 85000, 45000, &a2, &b2) && (at[2] >> 16) == b2 * 400 / 20000);
  CHECK(ni_thresholds(s, 100, 400, true, false, at));
  CHECK(ni_calculate_at(10000, 500, 85000, 45000, &a2, &b2) && (at[2] >> 16) == b2 * 400 / 20000);
  NiState nine;
  nine.count = 9;
  for (uint32_t i = 0; i < 9; ++i) nine.levels[i].sclk_10khz = 10000 * (i + 1);
  CHECK(!ni_thresholds(nine, 100, 400, false, true, at));
  // TDP adjustment.
  uint32_t tdp = 0, near_tdp = 0;
  CHECK(ni_adjusted_tdp_limits(100, 90, 20, 10, false, &tdp, &near_tdp) && tdp == 90 && near_tdp == 80);
  CHECK(ni_adjusted_tdp_limits(100, 90, 20, 10, true, &tdp, &near_tdp) && tdp == 110 && near_tdp == 100);
  CHECK(ni_adjusted_tdp_limits(100, 90, 20, 0, false, &tdp, &near_tdp) && tdp == 100 && near_tdp == 90);
  CHECK(!ni_adjusted_tdp_limits(100, 90, 20, 21, false, &tdp, &near_tdp));
  // Power boost limit.
  CHECK(ni_power_boost_limit(90, 1100, 1200) == 68 && ni_power_boost_limit(90, 1105, 1155) == 74);
  CHECK(ni_power_boost_limit(90, 1100, 0) == 0 && ni_power_boost_limit(0xFFFFFFFF, 0xFFFF, 1) == 0);
  // A product past 64 bits whose quotient still fits: 0xFFFFFFFF x 0xFFFF^2 x 90 / (0xFFFF^2 x 100) = 0xFFFFFFFF x 0.9.
  CHECK(ni_power_boost_limit(0xFFFFFFFF, 0xFFFF, 0xFFFF) == static_cast<uint32_t>(uint64_t{0xFFFFFFFF} * 90 / 100));
  CHECK(ni_power_boost_limit(3000000000u, 0xFFFF, 0xFFF0) == static_cast<uint32_t>(static_cast<unsigned __int128>(3000000000u) * (0xFFFFull * 0xFFFF) * 90 /
                                                                                     (uint64_t{0xFFF0} * 0xFFF0 * 100)));
  // Scaling factor: TID_CNT x ((10^9 / xclk) / 10000).
  CHECK(ni_power_scaling_factor(0x84, 2700) == 132 * 37 && ni_power_scaling_factor(0x84, 0) == 0 && ni_power_scaling_factor(0, 2700) == 0);
  CHECK(ni_scale_power(100, 4884) == 1953600);
  // DPM2 levels.
  NiSmcSwState out;
  CHECK(ni_dpm2_levels(s, false, true, &out));
  CHECK(out.levels[0].dpm2.max_ps == 0 && out.levels[0].state_flags == sl::kPpsmcStateflagPowerboost);
  CHECK(out.levels[1].dpm2.max_ps == 0 && out.levels[1].dpm2.near_tdp_dec == 10 && out.levels[1].dpm2.above_safe_inc == 5);
  CHECK(out.levels[1].dpm2.below_safe_inc == 20 && out.levels[1].state_flags == sl::kPpsmcStateflagPowerboost);
  CHECK(out.levels[2].dpm2.max_ps == 134 && out.levels[2].state_flags == 0);
  NiSmcSwState no_boost;
  CHECK(ni_dpm2_levels(s, false, false, &no_boost) && no_boost.levels[0].state_flags == 0 && no_boost.levels[1].state_flags == 0);
  NiState two;
  two.count = 2;
  two.levels[0].sclk_10khz = 15700, two.levels[1].sclk_10khz = 45000;
  CHECK(ni_dpm2_levels(two, false, false, &out) && out.levels[1].dpm2.max_ps == 166);
  CHECK(ni_dpm2_levels(two, true, false, &out) && out.levels[1].dpm2.max_ps == 0);
  NiState backwards = two;
  backwards.levels[1].sclk_10khz = 10000;
  CHECK(!ni_dpm2_levels(backwards, false, false, &out));
  NiState zero_clock = two;
  zero_clock.levels[0].sclk_10khz = 0, zero_clock.levels[1].sclk_10khz = 0;
  CHECK(!ni_dpm2_levels(zero_clock, false, false, &out));
  NiState none;
  CHECK(!ni_dpm2_levels(none, false, false, &out));
  // SQ ramping.
  const uint32_t on = (0x3FFFu << 16) | 0x12, on2 = 0x15u | (0x1Eu << 16) | (0xFu << 27);
  const uint32_t off = (0x3FFFu << 16) | 0x3FFF, off2 = 0x3FFFu | (0x3FFu << 16) | (0xFu << 27);
  ni_sq_ramping(s, 40000, true, &out);
  CHECK(out.levels[0].sq_power_throttle == off && out.levels[0].sq_power_throttle_2 == off2);
  CHECK(out.levels[1].sq_power_throttle == on && out.levels[1].sq_power_throttle_2 == on2);
  CHECK(out.levels[2].sq_power_throttle == on && out.levels[2].sq_power_throttle_2 == on2);
  ni_sq_ramping(s, 40000, false, &out);
  CHECK(out.levels[2].sq_power_throttle == off && out.levels[2].sq_power_throttle_2 == off2);
  ni_sq_ramping(s, 0, true, &out);
  CHECK(out.levels[2].sq_power_throttle == off);
  // Standardized VDDC.
  NiLeakageTable leakage;
  leakage.count = 2;
  leakage.entries[0] = {905, 1}, leakage.entries[1] = {1010, 2};
  CHECK(ni_std_vddc(leakage, {1000, 1}) == 1010 && ni_std_vddc(leakage, {1100, 2}) == 1100);
  leakage.count = 200;   // a count past the table is clamped
  CHECK(ni_std_vddc(leakage, {1000, 1}) == 1010);
  // Fixed-point exp.
  const double xs[] = {0.0, 1.0, -1.0, 2.5, -7.3, 0.72, 3.2527, 19.9, -19.9};
  for (const double x : xs) {
    int64_t r = 0;
    CHECK(ni_fixed_exp(static_cast<int64_t>(x * 4294967296.0), &r));
    const double got = static_cast<double>(r) / 4294967296.0, want = exp(x);
    CHECK(fabs(got - want) <= want * 1e-6 + 1e-9);
  }
  int64_t r = 0;
  CHECK(!ni_fixed_exp(int64_t{21} << 32, &r) && !ni_fixed_exp(-(int64_t{21} << 32), &r));
  // Leakage formula: 2.0 x 0.516 e^(0.018 x 40) x 0.051 e^(2.957 x 1.1) x 1.1 x 1000.
  uint32_t value = 0;
  CHECK(ni_leakage_formula(1100, 40000, 2000, &value));
  const double want = 2.0 * 0.516 * exp(0.018 * 40) * 0.051 * exp(2.957 * 1.1) * 1.1 * 1000;
  CHECK(fabs(value - want) < want * 0.001 + 1);
  CHECK(!ni_leakage_formula(1100, 40000, 0x80000000u, &value));
  CHECK(!ni_leakage_formula(1100, 2000000, 2000, &value));   // e^(0.018 x 2000) is past the range
  for (uint32_t i = 0; i <= 15; ++i) CHECK(ni_dpm_status_name(static_cast<NiDpmStatus>(i)) != nullptr);
  for (uint32_t i = 0; i <= 3; ++i) CHECK(ni_mc_status_name(static_cast<NiMcStatus>(i)) != nullptr);
}

void leakage_tables() {
  Board b;
  NiBoard nb = b.board();
  NiCacTable t;
  // Simplified: the PowerPlay leakage scaled, the same in every temperature column, past the table the largest.
  CHECK(ni_leakage_lut(nb, nb.base.vddc, 4884, &t));
  CHECK(t.leakage_lut[0][0] == 10 * 4884 * 4 && t.leakage_lut[15][3] == 40 * 4884 * 4 && t.leakage_lut[7][9] == 40 * 4884 * 4);
  NiBoard small = nb;
  small.base.vddc.count = 2;   // the table size is the smaller of the two
  CHECK(ni_leakage_lut(small, small.base.vddc, 4884, &t) && t.leakage_lut[0][2] == 20 * 4884 * 4);
  NiBoard empty = nb;
  empty.leakage.count = 0;
  CHECK(!ni_leakage_lut(empty, empty.base.vddc, 4884, &t));
  // Driver-calculated: the formula at each VDDC step and (i + 1) x 8 C (not below the minimum), scaled, / 1000.
  NiBoard calc = nb;
  calc.driver_calculated_leakage = true;
  calc.leakage_min_temperature_millic = 20000;
  CHECK(ni_leakage_lut(calc, calc.base.vddc, 100, &t));
  uint32_t v = 0;
  CHECK(ni_leakage_formula(900, 20000, 2000, &v) && t.leakage_lut[0][0] == ni_scale_power(v, 100) / 1000);
  CHECK(ni_leakage_formula(900, 24000, 2000, &v) && t.leakage_lut[2][0] == ni_scale_power(v, 100) / 1000);
  CHECK(ni_leakage_formula(1150, 128000, 2000, &v) && t.leakage_lut[15][3] == ni_scale_power(v, 100) / 1000);
  CHECK(t.leakage_lut[0][4] == t.leakage_lut[15][3] && t.leakage_lut[15][15] == t.leakage_lut[15][3]);
  calc.cac_leakage = 0x80000000u;
  CHECK(!ni_leakage_lut(calc, calc.base.vddc, 100, &t));
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The byte images.

void images() {
  NiSmcLevel l;
  l.arb = 1, l.ac_index = 2, l.display_watermark = 1, l.gen2_pcie = 1, l.strobe_mode = 0x18, l.mc_flags = 7;
  l.at = 0x11223344, l.bsp = 0x55667788;
  l.spll_func_cntl = 0xA0000001, l.spll_ss_2 = 0xA0000006, l.sclk = 85000;
  l.mpll_ad = 0xB0000001, l.mpll_ss2 = 0xB0000009, l.mclk = 120000;
  l.vddc = {1150, 3}, l.mvdd = {0xFFFF, 0}, l.vddci = {1100, 1}, l.std_vddc = {1155, 3};
  l.state_flags = 2, l.arb_refresh = 5, l.sq_power_throttle = 0x3FFF0012, l.sq_power_throttle_2 = 0x781E0015;
  l.dpm2 = {134, 10, 5, 20};
  std::vector<uint8_t> o(148, 0xEE);
  CHECK(ni_serialize_level(l, ByteView(o.data(), o.size())));
  auto be32 = [&](const std::vector<uint8_t>& v, uint32_t a) {
    return (uint32_t{v[a]} << 24) | (uint32_t{v[a + 1]} << 16) | (uint32_t{v[a + 2]} << 8) | v[a + 3];
  };
  auto be16 = [&](const std::vector<uint8_t>& v, uint32_t a) { return static_cast<uint16_t>((v[a] << 8) | v[a + 1]); };
  CHECK(o[0] == 1 && o[1] == 2 && o[2] == 1 && o[3] == 1 && o[4] == 0 && o[5] == 0 && o[6] == 0x18 && o[7] == 7);
  CHECK(be32(o, 0x08) == 0x11223344 && be32(o, 0x0C) == 0x55667788);
  CHECK(be32(o, 0x10) == 0xA0000001 && be32(o, 0x10 + 0x14) == 0xA0000006 && be32(o, 0x10 + 0x18) == 85000);
  CHECK(be32(o, 0x2C) == 0 && be32(o, 0x30) == 0 && be32(o, 0x34) == 0);   // vMPLL_FUNC_CNTL .. _2 stay 0
  CHECK(be32(o, 0x2C + 0x0C) == 0xB0000001 && be32(o, 0x2C + 0x28) == 0xB0000009 && be32(o, 0x2C + 0x2C) == 120000);
  CHECK(be16(o, 0x5C) == 1150 && o[0x5E] == 3 && be16(o, 0x60) == 0xFFFF && be16(o, 0x64) == 1100 && o[0x66] == 1);
  CHECK(be16(o, 0x68) == 1155 && o[0x6A] == 3 && o[0x72] == 2 && o[0x73] == 5);
  CHECK(be32(o, 0x74) == 0x3FFF0012 && be32(o, 0x78) == 0x781E0015);
  CHECK(o[0x84] == 134 && o[0x85] == 0 && o[0x89] == 10 && o[0x8A] == 5 && o[0x8B] == 20 && o[0x93] == 0);
  CHECK(!ni_serialize_level(l, ByteView(o.data(), 147)));
  // Driver state.
  NiSmcSwState sw;
  sw.flags = 1, sw.count = 3;
  sw.levels[2] = l;
  std::vector<uint8_t> d(2372);
  CHECK(ni_serialize_driver_state(sw, ByteView(d.data(), d.size())));
  CHECK(d[0] == 1 && d[1] == 3 && be32(d, 4 + 2 * 148 + 0x10 + 0x18) == 85000 && d[4 + 15 * 148 + 0x73] == 0);
  CHECK(!ni_serialize_driver_state(sw, ByteView(d.data(), 2371)));
  // State table.
  NiSmcStateTable t;
  t.thermal_protect_type = 0, t.system_flags = 7, t.max_vddc_index = 3;
  t.low_smio[31] = 0x01020304;
  t.high_mask[2] = 9;
  t.low_mask[3] = 0x0A0B0C0D;
  t.dpm2 = {1, 2, 3, 4};
  t.initial = l, t.initial_flags = 1;
  t.acpi.sclk = 0x99, t.ulv.mclk = 0x98, t.ulv_flags = 1;
  t.driver = sw;
  std::vector<uint8_t> tb(3028);
  CHECK(ni_serialize_table(t, ByteView(tb.data(), tb.size())));
  CHECK(tb[1] == 7 && tb[2] == 3 && be32(tb, 0x24 + 124) == 0x01020304 && tb[0xA4 + 2] == 9 && be32(tb, 0xA4 + 4 + 12) == 0x0A0B0C0D);
  CHECK(be32(tb, 0xB8) == 1 && be32(tb, 0xBC) == 2 && be32(tb, 0xC0) == 3 && be32(tb, 0xC4) == 4);
  CHECK(tb[0xC8] == 1 && tb[0xC9] == 1 && be32(tb, 0xCC + 0x28) == 85000);
  CHECK(tb[0x160] == 0 && tb[0x161] == 1 && be32(tb, 0x164 + 0x28) == 0x99);
  CHECK(tb[0x1F8] == 1 && be32(tb, 0x1FC + 0x58) == 0x98);
  CHECK(tb[0x290] == 1 && tb[0x291] == 3 && be32(tb, 0x294 + 2 * 148 + 0x28) == 85000);
  CHECK(!ni_serialize_table(t, ByteView(tb.data(), 3027)));
  std::vector<uint8_t> p(16);
  CHECK(ni_serialize_dpm2_params({5, 6, 7, 8}, ByteView(p.data(), 16)) && be32(p, 0) == 5 && be32(p, 12) == 8);
  CHECK(!ni_serialize_dpm2_params({}, ByteView(p.data(), 15)));
  // CAC table.
  NiCacTable cac;
  cac.bif_lut[3] = 0x44;
  cac.leakage_lut[2][5] = 0x12345678;
  cac.dc_cac = 9, cac.mc_write_weight = 0x1F, cac.mc_read_weight = 0x12, cac.l2_num_win_tdp = 7, cac.lts_truncate_n = 1;
  std::vector<uint8_t> ct(1152);
  CHECK(ni_serialize_cac_table(cac, ByteView(ct.data(), ct.size())));
  CHECK(be32(ct, 12) == 0x44 && be32(ct, 0x10 + 4 * (2 * 16 + 5)) == 0x12345678 && be32(ct, 0x414) == 9);
  CHECK(ct[0x428] == 0 && ct[0x429] == 0x1F && ct[0x42A] == 0x12 && ct[0x435] == 0 && ct[0x436] == 7 && ct[0x478] == 1);
  CHECK(!ni_serialize_cac_table(cac, ByteView(ct.data(), 1151)));
}

void mc_table() {
  const amd_atom::AtomMcRegisterTable v = vbios_mc();
  NiMcRegisterTable t;
  CHECK(ni_mc_table(v, 0xAAAA0001, 0xBBBB0002, 0xCCCC0003, true, &t) == NiMcStatus::Ok);
  CHECK(t.last == 7 && t.entry_count == 3);
  CHECK(t.addresses[0].s1 == (ni::kMcSeqRasTiming >> 2) && t.addresses[0].s0 == (ni::kMcSeqRasTimingLp >> 2));
  CHECK(t.addresses[1].s1 == (ni::kMcSeqMisc1 >> 2) && t.addresses[1].s0 == (ni::kMcSeqMisc1 >> 2));
  CHECK(t.addresses[2].s0 == (ni::kMcSeqCasTimingLp >> 2) && t.addresses[3].s0 == (ni::kMcSeqReserveM >> 2));
  CHECK(t.addresses[4].s1 == (ni::kMcPmgCmdEmrs >> 2) && t.addresses[4].s0 == (ni::kMcSeqPmgCmdEmrsLp >> 2));
  CHECK(t.addresses[5].s1 == (ni::kMcPmgCmdMrs >> 2) && t.addresses[5].s0 == (ni::kMcSeqPmgCmdMrsLp >> 2));
  CHECK(t.addresses[6].s1 == (ni::kMcPmgCmdMrs1 >> 2) && t.addresses[6].s0 == (ni::kMcSeqPmgCmdMrs1Lp >> 2));
  CHECK(t.entries[1].data[4] == (0xAAAA0000u | 0x11) && t.entries[1].data[5] == (0xBBBB0000u | 0x21));
  CHECK(t.entries[2].data[6] == (0xCCCC0000u | 0x302));
  CHECK(t.valid == 0x7B);   // CAS (bit 2) is the same in every range
  // MRS without GDDR5 carries 0x100.
  CHECK(ni_mc_table(v, 0xAAAA0001, 0xBBBB0002, 0xCCCC0003, false, &t) == NiMcStatus::Ok && t.entries[0].data[5] == (0xBBBB0000u | 0x120));
  CHECK(ni_lp_shadow(ni::kMcSeqPmgTiming >> 2) == (ni::kMcSeqPmgTimingLp >> 2) && ni_lp_shadow(ni::kMcPmgCmdMrs2 >> 2) == (ni::kMcSeqPmgCmdMrs2Lp >> 2));
  CHECK(ni_lp_shadow(0x1234) == 0x1234);
  // Limits.
  amd_atom::AtomMcRegisterTable bad = v;
  bad.range_count = 0;
  CHECK(ni_mc_table(bad, 0, 0, 0, true, &t) == NiMcStatus::NoRanges);
  bad = v, bad.range_count = 21;
  CHECK(ni_mc_table(bad, 0, 0, 0, true, &t) == NiMcStatus::TooManyRanges);
  bad = v, bad.register_count = 33;
  CHECK(ni_mc_table(bad, 0, 0, 0, true, &t) == NiMcStatus::TooManyRegisters);
  bad = v, bad.register_count = 31;   // 31 + EMRS + MRS + MRS1 > 32
  for (uint32_t r = 4; r < 31; ++r) bad.registers[r].index = static_cast<uint16_t>(0x2000 + r);
  CHECK(ni_mc_table(bad, 0, 0, 0, true, &t) == NiMcStatus::TooManyRegisters && t.last == 0);
  bad.register_count = 29;   // 29 + 3 = 32 fits
  CHECK(ni_mc_table(bad, 0, 0, 0, true, &t) == NiMcStatus::Ok && t.last == 32);
  // The entry of a memory clock.
  CHECK(ni_mc_table(v, 0xAAAA0001, 0xBBBB0002, 0xCCCC0003, true, &t) == NiMcStatus::Ok);
  CHECK(ni_mc_entry_for(t, 30000) == 0 && ni_mc_entry_for(t, 40000) == 0 && ni_mc_entry_for(t, 40001) == 1 && ni_mc_entry_for(t, 900000) == 2);
  // A set: the valid registers packed.
  std::vector<uint8_t> set(128);
  CHECK(ni_serialize_mc_set(t, 2, ByteView(set.data(), 128)));
  auto be32 = [&](const std::vector<uint8_t>& b, uint32_t a) {
    return (uint32_t{b[a]} << 24) | (uint32_t{b[a + 1]} << 16) | (uint32_t{b[a + 2]} << 8) | b[a + 3];
  };
  CHECK(be32(set, 0) == 0x1002 && be32(set, 4) == ((0x12u << 16) | 0x22) && be32(set, 8) == 0x302 && be32(set, 24) == 0);
  CHECK(!ni_serialize_mc_set(t, 2, ByteView(set.data(), 127)) && !ni_serialize_mc_set(t, 20, ByteView(set.data(), 128)));
  // The table.
  std::vector<uint8_t> img(2692);
  NiState boot = Board::boot();
  boot.levels[0].mclk_10khz = 60000;
  CHECK(ni_serialize_mc_table(t, boot, ByteView(img.data(), img.size())));
  CHECK(img[0] == 6);
  CHECK(((img[4] << 8) | img[5]) == (ni::kMcSeqRasTimingLp >> 2) && ((img[6] << 8) | img[7]) == (ni::kMcSeqRasTiming >> 2));
  CHECK(((img[4 + 8 + 2] << 8) | img[4 + 8 + 3]) == (ni::kMcSeqReserveM >> 2));   // CAS skipped
  CHECK(be32(img, 0x84) == 0x1001 && be32(img, 0x84 + 128) == 0x1000 && be32(img, 0x84 + 256) == 0x1001);
  CHECK(!ni_serialize_mc_table(t, boot, ByteView(img.data(), 2691)));
  NiState empty;
  CHECK(!ni_serialize_mc_table(t, empty, ByteView(img.data(), img.size())));
  NiState many;
  many.count = 19;
  CHECK(!ni_serialize_mc_table(t, many, ByteView(img.data(), img.size())));
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Enable.

void enable_order() {
  Board b;
  CHECK(b.enable() == NiDpmStatus::Ok);
  CHECK(b.dpm.enabled());
  CHECK(b.sram_model.bad_accesses() == 0);
  const std::vector<uint8_t> msgs = b.messages_copy();
  CHECK(msgs.size() == 1 && msgs[0] == kMsgNoDisplay);
  CHECK(b.dpm.dynamic_ac_timing() && b.dpm.mc_status() == NiMcStatus::Ok);
  CHECK(b.dpm.power_containment() && b.dpm.cac() && b.dpm.sq_ramping());
  CHECK(!b.dpm.power_containment_active() && !b.dpm.cac_active());
  drivertest::RegisterModel& m = b.gpu.mmio;
  // The _LP shadows were filled.
  CHECK(m.peek(ni::kMcSeqRasTimingLp) == 0x4242 && m.peek(ni::kMcSeqPmgCmdMrs1Lp) == 0xCCCC0003);
  // Arbiter F0 -> F1.
  CHECK(m.peek(kTiming1) == 0xB007 && m.peek(kTiming21) == 0xB008);
  CHECK(ni::kMcArbBurstTime_State1.take(static_cast<uint32_t>(m.peek(ni::kMcArbBurstTime))) == 3);
  CHECK((m.peek(ni::kMcArbCg) & 0xFF) == cy_dpm::kArbF1);
  CHECK(b.byte(kArbTable) == cy_dpm::kArbF1);
  // The boot DRAM timings in arbiter set 0.
  const uint32_t set0 = kArbTable + 4;
  CHECK(b.be32(set0) == (15700u ^ 0x5A5A0000) && b.be32(set0 + 4) == (30000u ^ 0x00A5A500));
  CHECK(b.byte(set0 + 8) == cy_refresh_rate(2u << 3, 0x50000000, 15700));
  // The state table.
  CHECK(b.byte(kStateTable) == sl::kPpsmcThermalProtectTypeInternal);
  CHECK(b.byte(kStateTable + 1) == (sl::kPpsmcSystemflagGpioDc | sl::kPpsmcSystemflagStepvddc | sl::kPpsmcSystemflagGddr5));
  CHECK(b.byte(kStateTable + 2) == 3);   // max VDDC 1150 at index 3
  CHECK(b.be32(kStateTable + 0x24 + 4) == (1 | 0x8) && b.be32(kStateTable + 0x24) == 0x4 && b.be32(kStateTable + 0xA4 + 4) == 0x3 && b.be32(kStateTable + 0xA4 + 4 + 8) == 0xC);
  const uint32_t init = kStateTable + 0xC8, il = init + 4;
  CHECK(b.byte(init) == 1 && b.byte(init + 1) == 1);
  CHECK(b.be32(il + 0x28) == 15700 && b.be32(il + 0x58) == 30000);
  CHECK(b.be16(il + 0x5C) == 1000 && b.byte(il + 0x5E) == 1 && b.be16(il + 0x68) == 1005 && b.be16(il + 0x60) == 0xFFFF);
  CHECK(b.be32(il + 0x08) == 0xFFFF && b.byte(il + 3) == 0 && b.byte(il + 6) == 0x18 && b.byte(il + 7) == 0 && b.byte(il + 0x73) == 0);
  CHECK(b.be32(il + 0x74) == 0x3FFF3FFF && b.be32(il + 0x78) == (0x3FFFu | (0x3FFu << 16) | (0xFu << 27)));
  const UAndP low = calculate_u_and_p(cy_dpm::kSampleInterval, kRef, 16), high = calculate_u_and_p(cy_dpm::kHighSampleInterval, kRef, 16);
  const uint32_t dsp = r7::kCgBsp_BspMask.place(low.p) | r7::kCgBsp_BsuMask.place(low.u);
  const uint32_t psp = r7::kCgBsp_BspMask.place(high.p) | r7::kCgBsp_BsuMask.place(high.u);
  CHECK(b.be32(il + 0x0C) == dsp && m.peek(r7::kCgBsp) == dsp);
  const uint32_t acpi = kStateTable + 0x160, al = acpi + 4;
  CHECK(b.byte(acpi) == 0 && b.byte(acpi + 1) == 1 && b.be32(al + 0x28) == 0 && b.be32(al + 0x58) == 0);
  CHECK(b.be16(al + 0x5C) == 900 && b.byte(al + 0x5E) == 0 && b.byte(al + 1) == 1);
  CHECK(eg::kCgSpllFuncCntl2_SclkMuxSel.take(b.be32(al + 0x10 + 4)) == 4);
  CHECK((b.be32(al + 0x2C + 0x0C) & eg::kMpllAdFuncCntl_Pdnb.mask()) == 0 && (b.be32(al + 0x2C + 0x20) & 0xFF000000u) == 0xFF000000u);
  CHECK(b.byte(kStateTable + 0x1F8 + 1) == 1 && b.be32(kStateTable + 0x1F8 + 4 + 0x28) == 15700);
  CHECK(b.byte(kStateTable + 0x290) == 1 && b.byte(kStateTable + 0x291) == 1 && b.be32(driver_level(0) + 0x28) == 15700);
  // DPM2 parameters: TDP 100, near 90, safe 72, boost 0 (one boot level) x 4884 x 4.
  CHECK(b.dpm.scaling_factor() == 4884);
  CHECK(b.be32(kStateTable + 0xB8) == 1953600 && b.be32(kStateTable + 0xBC) == 1758240 && b.be32(kStateTable + 0xC0) == 1406592);
  CHECK(b.be32(kStateTable + 0xC4) == 0);
  // The SPLL table: entry i for i x 512.
  CHECK(b.be32(kSpllTable) == (2u << 25) && b.be32(kSpllTable + 0x400) == 0);
  CHECK(b.be32(kSpllTable + 4 * 100) == (315392u | (2u << 25)));
  const uint32_t fb255 = ni_spll_feedback_divider(255 * 512, 1, 2, kRef);
  CHECK(b.be32(kSpllTable + 4 * 255) == (((fb255 & ~0x1FFFu) >> 1) | (2u << 25)));
  // The MC register table.
  CHECK(b.byte(kMcTable) == 6 && b.be32(kMcTable + 0x84) == 0x1000 && b.be32(kMcTable + 0x84 + 256) == 0x1000);
  // The CAC table and the hardware CAC manager.
  const pt::CacWeights& w = pt::kCaymanCacWeightsXt;
  CHECK(b.be32(kCacTable + 0x10) == 10 * 4884 * 4 && b.be32(kCacTable + 0x10 + 4 * 15) == 40 * 4884 * 4);
  CHECK(b.byte(kCacTable + 0x429) == w.mc_write_weight && b.byte(kCacTable + 0x42A) == w.mc_read_weight);
  CHECK(b.byte(kCacTable + 0x436) == w.l2_lta_window_size && b.byte(kCacTable + 0x478) == w.lts_truncate);
  const uint32_t cac_ctrl = static_cast<uint32_t>(m.peek(ni::kCgCacCtrl));
  CHECK(ni::kCgCacCtrl_TidCnt.take(cac_ctrl) == w.tid_cnt && ni::kCgCacCtrl_TidUnit.take(cac_ctrl) == w.tid_unit);
  CHECK(b.gpu.cg.get(ni::kCgCacRegion1Weight0) == (ni::kCgCacRegion1Weight0_WeightTcpSig0.place(w.weight_tcp_sig0) |
                                                     ni::kCgCacRegion1Weight0_WeightTcpSig1.place(w.weight_tcp_sig1) |
                                                     ni::kCgCacRegion1Weight0_WeightTaSig.place(w.weight_ta_sig)));
  CHECK(b.gpu.cg.get(ni::kCgCacRegion5Weight1) == ni::kCgCacRegion5Weight1_WeightSqGpr.place(w.weight_sq_gpr));
  CHECK(b.gpu.cg.get(ni::kCgCacRegion4Weight3) ==
        (ni::kCgCacRegion4Weight3_WeightDcSig3.place(w.weight_dc_sig3) | ni::kCgCacRegion4Weight3_WeightUvdSig0.place(w.weight_uvd_sig0) |
         ni::kCgCacRegion4Weight3_WeightUvdSig1.place(w.weight_uvd_sig1) | ni::kCgCacRegion4Weight3_WeightSpare0.place(w.weight_spare0) |
         ni::kCgCacRegion4Weight3_WeightSpare1.place(w.weight_spare1)));
  const uint32_t sq = static_cast<uint32_t>(m.peek(ni::kSqCacThreshold));
  CHECK(ni::kSqCacThreshold_Vsp.take(sq) == w.vsp && ni::kSqCacThreshold_Vsp0.take(sq) == w.vsp0 && ni::kSqCacThreshold_Gpr.take(sq) == w.gpr);
  CHECK(m.peek(ni::kMcCgConfig) == (0xFu | (0x9D4u << 6)));
  CHECK(m.peek(ni::kMcCgDataport) == ((w.mc_read_weight << 1) | (w.mc_write_weight << 7) | (1u << 13)));
  // Soft registers.
  CHECK(b.sram_model.word(kSoftRegs + sl::kNiSmcSoftRegisterMvddChgTime) == 1);
  CHECK(b.sram_model.word(kSoftRegs + sl::kNiSmcSoftRegisterDelayVreg) == 2531);
  CHECK(b.sram_model.word(kSoftRegs + sl::kNiSmcSoftRegisterDelayBbias) == 1687);
  CHECK(b.sram_model.word(kSoftRegs + sl::kNiSmcSoftRegisterDelayAcpi) == 25312);
  CHECK(b.sram_model.word(kSoftRegs + sl::kNiSmcSoftRegisterMclkChgTimeout) == 168750);
  CHECK(b.sram_model.word(kSoftRegs + sl::kNiSmcSoftRegisterMcBlockDelay) == 0xAA);
  CHECK(b.sram_model.word(kSoftRegs + sl::kNiSmcSoftRegisterMclkSwitchLim) == 12420);
  CHECK(b.sram_model.word(kSoftRegs + sl::kNiSmcSoftRegisterSeqIndex) == 1);
  // Power management on, the order of the steps.
  CHECK(eg::kGeneralPwrmgt_GlobalPwrmgtEn.take(static_cast<uint32_t>(m.peek(eg::kGeneralPwrmgt))));
  CHECK(eg::kGeneralPwrmgt_EnableGen2pcie.take(static_cast<uint32_t>(m.peek(eg::kGeneralPwrmgt))));
  CHECK(!eg::kSclkPwrmgtCntl_SclkPwrmgtOff.take(static_cast<uint32_t>(m.peek(eg::kSclkPwrmgtCntl))));
  CHECK(!eg::kMclkPwrmgtCntl_MpllPwrmgtOff.take(static_cast<uint32_t>(m.peek(eg::kMclkPwrmgtCntl))));
  CHECK((m.peek(defs::kSmcIo) & (defs::kSmcIoClkEn | defs::kSmcIoRstN)) == (defs::kSmcIoClkEn | defs::kSmcIoRstN));
  const size_t arb = b.first_write(ni::kMcArbCg, 0xFF, cy_dpm::kArbF1);
  const size_t cfg = b.first_write(ni::kMcCgConfig, ~0ull, 0xFu | (0x9D4u << 6));
  const size_t nodisp = b.first_write(defs::kSmcMsg, 0xFF, kMsgNoDisplay);
  const size_t global = b.first_write(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_GlobalPwrmgtEn.mask(), eg::kGeneralPwrmgt_GlobalPwrmgtEn.mask());
  CHECK(arb < cfg && cfg < nodisp && nodisp < global && global != SIZE_MAX);
  CHECK(psp != dsp);
  // Late enable: the internal sensor's range and EnableThermalInterrupt.
  b.clear_messages();
  CHECK(b.dpm.late_enable() == NiDpmStatus::Ok);
  const uint32_t ti = static_cast<uint32_t>(m.peek(r7::kCgThermalInt));
  CHECK(r7::kCgThermalInt_DigThermInthMask.take(ti) == 120 && r7::kCgThermalInt_DigThermIntlMask.take(ti) == 90);
  CHECK(b.messages_copy() == std::vector<uint8_t>{kMsgThermal});
  // A second enable is refused.
  CHECK(b.dpm.enable(b.fw.firmware, Board::boot()) == NiDpmStatus::AlreadyEnabled);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// State changes.

void state_change() {
  Board b;
  CHECK(b.enable() == NiDpmStatus::Ok);
  b.clear_messages();
  const NiState perf = Board::performance();
  CHECK(b.dpm.set_state(perf) == NiDpmStatus::Ok);
  const std::vector<uint8_t> want = {kMsgNoForced,  kMsgEnabledLevels, kMsgPcOff,   kMsgHalt, kMsgResume,    kMsgSwitch,
                                     kMsgCollect,   kMsgLtaOn,         kMsgEnableCac, kMsgPcOn, kMsgNoForced, kMsgEnabledLevels,
                                     kMsgHalt,      kMsgResume,        kMsgSwitch};
  CHECK(b.messages_copy() == want);
  CHECK(b.params_copy()[1] == 1 && b.params_copy()[11] == 1);
  CHECK(b.dpm.power_containment_active() && b.dpm.cac_active());
  // The driver state.
  CHECK(b.byte(kStateTable + 0x290) == 1 && b.byte(kStateTable + 0x291) == 3);
  const UAndP low = calculate_u_and_p(cy_dpm::kSampleInterval, kRef, 16), high = calculate_u_and_p(cy_dpm::kHighSampleInterval, kRef, 16);
  const uint32_t dsp = r7::kCgBsp_BspMask.place(low.p) | r7::kCgBsp_BsuMask.place(low.u);
  const uint32_t psp = r7::kCgBsp_BspMask.place(high.p) | r7::kCgBsp_BsuMask.place(high.u);
  uint32_t at[ni_dpm::kMaxLevels];
  CHECK(ni_thresholds(perf, low.p, high.p, false, true, at));
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t l = driver_level(i);
    CHECK(b.byte(l + 0x73) == 3 + i && b.byte(l + 1) == 2 + i && b.be32(l + 0x08) == at[i]);
    CHECK(b.be32(l + 0x0C) == (i < 2 ? dsp : psp));
    CHECK(b.byte(l + 2) == (i < 2 ? 0 : 1));   // watermark: low below the top engine clock
    CHECK(b.byte(l + 3) == (i == 0 ? 0 : 1));  // gen 2 on the gen-2 levels
    CHECK(b.be32(l + 0x28) == perf.levels[i].sclk_10khz && b.be32(l + 0x58) == perf.levels[i].mclk_10khz);
  }
  CHECK(b.byte(driver_level(0) + 6) == 0x18 && b.byte(driver_level(0) + 7) == 0);
  CHECK(b.byte(driver_level(1) + 6) == 6 && b.byte(driver_level(1) + 7) == 7);
  CHECK(b.byte(driver_level(2) + 6) == 12 && b.byte(driver_level(2) + 7) == 7);
  CHECK((b.be32(driver_level(0) + 0x2C + 0x1C) & 0xFF00u) == 0xFF00u);   // strobe level: DLL on from MISC5
  CHECK(b.be16(driver_level(1) + 0x5C) == 1100 && b.be16(driver_level(1) + 0x68) == 1105 && b.be16(driver_level(2) + 0x68) == 1155);
  CHECK(b.byte(driver_level(2) + 0x84) == 134 && b.byte(driver_level(1) + 0x84) == 0 && b.byte(driver_level(1) + 0x89) == 10);
  CHECK(b.byte(driver_level(0) + 0x72) == sl::kPpsmcStateflagPowerboost && b.byte(driver_level(1) + 0x72) == sl::kPpsmcStateflagPowerboost);
  CHECK(b.byte(driver_level(2) + 0x72) == 0);
  CHECK(b.be32(driver_level(0) + 0x74) == 0x3FFF3FFF && b.be32(driver_level(1) + 0x74) == ((0x3FFFu << 16) | 0x12));
  // The SPLL values of a level: 16834 in the feedback divider.
  CHECK(eg::kCgSpllFuncCntl3_SpllFbDiv.take(b.be32(driver_level(2) + 0x10 + 8)) == 1059918);
  // Boost 74 for near 90 (V_med 1105, V_high 1155), scaled; the soft registers.
  CHECK(b.be32(kStateTable + 0xC4) == 74u * 4884 * 4);
  CHECK(b.sram_model.word(kSoftRegs + sl::kNiSmcSoftRegisterWatermarkThreshold) == 85000 / 512);
  CHECK(b.sram_model.word(kSoftRegs + sl::kNiSmcSoftRegisterUvdEnabled) == 0);
  // MC register sets 2.. and arbiter sets 3..
  CHECK(b.be32(kMcTable + 0x84 + 2 * 128) == 0x1000 && b.be32(kMcTable + 0x84 + 3 * 128) == 0x1002 && b.be32(kMcTable + 0x84 + 4 * 128) == 0x1002);
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t set = kArbTable + 4 + 12 * (3 + i);
    CHECK(b.be32(set) == (perf.levels[i].sclk_10khz ^ 0x5A5A0000) && b.be32(set + 4) == (perf.levels[i].mclk_10khz ^ 0x00A5A500));
  }
  CHECK(b.dpm.current().count == 3 && b.dpm.table().driver.count == 3);
  CHECK(b.uvd.calls.empty());   // the UVD clocks did not change
  // A UVD state: clocks first (the top engine clock drops), no power containment and no CAC after, uvd_enabled 1, MaxPS 0.
  b.clear_messages();
  const NiState uvd = Board::uvd_state();
  CHECK(b.dpm.set_state(uvd) == NiDpmStatus::Ok);
  CHECK(b.uvd.calls.size() == 1 && b.uvd.calls[0] == std::make_pair(53300u, 40000u));
  const std::vector<uint8_t> want_uvd = {kMsgNoForced, kMsgEnabledLevels, kMsgPcOff, kMsgDisableCac, kMsgLtaOff, kMsgHalt, kMsgResume,
                                         kMsgSwitch, kMsgNoForced, kMsgEnabledLevels, kMsgHalt, kMsgResume, kMsgSwitch};
  CHECK(b.messages_copy() == want_uvd);
  CHECK(!b.dpm.power_containment_active() && !b.dpm.cac_active());
  CHECK(b.sram_model.word(kSoftRegs + sl::kNiSmcSoftRegisterUvdEnabled) == 1);
  CHECK(b.byte(driver_level(1) + 0x84) == 0 && b.byte(kStateTable + 0x291) == 2);
  uint32_t at_uvd[ni_dpm::kMaxLevels];
  CHECK(ni_thresholds(uvd, low.p, high.p, true, true, at_uvd) && b.be32(driver_level(1) + 0x08) == at_uvd[1]);
  // Back up: the clocks change after the switch.
  b.clear_messages();
  CHECK(b.dpm.set_state(perf) == NiDpmStatus::Ok);
  CHECK(b.uvd.calls.size() == 2 && b.uvd.calls[1] == std::make_pair(0u, 0u));
  // Forcing.
  b.clear_messages();
  CHECK(b.dpm.force_level(CyForcedLevel::High) == NiDpmStatus::Ok);
  CHECK(b.dpm.force_level(CyForcedLevel::Low) == NiDpmStatus::Ok);
  CHECK(b.dpm.force_level(CyForcedLevel::Auto) == NiDpmStatus::Ok);
  CHECK(b.messages_copy() == (std::vector<uint8_t>{kMsgEnabledLevels, kMsgForcedLevels, kMsgForcedLevels, kMsgEnabledLevels,
                                                   kMsgForcedLevels, kMsgEnabledLevels}));
  CHECK(b.params_copy() == (std::vector<uint32_t>{0, 1, 0, 1, 0, 0}));
  // Display change.
  b.clear_messages();
  b.gpu.mmio.poke(eg::kDccgDispSlowSelectReg, 0);
  CHECK(b.dpm.display_changed(0x4) == NiDpmStatus::Ok);
  const uint32_t gap = static_cast<uint32_t>(b.gpu.mmio.peek(eg::kCgDisplayGapCntl));
  CHECK(eg::kCgDisplayGapCntl_Disp1Gap.take(gap) == 0 && eg::kCgDisplayGapCntl_Disp2Gap.take(gap) == 3);
  CHECK(eg::kDccgDispSlowSelectReg_DccgDisp1SlowSelect.take(static_cast<uint32_t>(b.gpu.mmio.peek(eg::kDccgDispSlowSelectReg))) == 2);
  CHECK(b.dpm.display_changed(0) == NiDpmStatus::Ok);
  CHECK(b.messages_copy() == (std::vector<uint8_t>{kMsgHasDisplay, kMsgNoDisplay}));
  // Disable: ResetToDefaults, the SMC stopped, the arbiter back on F0 from the set the table names.
  b.clear_messages();
  b.gpu.mmio.poke(kTiming1, 0xF1F1);
  b.dpm.disable();
  CHECK(!b.dpm.enabled());
  const std::vector<uint8_t> off = b.messages_copy();
  CHECK(!off.empty() && off.back() == kMsgReset);
  CHECK(std::find(off.begin(), off.end(), kMsgPcOff) != off.end() && std::find(off.begin(), off.end(), kMsgDisableCac) != off.end());
  CHECK((b.gpu.mmio.peek(defs::kSmcIo) & defs::kSmcIoRstN) == 0);
  CHECK((b.gpu.mmio.peek(ni::kMcArbCg) & 0xFF) == cy_dpm::kArbF0 && b.gpu.mmio.peek(kTiming) == 0xF1F1);
  CHECK(!eg::kGeneralPwrmgt_GlobalPwrmgtEn.take(static_cast<uint32_t>(b.gpu.mmio.peek(eg::kGeneralPwrmgt))));
  CHECK(!eg::kGeneralPwrmgt_EnableGen2pcie.take(static_cast<uint32_t>(b.gpu.mmio.peek(eg::kGeneralPwrmgt))));
  CHECK(b.dpm.set_state(perf) == NiDpmStatus::NotEnabled && b.dpm.force_level(CyForcedLevel::High) == NiDpmStatus::NotEnabled);
  CHECK(b.dpm.display_changed(1) == NiDpmStatus::NotEnabled && b.dpm.late_enable() == NiDpmStatus::NotEnabled);
  // Enabled again after the disable.
  CHECK(b.dpm.enable(b.fw.firmware, Board::boot()) == NiDpmStatus::Ok);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Failure paths.

void failures() {
  {
    Board b;
    CHECK(b.dpm.enable(b.fw.firmware, Board::boot()) == NiDpmStatus::NotSetUp);
  }
  {
    Board b(kCypress);
    b.dpm.setup(b.board(), nullptr);
    CHECK(b.dpm.enable(b.fw.firmware, Board::boot()) == NiDpmStatus::NotCayman);
  }
  {
    Board b;
    NiBoard nb = b.board();
    nb.base.vddc_control = false;
    CHECK(b.enable(nb) == NiDpmStatus::BadVoltageTable);
    nb = b.board();
    nb.base.vddci.count = 0;
    CHECK(b.enable(nb) == NiDpmStatus::BadVoltageTable);
  }
  {
    Board b;
    b.dpm.setup(b.board(), nullptr);
    NiState empty;
    CHECK(b.dpm.enable(b.fw.firmware, empty) == NiDpmStatus::BadState);
    NiState high = Board::boot();
    high.levels[0].vddc = 1200;   // above the table
    CHECK(b.dpm.enable(b.fw.firmware, high) == NiDpmStatus::BadState);
    CHECK(!b.dpm.enabled() && (b.gpu.mmio.peek(defs::kSmcIo) & defs::kSmcIoRstN) == 0);   // the SMC was stopped again
  }
  {
    Board b(kCaymanXt, 0);   // no SPLL table in the header
    CHECK(b.enable() == NiDpmStatus::NoTables);
  }
  {
    Board b;
    b.atom.fail_engine = true;
    CHECK(b.enable() == NiDpmStatus::SpllTable);
  }
  {
    Board b;
    b.refuse.insert(kMsgNoDisplay);
    CHECK(b.enable() == NiDpmStatus::SmcFailed && !b.dpm.enabled());
  }
  {
    Board b;
    NiBoard nb = b.board();
    nb.tdp_adjustment = 21;
    CHECK(b.enable(nb) == NiDpmStatus::BadTdp);
  }
  {
    // No leakage table: CAC and power containment off, the enable goes on; no CAC messages on a switch.
    Board b;
    NiBoard nb = b.board();
    nb.leakage.count = 0;
    CHECK(b.enable(nb) == NiDpmStatus::Ok && !b.dpm.cac() && !b.dpm.power_containment() && b.dpm.sq_ramping());
    b.clear_messages();
    CHECK(b.dpm.set_state(Board::performance()) == NiDpmStatus::Ok);
    CHECK(b.messages_copy() == (std::vector<uint8_t>{kMsgNoForced, kMsgEnabledLevels, kMsgHalt, kMsgResume, kMsgSwitch, kMsgNoForced,
                                                     kMsgEnabledLevels, kMsgHalt, kMsgResume, kMsgSwitch}));
    // Without power containment the watermark is low on the first two levels only.
    CHECK(b.byte(driver_level(1) + 2) == 0 && b.byte(driver_level(2) + 2) == 1 && b.byte(driver_level(2) + 0x84) == 0);
  }
  {
    // No VBIOS memory-clock table: no dynamic AC timing (AC index 0 everywhere).
    Board b;
    NiBoard nb = b.board();
    nb.vbios_mc = nullptr;
    CHECK(b.enable(nb) == NiDpmStatus::Ok && !b.dpm.dynamic_ac_timing());
    CHECK(b.dpm.set_state(Board::performance()) == NiDpmStatus::Ok && b.byte(driver_level(2) + 1) == 0);
    CHECK(b.byte(kStateTable + 0x160 + 4 + 1) == 0);
  }
  {
    // A board whose weight set turns power containment off.
    Board b;
    NiBoard nb = b.board();
    nb.allow_power_containment = false;
    CHECK(b.enable(nb) == NiDpmStatus::Ok && !b.dpm.cac() && !b.dpm.power_containment() && !b.dpm.sq_ramping());
    CHECK(b.dpm.set_state(Board::performance()) == NiDpmStatus::Ok && b.be32(driver_level(2) + 0x74) == 0x3FFF3FFF);
  }
  {
    // EnableCac refused: the switch reports the failure; the long-term average refused only turns it off.
    Board b;
    CHECK(b.enable() == NiDpmStatus::Ok);
    b.refuse.insert(kMsgLtaOn);
    CHECK(b.dpm.set_state(Board::performance()) == NiDpmStatus::Ok && b.dpm.cac_active());
    b.refuse.insert(kMsgEnableCac);
    CHECK(b.dpm.set_state(Board::performance()) == NiDpmStatus::SmcFailed && !b.dpm.cac_active());
  }
  {
    Board b;
    CHECK(b.enable() == NiDpmStatus::Ok);
    b.refuse.insert(kMsgPcOn);
    CHECK(b.dpm.set_state(Board::performance()) == NiDpmStatus::SmcFailed && !b.dpm.power_containment_active());
  }
  {
    Board b;
    CHECK(b.enable() == NiDpmStatus::Ok);
    b.refuse.insert(kMsgHalt);
    CHECK(b.dpm.set_state(Board::performance()) == NiDpmStatus::SmcFailed);
    b.refuse.erase(kMsgHalt);
    b.stays_busy = true;
    CHECK(b.dpm.set_state(Board::performance()) == NiDpmStatus::SmcBusy);
    b.stays_busy = false;
    b.refuse.insert(kMsgForcedLevels);
    CHECK(b.dpm.force_level(CyForcedLevel::Low) == NiDpmStatus::SmcFailed);
    b.refuse.insert(kMsgHasDisplay);
    CHECK(b.dpm.display_changed(1) == NiDpmStatus::SmcFailed);
  }
  {
    // States the table cannot hold leave the running state alone: nothing is sent.
    Board b;
    CHECK(b.enable() == NiDpmStatus::Ok);
    b.clear_messages();
    NiState big;
    big.count = 17;
    CHECK(b.dpm.set_state(big) == NiDpmStatus::BadState);
    NiState zero = Board::performance();
    zero.levels[1].mclk_10khz = 0;
    CHECK(b.dpm.set_state(zero) == NiDpmStatus::BadState);
    NiState volt = Board::performance();
    volt.levels[2].vddc = 1300;
    CHECK(b.dpm.set_state(volt) == NiDpmStatus::BadState);
    NiState nine;
    nine.count = 9;
    for (uint32_t i = 0; i < 9; ++i) nine.levels[i] = {15000 + 5000 * i, 30000, 1000, 1000, 0};
    CHECK(b.dpm.set_state(nine) == NiDpmStatus::BadState);
    b.atom.fail_memory = true;
    CHECK(b.dpm.set_state(Board::performance()) == NiDpmStatus::NoDivider);
    CHECK(b.messages_copy().empty() && b.dpm.current().count == 1);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Several threads on one DPM.

void threads() {
  Board b;
  CHECK(b.enable() == NiDpmStatus::Ok);
  std::vector<std::thread> pool;
  std::atomic<int> errors{0};
  for (int t = 0; t < 4; ++t) {
    pool.emplace_back([&, t] {
      for (int i = 0; i < 20; ++i) {
        NiDpmStatus s = NiDpmStatus::Ok;
        switch ((t + i) % 4) {
          case 0: s = b.dpm.set_state(Board::performance()); break;
          case 1: s = b.dpm.force_level(CyForcedLevel::Auto); break;
          case 2: s = b.dpm.display_changed(1u << (i % 3)); break;
          default: {
            const NiSmcStateTable table = b.dpm.table();
            if (table.initial.sclk != 15700) ++errors;
            (void)b.dpm.current();
            (void)b.dpm.scaling_factor();
          }
        }
        if (s != NiDpmStatus::Ok) ++errors;
      }
    });
  }
  for (std::thread& th : pool) th.join();
  CHECK(errors.load() == 0);
  CHECK(b.sram_model.bad_accesses() == 0 && b.dpm.enabled());
}

}  // namespace

int main() {
  rules();
  leakage_tables();
  images();
  mc_table();
  enable_order();
  state_change();
  failures();
  threads();
  if (g_failed == 0) printf("AmdEvergreenCaymanDpmTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
