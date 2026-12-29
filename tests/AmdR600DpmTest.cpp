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

// The R600/R700 DPM power states and arithmetic (docs/Hardware/AMD/R600R700.Dpm.md sections 1-5): the engine of each family; the
// BIOS power states read from a synthetic PowerPlay table (PPLib layout of AtomBios.PowerPlay.md) for RV6xx, RS780 and R7xx with every
// fix-up of section 2; the refusals (R600, no states, no boot state, empty state, bad indices, out of memory with nothing leaked); every
// truncated declared size and every single-bit flip of the table; and the section 4 / 5.2 / 5.4 / 5.7 arithmetic against values worked
// out by hand from the document's formulas.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdR600Alloc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DpmMath.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600PowerStates.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace hardware::amd_atom;
using amd_r600_test::FakeAmdR600Alloc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// ---------------------------------------------------------------------------------------------------------------------------------------
// A PPLib PowerPlay table (frev 4, POWERPLAYTABLE version 1 header), written by offsets from the start of the table (header included).

struct ClockEntry {
  uint32_t sclk = 0, mclk = 0;   // R600 form; RS780: sclk is the low engine clock
  uint32_t sclk_high = 0;        // RS780
  uint16_t vddc = 0;             // R600: mV; RS780: voltage code
  uint32_t flags = 0;
};
struct NonClockEntry {
  uint16_t classification = 0, classification2 = 0;
  uint32_t caps = 0, vclk = 0, dclk = 0;
};
struct StateEntry {
  uint8_t non_clock = 0;
  std::vector<uint8_t> clocks;
};
struct TableSpec {
  bool rs780 = false;
  uint8_t non_clock_size = 24;
  uint8_t state_entry_size = 4;   // non-clock index + 3 clock indices
  uint16_t backbias_time = 0, voltage_time = 0;
  uint32_t platform_caps = 0;
  std::vector<StateEntry> states;
  std::vector<ClockEntry> clocks;
  std::vector<NonClockEntry> non_clocks;
};

struct Body {
  std::vector<uint8_t> bytes;   // without the 4-byte table header (the builder adds it)
  void grow(uint32_t end) { if (bytes.size() < end - 4) bytes.resize(end - 4, 0); }
  void u8(uint32_t at, uint32_t v) { grow(at + 1); bytes.at(at - 4) = static_cast<uint8_t>(v); }
  void u16(uint32_t at, uint32_t v) { u8(at, v & 0xFF); u8(at + 1, (v >> 8) & 0xFF); }
  void u32(uint32_t at, uint32_t v) { u16(at, v & 0xFFFF); u16(at + 2, v >> 16); }
  void clock24(uint32_t at, uint32_t v) { u16(at, v & 0xFFFF); u8(at + 2, v >> 16); }
};

constexpr uint32_t kHeaderBytes = 0x25;   // ATOM_PPLIB_POWERPLAYTABLE (version 1)

std::vector<uint8_t> build_table(const TableSpec& spec) {
  Body b;
  const uint32_t clock_size = spec.rs780 ? 20 : 16;
  const uint32_t state_array = 0x30;
  const uint32_t clock_array = state_array + static_cast<uint32_t>(spec.states.size()) * spec.state_entry_size;
  const uint32_t non_clock_array = clock_array + static_cast<uint32_t>(spec.clocks.size()) * clock_size;
  const uint32_t end = non_clock_array + static_cast<uint32_t>(spec.non_clocks.size()) * spec.non_clock_size;
  b.grow(end > kHeaderBytes ? end : kHeaderBytes);
  b.u8(0x04, 1);
  b.u8(0x05, static_cast<uint32_t>(spec.states.size()));
  b.u8(0x06, spec.state_entry_size);
  b.u8(0x07, clock_size);
  b.u8(0x08, spec.non_clock_size);
  b.u16(0x09, state_array);
  b.u16(0x0B, clock_array);
  b.u16(0x0D, non_clock_array);
  b.u16(0x0F, spec.backbias_time);
  b.u16(0x11, spec.voltage_time);
  b.u16(0x13, kHeaderBytes);
  b.u32(0x15, spec.platform_caps);
  for (size_t i = 0; i < spec.states.size(); ++i) {
    const uint32_t at = state_array + static_cast<uint32_t>(i) * spec.state_entry_size;
    b.u8(at, spec.states[i].non_clock);
    for (size_t c = 0; c < spec.states[i].clocks.size() && c + 1 < spec.state_entry_size; ++c) b.u8(at + 1 + static_cast<uint32_t>(c), spec.states[i].clocks[c]);
  }
  for (size_t i = 0; i < spec.clocks.size(); ++i) {
    const uint32_t at = clock_array + static_cast<uint32_t>(i) * clock_size;
    const ClockEntry& c = spec.clocks[i];
    if (spec.rs780) {
      b.clock24(at, c.sclk);
      b.clock24(at + 3, c.sclk_high);
      b.clock24(at + 6, c.mclk);
      b.u16(at + 0x0A, c.vddc);
      b.u32(at + 0x10, c.flags);
    } else {
      b.clock24(at, c.sclk);
      b.clock24(at + 3, c.mclk);
      b.u16(at + 6, c.vddc);
      b.u32(at + 0x0C, c.flags);
    }
  }
  for (size_t i = 0; i < spec.non_clocks.size(); ++i) {
    const uint32_t at = non_clock_array + static_cast<uint32_t>(i) * spec.non_clock_size;
    const NonClockEntry& n = spec.non_clocks[i];
    b.u16(at, n.classification);
    b.u32(at + 4, n.caps);
    if (spec.non_clock_size >= 11) b.u16(at + 9, n.classification2);
    if (spec.non_clock_size >= 24) {
      b.u32(at + 11, n.vclk);
      b.u32(at + 15, n.dclk);
    }
  }
  return b.bytes;
}

