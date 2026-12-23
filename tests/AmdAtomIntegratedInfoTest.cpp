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

// Host test of AmdAtomIntegratedInfo: the legacy IntegratedSystemInfo of every revision with a layout (crev 1, 2, 5, 6, 7, 8, 9, 10), each
// field group read from the offset of its revision (the table is filled with a byte pattern of the offset, so a field read from the wrong
// place shows), revision-specific fields absent on the others, short tables, bad revisions, and every bit flip and truncation.
#include <stdio.h>
#include <memory>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomIntegratedInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Byte i of the table holds (i * 7 + 3) & 0xFF, except where a test writes a value. Fields then read back as a function of their offset.
struct Pattern {
  std::vector<uint8_t> t;
  explicit Pattern(uint32_t size) : t(size) {
    for (uint32_t i = 0; i < size; ++i) t[i] = static_cast<uint8_t>(i * 7 + 3);
  }
  uint8_t u8(uint32_t at) const { return t.at(at); }
  uint16_t u16(uint32_t at) const { return static_cast<uint16_t>(u8(at) | (u8(at + 1) << 8)); }
  uint32_t u32(uint32_t at) const { return u16(at) | (uint32_t{u16(at + 2)} << 16); }
  void put8(uint32_t at, uint8_t v) { t.at(at) = v; }
  std::vector<uint8_t> body() const { return std::vector<uint8_t>(t.begin() + 4, t.end()); }
};

struct Rig {
  ImageBuilder builder;
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  bool open() {
    bytes = builder.build();
    return image.open(ConstByteView(bytes.data(), bytes.size())) == AtomError::None;
  }
};

std::unique_ptr<AtomLegacyIntegratedInfo> read(const Pattern& p, uint8_t crev, AtomError* error, uint8_t frev = 1) {
  Rig rig;
  rig.builder.data(data::kIntegratedSystemInfo, p.body(), frev, crev);
  auto info = std::make_unique<AtomLegacyIntegratedInfo>();
  if (!rig.open()) {
    *error = AtomError::NotOpen;
    return info;
  }
  *error = read_legacy_integrated_info(rig.image, info.get());
  return info;
}

void test_v1() {
  Pattern p(56);
  AtomError e;
  auto d = read(p, 1, &e);
  CHECK(e == AtomError::None && d->crev == 1 && d->boot_engine_clock_10khz == p.u32(0x04));
  CHECK(d->v1.boot_memory_clock_10khz == p.u32(0x08) && d->v1.max_system_memory_clock == p.u32(0x0C) && d->v1.min_system_memory_clock == p.u32(0x10));
  CHECK(d->v1.cycles_in_period == (p.u8(0x33) | (p.u8(0x14) << 8)) && d->v1.lcd_timing_sel == p.u8(0x15));
  CHECK(d->v1.inter_nb_voltage_low == p.u16(0x18) && d->v1.inter_nb_voltage_high == p.u16(0x1A) && d->v1.fsb_clock == p.u16(0x24));
  CHECK(d->v1.capability_flag == p.u16(0x26) && d->v1.pcie_nb_cfg_reg7 == p.u16(0x28) && d->v1.k8_memory_clock_mhz == p.u16(0x2A));
  CHECK(d->v1.k8_sync_start_delay == p.u16(0x2C) && d->v1.k8_data_return_time == p.u16(0x2E));
  CHECK(d->v1.max_nb_voltage == (p.u8(0x30) | (p.u8(0x36) << 8)) && d->v1.min_nb_voltage == (p.u8(0x31) | (p.u8(0x37) << 8)));
  CHECK(d->max_nb_voltage == d->v1.max_nb_voltage && d->min_nb_voltage == d->v1.min_nb_voltage && d->memory_type == p.u8(0x32));
  CHECK(d->v1.starting_pwm_high_time == p.u8(0x34) && d->v1.ht_link_width == p.u8(0x35));
  CHECK(d->boot_uma_clock_10khz == 0 && d->system_config == 0 && d->uma_channel_number == 0 && d->v2.ht_link_freq_10khz == 0);
}

