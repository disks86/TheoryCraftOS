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

// Host test of the GFX6 discrete DPM start-up, shut-down and state changes (docs/Hardware/AMD/SouthernSeaIslands.md 15.4,
// SouthernSeaIslands.Dpm.md 1.3 and 4.8): the voltage tables from voltage objects (GPIO LUT, SVI2 with its pins, MVDD, the phase LUT, with
// truncations and bit flips), the PowerPlay states (leakage ids, the boot patch, ACPI, ULV, the AC level, the UVD defaults of version-1
// entries, truncations and bit flips), the arbiter-set copy, then on a fake Tahiti the whole start-up (registers, SMC RAM, message order,
// the GFX6 message argument in SMC_SCRATCH0), a state change in the 13 steps of 4.8 with the hooks, the forced levels, the display gap,
// the shut-down with the arbiter back on F0, every failure of the start-up (the SMC left stopped) and several threads at once.
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeAmdSiKvTables.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCiPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmTiming.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSiPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmcLayouts.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

namespace g6 = reg::gfx6;
namespace msg = smc::msg;
namespace pplib = amd_atom::pplib;
namespace st = smc::si::SISLANDS_SMC_STATETABLE;
using Bytes = std::vector<uint8_t>;

uint8_t lo(uint32_t v) { return static_cast<uint8_t>(v); }
uint8_t hi(uint32_t v) { return static_cast<uint8_t>(v >> 8); }
Bytes le16(uint32_t v) { return {lo(v), hi(v)}; }
Bytes le32(uint32_t v) { return {lo(v), hi(v), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)}; }
Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const Bytes& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}
// One voltage object of VOLTAGE_OBJECT_INFO 3.1: type, mode, size, payload.
Bytes object(uint8_t type, uint8_t mode, const Bytes& payload) {
  Bytes out = {type, mode, 0, 0};
  out.insert(out.end(), payload.begin(), payload.end());
  out[2] = lo(static_cast<uint32_t>(out.size()));
  out[3] = hi(static_cast<uint32_t>(out.size()));
  return out;
}
// A GPIO LUT payload: control id, entry count, phase delay, reserved, the mask, then (pattern, mV) records.
Bytes gpio_lut(uint32_t mask, std::initializer_list<std::pair<uint32_t, uint16_t>> entries, uint8_t delay = 15) {
  Bytes out = {7, static_cast<uint8_t>(entries.size()), delay, 0};
  out = cat({out, le32(mask)});
  for (const auto& e : entries) out = cat({out, le32(e.first), le16(e.second)});
  return out;
}
// An SVID2 payload: the load-line, the SVD and SVC pins, reserved.
Bytes svid2(uint8_t svd = 5, uint8_t svc = 6) { return cat({le16(0x1234), {svd, svc}, le32(0)}); }

struct Image {
  Bytes bytes;
  amd_atom::AmdAtomImage image;
  bool open(const std::vector<std::pair<uint8_t, Bytes>>& tables) {
    amdatomtest::ImageBuilder b;
    for (const auto& t : tables) (void)b.data(t.first, t.second, t.first == amd_atom::data::kVoltageObjectInfo ? 3 : 1, 1);
    bytes = b.build();
    return image.open(ConstByteView(bytes.data(), bytes.size())) == amd_atom::AtomError::None;
  }
};

void add_dep(CiDependencyTable* t, uint32_t clock, uint16_t mv) { t->entries[t->count++] = CiClockVoltage{clock, mv}; }

SiVoltageTable table_of(std::initializer_list<uint16_t> values, uint32_t mask) {
  SiVoltageTable t;
  uint32_t i = 0;
  for (uint16_t v : values) {
    t.entries[t.count++] = SiVoltageEntry{v, (i + 1) << 4};
    ++i;
  }
  t.mask_low = mask;
  return t;
}

// The video BIOS services from formulas; each can fail on its n-th call.
struct FakeBios final : IAmdSiCiPmBios {
  int fail_engine_at = -1, fail_arbiter_at = -1;
  int engine_calls = 0, arbiter_calls = 0;
  bool engine_dividers(uint32_t, CiEngineDividers* out) override {
    if (engine_calls++ == fail_engine_at) return false;
    out->ref_div = 1;
    out->pll_post_div = 4;
    return true;
  }
  bool memory_pll(uint32_t, bool, CiMemoryPll* out) override {
    *out = CiMemoryPll{0x123, 0x45, 2, 0x9A, 3, 1, 0x11, false};
    return true;
  }
  bool engine_spread(uint32_t, CiSpread*) override { return false; }
  bool memory_spread(uint32_t, CiSpread*) override { return false; }
  bool arbiter_timing(uint32_t sclk, uint32_t mclk, CiArbTiming* out) override {
    if (arbiter_calls++ == fail_arbiter_at) return false;
    out->dram_timing = 0xA0000000u | sclk;
    out->dram_timing2 = 0xB0000000u | mclk;
    out->burst_time = 0x05;
    return true;
  }
};

struct Hooks final : IAmdSiSiPowerHooks {
  std::vector<std::pair<uint32_t, uint32_t>> uvd, vce;
  std::vector<uint32_t> lanes;
  size_t messages_at_uvd = 0;
  std::vector<uint32_t>* messages = nullptr;
  bool fail_uvd = false;
  bool set_uvd_clocks(uint32_t v, uint32_t d) override {
    uvd.emplace_back(v, d);
    if (messages != nullptr) messages_at_uvd = messages->size();
    return !fail_uvd;
  }
  bool set_vce_clocks(uint32_t e, uint32_t c) override {
    vce.emplace_back(e, c);
    return true;
  }
  uint32_t set_pcie_lanes(uint32_t l) override {
    lanes.push_back(l);
    return l == 16 ? 16 : 8;
  }
};

// A Tahiti board: GPIO VDDC and VDDCI, GDDR5, 27 MHz references (the SiDpm test's facts).
SiDpmFacts tahiti() {
  SiDpmFacts f;
  f.chip = Chip::Tahiti;
  f.device_id = 0x6798;
  f.vddc = table_of({800, 850, 900, 950, 1000, 1050, 1100, 1150, 1200}, 0x00F0);
  f.vddci = table_of({850, 900, 950, 1000, 1050}, 0x0700);
  f.mvdd = table_of({1350, 1500}, 0x1000);
  f.options.vddci_control = true;
  CiPowerPlay& pp = f.powerplay;
  add_dep(&pp.vddc_on_sclk, 30000, 850);
  add_dep(&pp.vddc_on_sclk, 50000, 950);
  add_dep(&pp.vddc_on_sclk, 92500, 1100);
  add_dep(&pp.vddc_on_sclk, 100000, 1150);
  add_dep(&pp.vddci_on_mclk, 15000, 850);
  add_dep(&pp.vddci_on_mclk, 137500, 1000);
  add_dep(&pp.vddc_on_mclk, 15000, 850);
  add_dep(&pp.vddc_on_mclk, 137500, 950);
  f.ac = SiClockVoltageLimits{100000, 137500, 1150, 1000};
  f.dc = SiClockVoltageLimits{50000, 80000, 950, 950};
  f.clocks.spll_func_cntl = 0x00000002u;
  f.clocks.mpll_func_cntl = 0x00000010u;
  f.clocks.mclk_pwrmgt_cntl = 0x00030000u;
  f.clocks.dll_cntl = 0x03000000u;
  f.spll_reference_10khz = 2700;
  f.mpll_reference_10khz = 2700;
  f.memory = DpmMemoryType::Gddr5;
  f.mc_seq_misc0 = 0x50000001u;
  f.mc_arb_ramcfg = 2u << 3;
  f.stutter_threshold = 40000;
  f.boot.level_count = 1;
  f.boot.classification = pplib::ATOM_PPLIB_CLASSIFICATION_BOOT;
  f.boot.levels[0] = SiPowerLevel{30000, 15000, 900, 900, 0};
  f.boot_mvdd_mv = 1500;
  f.min_vddc_in_table = 800;
  f.max_vddc_in_table = 1150;
  f.thermal_protect = SiThermalProtect::Internal;
  return f;
}

