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

// Host test of the GFX7 discrete DPM start-up, shut-down and state changes (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 5.9 and 5.1):
// the rail control and voltage tables from voltage objects, the GPIO_Pin_LUT pins, the PowerPlay states and their PCIe capabilities (with
// truncations and bit flips), the state adjustment and level masks, then on a fake Bonaire the whole start-up (registers, arbiter switch,
// soft registers, SMC message order), the state changes with overdrive and display counts, the forced levels, the display-gap programme,
// the UVD mask rule, the shut-down, every failure of the start-up (with the SMC left stopped) and several threads at once.
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <thread>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdSiCiTables.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCiPower.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmcLayouts.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

namespace g7 = reg::gfx7;
namespace msg = smc::msg;
namespace dt = smc::ci::SMU7_Discrete_DpmTable;
namespace gl = smc::ci::SMU7_Discrete_GraphicsLevel;
namespace ml = smc::ci::SMU7_Discrete_MemoryLevel;
namespace pf = smc::ci::SMU7_Discrete_PmFuses;
namespace soft = smc::ci::SMU7_SoftRegisters;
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
Bytes gpio_lut(uint32_t mask, std::initializer_list<std::pair<uint32_t, uint16_t>> entries) {
  Bytes out = {7, static_cast<uint8_t>(entries.size()), 15, 0};
  out = cat({out, le32(mask)});
  for (const auto& e : entries) out = cat({out, le32(e.first), le16(e.second)});
  return out;
}
Bytes svid2() { return cat({le16(0x1234), {5, 6}, le32(0)}); }

struct Image {
  Bytes bytes;
  amd_atom::AmdAtomImage image;
  bool open(const std::vector<std::pair<uint8_t, Bytes>>& tables, uint8_t frev = 3, uint8_t crev = 1) {
    amdatomtest::ImageBuilder b;
    for (const auto& t : tables) (void)b.data(t.first, t.second, t.first == amd_atom::data::kVoltageObjectInfo ? frev : 1,
                                              t.first == amd_atom::data::kVoltageObjectInfo ? crev : 1);
    bytes = b.build();
    return image.open(ConstByteView(bytes.data(), bytes.size())) == amd_atom::AtomError::None;
  }
};

void dependency(CiDependencyTable* t, std::initializer_list<std::pair<uint32_t, uint16_t>> records) {
  t->count = 0;
  for (const auto& r : records) t->entries[t->count++] = CiClockVoltage{r.first, r.second};
}

// The video BIOS services, from formulas (as the CiDpm test's), each able to fail.
struct FakeBios final : IAmdSiCiPmBios {
  int fail_engine_at = -1, engine_calls = 0;
  bool engine_dividers(uint32_t sclk, CiEngineDividers* out) override {
    if (engine_calls++ == fail_engine_at) return false;
    out->fb_div = sclk << 4;
    out->ref_div = 0;
    out->pll_post_div = 2;
    out->post_divider = 2 + sclk / 50000;
    return true;
  }
  bool memory_pll(uint32_t mclk, bool strobe, CiMemoryPll* out) override {
    out->clkf = (mclk / 1000) & 0xFFF;
    out->clkfrac = 5;
    out->vco_mode = 1;
    out->bwcntl = 0x20;
    out->post_div = strobe ? 2 : 1;
    out->yclk_sel = 1;
    out->dll_speed = 3;
    out->qdr = true;
    return true;
  }
  bool engine_spread(uint32_t, CiSpread* out) override {
    *out = CiSpread{50, 100};
    return true;
  }
  bool memory_spread(uint32_t, CiSpread* out) override {
    *out = CiSpread{40, 50};
    return true;
  }
  bool arbiter_timing(uint32_t sclk, uint32_t mclk, CiArbTiming* out) override {
    out->dram_timing = (sclk / 100) | ((mclk / 100) << 16);
    out->dram_timing2 = 0x00AB0000u | (sclk / 10000);
    out->burst_time = static_cast<uint8_t>((sclk / 10000 + mclk / 10000) & 0x1F);
    return true;
  }
};
struct FakeDividers final : IAmdSiClockDividers {
  bool post_divider(uint32_t clock, uint32_t* divider) override {
    *divider = clock / 1000;
    return true;
  }
};

// The Bonaire inputs of the CiDpm test (the board of FakeAmdSiCiTables.hpp).
CiDpmInputs bonaire() {
  CiDpmInputs in;
  in.chip = Chip::Bonaire;
  in.device_id = 0x6650;
  CiPowerPlay& p = in.powerplay;
  p.platform_caps = amdsitest::kCiFakeCaps;
  p.ulv_voltage_mv = 900;
  p.ulv_state = true;
  dependency(&p.vddc_on_sclk, {{30000, 900}, {60000, 1000}, {100000, 1150}});
  dependency(&p.vddci_on_mclk, {{15000, 850}, {125000, 1000}});
  dependency(&p.vddc_on_mclk, {{15000, 900}, {125000, 1100}});
  p.cac_count = 3;
  p.cac[0] = CiCacLeakage{900, 950, 0, 0, 0};
  p.cac[1] = CiCacLeakage{1000, 1050, 0, 0, 0};
  p.cac[2] = CiCacLeakage{1150, 1200, 0, 0, 0};
  p.uvd_count = 2;
  p.uvd[0] = CiUvdLimit{10000, 20000, 950};
  p.uvd[1] = CiUvdLimit{40000, 50000, 1050};
  dependency(&p.vce, {{15000, 950}, {30000, 1000}});
  dependency(&p.samu, {{20000, 950}});
  dependency(&p.acp, {{10000, 900}, {40000, 1000}});
  p.power_tune.present = true;
  p.power_tune.revision = 1;
  p.power_tune.tdp = 150;
  p.power_tune.configurable_tdp = 140;
  p.power_tune.tdc = 120;
  p.power_tune.low_cac_leakage = 5000;
  p.power_tune.high_cac_leakage = 8000;
  p.power_tune.maximum_power_delivery_limit = 200;
  p.ppm.present = true;
  p.ppm.dgpu_tdp = 150000;
  p.ppm.tj_max = 95;
  p.dc_max_vddc = 1000;
  in.boot = CiBootState{30000, 15000, 900, 850, 1500, 30000, 15000};
  in.pcie = CiPcieCaps{0, 1, 1, 2, 1, 8, 4, 16};
  in.spll_reference_10khz = 10000;
  in.mpll_reference_10khz = 10000;
  in.clocks.spll_func_cntl = 0x2;
  in.clocks.spll_spread = 0x80000000;
  in.memory.mc_seq_misc0 = 0x50000000;   // GDDR5
  in.memory.active_crtcs = 0;
  in.vddc = ci_svi2_voltage_table(p.vddc_on_mclk, kCiVddcLevels);
  in.vddci = ci_svi2_voltage_table(p.vddci_on_mclk, kCiVddciLevels);
  in.options = ci_default_options(Chip::Bonaire, 0x6650, false);
  in.options.sclk_spread = in.options.mclk_spread = true;
  in.options.vddci_controlled = true;
  in.options.vddci_control = CiVoltageControl::Svi2;
  return in;
}

CiPowerState state(uint16_t classification, std::initializer_list<CiPowerLevel> levels) {
  CiPowerState s;
  s.classification = classification;
  for (const CiPowerLevel& l : levels) s.levels[s.level_count++] = l;
  return s;
}
CiPowerState performance() { return state(5, {{30000, 15000, 1, 16}, {100000, 125000, 2, 16}}); }