struct Opened {
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  AmdAtomPowerPlay powerplay;
  AtomError image_error = AtomError::None, powerplay_error = AtomError::None;
};

void open_bytes(Opened& o) {
  o.image_error = o.image.open(ConstByteView(o.bytes.data(), o.bytes.size()));
  o.powerplay_error = o.image_error == AtomError::None ? o.powerplay.open(o.image) : o.image_error;
}

bool open_table(const std::vector<uint8_t>& body, Opened& o) {
  amdatomtest::ImageBuilder b;
  (void)b.data(data::kPowerPlayInfo, body, 4, 1);
  o.bytes = b.build();
  open_bytes(o);
  return o.powerplay_error == AtomError::None;
}

uint32_t table_offset(const std::vector<uint8_t>& bytes) {
  const uint32_t at = amdatomtest::ImageBuilder::kMasterData + 4 + 2 * data::kPowerPlayInfo;
  return bytes[at] | (bytes[at + 1] << 8);
}

AmdR600PowerInputs inputs(uint16_t max_vddc = 1250) {
  AmdR600PowerInputs in;
  in.default_sclk = 60000;
  in.default_mclk = 70000;
  in.default_vddc = 1200;
  in.max_vddc = max_vddc;
  return in;
}

// Three states: boot, performance (with the 0xFF01 placeholder and a gen 2 level at 1050 mV), and a UVD state without UVD clocks.
TableSpec rv6xx_spec() {
  TableSpec s;
  s.backbias_time = 0;
  s.voltage_time = 500;
  s.platform_caps = dpm_caps::kBackBias | dpm_caps::kStepVddc;
  s.clocks = {
      {11000, 40000, 0, 900, 0},
      {30000, 50000, 0, 1000, dpm_flags::kPcieGen2},
      {50000, 60000, 0, 1050, dpm_flags::kPcieGen2 | dpm_flags::kBackBias},
      {70000, 80000, 0, 0xFF01, dpm_flags::kPcieGen2},
      {40000, 45000, 0, 1100, dpm_flags::kPcieGen2 | dpm_flags::kUvdSafe},
  };
  s.non_clocks = {
      {dpm_class::kBoot | 1, 0, 0x11, 0, 0},
      {5, 0, 0x22, 0, 0},
      {dpm_class::kUvd, 0, 0x33, 0, 0},
  };
  s.states = {{0, {0, 1, 2}}, {1, {1, 2, 3}}, {2, {4, 4, 4}}};
  return s;
}

void test_engines() {
  CHECK(dpm_engine(AmdR600Chip::for_tests(Family::R600, 0x9400)) == AmdR600DpmEngine::None);
  for (Family f : {Family::RV610, Family::RV630, Family::RV670, Family::RV620, Family::RV635}) {
    CHECK(dpm_engine(AmdR600Chip::for_tests(f, 0x9500)) == AmdR600DpmEngine::Rv6xx);
  }
  CHECK(dpm_engine(AmdR600Chip::for_tests(Family::RS780, 0x9610, true)) == AmdR600DpmEngine::Rs780);
  CHECK(dpm_engine(AmdR600Chip::for_tests(Family::RS880, 0x9710, true)) == AmdR600DpmEngine::Rs780);
  for (Family f : {Family::RV770, Family::RV730, Family::RV710, Family::RV740}) {
    CHECK(dpm_engine(AmdR600Chip::for_tests(f, 0x9440)) == AmdR600DpmEngine::Rv770);
  }
}

