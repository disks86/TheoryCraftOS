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

// Host test of the GFX7 discrete DPM tables and SMC operations (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md section 2 and section 5):
// the PowerPlay facts from a PPLib table (with every truncation and bit flip), the default DPM and PCIe tables, every field of the graphics,
// memory, link, ACPI, ULV, multimedia and arbiter tables, the header fields, BAPM and PmFuses, each failure of the video BIOS services, the
// upload into SMC RAM of a loaded image (only SystemFlags and later of the DPM table, the PmFuses bytes the firmware keeps), the ULV, CAC,
// containment, TDP and UVD / VCE message sequences and their failures, and several threads at once.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <thread>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdSiCiTables.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCiDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmcLayouts.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

namespace dt = smc::ci::SMU7_Discrete_DpmTable;
namespace gl = smc::ci::SMU7_Discrete_GraphicsLevel;
namespace ml = smc::ci::SMU7_Discrete_MemoryLevel;
namespace al = smc::ci::SMU7_Discrete_ACPILevel;
namespace ll = smc::ci::SMU7_Discrete_LinkLevel;
namespace ul = smc::ci::SMU7_Discrete_Ulv;
namespace uv = smc::ci::SMU7_Discrete_UvdLevel;
namespace ex = smc::ci::SMU7_Discrete_ExtClkLevel;
namespace vl = smc::ci::SMU7_Discrete_VoltageLevel;
namespace ae = smc::ci::SMU7_Discrete_MCArbDramTimingTableEntry;
namespace pf = smc::ci::SMU7_Discrete_PmFuses;
using Bytes = std::vector<uint8_t>;

uint32_t be32(const uint8_t* p, uint32_t at) {
  return (uint32_t{p[at]} << 24) | (uint32_t{p[at + 1]} << 16) | (uint32_t{p[at + 2]} << 8) | p[at + 3];
}
uint32_t last(const std::vector<uint32_t>& v) { return v.empty() ? 0xDEADu : v.back(); }
uint32_t be16(const uint8_t* p, uint32_t at) { return (uint32_t{p[at]} << 8) | p[at + 1]; }

// The video BIOS services, answering from formulas; each can be made to fail.
struct FakeBios final : IAmdSiCiPmBios {
  int fail_engine_at = -1, fail_memory_at = -1, fail_arbiter_at = -1;
  int engine_calls = 0, memory_calls = 0, arbiter_calls = 0;
  bool spreads = true;
  uint32_t engine_rate = 50, memory_rate = 40;
  uint32_t post_divider_override = 0;
  uint32_t ref_div = 0;
  uint32_t clkf_override = 0;
  uint8_t burst_override = 0;
  std::vector<uint32_t> engine_vcos, memory_nominals;

  bool engine_dividers(uint32_t sclk, CiEngineDividers* out) override {
    if (engine_calls++ == fail_engine_at) return false;
    out->fb_div = sclk << 4;
    out->ref_div = ref_div;
    out->pll_post_div = 2;
    out->post_divider = post_divider_override != 0 ? post_divider_override : 2 + sclk / 50000;
    return true;
  }
  bool memory_pll(uint32_t mclk, bool strobe, CiMemoryPll* out) override {
    if (memory_calls++ == fail_memory_at) return false;
    out->clkf = clkf_override != 0 ? clkf_override : (mclk / 1000) & 0xFFF;
    out->clkfrac = 5;
    out->vco_mode = 1;
    out->bwcntl = 0x20;
    out->post_div = strobe ? 2 : 1;
    out->yclk_sel = 1;
    out->dll_speed = 3;
    out->qdr = true;
    return true;
  }
  bool engine_spread(uint32_t vco, CiSpread* out) override {
    engine_vcos.push_back(vco);
    if (!spreads) return false;
    *out = CiSpread{engine_rate, 100};
    return true;
  }
  bool memory_spread(uint32_t nominal, CiSpread* out) override {
    memory_nominals.push_back(nominal);
    if (!spreads) return false;
    *out = CiSpread{memory_rate, 50};
    return true;
  }
  bool arbiter_timing(uint32_t sclk, uint32_t mclk, CiArbTiming* out) override {
    if (arbiter_calls++ == fail_arbiter_at) return false;
    out->dram_timing = (sclk / 100) | ((mclk / 100) << 16);
    out->dram_timing2 = 0x00AB0000u | (sclk / 10000);
    out->burst_time = burst_override != 0 ? burst_override : static_cast<uint8_t>((sclk / 10000 + mclk / 10000) & 0x1F);
    return true;
  }
};

struct FakeDividers final : IAmdSiClockDividers {
  int fail_at = -1, calls = 0;
  bool post_divider(uint32_t clock, uint32_t* divider) override {
    if (calls++ == fail_at) return false;
    *divider = clock / 1000;
    return true;
  }
};

struct FakeHooks final : IAmdSiCiEngineHooks {
  std::vector<bool> gating;
  void vce_clock_gating(bool gate) override { gating.push_back(gate); }
};

void dependency(CiDependencyTable* t, std::initializer_list<std::pair<uint32_t, uint16_t>> records) {
  t->count = 0;
  for (const auto& r : records) t->entries[t->count++] = CiClockVoltage{r.first, r.second};
}