CiPowerSetup setup() {
  CiPowerSetup s;
  s.inputs = bonaire();
  s.states.has_boot = s.states.has_performance = s.states.has_battery = true;
  s.states.boot = state(8, {{30000, 15000, 0, 16}});
  s.states.battery = state(1, {{30000, 15000, 0, 8}, {60000, 125000, 1, 16}});
  s.states.performance = performance();
  s.states.pcie = s.inputs.pcie;
  s.thermal_protection = true;
  s.xclk_10khz = 2700;
  return s;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_helpers() {
  for (uint32_t st = 0; st <= static_cast<uint32_t>(CiPowerStatus::LevelTimeout); ++st) {
    CHECK(strcmp(ci_power_status_name(static_cast<CiPowerStatus>(st)), "unknown") != 0);
  }
  CHECK(strcmp(ci_power_status_name(static_cast<CiPowerStatus>(200)), "unknown") == 0);
  const uint16_t lanes[8] = {16, 1, 2, 4, 8, 12, 16, 16};
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(ci_lanes_from_link_width(i), lanes[i]);
  CHECK_EQ(ci_lanes_from_link_width(0xFFFFFFFF), 16);
  CHECK_EQ(ci_system_gen_mask(0), kCiSystemGen1);
  CHECK_EQ(ci_system_gen_mask(1), kCiSystemGen1);
  CHECK_EQ(ci_system_gen_mask(2), kCiSystemGen1 | kCiSystemGen2);
  CHECK_EQ(ci_system_gen_mask(4), kCiSystemGen1 | kCiSystemGen2 | kCiSystemGen3);
  // A table generation the system does not support falls to the highest lower one it does.
  CHECK_EQ(ci_level_pcie_gen(kCiSystemGen1 | kCiSystemGen2 | kCiSystemGen3, kCiPcieGen3), kCiPcieGen3);
  CHECK_EQ(ci_level_pcie_gen(kCiSystemGen1 | kCiSystemGen2, kCiPcieGen3), kCiPcieGen2);
  CHECK_EQ(ci_level_pcie_gen(kCiSystemGen1, kCiPcieGen3), kCiPcieGen1);
  CHECK_EQ(ci_level_pcie_gen(kCiSystemGen1 | kCiSystemGen3, kCiPcieGen2), kCiPcieGen1);
  CHECK_EQ(ci_level_pcie_gen(kCiSystemGen1 | kCiSystemGen2 | kCiSystemGen3, 7), kCiPcieGen3);   // beyond gen 3: held at 3
  CHECK_EQ(ci_level_pcie_gen(kCiSystemGen1 | kCiSystemGen2, kCiPcieGen1), kCiPcieGen1);
  for (const uint16_t l : {1, 2, 4, 8, 12, 16}) CHECK_EQ(ci_level_pcie_lanes(8, l), l);
  for (const uint16_t l : {0, 3, 5, 32, 0xFFFF}) CHECK_EQ(ci_level_pcie_lanes(8, l), 8);
  // 5.1 PCC fields.
  CHECK_EQ(ci_pcc_cnb_pwrmgt(0, 0xFFFFFFF3), 0xFFFFFFF1);
  CHECK_EQ(ci_pcc_cnb_pwrmgt(1, 0x3), 0x2);
  CHECK_EQ(ci_pcc_cnb_pwrmgt(2, 0), 0x4);
  CHECK_EQ(ci_pcc_cnb_pwrmgt(3, 0), 0x8);
  CHECK_EQ(ci_pcc_cnb_pwrmgt(4, 0), 0x10);
  CHECK_EQ(ci_pcc_cnb_pwrmgt(5, 0x1234), 0x1234);
  CHECK_EQ(ci_pcc_cnb_pwrmgt(kCiNoGpio, 0x1234), 0x1234);
  // Memory-clock switching limits.
  CHECK(ci_vblank_too_short(true, 60, 449) && !ci_vblank_too_short(true, 60, 450));
  CHECK(ci_vblank_too_short(false, 60, 299) && !ci_vblank_too_short(false, 60, 300));
  CHECK(ci_vblank_too_short(false, 121, 5000) && !ci_vblank_too_short(false, 120, 5000));
}

void test_voltage_setup() {
  CiPowerPlay pp = bonaire().powerplay;
  dependency(&pp.mvdd_on_mclk, {{15000, 1500}, {125000, 1600}});
  CiVoltageSetup v;
  // No voltage object table: no rail is controlled, the VDDCI and MVDD caps go.
  {
    Image i;
    CHECK(i.open({}));
    pp.platform_caps = kCiNoGpio | amd_atom::pplib::ATOM_PP_PLATFORM_CAP_VDDCI_CONTROL | amd_atom::pplib::ATOM_PP_PLATFORM_CAP_MVDDCONTROL;
    CHECK(ci_voltage_setup(i.image, pp, &v) == CiPowerStatus::Ok);
    CHECK(v.vddc == CiVoltageControl::None && v.vddci == CiVoltageControl::None && v.mvdd == CiVoltageControl::None);
    CHECK_EQ(v.platform_caps, kCiNoGpio);
    CHECK(v.vddc_table.count == 0 && v.vddci_table.count == 0 && v.mvdd_table.count == 0);
  }
  // VDDC by a ten-entry GPIO LUT (the eight highest kept), VDDCI by SVID2, MVDD by nothing (its cap cleared).
  {
    Image i;
    const Bytes table = cat({object(amd_atom::kVoltageTypeVddc, amd_atom::kVoltageObjGpioLut,
                                    gpio_lut(0x70, {{0x00, 800}, {0x10, 825}, {0x20, 850}, {0x30, 875}, {0x40, 900}, {0x50, 925}, {0x60, 950},
                                                    {0x70, 975}, {0x08, 1000}, {0x18, 1025}})),
                             object(amd_atom::kVoltageTypeVddc, amd_atom::kVoltageObjSvid2, svid2()),
                             object(amd_atom::kVoltageTypeVddci, amd_atom::kVoltageObjSvid2, svid2())});
    CHECK(i.open({{amd_atom::data::kVoltageObjectInfo, table}}));
    pp.platform_caps = amd_atom::pplib::ATOM_PP_PLATFORM_CAP_VDDCI_CONTROL | amd_atom::pplib::ATOM_PP_PLATFORM_CAP_MVDDCONTROL | 0x80;
    CHECK(ci_voltage_setup(i.image, pp, &v) == CiPowerStatus::Ok);
    CHECK(v.vddc == CiVoltageControl::Gpio && v.vddci == CiVoltageControl::Svi2 && v.mvdd == CiVoltageControl::None);
    CHECK_EQ(v.platform_caps, amd_atom::pplib::ATOM_PP_PLATFORM_CAP_VDDCI_CONTROL | 0x80);
    CHECK_EQ(v.vddc_table.count, 8);
    CHECK(v.vddc_table.entries[0].value_mv == 850 && v.vddc_table.entries[0].smio_low == 0x20);
    CHECK(v.vddc_table.entries[7].value_mv == 1025 && v.vddc_table.entries[7].smio_low == 0x18);
    CHECK_EQ(v.vddc_table.mask_low, 0x70);
    CHECK(v.vddci_table.count == 2 && v.vddci_table.entries[0].value_mv == 850 && v.vddci_table.entries[1].value_mv == 1000);
    CHECK_EQ(v.vddci_table.mask_low, 0);
    CHECK_EQ(v.mvdd_table.count, 0);
    // Into the inputs.
    CiDpmInputs in = bonaire();
    ci_apply_voltage_setup(v, &in);
    CHECK(in.options.voltage_control == CiVoltageControl::Gpio && in.options.vddci_control == CiVoltageControl::Svi2 &&
          in.options.mvdd_control == CiVoltageControl::None);
    CHECK(in.options.vddci_controlled && !in.options.mvdd_controlled);
    CHECK(in.vddc.count == 8 && in.vddci.count == 2 && in.mvdd.count == 0 && in.powerplay.platform_caps == v.platform_caps);
    // The GPIO tables reach the SMC table: VDDC Smio patterns and mask.
    FakeBios bios;
    FakeDividers dividers;
    static CiTables t;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK_EQ(t.dpm[dt::kVddcLevel + 7 * smc::ci::SMU7_Discrete_VoltageLevel::kSize + smc::ci::SMU7_Discrete_VoltageLevel::kSmio], 0x18);
    CHECK_EQ(t.dpm[dt::kSmioMaskVddcVid + 3], 0x70);
  }
  // MVDD by a GPIO LUT: the LUT's patterns; SVI2 MVDD from the MVDD-on-memory-clock table.
  {
    Image i;
    const Bytes table = cat({object(amd_atom::kVoltageTypeMvddc, amd_atom::kVoltageObjGpioLut, gpio_lut(0x3, {{1, 1500}, {2, 1600}}))});
    CHECK(i.open({{amd_atom::data::kVoltageObjectInfo, table}}));
    pp.platform_caps = amd_atom::pplib::ATOM_PP_PLATFORM_CAP_MVDDCONTROL;
    CHECK(ci_voltage_setup(i.image, pp, &v) == CiPowerStatus::Ok);
    CHECK(v.vddc == CiVoltageControl::None && v.mvdd == CiVoltageControl::Gpio && v.platform_caps == amd_atom::pplib::ATOM_PP_PLATFORM_CAP_MVDDCONTROL);
    CHECK(v.mvdd_table.count == 2 && v.mvdd_table.entries[1].smio_low == 2 && v.mvdd_table.mask_low == 3);
    const Bytes svi = cat({object(amd_atom::kVoltageTypeMvddc, amd_atom::kVoltageObjSvid2, svid2())});
    CHECK(i.open({{amd_atom::data::kVoltageObjectInfo, svi}}));
    CHECK(ci_voltage_setup(i.image, pp, &v) == CiPowerStatus::Ok);
    CHECK(v.mvdd == CiVoltageControl::Svi2 && v.mvdd_table.count == 2 && v.mvdd_table.entries[1].value_mv == 1600);
  }
  // Failures: a pattern or a mask beyond the 8-bit Smio fields, a malformed LUT, a table that cannot be walked, an unknown revision. The
  // output is left as it was.
  {
    Image i;
    pp.platform_caps = 0;
    CiVoltageSetup keep;
    keep.platform_caps = 0x5A5A;
    CHECK(i.open({{amd_atom::data::kVoltageObjectInfo, object(1, amd_atom::kVoltageObjGpioLut, gpio_lut(0x1FF, {{0x100, 900}}))}}));
    CHECK(ci_voltage_setup(i.image, pp, &keep) == CiPowerStatus::BadTable && keep.platform_caps == 0x5A5A);
    CHECK(i.open({{amd_atom::data::kVoltageObjectInfo, object(1, amd_atom::kVoltageObjGpioLut, gpio_lut(0x1FF, {{0x10, 900}}))}}));
    CHECK(ci_voltage_setup(i.image, pp, &keep) == CiPowerStatus::BadTable);
    Bytes cut = object(1, amd_atom::kVoltageObjGpioLut, gpio_lut(0x3, {{1, 900}, {2, 950}}));
    cut[5] = 9;   // nine entries in a two-entry object
    CHECK(i.open({{amd_atom::data::kVoltageObjectInfo, cut}}));
    CHECK(ci_voltage_setup(i.image, pp, &keep) == CiPowerStatus::BadBios);
    Bytes tiny = object(1, 0, {});
    tiny[2] = 3;
    CHECK(i.open({{amd_atom::data::kVoltageObjectInfo, tiny}}));
    CHECK(ci_voltage_setup(i.image, pp, &keep) == CiPowerStatus::BadBios);
    CHECK(i.open({{amd_atom::data::kVoltageObjectInfo, object(1, 7, svid2())}}, 3, 9));
    CHECK(ci_voltage_setup(i.image, pp, &keep) == CiPowerStatus::BadBios);
    CHECK_EQ(keep.platform_caps, 0x5A5A);
  }
  // Every truncation and every bit flip of a good table: no crash, Ok or a failure.
  {
    const Bytes good = cat({object(1, amd_atom::kVoltageObjGpioLut, gpio_lut(0x30, {{0x10, 900}, {0x20, 1000}})),
                            object(4, amd_atom::kVoltageObjSvid2, svid2())});
    pp.platform_caps = amd_atom::pplib::ATOM_PP_PLATFORM_CAP_VDDCI_CONTROL;
    for (size_t n = 0; n < good.size(); ++n) {
      Image i;
      CHECK(i.open({{amd_atom::data::kVoltageObjectInfo, Bytes(good.begin(), good.begin() + static_cast<long>(n))}}));
      (void)ci_voltage_setup(i.image, pp, &v);
    }
    for (size_t bit = 0; bit < good.size() * 8; ++bit) {
      Bytes f = good;
      f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      Image i;
      CHECK(i.open({{amd_atom::data::kVoltageObjectInfo, f}}));
      const CiPowerStatus s = ci_voltage_setup(i.image, pp, &v);
      CHECK(s == CiPowerStatus::Ok || s == CiPowerStatus::BadBios || s == CiPowerStatus::BadTable);
      if (s == CiPowerStatus::Ok) CHECK(v.vddc_table.count <= kCiVddcLevels && v.vddci_table.count <= kCiVddciLevels);
    }
  }
}

Bytes pin_lut(std::initializer_list<std::pair<uint8_t, uint8_t>> pins) {   // (id, shift)
  Bytes out;
  for (const auto& p : pins) out = cat({out, le16(0x1234), {p.second, p.first}});
  return out;
}

void test_gpio_pins() {
  CiGpioPins pins;
  const uint32_t caps = amd_atom::pplib::ATOM_PP_PLATFORM_CAP_REGULATOR_HOT | amd_atom::pplib::ATOM_PP_PLATFORM_CAP_HARDWAREDC | 0x80;
  {
    Image i;
    CHECK(i.open({}));
    CHECK(ci_gpio_pins(i.image, caps, &pins) == CiPowerStatus::Ok);
    CHECK(pins.vr_hot == kCiNoGpio && pins.ac_dc == kCiNoGpio && pins.pcc == kCiNoGpio && pins.platform_caps == 0x80);
  }
  {
    Image i;
    CHECK(i.open({{amd_atom::data::kGPIO_Pin_LUT, pin_lut({{0x10, 1}, {amd_atom::fw::VDDC_VRHOT_GPIO_PINID, 9}, {amd_atom::fw::VDDC_PCC_GPIO_PINID, 3},
                                                           {amd_atom::fw::PP_AC_DC_SWITCH_GPIO_PINID, 12}, {amd_atom::fw::VDDC_VRHOT_GPIO_PINID, 20}})}}));
    CHECK(ci_gpio_pins(i.image, 0x80, &pins) == CiPowerStatus::Ok);
    CHECK(pins.vr_hot == 9 && pins.ac_dc == 12 && pins.pcc == 3);   // the first entry of an id
    CHECK_EQ(pins.platform_caps, caps);
    CiDpmInputs in = bonaire();
    in.powerplay.platform_caps = 0x80;
    ci_apply_gpio_pins(pins, &in);
    CHECK(in.options.vr_hot_gpio == 9 && in.options.ac_dc_gpio == 12 && in.powerplay.platform_caps == caps);
    // VRHotGpio and AcDcGpio reach the SMC table.
    FakeBios bios;
    FakeDividers dividers;
    static CiTables t;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK_EQ(t.dpm[dt::kVRHotGpio], 9);
    CHECK_EQ(t.dpm[dt::kAcDcGpio], 12);
  }
  {
    // A partial last entry is not read; a table whose size leaves the image is refused.
    Image i;
    Bytes body = pin_lut({{amd_atom::fw::VDDC_VRHOT_GPIO_PINID, 4}});
    body.push_back(0x3E);
    CHECK(i.open({{amd_atom::data::kGPIO_Pin_LUT, body}}));
    CHECK(ci_gpio_pins(i.image, 0, &pins) == CiPowerStatus::Ok && pins.vr_hot == 4 && pins.pcc == kCiNoGpio);
    amdatomtest::ImageBuilder b;
    const uint32_t at = b.data(amd_atom::data::kGPIO_Pin_LUT, pin_lut({{1, 1}}));
    b.bytes()[at] = 0xFF;
    b.bytes()[at + 1] = 0x7F;
    i.bytes = b.build();
    CHECK(i.image.open(ConstByteView(i.bytes.data(), i.bytes.size())) == amd_atom::AtomError::None);
    CiGpioPins keep;
    keep.pcc = 7;
    CHECK(ci_gpio_pins(i.image, 0, &keep) == CiPowerStatus::BadBios && keep.pcc == 7);
  }
}

// A PPLib table (header revision 5) with three states: boot (clock infos 0, 1), battery (2, 3), performance (4, 5, 6: the third is beyond
// the two levels a CI state keeps), the thermal controller `thermal`.
Bytes states_powerplay(uint8_t thermal = amd_atom::pplib::ATOM_PP_THERMALCONTROLLER_CISLANDS) {
  amdsitest::Body b(0x60);
  b.u8(0x04, 1); b.u8(0x05, 3); b.u8(0x06, 4); b.u8(0x07, 16); b.u8(0x08, 24);
  b.u16(0x09, 0x60); b.u16(0x0B, 0x70); b.u16(0x0D, 0xF0);
  b.u16(0x13, 88);
  b.u8(0x19, thermal);
  b.u16(0x21, 0x70); b.u16(0x23, 0xF0);
  const uint8_t states[3][4] = {{0, 0, 1, 1}, {1, 2, 3, 3}, {2, 4, 5, 6}};
  for (uint32_t s = 0; s < 3; ++s) {
    for (uint32_t k = 0; k < 4; ++k) b.u8(0x60 + 4 * s + k, states[s][k]);
  }
  struct Clock { uint32_t sclk, mclk; uint8_t gen; uint16_t lanes; };
  const Clock clocks[7] = {{1, 2, 0, 16},          {1, 2, 0, 16},          {30000, 15000, 0, 8}, {60000, 125000, 1, 16},
                           {30000, 15000, 1, 0},   {100000, 125000, 2, 16}, {110000, 130000, 2, 16}};
  for (uint32_t i = 0; i < 7; ++i) {
    const uint32_t at = 0x70 + 16 * i;
    b.u16(at, clocks[i].sclk & 0xFFFF); b.u8(at + 2, clocks[i].sclk >> 16);
    b.u16(at + 3, clocks[i].mclk & 0xFFFF); b.u8(at + 5, clocks[i].mclk >> 16);
    b.u8(at + 6, clocks[i].gen); b.u16(at + 7, clocks[i].lanes);
  }
  b.u16(0xF0, 0x0008);                    // boot
  b.u16(0xF0 + 24, 0x0001);               // battery
  b.u16(0xF0 + 48, 0x0005 | 0x1000);      // performance (and ACPI, for the ACPI generation)
  b.u8(0xF0 + 48 + 24 + 23, 0);           // the table ends after the last non-clock info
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
  const CiBootLink boot{35000, 20000, 1, 8};
  CiPowerStates s;
  CHECK(ci_power_states(o.pp, boot, kCiSystemGen1 | kCiSystemGen2, &s) == CiPowerStatus::Ok);
  CHECK(s.has_boot && s.has_battery && s.has_performance);
  // The boot state: the boot clocks and link in place of the table's.
  CHECK(s.boot.boot() && s.boot.level_count == 2);
  CHECK(s.boot.levels[0].sclk_10khz == 35000 && s.boot.levels[0].mclk_10khz == 20000 && s.boot.levels[0].pcie_gen == 1 &&
        s.boot.levels[0].pcie_lanes == 8);
  CHECK(s.battery.ui_class() == 1 && s.battery.level_count == 2 && s.battery.levels[1].sclk_10khz == 60000 &&
        s.battery.levels[1].mclk_10khz == 125000 && s.battery.levels[0].pcie_lanes == 8);
  // The performance state keeps two levels; gen 3 on a gen 2 system is gen 2, a lane count of 0 is the boot lanes.
  CHECK(s.performance.ui_class() == 5 && s.performance.level_count == 2);
  CHECK(s.performance.levels[0].pcie_gen == 1 && s.performance.levels[0].pcie_lanes == 8);
  CHECK(s.performance.levels[1].sclk_10khz == 100000 && s.performance.levels[1].pcie_gen == 1 && s.performance.levels[1].pcie_lanes == 16);
  CHECK_EQ(s.acpi_pcie_gen, 1);
  // PCIe capabilities: battery gens 0..1 lanes 8..16, performance gen 1 lanes 8..16.
  CHECK(s.pcie.powersave_min_gen == 0 && s.pcie.powersave_max_gen == 1 && s.pcie.powersave_min_lanes == 8 && s.pcie.powersave_max_lanes == 16);
  CHECK(s.pcie.performance_min_gen == 1 && s.pcie.performance_max_gen == 1 && s.pcie.performance_min_lanes == 8 &&
        s.pcie.performance_max_lanes == 16);
  // On a gen 3 system the performance level keeps gen 3.
  CHECK(ci_power_states(o.pp, boot, kCiSystemGen1 | kCiSystemGen2 | kCiSystemGen3, &s) == CiPowerStatus::Ok);
  CHECK(s.performance.levels[1].pcie_gen == 2 && s.pcie.performance_max_gen == 2);
  // Only a performance state: the power-saving range copies it. Only a battery state: the other way round.
  {
    Bytes only = states_powerplay();
    only[0xF0 + 24 - 4] = 0x03;   // the battery state becomes balanced
    static OpenedPowerPlay p;
    CHECK(p.open(only));
    CHECK(ci_power_states(p.pp, boot, kCiSystemGen1 | kCiSystemGen2, &s) == CiPowerStatus::Ok);
    CHECK(!s.has_battery && s.pcie.powersave_min_gen == 1 && s.pcie.powersave_max_gen == 1 && s.pcie.powersave_min_lanes == 8);
    only[0xF0 + 48 - 4] = 0x03;   // and the performance one too: no capabilities
    static OpenedPowerPlay q;
    CHECK(q.open(only));
    CiPowerStates keep;
    keep.acpi_pcie_gen = 9;
    CHECK(ci_power_states(q.pp, boot, kCiSystemGen1, &keep) == CiPowerStatus::NoStates && keep.acpi_pcie_gen == 9);
    Bytes battery = states_powerplay();
    battery[0xF0 + 48 - 4] = 0x03;
    static OpenedPowerPlay r;
    CHECK(r.open(battery));
    CHECK(ci_power_states(r.pp, boot, kCiSystemGen1 | kCiSystemGen2, &s) == CiPowerStatus::Ok);
    CHECK(!s.has_performance && s.pcie.performance_min_gen == 0 && s.pcie.performance_max_lanes == 16);
  }
  // Every truncation and bit flip: no crash; Ok, NoStates or BadBios.
  const Bytes good = states_powerplay();
  for (size_t n = 0x30; n < good.size(); n += 3) {
    static OpenedPowerPlay t;
    if (!t.open(Bytes(good.begin(), good.begin() + static_cast<long>(n)))) continue;
    const CiPowerStatus r = ci_power_states(t.pp, boot, kCiSystemGen1, &s);
    CHECK(r == CiPowerStatus::Ok || r == CiPowerStatus::NoStates || r == CiPowerStatus::BadBios);
  }
  for (size_t bit = 0; bit < good.size() * 8; bit += 5) {
    Bytes f = good;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    static OpenedPowerPlay t;
    if (!t.open(f)) continue;
    const CiPowerStatus r = ci_power_states(t.pp, boot, kCiSystemGen1 | kCiSystemGen2 | kCiSystemGen3, &s);
    CHECK(r == CiPowerStatus::Ok || r == CiPowerStatus::NoStates || r == CiPowerStatus::BadBios);
    if (r == CiPowerStatus::Ok) CHECK(s.performance.level_count <= kCiStateLevels && s.boot.level_count <= kCiStateLevels);
  }
}

void test_adjust_and_masks() {
  CiPowerState out;
  CiAdjustInputs in;
  CHECK(ci_adjust_state(CiPowerState(), in, &out) == CiPowerStatus::BadState);
  CiPowerState bad = performance();
  bad.level_count = 3;
  CHECK(ci_adjust_state(bad, in, &out) == CiPowerStatus::BadState);
  // One display, a long blank: levels as they are.
  CHECK(ci_adjust_state(performance(), in, &out) == CiPowerStatus::Ok);
  CHECK(out.levels[0].sclk_10khz == 30000 && out.levels[0].mclk_10khz == 15000 && out.levels[1].mclk_10khz == 125000);
  // Two displays: memory-clock switching off, level 0 at the top memory clock.
  in.active_crtcs = 2;
  CHECK(ci_adjust_state(performance(), in, &out) == CiPowerStatus::Ok);
  CHECK(out.levels[0].mclk_10khz == 125000 && out.levels[1].mclk_10khz == 125000 && out.levels[0].sclk_10khz == 30000);
  in.active_crtcs = 1;
  in.vblank_too_short = true;
  CHECK(ci_adjust_state(performance(), in, &out) == CiPowerStatus::Ok && out.levels[0].mclk_10khz == 125000);
  in.vblank_too_short = false;
  // On battery: the DC clocks; on AC they do not apply.
  in.ac_power = false;
  in.dc_max_sclk_10khz = 60000;
  in.dc_max_mclk_10khz = 100000;
  CHECK(ci_adjust_state(performance(), in, &out) == CiPowerStatus::Ok);
  CHECK(out.levels[1].sclk_10khz == 60000 && out.levels[1].mclk_10khz == 100000 && out.levels[0].sclk_10khz == 30000);
  in.ac_power = true;
  CHECK(ci_adjust_state(performance(), in, &out) == CiPowerStatus::Ok && out.levels[1].sclk_10khz == 100000);
  // VCE: level 0 raised to the VCE state's clocks, level 1 kept above level 0; the VCE clocks cleared without VCE.
  CiPowerState vce = performance();
  vce.vce_active = true;
  vce.vce_sclk_10khz = 120000;
  vce.vce_mclk_10khz = 20000;
  vce.evclk_10khz = 30000;
  CHECK(ci_adjust_state(vce, in, &out) == CiPowerStatus::Ok);
  CHECK(out.levels[0].sclk_10khz == 120000 && out.levels[1].sclk_10khz == 120000 && out.levels[0].mclk_10khz == 20000 &&
        out.levels[1].mclk_10khz == 125000 && out.evclk_10khz == 30000);
  vce.vce_active = false;
  CHECK(ci_adjust_state(vce, in, &out) == CiPowerStatus::Ok && out.evclk_10khz == 0 && out.levels[0].sclk_10khz == 30000);
  // A single level.
  CHECK(ci_adjust_state(state(1, {{50000, 15000, 0, 16}}), in, &out) == CiPowerStatus::Ok && out.level_count == 1);
  // Masks over the Bonaire tables: engine 30000/60000/100000, memory 15000/125000, PCIe (0,8) (1,4) (0,8) (1,16) (1,8) (2,16).
  FakeBios bios;
  FakeDividers dividers;
  static CiTables t;
  CHECK(ci_build_tables(bonaire(), bios, dividers, &t) == CiDpmStatus::Ok);
  CiLevelMasks m = ci_level_masks(t, performance());
  CHECK_EQ(m.sclk, 0x7);
  CHECK_EQ(m.mclk, 0x3);
  CHECK_EQ(m.pcie, 0x28);
  m = ci_level_masks(t, state(1, {{30000, 15000, 0, 8}, {60000, 15000, 1, 16}}));
  CHECK_EQ(m.sclk, 0x3);
  CHECK_EQ(m.mclk, 0x1);
  CHECK_EQ(m.pcie, 0x19);   // (0,8) once, (1,16), (1,8); the second (0,8) dropped; (1,4) below the lanes
  m = ci_level_masks(t, state(1, {{70000, 15000, 0, 16}}));
  CHECK_EQ(m.sclk, 0);
  CHECK(ci_level_masks(t, CiPowerState()).sclk == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The SMC side on a fake Bonaire

constexpr uint32_t kRcu = 0xC0000004, kPc = 0x80000370;
constexpr uint32_t kDpmTable = 0x21000, kSoftRegisters = 0x20800, kArbTable = 0x22000, kFuseTable = 0x22400, kMcTable = 0x23000;

struct Board {
  FakeAmdSiGpu gpu{Gen::Gfx7};
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access{gpu.bar, Generation::Gfx7, time};
  AmdSiSmc smc{access, Chip::Bonaire};
  AmdSiFirmwareImage image{allocator};
  FakeBios bios;
  FakeDividers dividers;
  Bytes file;
  bool starts = true;          // releasing the reset puts the PC in the firmware
  bool interrupts = true;      // and FIRMWARE_FLAGS.INTERRUPTS_ENABLED up

  static void put(Bytes& b, uint32_t at, uint32_t v) {
    b[at] = static_cast<uint8_t>(v >> 24);
    b[at + 1] = static_cast<uint8_t>(v >> 16);
    b[at + 2] = static_cast<uint8_t>(v >> 8);
    b[at + 3] = static_cast<uint8_t>(v);
  }
  explicit Board(uint32_t dpm = kDpmTable, uint32_t mc = kMcTable) {
    file.assign(0x1FDEC, 0);
    for (uint32_t i = 0; i < file.size(); ++i) file[i] = static_cast<uint8_t>(i * 3 + 1);
    put(file, 0x30, kSoftRegisters);
    put(file, 0x34, dpm);
    put(file, 0x44, mc);
    put(file, 0x48, kArbTable);
    put(file, 0x4C, kFuseTable);
    (void)image.parse(Chip::Bonaire, FirmwareKind::Smc, FirmwareSet::RadeonLegacy, ConstByteView(file.data(), file.size()));
    gpu.smc_poke(kRcu, 1u << 7);
    gpu.smc_poke(kPc, 0);
    gpu.on_smc_write(g7::kSmcSysconResetCntl, [this](uint32_t v) {
      if ((v & 1) == 0) {
        if (starts) gpu.smc_poke(kPc, 0x20100);
        if (interrupts) gpu.smc_poke(g7::kFirmwareFlags, 1);
      } else {
        gpu.smc_poke(kPc, 0);
      }
    });
    // The boot timings of arbiter set F0, a stale set F1, BIF_LNCNT_RESET with its reset on.
    gpu.bar.poke(g7::kMcArbDramTiming, 0x11112222);
    gpu.bar.poke(g7::kMcArbDramTiming2, 0x33334444);
    gpu.bar.poke(g7::kMcArbBurstTime, 0x15 | (0x3 << 5) | (0x7 << 15));
    gpu.bar.poke(0x27F0, 0xDEAD);
    gpu.bar.poke(0x25BC, 0x100);
    gpu.bar.poke(0x27E8, 0xA0A);
    gpu.bar.poke(g7::kBifLncntReset, 1);
    gpu.smc_poke(g7::kGeneralPwrmgt, g7::kGeneralPwrmgt_ThermalProtectionDis.mask());
    gpu.smc_poke(g7::kSclkPwrmgtCntl, g7::kSclkPwrmgtCntl_SclkPwrmgtOff.mask() | g7::kSclkPwrmgtCntl_ResetBusyCnt.mask() |
                                          g7::kSclkPwrmgtCntl_ResetSclkCnt.mask());
    gpu.smc_poke(g7::kCgSpllSpreadSpectrum, 1);
  }
  bool running() { return smc.running(); }
  std::vector<uint32_t> messages() { return gpu.messages; }
  void clear() {
    gpu.messages.clear();
    gpu.arguments.clear();
  }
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
uint32_t argument_of(Board& b, uint32_t message) {
  for (size_t i = b.gpu.messages.size(); i-- > 0;) {
    if (b.gpu.messages[i] == message) return b.gpu.arguments[i];
  }
  return 0xDEADBEEF;
}
size_t count(Board& b, uint32_t message) { return static_cast<size_t>(std::count(b.gpu.messages.begin(), b.gpu.messages.end(), message)); }

void test_enable() {
  static Board b;
  static AmdSiCiPower power(b.access, b.smc, Chip::Bonaire);
  static CiPowerSetup s = setup();
  CHECK(!power.enabled());
  CiPowerState snap;
  CHECK(!power.snapshot(&snap));
  {
    // The sensors before DPM runs: not running, no clocks (nothing written).
    uint32_t sc = 7, mc = 7;
    CHECK(!power.dpm_running());
    CHECK(!power.current_clocks(&sc, &mc));
    CHECK(sc == 7 && mc == 7);
  }
  CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::Ok);
  CHECK(power.enabled() && b.running());
  // The SMC messages of 5.9 steps 6 to 10 in order.
  CHECK(in_order(b.messages(), {msg::kNoDisplay, msg::kEnableULV, msg::kMASTER_DeepSleep_ON, msg::kVoltage_Cntl_Enable, msg::kDPM_Enable,
                                msg::kMCLKDPM_Enable, msg::kPCIeDPM_Enable, msg::kEnableCac, msg::kEnableDTE, msg::kTDCLimitEnable,
                                msg::kPkgPwrLimitEnable, msg::kPkgPwrSetLimit, msg::kOverDriveSetTargetTdp, msg::kThermal_Cntl_Enable}));
  CHECK_EQ(b.messages().front(), msg::kNoDisplay);   // nothing before the SMC start
  CHECK_EQ(count(b, msg::kEnableVRHotGPIOInterrupt), 0);
  CHECK_EQ(argument_of(b, msg::kOverDriveSetTargetTdp), 140);
  // The registers.
  const uint32_t general = b.gpu.smc_peek(g7::kGeneralPwrmgt);
  CHECK((general & g7::kGeneralPwrmgt_GlobalPwrmgtEn.mask()) != 0);
  CHECK((general & g7::kGeneralPwrmgt_VoltPwrmgtEn.mask()) != 0);
  CHECK((general & g7::kGeneralPwrmgt_DynSpreadSpectrumEn.mask()) != 0);
  CHECK((general & g7::kGeneralPwrmgt_ThermalProtectionDis.mask()) == 0);
  const uint32_t sclk = b.gpu.smc_peek(g7::kSclkPwrmgtCntl);
  CHECK((sclk & g7::kSclkPwrmgtCntl_DynamicPmEn.mask()) != 0 && (sclk & g7::kSclkPwrmgtCntl_SclkPwrmgtOff.mask()) == 0);
  CHECK((sclk & (g7::kSclkPwrmgtCntl_ResetBusyCnt.mask() | g7::kSclkPwrmgtCntl_ResetSclkCnt.mask())) == 0);
  const uint32_t vrc[8] = {0x3FFFC000, 0x400, 0xC00080, 0xC00200, 0xC01680, 0xC00033, 0xC00033, 0x3FFFC000};
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(b.gpu.smc_peek(g7::kCgFtv0 + 4 * i), vrc[i]);
  CHECK_EQ(b.gpu.smc_peek(g7::kCgSsp), 0xC8);
  const uint32_t gap = b.gpu.smc_peek(g7::kCgDisplayGapCntl);
  CHECK(g7::kCgDisplayGapCntl_DispGap.take(gap) == 3 && g7::kCgDisplayGapCntl_DispGapMchg.take(gap) == 1);
  CHECK_EQ(b.gpu.smc_peek(g7::kLcacMc0Cntl), 0x400005);
  CHECK_EQ(b.gpu.smc_peek(g7::kLcacMc1Cntl), 0x400005);
  CHECK_EQ(b.gpu.smc_peek(g7::kLcacCplCntl), 0x500005);
  CHECK((b.gpu.bar.peek(g7::kMcSeqCntl3) & g7::kMcSeqCntl3_CacEn.mask()) != 0);
  CHECK_EQ(b.gpu.bar.peek(g7::kBifLncntReset) & 1, 0);
  CHECK_EQ(g7::kCgThermalCtrl_DpmEventSrc.take(b.gpu.smc_peek(g7::kCgThermalCtrl)), 2);
  // The LCAC start values went in before the run values.
  {
    const auto writes = b.gpu.smc_writes();
    std::vector<uint32_t> mc0;
    for (const auto& w : writes) {
      if (w.first == g7::kLcacMc0Cntl) mc0.push_back(w.second);
    }
    CHECK(mc0.size() == 2 && mc0[0] == 5 && mc0[1] == 0x400005);
  }
  // The arbiter: F0's timings copied to F1, the arbiter asked for F1, the table's first byte F1.
  CHECK_EQ(b.gpu.bar.peek(0x27F0), 0x11112222);
  CHECK_EQ(b.gpu.bar.peek(0x27FC), 0x33334444);
  CHECK_EQ(g7::kMcArbBurstTime_State1.take(static_cast<uint32_t>(b.gpu.bar.peek(g7::kMcArbBurstTime))), 0x15);
  CHECK_EQ(g7::kMcArbBurstTime_State3.take(static_cast<uint32_t>(b.gpu.bar.peek(g7::kMcArbBurstTime))), 0x7);
  CHECK_EQ(b.gpu.bar.peek(0x25BC), 0x10F);
  CHECK_EQ(b.gpu.bar.peek(0x27E8), 0xA0B);
  CHECK_EQ(b.gpu.smc_peek(kArbTable) >> 24, kCiArbF1);
  // The soft register, the tables in SMC RAM.
  CHECK_EQ(b.gpu.smc_peek(kSoftRegisters + soft::kVoltageChangeTimeout), 0x1000);
  CHECK_EQ(b.gpu.smc_peek(kDpmTable + dt::kGraphicsLevel + 2 * gl::kSize + gl::kSclkFrequency), 100000);
  CHECK(!power.dynamic_ac_timing());
  // The boot state is current; the masks are the tables' (level 0 of each).
  CHECK(power.snapshot(&snap) && snap.level_count == 1 && snap.levels[0].sclk_10khz == 30000);
  CHECK(power.masks().sclk == 1 && power.masks().mclk == 1);
  // Enabling again does nothing.
  b.clear();
  CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::Ok);
  CHECK(b.messages().empty());
  {
    // IAmdSiDpmSensors: TARGET_AND_CURRENT_PROFILE_INDEX's CURR_SCLK_INDEX (20:16) and CURR_MCLK_INDEX (11:8) name levels of the engine and
    // memory DPM tables the SMC runs (their counts are the big-endian bytes at GraphicsDpmLevelCount / MemoryDpmLevelCount).
    IAmdSiDpmSensors& sensors = power;
    CHECK(sensors.dpm_running());
    const uint32_t counts = b.gpu.smc_peek(kDpmTable + dt::kGraphicsDpmLevelCount);
    const uint32_t graphics = counts >> 24, memory = (counts >> 16) & 0xFF;
    CHECK(graphics >= 3 && memory >= 2);
    for (uint32_t i = 0; i < graphics; ++i) {
      const uint32_t m = i < memory ? i : memory - 1;
      b.gpu.smc_poke(g7::kTargetAndCurrentProfileIndex, i << 16 | m << 8 | 0x5u << 4);   // CURRENT_STATE set too
      uint32_t sc = 0, mc = 0;
      CHECK(sensors.current_clocks(&sc, &mc));
      CHECK_EQ(sc, b.gpu.smc_peek(kDpmTable + dt::kGraphicsLevel + i * gl::kSize + gl::kSclkFrequency));
      CHECK_EQ(mc, b.gpu.smc_peek(kDpmTable + dt::kMemoryLevel + m * ml::kSize + ml::kMclkFrequency));
    }
    // An index past a table: 0 for that clock.
    b.gpu.smc_poke(g7::kTargetAndCurrentProfileIndex, graphics << 16 | 15u << 8);
    uint32_t sc = 1, mc = 1;
    CHECK(sensors.current_clocks(&sc, &mc));
    CHECK_EQ(sc, 0);
    CHECK_EQ(mc, memory > 15 ? mc : 0);
    b.gpu.smc_poke(g7::kTargetAndCurrentProfileIndex, 0);
    // The temperature is the SMC's thermal sensor (15.5).
    int32_t t = 0;
    CHECK(sensors.temperature(&t));
    CHECK_EQ(static_cast<uint32_t>(t), static_cast<uint32_t>(b.smc.temperature_millicelsius()));
  }

  // --- The performance state: the masks the levels allow.
  CiAdjustInputs adjust;
  adjust.active_crtcs = 0;
  CHECK(power.set_power_state(performance(), adjust) == CiPowerStatus::Ok);
  CHECK(b.messages() == std::vector<uint32_t>({msg::kSCLKDPM_SetEnabledMask, msg::kMCLKDPM_SetEnabledMask}));
  CHECK(b.gpu.arguments == std::vector<uint32_t>({0x7, 0x3}));
  CHECK(power.masks().sclk == 7 && power.masks().mclk == 3 && power.masks().pcie == 0x28);
  CHECK(power.snapshot(&snap) && snap.level_count == 2 && snap.levels[1].sclk_10khz == 100000);
  // An engine clock above the table: the top level becomes it, frozen around the upload.
  b.clear();
  CiPowerState od = performance();
  od.levels[1].sclk_10khz = 110000;
  CHECK(power.set_power_state(od, adjust) == CiPowerStatus::Ok);
  CHECK(b.messages() == std::vector<uint32_t>({msg::kSCLKDPM_FreezeLevel, msg::kSCLKDPM_UnfreezeLevel, msg::kSCLKDPM_SetEnabledMask,
                                               msg::kMCLKDPM_SetEnabledMask}));
  CHECK_EQ(b.gpu.smc_peek(kDpmTable + dt::kGraphicsLevel + 2 * gl::kSize + gl::kSclkFrequency), 110000);
  // The same state again: nothing to rebuild.
  b.clear();
  CHECK(power.set_power_state(od, adjust) == CiPowerStatus::Ok);
  CHECK_EQ(count(b, msg::kSCLKDPM_FreezeLevel), 0);
  // Back to the table's clock: the top level is restored.
  b.clear();
  CHECK(power.set_power_state(performance(), adjust) == CiPowerStatus::Ok);
  CHECK_EQ(count(b, msg::kSCLKDPM_FreezeLevel), 1);
  CHECK_EQ(b.gpu.smc_peek(kDpmTable + dt::kGraphicsLevel + 2 * gl::kSize + gl::kSclkFrequency), 100000);
  // A memory clock above the table: memory frozen, the memory level replaced.
  b.clear();
  CiPowerState odm = performance();
  odm.levels[1].mclk_10khz = 130000;
  CHECK(power.set_power_state(odm, adjust) == CiPowerStatus::Ok);
  CHECK(in_order(b.messages(), {msg::kMCLKDPM_FreezeLevel, msg::kMCLKDPM_UnfreezeLevel, msg::kMCLKDPM_SetEnabledMask}));
  CHECK_EQ(b.gpu.smc_peek(kDpmTable + dt::kMemoryLevel + 1 * ml::kSize + ml::kMclkFrequency), 130000);
  // Two displays: the memory levels rebuilt (no freeze), memory level 0 off.
  b.clear();
  adjust.active_crtcs = 2;
  CHECK(power.set_power_state(performance(), adjust) == CiPowerStatus::Ok);
  CHECK_EQ(argument_of(b, msg::kMCLKDPM_SetEnabledMask), 0x2);
  CHECK_EQ(count(b, msg::kSCLKDPM_FreezeLevel), 0);
  adjust.active_crtcs = 1;
  CHECK(power.set_power_state(performance(), adjust) == CiPowerStatus::Ok);
  // A state without levels.
  CHECK(power.set_power_state(CiPowerState(), adjust) == CiPowerStatus::BadState);

  // --- Forced levels.
  b.clear();
  b.gpu.smc_poke(g7::kTargetAndCurrentProfileIndex, g7::kTargetAndCurrentProfileIndex_CurrSclkIndex.place(2) |
                                                         g7::kTargetAndCurrentProfileIndex_CurrMclkIndex.place(1));
  b.gpu.smc_poke(g7::kTargetAndCurrentProfileIndex1, g7::kTargetAndCurrentProfileIndex1_CurrPcieIndex.place(5));
  CHECK(power.force_level(CiForcedLevel::High) == CiPowerStatus::Ok);
  CHECK(b.messages() == std::vector<uint32_t>({msg::kPCIeDPM_ForceLevel, msg::kSCLKDPM_SetEnabledMask, msg::kMCLKDPM_SetEnabledMask}));
  CHECK(b.gpu.arguments == std::vector<uint32_t>({5, 0x4, 0x2}));
  CHECK(power.forced_level() == CiForcedLevel::High && power.masks().sclk == 4 && power.masks().pcie == 0x20);
  // A state change while forced keeps the level forced.
  b.clear();
  CHECK(power.set_power_state(performance(), adjust) == CiPowerStatus::Ok);
  CHECK_EQ(count(b, msg::kPCIeDPM_ForceLevel), 1);
  b.clear();
  b.gpu.smc_poke(g7::kTargetAndCurrentProfileIndex, 0);
  b.gpu.smc_poke(g7::kTargetAndCurrentProfileIndex1, g7::kTargetAndCurrentProfileIndex1_CurrPcieIndex.place(3));
  CHECK(power.force_level(CiForcedLevel::Low) == CiPowerStatus::Ok);
  CHECK(b.messages() == std::vector<uint32_t>({msg::kSCLKDPM_SetEnabledMask, msg::kMCLKDPM_SetEnabledMask, msg::kPCIeDPM_ForceLevel}));
  CHECK(b.gpu.arguments == std::vector<uint32_t>({0x1, 0x1, 3}));
  // A level the SMC never reports.
  b.gpu.smc_poke(g7::kTargetAndCurrentProfileIndex, g7::kTargetAndCurrentProfileIndex_CurrSclkIndex.place(1));
  CHECK(power.force_level(CiForcedLevel::High) == CiPowerStatus::LevelTimeout);
  CHECK(power.forced_level() == CiForcedLevel::Low);
  b.clear();
  CHECK(power.force_level(CiForcedLevel::Auto) == CiPowerStatus::Ok);
  CHECK(b.messages() == std::vector<uint32_t>({msg::kPCIeDPM_UnForceLevel, msg::kSCLKDPM_SetEnabledMask, msg::kMCLKDPM_SetEnabledMask}));
  CHECK(power.forced_level() == CiForcedLevel::Auto && power.masks().sclk == 7 && power.masks().mclk == 3);

  // --- The display gap.
  b.clear();
  CHECK(power.display_changed(CiDisplayConfig{1, 60, 500}) == CiPowerStatus::Ok);
  CHECK_EQ(g7::kCgDisplayGapCntl_DispGap.take(b.gpu.smc_peek(g7::kCgDisplayGapCntl)), 0);
  CHECK_EQ(g7::kCgDisplayGapCntl_DispGapMchg.take(b.gpu.smc_peek(g7::kCgDisplayGapCntl)), 1);
  CHECK_EQ(b.gpu.smc_peek(g7::kCgDisplayGapCntl2), (16666u - 200 - 500) * 100);
  CHECK_EQ(b.gpu.smc_peek(kSoftRegisters + soft::kPreVBlankGap), 0x64);
  CHECK_EQ(b.gpu.smc_peek(kSoftRegisters + soft::kVBlankTimeout), 700);
  CHECK(b.messages() == std::vector<uint32_t>({msg::kHasDisplay}));
  b.clear();
  CHECK(power.display_changed(CiDisplayConfig{2, 0, 0xFFFFFFFF}) == CiPowerStatus::Ok);
  CHECK_EQ(b.gpu.smc_peek(kSoftRegisters + soft::kVBlankTimeout), 700);   // 60 Hz and 500 us when not given
  CHECK(b.messages() == std::vector<uint32_t>({msg::kNoDisplay}));
  CHECK(power.display_changed(CiDisplayConfig{0, 240, 5000}) == CiPowerStatus::Ok);
  CHECK_EQ(g7::kCgDisplayGapCntl_DispGap.take(b.gpu.smc_peek(g7::kCgDisplayGapCntl)), 3);
  CHECK_EQ(b.gpu.smc_peek(g7::kCgDisplayGapCntl2), 0);   // a blank longer than the frame: no time before it
  CHECK_EQ(b.gpu.smc_peek(kSoftRegisters + soft::kVBlankTimeout), 1000000u / 240);

  // --- UVD: memory level 0 off while it runs, also across a state change; back when it stops.
  b.clear();
  CHECK(power.uvd_dpm(true, true) == CiPowerStatus::Ok);
  CHECK(in_order(b.messages(), {msg::kUVDDPM_SetEnabledMask, msg::kMCLKDPM_SetEnabledMask, msg::kUVDDPM_Enable}));
  CHECK_EQ(argument_of(b, msg::kMCLKDPM_SetEnabledMask), 0x2);
  adjust.active_crtcs = 1;
  b.clear();
  CHECK(power.set_power_state(performance(), adjust) == CiPowerStatus::Ok);
  CHECK_EQ(argument_of(b, msg::kMCLKDPM_SetEnabledMask), 0x2);
  b.clear();
  CHECK(power.uvd_dpm(false, true) == CiPowerStatus::Ok);
  CHECK(in_order(b.messages(), {msg::kMCLKDPM_SetEnabledMask, msg::kUVDDPM_Disable}));
  CHECK_EQ(argument_of(b, msg::kMCLKDPM_SetEnabledMask), 0x3);
  CHECK(power.vce_dpm(true, true) == CiPowerStatus::Ok && power.dpm().vce_on());
  CHECK(power.vce_dpm(false, true) == CiPowerStatus::Ok && !power.dpm().vce_on());
  // VCE through the state.
  CiPowerState vce = performance();
  vce.vce_active = true;
  b.clear();
  CHECK(power.set_power_state(vce, adjust) == CiPowerStatus::Ok);
  CHECK(count(b, msg::kVCEDPM_Enable) == 1 && power.dpm().vce_on());
  CHECK(power.set_power_state(performance(), adjust) == CiPowerStatus::Ok && !power.dpm().vce_on());

  // --- Shut-down, in the drivers' order; the arbiter back on F0 from the set SMC_SCRATCH9 names.
  CHECK(power.uvd_dpm(true, true) == CiPowerStatus::Ok);
  b.gpu.smc_poke(g7::kSmcScratch9, uint32_t{kCiArbF1} << 8);
  b.gpu.bar.poke(0x27F0, 0x55556666);
  b.gpu.bar.poke(0x27FC, 0x77778888);
  b.clear();
  CHECK(power.disable() == CiPowerStatus::Ok);
  CHECK(!power.enabled() && !b.running());
  CHECK(in_order(b.messages(), {msg::kUVDDPM_Disable, msg::kTDCLimitDisable, msg::kDisableDTE, msg::kPkgPwrLimitDisable, msg::kDisableCac,
                                msg::kPCIeDPM_Disable, msg::kDPM_Disable, msg::kMCLKDPM_Disable, msg::kVoltage_Cntl_Disable,
                                msg::kMASTER_DeepSleep_OFF, msg::kDisableULV, msg::kResetToDefaults}));
  const uint32_t off = b.gpu.smc_peek(g7::kGeneralPwrmgt);
  CHECK((off & g7::kGeneralPwrmgt_GlobalPwrmgtEn.mask()) == 0 && (off & g7::kGeneralPwrmgt_ThermalProtectionDis.mask()) != 0);
  CHECK((off & g7::kGeneralPwrmgt_DynSpreadSpectrumEn.mask()) == 0);
  CHECK_EQ(b.gpu.smc_peek(g7::kCgSpllSpreadSpectrum) & 1, 0);
  CHECK((b.gpu.smc_peek(g7::kSclkPwrmgtCntl) & g7::kSclkPwrmgtCntl_DynamicPmEn.mask()) == 0);
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(b.gpu.smc_peek(g7::kCgFtv0 + 4 * i), 0);
  CHECK_EQ(b.gpu.bar.peek(g7::kMcArbDramTiming), 0x55556666);
  CHECK_EQ(b.gpu.bar.peek(g7::kMcArbDramTiming2), 0x77778888);
  CHECK_EQ(b.gpu.bar.peek(0x27E8) & 0xFF, kCiArbF0);
  // Off: nothing more is done, every operation refused.
  b.clear();
  CHECK(power.disable() == CiPowerStatus::Ok && b.messages().empty());
  {
    uint32_t sc = 0, mc = 0;
    CHECK(!power.dpm_running());
    CHECK(!power.current_clocks(&sc, &mc));
  }
  CHECK(power.set_power_state(performance(), adjust) == CiPowerStatus::NotEnabled);
  CHECK(power.force_level(CiForcedLevel::High) == CiPowerStatus::NotEnabled);
  CHECK(power.display_changed(CiDisplayConfig()) == CiPowerStatus::NotEnabled);
  CHECK(power.uvd_dpm(true, true) == CiPowerStatus::NotEnabled);
  CHECK(power.vce_dpm(true, true) == CiPowerStatus::NotEnabled);
  CHECK(!power.snapshot(&snap));
  // And it starts again (a resume).
  CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::Ok && power.enabled());
  CHECK(power.disable() == CiPowerStatus::Ok);
}

void test_options() {
  // No voltage control, no spread, no thermal sensor, no deep sleep, no memory-clock DPM, the VR-hot pin, the PCC pin.
  static Board b;
  static AmdSiCiPower power(b.access, b.smc, Chip::Bonaire);
  static CiPowerSetup s = setup();
  s.inputs.options.voltage_control = CiVoltageControl::None;
  s.inputs.options.sclk_spread = false;
  s.inputs.options.mclk_dpm = false;
  s.inputs.powerplay.platform_caps |= amd_atom::pplib::ATOM_PP_PLATFORM_CAP_REGULATOR_HOT;
  s.thermal_protection = false;
  s.sclk_deep_sleep = false;
  s.pins.pcc = 2;
  b.gpu.smc_poke(g7::kCnbPwrmgtCntl, 0x1);
  CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::Ok);
  CHECK_EQ(b.gpu.smc_peek(g7::kCnbPwrmgtCntl), 0x5);
  const uint32_t general = b.gpu.smc_peek(g7::kGeneralPwrmgt);
  CHECK((general & g7::kGeneralPwrmgt_VoltPwrmgtEn.mask()) == 0 && (general & g7::kGeneralPwrmgt_DynSpreadSpectrumEn.mask()) == 0);
  CHECK((general & g7::kGeneralPwrmgt_ThermalProtectionDis.mask()) != 0);
  CHECK(in_order(b.messages(), {msg::kEnableVRHotGPIOInterrupt, msg::kNoDisplay, msg::kMASTER_DeepSleep_OFF, msg::kDPM_Enable, msg::kPCIeDPM_Enable}));
  CHECK_EQ(count(b, msg::kMCLKDPM_Enable), 0);
  CHECK_EQ(b.gpu.smc_peek(g7::kLcacMc0Cntl), 0);
  b.clear();
  CiAdjustInputs adjust;
  CHECK(power.set_power_state(performance(), adjust) == CiPowerStatus::Ok);
  CHECK(b.messages() == std::vector<uint32_t>({msg::kSCLKDPM_SetEnabledMask}));   // no memory mask without memory-clock DPM
  b.gpu.smc_poke(g7::kTargetAndCurrentProfileIndex, g7::kTargetAndCurrentProfileIndex_CurrSclkIndex.place(2));
  b.gpu.smc_poke(g7::kTargetAndCurrentProfileIndex1, g7::kTargetAndCurrentProfileIndex1_CurrPcieIndex.place(5));
  b.clear();
  CHECK(power.force_level(CiForcedLevel::High) == CiPowerStatus::Ok);
  CHECK(b.messages() == std::vector<uint32_t>({msg::kPCIeDPM_ForceLevel, msg::kSCLKDPM_SetEnabledMask}));
  b.clear();
  CHECK(power.disable() == CiPowerStatus::Ok);
  CHECK_EQ(count(b, msg::kMCLKDPM_Disable), 0);
  CHECK_EQ(count(b, msg::kMASTER_DeepSleep_OFF), 0);
}