void test_rv6xx() {
  FakeAmdR600Alloc alloc;
  {
    Opened o;
    CHECK(open_table(build_table(rv6xx_spec()), o));
    AmdR600PowerTable t(alloc);
    const AmdR600Chip chip = AmdR600Chip::for_tests(Family::RV670, 0x9501);
    CHECK(t.parse(chip, o.powerplay, inputs()) == AmdR600PowerStatus::Ok);
    CHECK(t.engine() == AmdR600DpmEngine::Rv6xx && t.count() == 3);
    CHECK(t.boot_index() == 0 && t.has_uvd_state() && t.uvd_index() == 2);
    // Boot state: every level runs the firmware-info clocks; RV6xx keeps the BIOS voltages.
    const AmdR600PowerState& boot = t.boot_state();
    CHECK(boot.boot() && boot.level_count == 3 && boot.caps == 0x11);
    for (uint32_t l = 0; l < 3; ++l) CHECK(boot.levels[l].sclk == 60000 && boot.levels[l].mclk == 70000);
    CHECK(boot.levels[0].vddc == 900 && boot.levels[1].vddc == 1000 && boot.levels[2].vddc == 1050);
    // RV670 keeps gen 2 below 1100 mV.
    CHECK(boot.levels[1].flags == dpm_flags::kPcieGen2);
    // Performance state: the levels as given, 0xFF01 replaced by the maximum.
    const AmdR600PowerState& perf = t.state(1);
    CHECK(perf.levels[0].sclk == 30000 && perf.levels[0].mclk == 50000 && perf.levels[0].vddc == 1000);
    CHECK(perf.level(AmdR600DpmLevel::Medium).sclk == 50000 && perf.level(AmdR600DpmLevel::Medium).flags == (dpm_flags::kPcieGen2 | dpm_flags::kBackBias));
    CHECK(perf.level(AmdR600DpmLevel::High).sclk == 70000 && perf.level(AmdR600DpmLevel::High).vddc == 1250);
    CHECK(perf.vclk == 0 && perf.dclk == 0);
    // UVD state without clocks: the RV6xx defaults.
    const AmdR600PowerState& uvd = t.state(2);
    CHECK(uvd.uses_uvd() && uvd.vclk == 40000 && uvd.dclk == 30000);
    // Header: caps, the given voltage time, the zero back-bias time replaced by 1000 us.
    CHECK(t.platform_caps() == (dpm_caps::kBackBias | dpm_caps::kStepVddc) && t.has_cap(dpm_caps::kStepVddc) && !t.has_cap(dpm_caps::kAspmL1));
    CHECK(t.voltage_response_us() == 500 && t.backbias_response_us() == 1000);
    // RV6xx keeps no R7xx facts.
    CHECK(!t.has_acpi() && t.min_vddc_in_table() == 0 && t.max_vddc_in_table() == 0);

    // No maximum reported: the placeholder stays.
    CHECK(t.parse(chip, o.powerplay, inputs(0)) == AmdR600PowerStatus::Ok);
    CHECK(t.state(1).levels[2].vddc == 0xFF01);
  }
  {
    // RV610 and RV630 drop gen 2 below 1100 mV (1000 and 1050 mV), keep it at 1100 mV and above (the UVD state's 1100, the
    // replaced 0xFF01).
    for (Family f : {Family::RV610, Family::RV630}) {
      Opened o;
      CHECK(open_table(build_table(rv6xx_spec()), o));
      AmdR600PowerTable t(alloc);
      CHECK(t.parse(AmdR600Chip::for_tests(f, 0x94C1), o.powerplay, inputs()) == AmdR600PowerStatus::Ok);
      CHECK(t.state(1).levels[0].flags == 0);
      CHECK(t.state(1).levels[1].flags == dpm_flags::kBackBias);
      CHECK(t.state(1).levels[2].flags == dpm_flags::kPcieGen2);
      CHECK(t.state(2).levels[0].flags == (dpm_flags::kPcieGen2 | dpm_flags::kUvdSafe));
      // The placeholder is replaced before the gen 2 test: without a maximum 0xFF01 (> 1100) keeps gen 2 too.
      CHECK(t.parse(AmdR600Chip::for_tests(f, 0x94C1), o.powerplay, inputs(1000)) == AmdR600PowerStatus::Ok);
      CHECK(t.state(1).levels[2].vddc == 1000 && t.state(1).levels[2].flags == 0);
    }
  }
  CHECK(alloc.live() == 0);
}