void test_v2() {
  Pattern p(512);
  AtomError e;
  auto d = read(p, 2, &e);
  CHECK(e == AtomError::None && d->crev == 2 && d->boot_engine_clock_10khz == p.u32(0x04) && d->boot_uma_clock_10khz == p.u32(0x10));
  CHECK(d->v2.boot_sideport_clock_10khz == p.u32(0x14) && d->v2.min_sideport_clock_10khz == p.u32(0x18) && d->system_config == p.u32(0x34));
  CHECK(d->v2.boot_req_display_vector == p.u32(0x38) && d->v2.other_display_misc == p.u32(0x3C) && d->v2.ddi_slot_config[0] == p.u32(0x40) &&
        d->v2.ddi_slot_config[1] == p.u32(0x44));
  CHECK(d->memory_type == p.u8(0x48) && d->uma_channel_number == p.u8(0x49) && d->v2.docking_pin_bit == p.u8(0x4A) &&
        d->v2.docking_pin_polarity == p.u8(0x4B) && d->v2.docking_pin_cfg_info == p.u32(0x4C) && d->cpu_cap_info == p.u32(0x50));
  CHECK(d->v2.cycles_in_period == p.u16(0x54) && d->max_nb_voltage == p.u16(0x56) && d->min_nb_voltage == p.u16(0x58) &&
        d->boot_nb_voltage == p.u16(0x5A));
  CHECK(d->v2.ht_link_freq_10khz == p.u32(0x5C) && d->v2.min_ht_link_width == p.u16(0x60) && d->v2.max_ht_link_width == p.u16(0x62));
  CHECK(d->v2.uma_sync_start_delay == p.u16(0x64) && d->v2.uma_data_return_time == p.u16(0x66) && d->v2.link_status_zero_time == p.u16(0x68) &&
        d->v2.dac_efuse == p.u16(0x6A));
  CHECK(d->v2.high_voltage_ht_link_freq == p.u32(0x6C) && d->v2.low_voltage_ht_link_freq == p.u32(0x70));
  CHECK(d->v2.max_upstream_ht_link_width == p.u16(0x74) && d->v2.max_downstream_ht_link_width == p.u16(0x76) &&
        d->v2.min_upstream_ht_link_width == p.u16(0x78) && d->v2.min_downstream_ht_link_width == p.u16(0x7A));
  CHECK(d->v2.firmware_version == p.u16(0x7C) && d->v2.full_t0_time == p.u16(0x7E));
  CHECK(nb_pwm_inverted(0x8001) && !nb_pwm_inverted(0x7FFF) && nb_voltage_by_pwm(0x4) && !nb_voltage_by_pwm(0x3));
  CHECK(d->v1.fsb_clock == 0 && d->fusion.gpu_cap_info == 0);
}

void test_v5() {
  Pattern p(524);
  AtomError e;
  auto d = read(p, 5, &e);
  CHECK(e == AtomError::None && d->dentist_vco_freq == p.u32(0x08) && d->v5.lclock_freq == p.u32(0x0C) && d->boot_uma_clock_10khz == p.u32(0x10));
  CHECK(d->v5.boot_req_display_vector == p.u32(0x34) && d->v5.other_display_misc == p.u32(0x38) && d->system_config == p.u32(0x4C) &&
        d->cpu_cap_info == p.u32(0x50));
  CHECK(d->max_nb_voltage == p.u16(0x54) && d->min_nb_voltage == p.u16(0x56) && d->boot_nb_voltage == p.u16(0x58) &&
        d->v5.htc_tmp_limit == p.u8(0x5A) && d->v5.tj_offset == p.u8(0x5B));
  CHECK(d->v5.ddi_slot_config[0] == p.u32(0x6C) && d->v5.ddi_slot_config[3] == p.u32(0x78) && d->memory_type == p.u8(0x8C) &&
        d->uma_channel_number == p.u8(0x8D));
  CHECK(d->v5.csr_m3_arb_default[0] == p.u32(0xA0) && d->v5.csr_m3_arb_uvd[9] == p.u32(0xC8 + 36) && d->v5.csr_m3_arb_fs3d[5] == p.u32(0xF0 + 20));
}

// The ext display info at 0x174: a SN65DP159 path on connector 0x3113 (the pattern elsewhere).
void ext_display(Pattern& p) {
  const uint32_t path0 = 0x174 + 0x14;
  p.put8(path0 + 4, 0x13);
  p.put8(path0 + 5, 0x31);
  p.put8(path0 + 0xC, 0x08);
  p.put8(path0 + 0xD, 0x00);
}