void test_mc_table() {
  static Board b;
  static AmdSiCiPower power(b.access, b.smc, Chip::Bonaire);
  static CiPowerSetup s = setup();
  s.dynamic_ac_timing = true;
  s.mc.count = 1;
  s.mc.address[0] = McRegisterAddress{0x0A55, 0x0A56};
  s.mc.range_count = 2;
  s.mc.ranges[0].max_mclk_10khz = 20000;
  s.mc.ranges[0].values[0] = 0x1111;
  s.mc.ranges[1].max_mclk_10khz = 130000;
  s.mc.ranges[1].values[0] = 0x2222;
  s.mc.valid_mask = 1;
  CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::Ok);
  CHECK(power.dynamic_ac_timing());
  // The MC register table went to the header's address (its first word: the register count).
  bool wrote = false;
  for (const auto& w : b.gpu.smc_writes()) wrote |= w.first == kMcTable;
  CHECK(wrote);
  // A memory overdrive rewrites the sets.
  size_t before = 0;
  for (const auto& w : b.gpu.smc_writes()) before += w.first >= kMcTable && w.first < kMcTable + 452;
  CiPowerState odm = performance();
  odm.levels[1].mclk_10khz = 128000;
  CHECK(power.set_power_state(odm, CiAdjustInputs()) == CiPowerStatus::Ok);
  size_t after = 0;
  for (const auto& w : b.gpu.smc_writes()) after += w.first >= kMcTable && w.first < kMcTable + 452;
  CHECK(after > before);
  CHECK(power.disable() == CiPowerStatus::Ok);
  // Without an MC table in the firmware header the start-up fails and the SMC is left stopped.
  static Board none(kDpmTable, 0);
  static AmdSiCiPower p2(none.access, none.smc, Chip::Bonaire);
  CHECK(p2.enable(s, none.image, none.bios, none.dividers) == CiPowerStatus::SmcFailed);
  CHECK(!p2.enabled() && !none.running());
  // An empty table: dynamic AC timing off, no MC writes.
  static Board empty;
  static AmdSiCiPower p3(empty.access, empty.smc, Chip::Bonaire);
  s.mc.range_count = 0;
  CHECK(p3.enable(s, empty.image, empty.bios, empty.dividers) == CiPowerStatus::Ok && !p3.dynamic_ac_timing());
  CHECK(p3.disable() == CiPowerStatus::Ok);
}