void test_rv770() {
  FakeAmdR600Alloc alloc;
  {
    TableSpec s;
    s.backbias_time = 300;
    s.voltage_time = 0;
    s.clocks = {
        {15000, 25000, 0, 950, 0},
        {50000, 90000, 0, 1100, dpm_flags::kPcieGen2},
        {75000, 90000, 0, 1260, dpm_flags::kPcieGen2 | dpm_flags::kLowPower},
        {12000, 25000, 0, 900, dpm_flags::kPcieGen2},
        {12000, 25000, 0, 0xFF01, 0},
    };
    s.non_clocks = {
        {dpm_class::kBoot, 0, 0, 0, 0},
        {5, 0, 0, 0, 0},
        {dpm_class::kAcpi, 0, 0, 0, 0},
        {dpm_class::kUvd, 0, 0, 60000, 0},   // a zero DCLK: both clocks get the defaults
        {0, dpm_class::kMvc2, 0, 0, 0},      // MVC: a video state, but not "the" UVD state
        {dpm_class::kHd, 0, 0, 61000, 51000},
    };
    // Boot (2 levels only), performance, ACPI (one level, gen 2), UVD, MVC, HD with clocks.
    s.states = {{0, {0, 1}}, {1, {0, 1, 2}}, {2, {3}}, {3, {0, 1, 2}}, {4, {4, 4, 4}}, {5, {0, 0, 0}}};
    // Entries of 4 bytes: the short states keep their unused index bytes 0.
    Opened o;
    CHECK(open_table(build_table(s), o));
    AmdR600PowerTable t(alloc);
    CHECK(t.parse(AmdR600Chip::for_tests(Family::RV770, 0x9440), o.powerplay, inputs()) == AmdR600PowerStatus::Ok);
    CHECK(t.engine() == AmdR600DpmEngine::Rv770 && t.count() == 6);
    // Every state has three clock indices in the table (entry size 4); the short lists were padded with index 0.
    const AmdR600PowerState& boot = t.boot_state();
    CHECK(boot.level_count == 3);
    for (uint32_t l = 0; l < 3; ++l) CHECK(boot.levels[l].sclk == 60000 && boot.levels[l].mclk == 70000 && boot.levels[l].vddc == 1200);
    CHECK(t.has_acpi());
    // The ACPI state's last level is index 0 (padding) here: 950 mV without gen 2.
    CHECK(t.acpi_vddc() == 950 && !t.acpi_pcie_gen2());
    CHECK(t.has_uvd_state() && t.uvd_index() == 3);
    CHECK(t.state(3).vclk == 53300 && t.state(3).dclk == 40000);
    CHECK(t.state(4).uses_uvd() && !t.state(4).uvd_state() && t.state(4).vclk == 53300 && t.state(4).dclk == 40000);
    CHECK(t.state(5).vclk == 61000 && t.state(5).dclk == 51000);
    // The MVC state's 0xFF01 levels are replaced by the 1250 mV maximum; the range covers every level read (the ACPI state's 900 mV).
    CHECK(t.state(4).levels[0].vddc == 1250);
    CHECK(t.min_vddc_in_table() == 900 && t.max_vddc_in_table() == 1260);
    CHECK(t.voltage_response_us() == 1000 && t.backbias_response_us() == 300);
    CHECK(t.state(1).levels[2].flags == (dpm_flags::kPcieGen2 | dpm_flags::kLowPower));

    // An ACPI state with one level at gen 2: entry size 2 (non-clock + one clock index).
    TableSpec a;
    a.state_entry_size = 2;
    a.clocks = {{12000, 25000, 0, 900, dpm_flags::kPcieGen2}, {60000, 90000, 0, 1150, 0}};
    a.non_clocks = {{dpm_class::kBoot, 0, 0, 0, 0}, {dpm_class::kAcpi, 0, 0, 0, 0}};
    a.states = {{0, {1}}, {1, {0}}};
    Opened oa;
    CHECK(open_table(build_table(a), oa));
    CHECK(t.parse(AmdR600Chip::for_tests(Family::RV730, 0x9480), oa.powerplay, inputs()) == AmdR600PowerStatus::Ok);
    CHECK(t.count() == 2 && t.state(1).level_count == 1 && t.state(1).levels[1].sclk == 0);
    CHECK(t.has_acpi() && t.acpi_vddc() == 900 && t.acpi_pcie_gen2());
    CHECK(t.min_vddc_in_table() == 900 && t.max_vddc_in_table() == 1200);
    CHECK(!t.has_uvd_state());

    // More than three clock indices: only the first three are levels.
    TableSpec m;
    m.state_entry_size = 6;
    m.clocks = {{10000, 1, 0, 900, 0}, {20000, 2, 0, 1000, 0}, {30000, 3, 0, 1100, 0}, {40000, 4, 0, 1300, 0}};
    m.non_clocks = {{5, 0, 0, 0, 0}, {dpm_class::kBoot, 0, 0, 0, 0}};
    m.states = {{0, {0, 1, 2, 3, 3}}, {1, {0}}};
    Opened om;
    CHECK(open_table(build_table(m), om));
    CHECK(t.parse(AmdR600Chip::for_tests(Family::RV740, 0x94A0), om.powerplay, inputs()) == AmdR600PowerStatus::Ok);
    CHECK(t.state(0).level_count == 3 && t.state(0).levels[2].sclk == 30000 && t.boot_index() == 1);
    CHECK(t.max_vddc_in_table() == 1200 && t.min_vddc_in_table() == 900);
  }
  CHECK(alloc.live() == 0);
}