// The board of FakeAmdSiCiTables.hpp, as ci_powerplay_from_bios reads it, plus the register and boot facts.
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
  p.phase_count = 2;
  p.phase[0] = CiPhaseShedding{900, 50000, 50000};
  p.phase[1] = CiPhaseShedding{1150, 100000, 125000};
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
  CiClockRegisters& r = in.clocks;
  r.spll_func_cntl = 0x00000002;      // SPLL_PWRON set, SPLL_RESET clear
  r.spll_func_cntl_2 = 0x001000FF;
  r.spll_func_cntl_3 = 0xC0000000;
  r.spll_func_cntl_4 = 0x44;
  r.spll_spread = 0x80000000;
  r.spll_spread_2 = 0xF0000000;
  r.dll_cntl = 0x03000000 | 0x1;
  r.mclk_pwrmgt_cntl = 0x300 | 0x1F;
  r.mpll_ad_func_cntl = 0x100 | 0x7;
  r.mpll_dq_func_cntl = 0x100 | 0x17;
  r.mpll_func_cntl = 0xF0000000 | 0x0FF00000;
  r.mpll_func_cntl_1 = 0xF0000000 | 0x0FFFFFF3;
  r.mpll_func_cntl_2 = 0x12345678;
  r.mpll_ss1 = 0xFC000000 | 0x3FFFFFF;
  r.mpll_ss2 = 0xFFFFF000 | 0xFFF;
  in.memory.mc_seq_misc0 = 0x50000000;   // GDDR5
  in.memory.mc_seq_misc5 = 0x2;
  in.memory.dpg_pipe_stutter_control = 1;
  in.memory.active_crtcs = 1;
  in.vddc = ci_svi2_voltage_table(p.vddc_on_mclk, kCiVddcLevels);
  in.vddci = ci_svi2_voltage_table(p.vddci_on_mclk, kCiVddciLevels);
  in.options = ci_default_options(Chip::Bonaire, 0x6650, false);
  in.options.sclk_spread = in.options.mclk_spread = true;
  in.options.vddci_controlled = true;
  return in;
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

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_helpers() {
  // 5.2: VID = (6200 - 4 mV) / 25; 0 above 1550 mV.
  CHECK_EQ(ci_convert_to_vid(900), 104);
  CHECK_EQ(ci_convert_to_vid(1150), 64);
  CHECK_EQ(ci_convert_to_vid(1550), 0);
  CHECK_EQ(ci_convert_to_vid(1551), 0);
  CHECK_EQ(ci_convert_to_vid(0), 248);
  // 2.3: the largest id (at most 5) whose divided clock is still at least 800.
  CHECK_EQ(ci_deep_sleep_divider_id(799), 0);
  CHECK_EQ(ci_deep_sleep_divider_id(800), 0);
  CHECK_EQ(ci_deep_sleep_divider_id(1600), 1);
  CHECK_EQ(ci_deep_sleep_divider_id(30000), 5);
  CHECK_EQ(ci_deep_sleep_divider_id(12799), 3);
  CHECK_EQ(ci_deep_sleep_divider_id(12800), 4);
  const uint8_t lanes[17] = {0, 1, 2, 0, 3, 0, 0, 0, 4, 0, 0, 0, 5, 0, 0, 0, 6};
  for (uint32_t i = 0; i <= 16; ++i) CHECK_EQ(ci_encode_lanes(i), lanes[i]);
  CHECK_EQ(ci_encode_lanes(32), 0);
  // 2.4: Hawaii 0x67B0 / 0x67B1 revision 0 with memory type 3 in MC_SEQ_MISC0 bits 11:8.
  CHECK_EQ(ci_patch_arb_timing2(0x67B0, 0, 0x300, 100000, 110000, 0x12345678), 0x12000000u | (((0x31 * 100000) / 125000 - 1) << 16) | 0x5678);
  CHECK_EQ(ci_patch_arb_timing2(0x67B1, 0, 0x300, 100000, 130000, 0x12345678), 0x12000000u | (((0x36 * 100000) / 137500 - 1) << 16) | 0x5678);
  CHECK_EQ(ci_patch_arb_timing2(0x67B1, 0, 0x300, 100000, 100000, 0x12345678), 0x12345678);   // below the windows
  CHECK_EQ(ci_patch_arb_timing2(0x67B1, 0, 0x300, 100000, 140000, 0x12345678), 0x12345678);   // above
  CHECK_EQ(ci_patch_arb_timing2(0x67B0, 1, 0x300, 100000, 110000, 0x12345678), 0x12345678);   // other revision
  CHECK_EQ(ci_patch_arb_timing2(0x67B0, 0, 0x200, 100000, 110000, 0x12345678), 0x12345678);   // other memory
  CHECK_EQ(ci_patch_arb_timing2(0x6650, 0, 0x300, 100000, 110000, 0x12345678), 0x12345678);   // other board
  // SVI2 voltage tables: the highest entries when there are more than slots.
  CiDependencyTable d;
  dependency(&d, {{1, 800}, {2, 850}, {3, 900}, {4, 950}, {5, 1000}, {6, 1050}});
  const CiVoltageTable t = ci_svi2_voltage_table(d, 4);
  CHECK_EQ(t.count, 4);
  CHECK(t.entries[0].value_mv == 900 && t.entries[3].value_mv == 1050 && t.mask_low == 0);
  CHECK_EQ(ci_svi2_voltage_table(d, 8).count, 6);
  // Options of 2.1 / 5.1.
  CHECK(ci_default_options(Chip::Bonaire, 0x6650, false).bapm && !ci_default_options(Chip::Hawaii, 0x67B0, false).bapm);
  CHECK(!ci_default_options(Chip::Bonaire, 0x6658, true).mclk_dpm && ci_default_options(Chip::Bonaire, 0x6658, false).mclk_dpm);
  CHECK(ci_default_options(Chip::Bonaire, 0x6650, true).mclk_dpm);
  // The PowerTune defaults by board.
  CHECK(&ci_power_tune_defaults(0x67B8) == &tables::kCiPtHawaiiXt && &ci_power_tune_defaults(0x67B0) == &tables::kCiPtHawaiiXt);
  CHECK(&ci_power_tune_defaults(0x67BA) == &tables::kCiPtHawaiiPro && &ci_power_tune_defaults(0x67B1) == &tables::kCiPtHawaiiPro);
  for (const uint16_t id : {0x6640, 0x6641, 0x6646, 0x6647}) CHECK(&ci_power_tune_defaults(id) == &tables::kCiPtSaturnXt);
  CHECK(&ci_power_tune_defaults(0x6650) == &tables::kCiPtBonaireXt && &ci_power_tune_defaults(0x1234) == &tables::kCiPtBonaireXt);
  CHECK_EQ(tables::kCiPtBonaireXt.svi_load_line_vddc, 0xF);
  CHECK_EQ(tables::kCiPtBonaireXt.bapmti_r[0], 0x79);
  CHECK_EQ(tables::kCiPtBonaireXt.bapmti_rc[14], 0x2B4);   // SouthernSeaIslands.PowerTune.md 5
  CiDpmLevels levels;
  levels.count = 3;
  levels.levels[0].enabled = true;
  levels.levels[2].enabled = true;
  levels.levels[5].enabled = true;   // past count: ignored
  CHECK_EQ(levels.enabled_mask(), 0x5);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(CiDpmStatus::NotUploaded); ++s) {
    CHECK(strcmp(ci_dpm_status_name(static_cast<CiDpmStatus>(s)), "unknown") != 0);
  }
  CHECK(strcmp(ci_dpm_status_name(static_cast<CiDpmStatus>(200)), "unknown") == 0);
  // The layouts the tables rest on (Smc companion).
  CHECK_EQ(dt::kSize, 2024);
  CHECK_EQ(dt::kSystemFlags, 0x6C);
  CHECK_EQ(gl::kSize, 56);
  CHECK_EQ(ml::kSize, 72);
  CHECK_EQ(pf::kSize, 76);
}

void test_powerplay() {
  amdsitest::TestAllocator allocator;
  static OpenedPowerPlay o;
  CHECK(o.open(amdsitest::ci_powerplay()));
  CiPowerPlay p;
  CHECK(ci_powerplay_from_bios(o.pp, allocator, &p) == CiDpmStatus::Ok);
  CHECK_EQ(p.platform_caps, amdsitest::kCiFakeCaps);
  CHECK_EQ(p.ulv_voltage_mv, 900);
  CHECK(p.ulv_state);
  CHECK(p.vddc_on_sclk.count == 3 && p.vddc_on_sclk.entries[2].clock_10khz == 100000 && p.vddc_on_sclk.entries[2].voltage_mv == 1150);
  CHECK(p.vddci_on_mclk.count == 2 && p.vddci_on_mclk.entries[0].voltage_mv == 850);
  CHECK(p.vddc_on_mclk.count == 2 && p.vddc_on_mclk.entries[1].clock_10khz == 125000 && p.vddc_on_mclk.entries[1].voltage_mv == 1100);
  CHECK_EQ(p.mvdd_on_mclk.count, 0);
  CHECK(p.phase_count == 2 && p.phase[1].voltage_mv == 1150 && p.phase[1].sclk_10khz == 100000 && p.phase[1].mclk_10khz == 125000);
  CHECK(p.cac_count == 3 && !p.cac_three_voltages && p.cac[1].vddc == 1000 && p.cac[1].leakage == 1050);
  CHECK(p.uvd_count == 2 && p.uvd[1].vclk_10khz == 40000 && p.uvd[1].dclk_10khz == 50000 && p.uvd[1].voltage_mv == 1050);
  CHECK(p.vce.count == 2 && p.vce.entries[1].clock_10khz == 30000 && p.vce.entries[1].voltage_mv == 1000);
  CHECK(p.samu.count == 1 && p.samu.entries[0].clock_10khz == 20000 && p.samu.entries[0].voltage_mv == 950);
  CHECK(p.acp.count == 2 && p.acp.entries[1].clock_10khz == 40000 && p.acp.entries[1].voltage_mv == 1000);
  CHECK(p.power_tune.present && p.power_tune.revision == 1 && p.power_tune.tdp == 150 && p.power_tune.configurable_tdp == 140 &&
        p.power_tune.tdc == 120 && p.power_tune.low_cac_leakage == 5000 && p.power_tune.high_cac_leakage == 8000 &&
        p.power_tune.maximum_power_delivery_limit == 200);
  CHECK(p.ppm.present && p.ppm.dgpu_tdp == 150000 && p.ppm.tj_max == 95);
  CHECK_EQ(p.fan_output_sensitivity, 0x1234);
  CHECK_EQ(p.dc_max_vddc, 1000);
  CHECK(p.dc_max_vddci == 950 && p.dc_max_sclk_10khz == 60000 && p.dc_max_mclk_10khz == 125000);
  // Without the ULV class: no ULV state.
  Bytes no_ulv = amdsitest::ci_powerplay();
  no_ulv[0xA9 - 4] = 0;
  static OpenedPowerPlay o2;
  CHECK(o2.open(no_ulv));
  CHECK(ci_powerplay_from_bios(o2.pp, allocator, &p) == CiDpmStatus::Ok && !p.ulv_state);
  // No scratch memory: the output is left alone.
  allocator.fail_at = 0;
  allocator.count = 0;
  CiPowerPlay keep;
  keep.ulv_voltage_mv = 77;
  CHECK(ci_powerplay_from_bios(o.pp, allocator, &keep) == CiDpmStatus::NoMemory && keep.ulv_voltage_mv == 77);
  allocator.fail_at = -1;
  // A dependency table with more entries than the structure keeps.
  Bytes big = amdsitest::ci_powerplay();
  big[0x110 - 4] = 17;
  static OpenedPowerPlay o3;
  CHECK(o3.open(big));
  CHECK(ci_powerplay_from_bios(o3.pp, allocator, &keep) == CiDpmStatus::BadTable && keep.ulv_voltage_mv == 77);
  // Every truncation and every bit flip: a result or BadTable, never a read outside the image (ASan).
  const Bytes full = amdsitest::ci_powerplay();
  uint32_t ok = 0, refused = 0;
  for (size_t len = 0x5C; len <= full.size(); ++len) {
    static OpenedPowerPlay ot;
    if (!ot.open(Bytes(full.begin(), full.begin() + static_cast<long>(len)))) continue;
    const CiDpmStatus s = ci_powerplay_from_bios(ot.pp, allocator, &p);
    CHECK(s == CiDpmStatus::Ok || s == CiDpmStatus::BadTable);
    ok += s == CiDpmStatus::Ok;
    refused += s == CiDpmStatus::BadTable;
  }
  CHECK(ok > 0 && refused > 0);
  for (size_t bit = 0; bit < full.size() * 8; ++bit) {
    Bytes flipped = full;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    static OpenedPowerPlay of;
    if (!of.open(flipped)) continue;
    const CiDpmStatus s = ci_powerplay_from_bios(of.pp, allocator, &p);
    CHECK(s == CiDpmStatus::Ok || s == CiDpmStatus::BadTable);
  }
}

