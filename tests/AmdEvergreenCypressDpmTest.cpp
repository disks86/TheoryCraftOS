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

// The Cypress DPM of docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7 (on the RV770 DPM of R600R700.Dpm.md section 7) against a
// register model of a Cypress board: the level rules written here again from the documents (frequency ratio, strobe mode, IBIAS, DLL
// speed, reference divider decoding, burst time, refresh rate, xclk, thresholds, voltage lookup), the byte images of the state table
// and the MC register table at the offsets of the Dpm companion, the enable order (SMC firmware, tables, response times, start,
// NoDisplay, SCLK/MCLK control, GLOBAL_PWRMGT_EN, clock gating) as an ordered write log, the state change (messages, driver state, MC
// register sets, memory timing, UVD), forcing, the display change, late enable, disable, and the failure paths (not set up, not an
// Evergreen chip, DPM already on, no divider, a voltage the table cannot hold, NoDisplay refused, SMC that does not stop, a table past
// the SRAM, AC timing failure turning dynamic AC timing off). Also VRAM_Info 1.4 with truncation and bit flips, the board from the BIOS
// and the PowerPlay states, and several threads on one DPM.
#include <stdint.h>
#include <stdio.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <set>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdEvergreenFirmware.hpp"
#include "FakeAmdEvergreenGpu.hpp"
#include "FakeAmdEvergreenSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressAtom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenBtcDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMicrocode.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRv7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTrinityDpm.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenFirmwareFiles;
using drivertest::FakeAmdEvergreenGpu;
using drivertest::FakeIndexPair;
namespace eg = reg::eg;
namespace r7 = reg::r7;
namespace sl = smc_layout;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kCypress = 0x6898, kJuniper = 0x68B8, kCedar = 0x68E0, kTurks = 0x6758, kLombok = 0x6840, kBarts = 0x6738, kCayman = 0x6718;
constexpr uint8_t kMsgEnableUlv = 0x62, kMsgDisableUlv = 0x63;
constexpr uint32_t kRef = 2700;   // 27 MHz engine and memory references
constexpr uint32_t kStateTable = 0x6400, kSoftRegs = 0x6A00, kMcTable = 0x6C00;
constexpr uint8_t kMsgHalt = 0x10, kMsgResume = 0x11, kMsgZeroLevels = 0x13, kMsgTwoLevels = 0x15, kMsgThermal = 0x16, kMsgSwitch = 0x20,
                  kMsgNoForced = 0x41, kMsgForceHigh = 0x42, kMsgNoDisplay = 0x5D, kMsgHasDisplay = 0x5E;
constexpr uint32_t kMcArbDramTiming = 0x2774, kMcArbDramTiming2 = 0x2778;
constexpr uint32_t kTiming1 = 0x27F0, kTiming2 = 0x27F4, kTiming3 = 0x27F8, kTiming21 = 0x27FC, kTiming22 = 0x2800, kTiming23 = 0x2804;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

// The SMC firmware of the chip with the three table locations in its header (bytes 8, 12 and 0x20 of the image, SRAM 0x108 ...).
struct Firmware {
  explicit Firmware(const AmdEvergreenChip& c, uint32_t state_table = kStateTable) : files(c), firmware(allocator) {
    std::vector<uint8_t>* smc = files.file(c.firmware_name(FirmwareImage::Smc));
    CHECK(smc != nullptr);
    auto put = [&](uint32_t at, uint32_t v) {
      (*smc)[at] = 0, (*smc)[at + 1] = 0, (*smc)[at + 2] = static_cast<uint8_t>(v >> 8), (*smc)[at + 3] = static_cast<uint8_t>(v);
    };
    put(0x08, kSoftRegs);
    put(0x0C, state_table);
    put(0x20, kMcTable);
    auto source = files.source();
    CHECK(firmware.load(source, c) == FirmwareError::None);
  }
  FakeAmdEvergreenFirmwareFiles files;
  drivertest::DmaArena allocator{16ull << 20};
  AmdEvergreenFirmware firmware;
};

// The ATOM side as the VBIOS would answer: fixed dividers, the AC timings of each range written into the MC sequencer registers (the
// registers listed in `varying` change with the range), DRAM timings into MC_ARB_DRAM_TIMING / _2.
class FakeCypressAtom final : public IAmdEvergreenCypressAtom {
 public:
  explicit FakeCypressAtom(drivertest::RegisterModel& mmio) : mmio_(mmio) {}
  bool engine_dividers(uint32_t sclk, CyDividers* out) override {
    std::lock_guard<std::mutex> g(mutex);
    *out = CyDividers();
    if (fail_engine) return false;
    out->ref_div = 0, out->post_div = 2, out->enable_post_div = true;
    return true;
  }
  bool memory_dividers(uint32_t mclk, bool strobe, CyDividers* out) override {
    std::lock_guard<std::mutex> g(mutex);
    strobes.push_back(strobe);
    *out = CyDividers();
    if (fail_memory) return false;
    out->ref_div = memory_ref_div, out->post_div = 3, out->whole_fb_div = mclk / 2500, out->frac_fb_div = 3, out->vco_mode = mclk >= 100000;
    return true;
  }
  bool engine_spread(uint32_t vco, CySpread* out) override {
    std::lock_guard<std::mutex> g(mutex);
    engine_vcos.push_back(vco);
    if (!spread) return false;
    out->percentage = 50, out->rate = 30;
    return true;
  }
  bool memory_spread(uint32_t vco, CySpread* out) override {
    std::lock_guard<std::mutex> g(mutex);
    if (!spread) return false;
    out->percentage = 40, out->rate = 25;
    return true;
  }
  bool set_engine_dram_timings(uint32_t sclk, uint32_t mclk) override {
    {
      std::lock_guard<std::mutex> g(mutex);
      dram_calls.push_back({sclk, mclk});
    }
    mmio_.write32(kMcArbDramTiming, sclk ^ 0x5A5A0000);
    mmio_.write32(kMcArbDramTiming2, mclk ^ 0x00A5A500);
    return true;
  }
  bool set_ac_timing(uint32_t mclk) override {
    {
      std::lock_guard<std::mutex> g(mutex);
      ac_calls.push_back(mclk);
      if (fail_ac) return false;
    }
    mmio_.write32(eg::kMcSeqRasTiming, 0x1000 + mclk / 1000);
    mmio_.write32(eg::kMcSeqCasTiming, 0x2000 + mclk / 1000);
    mmio_.write32(eg::kMcSeqMisc1, 0x77);   // the same in every range: not uploaded
    mmio_.write32(eg::kMcSeqMisc3, 0x3000 + mclk / 1000);
    return true;
  }

  std::mutex mutex;
  bool fail_engine = false, fail_memory = false, fail_ac = false, spread = false;
  uint32_t memory_ref_div = 0;
  std::vector<bool> strobes;
  std::vector<uint32_t> engine_vcos, ac_calls;
  std::vector<std::pair<uint32_t, uint32_t>> dram_calls;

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

// A Cypress (or another Evergreen) board: GDDR5, a gen-2 capable link that booted in gen 1, the clock registers, the MC sequencer
// handshakes (CG_SEQ_RESP follows CG_SEQ_REQ; S1 sets PMG_PWRSTATE, S0 clears it), the SMC mailbox (every message answered 1 unless
// listed in `refuse`; Halt sets SMC_IO stop mode unless `stays_busy`, Resume clears it), the SMC SRAM.
struct Board {
  explicit Board(uint16_t device = kCypress, uint32_t state_table = kStateTable)
      : c(chip(device)),
        fw(c, state_table),
        gpu(c),
        port(gpu.mmio, 0x38, 0x3C),
        sram_model(gpu.mmio, c.smc_sram_bytes()),
        sram(gpu.mmio, c.smc_sram_bytes()),
        smc(gpu.hw, sram),
        atom(gpu.mmio),
        dpm(gpu.hw, smc, sram, atom) {
    drivertest::RegisterModel& m = gpu.mmio;
    m.poke(eg::kCgSpllFuncCntl, 0x01000000);
    m.poke(eg::kCgSpllFuncCntl2, 0x00000005);
    m.poke(eg::kCgSpllFuncCntl3, 0x00000000);
    m.poke(eg::kMpllAdFuncCntl, 0x80000000);
    m.poke(eg::kMpllDqFuncCntl, 0x80000000);
    m.poke(eg::kMclkPwrmgtCntl, 0x0000FF00 | eg::kMclkPwrmgtCntl_MpllPwrmgtOff.mask());
    m.poke(eg::kSclkPwrmgtCntl, eg::kSclkPwrmgtCntl_SclkPwrmgtOff.mask());
    m.poke(r7::kMcSeqMisc0, 0x50000000);   // GDDR5
    m.poke(eg::kMcSeqMisc5, 0x2);          // DLL on in the strobe range
    m.poke(r7::kMcArbRamcfg, 2u << 3);     // NOOFROWS 2: 4096 rows
    m.poke(kMcArbDramTiming, 0xB007);
    m.poke(kMcArbDramTiming2, 0xB008);
    port.set(eg::kPcieLcSpeedCntl, eg::kPcieLcSpeedCntl_LcOtherSideEverSentGen2.mask() | eg::kPcieLcSpeedCntl_LcOtherSideSupportsGen2.mask());
    m.define(eg::kMcSeqCg).on_write([this](uint64_t v) {
      const uint32_t req = static_cast<uint32_t>(v) & 0xFF;
      gpu.mmio.poke(eg::kMcSeqCg, (v & ~0xFF00ull) | (uint64_t{req} << 8));
      if (req == cy_dpm::kSeqDramconfS1) gpu.mmio.poke_bits(eg::kMcSeqStatusM, 1u << 16);
      if (req == cy_dpm::kSeqDramconfS0) gpu.mmio.poke_bits(eg::kMcSeqStatusM, 0, 1u << 16);
    });
    m.define(defs::kSmcMsg).on_write([this](uint64_t v) {
      const uint8_t msg = static_cast<uint8_t>(v);
      bool refused;
      {
        std::lock_guard<std::mutex> g(mutex);
        messages.push_back(msg);
        refused = refuse.count(msg) != 0;
      }
      if (msg == kMsgHalt && !stays_busy) gpu.mmio.poke_bits(defs::kSmcIo, defs::kSmcIoStopMode);
      if (msg == kMsgResume) gpu.mmio.poke_bits(defs::kSmcIo, 0, defs::kSmcIoStopMode);
      gpu.mmio.poke(defs::kSmcMsg, (v & 0xFFFF00FF) | (refused ? 0xFF00u : 0x0100u));
    });
  }