void test_rs780() {
  FakeAmdR600Alloc alloc;
  {
    TableSpec s;
    s.rs780 = true;
    s.state_entry_size = 2;
    s.non_clock_size = 12;   // version 1 entries: no UVD clocks
    s.clocks = {
        {20000, 0, 50000, 0, 0},
        {20000, 0, 50000, 1, 0x4},
        {20000, 0, 50000, 2, 0},
        {30000, 0, 70000, 3, 0x1},
        {30000, 0, 70000, 7, 0},
    };
    s.non_clocks = {{dpm_class::kBoot, 0, 0, 0, 0}, {5, 0, 0, 0, 0}, {dpm_class::kSd, 0, 0, 0, 0}};
    s.states = {{0, {0}}, {1, {0}}, {1, {1}}, {1, {2}}, {1, {3}}, {2, {4}}};
    Opened o;
    CHECK(open_table(build_table(s), o));
    AmdR600PowerTable t(alloc);
    CHECK(t.parse(AmdR600Chip::for_tests(Family::RS780, 0x9610, true), o.powerplay, inputs()) == AmdR600PowerStatus::Ok);
    CHECK(t.engine() == AmdR600DpmEngine::Rs780 && t.count() == 6);
    const AmdR600PowerState& boot = t.boot_state();
    CHECK(boot.sclk_low == 60000 && boot.sclk_high == 60000 && boot.min_voltage == AmdR600Rs780Voltage::High &&
          boot.max_voltage == AmdR600Rs780Voltage::High && boot.level_count == 1);
    CHECK(t.state(1).sclk_low == 20000 && t.state(1).sclk_high == 50000);
    CHECK(t.state(1).min_voltage == AmdR600Rs780Voltage::Unknown && t.state(1).max_voltage == AmdR600Rs780Voltage::Unknown);
    CHECK(t.state(2).min_voltage == AmdR600Rs780Voltage::Low && t.state(2).max_voltage == AmdR600Rs780Voltage::Low && t.state(2).rs780_flags == 0x4);
    CHECK(t.state(3).min_voltage == AmdR600Rs780Voltage::High && t.state(3).max_voltage == AmdR600Rs780Voltage::High);
    CHECK(t.state(4).min_voltage == AmdR600Rs780Voltage::Low && t.state(4).max_voltage == AmdR600Rs780Voltage::High && t.state(4).sclk_high == 70000);
    CHECK(t.state(5).min_voltage == AmdR600Rs780Voltage::Unknown && t.state(5).max_voltage == AmdR600Rs780Voltage::Unknown);
    // The SD state has version 1 entries without clocks: the RS780 defaults.
    CHECK(t.state(5).vclk == 53300 && t.state(5).dclk == 40000 && !t.has_uvd_state());
    // RS780 keeps no R6xx levels.
    CHECK(t.state(1).levels[0].sclk == 0);
  }
  CHECK(alloc.live() == 0);
}

void test_refusals() {
  FakeAmdR600Alloc alloc;
  const AmdR600Chip rv670 = AmdR600Chip::for_tests(Family::RV670, 0x9501);
  {
    Opened o;
    CHECK(open_table(build_table(rv6xx_spec()), o));
    AmdR600PowerTable t(alloc);
    CHECK(t.parse(AmdR600Chip::for_tests(Family::R600, 0x9400), o.powerplay, inputs()) == AmdR600PowerStatus::NoDpm);
    CHECK(t.count() == 0);
    // A table that was never opened has no states.
    AmdAtomPowerPlay closed;
    CHECK(t.parse(rv670, closed, inputs()) == AmdR600PowerStatus::NoStates);
  }
  {
    TableSpec s = rv6xx_spec();
    s.states.clear();
    Opened o;
    CHECK(open_table(build_table(s), o));
    AmdR600PowerTable t(alloc);
    CHECK(t.parse(rv670, o.powerplay, inputs()) == AmdR600PowerStatus::NoStates);
  }
  {
    TableSpec s = rv6xx_spec();
    s.non_clocks[0].classification = 1;   // no boot state
    Opened o;
    CHECK(open_table(build_table(s), o));
    AmdR600PowerTable t(alloc);
    CHECK(t.parse(rv670, o.powerplay, inputs()) == AmdR600PowerStatus::NoBootState);
    CHECK(t.count() == 0 && !t.has_uvd_state());
  }
  {
    TableSpec s = rv6xx_spec();
    s.state_entry_size = 1;   // a non-clock index and no clock index
    Opened o;
    CHECK(open_table(build_table(s), o));
    AmdR600PowerTable t(alloc);
    CHECK(t.parse(rv670, o.powerplay, inputs()) == AmdR600PowerStatus::EmptyState);
  }
  {
    TableSpec s = rv6xx_spec();
    s.states[1].clocks[2] = 200;   // a clock index beyond the table
    Opened o;
    CHECK(open_table(build_table(s), o));
    AmdR600PowerTable t(alloc);
    CHECK(t.parse(rv670, o.powerplay, inputs()) == AmdR600PowerStatus::TableError);
    CHECK(t.atom_error() == AtomError::TableMalformed && t.count() == 0);
  }
  {
    TableSpec s = rv6xx_spec();
    s.states[2].non_clock = 90;   // a non-clock index beyond the table
    Opened o;
    CHECK(open_table(build_table(s), o));
    AmdR600PowerTable t(alloc);
    CHECK(t.parse(rv670, o.powerplay, inputs()) == AmdR600PowerStatus::TableError);
    // A good parse afterwards clears the error.
    Opened good;
    CHECK(open_table(build_table(rv6xx_spec()), good));
    CHECK(t.parse(rv670, good.powerplay, inputs()) == AmdR600PowerStatus::Ok && t.atom_error() == AtomError::None);
  }
  {
    // Out of memory at the reservation: nothing kept, nothing leaked.
    Opened o;
    CHECK(open_table(build_table(rv6xx_spec()), o));
    {
      AmdR600PowerTable t(alloc);
      alloc.fail_after(0);
      CHECK(t.parse(rv670, o.powerplay, inputs()) == AmdR600PowerStatus::OutOfMemory);
      CHECK(t.count() == 0);
      alloc.fail_after(-1);
      CHECK(t.parse(rv670, o.powerplay, inputs()) == AmdR600PowerStatus::Ok && t.count() == 3);
    }
    CHECK(alloc.live() == 0);
  }
}