void test_default_tables() {
  CiDpmInputs in = bonaire();
  // Repeated clocks collapse into one level.
  dependency(&in.powerplay.vddc_on_sclk, {{30000, 900}, {30000, 950}, {60000, 1000}, {100000, 1150}});
  static CiTables t;
  CHECK(ci_default_dpm_tables(in, &t) == CiDpmStatus::Ok);
  CHECK_EQ(t.sclk.count, 3);
  CHECK(t.sclk.levels[0].value == 30000 && t.sclk.levels[1].value == 60000 && t.sclk.levels[2].value == 100000);
  CHECK_EQ(t.sclk.enabled_mask(), 1);
  CHECK_EQ(t.mclk.count, 2);
  CHECK_EQ(t.mclk.enabled_mask(), 1);
  // PCIe: Bonaire's first entry has the power-saving maximum lanes.
  CHECK_EQ(t.pcie.count, kCiPcieLevels);
  const uint32_t gens[6] = {0, 1, 0, 1, 1, 2}, lanes[6] = {8, 4, 8, 16, 8, 16};
  for (uint32_t i = 0; i < kCiPcieLevels; ++i) {
    CHECK_EQ(t.pcie.levels[i].value, gens[i]);
    CHECK_EQ(t.pcie.levels[i].param, lanes[i]);
  }
  in.chip = Chip::Hawaii;
  CHECK(ci_default_dpm_tables(in, &t) == CiDpmStatus::Ok);
  CHECK_EQ(t.pcie.levels[0].param, 1);   // the power-saving minimum
  // Boot levels: the levels with the BIOS boot clocks.
  in.boot.sclk_10khz = 60000;
  in.boot.mclk_10khz = 125000;
  CHECK(ci_default_dpm_tables(in, &t) == CiDpmStatus::Ok);
  CHECK(t.graphics_boot_level == 1 && t.memory_boot_level == 1);
  in.boot.sclk_10khz = 12345;
  CHECK(ci_default_dpm_tables(in, &t) == CiDpmStatus::Ok && t.graphics_boot_level == 0);
  // Failures.
  CiDpmInputs empty = bonaire();
  empty.powerplay.vddc_on_mclk.count = 0;
  CHECK(ci_default_dpm_tables(empty, &t) == CiDpmStatus::NoLevels);
  CiDpmInputs many = bonaire();
  many.powerplay.vddc_on_sclk.count = 9;
  for (uint32_t i = 0; i < 9; ++i) many.powerplay.vddc_on_sclk.entries[i] = CiClockVoltage{10000 * (i + 1), 900};
  CHECK(ci_default_dpm_tables(many, &t) == CiDpmStatus::TooManyLevels);
  many = bonaire();
  many.powerplay.vddc_on_mclk.count = 7;
  for (uint32_t i = 0; i < 7; ++i) many.powerplay.vddc_on_mclk.entries[i] = CiClockVoltage{10000 * (i + 1), 900};
  CHECK(ci_default_dpm_tables(many, &t) == CiDpmStatus::TooManyLevels);
}