void check_fusion_common(const AtomLegacyIntegratedInfo& d, const Pattern& p) {
  const AtomFusionInfo& f = d.fusion;
  CHECK(d.dentist_vco_freq == p.u32(0x08) && d.boot_uma_clock_10khz == p.u32(0x0C) && d.system_config == p.u32(0x48) && d.cpu_cap_info == p.u32(0x4C));
  CHECK(d.memory_type == p.u8(0x5A) && d.uma_channel_number == p.u8(0x5B));
  CHECK(f.boot_req_display_vector == p.u32(0x30) && f.other_display_misc == p.u32(0x34) && f.gpu_cap_info == p.u32(0x38));
  CHECK(f.requested_pwm_freq_hz == p.u16(0x40) && f.htc_tmp_limit == p.u8(0x42) && f.htc_hyst_limit == p.u8(0x43));
  CHECK(f.ext_disp_conn_info_offset == p.u16(0x56) && f.panel_refresh_rate_range == p.u16(0x58));
  CHECK(f.gmc_restore_reset_time == p.u32(0xFC) && f.idle_nclk == p.u32(0x104) && f.ddr_dll_power_up_time == p.u32(0x108) &&
        f.ddr_pll_power_up_time == p.u32(0x10C));
  CHECK(f.pcie_clk_ss_percentage == p.u16(0x110) && f.pcie_clk_ss_type == p.u16(0x112) && f.lvds_ss_percentage == p.u16(0x114) &&
        f.lvds_ss_rate_10hz == p.u16(0x116) && f.hdmi_ss_percentage == p.u16(0x118) && f.hdmi_ss_rate_10hz == p.u16(0x11A) &&
        f.dvi_ss_percentage == p.u16(0x11C) && f.dvi_ss_rate_10hz == p.u16(0x11E));
  CHECK(f.max_lvds_pclk_single_link == p.u16(0x134) && f.lvds_misc == p.u8(0x136));
  CHECK(f.has_ext_display && f.ext_display.chip_caps(0x3113) == 0x8 && f.ext_display.find(0x3113) == &f.ext_display.paths[0] &&
        f.ext_display.checksum == p.u8(0x174 + 0x84) && f.ext_display.has_fix_dp_voltage_swing &&
        f.ext_display.fix_dp_voltage_swing == p.u8(0x174 + 0x88));
}

void test_v6() {
  Pattern p(512);
  ext_display(p);
  AtomError e;
  auto d = read(p, 6, &e);
  CHECK(e == AtomError::None && d->crev == 6);
  check_fusion_common(*d, p);
  const AtomFusionInfo& f = d->fusion;
  CHECK(f.dispclk_voltage[0].voltage == p.u32(0x10) && f.dispclk_voltage[0].max_clock_10khz == p.u32(0x14) &&
        f.dispclk_voltage[3].max_clock_10khz == p.u32(0x2C));
  CHECK(f.sb_mmio_base == p.u32(0x3C) && f.min_engine_clock_10khz == p.u32(0x44) && f.disp_clk2_freq == 0);
  CHECK(f.nb_pstate_voltage_count == 2 && f.nb_pstate_voltage[0] == p.u16(0x50) && f.nb_pstate_voltage[1] == p.u16(0x52) &&
        f.nb_pstate_voltage[2] == 0 && d->boot_nb_voltage == p.u16(0x54) && f.nb_pstate_count == 0);
  CHECK(f.csr_m3_arb_default[0] == p.u32(0x5C) && f.csr_m3_arb_uvd[0] == p.u32(0x84) && f.csr_m3_arb_fs3d[9] == p.u32(0xAC + 36));
  CHECK(!f.has_tdp_config && f.vbios_message[0] == 0);
  CHECK(f.available_sclk_count == 5 && f.available_sclk[0].sclk_10khz == p.u32(0xD4) && f.available_sclk[0].voltage_index == p.u16(0xD8) &&
        f.available_sclk[4].voltage_id == p.u16(0xD4 + 32 + 6));
  CHECK(f.minimum_nclk == p.u32(0x100));
  CHECK(f.sclk_dpm_boost_margin == p.u32(0x120) && f.sclk_dpm_throttle_margin == p.u32(0x124) && f.sclk_dpm_tdp_limit_pg == p.u16(0x128) &&
        f.sclk_dpm_tdp_limit_boost == p.u16(0x12A) && f.boost_engine_clock_10khz == p.u32(0x12C) && f.boost_vid_2bit == p.u8(0x130) &&
        f.enable_boost == p.u8(0x131) && f.gnb_tdp_limit == p.u16(0x132));
  CHECK(!f.has_lvds_sequence && f.min_allowed_bl_level == 0 && f.psp_version == 0);
}