// Checks a successful parse for internal consistency (used on damaged tables).
bool consistent(const AmdR600PowerTable& t) {
  if (t.count() == 0 || t.boot_index() >= t.count() || !t.boot_state().boot()) return false;
  if (t.has_uvd_state() && (t.uvd_index() >= t.count() || !t.state(t.uvd_index()).uvd_state())) return false;
  for (uint32_t i = 0; i < t.count(); ++i) {
    const AmdR600PowerState& s = t.state(i);
    if (s.level_count == 0 || s.level_count > kDpmLevels) return false;
    if (s.uses_uvd() && (s.vclk == 0 || s.dclk == 0)) return false;
  }
  return t.voltage_response_us() != 0 && t.backbias_response_us() != 0 && t.min_vddc_in_table() <= t.max_vddc_in_table();
}

void test_truncation_and_flips() {
  FakeAmdR600Alloc alloc;
  struct Case {
    Family family;
    bool igp;
    TableSpec spec;
  };
  TableSpec rs = rv6xx_spec();
  rs.rs780 = true;
  rs.state_entry_size = 2;
  for (auto& st : rs.states) st.clocks.resize(1);
  std::vector<Case> cases = {{Family::RV670, false, rv6xx_spec()}, {Family::RV770, false, rv6xx_spec()}, {Family::RS780, true, rs}};
  for (const Case& c : cases) {
    const AmdR600Chip chip = AmdR600Chip::for_tests(c.family, 0x9501, c.igp);
    const std::vector<uint8_t> body = build_table(c.spec);
    Opened full;
    CHECK(open_table(body, full));
    AmdR600PowerTable reference(alloc);
    CHECK(reference.parse(chip, full.powerplay, inputs()) == AmdR600PowerStatus::Ok);
    const uint32_t table_at = table_offset(full.bytes);
    const uint32_t table_size = static_cast<uint32_t>(body.size()) + 4;

    // Every declared size of the table, from no body at all to one byte short: either refused or (where the cut leaves every
    // entry the states use) the same states.
    uint32_t ok_cuts = 0;
    for (uint32_t size = 4; size < table_size; ++size) {
      Opened o;
      o.bytes = full.bytes;
      amdatomtest::put16(o.bytes, table_at, size);
      open_bytes(o);
      if (o.powerplay_error != AtomError::None) continue;
      AmdR600PowerTable t(alloc);
      const AmdR600PowerStatus st = t.parse(chip, o.powerplay, inputs());
      if (st == AmdR600PowerStatus::Ok) {
        ++ok_cuts;
        CHECK(consistent(t) && t.count() == reference.count());
      } else {
        CHECK(t.count() == 0);
      }
    }
    CHECK(ok_cuts == 0);   // the last non-clock entry ends the table: no shorter size holds every entry

    // Every single-bit flip in the table (header and body): no crash, no sanitizer report, and a consistent result when accepted.
    uint32_t accepted = 0, refused = 0;
    for (uint32_t byte = 0; byte < table_size; ++byte) {
      for (uint32_t bit = 0; bit < 8; ++bit) {
        Opened o;
        o.bytes = full.bytes;
        o.bytes[table_at + byte] ^= static_cast<uint8_t>(1u << bit);
        open_bytes(o);
        if (o.powerplay_error != AtomError::None) {
          ++refused;
          continue;
        }
        AmdR600PowerTable t(alloc);
        const AmdR600PowerStatus st = t.parse(chip, o.powerplay, inputs());
        if (st == AmdR600PowerStatus::Ok) {
          ++accepted;
          CHECK(consistent(t));
        } else {
          ++refused;
          CHECK(t.count() == 0);
        }
      }
    }
    CHECK(accepted > 0 && refused > 0);
  }
  CHECK(alloc.live() == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Arithmetic

void test_period_and_delays() {
  AmdR600DpmPeriod p;
  // 10000 us at 27 MHz: 270000 cycles, >> 16 = 4 (3 bits), unit 2, period 270000 / 16.
  CHECK(dpm_period(10000, 2700, &p) && p.bsp == 16875 && p.bsu == 2);
  CHECK(p.register_value() == (16875u | 2u << 16));
  // Short interval: below 2^16 cycles the unit is (0 + 1) / 2 = 0.
  CHECK(dpm_period(100, 2700, &p) && p.bsp == 2700 && p.bsu == 0);
  // Exactly 2^16 cycles: (1 + 1) / 2 = 1.
  CHECK(dpm_period(65536, 100, &p) && p.bsp == 16384 && p.bsu == 1);
  CHECK(!dpm_period(10000, 0, &p) && p.bsp == 0 && p.bsu == 0);
  // The longest interval: 2^32 - 1 us at 2^32 - 1: about 1.8e17 cycles; >> 16 needs 42 bits, unit 21 does not fit BSU.
  CHECK(!dpm_period(0xFFFFFFFF, 0xFFFFFFFF, &p));
  // Unit 15 (the largest) holds cycles >> 16 of up to 30 bits; 31 bits need unit 16.
  CHECK(dpm_period(0xFFFFFFFF, 819200, &p) && p.bsu == 15 && p.bsp < 0x10000);
  CHECK(dpm_period(0xFFFFFFFF, 1638400, &p) && p.bsu == 15 && p.bsp < 0x10000);
  CHECK(!dpm_period(0xFFFFFFFF, 1700000, &p));

  CHECK(dpm_threshold_units(25, 16875) == 2109 && dpm_threshold_units(0, 16875) == 0 && dpm_threshold_units(100, 0xFFFF) == 0x7FFF);
  // 1000 us at 27 MHz: 27000 cycles in units of 4^3.
  CHECK(dpm_delay_count(1000, 2700, 3) == 421 && dpm_delay_count(1000, 2700, 0) == 27000);
  uint32_t vid_rt = 0;
  CHECK(dpm_vid_rt(1000, 1000, 2700, &vid_rt) && vid_rt == (421u | 3u << 13 | 14u << 24));
  // A voltage response time that does not fit VID_CRT (13 bits), and a back-bias one that does not fit BRT (8 bits).
  CHECK(!dpm_vid_rt(65535, 1000, 100000, &vid_rt) && vid_rt == 0);
  CHECK(!dpm_vid_rt(1000, 65535, 2700, &vid_rt));

  CHECK(dpm_trend_coefficient(0) == (0x24u | 0x24u << 10));
  for (uint32_t i = 1; i < dpm_default::kTrendCoefficients; ++i) CHECK(dpm_trend_coefficient(i) == (0x22u | 0x22u << 10));
}

void test_thresholds() {
  // l 300 MHz, m 500 MHz, h 700 MHz (worked by hand from 5.7).
  AmdR600ActivityThresholds t = rv6xx_activity_thresholds(30000, 50000, 70000);
  CHECK(t.lp[0] == 0 && t.lp[1] == 15 && t.lp[2] == 41);
  CHECK(t.rp[0] == 28 && t.rp[1] == 64 && t.rp[2] == 100);
  CHECK(t.cg_rt(16875) == (2362u | 5400u << 16));
  CHECK(t.cg_lt(16875) == (3459u | 1265u << 16));
  // Equal clocks.
  t = rv6xx_activity_thresholds(50000, 50000, 50000);
  CHECK(t.lp[1] == 15 && t.rp[0] == 21);
  // A zero denominator leaves the pair 0.
  t = rv6xx_activity_thresholds(0, 0, 0);
  CHECK(t.lp[1] == 0 && t.rp[0] == 0 && t.lp[2] == 0 && t.rp[1] == 0 && t.rp[2] == 100);
  // h = 0: lp[2] would be 108: clamped to 100; rp[1] = 5.
  t = rv6xx_activity_thresholds(30000, 50000, 0);
  CHECK(t.lp[2] == 100 && t.rp[1] == 5);
}

void test_steps() {
  AmdR600EngineDividers d;
  d.post_div_enabled = true;
  d.post_div_low = 1;
  d.post_div_high = 2;
  AmdR600SclkPair p = sclk_pair(30000, d);
  CHECK(p.post_div == 5 && p.vco == 150000);
  d.post_div_enabled = false;
  p = sclk_pair(30000, d);
  CHECK(p.post_div == 1 && p.vco == 30000);

  CHECK(sclk_step_time(4) == 256 && sclk_step_time(1) == 64 && sclk_step_time(3) == 192);
  AmdR600StepContext ctx;
  ctx.ref_div = 4;
  ctx.reference_10khz = 2700;
  ctx.fb_scale = 1;
  AmdR600StepEntry e;
  CHECK(encode_sclk_step(AmdR600SclkPair{150000, 5}, ctx, &e));
  CHECK(e.part1 == (0x21u | 111u << 8 | 3u << 16 | 256u << 19));
  CHECK(e.part2 == (1u << 9 | 1u << 31));
  CHECK(encode_sclk_step(AmdR600SclkPair{150000, 1}, ctx, &e) && (e.part1 & 0xFF) == 0 && e.part2 == 1u << 31);
  CHECK(encode_sclk_step(AmdR600SclkPair{150000, 32}, ctx, &e) && (e.part1 & 0xFF) == 0xFF);
  CHECK(encode_sclk_step(AmdR600SclkPair{150000, 2}, ctx, &e) && (e.part1 & 0xFF) == 0 && (e.part2 & (1u << 9)) != 0);
  CHECK(!encode_sclk_step(AmdR600SclkPair{150000, 33}, ctx, &e) && e.part1 == 0 && e.part2 == 0);
  ctx.fb_scale = 0;
  CHECK(!encode_sclk_step(AmdR600SclkPair{600000, 5}, ctx, &e));   // feedback 888
  ctx.ref_div = 9;
  CHECK(!encode_sclk_step(AmdR600SclkPair{50000, 5}, ctx, &e));    // reference field 8
  ctx.ref_div = 0;
  CHECK(!encode_sclk_step(AmdR600SclkPair{50000, 5}, ctx, &e));
  ctx.ref_div = 4;
  ctx.reference_10khz = 0;
  CHECK(!encode_sclk_step(AmdR600SclkPair{50000, 5}, ctx, &e));
  ctx.reference_10khz = 2700;
  CHECK(!encode_sclk_step(AmdR600SclkPair{50000, 0}, ctx, &e));

  // Rising: post divider lowered first, then 20 % VCO steps, the 5 % ending pair, the target.
  AmdR600StepList s;
  CHECK(generate_sclk_steps({100000, 4}, {200000, 2}, 0, &s));
  const AmdR600SclkPair rising[] = {{100000, 4}, {100000, 2}, {120000, 2}, {144000, 2}, {172800, 2}, {190477, 2}, {200000, 2}};
  CHECK(s.count == 7 && s.start == 0 && s.last_entry() == 6);
  for (uint32_t i = 0; i < 7 && i < s.count; ++i) CHECK(s.pairs[i] == rising[i]);
  // Falling, from entry 3: the post divider raised to the target's, VCO steps down, the ending pair above the target.
  CHECK(generate_sclk_steps({200000, 2}, {100000, 4}, 3, &s));
  const AmdR600SclkPair falling[] = {{200000, 2}, {166667, 4}, {138890, 4}, {115742, 4}, {105000, 4}, {100000, 4}};
  CHECK(s.count == 6 && s.last_entry() == 8);
  for (uint32_t i = 0; i < 6 && i < s.count; ++i) CHECK(s.pairs[i] == falling[i]);
  // Same clock: the ending pair lies behind and is skipped.
  CHECK(generate_sclk_steps({100000, 2}, {100000, 2}, 0, &s) && s.count == 2 && s.pairs[0] == s.pairs[1]);
  // Falling to a smaller post divider: the ending pair is behind, the pair of the target VCO with the old post divider comes first.
  CHECK(generate_sclk_steps({300000, 2}, {100000, 1}, 0, &s));
  const AmdR600SclkPair mixed[] = {{300000, 2}, {250000, 2}, {208334, 2}, {173612, 2}, {144677, 2}, {120565, 2}, {100471, 2}, {100000, 2}, {100000, 1}};
  CHECK(s.count == 9);
  for (uint32_t i = 0; i < 9 && i < s.count; ++i) CHECK(s.pairs[i] == mixed[i]);
  // Room: the rising walk needs 7 entries: from entry 13 it ends at 19, from 14 it does not fit.
  CHECK(generate_sclk_steps({100000, 4}, {200000, 2}, 13, &s) && s.last_entry() == 19);
  CHECK(!generate_sclk_steps({100000, 4}, {200000, 2}, 14, &s) && s.count == 0);
  CHECK(!generate_sclk_steps({100000, 4}, {200000, 2}, 20, &s));
  // A zero VCO never moves: the walk ends when the entries run out.
  CHECK(!generate_sclk_steps({0, 1}, {100000, 1}, 0, &s));

  AmdR600StepRange r = sclk_steps_to_invalidate(0, 5);
  CHECK(r.first == 1 && r.count == 4 - 0);
  r = sclk_steps_to_invalidate(2, 3);
  CHECK(r.count == 0);
  r = sclk_steps_to_invalidate(4, 4);
  CHECK(r.count == 0);
  CHECK(sclk_step_part1(0) == 0x648 && sclk_step_part2(0) == 0x64C && sclk_step_part1(19) == 0x648 + 152);
}

void test_memory_timing() {
  // NOOFROWS 3 (bits 4:2): 2^13 rows; MC_SEQ_RESERVE_M & 3 = 1: refresh rate 2^4.
  const uint32_t ramcfg = 3u << 2, reserve = 0xFFFFFFF1;
  AmdR600MemoryTiming m;
  const uint32_t clocks[3] = {30000, 50000, 70000};
  CHECK(rv6xx_memory_timing(clocks, ramcfg, reserve, &m));
  CHECK(m.high_clock == 70000);
  CHECK(m.sqm_ratio == (149u | 89u << 8 | 64u << 16 | 64u << 24));
  CHECK(m.refresh_rate == (8u | 14u << 8 | 20u << 16 | 20u << 24));
  // The high clock limited to low x 0xFF / 0x40.
  const uint32_t limited[3] = {10000, 50000, 70000};
  CHECK(rv6xx_memory_timing(limited, ramcfg, reserve, &m) && m.high_clock == 39843);
  CHECK((m.sqm_ratio & 0xFF) == 254 && ((m.sqm_ratio >> 8) & 0xFF) == 50 && ((m.sqm_ratio >> 16) & 0xFF) == 36);
  // A zero clock, and a medium clock so low that its ratio does not fit 8 bits.
  const uint32_t zero[3] = {30000, 0, 70000}, low_medium[3] = {30000, 1000, 70000};
  CHECK(!rv6xx_memory_timing(zero, ramcfg, reserve, &m) && m.sqm_ratio == 0);
  CHECK(!rv6xx_memory_timing(low_medium, ramcfg, reserve, &m));
  // Refresh values saturate at both ends.
  CHECK(rv6xx_refresh_value(70000, 0, 3) == 0xFF);
  CHECK(rv6xx_refresh_value(10000, 7u << 2, 0) == 0);
  CHECK(rv6xx_refresh_value(30000, ramcfg, 1) == 8);
}

}  // namespace

int main() {
  test_engines();
  test_rv6xx();
  test_rv770();
  test_rs780();
  test_refusals();
  test_truncation_and_flips();
  test_period_and_delays();
  test_thresholds();
  test_steps();
  test_memory_timing();
  if (g_failed) {
    printf("AmdR600DpmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600DpmTest: all passed\n");
  return 0;
}