void test_build() {
  const CiDpmInputs in = bonaire();
  FakeBios bios;
  FakeDividers dividers;
  static CiTables t;
  CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
  const uint8_t* d = t.dpm;
  // Voltage tables (SVI2): counts, voltages * 4, the SIDD values from the CAC table, no SMIO.
  CHECK_EQ(be32(d, dt::kVddcLevelCount), 2);
  CHECK_EQ(be32(d, dt::kVddciLevelCount), 2);
  CHECK_EQ(be32(d, dt::kMvddLevelCount), 0);
  const uint32_t v1 = dt::kVddcLevel + 1 * dt::kVddcLevelStride;
  CHECK_EQ(be16(d, v1 + vl::kVoltage), 1100 * 4);
  // 1100 mV is not in the VDDC-on-engine-clock table: the first entry above it (1150, index 2).
  CHECK_EQ(be16(d, v1 + vl::kStdVoltageLoSidd), 1150 * 4);
  CHECK_EQ(be16(d, v1 + vl::kStdVoltageHiSidd), 1200 * 4);
  CHECK_EQ(be16(d, dt::kVddcLevel + vl::kStdVoltageLoSidd), 900 * 4);   // exact match: index 0
  CHECK_EQ(be16(d, dt::kVddcLevel + vl::kStdVoltageHiSidd), 950 * 4);
  CHECK_EQ(d[dt::kVddcLevel + vl::kSmio], 0);
  CHECK_EQ(be16(d, dt::kVddciLevel + vl::kVoltage), 850 * 4);
  CHECK_EQ(be32(d, dt::kSmioMaskVddcVid), 0);
  // Graphics levels.
  CHECK_EQ(t.sclk.count, 3);
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t g = dt::kGraphicsLevel + i * gl::kSize;
    const uint32_t sclk = in.powerplay.vddc_on_sclk.entries[i].clock_10khz;
    const uint32_t fbdiv = sclk << 4;
    CHECK_EQ(be32(d, g + gl::kFlags), 0);
    CHECK_EQ(be32(d, g + gl::kSclkFrequency), sclk);
    CHECK_EQ(be32(d, g + gl::kMinVddc), in.powerplay.vddc_on_sclk.entries[i].voltage_mv * 4u);
    CHECK_EQ(be16(d, g + gl::kActivityLevel), kCiGraphicsActivity);
    CHECK_EQ(be32(d, g + gl::kCgSpllFuncCntl3), 0xC0000000u | fbdiv | (1u << 28));
    CHECK_EQ(be32(d, g + gl::kCgSpllFuncCntl4), 0x44);
    // CLK_S = 10000 * 5 / (1 * 50) = 1000; CLK_V = 4 * 100 * fbdiv / (1000 * 10000).
    CHECK_EQ(be32(d, g + gl::kSpllSpreadSpectrum), 0x80000000u | (1000u << 4) | 1);
    CHECK_EQ(be32(d, g + gl::kSpllSpreadSpectrum2), 0xF0000000u | (400ull * fbdiv / 10000000));
    CHECK_EQ(d[g + gl::kSclkDid], 2 + sclk / 50000);
    CHECK_EQ(d[g + gl::kDisplayWatermark], i == 2 ? 1 : 0);
    CHECK_EQ(d[g + gl::kEnabledForActivity], i == 0 ? 1 : 0);
    CHECK_EQ(d[g + gl::kEnabledForThrottle], 1);
    CHECK_EQ(d[g + gl::kDeepSleepDivId], i <= 1 ? ci_deep_sleep_divider_id(sclk) : 0);
  }
  CHECK_EQ(bios.engine_vcos[1], 60000 * 2);   // vco = sclk * ucPllPostDiv
  // Phases: 30000 < 50000 -> 0; 60000 < 100000 -> 1; 100000 past every entry -> 1.
  CHECK_EQ(be32(d, dt::kGraphicsLevel + gl::kMinVddcPhases), 0);
  CHECK_EQ(be32(d, dt::kGraphicsLevel + gl::kSize + gl::kMinVddcPhases), 1);
  CHECK_EQ(be32(d, dt::kGraphicsLevel + 2 * gl::kSize + gl::kMinVddcPhases), 1);
  // Memory levels: 15000 (strobe, stutter) and 125000 (EDC).
  const uint32_t m0 = dt::kMemoryLevel, m1 = dt::kMemoryLevel + ml::kSize;
  CHECK_EQ(be32(d, m0 + ml::kMclkFrequency), 15000);
  CHECK_EQ(be32(d, m0 + ml::kMinVddc), 900 * 4);
  CHECK_EQ(be32(d, m0 + ml::kMinVddci), 850 * 4);
  CHECK_EQ(be32(d, m0 + ml::kMinMvdd), 0);
  CHECK_EQ(be32(d, m0 + ml::kMinVddcPhases), 0);
  CHECK(d[m0 + ml::kStrobeEnable] == 1 && d[m0 + ml::kStutterEnable] == 1 && d[m0 + ml::kEdcReadEnable] == 0 && d[m0 + ml::kEdcWriteEnable] == 0);
  CHECK_EQ(d[m0 + ml::kStrobeRatio], (15000 - 10000) / 2500);
  CHECK_EQ(be16(d, m0 + ml::kActivityLevel), kCiMemoryLevel0Activity);
  CHECK(d[m0 + ml::kEnabledForActivity] == 1 && d[m0 + ml::kEnabledForThrottle] == 1 && d[m0 + ml::kDownH] == 100);
  CHECK_EQ(d[m0 + ml::kDisplayWatermark], 0);
  CHECK_EQ(be32(d, m1 + ml::kMclkFrequency), 125000);
  CHECK_EQ(be32(d, m1 + ml::kMinVddc), 1100 * 4);
  CHECK_EQ(be32(d, m1 + ml::kMinVddci), 1000 * 4);
  CHECK_EQ(be32(d, m1 + ml::kMinVddcPhases), 1);   // 125000 is not below any entry's memory clock
  CHECK(d[m1 + ml::kStrobeEnable] == 0 && d[m1 + ml::kStutterEnable] == 0 && d[m1 + ml::kEdcReadEnable] == 1 && d[m1 + ml::kEdcWriteEnable] == 1);
  CHECK_EQ(d[m1 + ml::kStrobeRatio], (125000 - 60000) / 5000);
  CHECK_EQ(be16(d, m1 + ml::kActivityLevel), kCiMemoryActivity);
  CHECK_EQ(d[m1 + ml::kDisplayWatermark], 1);
  // MPLL words of level 1 (not strobe: post_div 1).
  CHECK_EQ(be32(d, m1 + ml::kMpllFuncCntl), 0xF0000000u | (0x20u << 20));
  CHECK_EQ(be32(d, m1 + ml::kMpllFuncCntl_1), 0xF0000000u | (125u << 16) | (5u << 4) | 1);
  CHECK_EQ(be32(d, m1 + ml::kMpllFuncCntl_2), 0x12345678);
  CHECK_EQ(be32(d, m1 + ml::kMpllAdFuncCntl), 0x100 | 1);
  CHECK_EQ(be32(d, m1 + ml::kMpllDqFuncCntl), 0x100 | 0x10 | 1);   // GDDR5: YCLK_SEL and the post divider
  CHECK_EQ(be32(d, m0 + ml::kMpllAdFuncCntl), 0x100 | 2);
  // Memory spread: nominal = 125000 * 4 * 2; CLKS = 10000 * 5 / 40; CLKV = (131 * 50 * 40 / 100) * 100^2 / nominal.
  CHECK_EQ(bios.memory_nominals[1], 125000u * 4 * 2);
  CHECK_EQ(be32(d, m1 + ml::kMpllSs1), 0xFC000000u | (2620ull * 10000 / 1000000));
  CHECK_EQ(be32(d, m1 + ml::kMpllSs2), 0xFFFFF000u | 1250);
  // DLL: level 0 in strobe mode from MC_SEQ_MISC5 bit 1 (on); level 1 outside it, the default (off).
  CHECK_EQ(be32(d, m0 + ml::kMclkPwrmgtCntl), 0x300 | 3);
  CHECK_EQ(be32(d, m1 + ml::kMclkPwrmgtCntl), 3);
  CHECK_EQ(be32(d, m1 + ml::kDllCntl), 0x03000001);
  // Link levels.
  CHECK_EQ(d[dt::kLinkLevelCount], 6);
  const uint8_t lane_codes[6] = {4, 3, 4, 6, 4, 6};
  for (uint32_t i = 0; i < 6; ++i) {
    const uint32_t l = dt::kLinkLevel + i * ll::kSize;
    CHECK_EQ(d[l + ll::kPcieLaneCount], lane_codes[i]);
    CHECK_EQ(d[l + ll::kEnabledForActivity], 1);
    CHECK_EQ(be32(d, l + ll::kDownT), kCiLinkDownT);
    CHECK_EQ(be32(d, l + ll::kUpT), kCiLinkUpT);
  }
  CHECK_EQ(d[dt::kLinkLevel + 5 * ll::kSize + ll::kPcieGenSpeed], 2);
  // ACPI levels.
  const uint32_t a = dt::kACPILevel;
  CHECK_EQ(be32(d, a + al::kFlags), 0);
  CHECK_EQ(be32(d, a + al::kMinVddc), 900 * 4);
  CHECK_EQ(be32(d, a + al::kMinVddcPhases), 0);
  CHECK_EQ(be32(d, a + al::kSclkFrequency), 10000);
  CHECK_EQ(d[a + al::kSclkDid], 2);
  CHECK_EQ(be32(d, a + al::kCgSpllFuncCntl), 0x1);    // SPLL_PWRON cleared, SPLL_RESET set
  CHECK_EQ(be32(d, a + al::kCgSpllFuncCntl2), 0x00100004);
  CHECK_EQ(be32(d, a + al::kCgSpllFuncCntl3), 0xC0000000);
  CHECK_EQ(be32(d, a + al::kSpllSpreadSpectrum), 0x80000000);
  const uint32_t ma = dt::kMemoryACPILevel;
  CHECK_EQ(be32(d, ma + ml::kMinVddc), 900 * 4);
  CHECK_EQ(be32(d, ma + ml::kMinVddci), 850 * 4);
  CHECK_EQ(be32(d, ma + ml::kMclkFrequency), 0);
  CHECK_EQ(be32(d, ma + ml::kMclkPwrmgtCntl), 0x3001F);   // resets set, PDNB cleared
  CHECK_EQ(be32(d, ma + ml::kDllCntl), 0x1);              // bypasses cleared
  CHECK_EQ(be32(d, ma + ml::kMpllSs1), 0xFFFFFFFF);
  CHECK_EQ(be16(d, ma + ml::kActivityLevel), kCiMemoryActivity);
  CHECK(d[ma + ml::kDownH] == 100 && d[ma + ml::kEnabledForActivity] == 0);
  // ULV: (900 - 900) / 6.25 mV.
  CHECK(t.ulv);
  CHECK_EQ(d[dt::kUlv + ul::kVddcOffsetVid], 0);
  CHECK_EQ(d[dt::kUlv + ul::kVddcPhase], 0);
  // Multimedia levels: VCE, ACP (unscaled voltage), SAMU and UVD.
  CHECK_EQ(d[dt::kVceLevelCount], 2);
  CHECK_EQ(be32(d, dt::kVceLevel + ex::kSize + ex::kFrequency), 30000);
  CHECK_EQ(be16(d, dt::kVceLevel + ex::kSize + ex::kMinVoltage), 1000 * 4);
  CHECK_EQ(d[dt::kVceLevel + ex::kSize + ex::kDivider], 30);
  CHECK_EQ(d[dt::kVceLevel + ex::kMinPhases], 1);
  CHECK_EQ(d[dt::kAcpLevelCount], 2);
  CHECK_EQ(be16(d, dt::kAcpLevel + ex::kSize + ex::kMinVoltage), 1000);
  CHECK_EQ(d[dt::kAcpLevel + ex::kSize + ex::kDivider], 40);
  CHECK_EQ(d[dt::kSamuLevelCount], 1);
  CHECK_EQ(be32(d, dt::kSamuLevel + ex::kFrequency), 20000);
  CHECK_EQ(be16(d, dt::kSamuLevel + ex::kMinVoltage), 950 * 4);
  CHECK_EQ(d[dt::kUvdLevelCount], 2);
  const uint32_t u1 = dt::kUvdLevel + uv::kSize;
  CHECK_EQ(be32(d, u1 + uv::kVclkFrequency), 40000);
  CHECK_EQ(be32(d, u1 + uv::kDclkFrequency), 50000);
  CHECK_EQ(be16(d, u1 + uv::kMinVddc), 1050 * 4);
  CHECK(d[u1 + uv::kVclkDivider] == 40 && d[u1 + uv::kDclkDivider] == 50 && d[u1 + uv::kMinVddcPhases] == 1);
  CHECK(t.uvd_count == 2 && t.vce_count == 2 && t.acp_count == 2 && t.samu_count == 1);
  // Arbiter table: entry [sclk level][mclk level], 6 memory slots per engine level.
  CHECK_EQ(bios.arbiter_calls, 6);
  for (uint32_t i = 0; i < 3; ++i) {
    for (uint32_t j = 0; j < 2; ++j) {
      const uint32_t e = (i * kCiMemoryLevels + j) * ae::kSize;
      const uint32_t sclk = t.sclk.levels[i].value, mclk = t.mclk.levels[j].value;
      CHECK_EQ(be32(t.arbiter, e + ae::kMcArbDramTiming), (sclk / 100) | ((mclk / 100) << 16));
      CHECK_EQ(be32(t.arbiter, e + ae::kMcArbDramTiming2), 0x00AB0000u | (sclk / 10000));
      CHECK_EQ(t.arbiter[e + ae::kMcArbBurstTime], (sclk / 10000 + mclk / 10000) & 0x1F);
    }
  }
  CHECK_EQ(be32(t.arbiter, (0 * kCiMemoryLevels + 2) * ae::kSize), 0);   // unused slot
  // Boot levels and header fields.
  CHECK(d[dt::kGraphicsBootLevel] == 0 && d[dt::kMemoryBootLevel] == 0 && d[dt::kUvdBootLevel] == 0);
  CHECK_EQ(be32(d, dt::kSystemFlags), 0x1u | 0x2u | 0x4u);   // GPIO_DC, STEPVDDC, GDDR5
  CHECK(d[dt::kGraphicsDpmLevelCount] == 3 && d[dt::kMemoryDpmLevelCount] == 2);
  CHECK_EQ(be16(d, dt::kTemperatureLimitHigh), 100000u * 256 / 1000);
  CHECK_EQ(be16(d, dt::kTemperatureLimitLow), 99500u * 256 / 1000);
  CHECK_EQ(be16(d, dt::kVddcVddciDelta), kCiVddcVddciDelta);
  CHECK_EQ(d[dt::kPCIeBootLinkLevel], 5);
  CHECK_EQ(d[dt::kSVI2Enable], 1);
  CHECK_EQ(d[dt::kThermGpio], kCiThermGpio);
  CHECK_EQ(be32(d, dt::kSclkStepSize), kCiSclkStepSize);
  CHECK(be16(d, dt::kBootVddc) == 900 * 4 && be16(d, dt::kBootVddci) == 850 * 4 && be16(d, dt::kBootMVdd) == 1500 * 4);
  CHECK(d[dt::kVRHotGpio] == kCiNoGpio && d[dt::kAcDcGpio] == kCiNoGpio);
  CHECK(d[dt::kGraphicsInterval] == 1 && d[dt::kMemoryInterval] == 1 && d[dt::kUVDInterval] == 1 && d[dt::kPCIeGenInterval] == 1);
  CHECK_EQ(be16(d, dt::kFpsHighT), 0);
  // BAPM.
  CHECK_EQ(be16(d, dt::kDefaultTdp), 150 * 256);
  CHECK_EQ(be16(d, dt::kTargetTdp), 140 * 256);
  CHECK_EQ(d[dt::kGpuTjMax], 100);
  CHECK_EQ(d[dt::kGpuTjHyst], kCiGpuTjHyst);
  CHECK_EQ(d[dt::kDTEAmbientTempBase], tables::kCiPtBonaireXt.dte_ambient_temp_base);
  CHECK_EQ(be16(d, dt::kPPM_PkgPwrLimit), 150000u * 256 / 1000);
  CHECK_EQ(be16(d, dt::kPPM_TemperatureLimit), 95 * 256);
  CHECK_EQ(be32(d, dt::kBAPM_TEMP_GRADIENT), tables::kCiPtBonaireXt.bapm_temp_gradient);
  CHECK_EQ(be16(d, dt::kBAPMTI_R + 14 * dt::kBAPMTI_RStride), tables::kCiPtBonaireXt.bapmti_r[14]);
  CHECK_EQ(be16(d, dt::kBAPMTI_RC + 3 * dt::kBAPMTI_RCStride), tables::kCiPtBonaireXt.bapmti_rc[3]);
  // PmFuses.
  CHECK(t.fuses_valid);
  const uint8_t* f = t.fuses;
  const uint8_t lo[3] = {104, 88, 64}, hi[3] = {96, 80, 56};
  for (uint32_t i = 0; i < 3; ++i) {
    CHECK_EQ(f[pf::kBapmVddCVidLoSidd + i], lo[i]);
    CHECK_EQ(f[pf::kBapmVddCVidHiSidd + i], hi[i]);
    CHECK_EQ(f[pf::kBapmVddCVidHiSidd2 + i], 0);
  }
  CHECK(f[pf::kVddCVid] == ci_convert_to_vid(900) && f[pf::kVddCVid + 1] == ci_convert_to_vid(1100) && f[pf::kVddCVid + 2] == 0);
  CHECK(f[pf::kSviLoadLineEn] == tables::kCiPtBonaireXt.svi_load_line_en && f[pf::kSviLoadLineVddC] == tables::kCiPtBonaireXt.svi_load_line_vddc);
  CHECK(f[pf::kSviLoadLineTrimVddC] == kCiSviLoadLineTrim && f[pf::kSviLoadLineOffsetVddC] == 0);
  CHECK_EQ(be16(f, pf::kTDC_VDDC_PkgLimit), 120 * 256);
  CHECK_EQ(f[pf::kTDC_MAWt], tables::kCiPtBonaireXt.tdc_mawt);
  CHECK_EQ(f[pf::kTdcWaterfallCtl], tables::kCiPtBonaireXt.tdc_waterfall_ctl);
  CHECK_EQ(be16(f, pf::kFuzzyFan_PwmSetDelta), kCiFuzzyFanDefault);
  CHECK(f[pf::kGnbLPMLMaxVid] == 104 && f[pf::kGnbLPMLMinVid] == 56);
  CHECK_EQ(be16(f, pf::kBapmVddCBaseLeakageHiSidd), 80 * 256);
  CHECK_EQ(be16(f, pf::kBapmVddCBaseLeakageLoSidd), 50 * 256);
}