  CyBoard board() const {
    CyBoard b;
    b.spll_reference_10khz = kRef;
    b.mpll_reference_10khz = kRef;
    b.vddc_control = true;
    b.vddc.count = 4;
    b.vddc.mask_low = 0x3;
    const uint16_t mv[4] = {900, 1000, 1100, 1150};
    for (uint32_t i = 0; i < 4; ++i) b.vddc.entries[i] = {mv[i], i};
    b.vddci_control = true;
    b.vddci.count = 2;
    b.vddci.mask_low = 0xC;
    b.vddci.entries[0] = {1000, 0x4};
    b.vddci.entries[1] = {1100, 0x8};
    b.memory_info = true;
    b.memory_type = 0x50;
    b.thermal_controller = power_state::kThermalEvergreen;
    b.platform_caps = power_state::kPlatformHardwareDc | power_state::kPlatformStepVddc | power_state::kPlatformBackbias;
    b.voltage_response_us = 1500;
    b.backbias_response_us = 0;   // the 1000 us default
    b.acpi_vddc = 900;
    b.acpi_pcie_gen2 = false;
    b.min_vddc = 900;
    b.max_vddc = 1150;
    b.mclk_range_count = 3;
    b.mclk_ranges[0] = 40000, b.mclk_ranges[1] = 80000, b.mclk_ranges[2] = 125000;
    return b;
  }
  static CyState boot() {
    CyState s;
    for (CyLevel& l : s.levels) l = {15700, 30000, 1000, 1000, 0};
    return s;
  }
  static CyState performance() {
    CyState s;
    s.levels[0] = {15700, 30000, 950, 1000, 0};
    s.levels[1] = {45000, 90000, 1050, 1000, power_state::kFlagPcieGen2};
    s.levels[2] = {85000, 120000, 1150, 1100, power_state::kFlagPcieGen2};
    s.vclk_10khz = 53000, s.dclk_10khz = 40000;
    return s;
  }
  CyDpmStatus enable() {
    dpm.setup(board(), &uvd);
    return dpm.enable(fw.firmware, boot());
  }
  std::vector<uint8_t> messages_copy() {
    std::lock_guard<std::mutex> g(mutex);
    return messages;
  }
  void clear_messages() {
    std::lock_guard<std::mutex> g(mutex);
    messages.clear();
  }
  // Bytes of the SMC SRAM (each word holds four bytes big-endian).
  uint8_t byte(uint32_t address) { return static_cast<uint8_t>(sram_model.word(address & ~3u) >> (8 * (3 - (address & 3)))); }
  uint16_t be16(uint32_t a) { return static_cast<uint16_t>((byte(a) << 8) | byte(a + 1)); }
  uint32_t be32(uint32_t a) { return (uint32_t{be16(a)} << 16) | be16(a + 2); }
  // The first write of `value & mask` to `offset` in the log; SIZE_MAX when there is none.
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
  FakeCypressAtom atom;
  FakeUvd uvd;
  AmdEvergreenCypressDpm dpm;
  std::mutex mutex;
  std::vector<uint8_t> messages;
  std::set<uint8_t> refuse;
  bool stays_busy = false;
};

// SMC addresses of a level of a software state.
uint32_t level_at(uint32_t state, uint32_t level) { return state + sl::rv770_smc_swstate::kLevels + level * sl::rv770_smc_hw_performance_level::kSize; }
namespace pl = sl::rv770_smc_hw_performance_level;

// ---------------------------------------------------------------------------------------------------------------------------------
// The rules, written again from the documents.

void rules() {
  // Frequency ratio (strobe: < 100 MHz 0, > 475 MHz 15, else (m - 100 MHz) / 25 MHz; non-strobe pre-Barts 400 .. 1150 MHz in 50 MHz
  // steps from 400, Barts and later 650 .. 1350 from 600).
  CHECK(cy_mclk_frequency_ratio(false, 9999, true) == 0 && cy_mclk_frequency_ratio(false, 47501, true) == 0xF);
  CHECK(cy_mclk_frequency_ratio(false, 30000, true) == 8 && cy_mclk_frequency_ratio(false, 47500, true) == 15);
  CHECK(cy_mclk_frequency_ratio(false, 39999, false) == 0 && cy_mclk_frequency_ratio(false, 90000, false) == 10);
  CHECK(cy_mclk_frequency_ratio(false, 115001, false) == 0xF && cy_mclk_frequency_ratio(false, 115000, false) == 15);
  CHECK(cy_mclk_frequency_ratio(true, 64999, false) == 0 && cy_mclk_frequency_ratio(true, 90000, false) == 6);
  CHECK(cy_mclk_frequency_ratio(true, 135001, false) == 0xF);
  // Strobe mode byte: GDDR5 only; at or below 400 MHz strobe | ratio.
  CHECK(cy_strobe_mode(false, false, 30000) == 0);
  CHECK(cy_strobe_mode(true, false, 30000) == (0x10 | 8) && cy_strobe_mode(true, false, 40000) == (0x10 | 12));
  CHECK(cy_strobe_mode(true, false, 40001) == 0 && cy_strobe_mode(true, false, 120000) == 0xF);
  // IBIAS from the VCO (clkf x reference).
  CHECK(cy_ibias(10000, 51) == 0xC6 && cy_ibias(10000, 50) == 0x9D && cy_ibias(10000, 40) == 0x6C && cy_ibias(10000, 33) == 0x2B);
  CHECK(cy_ibias(10000, 25) == 0x5B && cy_ibias(10000, 16) == 0x0A && cy_ibias(10000, 12) == 0x4B);
  CHECK(cy_ibias(2700, 93) == 0x8B && cy_ibias(2700, 92) == 0xCC && cy_ibias(2700, 75) == 0xCC && cy_ibias(2700, 74) == 0x9B && cy_ibias(2700, 56) == 0x9B);
  CHECK(cy_ibias(2700, 55) == 0x6B);
  // DLL speed (data rate = m x 4 or 2 / 1000; min < d <= max).
  CHECK(cy_dll_speed(true, 30000) == 0x08 && cy_dll_speed(true, 27500) == 0x07 && cy_dll_speed(true, 80000) == 0x0F);
  CHECK(cy_dll_speed(false, 30000) == 0x01 && cy_dll_speed(false, 21000) == 0x00 && cy_dll_speed(false, 21001) == 0x00 && cy_dll_speed(false, 21500) == 0x01);
  CHECK(cy_dll_speed(true, 0) == 0x0F);   // d = 0 is in no row
  // Reference divider decoding.
  const uint32_t enc[] = {0, 16, 17, 18, 19, 20, 21}, dec[] = {1, 2, 3, 2, 3, 4, 5};
  for (uint32_t i = 0; i < 7; ++i) CHECK(cy_decoded_reference_divider(enc[i]) == dec[i]);
  CHECK(cy_decoded_reference_divider(1) == 0 && cy_decoded_reference_divider(22) == 0);
  // Burst time: r = 4 x (1 GDDR5, 2 other) x sclk / (mclk / 2).
  CHECK(cy_burst_time(true, 10000, 80000) == 0);      // r = 1
  CHECK(cy_burst_time(true, 30000, 40000) == 2);      // r = 6
  CHECK(cy_burst_time(true, 85000, 40000) == 8);      // r = 17
  CHECK(cy_burst_time(false, 85000, 20000) == 18);    // r = 68: capped
  CHECK(cy_burst_time(true, 85000, 1) == 0);
  // Refresh rate: ((sclk x 10) x 2^((MISC0 & 3) + 3) / 2^(NOOFROWS + 10) - 32) / 64.
  CHECK(cy_refresh_rate(2u << 3, 0x1, 85000) == ((85000u * 10 * 16 / 4096) - 32) / 64);
  CHECK(cy_refresh_rate(0, 0, 15700) == ((15700u * 10 * 8 / 1024) - 32) / 64);
  // xclk.
  CHECK(cy_xclk(r7::kCgClkpinCntl_MuxTclkToXclk.mask(), 2700) == 10000);
  CHECK(cy_xclk(r7::kCgClkpinCntl_XtalinDivide.mask(), 2700) == 675 && cy_xclk(0, 2700) == 2700);
  // Thresholds (7.5) with RLP 10, RMP 25, LHP 25, LMP 10, H 5.
  CyState s = Board::performance();
  uint32_t at[3];
  CHECK(cy_thresholds(s, 100, 400, at));
  const int64_t l = 15700, m = 45000, h = 85000;
  int64_t an = m * 10 + l * (5 - 10), ad = l * 90 + m * 10;
  const uint32_t l1 = static_cast<uint8_t>(10 - 10 * an / ad), r0 = static_cast<uint8_t>(10 + 90 * an / ad);
  an = h * 25 + m * (5 - 25), ad = m * 75 + h * 25;
  const uint32_t l2 = static_cast<uint8_t>(25 - 25 * an / ad), r1 = static_cast<uint8_t>(25 + 75 * an / ad);
  CHECK(at[0] == ((r0 * 100 / 200) | (0u << 16)));
  CHECK(at[1] == ((r1 * 100 / 200) | ((l1 * 100 / 200) << 16)));
  CHECK(at[2] == ((100u * 400 / 200) | ((l2 * 400 / 200) << 16)));
  CyState zero;
  CHECK(!cy_thresholds(zero, 100, 400, at));
  // Voltage lookup: the first entry at or above.
  CyVoltageTable t;
  t.count = 3;
  t.entries[0].mv = 900, t.entries[1].mv = 1000, t.entries[2].mv = 1100;
  CySmcVoltage v;
  CHECK(cy_voltage_lookup(t, 950, &v) && v.index == 1 && v.value == 1000);
  CHECK(cy_voltage_lookup(t, 0, &v) && v.index == 0 && v.value == 900);
  CHECK(cy_voltage_lookup(t, 1100, &v) && v.index == 2);
  CHECK(!cy_voltage_lookup(t, 1101, &v));
  t.count = 40;   // a count past the table is clamped
  CHECK(cy_voltage_lookup(t, 1000, &v) && v.index == 1);
  for (uint32_t i = 0; i <= 14; ++i) CHECK(cy_dpm_status_name(static_cast<CyDpmStatus>(i)) != nullptr);
}

// The byte images.
void images() {
  CySmcSwState state;
  state.flags = 1;
  state.levels[1].sclk = 0x11223344;
  state.levels[1].ac_index = 3;
  state.levels[2].mclk = 0xAABBCCDD;
  state.levels[2].vddci = {0x0456, 7};
  state.levels[0].state_flags = 0x5;
  std::vector<uint8_t> out(280, 0xEE);
  CHECK(cy_serialize_state(state, ByteView(out.data(), out.size())));
  CHECK(out[0] == 1 && out[1] == 0 && out[3] == 0);
  const uint32_t l1 = 4 + 92, l2 = 4 + 2 * 92;
  CHECK(out[l1 + 1] == 3);
  CHECK(out[l1 + 0x10 + 0x14] == 0x11 && out[l1 + 0x10 + 0x17] == 0x44);
  CHECK(out[l2 + 0x28 + 0x20] == 0xAA && out[l2 + 0x28 + 0x23] == 0xDD);
  CHECK(out[l2 + 0x54] == 0x04 && out[l2 + 0x55] == 0x56 && out[l2 + 0x56] == 7);
  CHECK(out[4 + 0x5A] == 5);
  CHECK(!cy_serialize_state(state, ByteView(out.data(), 279)));
  std::vector<uint8_t> table(1304);
  CySmcStateTable t;
  t.thermal_protect_type = 0xFF;
  t.max_vddc_index = 3;
  t.low_smio[31] = 0x01020304;
  t.high_mask[2] = 9;
  t.low_mask[3] = 0x0A0B0C0D;
  t.ulv.flags = 0x42;
  CHECK(cy_serialize_table(t, ByteView(table.data(), table.size())));
  CHECK(table[0] == 0xFF && table[2] == 3 && table[0x24 + 124] == 1 && table[0x24 + 127] == 4);
  CHECK(table[0xA4 + 2] == 9 && table[0xA4 + 4 + 12] == 0x0A && table[0xA4 + 4 + 15] == 0x0D);
  CHECK(table[0x400] == 0x42);
  CHECK(!cy_serialize_table(t, ByteView(table.data(), 1300)));
  // The MC register table.
  CyMcRegisterTable mc;
  cy_mc_address_list(&mc);
  CHECK(mc.last == 14);
  CHECK(mc.addresses[0].s0 == (eg::kMcSeqRasTimingLp >> 2) && mc.addresses[0].s1 == (eg::kMcSeqRasTiming >> 2));
  CHECK(mc.addresses[11].s0 == (eg::kMcSeqMisc1 >> 2) && mc.addresses[11].s1 == (eg::kMcSeqMisc1 >> 2));
  mc.entry_count = 3;
  mc.entries[0].mclk_max = 40000, mc.entries[1].mclk_max = 80000, mc.entries[2].mclk_max = 125000;
  for (uint32_t e = 0; e < 3; ++e) {
    mc.entries[e].data[0] = 100 + e;   // varies
    mc.entries[e].data[5] = 7;         // constant
    mc.entries[e].data[13] = e == 2 ? 9 : 8;
  }
  mc.valid = cy_mc_valid_mask(mc);
  CHECK(mc.valid == ((1u << 0) | (1u << 13)));
  CHECK(cy_mc_entry_for(mc, 30000) == 0 && cy_mc_entry_for(mc, 40000) == 0 && cy_mc_entry_for(mc, 40001) == 1);
  CHECK(cy_mc_entry_for(mc, 125000) == 2 && cy_mc_entry_for(mc, 200000) == 2);
  CyMcRegisterTable empty;
  CHECK(cy_mc_entry_for(empty, 1) == 0);
  std::vector<uint8_t> set(64);
  CHECK(cy_serialize_mc_set(mc, 2, ByteView(set.data(), set.size())));
  CHECK(set[3] == 102 && set[7] == 9 && set[11] == 0);
  CHECK(!cy_serialize_mc_set(mc, cy_dpm::kMaxMcEntries, ByteView(set.data(), set.size())));
  CHECK(!cy_serialize_mc_set(mc, 0, ByteView(set.data(), 60)));
  std::vector<uint8_t> whole(388);
  CyState boot = Board::performance();
  CHECK(cy_serialize_mc_table(mc, boot, ByteView(whole.data(), whole.size())));
  CHECK(whole[0] == 2);
  CHECK(((whole[4] << 8) | whole[5]) == (eg::kMcSeqRasTimingLp >> 2) && ((whole[6] << 8) | whole[7]) == (eg::kMcSeqRasTiming >> 2));
  CHECK(whole[9] == static_cast<uint8_t>(eg::kMcSeqMisc3 >> 2));
  // data[0]: the boot low clock (entry 0), data[1]: entry 0, data[2..4]: low, medium (entry 2: 90000 > 80000), high.
  CHECK(whole[0x44 + 3] == 100 && whole[0x44 + 64 + 3] == 100 && whole[0x44 + 128 + 3] == 100);
  CHECK(whole[0x44 + 192 + 3] == 102 && whole[0x44 + 256 + 3] == 102 && whole[0x44 + 256 + 7] == 9);
  CHECK(!cy_serialize_mc_table(mc, boot, ByteView(whole.data(), 384)));
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The enable order.

void enable_order() {
  Board b;
  CHECK(b.enable() == CyDpmStatus::Ok);
  CHECK(b.dpm.enabled() && b.dpm.gddr5() && b.dpm.xclk() == kRef && b.dpm.dynamic_ac_timing());
  drivertest::RegisterModel& m = b.gpu.mmio;
  // Order: S0 forced, ranges read, S1 forced; firmware; SMC started; NoDisplay; SCLK and MCLK under DPM; GLOBAL_PWRMGT_EN; CG.
  const size_t s0 = b.first_write(eg::kMcSeqCg, 0xFF, cy_dpm::kSeqDramconfS0);
  const size_t s1 = b.first_write(eg::kMcSeqCg, 0xFF, cy_dpm::kSeqDramconfS1);
  const size_t start = b.first_write(defs::kSmcIo, defs::kSmcIoRstN, defs::kSmcIoRstN);
  const size_t nodisplay = b.first_write(defs::kSmcMsg, 0xFF, kMsgNoDisplay);
  const size_t sclk = b.first_write(eg::kSclkPwrmgtCntl, eg::kSclkPwrmgtCntl_SclkPwrmgtOff.mask(), 0);
  const size_t global = b.first_write(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_GlobalPwrmgtEn.mask(), eg::kGeneralPwrmgt_GlobalPwrmgtEn.mask());
  const size_t cgts = b.first_write(eg::kCgtsSmCtrlReg, ~0u, cy_dpm::kCgtsSmCtrlOther);
  CHECK(s0 < s1 && s1 < start && start < nodisplay && nodisplay < sclk && sclk < global && global < cgts && cgts != SIZE_MAX);
  // The S1 request carries the boot low level's strobe settings in SEQ_CG_RESP (30000: strobe | ratio 8).
  const auto seq = m.writes_to(eg::kMcSeqCg);
  CHECK(std::find(seq.begin(), seq.end(), uint64_t{cy_dpm::kSeqDramconfS1 | (0x18u << 24)}) != seq.end());
  // The ranges in order, then the boot low clock for the switch to S1.
  CHECK(b.atom.ac_calls == std::vector<uint32_t>({40000, 80000, 125000, 30000}));
  CHECK(b.messages_copy() == std::vector<uint8_t>({kMsgNoDisplay}));
  // Registers.
  const uint32_t general = static_cast<uint32_t>(m.peek(eg::kGeneralPwrmgt));
  CHECK((general & eg::kGeneralPwrmgt_GlobalPwrmgtEn.mask()) && (general & eg::kGeneralPwrmgt_StaticPmEn.mask()));
  CHECK((general & eg::kGeneralPwrmgt_VoltPwrmgtEn.mask()) && (general & eg::kGeneralPwrmgt_BackbiasPadEn.mask()));
  CHECK((general & eg::kGeneralPwrmgt_EnableGen2pcie.mask()) && !(general & eg::kGeneralPwrmgt_ThermalProtectionDis.mask()));
  CHECK(!(m.peek(eg::kSclkPwrmgtCntl) & eg::kSclkPwrmgtCntl_SclkPwrmgtOff.mask()));
  CHECK(!(m.peek(eg::kMclkPwrmgtCntl) & eg::kMclkPwrmgtCntl_MpllPwrmgtOff.mask()));
  const UAndP low = calculate_u_and_p(1000, kRef, 16), high = calculate_u_and_p(400000, kRef, 16);
  CHECK(m.peek(r7::kCgBsp) == (low.p | (low.u << 16)));
  CHECK((m.peek(r7::kCgGit) & 0xFFFF) == 0x200 && m.peek(r7::kCgTpc) == 0x200 && m.peek(r7::kCgSsp) == 0xC8);
  CHECK(m.peek(r7::kCgFfct0) == (0x24u | (0x24u << 10)) && m.peek(r7::kCgFfct0 + 4) == (0x22u | (0x22u << 10)));
  CHECK(m.peek(r7::kCgFfct0 + 56) == (0x22u | (0x22u << 10)));
  CHECK(m.peek(r7::kCgFtv) == 0x00C00033 && (m.peek(r7::kSpllCntlMode) & (1u << 5)));
  const uint32_t gap = static_cast<uint32_t>(m.peek(eg::kCgDisplayGapCntl));
  CHECK(eg::kCgDisplayGapCntl_Disp1Gap.take(gap) == 3 && eg::kCgDisplayGapCntl_Disp2Gap.take(gap) == 3);
  CHECK(eg::kCgDisplayGapCntl_Disp1GapMchg.take(gap) == 1 && eg::kCgDisplayGapCntl_Disp2GapMchg.take(gap) == 3);
  CHECK((m.peek(r7::kCgThermalCtrl) & 7) == 2);
  // Dynamic PCIe gen 2 (the link booted in gen 1): client request 0xD, the strap and the voltage control, the counter pulse.
  CHECK(eg::kCgBifReqAndRsp_CgClientReq.take(static_cast<uint32_t>(m.peek(eg::kCgBifReqAndRsp))) == 0xD);
  const uint32_t lc = b.port.get(eg::kPcieLcSpeedCntl);
  CHECK((lc & eg::kPcieLcSpeedCntl_LcGen2EnStrap.mask()) && eg::kPcieLcSpeedCntl_LcHwVoltageIfControl.take(lc) == 1);
  CHECK(!(lc & eg::kPcieLcSpeedCntl_LcClrFailedSpdChangeCnt.mask()) && b.port.writes(eg::kPcieLcSpeedCntl) == 2);
  // MG clock gating on (Cypress: no GFX clock gating, no CGLS tiles).
  CHECK(b.gpu.cg.writes(eg::kCgCglsTile0) == 0 && b.gpu.cg.get(eg::kCgCgttLocal0) == 0 && b.gpu.cg.writes(eg::kCgCgttLocal3) == 1);
  CHECK(m.peek(eg::kCgtsSmCtrlReg) == 0x81944BC0 && (m.peek(eg::kMcHubMiscHubCg) & (1u << 19)) && (m.peek(eg::kVmL2Cg) & (1u << 19)));
  // The state table in SMC SRAM.
  CHECK(b.byte(kStateTable) == sl::kPpsmcThermalProtectTypeInternal);
  CHECK(b.byte(kStateTable + 1) == (sl::kPpsmcSystemflagGpioDc | sl::kPpsmcSystemflagStepvddc | sl::kPpsmcSystemflagGddr5));
  CHECK(b.byte(kStateTable + 2) == 3);   // the first VDDC entry >= 1150
  CHECK(b.be32(kStateTable + 0x24) == (0 | 0x4) && b.be32(kStateTable + 0x24 + 4) == (1 | 0x8) && b.be32(kStateTable + 0x24 + 8) == 2);
  CHECK(b.be32(kStateTable + 0xA4 + 4) == 0x3 && b.be32(kStateTable + 0xA4 + 4 + 8) == 0xC);
  const uint32_t initial = kStateTable + 0xB8, acpi = kStateTable + 0x1D0, driver = kStateTable + 0x2E8;
  CHECK(b.byte(initial) == sl::kPpsmcSwstateFlagDc && b.byte(acpi) == 0 && b.byte(driver) == sl::kPpsmcSwstateFlagDc);
  const uint32_t i0 = level_at(initial, 0), i2 = level_at(initial, 2);
  CHECK(b.byte(i0 + pl::kArbValue) == cy_dpm::kArbF0 && b.byte(i0 + pl::kAcIndex) == 0 && b.byte(i2 + pl::kArbValue) == cy_dpm::kArbF0);
  CHECK(b.be32(i0 + pl::kSclk + 0x14) == 15700 && b.be32(i0 + pl::kMclk + 0x20) == 30000);
  CHECK(b.be32(i0 + pl::kSclk) == 0x01000000 && b.be32(i0 + pl::kMclk) == 0x80000000);   // the saved registers
  CHECK(b.be16(i0 + pl::kVddc) == 1000 && b.byte(i0 + pl::kVddc + 2) == 1);
  CHECK(b.be16(i0 + pl::kMvdd) == 0xFFFF && b.be16(i0 + pl::kVddci) == 1000 && b.byte(i0 + pl::kVddci + 2) == 0);
  CHECK(b.be32(i0 + pl::kAT) == 0xFFFF && b.be32(i0 + pl::kBSp) == (low.p | (low.u << 16)));
  CHECK(b.byte(i0 + pl::kStrobeMode) == 0x18 && b.byte(i0 + pl::kMcFlags) == 0 && b.byte(i0 + pl::kGen2Pcie) == 0);
  // ACPI: VDDC of the ACPI state, AC index 1, the clocks off and bypassed.
  const uint32_t a0 = level_at(acpi, 0);
  CHECK(b.be16(a0 + pl::kVddc) == 900 && b.byte(a0 + pl::kVddc + 2) == 0 && b.byte(a0 + pl::kAcIndex) == 1);
  CHECK(b.be32(a0 + pl::kSclk + 0x14) == 0 && b.be32(a0 + pl::kMclk + 0x20) == 0);
  CHECK(b.be32(a0 + pl::kSclk) == (0x01000000u | 0x1 | 0x2 | 0x8) && b.be32(a0 + pl::kSclk + 4) == 4);
  CHECK(b.be32(a0 + pl::kMclk) == 0 && (b.be32(a0 + pl::kMclk + 4) & ((1u << 24) | (1u << 25))) == ((1u << 24) | (1u << 25)));
  CHECK(b.be32(a0 + pl::kMclk + 8) == 0 && (b.be32(a0 + pl::kMclk + 12) & (1u << 19)));
  CHECK(b.be32(a0 + pl::kMclk + 16) == (0xFF0000u | eg::kMclkPwrmgtCntl_MpllPwrmgtOff.mask()) && b.be32(a0 + pl::kMclk + 20) == 0xFF000000u);
  CHECK(b.be32(level_at(acpi, 2) + pl::kMclk + 20) == 0xFF000000u);
  // The MC register table: RAS, CAS and MISC3 change with the range, MISC1 does not.
  CHECK(b.byte(kMcTable) == 3);
  CHECK(b.be16(kMcTable + 4) == (eg::kMcSeqRasTimingLp >> 2) && b.be16(kMcTable + 6) == (eg::kMcSeqRasTiming >> 2));
  CHECK(b.be16(kMcTable + 12) == (eg::kMcSeqMisc3 >> 2) && b.be16(kMcTable + 16) == 0);
  CHECK(b.be32(kMcTable + 0x44) == 0x1000 + 40 && b.be32(kMcTable + 0x44 + 64) == 0x1000 + 40);
  CHECK(b.be32(kMcTable + 0x44 + 64 * 4 + 8) == 0x3000 + 40);   // data[4]: the boot high level (30000): entry 0
  // Soft registers.
  CHECK(b.sram_model.word(kSoftRegs + 0x64) == 1);
  CHECK(b.sram_model.word(kSoftRegs + 0x78) == 460 * kRef / 100 && b.sram_model.word(kSoftRegs + 0x68) == 1);
  CHECK(b.sram_model.word(kSoftRegs + 0x90) == 0xAA && b.sram_model.word(kSoftRegs + 0x10) == 1500 * kRef / 1600);
  CHECK(b.sram_model.word(kSoftRegs + 0xC) == 1000 * kRef / 1600 && b.sram_model.word(kSoftRegs + 0x2C) == 15000 * kRef / 1600);
  CHECK(b.sram_model.word(kSoftRegs + 0x0) == 100000 * kRef / 1600 && b.sram_model.word(kSoftRegs + 0xA0) == 0);
  CHECK(b.sram_model.bad_accesses() == 0);
  (void)high;
  // A second enable is refused.
  CHECK(b.dpm.enable(b.fw.firmware, Board::boot()) == CyDpmStatus::AlreadyEnabled);
  // The table the DPM kept agrees with SRAM.
  const CySmcStateTable kept = b.dpm.table();
  CHECK(kept.max_vddc_index == 3 && kept.acpi.levels[0].ac_index == 1 && b.dpm.mc_table().valid == ((1u << 0) | (1u << 1) | (1u << 13)));
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The state change.

void state_change() {
  Board b;
  CHECK(b.enable() == CyDpmStatus::Ok);
  b.clear_messages();
  b.gpu.mmio.clear_log();
  const CyState perf = Board::performance();
  CHECK(b.dpm.set_state(perf) == CyDpmStatus::Ok);
  CHECK(b.messages_copy() == std::vector<uint8_t>({kMsgNoForced, kMsgTwoLevels, kMsgHalt, kMsgResume, kMsgSwitch}));
  const uint32_t driver = kStateTable + 0x2E8;
  CHECK(b.byte(driver) == sl::kPpsmcSwstateFlagDc);
  const UAndP low = calculate_u_and_p(1000, kRef, 16), high = calculate_u_and_p(400000, kRef, 16);
  uint32_t at[3];
  CHECK(cy_thresholds(perf, low.p, high.p, at));
  const uint8_t strobe[3] = {0x18, 0x0A, 0x0F}, flags[3] = {0, 3, 3}, vddc_index[3] = {1, 2, 3}, vddci_index[3] = {0, 0, 1};
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t lv = level_at(driver, i);
    const CyLevel& in = perf.levels[i];
    CHECK(b.byte(lv + pl::kArbValue) == cy_dpm::kArbF1 + i && b.byte(lv + pl::kAcIndex) == 2 + i);
    CHECK(b.byte(lv + pl::kDisplayWatermark) == (i == 2 ? 1 : 0));
    CHECK(b.byte(lv + pl::kGen2Pcie) == (i == 0 ? 0 : 1) && b.byte(lv + pl::kGen2Xsp) == (i == 0 ? 0 : 1));
    CHECK(b.byte(lv + pl::kStrobeMode) == strobe[i] && b.byte(lv + pl::kMcFlags) == flags[i]);
    CHECK(b.be32(lv + pl::kAT) == at[i]);
    CHECK(b.be32(lv + pl::kBSp) == (i == 2 ? (high.p | (high.u << 16)) : (low.p | (low.u << 16))));
    // Engine clock (RV740 form): ref_div 0, post_div 2, fbdiv = sclk x 1 x 2 x 16384 / reference, dithering on, SCLK_MUX_SEL 2.
    const uint32_t fbdiv = static_cast<uint32_t>(uint64_t{in.sclk_10khz} * 2 * 16384 / kRef);
    CHECK(b.be32(lv + pl::kSclk) == (2u << 20) && b.be32(lv + pl::kSclk + 4) == 2);
    CHECK(b.be32(lv + pl::kSclk + 8) == (fbdiv | (1u << 28)) && b.be32(lv + pl::kSclk + 0x14) == in.sclk_10khz);
    // Memory clock: CLKF = m / 2500, CLKFRAC 3, post divider 3, IBIAS 0x6B (27 MHz, VCO <= 1.5 GHz), PDNB kept; DQ PDNB off in strobe.
    const uint32_t clkf = in.mclk_10khz / 2500;
    const uint32_t ad = 0x80000000u | clkf | (3u << 12) | (3u << 17) | (0x6Bu << 20);
    CHECK(b.be32(lv + pl::kMclk) == ad);
    CHECK(b.be32(lv + pl::kMclk + 8) == (i == 0 ? ad & ~0x80000000u : ad));
    CHECK(((b.be32(lv + pl::kMclk + 4) >> 29) & 1) == (in.mclk_10khz >= 100000 ? 1u : 0u));
    CHECK((b.be32(lv + pl::kMclk + 16) & 0x1F) == cy_dll_speed(true, in.mclk_10khz) && (b.be32(lv + pl::kMclk + 16) & 0xFF00) == 0xFF00);
    CHECK(b.be32(lv + pl::kMclk + 0x20) == in.mclk_10khz);
    CHECK(b.byte(lv + pl::kVddc + 2) == vddc_index[i] && b.byte(lv + pl::kVddci + 2) == vddci_index[i]);
  }
  CHECK(b.atom.strobes.size() >= 3 && b.atom.strobes[b.atom.strobes.size() - 3] && !b.atom.strobes.back());
  // MC register sets 2..4: the entries of 30000 (0), 90000 (2), 120000 (2).
  CHECK(b.be32(kMcTable + 0x44 + 128) == 0x1000 + 40 && b.be32(kMcTable + 0x44 + 192) == 0x1000 + 125);
  CHECK(b.be32(kMcTable + 0x44 + 256) == 0x1000 + 125);
  // Memory timing: burst time, refresh rate, DRAM timing sets 3/2/1 from high, medium, low; the boot timings restored.
  drivertest::RegisterModel& m = b.gpu.mmio;
  const uint32_t burst = static_cast<uint32_t>(m.peek(eg::kMcArbBurstTime));
  CHECK(eg::kMcArbBurstTime_State1.take(burst) == cy_burst_time(true, 15700, 30000));
  CHECK(eg::kMcArbBurstTime_State2.take(burst) == cy_burst_time(true, 45000, 90000));
  CHECK(eg::kMcArbBurstTime_State3.take(burst) == cy_burst_time(true, 85000, 120000));
  const uint32_t refresh = static_cast<uint32_t>(m.peek(r7::kMcArbRfshRate));
  CHECK(((refresh >> 8) & 0xFF) == cy_refresh_rate(2u << 3, 0x50000000, 15700));
  CHECK(((refresh >> 24) & 0xFF) == cy_refresh_rate(2u << 3, 0x50000000, 85000));
  CHECK(m.peek(kTiming3) == (85000u ^ 0x5A5A0000) && m.peek(kTiming23) == (120000u ^ 0x00A5A500));
  CHECK(m.peek(kTiming2) == (45000u ^ 0x5A5A0000) && m.peek(kTiming22) == (90000u ^ 0x00A5A500));
  CHECK(m.peek(kTiming1) == (15700u ^ 0x5A5A0000) && m.peek(kTiming21) == (30000u ^ 0x00A5A500));
  CHECK(m.peek(kMcArbDramTiming) == 0xB007 && m.peek(kMcArbDramTiming2) == 0xB008);
  // UVD after the change (the high engine clock rose).
  CHECK(b.uvd.calls.size() == 1 && b.uvd.calls[0] == std::make_pair(53000u, 40000u));
  CHECK(b.dpm.current().levels[2].sclk_10khz == 85000);
  // Back to the boot state: the high clock drops, so UVD changes before the halt.
  b.clear_messages();
  CHECK(b.dpm.set_state(Board::boot()) == CyDpmStatus::Ok && b.uvd.calls.size() == 2 && b.uvd.calls[1] == std::make_pair(0u, 0u));
  // SwitchToSwState refused: only logged.
  b.refuse.insert(kMsgSwitch);
  CHECK(b.dpm.set_state(perf) == CyDpmStatus::Ok);
  b.refuse.clear();
  // Forcing.
  b.clear_messages();
  CHECK(b.dpm.force_level(CyForcedLevel::High) == CyDpmStatus::Ok);
  CHECK(b.dpm.force_level(CyForcedLevel::Low) == CyDpmStatus::Ok);
  CHECK(b.dpm.force_level(CyForcedLevel::Auto) == CyDpmStatus::Ok);
  CHECK(b.messages_copy() == std::vector<uint8_t>({kMsgZeroLevels, kMsgForceHigh, kMsgNoForced, kMsgTwoLevels, kMsgNoForced, kMsgZeroLevels}));
  b.refuse.insert(kMsgForceHigh);
  CHECK(b.dpm.force_level(CyForcedLevel::High) == CyDpmStatus::SmcFailed);
  b.refuse.clear();
  // Display change: one display on CRTC 2.
  m.poke(eg::kDccgDispSlowSelectReg, 0);
  b.clear_messages();
  CHECK(b.dpm.display_changed(1u << 2) == CyDpmStatus::Ok);
  uint32_t gap = static_cast<uint32_t>(m.peek(eg::kCgDisplayGapCntl));
  CHECK(eg::kCgDisplayGapCntl_Disp1Gap.take(gap) == 0 && eg::kCgDisplayGapCntl_Disp2Gap.take(gap) == 3);
  CHECK((m.peek(eg::kDccgDispSlowSelectReg) & 7) == 2 && b.messages_copy() == std::vector<uint8_t>({kMsgHasDisplay}));
  CHECK(b.dpm.display_changed(0b11) == CyDpmStatus::Ok);
  gap = static_cast<uint32_t>(m.peek(eg::kCgDisplayGapCntl));
  CHECK(eg::kCgDisplayGapCntl_Disp2Gap.take(gap) == 0 && (m.peek(eg::kDccgDispSlowSelectReg) & 7) == 0);
  CHECK(b.dpm.display_changed(0) == CyDpmStatus::Ok && b.messages_copy().back() == kMsgNoDisplay);
  // Late enable: the 90 .. 120 C range and the thermal interrupt.
  CHECK(b.dpm.late_enable() == CyDpmStatus::Ok && b.messages_copy().back() == kMsgThermal);
  const uint32_t ti = static_cast<uint32_t>(m.peek(r7::kCgThermalInt));
  CHECK(((ti >> 8) & 0xFF) == 120 && ((ti >> 16) & 0xFF) == 90 && ((m.peek(r7::kCgThermalCtrl) >> 14) & 0xFF) == 120);
  // Disable.
  m.poke_bits(eg::kGeneralPwrmgt, 2u << 6);   // SW_SMIO_INDEX 2
  m.poke(r7::kS2VidLowerSmioCntl, 0xABCD);
  b.dpm.disable();
  CHECK(!b.dpm.enabled());
  const uint32_t general = static_cast<uint32_t>(m.peek(eg::kGeneralPwrmgt));
  CHECK(!(general & eg::kGeneralPwrmgt_GlobalPwrmgtEn.mask()) && (general & eg::kGeneralPwrmgt_ThermalProtectionDis.mask()));
  CHECK(!(general & eg::kGeneralPwrmgt_EnableGen2pcie.mask()) && ((general >> 6) & 3) == 0 && m.peek(r7::kS0VidLowerSmioCntl) == 0xABCD);
  CHECK((m.peek(eg::kSclkPwrmgtCntl) & eg::kSclkPwrmgtCntl_SclkPwrmgtOff.mask()) && (m.peek(eg::kMclkPwrmgtCntl) & eg::kMclkPwrmgtCntl_MpllPwrmgtOff.mask()));
  CHECK(m.peek(r7::kCgFtv) == 0 && m.peek(eg::kCgtsSmCtrlReg) == 0x81F44BC0 && b.gpu.cg.get(eg::kCgCgttLocal2) == 0xFFFFFFFF);
  CHECK(!b.smc.running() && (m.peek(eg::kMcSeqStatusM) & (1u << 16)));
  CHECK(b.dpm.set_state(perf) == CyDpmStatus::NotEnabled && b.dpm.force_level(CyForcedLevel::Low) == CyDpmStatus::NotEnabled);
  CHECK(b.dpm.display_changed(1) == CyDpmStatus::NotEnabled && b.dpm.late_enable() == CyDpmStatus::NotEnabled);
  // Enabled again after disable.
  b.dpm.disable();   // nothing to do
  CHECK(b.dpm.enable(b.fw.firmware, Board::boot()) == CyDpmStatus::Ok);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Failure paths.

void failures() {
  {  // Not set up; not a Cypress-DPM chip.
    Board b;
    CHECK(b.dpm.enable(b.fw.firmware, Board::boot()) == CyDpmStatus::NotSetUp);
    Board t(kCayman);   // Cayman has its own DPM (15.7.2)
    t.dpm.setup(t.board(), nullptr);
    CHECK(t.dpm.enable(t.fw.firmware, Board::boot()) == CyDpmStatus::NotEvergreen);
  }
  {  // DPM already on (GLOBAL_PWRMGT_EN set by an earlier owner).
    Board b;
    b.gpu.mmio.poke(eg::kGeneralPwrmgt, eg::kGeneralPwrmgt_GlobalPwrmgtEn.mask());
    CHECK(b.enable() == CyDpmStatus::AlreadyEnabled && !b.dpm.enabled());
  }
  {  // An empty voltage table with VDDC control.
    Board b;
    CyBoard board = b.board();
    board.vddc.count = 0;
    b.dpm.setup(board, nullptr);
    CHECK(b.dpm.enable(b.fw.firmware, Board::boot()) == CyDpmStatus::BadVoltageTable);
    board.vddc.count = 33;
    b.dpm.setup(board, nullptr);
    CHECK(b.dpm.enable(b.fw.firmware, Board::boot()) == CyDpmStatus::BadVoltageTable);
  }
  {  // A boot voltage above the table: BadState, the SMC back in reset.
    Board b;
    b.dpm.setup(b.board(), nullptr);
    CyState boot = Board::boot();
    boot.levels[0].vddc = 1200;
    CHECK(b.dpm.enable(b.fw.firmware, boot) == CyDpmStatus::BadState && !b.dpm.enabled() && !b.smc.running());
  }
  {  // NoDisplay refused.
    Board b;
    b.refuse.insert(kMsgNoDisplay);
    CHECK(b.enable() == CyDpmStatus::SmcFailed && !b.dpm.enabled() && !b.smc.running());
    CHECK(!(b.gpu.mmio.peek(eg::kGeneralPwrmgt) & eg::kGeneralPwrmgt_GlobalPwrmgtEn.mask()));
  }
  {  // The state table past the SMC SRAM.
    Board b(kCypress, 0x7F00);
    CHECK(b.enable() == CyDpmStatus::SramFailed && !b.smc.running() && b.sram_model.bad_accesses() == 0);
  }
  {  // The AC timings do not run: dynamic AC timing off, no MC table, AC index 0.
    Board b;
    b.atom.fail_ac = true;
    CHECK(b.enable() == CyDpmStatus::Ok && !b.dpm.dynamic_ac_timing());
    CHECK(b.sram_model.word(kSoftRegs + 0x64) == 0 && b.byte(kMcTable) == 0);
    CHECK(b.byte(level_at(kStateTable + 0x1D0, 0) + pl::kAcIndex) == 0);
    CHECK(b.dpm.set_state(Board::performance()) == CyDpmStatus::Ok);
    CHECK(b.byte(level_at(kStateTable + 0x2E8, 2) + pl::kAcIndex) == 0);
  }
  {  // No memory ranges: the same.
    Board b;
    CyBoard board = b.board();
    board.mclk_range_count = 0;
    b.dpm.setup(board, nullptr);
    CHECK(b.dpm.enable(b.fw.firmware, Board::boot()) == CyDpmStatus::Ok && !b.dpm.dynamic_ac_timing());
  }
  {  // State change failures leave the SMC running the old state: nothing halted.
    Board b;
    CHECK(b.enable() == CyDpmStatus::Ok);
    b.clear_messages();
    b.atom.fail_engine = true;
    CHECK(b.dpm.set_state(Board::performance()) == CyDpmStatus::NoDivider);
    b.atom.fail_engine = false;
    b.atom.fail_memory = true;
    CHECK(b.dpm.set_state(Board::performance()) == CyDpmStatus::NoDivider);
    b.atom.fail_memory = false;
    CyState bad = Board::performance();
    bad.levels[2].vddc = 1200;   // above the table
    CHECK(b.dpm.set_state(bad) == CyDpmStatus::BadState);
    bad = Board::performance();
    bad.levels[1].mclk_10khz = 0;
    CHECK(b.dpm.set_state(bad) == CyDpmStatus::BadState);
    CHECK(b.messages_copy().empty());
    // Memory spread spectrum with a reference divider the document does not decode.
    b.atom.spread = true;
    b.atom.memory_ref_div = 7;
    CyBoard board = b.board();
    board.memory_ss = true;
    b.dpm.disable();
    b.dpm.setup(board, nullptr);
    CHECK(b.dpm.enable(b.fw.firmware, Board::boot()) == CyDpmStatus::Ok);
    CHECK(b.dpm.set_state(Board::performance()) == CyDpmStatus::NoDivider);
    // NoForcedLevel refused; the SMC that does not stop.
    b.atom.memory_ref_div = 0;
    b.refuse.insert(kMsgNoForced);
    CHECK(b.dpm.set_state(Board::performance()) == CyDpmStatus::SmcFailed);
    b.refuse.clear();
    b.stays_busy = true;
    CHECK(b.dpm.set_state(Board::performance()) == CyDpmStatus::SmcBusy);
  }
}

// Spread spectrum fields (engine: CLK_S = ref x 5 / ((ref_div + 1) x rate), CLK_V = 4 x pct x fbdiv / (CLK_S x 10000); memory: CLKS =
// mref x 5 / (decoded x rate), CLKV = pct x (0x4000 x whole + 0x800 x frac) / (CLKS x 625)).
void spread_spectrum() {
  Board b;
  b.atom.spread = true;
  CyBoard board = b.board();
  board.engine_ss = board.memory_ss = true;
  b.dpm.setup(board, nullptr);
  CHECK(b.dpm.enable(b.fw.firmware, Board::boot()) == CyDpmStatus::Ok);
  CHECK((b.gpu.mmio.peek(eg::kGeneralPwrmgt) & eg::kGeneralPwrmgt_DynSpreadSpectrumEn.mask()) &&
        (b.gpu.mmio.peek(eg::kMpllCntlMode) & eg::kMpllCntlMode_SsSsen.mask()));
  CHECK(b.dpm.set_state(Board::performance()) == CyDpmStatus::Ok);
  const uint32_t lv = level_at(kStateTable + 0x2E8, 2);
  const uint32_t fbdiv = static_cast<uint32_t>(uint64_t{85000} * 2 * 16384 / kRef);
  const uint32_t clk_s = kRef * 5 / (1 * 30), clk_v = static_cast<uint32_t>(uint64_t{4} * 50 * fbdiv / (uint64_t{clk_s} * 10000));
  CHECK(b.be32(lv + pl::kSclk + 12) == ((clk_s << 4) | 1u) && b.be32(lv + pl::kSclk + 16) == clk_v);
  CHECK(!b.atom.engine_vcos.empty() && b.atom.engine_vcos.back() == 85000u * 2);
  const uint32_t whole = 120000 / 2500, ms = kRef * 5 / (1 * 25), mv = static_cast<uint32_t>(uint64_t{40} * (0x4000u * whole + 0x800u * 3) / (uint64_t{ms} * 625));
  CHECK(b.be32(lv + pl::kMclk + 24) == mv && b.be32(lv + pl::kMclk + 28) == ms);
  b.dpm.disable();
  CHECK(!(b.gpu.mmio.peek(eg::kGeneralPwrmgt) & eg::kGeneralPwrmgt_DynSpreadSpectrumEn.mask()) &&
        !(b.gpu.mmio.peek(eg::kMpllCntlMode) & (eg::kMpllCntlMode_SsSsen.mask() | eg::kMpllCntlMode_SsDsmodeEn.mask())));
}

// The other Evergreen chips: GFX clock gating with light sleep (Juniper), the Cedar CGTS value and single-channel sequencer wait.
void other_chips() {
  Board j(kJuniper);
  CHECK(j.enable() == CyDpmStatus::Ok);
  CHECK(j.gpu.cg.get(eg::kCgCglsTile0) == 0xFFFFFFFF && j.gpu.cg.get(eg::kCgCglsTile11) == 0xFFFFFFFF);
  CHECK((j.gpu.mmio.peek(eg::kSclkPwrmgtCntl) & eg::kSclkPwrmgtCntl_DynLightSleepEn.mask()) &&
        (j.gpu.mmio.peek(eg::kSclkPwrmgtCntl) & eg::kSclkPwrmgtCntl_DynGfxClkOffEn.mask()));
  CHECK(j.gpu.mmio.peek(eg::kCgtsSmCtrlReg) == 0x81944BC0 && j.gpu.mmio.writes_to(eg::kMcConfigMcd).empty());
  j.dpm.disable();
  CHECK(j.gpu.cg.get(eg::kCgCglsTile5) == 0 && !(j.gpu.mmio.peek(eg::kSclkPwrmgtCntl) & eg::kSclkPwrmgtCntl_DynGfxClkOffEn.mask()));
  Board c(kCedar);
  CHECK(c.enable() == CyDpmStatus::Ok && c.gpu.mmio.peek(eg::kCgtsSmCtrlReg) == 0x46944040);
  // Cedar has no DLL default: in the non-strobe range the MRDCK PDNB bits are cleared.
  CHECK(c.dpm.set_state(Board::performance()) == CyDpmStatus::Ok);
  CHECK((c.be32(level_at(kStateTable + 0x2E8, 2) + pl::kMclk + 16) & 0xFF00) == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// VRAM_Info 1.4, the board and the states from the BIOS.

std::vector<uint8_t> vram_info(uint32_t modules, bool gddr5, uint16_t first_size = 0) {
  const uint32_t entry = gddr5 ? 36 : 24;
  const uint32_t module_size = 0x20 + 5 * entry;
  std::vector<uint8_t> t(0x14 + modules * module_size, 0);
  t[0x13] = static_cast<uint8_t>(modules);
  for (uint32_t m = 0; m < modules; ++m) {
    const uint32_t at = 0x14 + m * module_size;
    const uint16_t size = m == 0 && first_size != 0 ? first_size : static_cast<uint16_t>(module_size);
    t[at + 4] = static_cast<uint8_t>(size), t[at + 5] = static_cast<uint8_t>(size >> 8);
    t[at + 0xB] = m == 0 ? 0x51 : 0xB2;
    for (uint32_t e = 0; e < (m == 0 ? 3u : 5u); ++e) {   // module 0: three entries, then unused ones
      const uint32_t clk = (e + 1) * 40000 + m;
      for (uint32_t k = 0; k < 4; ++k) t[at + 0x20 + e * entry + k] = static_cast<uint8_t>(clk >> (8 * k));
    }
  }
  return std::vector<uint8_t>(t.begin() + 4, t.end());   // the builder adds the header
}

struct Opened {
  std::vector<uint8_t> bytes;
  hardware::amd_atom::AmdAtomImage image;
  bool open(const std::vector<uint8_t>& b) {
    bytes = b;
    return image.open(ConstByteView(bytes.data(), bytes.size())) == hardware::amd_atom::AtomError::None;
  }
};

std::vector<uint8_t> gpio_lut(uint8_t type, std::vector<std::pair<uint32_t, uint16_t>> entries, uint32_t mask) {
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

void vram_and_board() {
  namespace data = hardware::amd_atom::data;
  {  // Module 1 of two, GDDR5 entries.
    amdatomtest::ImageBuilder ib;
    (void)ib.data(data::kVRAM_Info, vram_info(2, true), 1, 4);
    Opened o;
    CHECK(o.open(ib.build()));
    CyVramModule m;
    CHECK(cy_read_vram_module(o.image, 1, true, &m) == CyVramStatus::Ok);
    CHECK(m.memory_type == 0xB0 && m.range_count == 5 && m.ranges[0] == 40001 && m.ranges[4] == 200001);
    CHECK(cy_read_vram_module(o.image, 0, true, &m) == CyVramStatus::Ok && m.memory_type == 0x50 && m.range_count == 3);
    CHECK(cy_read_vram_module(o.image, 2, true, &m) == CyVramStatus::BadModule);
    CHECK(cy_memory_module_index(0x00010000) == 1);
    for (uint32_t s = 0; s <= 4; ++s) CHECK(cy_vram_status_name(static_cast<CyVramStatus>(s)) != nullptr);
  }
  {  // Other revisions, no table, a module of size 0, a module past the table, too many entries.
    amdatomtest::ImageBuilder a;
    (void)a.data(data::kVRAM_Info, vram_info(1, false), 1, 3);
    Opened o;
    CyVramModule m;
    CHECK(o.open(a.build()) && cy_read_vram_module(o.image, 0, false, &m) == CyVramStatus::BadRevision);
    amdatomtest::ImageBuilder none;
    Opened n;
    CHECK(n.open(none.build()) && cy_read_vram_module(n.image, 0, false, &m) == CyVramStatus::NoTable);
    std::vector<uint8_t> zero = vram_info(2, false);
    zero[0x14 - 4 + 4] = 0, zero[0x14 - 4 + 5] = 0;
    amdatomtest::ImageBuilder z2;
    (void)z2.data(data::kVRAM_Info, zero, 1, 4);
    Opened z2o;
    CHECK(z2o.open(z2.build()) && cy_read_vram_module(z2o.image, 1, false, &m) == CyVramStatus::Malformed);
    amdatomtest::ImageBuilder past;
    (void)past.data(data::kVRAM_Info, vram_info(1, false, 0x20 + 6 * 24), 1, 4);
    Opened po;
    CHECK(po.open(past.build()) && cy_read_vram_module(po.image, 0, false, &m) == CyVramStatus::Malformed);   // past the table
    std::vector<uint8_t> many = vram_info(1, false, 0x20 + 17 * 24);
    many.resize(0x10 + 0x20 + 17 * 24, 0);   // the table holds the 17 entries
    amdatomtest::ImageBuilder big;
    (void)big.data(data::kVRAM_Info, many, 1, 4);
    Opened bo;
    CHECK(bo.open(big.build()) && cy_read_vram_module(bo.image, 0, false, &m) == CyVramStatus::Malformed);   // more than 16
    std::vector<uint8_t> tiny = vram_info(1, false, 0x1F);
    amdatomtest::ImageBuilder small;
    (void)small.data(data::kVRAM_Info, tiny, 1, 4);
    Opened so;
    CHECK(so.open(small.build()) && cy_read_vram_module(so.image, 0, false, &m) == CyVramStatus::Malformed);   // below the header
  }
  {  // Truncation at every length and bit flips: never a read outside the table, never more than 16 ranges.
    const std::vector<uint8_t> body = vram_info(2, true);
    for (uint32_t cut = 0; cut < body.size(); cut += 3) {
      amdatomtest::ImageBuilder ib;
      (void)ib.data(data::kVRAM_Info, std::vector<uint8_t>(body.begin(), body.begin() + cut), 1, 4);
      Opened o;
      CyVramModule m;
      if (!o.open(ib.build())) continue;
      const CyVramStatus s = cy_read_vram_module(o.image, 1, true, &m);
      CHECK(s != CyVramStatus::Ok || m.range_count <= 16);
      CHECK(cut + 4 >= 0x14 + 2 * 0xD4 || s != CyVramStatus::Ok);
    }
    for (uint32_t bit = 0; bit < body.size() * 8; bit += 5) {
      std::vector<uint8_t> flipped = body;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      amdatomtest::ImageBuilder ib;
      (void)ib.data(data::kVRAM_Info, flipped, 1, 4);
      Opened o;
      CyVramModule m;
      if (!o.open(ib.build())) continue;
      const CyVramStatus s = cy_read_vram_module(o.image, bit & 1, true, &m);
      CHECK(s != CyVramStatus::Ok || m.range_count <= 16);
    }
  }
  {  // The board from the BIOS and a PowerPlay table.
    amdatomtest::ImageBuilder ib;
    (void)ib.data(data::kVRAM_Info, vram_info(2, true), 1, 4);
    std::vector<uint8_t> objects = gpio_lut(hardware::amd_atom::kVoltageTypeVddc, {{0x1, 900}, {0x2, 1000}, {0x3, 1100}}, 0x3);
    const std::vector<uint8_t> vddci = gpio_lut(hardware::amd_atom::kVoltageTypeVddci, {{0x10, 1000}}, 0x10);
    objects.insert(objects.end(), vddci.begin(), vddci.end());
    (void)ib.data(data::kVoltageObjectInfo, objects, 3, 1);
    Opened o;
    CHECK(o.open(ib.build()));
    PowerStateTable table;
    table.source = PowerTableSource::PowerPlay;
    table.count = 3;
    table.platform_caps = power_state::kPlatformHardwareDc;
    table.voltage_time_us = 200;
    table.thermal_controller = power_state::kThermalEvergreen;
    table.states[0].mode_count = 1;
    table.states[0].modes[0] = {15700, 30000, 1000, 1000, 0};
    table.states[1].mode_count = 3;
    table.states[1].modes[0] = {15700, 30000, 950, 1000, 0};
    table.states[1].modes[1] = {45000, 90000, 1050, 1000, 1};
    table.states[1].modes[2] = {85000, 120000, 0xFF01, 1000, 1};
    table.states[1].caps = power_state::kCapsDisallowOnDc;
    table.states[2].classification = power_state::kClassAcpi;
    table.states[2].mode_count = 1;
    table.states[2].modes[0] = {0, 0, 900, 0, power_state::kFlagPcieGen2};
    CyBiosInputs in;
    in.spll_reference_10khz = in.mpll_reference_10khz = kRef;
    in.bios_scratch4 = 0;
    in.gddr5 = true;
    in.max_vddc_mv = 1150;
    CyBoard board;
    CHECK(cy_board_from_bios(o.image, in, table, &board) == CyBoardStatus::Ok);
    CHECK(board.vddc_control && board.vddc.count == 3 && board.vddc.mask_low == 0x3 && board.vddc.entries[2].mv == 1100);
    CHECK(board.vddc.entries[1].smio_low == 0x2 && board.vddci_control && board.vddci.count == 1 && !board.mvdd_control);
    CHECK(board.memory_info && board.memory_type == 0x50 && board.mclk_range_count == 3 && board.mclk_ranges[2] == 120000);
    CHECK(board.acpi_vddc == 900 && board.acpi_pcie_gen2 && board.min_vddc == 900 && board.max_vddc == 1150);
    CHECK(board.platform_caps == power_state::kPlatformHardwareDc && board.voltage_response_us == 200 && !board.engine_ss);
    CyState s;
    CHECK(cy_state_from_power_state(table.states[0], 1150, &s) && s.levels[2].sclk_10khz == 15700 && s.levels[1].vddc == 1000);
    CHECK(cy_state_from_power_state(table.states[1], 1150, &s) && s.levels[2].vddc == 1150 && s.disallow_on_dc);
    CHECK(s.vclk_10khz == 0 && s.dclk_10khz == 0);
    table.states[1].vclk_10khz = 53300, table.states[1].dclk_10khz = 40000;   // the state's UVD clocks come along
    CHECK(cy_state_from_power_state(table.states[1], 1150, &s) && s.vclk_10khz == 53300 && s.dclk_10khz == 40000);
    CHECK(!cy_state_from_power_state(table.states[1], 0, &s));
    table.states[1].modes[2].vddc = 0xFF02;
    CHECK(!cy_state_from_power_state(table.states[1], 1150, &s));
    PowerState empty;
    CHECK(!cy_state_from_power_state(empty, 1150, &s));
    // Failures.
    in.mpll_reference_10khz = 0;
    CHECK(cy_board_from_bios(o.image, in, table, &board) == CyBoardStatus::NoReference);
    in.mpll_reference_10khz = kRef;
    table.source = PowerTableSource::FirmwareDefault;
    CHECK(cy_board_from_bios(o.image, in, table, &board) == CyBoardStatus::BadPowerTable);
    table.source = PowerTableSource::PowerPlay;
    // A LUT whose entries leave the object.
    amdatomtest::ImageBuilder bad;
    std::vector<uint8_t> cut = gpio_lut(hardware::amd_atom::kVoltageTypeVddc, {{0x1, 900}, {0x2, 1000}}, 0x3);
    cut[5] = 9;
    (void)bad.data(data::kVoltageObjectInfo, cut, 3, 1);
    Opened bo;
    CHECK(bo.open(bad.build()) && cy_board_from_bios(bo.image, in, table, &board) == CyBoardStatus::BadVoltage);
    // No VoltageObjectInfo and no VRAM_Info: no voltage control, dynamic AC timing off.
    amdatomtest::ImageBuilder plain;
    Opened po;
    CHECK(po.open(plain.build()) && cy_board_from_bios(po.image, in, table, &board) == CyBoardStatus::Ok);
    CHECK(!board.vddc_control && !board.memory_info && board.mclk_range_count == 0);
    for (uint32_t st = 0; st <= 3; ++st) CHECK(cy_board_status_name(static_cast<CyBoardStatus>(st)) != nullptr);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// BTC (15.7.1): the Cypress engine with the BTC additions on a Lombok (Turks) board.

// A VBIOS memory-clock table: RAS (varies), MISC1 (varies: the EMRS/MRS entries follow it), CAS (constant).
hardware::amd_atom::AtomMcRegisterTable btc_vbios() {
  hardware::amd_atom::AtomMcRegisterTable t;
  t.register_count = 3;
  t.registers[0].index = static_cast<uint16_t>(reg::btc::kMcSeqRasTiming >> 2);
  t.registers[1].index = static_cast<uint16_t>(reg::btc::kMcSeqMisc1 >> 2);
  t.registers[2].index = static_cast<uint16_t>(reg::btc::kMcSeqCasTiming >> 2);
  t.range_count = 3;
  const uint32_t mclk[3] = {40000, 80000, 125000};
  for (uint32_t e = 0; e < 3; ++e) {
    t.ranges[e].max_mclk_10khz = mclk[e];
    t.ranges[e].values[0] = 0x1000 + e;
    t.ranges[e].values[1] = ((0x10u + e) << 16) | (0x20u + e);
    t.ranges[e].values[2] = 0x7777;
  }
  return t;
}

CyBtcBoard btc_board(const hardware::amd_atom::AtomMcRegisterTable* vbios) {
  CyBtcBoard bb;
  bb.ulv = true;
  bb.ulv_level = {15700, 30000, 900, 1000, 0};
  bb.vbios_mc = vbios;
  bb.stutter_threshold_10khz = btc_stutter_threshold(kLombok);
  return bb;
}

void btc_engine() {
  const hardware::amd_atom::AtomMcRegisterTable vbios = btc_vbios();
  Board b(kLombok);
  drivertest::RegisterModel& m = b.gpu.mmio;
  namespace bt = reg::btc;
  m.poke(bt::kMcPmgAutoCfg, 0x00000003);
  m.poke(bt::kMcPmgCmdEmrs, 0xAAAA0000), m.poke(bt::kMcPmgCmdMrs, 0xBBBB0000);
  b.dpm.setup(b.board(), &b.uvd);
  b.dpm.setup_btc(btc_board(&vbios));
  CHECK(b.dpm.enable(b.fw.firmware, Board::boot()) == CyDpmStatus::Ok);
  CHECK(b.dpm.btc() && b.dpm.dynamic_ac_timing() && b.dpm.btc_mc_status() == BtcMcStatus::Ok && !b.dpm.ulv_enabled());
  // No S0/S1 forcing and no ATOM AC timing reads on BTC: the table is the VBIOS's.
  CHECK(b.first_write(eg::kMcSeqCg, 0xFF, cy_dpm::kSeqDramconfS0) == SIZE_MAX && b.atom.ac_calls.empty());
  // The MC table: RAS, MISC1, EMRS, MRS (CAS constant), the _LP shadows as S0.
  CHECK(b.byte(kMcTable) == 4);
  CHECK(b.be16(kMcTable + 4) == (bt::kMcSeqRasTimingLp >> 2) && b.be16(kMcTable + 6) == (bt::kMcSeqRasTiming >> 2));
  CHECK(b.be16(kMcTable + 4 + 8) == (bt::kMcSeqPmgCmdEmrsLp >> 2) && b.be16(kMcTable + 4 + 12) == (bt::kMcSeqPmgCmdMrsLp >> 2));
  // data[1]: the ULV memory clock's entry (30000: entry 0).
  CHECK(b.be32(kMcTable + 0x44 + 64) == 0x1000 && b.be32(kMcTable + 0x44 + 64 + 8) == 0xAAAA0010);
  // Stutter: MC_PMG_AUTO_CFG (bit 9 was clear) and the stutter flag on levels at or below 300 MHz.
  CHECK(m.peek(bt::kMcPmgAutoCfg) == ((0x3u & 0xFFFFFC0B) | 0x204));
  const uint32_t initial = kStateTable + 0xB8, acpi = kStateTable + 0x1D0, ulv = kStateTable + 0x400;
  CHECK((b.byte(level_at(initial, 0) + pl::kMcFlags) & sl::kSmcMcStutterEn) == 0);   // the initial state keeps only the EDC flags
  // ACPI uses MC set 0 on BTC; the ULV state: DC flag, F0, MC set 1, the ULV clocks; the ULV registers.
  CHECK(b.byte(level_at(acpi, 0) + pl::kAcIndex) == 0);
  CHECK(b.byte(ulv) == sl::kPpsmcSwstateFlagDc);
  for (uint32_t i = 0; i < 3; ++i) {
    CHECK(b.byte(level_at(ulv, i) + pl::kArbValue) == cy_dpm::kArbF0 && b.byte(level_at(ulv, i) + pl::kAcIndex) == 1);
    CHECK(b.be32(level_at(ulv, i) + pl::kSclk + 0x14) == 15700 && b.be32(level_at(ulv, i) + pl::kMclk + 0x20) == 30000);
  }
  CHECK(m.peek(bt::kCgUlvControl) == 0x1450 && m.peek(bt::kCgUlvParameter) == 0x00040035);
  // Clock gating: the Turks enable sequences ran (their last entries hold).
  const BtcCgSequences cg = btc_cg_sequences(b.c);
  const power_tables::CgEntry& cg_last = cg.mgcg_enable[cg.mgcg_enable.size() - 1];
  CHECK((m.peek(cg_last.offset) & cg_last.mask) == (cg_last.value & cg_last.mask));
  CHECK(b.messages_copy() == std::vector<uint8_t>({kMsgNoDisplay}));

  // A switch to a state whose low level is the ULV level: DisableULV first, the boot timings in set 0, EnableULV last.
  b.clear_messages();
  b.atom.dram_calls.clear();
  CyState perf = Board::performance();
  perf.levels[0] = {15700, 30000, 900, 1000, 0};
  CHECK(b.dpm.set_state(perf) == CyDpmStatus::Ok);
  CHECK(b.messages_copy() == std::vector<uint8_t>({kMsgDisableUlv, kMsgNoForced, kMsgTwoLevels, kMsgHalt, kMsgResume, kMsgSwitch, kMsgEnableUlv}));
  CHECK(b.dpm.ulv_enabled() && b.sram_model.word(kSoftRegs + 0x9C) == 0);
  CHECK((b.byte(level_at(kStateTable + 0x2E8, 0) + pl::kMcFlags) & sl::kSmcMcStutterEn) != 0);   // 300 MHz: stutter
  CHECK(!b.atom.dram_calls.empty() && b.atom.dram_calls.front() == std::make_pair(15700u, 30000u));
  CHECK(b.atom.dram_calls.back() == std::make_pair(15700u, 30000u));   // the ULV timings into set 0 last
  CHECK(eg::kMcArbBurstTime_State0.take(static_cast<uint32_t>(m.peek(eg::kMcArbBurstTime))) == cy_burst_time(true, 15700, 30000));
  // A UVD state: the soft register is 1 and the thresholds are BTC's UVD values; its low memory clock is not the ULV one: no ULV.
  b.clear_messages();
  CyState video = Board::performance();
  video.uvd = true;
  video.levels[0].mclk_10khz = 35000;   // not the ULV memory clock
  CHECK(b.dpm.set_state(video) == CyDpmStatus::Ok);
  CHECK(b.sram_model.word(kSoftRegs + 0x9C) == 1);
  const std::vector<uint8_t> msgs = b.messages_copy();
  CHECK(!msgs.empty() && msgs.front() == kMsgDisableUlv && msgs.back() == kMsgSwitch && !b.dpm.ulv_enabled());
  const UAndP low = calculate_u_and_p(1000, kRef, 16), high = calculate_u_and_p(400000, kRef, 16);
  uint32_t at[3];
  CHECK(cy_thresholds(video, low.p, high.p, at, btc_activity(true, true)));
  const uint32_t driver = kStateTable + 0x2E8;
  CHECK(b.be32(level_at(driver, 1) + pl::kAT) == at[1]);
  // The stutter flag: 90000 and 120000 are above the threshold.
  CHECK((b.byte(level_at(driver, 2) + pl::kMcFlags) & sl::kSmcMcStutterEn) == 0);
  // DisableULV refused: the switch fails before anything else changes.
  b.refuse.insert(kMsgDisableUlv);
  CHECK(b.dpm.set_state(perf) == CyDpmStatus::SmcFailed);
  b.refuse.clear();
  CHECK(b.dpm.set_state(perf) == CyDpmStatus::Ok && b.dpm.ulv_enabled());
  // Disable: DisableULV, the disable sequences.
  b.clear_messages();
  b.dpm.disable();
  CHECK(!b.dpm.enabled() && !b.dpm.ulv_enabled());
  const std::vector<uint8_t> off = b.messages_copy();
  CHECK(!off.empty() && off.front() == kMsgDisableUlv);
  const power_tables::CgEntry& cg_off = cg.mgcg_disable[cg.mgcg_disable.size() - 1];
  CHECK((m.peek(cg_off.offset) & cg_off.mask) == (cg_off.value & cg_off.mask));
  CHECK(b.sram_model.bad_accesses() == 0);

  {  // No VBIOS table: no dynamic AC timing, the levels use set 0; Barts has no stutter.
    Board n(kBarts);
    n.gpu.mmio.poke(bt::kMcPmgAutoCfg, 0x3);
    CyBtcBoard bb = btc_board(nullptr);
    bb.stutter_threshold_10khz = btc_stutter_threshold(kBarts);
    n.dpm.setup(n.board(), &n.uvd);
    n.dpm.setup_btc(bb);
    CHECK(n.dpm.enable(n.fw.firmware, Board::boot()) == CyDpmStatus::Ok);
    CHECK(!n.dpm.dynamic_ac_timing() && n.dpm.btc_mc_status() == BtcMcStatus::NoRanges);
    CHECK(n.byte(level_at(kStateTable + 0x400, 0) + pl::kAcIndex) == 0 && n.gpu.mmio.peek(bt::kMcPmgAutoCfg) == 0x3);
    CHECK((n.byte(level_at(kStateTable + 0xB8, 0) + pl::kMcFlags) & sl::kSmcMcStutterEn) == 0);
  }
  {  // A VBIOS table with 17 changing registers: dynamic AC timing off, the reason kept.
    hardware::amd_atom::AtomMcRegisterTable wide;
    wide.register_count = 17;
    wide.range_count = 2;
    for (uint32_t r = 0; r < 17; ++r) {
      wide.registers[r].index = static_cast<uint16_t>(0x2800 / 4 + r);
      wide.ranges[0].values[r] = r, wide.ranges[1].values[r] = r + 1;
    }
    Board w(kTurks);
    w.dpm.setup(w.board(), &w.uvd);
    w.dpm.setup_btc(btc_board(&wide));
    CHECK(w.dpm.enable(w.fw.firmware, Board::boot()) == CyDpmStatus::Ok);
    CHECK(!w.dpm.dynamic_ac_timing() && w.dpm.btc_mc_status() == BtcMcStatus::TooManyRegisters);
  }
  {  // No ULV level: no ULV messages in the switch.
    Board u(kTurks);
    CyBtcBoard bb = btc_board(&vbios);
    bb.ulv = false;
    u.dpm.setup(u.board(), &u.uvd);
    u.dpm.setup_btc(bb);
    CHECK(u.dpm.enable(u.fw.firmware, Board::boot()) == CyDpmStatus::Ok);
    u.clear_messages();
    CHECK(u.dpm.set_state(perf) == CyDpmStatus::Ok);
    CHECK(u.messages_copy() == std::vector<uint8_t>({kMsgNoForced, kMsgTwoLevels, kMsgHalt, kMsgResume, kMsgSwitch}));
  }
}

// Several threads on one DPM: state changes, forcing and display changes interleave under the DPM's lock.
void threads() {
  Board b;
  CHECK(b.enable() == CyDpmStatus::Ok);
  std::vector<std::thread> workers;
  std::atomic<int> failures{0};
  for (int t = 0; t < 4; ++t) {
    workers.emplace_back([&b, &failures, t] {
      for (int i = 0; i < 6; ++i) {
        CyDpmStatus s = CyDpmStatus::Ok;
        switch ((t + i) % 3) {
          case 0: s = b.dpm.set_state((i & 1) ? Board::performance() : Board::boot()); break;
          case 1: s = b.dpm.force_level(static_cast<CyForcedLevel>(i % 3)); break;
          default: s = b.dpm.display_changed(1u << (i % 6)); break;
        }
        if (s != CyDpmStatus::Ok) failures.fetch_add(1);
      }
    });
  }
  for (std::thread& w : workers) w.join();
  CHECK(failures.load() == 0 && b.dpm.enabled() && b.sram_model.bad_accesses() == 0);
}

}  // namespace

int main() {
  rules();
  images();
  enable_order();
  state_change();
  failures();
  spread_spectrum();
  other_chips();
  vram_and_board();
  btc_engine();
  threads();
  if (g_failed == 0) printf("AmdEvergreenCypressDpmTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