void test_v7() {
  Pattern p(512);
  ext_display(p);
  const char msg[] = "TRINITY VBIOS";
  for (uint32_t i = 0; i < sizeof(msg); ++i) p.put8(0x5C + i, static_cast<uint8_t>(msg[i]));
  AtomError e;
  auto d = read(p, 7, &e);
  CHECK(e == AtomError::None && d->crev == 7);
  check_fusion_common(*d, p);
  const AtomFusionInfo& f = d->fusion;
  CHECK(f.sb_mmio_base == p.u32(0x3C) && f.min_engine_clock_10khz == p.u32(0x44) && f.minimum_nclk == p.u32(0x100));
  const uint32_t tdp = p.u32(0x84);
  CHECK(f.has_tdp_config && f.ctdp_enable == (tdp & 3) && f.ctdp_value == ((tdp >> 2) & 0x3FFF) && f.tdp_value == ((tdp >> 16) & 0x3FFF));
  CHECK(StringView(f.vbios_message) == StringView("TRINITY VBIOS"));
  CHECK(f.has_lvds_sequence && f.travis_lvds_vol_adjust == p.u8(0x137) && f.lvds_pwr_on_digon_to_de == p.u8(0x138) &&
        f.lvds_pwr_off_blon_to_vary_bl == p.u8(0x13E) && f.min_allowed_bl_level == p.u8(0x13F) && f.lcd_bit_depth_control == p.u32(0x140));
  CHECK(f.nb_pstate_count == 4 && f.nb_pstate_memclk_count == 4 && f.nb_pstate_memclk_10khz[3] == p.u32(0x150) &&
        f.nb_pstate_nclk_10khz[0] == p.u32(0x158) && f.nb_pstate_nclk_10khz[3] == p.u32(0x164));
  CHECK(f.nb_pstate_voltage_count == 4 && f.nb_pstate_voltage[0] == p.u16(0x50) && f.nb_pstate_voltage[1] == p.u16(0x52) &&
        f.nb_pstate_voltage[2] == p.u16(0x154) && f.nb_pstate_voltage[3] == p.u16(0x156) && d->boot_nb_voltage == p.u16(0x54));
  CHECK(f.nb_dpm_enable == p.u8(0x168) && f.dpm_vclk_fid[0] == p.u8(0x16C) && f.dpm_dclk_fid[0] == p.u8(0x16D) && f.dpm_vclk_fid[3] == p.u8(0x172) &&
        f.dpm_dclk_fid[3] == p.u8(0x173));
  CHECK(f.boost_engine_clock_10khz == p.u32(0x12C) && f.psp_version == 0 && f.edp_v1_4_vs_mode == 0 && !f.has_ext_hdmi_redriver);
  CHECK(nb_dpm_present(8) && dfs_bypass_allowed(0x10) && !nb_dpm_present(7) && !dfs_bypass_allowed(0x2F));
}

void test_v8_v9_v10() {
  for (uint8_t crev : {8, 9, 10}) {
    Pattern p(crev == 10 ? 768 : 512);
    ext_display(p);
    AtomError e;
    auto d = read(p, crev, &e);
    CHECK(e == AtomError::None && d->crev == crev);
    check_fusion_common(*d, p);
    const AtomFusionInfo& f = d->fusion;
    CHECK(f.sb_mmio_base == 0 && f.min_engine_clock_10khz == 0 && f.minimum_nclk == 0 && f.boost_engine_clock_10khz == 0 && f.gnb_tdp_limit == 0);
    CHECK(f.disp_clk2_freq == (crev == 10 ? 0u : p.u32(0x3C)));
    CHECK(f.psp_version == p.u32(0x154) && d->boot_nb_voltage == p.u16(0x170) && f.nb_pstate_voltage[0] == p.u16(0x168) &&
          f.nb_pstate_voltage[3] == p.u16(0x16E) && f.nb_dpm_enable == 0 && f.dpm_vclk_fid[0] == 0);
    CHECK(f.nb_pstate_memclk_count == (crev == 10 ? 2u : 4u) && f.nb_pstate_memclk_10khz[1] == p.u32(0x148) &&
          f.nb_pstate_memclk_10khz[3] == (crev == 10 ? 0u : p.u32(0x150)));
    CHECK(f.dispclk_voltage5.voltage == (crev == 8 ? p.u32(0x128) : 0u) && f.dispclk_voltage5.max_clock_10khz == (crev == 8 ? p.u32(0x12C) : 0u));
    CHECK(f.dispclk_voltage[1].voltage == (crev == 10 ? 0u : p.u32(0x18)));
    CHECK(f.dispclk_mapping_count == (crev >= 9 ? 8u : 0u));
    if (crev >= 9) CHECK(f.dispclk_mapping[0].voltage == p.u16(0xA4) && f.dispclk_mapping[0].max_clock_10khz == p.u32(0xA6) &&
                         f.dispclk_mapping[7].max_clock_10khz == p.u32(0xA4 + 42 + 2));
    CHECK(f.available_sclk_count == (crev == 10 ? 0u : 5u));
    CHECK(f.edp_v1_4_vs_mode == (crev >= 9 ? p.u8(0x172) : 0));
    CHECK(f.has_ext_hdmi_redriver == (crev == 9));
    if (crev == 9) CHECK(f.ext_hdmi_redriver_slave_8bit == p.u8(0x88) && f.ext_hdmi_redriver_reg_count == p.u8(0x89) &&
                         f.ext_hdmi_redriver_regs[0].index == p.u8(0x8A) && f.ext_hdmi_redriver_regs[8].value == p.u8(0x8A + 17));
  }
}