SiPowerState state_of(uint16_t classification, std::initializer_list<SiPowerLevel> levels) {
  SiPowerState s;
  s.classification = classification;
  for (const SiPowerLevel& l : levels) s.levels[s.level_count++] = l;
  return s;
}

const uint16_t kLeakageVddc[] = {1050, 1100, 1175, 1250};

SiPowerSetup setup() {
  SiPowerSetup s;
  s.facts = tahiti();
  s.facts.options.ulv = true;
  s.facts.ulv_present = true;
  s.facts.ulv = SiPowerLevel{30000, 15000, 850, 850, 0};
  s.facts.options.sclk_deep_sleep = true;
  SiPowerTunePowerPlay& p = s.powertune;
  p.tdp_limit = 150;
  p.near_tdp_limit = 125;
  p.tdp_od_limit = 20;
  p.sq_ramping_threshold = 60000;
  p.cac_leakage = 1800;
  p.load_line_slope = 175;
  s.leakage_vddc_count = 4;
  for (uint32_t i = 0; i < 4; ++i) s.leakage_vddc[i] = kLeakageVddc[i];
  s.thermal_protection = true;
  s.voltage_response_time_us = 0;
  s.xclk_10khz = 2700;
  s.boot.state = s.facts.boot;
  s.boot.pcie_lanes = 16;
  return s;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_helpers() {
  for (uint32_t st = 0; st <= static_cast<uint32_t>(SiPowerStatus::NotEnabled); ++st) {
    CHECK(strcmp(si_power_status_name(static_cast<SiPowerStatus>(st)), "unknown") != 0);
  }
  CHECK(strcmp(si_power_status_name(static_cast<SiPowerStatus>(200)), "unknown") == 0);
  LeakageList leakage;
  leakage.keep(0xFF01, 1080);
  leakage.keep(0xFF03, 1120);
  CHECK_EQ(si_level_vddc(0xFF01, leakage), 1080);
  CHECK_EQ(si_level_vddc(0xFF03, leakage), 1120);
  CHECK_EQ(si_level_vddc(0xFF02, leakage), 0xFF02);   // an id the list does not have stays as it is
  CHECK_EQ(si_level_vddc(0xFF07, leakage), 0xFF07);   // not a leakage id
  CHECK_EQ(si_level_vddc(1100, leakage), 1100);
}

void test_arbiter_copy() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  gpu.bar.poke(g6::kMcArbDramTiming, 0x11112222);
  gpu.bar.poke(g6::kMcArbDramTiming2, 0x33334444);
  gpu.bar.poke(g6::kMcArbBurstTime, 0x15 | (0x3 << 5) | (0x7 << 10) | (0x9 << 15));
  gpu.bar.poke(0x25BC, 0x100);
  gpu.bar.poke(0x27E8, 0xA0A);
  CHECK(mc_copy_and_switch_arbiter_set(access, kMcArbFreqF0, kMcArbFreqF1));
  CHECK_EQ(gpu.bar.peek(0x27F0), 0x11112222);
  CHECK_EQ(gpu.bar.peek(0x27FC), 0x33334444);
  CHECK_EQ(g6::kMcArbBurstTime_State1.take(static_cast<uint32_t>(gpu.bar.peek(g6::kMcArbBurstTime))), 0x15);
  CHECK_EQ(g6::kMcArbBurstTime_State0.take(static_cast<uint32_t>(gpu.bar.peek(g6::kMcArbBurstTime))), 0x15);
  CHECK_EQ(g6::kMcArbBurstTime_State3.take(static_cast<uint32_t>(gpu.bar.peek(g6::kMcArbBurstTime))), 0x9);
  CHECK_EQ(gpu.bar.peek(0x25BC), 0x10F);
  CHECK_EQ(gpu.bar.peek(0x27E8), 0xA0B);
  // Set F3 back to F0.
  gpu.bar.poke(0x27F8, 0x5555);
  gpu.bar.poke(0x2804, 0x6666);
  CHECK(mc_copy_and_switch_arbiter_set(access, kMcArbFreqF3, kMcArbFreqF0));
  CHECK_EQ(gpu.bar.peek(g6::kMcArbDramTiming), 0x5555);
  CHECK_EQ(gpu.bar.peek(g6::kMcArbDramTiming2), 0x6666);
  CHECK_EQ(g6::kMcArbBurstTime_State0.take(static_cast<uint32_t>(gpu.bar.peek(g6::kMcArbBurstTime))), 0x9);
  CHECK_EQ(gpu.bar.peek(0x27E8) & 0xFF, 0x0A);
  // A set outside F0..F3: nothing written.
  gpu.bar.poke(g6::kMcArbDramTiming, 0x77);
  CHECK(!mc_copy_and_switch_arbiter_set(access, 0x09, kMcArbFreqF0));
  CHECK(!mc_copy_and_switch_arbiter_set(access, kMcArbFreqF0, 0x0E));
  CHECK(!mc_copy_and_switch_arbiter_set(access, 0xFF, 0x00));
  CHECK_EQ(gpu.bar.peek(g6::kMcArbDramTiming), 0x77);
  CHECK_EQ(gpu.bar.peek(0x27E8) & 0xFF, 0x0A);
}