void test_failures() {
  static CiPowerSetup s = setup();
  {
    static Board b;
    AmdSiCiPower power(b.access, b.smc, Chip::Tahiti);
    CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::NotCi);
  }
  {
    // The SMC already runs (the PC in the firmware, the clock on).
    static Board b;
    b.gpu.smc_poke(kPc, 0x20100);
    AmdSiCiPower power(b.access, b.smc, Chip::Bonaire);
    CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::SmcRunning);
    CHECK(b.messages().empty() && b.gpu.smc_peek(g7::kCgFtv0) == 0);
  }
  {
    static Board b;
    AmdSiCiPower power(b.access, b.smc, Chip::Bonaire);
    amdsitest::TestAllocator a;
    AmdSiFirmwareImage empty(a);
    CHECK(power.enable(s, empty, b.bios, b.dividers) == CiPowerStatus::NoFirmware);
    CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::Ok);
    CHECK(power.disable() == CiPowerStatus::Ok);
  }
  {
    // A table build failure: the SMC loaded, held in reset again.
    static Board b;
    AmdSiCiPower power(b.access, b.smc, Chip::Bonaire);
    b.bios.fail_engine_at = 1;
    CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::DpmFailed);
    CHECK(power.dpm_error() == CiDpmStatus::NoDivider && !power.enabled() && !b.running());
    CHECK(b.messages().empty());
  }
  {
    // The firmware header names no DPM table.
    static Board b(0);
    AmdSiCiPower power(b.access, b.smc, Chip::Bonaire);
    CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::DpmFailed);
    CHECK(power.dpm_error() == CiDpmStatus::NoFirmwareTable && !b.running());
  }
  {
    // The SMC never reaches its firmware.
    static Board b;
    b.starts = false;
    AmdSiCiPower power(b.access, b.smc, Chip::Bonaire);
    CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::SmcFailed);
    CHECK(!power.enabled() && !b.running() && b.messages().empty());
  }
  {
    // It starts, but never enables its interrupts: shut down again in the disable order.
    static Board b;
    b.interrupts = false;
    AmdSiCiPower power(b.access, b.smc, Chip::Bonaire);
    CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::StartTimeout);
    CHECK(!power.enabled() && !b.running());
    CHECK_EQ(count(b, msg::kResetToDefaults), 1);
    CHECK_EQ(b.gpu.smc_peek(g7::kCgFtv0), 0);
  }
  {
    // The SMC refuses every message.
    static Board b;
    b.gpu.smc_reply = 0xFF;
    AmdSiCiPower power(b.access, b.smc, Chip::Bonaire);
    CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::SmcFailed);
    CHECK(!power.enabled() && !b.running());
    CHECK_EQ(b.messages().front(), msg::kNoDisplay);
  }
  {
    // The thermal controller refuses its alert (the reply turns bad once the range is written).
    static Board b;
    AmdSiCiPower power(b.access, b.smc, Chip::Bonaire);
    b.gpu.on_smc_write(g7::kCgThermalInt, [](uint32_t) { b.gpu.smc_reply = 0xFF; });
    CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::ThermalFailed);
    CHECK(power.thermal_error() == ThermalStatus::SmcFailed && !power.enabled() && !b.running());
  }
}