void test_build_variants() {
  FakeBios bios;
  FakeDividers dividers;
  static CiTables t;
  // No spread entries: the read words unchanged.
  {
    CiDpmInputs in = bonaire();
    bios.spreads = false;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK_EQ(be32(t.dpm, dt::kGraphicsLevel + gl::kSpllSpreadSpectrum), 0x80000000);
    CHECK_EQ(be32(t.dpm, dt::kMemoryLevel + ml::kMpllSs2), 0xFFFFFFFF);
    bios.spreads = true;
  }
  // GPIO voltage control: the pin patterns and mask, no SVI2.
  {
    CiDpmInputs in = bonaire();
    in.options.voltage_control = CiVoltageControl::Gpio;
    in.vddc.entries[0].smio_low = 0x3;
    in.vddc.entries[1].smio_low = 0x5;
    in.vddc.mask_low = 0x7;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK(t.dpm[dt::kVddcLevel + vl::kSmio] == 3 && t.dpm[dt::kVddcLevel + dt::kVddcLevelStride + vl::kSmio] == 5);
    CHECK_EQ(be32(t.dpm, dt::kSmioMaskVddcVid), 7);
    CHECK_EQ(t.dpm[dt::kSVI2Enable], 0);
    // ULV as a voltage offset in mV.
    CHECK_EQ(be16(t.dpm, dt::kUlv + ul::kVddcOffset), 0);
    in.vddc.entries[0].smio_low = 0x100;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::DoesNotFit);
  }
  // No voltage control: no voltage tables at all.
  {
    CiDpmInputs in = bonaire();
    in.options.voltage_control = CiVoltageControl::None;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK_EQ(be32(t.dpm, dt::kVddcLevelCount), 0);
  }
  // A ULV voltage below the lowest level: the offset in VID steps; no ULV class: no ULV.
  {
    CiDpmInputs in = bonaire();
    in.powerplay.ulv_voltage_mv = 800;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK_EQ(t.dpm[dt::kUlv + ul::kVddcOffsetVid], 100 * 100 / 625);
    in.powerplay.ulv_state = false;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok && !t.ulv);
  }
  // No phase shedding control: phases 1 everywhere, ACPI and ULV phases 1.
  {
    CiDpmInputs in = bonaire();
    in.options.phase_shed_control = false;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK_EQ(be32(t.dpm, dt::kGraphicsLevel + gl::kMinVddcPhases), 1);
    CHECK_EQ(be32(t.dpm, dt::kACPILevel + al::kMinVddcPhases), 1);
    CHECK_EQ(t.dpm[dt::kUlv + ul::kVddcPhase], 1);
  }
  // Deep sleep off, stutter off, FPS limits, DDR3 memory.
  {
    CiDpmInputs in = bonaire();
    in.options.sclk_deep_sleep = false;
    in.options.stutter = false;
    in.options.fps_limits = true;
    in.memory.mc_seq_misc0 = 0;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK_EQ(t.dpm[dt::kGraphicsLevel + gl::kDeepSleepDivId], 0);
    CHECK_EQ(t.dpm[dt::kMemoryLevel + ml::kStutterEnable], 0);
    CHECK(be16(t.dpm, dt::kFpsHighT) == 45 && be16(t.dpm, dt::kFpsLowT) == 30);
    CHECK_EQ(be32(t.dpm, dt::kSystemFlags), 0x3);   // no GDDR5 flag
    CHECK_EQ(t.dpm[dt::kMemoryLevel + ml::kEdcReadEnable], 0);
    CHECK_EQ(be32(t.dpm, dt::kMemoryLevel + ml::kSize + ml::kMpllDqFuncCntl), 0x117);   // DDR3: DQ left alone
    CHECK_EQ(be32(t.dpm, dt::kMemoryLevel + ml::kSize + ml::kMclkPwrmgtCntl), 0x303);   // DDR3: MISC5 bit 1
  }
  // Stutter needs few displays and no UVD.
  {
    CiDpmInputs in = bonaire();
    in.memory.uvd_active = true;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK_EQ(t.dpm[dt::kMemoryLevel + ml::kStutterEnable], 0);
    in = bonaire();
    in.memory.active_crtcs = 3;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK_EQ(t.dpm[dt::kMemoryLevel + ml::kStutterEnable], 0);
  }
  // Hawaii 0x67B0 revision 0: memory level 1 copies level 0's MinVddc and phases; the arbiter patch; Hawaii thermal limits.
  {
    CiDpmInputs in = bonaire();
    in.chip = Chip::Hawaii;
    in.device_id = 0x67B0;
    in.memory.mc_seq_misc0 = 0x50000300;
    dependency(&in.powerplay.vddc_on_mclk, {{15000, 900}, {110000, 1100}});
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK_EQ(be32(t.dpm, dt::kMemoryLevel + ml::kSize + ml::kMinVddc), 900 * 4);
    CHECK_EQ(be32(t.dpm, dt::kMemoryLevel + ml::kSize + ml::kMinVddcPhases), 0);
    const uint32_t e = (2 * kCiMemoryLevels + 1) * ae::kSize;   // sclk 100000, mclk 110000
    CHECK_EQ(be32(t.arbiter, e + ae::kMcArbDramTiming2), 0x00000000u | ((((0x31 * 100000) / 125000 - 1) & 0xFF) << 16) | 10);
    CHECK_EQ(t.dpm[dt::kGpuTjMax], 95);
    CHECK_EQ(be16(t.dpm, dt::kTemperatureLimitHigh), 95000u * 256 / 1000);
    CHECK_EQ(t.dpm[dt::kDTEAmbientTempBase], tables::kCiPtHawaiiXt.dte_ambient_temp_base);
  }
  // EVV with the three-voltage CAC format.
  {
    CiDpmInputs in = bonaire();
    in.powerplay.platform_caps |= 0x800000;
    in.powerplay.cac_three_voltages = true;
    for (uint32_t i = 0; i < 3; ++i) in.powerplay.cac[i] = CiCacLeakage{0, 0, static_cast<uint16_t>(900 + i), static_cast<uint16_t>(1000 + i),
                                                                        static_cast<uint16_t>(1100 + i)};
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK_EQ(t.fuses[pf::kBapmVddCVidLoSidd + 1], ci_convert_to_vid(901));
    CHECK_EQ(t.fuses[pf::kBapmVddCVidHiSidd + 1], ci_convert_to_vid(1001));
    CHECK_EQ(t.fuses[pf::kBapmVddCVidHiSidd2 + 1], ci_convert_to_vid(1101));
  }
  // The fan sensitivity when the BIOS has one; no containment: no fuses.
  {
    CiDpmInputs in = bonaire();
    in.powerplay.fan_output_sensitivity = 0x1234;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK_EQ(be16(t.fuses, pf::kFuzzyFan_PwmSetDelta), 0x1234);
    in.powerplay.fan_output_sensitivity = 0x8001;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK_EQ(be16(t.fuses, pf::kFuzzyFan_PwmSetDelta), kCiFuzzyFanDefault);
    in.options.power_containment = false;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok && !t.fuses_valid);
  }
  // Boot levels from the PowerPlay boot state.
  {
    CiDpmInputs in = bonaire();
    in.boot.state_sclk_10khz = 50000;
    in.boot.state_mclk_10khz = 100000;
    CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
    CHECK(t.dpm[dt::kGraphicsBootLevel] == 1 && t.dpm[dt::kMemoryBootLevel] == 1);
  }
}