void test_voltage_setup() {
  CiPowerPlay pp = tahiti().powerplay;
  SiVoltageSetup v;
  // No voltage object table: VDDC cannot be controlled.
  {
    Image i;
    CHECK(i.open({}));
    CHECK(si_voltage_setup(i.image, pp, &v) == SiPowerStatus::NoVoltageControl);
  }
  // VDDC and VDDCI by GPIO LUT, MVDD by GPIO LUT, the phase LUT.
  {
    Image i;
    const Bytes table = cat({object(amd_atom::kVoltageTypeVddc, amd_atom::kVoltageObjGpioLut,
                                    gpio_lut(0xF0, {{0x10, 850}, {0x20, 900}, {0x30, 1000}, {0x40, 1100}})),
                             object(amd_atom::kVoltageTypeVddci, amd_atom::kVoltageObjGpioLut, gpio_lut(0x700, {{0x100, 850}, {0x200, 1000}})),
                             object(amd_atom::kVoltageTypeMvddc, amd_atom::kVoltageObjGpioLut, gpio_lut(0x1000, {{0, 1350}, {0x1000, 1500}})),
                             object(amd_atom::kVoltageTypeVddc, amd_atom::kVoltageObjPhaseLut, gpio_lut(0x3, {{1, 0}, {2, 0}, {3, 0}}, 20))});
    CHECK(i.open({{amd_atom::data::kVoltageObjectInfo, table}}));
    CHECK(si_voltage_setup(i.image, pp, &v) == SiPowerStatus::Ok);
    CHECK(v.vddc_gpio && !v.vddc_svi2 && v.vddci_gpio && !v.vddci_svi2 && v.mvdd_gpio && v.phase_lut);
    CHECK(v.vddc.count == 4 && v.vddc.entries[3].value_mv == 1100 && v.vddc.entries[3].smio_low == 0x40 && v.vddc.mask_low == 0xF0);
    CHECK(v.vddci.count == 2 && v.vddci.entries[1].smio_low == 0x200 && v.vddci.mask_low == 0x700);
    CHECK(v.mvdd.count == 2 && v.mvdd.entries[1].value_mv == 1500);
    CHECK(v.phase.count == 3 && v.phase.mask_low == 3 && v.phase.phase_delay == 20);
    SiDpmFacts f = tahiti();
    f.options.vddci_control = false;
    si_apply_voltage_setup(v, &f);
    CHECK(f.vddc.count == 4 && f.vddci.count == 2 && f.mvdd.count == 2);
    CHECK(f.options.vddci_control && f.options.mvdd_control && !f.options.svi2);
  }
  // VDDC over SVI2: the table from VDDC-on-mclk, the pins from the object; VDDCI over SVI2; no MVDD; an empty phase LUT is dropped.
  {
    Image i;
    const Bytes table = cat({object(amd_atom::kVoltageTypeVddc, amd_atom::kVoltageObjSvid2, svid2(9, 10)),
                             object(amd_atom::kVoltageTypeVddci, amd_atom::kVoltageObjSvid2, svid2()),
                             object(amd_atom::kVoltageTypeVddc, amd_atom::kVoltageObjPhaseLut, gpio_lut(0x3, {}))});
    CHECK(i.open({{amd_atom::data::kVoltageObjectInfo, table}}));
    CHECK(si_voltage_setup(i.image, pp, &v) == SiPowerStatus::Ok);
    CHECK(!v.vddc_gpio && v.vddc_svi2 && v.svd_gpio_id == 9 && v.svc_gpio_id == 10);
    CHECK(v.vddci_svi2 && !v.vddci_gpio && !v.mvdd_gpio && !v.phase_lut && v.phase.count == 0);
    CHECK(v.vddc.count == 2 && v.vddc.entries[0].value_mv == 850 && v.vddc.entries[1].value_mv == 950);
    CHECK(v.vddci.count == 2 && v.vddci.entries[1].value_mv == 1000);
    SiDpmFacts f = tahiti();
    si_apply_voltage_setup(v, &f);
    CHECK(f.options.svi2 && !f.options.vddci_control && !f.options.mvdd_control && !f.options.phase_shed_control);
    CHECK(f.svd_gpio_id == 9 && f.svc_gpio_id == 10);
  }
  // An MVDD LUT without entries fails; a truncated LUT is a bad BIOS. The output is left as it was.
  {
    Image i;
    SiVoltageSetup keep;
    keep.svd_gpio_id = 77;
    const Bytes table = cat({object(amd_atom::kVoltageTypeVddc, amd_atom::kVoltageObjGpioLut, gpio_lut(0xF0, {{0x10, 850}})),
                             object(amd_atom::kVoltageTypeMvddc, amd_atom::kVoltageObjGpioLut, gpio_lut(0x1000, {}))});
    CHECK(i.open({{amd_atom::data::kVoltageObjectInfo, table}}));
    CHECK(si_voltage_setup(i.image, pp, &keep) == SiPowerStatus::BadTable && keep.svd_gpio_id == 77);
    Bytes lut = object(amd_atom::kVoltageTypeVddc, amd_atom::kVoltageObjGpioLut, gpio_lut(0xF0, {{0x10, 850}, {0x20, 900}}));
    lut[5] = 9;   // nine entries claimed, two there
    CHECK(i.open({{amd_atom::data::kVoltageObjectInfo, lut}}));
    const SiPowerStatus r = si_voltage_setup(i.image, pp, &keep);
    CHECK(r == SiPowerStatus::BadBios || r == SiPowerStatus::NoVoltageControl);
    CHECK_EQ(keep.svd_gpio_id, 77);
  }
  // Every truncation and bit flip of a full table: no crash, a known status.
  const Bytes good = cat({object(amd_atom::kVoltageTypeVddc, amd_atom::kVoltageObjGpioLut, gpio_lut(0xF0, {{0x10, 850}, {0x20, 900}})),
                          object(amd_atom::kVoltageTypeVddci, amd_atom::kVoltageObjSvid2, svid2()),
                          object(amd_atom::kVoltageTypeMvddc, amd_atom::kVoltageObjGpioLut, gpio_lut(0x1000, {{0, 1350}})),
                          object(amd_atom::kVoltageTypeVddc, amd_atom::kVoltageObjPhaseLut, gpio_lut(0x3, {{1, 0}}))});
  auto known = [](SiPowerStatus r) {
    return r == SiPowerStatus::Ok || r == SiPowerStatus::NoVoltageControl || r == SiPowerStatus::BadBios || r == SiPowerStatus::BadTable;
  };
  for (size_t n = 0; n < good.size(); ++n) {
    static Image t;
    if (!t.open({{amd_atom::data::kVoltageObjectInfo, Bytes(good.begin(), good.begin() + static_cast<long>(n))}})) continue;
    const SiPowerStatus r = si_voltage_setup(t.image, pp, &v);
    CHECK(known(r));
    if (r == SiPowerStatus::Ok) CHECK(v.vddc.count <= kSiMaxVoltageSteps && v.phase.count <= kSiMaxVoltageSteps);
  }
  for (size_t bit = 0; bit < good.size() * 8; ++bit) {
    Bytes f = good;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    static Image t;
    if (!t.open({{amd_atom::data::kVoltageObjectInfo, f}})) continue;
    const SiPowerStatus r = si_voltage_setup(t.image, pp, &v);
    CHECK(known(r));
    if (r == SiPowerStatus::Ok) CHECK(v.vddc.count <= kSiMaxVoltageSteps && v.mvdd.count <= kSiMaxVoltageSteps);
  }
}