void test_threads() {
  static Board b;
  static AmdSiCiPower power(b.access, b.smc, Chip::Bonaire);
  static CiPowerSetup s = setup();
  CHECK(power.enable(s, b.image, b.bios, b.dividers) == CiPowerStatus::Ok);
  b.gpu.smc_poke(g7::kTargetAndCurrentProfileIndex, g7::kTargetAndCurrentProfileIndex_CurrSclkIndex.place(2) |
                                                         g7::kTargetAndCurrentProfileIndex_CurrMclkIndex.place(1));
  b.gpu.smc_poke(g7::kTargetAndCurrentProfileIndex1, g7::kTargetAndCurrentProfileIndex1_CurrPcieIndex.place(5));
  std::vector<std::thread> threads;
  int failures[4] = {};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([t, &failures] {
      for (int i = 0; i < 40; ++i) {
        CiAdjustInputs adjust;
        adjust.active_crtcs = static_cast<uint32_t>(i % 3);
        CiPowerState st = performance();
        if ((i & 1) != 0) st.levels[1].sclk_10khz = 110000;
        CiPowerStatus r = CiPowerStatus::Ok;
        switch (t) {
          case 0: r = power.set_power_state(st, adjust); break;
          case 1: r = power.display_changed(CiDisplayConfig{static_cast<uint32_t>(i % 3), 60, 600}); break;
          case 2: r = power.force_level((i & 1) != 0 ? CiForcedLevel::High : CiForcedLevel::Auto); break;
          default: {
            CiPowerState snap;
            r = power.snapshot(&snap) && snap.level_count >= 1 && snap.level_count <= kCiStateLevels ? CiPowerStatus::Ok
                                                                                                    : CiPowerStatus::NotEnabled;
          }
        }
        failures[t] += r != CiPowerStatus::Ok;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  for (int t = 0; t < 4; ++t) CHECK_EQ(failures[t], 0);
  CHECK(power.force_level(CiForcedLevel::Auto) == CiPowerStatus::Ok);
  CHECK(power.disable() == CiPowerStatus::Ok && !b.running());
}

}  // namespace

int main() {
  test_helpers();
  test_voltage_setup();
  test_gpio_pins();
  test_power_states();
  test_adjust_and_masks();
  test_enable();
  test_options();
  test_mc_table();
  test_failures();
  test_threads();
  if (g_failed != 0) {
    printf("AmdSiCiPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiCiPowerTest: all passed\n");
  return 0;
}