void test_short_and_errors() {
  // A Fusion table cut after the spread fields: no LVDS sequence, NB clocks or ext display, the earlier fields still read.
  {
    Pattern p(512);
    p.t.resize(0x120);
    AtomError e;
    auto d = read(p, 7, &e);
    CHECK(e == AtomError::None && d->fusion.dvi_ss_rate_10hz == p.u16(0x11E) && !d->fusion.has_lvds_sequence && d->fusion.nb_pstate_nclk_10khz[0] == 0 &&
          !d->fusion.has_ext_display && d->fusion.available_sclk_count == 5);
    p.t.resize(0xD8);
    d = read(p, 7, &e);
    CHECK(e == AtomError::None && d->fusion.available_sclk_count == 0 && d->fusion.has_tdp_config);
    p.t.resize(0x80);
    d = read(p, 9, &e);
    CHECK(e == AtomError::None && !d->fusion.has_tdp_config && d->fusion.vbios_message[0] == 0 && !d->fusion.has_ext_hdmi_redriver);
  }
  // Only the header and the boot engine clock.
  {
    Pattern p(8);
    AtomError e;
    auto d = read(p, 2, &e);
    CHECK(e == AtomError::None && d->boot_engine_clock_10khz == p.u32(4) && d->system_config == 0);
    Pattern q(7);
    d = read(q, 2, &e);
    CHECK(e == AtomError::TableMalformed && d->crev == 0);
  }
  for (uint8_t crev : {0, 3, 4, 11, 12}) {
    AtomError e;
    read(Pattern(512), crev, &e);
    CHECK(e == AtomError::BadRevision);
  }
  {
    AtomError e;
    read(Pattern(512), 1, &e, 2);   // atomfirmware integratedsysteminfo: AmdAtomDceInfo's reader
    CHECK(e == AtomError::BadRevision);
  }
  Rig none;
  CHECK(none.open());
  auto d = std::make_unique<AtomLegacyIntegratedInfo>();
  CHECK(read_legacy_integrated_info(none.image, d.get()) == AtomError::TableMissing);
  AmdAtomImage closed;
  CHECK(read_legacy_integrated_info(closed, d.get()) == AtomError::NotOpen);
}

void test_fuzz() {
  for (uint8_t crev : {1, 2, 7, 9}) {
    Pattern p(crev == 1 ? 56 : 512);
    Rig base;
    const uint32_t at = base.builder.data(data::kIntegratedSystemInfo, p.body(), 1, crev);
    CHECK(base.open());
    const std::vector<uint8_t> good = base.bytes;
    auto d = std::make_unique<AtomLegacyIntegratedInfo>();
    uint32_t ok = 0;
    const uint32_t limit = crev == 1 ? 56 : 0x40;   // the header and the start (the rest is plain data)
    for (uint32_t byte = 0; byte < limit; ++byte) {
      for (uint32_t b = 0; b < 8; ++b) {
        std::vector<uint8_t> image = good;
        image[at + byte] ^= static_cast<uint8_t>(1u << b);
        AmdAtomImage img;
        if (img.open(ConstByteView(image.data(), image.size())) != AtomError::None) continue;
        const AtomError e = read_legacy_integrated_info(img, d.get());
        CHECK(e == AtomError::None || e == AtomError::TableMalformed || e == AtomError::BadRevision || e == AtomError::TableMissing);
        ok += e == AtomError::None;
      }
    }
    CHECK(ok > 0);
    for (size_t len = 0x49; len < good.size(); len += 7) {
      AmdAtomImage img;
      if (img.open(ConstByteView(good.data(), len)) != AtomError::None) continue;
      const AtomError e = read_legacy_integrated_info(img, d.get());
      CHECK(e == AtomError::None || e == AtomError::TableMalformed || e == AtomError::TableMissing);
    }
  }
}

}  // namespace

int main() {
  test_v1();
  test_v2();
  test_v5();
  test_v6();
  test_v7();
  test_v8_v9_v10();
  test_short_and_errors();
  test_fuzz();
  if (g_failed) {
    printf("AmdAtomIntegratedInfoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomIntegratedInfoTest: all passed\n");
  return 0;
}