// A PPLib table (header revision 5, SI clock infos of 16 bytes, non-clock infos of `non_clock` bytes) with four states:
//   boot (clock infos 0, 1), battery (2), performance (3, 4, 5, and a clock index 9 beyond the array), and a UVD state that is also ACPI and
//   ULV (clock info 6).
Bytes states_powerplay(uint8_t non_clock = 24) {
  const uint32_t states = 0x60, clocks = 0x80, non_clocks = 0x80 + 16 * 7;
  amdsitest::Body b(non_clocks + 4u * non_clock);
  b.u8(0x04, 1); b.u8(0x05, 4); b.u8(0x06, 6); b.u8(0x07, 16); b.u8(0x08, non_clock);
  b.u16(0x09, states); b.u16(0x0B, clocks); b.u16(0x0D, non_clocks);
  b.u16(0x11, 500);   // usVoltageTime
  b.u16(0x13, 88);
  b.u16(0x21, clocks); b.u16(0x23, non_clocks);
  const uint8_t entries[4][6] = {{0, 0, 1, 1, 1, 1}, {1, 2, 2, 2, 2, 2}, {2, 3, 4, 5, 5, 5}, {3, 6, 6, 6, 6, 6}};
  for (uint32_t s = 0; s < 4; ++s) {
    for (uint32_t k = 0; k < 6; ++k) b.u8(states + 6 * s + k, entries[s][k]);
  }
  struct Clock { uint32_t sclk, mclk; uint16_t vddc, vddci; uint8_t gen; };
  const Clock c[7] = {{1, 2, 800, 850, 0},           {3, 4, 0xFF01, 850, 0},       {30000, 15000, 850, 850, 0}, {30000, 15000, 900, 900, 0},
                      {60000, 125000, 0xFF01, 950, 1}, {100000, 137500, 1150, 1000, 2}, {40000, 20000, 950, 900, 1}};
  for (uint32_t i = 0; i < 7; ++i) {
    const uint32_t at = clocks + 16 * i;
    b.u16(at, c[i].sclk & 0xFFFF); b.u8(at + 2, c[i].sclk >> 16);
    b.u16(at + 3, c[i].mclk & 0xFFFF); b.u8(at + 5, c[i].mclk >> 16);
    b.u16(at + 6, c[i].vddc); b.u16(at + 8, c[i].vddci); b.u8(at + 10, c[i].gen);
  }
  const uint16_t classes[4] = {0x0008, 0x0001, 0x0005, 0x0400 | 0x1000};
  for (uint32_t s = 0; s < 4; ++s) {
    const uint32_t at = non_clocks + non_clock * s;
    b.u16(at, classes[s]);
    b.u8(at + 4, static_cast<uint8_t>((s == 1 ? 7 : 15) << 3));   // battery x8, the others x16
    if (non_clock >= 24) {
      if (s == 3) {
        b.u16(at + 9, pplib::ATOM_PPLIB_CLASSIFICATION2_ULV);
        b.u16(at + 11, 7000); b.u16(at + 15, 6000);
      }
    }
  }
  return b.bytes;
}

struct OpenedPowerPlay {
  Bytes bytes;
  amd_atom::AmdAtomImage image;
  amd_atom::AmdAtomPowerPlay pp;
  bool open(const Bytes& body) {
    amdatomtest::ImageBuilder builder;
    (void)builder.data(amd_atom::data::kPowerPlayInfo, body, 5, 1);
    bytes = builder.build();
    return image.open(ConstByteView(bytes.data(), bytes.size())) == amd_atom::AtomError::None && pp.open(image) == amd_atom::AtomError::None;
  }
};