void test_build_failures() {
  static CiTables t;
  auto run = [](CiDpmInputs in, FakeBios& bios, FakeDividers& dividers) { return ci_build_tables(in, bios, dividers, &t); };
  FakeDividers dividers;
  // Not a GFX7 discrete chip.
  {
    FakeBios bios;
    CiDpmInputs in = bonaire();
    in.chip = Chip::Kaveri;
    CHECK(run(in, bios, dividers) == CiDpmStatus::NotCi);
    CHECK_EQ(bios.engine_calls, 0);
  }
  // Counts beyond the structures.
  {
    FakeBios bios;
    CiDpmInputs in = bonaire();
    in.powerplay.uvd_count = kCiMultimediaLevels + 1;
    CHECK(run(in, bios, dividers) == CiDpmStatus::BadTable);
    in = bonaire();
    in.vddc.count = kCiDependencyEntries + 1;
    CHECK(run(in, bios, dividers) == CiDpmStatus::BadTable);
    in = bonaire();
    in.vddci.count = 5;   // VDDCI has 4 slots
    CHECK(run(in, bios, dividers) == CiDpmStatus::TooManyLevels);
  }
  // Each engine divider call: the 3 graphics levels, then the ACPI level.
  for (int i = 0; i < 4; ++i) {
    FakeBios bios;
    bios.fail_engine_at = i;
    CHECK(run(bonaire(), bios, dividers) == CiDpmStatus::NoDivider);
  }
  // Each memory PLL call.
  for (int i = 0; i < 2; ++i) {
    FakeBios bios;
    bios.fail_memory_at = i;
    CHECK(run(bonaire(), bios, dividers) == CiDpmStatus::NoDivider);
  }
  // Each arbiter timing.
  for (int i = 0; i < 6; ++i) {
    FakeBios bios;
    bios.fail_arbiter_at = i;
    CHECK(run(bonaire(), bios, dividers) == CiDpmStatus::NoArbiterTiming);
  }
  // Each multimedia divider: VCE 2, ACP 2, SAMU 1, UVD 2 x 2.
  for (int i = 0; i < 9; ++i) {
    FakeBios bios;
    FakeDividers failing;
    failing.fail_at = i;
    CHECK(run(bonaire(), bios, failing) == CiDpmStatus::NoDivider);
  }
  {
    FakeBios bios;
    FakeDividers counting;
    CHECK(run(bonaire(), bios, counting) == CiDpmStatus::Ok);
    CHECK_EQ(counting.calls, 9);
  }
  // Values beyond their fields.
  {
    FakeBios bios;
    bios.post_divider_override = 0x100;
    CHECK(run(bonaire(), bios, dividers) == CiDpmStatus::DoesNotFit);
  }
  {
    FakeBios bios;
    bios.clkf_override = 0x1000;
    CHECK(run(bonaire(), bios, dividers) == CiDpmStatus::DoesNotFit);
  }
  {
    FakeBios bios;
    bios.burst_override = 0x20;
    CHECK(run(bonaire(), bios, dividers) == CiDpmStatus::DoesNotFit);
  }
  {
    FakeBios bios;
    CiDpmInputs in = bonaire();
    in.powerplay.uvd[0].vclk_10khz = 300000;   // divider 300
    CHECK(run(in, bios, dividers) == CiDpmStatus::DoesNotFit);
    in = bonaire();
    in.boot.vddc_mv = 0x4000;
    CHECK(run(in, bios, dividers) == CiDpmStatus::DoesNotFit);
    in = bonaire();
    in.powerplay.power_tune.tdp = 0x100;
    CHECK(run(in, bios, dividers) == CiDpmStatus::DoesNotFit);
  }
  // Spread entries that cannot be used.
  {
    FakeBios bios;
    bios.engine_rate = 0;
    CHECK(run(bonaire(), bios, dividers) == CiDpmStatus::BadSpread);
  }
  {
    FakeBios bios;
    bios.engine_rate = 100000;   // CLK_S = 0
    CHECK(run(bonaire(), bios, dividers) == CiDpmStatus::BadSpread);
  }
  {
    FakeBios bios;
    bios.memory_rate = 0;
    CHECK(run(bonaire(), bios, dividers) == CiDpmStatus::BadSpread);
  }
  {
    FakeBios bios;
    bios.memory_rate = 1;   // CLKS = 50000: past 12 bits
    CHECK(run(bonaire(), bios, dividers) == CiDpmStatus::DoesNotFit);
  }
  // A clock of 0.
  {
    FakeBios bios;
    CiDpmInputs in = bonaire();
    in.powerplay.vddc_on_sclk.entries[0].clock_10khz = 0;
    CHECK(run(in, bios, dividers) == CiDpmStatus::BadClock);
    in = bonaire();
    in.powerplay.vddc_on_mclk.entries[0].clock_10khz = 0;
    CHECK(run(in, bios, dividers) == CiDpmStatus::BadClock);
    in = bonaire();
    in.spll_reference_10khz = 0;
    in.options.sclk_spread = false;   // the engine spread would refuse a reference of 0 first
    CHECK(run(in, bios, dividers) == CiDpmStatus::BadClock);
  }
  // Empty VCE or ACP tables.
  {
    FakeBios bios;
    CiDpmInputs in = bonaire();
    in.powerplay.vce.count = 0;
    CHECK(run(in, bios, dividers) == CiDpmStatus::EmptyMultimedia);
    in = bonaire();
    in.powerplay.acp.count = 0;
    CHECK(run(in, bios, dividers) == CiDpmStatus::EmptyMultimedia);
  }
  // PmFuses inputs.
  {
    FakeBios bios;
    CiDpmInputs in = bonaire();
    in.powerplay.power_tune.present = false;
    CHECK(run(in, bios, dividers) == CiDpmStatus::BadFuses);
    in = bonaire();
    in.powerplay.cac_count = 2;   // does not pair with the 3 engine levels
    CHECK(run(in, bios, dividers) == CiDpmStatus::BadFuses);
    in = bonaire();
    for (uint32_t i = 0; i < 3; ++i) in.powerplay.cac[i] = CiCacLeakage{1600, 1600, 0, 0, 0};   // every VID 0
    CHECK(run(in, bios, dividers) == CiDpmStatus::BadFuses);
  }
  // No levels.
  {
    FakeBios bios;
    CiDpmInputs in = bonaire();
    in.powerplay.vddc_on_sclk.count = 0;
    CHECK(run(in, bios, dividers) == CiDpmStatus::NoLevels);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The SMC side

constexpr uint32_t kRcu = 0xC0000004, kPc = 0x80000370;
constexpr uint32_t kDpmTable = 0x21000, kSoftRegisters = 0x20800, kArbTable = 0x22000, kFuseTable = 0x22400;

struct Board {
  FakeAmdSiGpu gpu{Gen::Gfx7};
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access{gpu.bar, Generation::Gfx7, time};
  AmdSiSmc smc{access, Chip::Bonaire};
  AmdSiFirmwareImage image{allocator};
  Bytes file;

  static void put(Bytes& b, uint32_t at, uint32_t v) {
    b[at] = static_cast<uint8_t>(v >> 24);
    b[at + 1] = static_cast<uint8_t>(v >> 16);
    b[at + 2] = static_cast<uint8_t>(v >> 8);
    b[at + 3] = static_cast<uint8_t>(v);
  }
  // A Bonaire image whose SMU7 header names the tables (or `dpm` for the DPM table).
  bool load(uint32_t dpm = kDpmTable) {
    file.assign(0x1FDEC, 0);   // the legacy Bonaire SMC image size
    for (uint32_t i = 0; i < file.size(); ++i) file[i] = static_cast<uint8_t>(i * 3 + 1);
    put(file, 0x30, kSoftRegisters);
    put(file, 0x34, dpm);
    put(file, 0x48, kArbTable);
    put(file, 0x4C, kFuseTable);
    put(file, kFuseTable - 0x20000 + pf::kTdcWaterfallCtl, 0x77112233);
    if (image.parse(Chip::Bonaire, FirmwareKind::Smc, FirmwareSet::RadeonLegacy, ConstByteView(file.data(), file.size())) != FirmwareError::None) {
      return false;
    }
    gpu.smc_poke(kRcu, 1u << 7);
    if (smc.load(image) != SmcStatus::Ok) return false;
    gpu.smc_poke(kPc, 0x20100);   // running: the program counter in the firmware, the clock on
    gpu.smc_poke(0x80000004, 0);
    return true;
  }
};

uint32_t smc_be_word(FakeAmdSiGpu& gpu, uint32_t address) { return gpu.smc_peek(address); }

void test_upload() {
  static Board b;
  CHECK(b.load());
  const CiDpmInputs in = bonaire();
  FakeBios bios;
  FakeDividers dividers;
  static CiTables t;
  CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
  AmdSiCiDpm dpm(b.access, b.smc, Chip::Bonaire);
  CHECK(!dpm.uploaded());
  CHECK(dpm.enable_ulv(true) == CiDpmStatus::NotUploaded);
  CHECK(dpm.enable_cac(true) == CiDpmStatus::NotUploaded);
  CHECK(dpm.enable_power_containment(true) == CiDpmStatus::NotUploaded);
  CHECK(dpm.set_power_level(0) == CiDpmStatus::NotUploaded);
  CHECK(dpm.uvd_dpm(true, true) == CiDpmStatus::NotUploaded);
  CHECK(dpm.vce_dpm(true, true) == CiDpmStatus::NotUploaded);
  CHECK(b.gpu.messages.empty());
  CHECK(dpm.upload(in, t) == CiDpmStatus::Ok);
  CHECK(dpm.uploaded());
  CHECK(dpm.dpm_table_start() == kDpmTable && dpm.soft_registers_start() == kSoftRegisters && dpm.arbiter_table_start() == kArbTable &&
        dpm.fuse_table_start() == kFuseTable);
  CHECK(b.gpu.messages.empty());   // the upload sends nothing
  // ULV parameter.
  CHECK_EQ(b.gpu.smc_peek(0xC0200158), kCiUlvParameter);
  // The DPM table from SystemFlags on; the PID controllers before it keep what the image had.
  for (uint32_t off = 0; off < dt::kSystemFlags; off += 4) {
    const uint32_t f = kDpmTable - 0x20000 + off;
    CHECK_EQ(smc_be_word(b.gpu, kDpmTable + off), (uint32_t{b.file[f]} << 24) | (uint32_t{b.file[f + 1]} << 16) | (uint32_t{b.file[f + 2]} << 8) | b.file[f + 3]);
  }
  for (uint32_t off = dt::kSystemFlags; off < dt::kSize; off += 4) CHECK_EQ(smc_be_word(b.gpu, kDpmTable + off), be32(t.dpm, off));
  for (uint32_t off = 0; off < sizeof(t.arbiter); off += 4) CHECK_EQ(smc_be_word(b.gpu, kArbTable + off), be32(t.arbiter, off));
  // PmFuses: LPMLTemperatureMin, Max and Reserved as the firmware had them.
  for (uint32_t off = 0; off < sizeof(t.fuses); off += 4) {
    if (off == pf::kTdcWaterfallCtl) continue;
    CHECK_EQ(smc_be_word(b.gpu, kFuseTable + off), be32(t.fuses, off));
  }
  CHECK_EQ(smc_be_word(b.gpu, kFuseTable + pf::kTdcWaterfallCtl), (uint32_t{t.fuses[pf::kTdcWaterfallCtl]} << 24) | 0x112233);
  CHECK_EQ(dpm.memory_enable_mask(), 1);
  // Bad header entries: unaligned, zero, past the image.
  for (const uint32_t bad : {0x21002u, 0u, 0x3FC00u, 0x40000u}) {
    std::unique_ptr<Board> b2 = std::make_unique<Board>();
    CHECK(b2->load(bad));
    AmdSiCiDpm other(b2->access, b2->smc, Chip::Bonaire);
    CHECK(other.upload(in, t) == CiDpmStatus::NoFirmwareTable);
    CHECK(!other.uploaded());
  }
  // Nothing loaded: the header cannot be read.
  {
    static Board b3;
    AmdSiCiDpm other(b3.access, b3.smc, Chip::Bonaire);
    CHECK(other.upload(in, t) == CiDpmStatus::SmcFailed);
  }
  // Not a discrete GFX7 chip.
  {
    AmdSiCiDpm other(b.access, b.smc, Chip::Kaveri);
    CHECK(other.upload(in, t) == CiDpmStatus::NotCi);
  }
  // Without fuses or ULV: neither is written.
  {
    static Board b4;
    CHECK(b4.load());
    CiDpmInputs plain = bonaire();
    plain.options.power_containment = false;
    plain.powerplay.ulv_state = false;
    static CiTables t2;
    CHECK(ci_build_tables(plain, bios, dividers, &t2) == CiDpmStatus::Ok);
    AmdSiCiDpm other(b4.access, b4.smc, Chip::Bonaire);
    CHECK(other.upload(plain, t2) == CiDpmStatus::Ok);
    CHECK_EQ(b4.gpu.smc_peek(0xC0200158), 0);
    CHECK_EQ(b4.gpu.smc_peek(kFuseTable), (uint32_t{b4.file[0x2400]} << 24) | (uint32_t{b4.file[0x2401]} << 16) | (uint32_t{b4.file[0x2402]} << 8) | b4.file[0x2403]);
    CHECK(other.enable_ulv(true) == CiDpmStatus::Ok && !other.ulv_enabled());
    CHECK(other.enable_power_containment(true) == CiDpmStatus::Ok && other.containment_features() == 0);
    CHECK(other.set_power_level(10) == CiDpmStatus::Ok);
    CHECK(b4.gpu.messages.empty());
  }
}

void test_operations() {
  static Board b;
  CHECK(b.load());
  const CiDpmInputs in = bonaire();
  FakeBios bios;
  FakeDividers dividers;
  static CiTables t;
  CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
  FakeHooks hooks;
  AmdSiCiDpm dpm(b.access, b.smc, Chip::Bonaire, &hooks);
  CHECK(dpm.upload(in, t) == CiDpmStatus::Ok);
  auto& m = b.gpu.messages;
  auto& args = b.gpu.arguments;
  // ULV.
  CHECK(dpm.enable_ulv(true) == CiDpmStatus::Ok && dpm.ulv_enabled());
  CHECK_EQ(last(m), smc::msg::kEnableULV);
  CHECK(dpm.enable_ulv(false) == CiDpmStatus::Ok && !dpm.ulv_enabled());
  CHECK_EQ(last(m), smc::msg::kDisableULV);
  // CAC: disable only after an enable.
  m.clear();
  CHECK(dpm.enable_cac(false) == CiDpmStatus::Ok && m.empty());
  CHECK(dpm.enable_cac(true) == CiDpmStatus::Ok && last(m) == smc::msg::kEnableCac);
  CHECK(dpm.enable_cac(false) == CiDpmStatus::Ok && last(m) == smc::msg::kDisableCac);
  // Containment on Bonaire: DTE, TDC, package limit with the revision 1 limit of 200 W.
  m.clear();
  args.clear();
  CHECK(dpm.enable_power_containment(true) == CiDpmStatus::Ok);
  CHECK_EQ(m.size(), 4);
  CHECK(m[0] == smc::msg::kEnableDTE && m[1] == smc::msg::kTDCLimitEnable && m[2] == smc::msg::kPkgPwrLimitEnable && m[3] == smc::msg::kPkgPwrSetLimit);
  CHECK_EQ(args[3], 200 * 256);
  CHECK_EQ(dpm.containment_features(), kCiContainmentBapm | kCiContainmentTdc | kCiContainmentPkgPwr);
  m.clear();
  CHECK(dpm.enable_power_containment(false) == CiDpmStatus::Ok);
  CHECK(m.size() == 3 && m[0] == smc::msg::kTDCLimitDisable && m[1] == smc::msg::kDisableDTE && m[2] == smc::msg::kPkgPwrLimitDisable);
  CHECK_EQ(dpm.containment_features(), 0);
  // TDP adjustment: (100 - 20)% of the configurable 140 W; above 100 it is 0.
  args.clear();
  CHECK(dpm.set_power_level(20) == CiDpmStatus::Ok);
  CHECK(last(m) == smc::msg::kOverDriveSetTargetTdp && last(args) == 112);
  CHECK(dpm.set_power_level(150) == CiDpmStatus::Ok && last(args) == 0);
  // UVD on AC: every level at or below the AC limit (1150): both; memory level 0 masked off while it runs.
  m.clear();
  args.clear();
  CHECK(dpm.uvd_dpm(true, true) == CiDpmStatus::Ok);
  CHECK(m.size() == 3 && m[0] == smc::msg::kUVDDPM_SetEnabledMask && m[1] == smc::msg::kMCLKDPM_SetEnabledMask && m[2] == smc::msg::kUVDDPM_Enable);
  CHECK(args[0] == 0x3 && args[1] == 0);
  CHECK_EQ(dpm.uvd_mask(), 3);
  CHECK_EQ(dpm.memory_enable_mask(), 0);
  CHECK_EQ(b.gpu.smc_peek(0x3F768) >> 24, 0);   // UVD boot level 0 with UVD DPM
  m.clear();
  args.clear();
  CHECK(dpm.uvd_dpm(false, true) == CiDpmStatus::Ok);
  CHECK(m.size() == 2 && m[0] == smc::msg::kMCLKDPM_SetEnabledMask && args[0] == 1 && m[1] == smc::msg::kUVDDPM_Disable);
  CHECK_EQ(dpm.memory_enable_mask(), 1);
  // UVD on DC: only levels at or below the DC limit (1000): level 0.
  CHECK(dpm.uvd_dpm(true, false) == CiDpmStatus::Ok && dpm.uvd_mask() == 1);
  CHECK(dpm.uvd_dpm(false, false) == CiDpmStatus::Ok);
  // VCE: gating lifted, the first level at 30000 or more as boot level, every level within the limit.
  m.clear();
  args.clear();
  b.gpu.smc_poke(0x3F768, 0xAABBCCDD);
  CHECK(dpm.vce_dpm(true, true) == CiDpmStatus::Ok);
  CHECK(hooks.gating.size() == 1 && !hooks.gating[0]);
  CHECK_EQ(dpm.vce_boot_level(), 1);
  CHECK_EQ(b.gpu.smc_peek(0x3F768), 0xAA01CCDDu);   // bits 23:16
  CHECK(m.size() == 2 && m[0] == smc::msg::kVCEDPM_SetEnabledMask && args[0] == 3 && m[1] == smc::msg::kVCEDPM_Enable);
  CHECK(dpm.vce_dpm(false, true) == CiDpmStatus::Ok && last(m) == smc::msg::kVCEDPM_Disable);
  CHECK(hooks.gating.size() == 2 && hooks.gating[1]);
  // The SMC refusing: SmcFailed, and the state not changed.
  b.gpu.smc_reply = 0xFF;
  CHECK(dpm.enable_ulv(true) == CiDpmStatus::SmcFailed && !dpm.ulv_enabled());
  CHECK(dpm.enable_cac(true) == CiDpmStatus::SmcFailed);
  CHECK(dpm.enable_power_containment(true) == CiDpmStatus::SmcFailed && dpm.containment_features() == 0);
  CHECK(dpm.set_power_level(0) == CiDpmStatus::SmcFailed);
  CHECK(dpm.uvd_dpm(true, true) == CiDpmStatus::SmcFailed);
  CHECK(dpm.vce_dpm(true, true) == CiDpmStatus::SmcFailed);
  b.gpu.smc_reply = 1;
  // Containment partly on, then the disable fails on the first message: the others still go out, the first failure is returned.
  CHECK(dpm.enable_power_containment(true) == CiDpmStatus::Ok);
  m.clear();
  b.gpu.smc_reply = 0xFF;
  CHECK(dpm.enable_power_containment(false) == CiDpmStatus::SmcFailed);
  CHECK_EQ(m.size(), 3);
  CHECK_EQ(dpm.containment_features(), 0);
  b.gpu.smc_reply = 1;
  // Hawaii: no BAPM; revision 0 PowerTune: 255 W.
  {
    static Board h;
    CHECK(h.load());
    CiDpmInputs hi = bonaire();
    hi.chip = Chip::Hawaii;
    hi.device_id = 0x67B0;
    hi.options = ci_default_options(Chip::Hawaii, 0x67B0, false);
    hi.powerplay.power_tune.revision = 0;
    static CiTables th;
    CHECK(ci_build_tables(hi, bios, dividers, &th) == CiDpmStatus::Ok);
    AmdSiCiDpm hd(h.access, h.smc, Chip::Hawaii);
    CHECK(hd.upload(hi, th) == CiDpmStatus::Ok);
    CHECK(hd.enable_power_containment(true) == CiDpmStatus::Ok);
    CHECK(h.gpu.messages.size() == 3 && h.gpu.messages[0] == smc::msg::kTDCLimitEnable && h.gpu.arguments[2] == 255 * 256);
    CHECK_EQ(hd.containment_features(), kCiContainmentTdc | kCiContainmentPkgPwr);
    // No UVD DPM: the top level only, boot level the last level.
    hi.options.uvd_dpm = false;
    CHECK(hd.upload(hi, th) == CiDpmStatus::Ok);
    CHECK(hd.uvd_dpm(true, true) == CiDpmStatus::Ok);
    CHECK_EQ(hd.uvd_mask(), 2);
    CHECK_EQ(h.gpu.smc_peek(0x3F768) >> 24, 1);
  }
}

// Several threads drive the SMC operations at once: each call is one complete exchange under the DPM lock.
void test_threads() {
  static Board b;
  CHECK(b.load());
  const CiDpmInputs in = bonaire();
  FakeBios bios;
  FakeDividers dividers;
  static CiTables t;
  CHECK(ci_build_tables(in, bios, dividers, &t) == CiDpmStatus::Ok);
  AmdSiCiDpm dpm(b.access, b.smc, Chip::Bonaire);
  CHECK(dpm.upload(in, t) == CiDpmStatus::Ok);
  b.gpu.messages.clear();
  constexpr uint32_t kThreads = 4, kRounds = 50;
  std::vector<std::thread> threads;
  std::vector<uint32_t> ok(kThreads, 0);
  for (uint32_t i = 0; i < kThreads; ++i) {
    threads.emplace_back([&dpm, &ok, i] {
      for (uint32_t r = 0; r < kRounds; ++r) {
        bool good = false;
        switch (i) {
          case 0: good = dpm.uvd_dpm(r % 2 == 0, true) == CiDpmStatus::Ok; break;
          case 1: good = dpm.set_power_level(r % 100) == CiDpmStatus::Ok; break;
          case 2: good = dpm.enable_ulv(r % 2 == 0) == CiDpmStatus::Ok; break;
          default: good = dpm.vce_dpm(r % 2 == 0, true) == CiDpmStatus::Ok; break;
        }
        ok[i] += good;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  for (uint32_t i = 0; i < kThreads; ++i) CHECK_EQ(ok[i], kRounds);
  // UVD on: 3 messages, off: 2; TDP: 1; ULV: 1; VCE on: 2, off: 1.
  CHECK_EQ(b.gpu.messages.size(), kRounds / 2 * (3 + 2) + kRounds + kRounds + kRounds / 2 * (2 + 1));
  CHECK_EQ(dpm.memory_enable_mask(), 1);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_helpers();
  test_powerplay();
  test_default_tables();
  test_build();
  test_build_variants();
  test_build_failures();
  test_upload();
  test_operations();
  test_threads();
  if (g_failed != 0) {
    printf("AmdSiCiDpmTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("AmdSiCiDpmTest: all passed\n");
  return 0;
}