void test_power_states() {
  static OpenedPowerPlay o;
  CHECK(o.open(states_powerplay()));
  LeakageList leakage;
  leakage.keep(0xFF01, 1080);
  const SiBootValues boot{35000, 20000, 1000, 950, 1500, 1};
  SiPowerStates s;
  CHECK(si_power_states(o.pp, boot, kCiSystemGen1 | kCiSystemGen2, leakage, &s) == SiPowerStatus::Ok);
  CHECK(s.has_boot && s.has_battery && s.has_performance);
  // The boot state: two levels, both with the boot clocks and voltages; the boot MVDD kept.
  CHECK_EQ(s.boot.state.level_count, 5);
  for (uint32_t i = 0; i < s.boot.state.level_count; ++i) {
    CHECK(s.boot.state.levels[i].sclk_10khz == 35000 && s.boot.state.levels[i].mclk_10khz == 20000 && s.boot.state.levels[i].vddc_mv == 1000 &&
          s.boot.state.levels[i].vddci_mv == 950);
  }
  CHECK_EQ(s.boot_mvdd_mv, 1500);
  CHECK_EQ(s.boot.pcie_lanes, 16);
  CHECK_EQ(s.battery.pcie_lanes, 8);
  // The performance state: clock infos 3, 4, 5, 5, 5; the leakage id of level 1 patched; gen 2 on a gen 2 system is 1.
  CHECK_EQ(s.performance.state.level_count, 5);
  CHECK_EQ(s.performance.state.levels[0].vddc_mv, 900);
  CHECK_EQ(s.performance.state.levels[1].vddc_mv, 1080);
  CHECK_EQ(s.performance.state.levels[1].pcie_gen, 1);
  CHECK_EQ(s.performance.state.levels[2].sclk_10khz, 100000);
  CHECK_EQ(s.performance.state.levels[2].pcie_gen, 1);
  // The AC limit: the last performance level.
  CHECK(s.has_ac_level && s.ac_level.sclk_10khz == 100000 && s.ac_level.mclk_10khz == 137500 && s.ac_level.vddc_mv == 1150);
  // ACPI and ULV from the UVD state; its UVD clocks from the version-2 entry.
  CHECK(s.has_acpi && s.acpi_vddc_mv == 950 && s.acpi_vddci_mv == 900 && s.acpi_pcie_gen == 1);
  CHECK(s.ulv_present && s.ulv.sclk_10khz == 40000 && s.ulv.vddc_mv == 950);
  // The highest VDDC over every level (the leakage-patched one included, the boot patch not).
  CHECK_EQ(s.max_vddc_mv, 1150);
  // On a gen 3 system the top level keeps gen 2 (gen 3 in the table's terms).
  CHECK(si_power_states(o.pp, boot, kCiSystemGen1 | kCiSystemGen2 | kCiSystemGen3, leakage, &s) == SiPowerStatus::Ok);
  CHECK_EQ(s.performance.state.levels[2].pcie_gen, 2);
  // Into the facts.
  SiDpmFacts f = tahiti();
  CHECK(si_apply_power_states(s, 1, &f) == SiPowerStatus::Ok);
  CHECK(f.boot.level_count == 5 && f.boot_mvdd_mv == 1500 && f.boot_pcie_gen == 1);
  CHECK(f.acpi_vddc_mv == 950 && f.acpi_pcie_gen == 1);
  CHECK_EQ(f.min_vddc_in_table, 800);   // the lowest VDDC table entry
  CHECK_EQ(f.max_vddc_in_table, 1150);
  CHECK(f.ulv_present && f.ulv.sclk_10khz == 40000);
  CHECK(f.ac.sclk_10khz == 100000 && f.ac.mclk_10khz == 137500 && f.ac.vddc_mv == 1150);
  // Version-1 non-clock entries (12 bytes): the UVD state gets the default UVD clocks, and no ULV.
  {
    static OpenedPowerPlay p;
    CHECK(p.open(states_powerplay(12)));
    SiPowerStates v1;
    CHECK(si_power_states(p.pp, boot, kCiSystemGen1, leakage, &v1) == SiPowerStatus::Ok);
    CHECK(!v1.ulv_present && v1.has_acpi);
  }
  // No performance or battery state, no boot state: NoStates from the apply step.
  {
    SiPowerStates none = s;
    none.has_performance = none.has_battery = false;
    SiDpmFacts g = tahiti();
    CHECK(si_apply_power_states(none, 0, &g) == SiPowerStatus::NoStates && g.boot.level_count == 1);
    none = s;
    none.has_boot = false;
    CHECK(si_apply_power_states(none, 0, &g) == SiPowerStatus::NoStates);
  }
  // Every truncation and bit flip: no crash; Ok or BadBios, at most five levels.
  const Bytes good = states_powerplay();
  for (size_t n = 0x30; n < good.size(); n += 2) {
    static OpenedPowerPlay t;
    if (!t.open(Bytes(good.begin(), good.begin() + static_cast<long>(n)))) continue;
    const SiPowerStatus r = si_power_states(t.pp, boot, kCiSystemGen1, leakage, &s);
    CHECK(r == SiPowerStatus::Ok || r == SiPowerStatus::BadBios);
  }
  for (size_t bit = 0; bit < good.size() * 8; bit += 3) {
    Bytes fl = good;
    fl[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    static OpenedPowerPlay t;
    if (!t.open(fl)) continue;
    const SiPowerStatus r = si_power_states(t.pp, boot, kCiSystemGen1 | kCiSystemGen2 | kCiSystemGen3, leakage, &s);
    CHECK(r == SiPowerStatus::Ok || r == SiPowerStatus::BadBios);
    if (r == SiPowerStatus::Ok) {
      CHECK(s.performance.state.level_count <= kSiMaxPerformanceLevels && s.boot.state.level_count <= kSiMaxPerformanceLevels);
      SiDpmFacts g = tahiti();
      const SiPowerStatus a = si_apply_power_states(s, 0, &g);
      CHECK(a == SiPowerStatus::Ok || a == SiPowerStatus::NoStates);
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The SMC side on a fake Tahiti

constexpr uint32_t kSmcReset = 0x80000000, kSmcClock = 0x80000004;
constexpr uint32_t kStateTable = 0x18000, kCacTable = 0x19000, kDteTable = 0x1A000, kPapmTable = 0x1A800, kArbTable = 0x1B000;
constexpr uint32_t kSpllTable = 0x1C000, kMcTable = 0x1D000, kSoft = 0x1E000;

void put_be(Bytes& b, uint32_t at, uint32_t v) {
  for (int k = 0; k < 4; ++k) b[at + k] = static_cast<uint8_t>(v >> (24 - 8 * k));
}

struct Board {
  FakeAmdSiGpu gpu{Gen::Gfx6};
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access{gpu.bar, Generation::Gfx6, time};
  AmdSiSmc smc{access, Chip::Tahiti};
  AmdSiFirmwareImage image{allocator};
  FakeBios bios;
  Hooks hooks;
  Bytes file;

  explicit Board(uint32_t state = kStateTable, uint32_t arb = kArbTable) {
    file.assign(legacy_smc_bytes(Chip::Tahiti), 0);
    for (uint32_t i = 0; i < file.size(); ++i) file[i] = static_cast<uint8_t>(i * 3 + 1);
    put_be(file, 0x0C, kSoft);
    put_be(file, 0x10, state);
    put_be(file, 0x18, kCacTable);
    put_be(file, 0x24, kMcTable);
    put_be(file, 0x30, arb);
    put_be(file, 0x38, kSpllTable);
    put_be(file, 0x40, kDteTable);
    put_be(file, 0x48, kPapmTable);
    (void)image.parse(Chip::Tahiti, FirmwareKind::Smc, FirmwareSet::RadeonLegacy, ConstByteView(file.data(), file.size()));
    // The SMC held in reset with its clock off, as the firmware leaves it.
    gpu.smc_poke(kSmcReset, 1);
    gpu.smc_poke(kSmcClock, 1);
    gpu.smc_reply = 1;
    // The boot timings of arbiter set F0, a stale set F1.
    gpu.bar.poke(g6::kMcArbDramTiming, 0x11112222);
    gpu.bar.poke(g6::kMcArbDramTiming2, 0x33334444);
    gpu.bar.poke(g6::kMcArbBurstTime, 0x15);
    gpu.bar.poke(0x27F0, 0xDEAD);
    gpu.bar.poke(0x25BC, 0x100);
    gpu.bar.poke(0x27E8, 0xA0A);
    gpu.bar.poke(g6::kGeneralPwrmgt, g6::kGeneralPwrmgt_ThermalProtectionDis.mask());
    gpu.bar.poke(g6::kSclkPwrmgtCntl, g6::kSclkPwrmgtCntl_SclkPwrmgtOff.mask());
    gpu.bar.poke(g6::kCgSpllSpreadSpectrum, g6::kCgSpllSpreadSpectrum_Ssen.mask());
    hooks.messages = &gpu.messages;
  }
  bool running() { return smc.running(); }
  void clear() {
    gpu.messages.clear();
    gpu.arguments.clear();
  }
  uint32_t ram(uint32_t at) { return gpu.smc_peek(at); }
  uint32_t general() { return gpu.bar.peek(g6::kGeneralPwrmgt); }
};

// `want` appears in `got` in this order (other messages may come between).
bool in_order(const std::vector<uint32_t>& got, std::initializer_list<uint32_t> want) {
  size_t at = 0;
  for (const uint32_t w : want) {
    while (at < got.size() && got[at] != w) ++at;
    if (at == got.size()) return false;
    ++at;
  }
  return true;
}
size_t index_of(const std::vector<uint32_t>& got, uint32_t message, size_t from = 0) {
  for (size_t i = from; i < got.size(); ++i) {
    if (got[i] == message) return i;
  }
  return got.size();
}
size_t count(Board& b, uint32_t message) { return static_cast<size_t>(std::count(b.gpu.messages.begin(), b.gpu.messages.end(), message)); }
// The argument of the last `message`.
uint32_t argument_of(Board& b, uint32_t message) {
  for (size_t i = b.gpu.messages.size(); i-- > 0;) {
    if (b.gpu.messages[i] == message) return b.gpu.arguments[i];
  }
  return 0xDEADBEEF;
}

void test_enable() {
  static Board b;
  static AmdSiSiPower power(b.access, b.smc, Chip::Tahiti, 0x6798, &b.hooks);
  static SiPowerSetup s = setup();
  CHECK(!power.enabled());
  SiPowerState snap;
  CHECK(!power.snapshot(&snap));
  CHECK(power.set_power_state(SiStateRequest(), SiChangeInputs()) == SiPowerStatus::NotEnabled);
  CHECK(power.force_level(SiForcedLevel::High) == SiPowerStatus::NotEnabled);
  CHECK(power.display_changed(1) == SiPowerStatus::NotEnabled);
  CHECK(power.enable(s, b.image, b.bios) == SiPowerStatus::Ok);
  CHECK(power.enabled() && b.running());
  CHECK(!power.dynamic_ac_timing());
  CHECK(power.enable(s, b.image, b.bios) == SiPowerStatus::Ok);   // a second enable changes nothing
  // Messages: nothing before the SMC start (the first is NoDisplay).
  CHECK(!b.gpu.messages.empty() && b.gpu.messages.front() == msg::kNoDisplay);
  // The registers.
  const uint32_t general = b.general();
  CHECK((general & g6::kGeneralPwrmgt_GlobalPwrmgtEn.mask()) != 0);
  CHECK((general & g6::kGeneralPwrmgt_StaticPmEn.mask()) != 0);
  CHECK((general & g6::kGeneralPwrmgt_VoltPwrmgtEn.mask()) != 0);
  CHECK((general & g6::kGeneralPwrmgt_ThermalProtectionDis.mask()) == 0);
  CHECK((b.gpu.bar.peek(g6::kSclkPwrmgtCntl) & g6::kSclkPwrmgtCntl_SclkPwrmgtOff.mask()) == 0);
  CHECK_EQ(g6::kCgThermalCtrl_DpmEventSrc.take(b.gpu.bar.peek(g6::kCgThermalCtrl)), kSiDpmEventSourceDigital);
  CHECK_EQ(b.gpu.bar.peek(g6::kMiscClkCntl) & g6::kMiscClkCntl_DeepSleepClkSelMask, kSiDeepSleepClockSelect);
  CHECK((b.gpu.bar.peek(g6::kCgSpllAutoscaleCntl) & g6::kCgSpllAutoscaleCntl_AutoscaleOnSsClear.mask()) != 0);
  CHECK(b.gpu.bar.peek(g6::kCgBsp) != 0);
  // The arbiter: F0's boot timings in F1, the switch to F1 requested.
  CHECK_EQ(b.gpu.bar.peek(0x27F0), 0x11112222);
  CHECK_EQ(b.gpu.bar.peek(0x27FC), 0x33334444);
  CHECK_EQ(b.gpu.bar.peek(0x27E8) & 0xFF, kMcArbFreqF1);
  CHECK_EQ(b.gpu.bar.peek(0x25BC) & 0xF, 0xF);
  // SMC RAM: the response times (xclk 2700: 1000 us -> 27000 ticks, 15000 -> 405000, 100000 -> 2700000), mc_block_delay, mvdd_chg_time.
  CHECK_EQ(b.ram(kSoft + si_soft::kMvddChgTime), 1);
  CHECK_EQ(b.ram(kSoft + si_soft::kDelayVreg), 27000);
  CHECK_EQ(b.ram(kSoft + si_soft::kDelayAcpi), 405000);
  CHECK_EQ(b.ram(kSoft + si_soft::kMclkChgTimeout), 2700000);
  CHECK_EQ(b.ram(kSoft + si_soft::kMcBlockDelay), kSiMcBlockDelay);
  // The state table was written (its first word is not the image's filler any more), the arbiter index and set 0 (the boot clocks).
  SiDpmFacts f = s.facts;
  const UAndP bs = calculate_u_and_p(kDpmAsi, s.xclk_10khz, kDpmBspShift), pbs = calculate_u_and_p(kDpmPasi, s.xclk_10khz, kDpmBspShift);
  f.bsp = bs.p;
  f.pbsp = pbs.p;
  f.dsp = static_cast<uint32_t>(b.gpu.bar.peek(g6::kCgBsp));
  f.psp = g6::kCgBsp_Bsp.place(pbs.p) | g6::kCgBsp_Bsu.place(pbs.u);
  SiStateTable table;
  FakeBios fresh;
  CHECK(si_build_state_table(f, SiLevelContext{}, fresh, &table) == SiDpmStatus::Ok);
  Bytes encoded(kSiStateTableBytes);
  CHECK(si_encode_state_table(table, ByteView(encoded.data(), encoded.size())) == SiDpmStatus::Ok);
  bool same = true;
  for (uint32_t i = 0; i + 4 <= kSiStateTableBytes; i += 4) {
    const uint32_t want = (uint32_t{encoded[i]} << 24) | (uint32_t{encoded[i + 1]} << 16) | (uint32_t{encoded[i + 2]} << 8) | encoded[i + 3];
    // dpm2Params is PowerTune's (4.8 step 3 writes it after the table), the driver state the state change's.
    const bool powertune = i >= st::kDpm2Params && i < st::kInitialState;
    if (!powertune && i < st::kDriverState && b.ram(kStateTable + i) != want) same = false;
  }
  CHECK(same);
  CHECK(b.ram(kStateTable + st::kDpm2Params) != 0);   // PowerTune's TDP limits went in
  CHECK_EQ(b.ram(si_arbiter_set_address(kArbTable, kSiArbInitial)), 0xA0000000u | 30000);
  CHECK_EQ(b.ram(kArbTable) >> 24, kMcArbFreqF1);
  // The snapshot is the boot state.
  CHECK(power.snapshot(&snap) && snap.level_count == 1 && snap.levels[0].sclk_10khz == 30000);
}

void test_state_change() {
  static Board b;
  static AmdSiSiPower power(b.access, b.smc, Chip::Tahiti, 0x6798, &b.hooks);
  static SiPowerSetup s = setup();
  CHECK(power.enable(s, b.image, b.bios) == SiPowerStatus::Ok);
  b.clear();
  // A performance state with video clocks, a display on CRTC 1, x8 lanes.
  SiStateRequest r;
  r.state = state_of(5, {{30000, 15000, 900, 900, 0}, {60000, 80000, 1000, 950, 1}, {100000, 137500, 1150, 1000, 1}});
  r.state.vclk_10khz = 7000;
  r.state.dclk_10khz = 6000;
  r.pcie_lanes = 8;
  SiChangeInputs in;
  in.adjust.ac_power = true;
  in.display = SiDisplayState{0x2, 1, 3000, 1500, 100};
  CHECK(power.set_power_state(r, in) == SiPowerStatus::Ok);
  const std::vector<uint32_t> m = b.gpu.messages;
  // 4.8: ULV off and the levels restricted, halt, resume, switch; ULV back on (no display clock: compatible?), the TDP programme.
  CHECK(in_order(m, {msg::kDisableULV, msg::kNoForcedLevel, msg::kSetEnabledLevels, msg::kHalt, msg::kPPSMC_FlushDataCache, msg::kResume,
                     msg::kSwitchToSwState, msg::kNoForcedLevel, msg::kSetEnabledLevels, msg::kHalt, msg::kPPSMC_FlushDataCache,
                     msg::kResume, msg::kSwitchToSwState}));
  CHECK_EQ(argument_of(b, msg::kSetEnabledLevels), 1);
  // The UVD clocks went after the switch (the top engine clock went up), the lane hook before the resume.
  CHECK(b.hooks.uvd.size() == 1 && b.hooks.uvd[0] == std::make_pair(7000u, 6000u));
  CHECK(b.hooks.messages_at_uvd > index_of(m, msg::kSwitchToSwState));
  CHECK(b.hooks.lanes.size() == 1 && b.hooks.lanes[0] == 8);
  CHECK_EQ(b.ram(kSoft + si_soft::kNonUlvPcieLinkWidth), 8);
  // The display values.
  CHECK_EQ(b.ram(kSoft + si_soft::kCrtcIndex), 1);
  CHECK_EQ(b.ram(kSoft + si_soft::kMclkChangeBlockCpMin), 30);
  CHECK_EQ(b.ram(kSoft + si_soft::kMclkChangeBlockCpMax), 15);
  // The driver state's level count and the arbiter sets 3 + i.
  SiPowerState snap;
  CHECK(power.snapshot(&snap) && snap.level_count == 3);
  for (uint32_t i = 0; i < snap.level_count; ++i) {
    CHECK_EQ(b.ram(si_arbiter_set_address(kArbTable, kSiArbDriver + i)), 0xA0000000u | snap.levels[i].sclk_10khz);
    CHECK_EQ(b.ram(si_arbiter_set_address(kArbTable, kSiArbDriver + i) + 4), 0xB0000000u | snap.levels[i].mclk_10khz);
  }
  CHECK_EQ((b.ram(kStateTable + st::kDriverState) >> 16) & 0xFF, snap.level_count);   // SISLANDS_SMC_SWSTATE.levelCount
  // Going down: the UVD clocks (now off) before the halt; no lane change (x8 again).
  b.clear();
  b.hooks.uvd.clear();
  b.hooks.lanes.clear();
  SiStateRequest low;
  low.state = state_of(1, {{30000, 15000, 900, 900, 0}});
  low.pcie_lanes = 8;
  CHECK(power.set_power_state(low, in) == SiPowerStatus::Ok);
  CHECK(b.hooks.uvd.size() == 1 && b.hooks.uvd[0] == std::make_pair(0u, 0u));
  CHECK(b.hooks.messages_at_uvd < index_of(b.gpu.messages, msg::kHalt));
  CHECK(b.hooks.lanes.empty());
  // A failing UVD hook fails the change.
  b.hooks.fail_uvd = true;
  CHECK(power.set_power_state(r, in) == SiPowerStatus::SmcFailed);
  b.hooks.fail_uvd = false;
  // A state the adjustment refuses.
  CHECK(power.set_power_state(SiStateRequest{SiPowerState(), 16}, in) == SiPowerStatus::BadState);
  // An SMC that refuses: SmcFailed, DPM stays on.
  b.gpu.smc_reply = 0xFF;
  CHECK(power.set_power_state(low, in) == SiPowerStatus::SmcFailed);
  b.gpu.smc_reply = 1;
  CHECK(power.enabled());
  CHECK(power.set_power_state(low, in) == SiPowerStatus::Ok);
}

void test_force_and_display() {
  static Board b;
  static AmdSiSiPower power(b.access, b.smc, Chip::Tahiti, 0x6798, &b.hooks);
  static SiPowerSetup s = setup();
  CHECK(power.enable(s, b.image, b.bios) == SiPowerStatus::Ok);
  SiStateRequest r;
  r.state = state_of(5, {{30000, 15000, 900, 900, 0}, {60000, 80000, 1000, 950, 0}, {100000, 137500, 1150, 1000, 0}});
  CHECK(power.set_power_state(r, SiChangeInputs()) == SiPowerStatus::Ok);
  b.clear();
  CHECK(power.force_level(SiForcedLevel::High) == SiPowerStatus::Ok);
  CHECK(b.gpu.messages == (std::vector<uint32_t>{msg::kSetEnabledLevels, msg::kSetForcedLevels}));
  CHECK(b.gpu.arguments == (std::vector<uint32_t>{3, 1}));
  CHECK_EQ(b.gpu.bar.peek(0x884), 1);   // the GFX6 argument register
  CHECK(power.forced_level() == SiForcedLevel::High);
  b.clear();
  CHECK(power.force_level(SiForcedLevel::Low) == SiPowerStatus::Ok);
  CHECK(b.gpu.messages == (std::vector<uint32_t>{msg::kSetForcedLevels, msg::kSetEnabledLevels}));
  CHECK(b.gpu.arguments == (std::vector<uint32_t>{0, 1}));
  // A state change keeps the forced level: the last messages force it again.
  b.clear();
  CHECK(power.set_power_state(r, SiChangeInputs()) == SiPowerStatus::Ok);
  CHECK(b.gpu.messages.size() >= 2 && b.gpu.messages[b.gpu.messages.size() - 2] == msg::kSetForcedLevels &&
        b.gpu.messages.back() == msg::kSetEnabledLevels);
  b.clear();
  CHECK(power.force_level(SiForcedLevel::Auto) == SiPowerStatus::Ok);
  CHECK(b.gpu.messages == (std::vector<uint32_t>{msg::kSetForcedLevels, msg::kSetEnabledLevels}));
  CHECK(b.gpu.arguments == (std::vector<uint32_t>{0, 3}));
  // A refused message keeps the old level.
  b.gpu.smc_reply = 0xFF;
  CHECK(power.force_level(SiForcedLevel::High) == SiPowerStatus::SmcFailed);
  CHECK(power.forced_level() == SiForcedLevel::Auto);
  b.gpu.smc_reply = 1;
  // The sensors: the level CURRENT_STATE_INDEX names, 0 past the state's levels; the temperature.
  CHECK(power.dpm_running());
  SiPowerState snap;
  CHECK(power.snapshot(&snap) && snap.level_count == 3);
  uint32_t sclk = 1, mclk = 1;
  b.gpu.bar.poke(g6::kTargetAndCurrentProfileIndex, g6::kTargetAndCurrentProfileIndex_CurrentStateIndex.place(1) | 0xF00F);
  CHECK(power.current_clocks(&sclk, &mclk));
  CHECK(sclk == snap.levels[1].sclk_10khz && mclk == snap.levels[1].mclk_10khz);
  b.gpu.bar.poke(g6::kTargetAndCurrentProfileIndex, g6::kTargetAndCurrentProfileIndex_CurrentStateIndex.place(5));
  CHECK(power.current_clocks(&sclk, &mclk) && sclk == 0 && mclk == 0);
  int32_t temp = -1;
  CHECK(power.temperature(&temp) && temp >= 0);
  // The display gap: a display on: HasDisplay.
  b.clear();
  CHECK(power.display_changed(0x1) == SiPowerStatus::Ok);
  CHECK_EQ(count(b, msg::kHasDisplay), 1);
  b.clear();
  CHECK(power.display_changed(0) == SiPowerStatus::Ok);
  CHECK_EQ(count(b, msg::kNoDisplay), 1);
}

void test_disable() {
  static Board b;
  static AmdSiSiPower power(b.access, b.smc, Chip::Tahiti, 0x6798, &b.hooks);
  static SiPowerSetup s = setup();
  CHECK(power.enable(s, b.image, b.bios) == SiPowerStatus::Ok);
  SiStateRequest r;
  r.state = state_of(5, {{30000, 15000, 900, 900, 0}, {100000, 137500, 1150, 1000, 0}});
  CHECK(power.set_power_state(r, SiChangeInputs()) == SiPowerStatus::Ok);
  // The firmware moved the arbiter to set F3 (driver set 3 + 1 in the table's index byte).
  b.gpu.smc_poke(kArbTable, (uint32_t{kMcArbFreqF3} << 24) | (b.ram(kArbTable) & 0xFFFFFF));
  b.gpu.bar.poke(0x27F8, 0x5555);
  b.gpu.bar.poke(0x2804, 0x6666);
  b.clear();
  CHECK(power.disable() == SiPowerStatus::Ok);
  CHECK(!power.enabled() && !b.running());
  CHECK(in_order(b.gpu.messages, {msg::kDisableULV, msg::kResetToDefaults}));
  const uint32_t general = b.general();
  CHECK((general & g6::kGeneralPwrmgt_GlobalPwrmgtEn.mask()) == 0);
  CHECK((general & g6::kGeneralPwrmgt_ThermalProtectionDis.mask()) != 0);
  CHECK((general & g6::kGeneralPwrmgt_DynSpreadSpectrumEn.mask()) == 0);
  CHECK((b.gpu.bar.peek(g6::kCgSpllSpreadSpectrum) & g6::kCgSpllSpreadSpectrum_Ssen.mask()) == 0);
  // Back on F0 with F3's timings.
  CHECK_EQ(b.gpu.bar.peek(g6::kMcArbDramTiming), 0x5555);
  CHECK_EQ(b.gpu.bar.peek(g6::kMcArbDramTiming2), 0x6666);
  CHECK_EQ(b.gpu.bar.peek(0x27E8) & 0xFF, kMcArbFreqF0);
  SiPowerState snap;
  CHECK(!power.snapshot(&snap));
  uint32_t sclk = 0, mclk = 0;
  CHECK(!power.dpm_running() && !power.current_clocks(&sclk, &mclk));
  // A second disable does nothing; a re-enable works.
  b.clear();
  CHECK(power.disable() == SiPowerStatus::Ok);
  CHECK(b.gpu.messages.empty());
  b.gpu.smc_poke(kSmcReset, 1);
  b.gpu.smc_poke(kSmcClock, 1);
  CHECK(power.enable(s, b.image, b.bios) == SiPowerStatus::Ok);
  CHECK(power.enabled());
}

void test_enable_failures() {
  // Not a GFX6 part, facts of another chip.
  {
    static Board b;
    static AmdSiSiPower bonaire(b.access, b.smc, Chip::Bonaire, 0x6650);
    CHECK(bonaire.enable(setup(), b.image, b.bios) == SiPowerStatus::NotGfx6);
    static AmdSiSiPower pitcairn(b.access, b.smc, Chip::Pitcairn, 0x6818);
    CHECK(pitcairn.enable(setup(), b.image, b.bios) == SiPowerStatus::NotGfx6);
  }
  // A running SMC, no firmware, no boot state.
  {
    static Board b;
    static AmdSiSiPower power(b.access, b.smc, Chip::Tahiti, 0x6798);
    b.gpu.smc_poke(kSmcReset, 0);
    b.gpu.smc_poke(kSmcClock, 0);
    CHECK(power.enable(setup(), b.image, b.bios) == SiPowerStatus::SmcRunning);
    b.gpu.smc_poke(kSmcReset, 1);
    b.gpu.smc_poke(kSmcClock, 1);
    static amdsitest::TestAllocator allocator;
    static AmdSiFirmwareImage empty(allocator);
    CHECK(power.enable(setup(), empty, b.bios) == SiPowerStatus::NoFirmware);
    SiPowerSetup s = setup();
    s.facts.boot.level_count = 0;
    CHECK(power.enable(s, b.image, b.bios) == SiPowerStatus::NoStates);
    CHECK(!power.enabled() && b.gpu.messages.empty());
  }
  // A header without a state table, an arbiter table outside SMC RAM.
  {
    static Board b(0);
    static AmdSiSiPower power(b.access, b.smc, Chip::Tahiti, 0x6798);
    CHECK(power.enable(setup(), b.image, b.bios) == SiPowerStatus::NoFirmwareTable);
    CHECK(!power.enabled() && !b.running());
  }
  {
    static Board b(kStateTable, 0x7FFF0000);
    static AmdSiSiPower power(b.access, b.smc, Chip::Tahiti, 0x6798);
    CHECK(power.enable(setup(), b.image, b.bios) == SiPowerStatus::SmcFailed);
    CHECK(!power.enabled() && !b.running());
  }
  // A table build that fails (the engine dividers): DpmFailed with the reason; the SMC stays stopped.
  {
    static Board b;
    static AmdSiSiPower power(b.access, b.smc, Chip::Tahiti, 0x6798);
    b.bios.fail_engine_at = 0;
    CHECK(power.enable(setup(), b.image, b.bios) == SiPowerStatus::DpmFailed);
    CHECK(power.dpm_error() != SiDpmStatus::Ok);
    CHECK(!power.enabled() && !b.running());
    // And the retry works.
    CHECK(power.enable(setup(), b.image, b.bios) == SiPowerStatus::Ok);
  }
  // An SMC that refuses NoDisplay: the start is undone (the SMC stopped again).
  {
    static Board b;
    static AmdSiSiPower power(b.access, b.smc, Chip::Tahiti, 0x6798);
    b.gpu.smc_reply = 0xFF;
    CHECK(power.enable(setup(), b.image, b.bios) == SiPowerStatus::SmcFailed);
    CHECK(!power.enabled() && !b.running());
    CHECK((b.general() & g6::kGeneralPwrmgt_GlobalPwrmgtEn.mask()) == 0);
  }
}

void test_threads() {
  static Board b;
  static AmdSiSiPower power(b.access, b.smc, Chip::Tahiti, 0x6798, &b.hooks);
  static SiPowerSetup s = setup();
  CHECK(power.enable(s, b.image, b.bios) == SiPowerStatus::Ok);
  SiStateRequest high;
  high.state = state_of(5, {{30000, 15000, 900, 900, 0}, {100000, 137500, 1150, 1000, 0}});
  SiStateRequest low;
  low.state = state_of(1, {{30000, 15000, 900, 900, 0}});
  std::vector<std::thread> threads;
  std::atomic<int> failures{0};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 25; ++i) {
        SiPowerStatus r = SiPowerStatus::Ok;
        switch ((t + i) % 4) {
          case 0: r = power.set_power_state(high, SiChangeInputs()); break;
          case 1: r = power.set_power_state(low, SiChangeInputs()); break;
          case 2: r = power.force_level(i % 2 ? SiForcedLevel::Auto : SiForcedLevel::High); break;
          default: {
            SiPowerState snap;
            if (!power.snapshot(&snap) || (snap.level_count != 1 && snap.level_count != 2)) r = SiPowerStatus::BadState;
          }
        }
        if (r != SiPowerStatus::Ok) ++failures;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(failures.load(), 0);
  CHECK(power.disable() == SiPowerStatus::Ok);
}

}  // namespace

int main() {
  test_helpers();
  test_arbiter_copy();
  test_voltage_setup();
  test_power_states();
  test_enable();
  test_state_change();
  test_force_and_display();
  test_disable();
  test_enable_failures();
  test_threads();
  if (g_failed != 0) {
    printf("AmdSiSiPowerTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdSiSiPowerTest: all passed\n");
  return 0;
}
