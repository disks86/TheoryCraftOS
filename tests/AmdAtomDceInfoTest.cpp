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

// Host test of AmdAtomDceInfo (docs/Hardware/AMD/AtomBios.md 12.16 and the atomfirmware spread of 15.3): dce_info 4.1-4.5 with the golden
// table, the reference clocks by firmware_info revision, smu_info's spread fields, the per-signal spread by dce_info revision, integrated_info
// 1.11/1.12/2.1/2.2/2.3 (ext display paths, eDP, retimer sets), the HDMI retimer/redriver programming as an exact I2C sequence, the adapter
// over ProcessI2cChannelTransaction, and every single-bit flip and truncation of the tables.
#include <stdio.h>
#include <map>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDceInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct TableBytes {
  std::vector<uint8_t> t;
  explicit TableBytes(uint32_t size) : t(size, 0) {}
  void u8(uint32_t at, uint8_t v) { t.at(at) = v; }
  void u16(uint32_t at, uint16_t v) { u8(at, lo(v)); u8(at + 1, hi(v)); }
  void u32(uint32_t at, uint32_t v) { u16(at, static_cast<uint16_t>(v)); u16(at + 2, static_cast<uint16_t>(v >> 16)); }
  std::vector<uint8_t> body() const { return std::vector<uint8_t>(t.begin() + 4, t.end()); }
};

struct Rig {
  ImageBuilder builder;
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  FakeAtomHost host;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{1u << 20};
  std::unique_ptr<AmdAtomInterpreter> interp;
  bool open() {
    bytes = builder.build();
    return image.open(ConstByteView(bytes.data(), bytes.size())) == AtomError::None;
  }
  bool open_interpreter() {
    if (!open()) return false;
    interp = std::make_unique<AmdAtomInterpreter>(image, host, time, arena);
    AmdAtomInterpreter::Config config;
    config.scratch_bytes = 20 * 1024;
    return interp->initialize(config) == AtomError::None;
  }
};

// dce_info with every common field set; 4.4/4.5 fields when the size has room.
TableBytes dce(uint32_t size) {
  TableBytes d(size);
  d.u32(0x04, 0x6A);                 // caps: force connected, interlace, LTTPR, transparent
  d.u32(0x08, 60000);
  d.u16(0x0C, 0);                    // crystal 0: the 27 MHz default
  d.u16(0x0E, 10000);
  d.u16(0x10, 250); d.u16(0x12, 3000);
  d.u16(0x14, 300); d.u16(0x16, 3100);
  d.u16(0x18, 350); d.u16(0x1A, 3200);
  d.u8(0x1C, 1); d.u8(0x1D, 0); d.u8(0x1E, 1);
  d.u8(0x20, 7); d.u8(0x21, 60); d.u8(0x22, 3); d.u8(0x23, 75);
  d.u16(0x24, 2700);
  d.u16(0x26, 0x1234);
  d.u8(0x28, 2); d.u8(0x29, 3); d.u8(0x2A, 6); d.u8(0x2B, 4); d.u8(0x2C, 2); d.u8(0x2D, 5); d.u8(0x2E, 6); d.u8(0x2F, 9);
  if (size >= 0x48) {
    d.u32(0x30, 360000); d.u32(0x34, 10000);
    d.u32(0x38, 111); d.u32(0x3C, 222); d.u32(0x40, 333);
  }
  return d;
}

void set_golden(TableBytes& t, uint32_t at, uint32_t seed) {
  for (uint32_t i = 0; i < 9; ++i) t.u32(at + i * 4, seed + i);
}

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_dce_41() {
  Rig rig;
  rig.builder.data(data::kdce_info, dce(56).body(), 4, 1);
  CHECK(rig.open());
  AtomDceInfo d;
  CHECK(read_dce_info(rig.image, &d) == AtomError::None);
  CHECK(d.crev == 1 && d.display_caps == 0x6A && d.bootup_dispclk_10khz == 60000);
  CHECK(d.dce_refclk_10khz == 0 && d.crystal_10khz() == kDefaultDceRefclk10khz && d.i2c_engine_refclk_10khz == 10000 && d.dpphy_refclk_10khz == 2700);
  CHECK(d.force_display_connected() && !d.dp_hbr2_disabled_on_dfp() && d.interlace_allowed() && d.lttpr_supported() && d.lttpr_transparent_by_vbios());
  CHECK(d.dvi.percentage == 250 && d.dvi.rate_10hz == 3000 && d.dvi.mode == 1);
  CHECK(d.hdmi.percentage == 300 && d.hdmi.rate_10hz == 3100 && d.hdmi.mode == 0);
  CHECK(d.dp.percentage == 350 && d.dp.rate_10hz == 3200 && d.dp.mode == 1);
  // 4.1 has hardcode_mode_num and reserved bytes after it, reserved2 instead of hw_chip_id.
  CHECK(d.dfp_hardcode_mode_num == 7 && d.dfp_hardcode_refreshrate == 0 && d.vga_hardcode_mode_num == 0 && d.hw_chip_id == 0);
  CHECK(d.dcnip_min_ver == 2 && d.dcnip_max_ver == 3 && d.max_disp_pipe_num == 6 && d.max_vbios_active_disp_pipe_num == 4 && d.max_ppll_num == 2 &&
        d.max_disp_phy_num == 5 && d.max_aux_pairs == 6 && d.remote_display_config == 9);
  CHECK(d.dispclk_pll_vco_10khz == 0 && d.max_mclk_chg_lat_100ns == 0 && !d.golden.present);
}

void test_dce_44_golden() {
  {
    Rig rig;
    TableBytes t = dce(84 + 36);
    t.u16(0x44, 84);                 // the golden table right after the structure, offset from dce_info
    t.u16(0x46, 1);
    set_golden(t, 84, 0xA000);
    rig.builder.data(data::kdce_info, t.body(), 4, 4);
    CHECK(rig.open());
    AtomDceInfo d;
    CHECK(read_dce_info(rig.image, &d) == AtomError::None);
    CHECK(d.crev == 4 && d.hw_chip_id == 0x1234 && d.dfp_hardcode_refreshrate == 60 && d.vga_hardcode_mode_num == 3 && d.vga_hardcode_refreshrate == 75);
    CHECK(d.dispclk_pll_vco_10khz == 360000 && d.dp_ref_clk_10khz == 10000);
    CHECK(d.max_mclk_chg_lat_100ns == 111 && d.max_sr_exit_lat_100ns == 222 && d.max_sr_enter_exit_lat_100ns == 333);
    CHECK(d.golden.present && d.golden.aux_dphy_rx_control0 == 0xA000 && d.golden.aux_dphy_tx_control == 0xA001 &&
          d.golden.aux_dphy_rx_control1 == 0xA002 && d.golden.gpio_aux_ctrl[0] == 0xA003 && d.golden.gpio_aux_ctrl[5] == 0xA008);
  }
  // Version 2, offset 0, and a golden table past the image are absent.
  for (int c = 0; c < 3; ++c) {
    Rig rig;
    TableBytes t = dce(84 + 36);
    t.u16(0x44, c == 1 ? 0 : (c == 2 ? 0xFFF0 : 84));
    t.u16(0x46, c == 0 ? 2 : 1);
    set_golden(t, 84, 0xA000);
    rig.builder.data(data::kdce_info, t.body(), 4, 4);
    CHECK(rig.open());
    AtomDceInfo d;
    CHECK(read_dce_info(rig.image, &d) == AtomError::None && !d.golden.present && d.max_sr_exit_lat_100ns == 222);
  }
  // A 4.4 table that ends after the common fields: no 4.4 fields.
  {
    Rig rig;
    rig.builder.data(data::kdce_info, dce(0x30).body(), 4, 4);
    CHECK(rig.open());
    AtomDceInfo d;
    CHECK(read_dce_info(rig.image, &d) == AtomError::None && d.dispclk_pll_vco_10khz == 0 && d.max_mclk_chg_lat_100ns == 0 && d.hw_chip_id == 0x1234);
  }
}

void test_dce_45() {
  Rig rig;
  TableBytes t = dce(212);
  t.u16(0x44, 0x10);                 // ignored on 4.5
  t.u16(0x46, 1);
  set_golden(t, 0x48, 0xB000);
  rig.builder.data(data::kdce_info, t.body(), 4, 5);
  CHECK(rig.open());
  AtomDceInfo d;
  CHECK(read_dce_info(rig.image, &d) == AtomError::None);
  CHECK(d.crev == 5 && d.golden.present && d.golden.aux_dphy_rx_control0 == 0xB000 && d.golden.gpio_aux_ctrl[5] == 0xB008);
  // Cut inside the golden dwords: absent.
  Rig cut;
  TableBytes c = dce(212);
  set_golden(c, 0x48, 0xB000);
  c.t.resize(0x60);
  cut.builder.data(data::kdce_info, c.body(), 4, 5);
  CHECK(cut.open());
  CHECK(read_dce_info(cut.image, &d) == AtomError::None && !d.golden.present && d.max_sr_enter_exit_lat_100ns == 333);
}

void test_dce_errors() {
  AtomDceInfo d;
  {
    Rig rig;
    CHECK(rig.open());
    CHECK(read_dce_info(rig.image, &d) == AtomError::TableMissing);
  }
  for (uint8_t frev : {3, 4, 5}) {
    for (uint8_t crev : {0, 6}) {
      Rig rig;
      rig.builder.data(data::kdce_info, dce(56).body(), frev, frev == 4 ? crev : 1);
      CHECK(rig.open());
      CHECK(read_dce_info(rig.image, &d) == AtomError::BadRevision);
    }
  }
  Rig rig;
  TableBytes short_table = dce(56);
  short_table.t.resize(0x25);   // one byte short of dpphy_refclk_10khz
  rig.builder.data(data::kdce_info, short_table.body(), 4, 2);
  CHECK(rig.open());
  CHECK(read_dce_info(rig.image, &d) == AtomError::TableMalformed && d.crev == 0);
  AmdAtomImage closed;
  CHECK(read_dce_info(closed, &d) == AtomError::NotOpen);
}

// ---------------------------------------------------------------------------------------------------------------------------------------

TableBytes smu(uint8_t crev) {
  const uint32_t size = crev == 1 ? 28 : (crev == 2 ? 84 : (crev == 3 ? 92 : 240));
  TableBytes s(size);
  s.u8(0x06, 1);                     // waflclk_ss_mode (3.3+)
  s.u8(0x07, 3);
  s.u16(0x08, 100); s.u16(0x0A, 2000);
  s.u16(0x0C, 400); s.u16(0x0E, 3300);
  s.u32(0x10, 10000);
  if (size >= 0x3C) s.u32(0x38, 70000);
  if (size >= 0x44) s.u32(0x40, 1200000);
  if (size >= 0x56) s.u16(0x54, 500);
  return s;
}

void test_display_clocks() {
  struct Case { uint8_t fw, dce; AtomError e; };
  const Case cases[] = {{1, 1, AtomError::None}, {3, 3, AtomError::None}, {4, 3, AtomError::BadRevision}, {4, 4, AtomError::None},
                        {4, 5, AtomError::None}, {5, 4, AtomError::BadRevision}, {5, 5, AtomError::None}};
  for (const Case& c : cases) {
    Rig rig;
    rig.builder.data(data::kfirmwareinfo, std::vector<uint8_t>(0x60, 0), 3, c.fw);
    TableBytes t = dce(c.dce >= 4 ? 212 : 56);
    t.u16(0x0C, 2500);
    rig.builder.data(data::kdce_info, t.body(), 4, c.dce);
    rig.builder.data(data::ksmu_info, smu(3).body(), 3, 3);
    CHECK(rig.open());
    AtomDisplayClocks k;
    CHECK(read_display_clocks(rig.image, &k) == c.e);
    if (c.e != AtomError::None) continue;
    CHECK(k.firmware_info_crev == c.fw && k.dce_info_crev == c.dce && k.crystal_10khz == 2500 && k.dpphy_refclk_10khz == 2700 &&
          k.i2c_engine_refclk_10khz == 10000);
    CHECK(k.dispclk_pll_vco_10khz == (c.dce >= 4 ? 360000u : 0u));
    CHECK(k.smu_syspll3_0_vco_10khz == 1200000 && k.bootup_dcefclk_10khz == 70000);
  }
  // smu_info 3.1 has neither; 3.6 has no dcefclk; 4.0 has the dcefclk; no smu_info at all is fine.
  for (int c = 0; c < 4; ++c) {
    Rig rig;
    rig.builder.data(data::kfirmwareinfo, std::vector<uint8_t>(0x60, 0), 3, 1);
    rig.builder.data(data::kdce_info, dce(56).body(), 4, 1);
    if (c == 0) rig.builder.data(data::ksmu_info, smu(1).body(), 3, 1);
    if (c == 1) rig.builder.data(data::ksmu_info, smu(6).body(), 3, 6);
    if (c == 2) rig.builder.data(data::ksmu_info, smu(6).body(), 4, 0);
    CHECK(rig.open());
    AtomDisplayClocks k;
    CHECK(read_display_clocks(rig.image, &k) == AtomError::None && k.crystal_10khz == kDefaultDceRefclk10khz);
    CHECK(k.smu_syspll3_0_vco_10khz == (c == 1 ? 1200000u : 0u));
    CHECK(k.bootup_dcefclk_10khz == (c == 2 ? 70000u : 0u));
  }
  // firmware_info must be 3.1-3.5; a missing dce_info is passed up.
  {
    Rig rig;
    rig.builder.data(data::kfirmwareinfo, std::vector<uint8_t>(0x60, 0), 2, 2);
    rig.builder.data(data::kdce_info, dce(56).body(), 4, 1);
    CHECK(rig.open());
    AtomDisplayClocks k;
    CHECK(read_display_clocks(rig.image, &k) == AtomError::BadRevision);
    Rig none;
    none.builder.data(data::kfirmwareinfo, std::vector<uint8_t>(0x60, 0), 3, 2);
    CHECK(none.open());
    CHECK(read_display_clocks(none.image, &k) == AtomError::TableMissing);
  }
}

void test_smu_spread() {
  AtomSmuSpread s;
  {
    Rig rig;
    rig.builder.data(data::ksmu_info, smu(1).body(), 3, 1);
    CHECK(rig.open());
    CHECK(read_smu_spread(rig.image, &s) == AtomError::None);
    CHECK(s.crev == 1 && s.sclk_ss_percentage == 100 && s.sclk_ss_rate_10hz == 2000 && s.gpuclk_ss_mode == 3 && s.gpuclk_ss_percentage == 400 &&
          s.gpuclk_ss_rate_10hz == 3300 && !s.has_wafl && s.waflclk_ss_percentage == 0);
  }
  for (uint8_t crev : {3, 5, 6}) {
    Rig rig;
    rig.builder.data(data::ksmu_info, smu(crev).body(), 3, crev);
    CHECK(rig.open());
    CHECK(read_smu_spread(rig.image, &s) == AtomError::None && s.has_wafl && s.waflclk_ss_mode == 1 && s.waflclk_ss_percentage == 500);
  }
  {
    Rig rig;   // 3.3 cut before the WAFL fields
    TableBytes t = smu(3);
    t.t.resize(0x40);
    rig.builder.data(data::ksmu_info, t.body(), 3, 3);
    CHECK(rig.open());
    CHECK(read_smu_spread(rig.image, &s) == AtomError::None && !s.has_wafl && s.gpuclk_ss_percentage == 400);
  }
  {
    Rig rig;
    rig.builder.data(data::ksmu_info, smu(6).body(), 4, 0);
    CHECK(rig.open());
    CHECK(read_smu_spread(rig.image, &s) == AtomError::BadRevision);
  }
  {
    Rig rig;
    TableBytes t = smu(1);
    t.t.resize(0x0F);
    rig.builder.data(data::ksmu_info, t.body(), 3, 1);
    CHECK(rig.open());
    CHECK(read_smu_spread(rig.image, &s) == AtomError::TableMalformed);
  }
}

// integrated_info helpers.
void ext_path(TableBytes& t, uint32_t ext_base, uint32_t i, uint16_t tag, uint16_t connector, uint16_t encoder, uint16_t caps) {
  const uint32_t at = ext_base + 0x14 + i * 16;
  t.u16(at, tag);
  t.u16(at + 2, 0x100 + static_cast<uint16_t>(i));
  t.u16(at + 4, connector);
  t.u8(at + 6, static_cast<uint8_t>(0x10 + i));
  t.u8(at + 7, static_cast<uint8_t>(0x20 + i));
  t.u16(at + 8, encoder);
  t.u8(at + 0xA, 0xE4);
  t.u8(at + 0xB, 1);
  t.u16(at + 0xC, caps);
}

void retimer_set(TableBytes& t, uint32_t at, uint8_t addr, std::initializer_list<AtomRetimerPair> regs, std::initializer_list<AtomRetimerPair> regs6g) {
  t.u8(at, addr);
  t.u8(at + 1, static_cast<uint8_t>(regs.size()));
  t.u8(at + 2, static_cast<uint8_t>(regs6g.size()));
  uint32_t i = 0;
  for (const AtomRetimerPair& p : regs) { t.u8(at + 3 + i * 2, p.index); t.u8(at + 4 + i * 2, p.value); ++i; }
  i = 0;
  for (const AtomRetimerPair& p : regs6g) { t.u8(at + 0x15 + i * 2, p.index); t.u8(at + 0x16 + i * 2, p.value); ++i; }
}

TableBytes integrated_v11() {
  TableBytes t(0x250);
  t.u32(0x04, 0x11); t.u32(0x08, 0x20); t.u32(0x0C, 0x5); t.u32(0x10, 0x77);
  t.u16(0x14, 375); t.u16(0x16, 1);
  t.u16(0x18, 150); t.u16(0x1A, 2500); t.u16(0x1C, 160); t.u16(0x1E, 2600); t.u16(0x20, 170); t.u16(0x22, 2700);
  t.u16(0x24, 0x3); t.u16(0x26, 0x44); t.u16(0x28, 200);
  t.u8(0x2A, 35); t.u8(0x2B, 2);
  for (uint32_t i = 0; i < 8; ++i) t.u8(0x2C + i, static_cast<uint8_t>(1 + i));
  t.u8(0x34, 5); t.u8(0x35, 100);
  for (uint32_t i = 0; i < 16; ++i) t.u8(0x3C + i, static_cast<uint8_t>(0xC0 + i));
  ext_path(t, 0x38, 0, 0x0008, 0x3113, 0, 0x0009);   // SN65DP159 plus bit 0 (outside the mask)
  ext_path(t, 0x38, 3, 0x0080, 0x310C, 0x2122, 0x0004);
  t.u8(0x38 + 0x84, 0x5A); t.u8(0x38 + 0x85, 3); t.u8(0x38 + 0x86, 4); t.u8(0x38 + 0x87, 2); t.u8(0x38 + 0x88, 0x77);
  retimer_set(t, 0x1E4, 0xBC, {{0x0A, 0x11}, {0x0B, 0x22}, {0x05, 0x33}}, {{0x0C, 0x44}});
  retimer_set(t, 0x1FF, 0, {{0x01, 0x02}}, {});                        // address 0: unusable
  retimer_set(t, 0x21A, 0xBC, {{0x21, 0x02}}, {});                     // index above 0x20: unusable
  t.u8(0x235, 0xBC); t.u8(0x236, 10);                                  // count above 9: unusable
  return t;
}

void test_integrated_v11() {
  for (uint8_t crev : {11, 12}) {
    Rig rig;
    rig.builder.data(data::kintegratedsysteminfo, integrated_v11().body(), 1, crev);
    CHECK(rig.open());
    auto d = std::make_unique<AtomIntegratedDisplay>();
    CHECK(read_integrated_display(rig.image, d.get()) == AtomError::None);
    CHECK(d->frev == 1 && d->crev == crev && d->vbios_misc == 0x11 && d->gpucapinfo == 0x20 && d->cpucapinfo == 0x77);
    CHECK(d->pcie_power_gating() && !d->ddr_pll_shutdown() && d->ddr_pll_power_down() && d->retimer_settings_valid());
    CHECK(d->gpuclk_ss_percentage == 375 && d->gpuclk_ss_type == 1 && d->dpphy_override == 3 && d->memorytype == 35 && d->umachannelnumber == 2);
    CHECK(d->htc_hyst_limit == 5 && d->htc_tmp_limit == 100);
    CHECK(d->has_v11_panel && d->lvds_ss_percentage == 150 && d->lvds_ss_rate_10hz == 2500 && d->hdmi_ss_percentage == 160 &&
          d->hdmi_ss_rate_10hz == 2600 && d->dvi_ss_percentage == 170 && d->dvi_ss_rate_10hz == 2700 && d->lvds_misc == 0x44 &&
          d->backlight_pwm_hz == 200);
    CHECK(d->pwr_on_digon_to_de == 1 && d->pwr_on_de_to_vary_bl == 2 && d->pwr_down_vary_bloff_to_de == 3 && d->pwr_down_de_to_digoff == 4 &&
          d->pwr_off_delay == 5 && d->pwr_on_vary_bl_to_blon == 6 && d->pwr_down_bloff_to_vary_bloff == 7 && d->min_allowed_bl_level == 8);
    CHECK(!d->has_edp);
    CHECK(d->has_ext_display && d->ext_display.guid[0] == 0xC0 && d->ext_display.guid[15] == 0xCF && d->ext_display.checksum == 0x5A &&
          d->ext_display.stereo_pin_id == 3 && d->ext_display.remote_display_config == 4 && d->ext_display.edp_to_lvds_rx_id == 2);
    CHECK(!d->ext_display.has_fix_dp_voltage_swing && d->ext_display.fix_dp_voltage_swing == 0);
    const AtomExtDisplayPath* p = d->ext_display.find(0x3113);
    CHECK(p && p->device_tag == 0x0008 && p->device_acpi_enum == 0x100 && p->aux_ddc_lut_index == 0x10 && p->hpd_lut_index == 0x20 &&
          p->channel_mapping == 0xE4 && p->chpn_invert == 1 && p->caps == 9 && p->ext_chip_code() == 0x8);
    CHECK(d->ext_display.chip_caps(0x310C) == 4 && d->ext_display.find(0x310C)->ext_encoder_object == 0x2122);
    CHECK(d->ext_display.chip_caps(0x3114) == 0 && !d->ext_display.find(0));
    CHECK(d->has_retimer_sets && d->retimer[0].usable() && d->retimer[0].slave_address_8bit == 0xBC && d->retimer[0].reg_count == 3 &&
          d->retimer[0].regs[1].index == 0x0B && d->retimer[0].regs[1].value == 0x22 && d->retimer[0].reg6g_count == 1 &&
          d->retimer[0].regs6g[0].index == 0x0C && d->retimer[0].regs6g[0].value == 0x44);
    CHECK(!d->retimer[1].usable() && !d->retimer[2].usable() && !d->retimer[3].usable());
  }
  // A table that ends before the ext display info and the retimer sets.
  Rig rig;
  TableBytes t = integrated_v11();
  t.t.resize(0xC0);   // ends 4 bytes before the end of extdispconninfo
  rig.builder.data(data::kintegratedsysteminfo, t.body(), 1, 11);
  CHECK(rig.open());
  auto d = std::make_unique<AtomIntegratedDisplay>();
  CHECK(read_integrated_display(rig.image, d.get()) == AtomError::None && !d->has_ext_display && !d->has_retimer_sets && d->htc_tmp_limit == 100);
}

TableBytes integrated_v2(uint8_t crev) {
  TableBytes t(crev == 1 ? 0x440 : 0x400);
  t.u32(0x08, 0x20); t.u32(0x0C, 0x2);
  t.u16(0x14, 425); t.u16(0x16, 1); t.u16(0x18, 0x9);
  t.u8(0x1A, 24); t.u8(0x1B, 4); t.u8(0x1C, 6); t.u8(0x1D, 101);
  for (uint32_t e = 0; e < 2; ++e) {
    const uint32_t at = 0x20 + e * 32;
    t.u16(at, static_cast<uint16_t>(1000 + e)); t.u16(at + 2, static_cast<uint16_t>(50 + e)); t.u16(at + 4, static_cast<uint16_t>(3000 + e));
    t.u8(at + 0xC, static_cast<uint8_t>(20 + e)); t.u8(at + 0xD, static_cast<uint8_t>(30 + e)); t.u8(at + 0xE, static_cast<uint8_t>(40 + e));
    t.u8(at + 0xF, static_cast<uint8_t>(8 + e)); t.u8(at + 0x10, static_cast<uint8_t>(200 + e));
  }
  ext_path(t, 0x80, 6, 0x0002, 0x3114, 0, 0x000C);
  t.u8(0x80 + 0x88, 0x33);
  if (crev == 1) retimer_set(t, 0x2DC, 0xBA, {{0x0A, 0x01}}, {});
  return t;
}

void test_integrated_v2() {
  for (uint8_t crev : {1, 2, 3}) {
    Rig rig;
    rig.builder.data(data::kintegratedsysteminfo, integrated_v2(crev).body(), 2, crev);
    CHECK(rig.open());
    auto d = std::make_unique<AtomIntegratedDisplay>();
    CHECK(read_integrated_display(rig.image, d.get()) == AtomError::None);
    CHECK(d->frev == 2 && d->crev == crev && d->gpucapinfo == 0x20 && d->ddr_pll_shutdown() && d->gpuclk_ss_percentage == 425 &&
          d->dpphy_override == 9 && d->memorytype == 24 && d->umachannelnumber == 4 && d->htc_hyst_limit == 6 && d->htc_tmp_limit == 101);
    CHECK(!d->has_v11_panel && d->lvds_ss_percentage == 0);
    CHECK(d->has_edp && d->edp[0].backlight_pwm_hz == 1000 && d->edp[0].ss_percentage == 50 && d->edp[0].ss_rate_10hz == 3000 &&
          d->edp[0].pwr_on_off_delay == 20 && d->edp[0].pwr_on_vary_bl_to_blon == 30 && d->edp[0].pwr_down_bloff_to_vary_bloff == 40 &&
          d->edp[0].panel_bpc == 8 && d->edp[0].bootup_bl_level == 200 && d->edp[1].backlight_pwm_hz == 1001 && d->edp[1].bootup_bl_level == 201);
    CHECK(d->has_ext_display && d->ext_display.chip_caps(0x3114) == 0xC && d->ext_display.find(0x3114) == &d->ext_display.paths[6]);
    CHECK(d->ext_display.has_fix_dp_voltage_swing == (crev >= 2) && d->ext_display.fix_dp_voltage_swing == (crev >= 2 ? 0x33 : 0));
    CHECK(d->has_retimer_sets == (crev == 1));
    if (crev == 1) CHECK(d->retimer[0].usable() && d->retimer[0].slave_address_8bit == 0xBA && d->retimer[0].regs[0].value == 0x01);
  }
  // 2.x cut after edp1: no eDP tables.
  Rig rig;
  TableBytes t = integrated_v2(2);
  t.t.resize(0x50);
  rig.builder.data(data::kintegratedsysteminfo, t.body(), 2, 2);
  CHECK(rig.open());
  auto d = std::make_unique<AtomIntegratedDisplay>();
  CHECK(read_integrated_display(rig.image, d.get()) == AtomError::None && !d->has_edp && !d->has_ext_display);
}

void test_phy_tuning() {
  // 1.11 (14 nm) and 1.12 (DCN) over the same bytes: the TMDS set at 0xC4 and the DP set at 0xE8.
  TableBytes t = integrated_v11();
  t.u32(0xC4, 60000); t.u8(0xC8, 2); t.u8(0xC9, 3);
  t.u8(0xCA, 0x11); t.u8(0xCB, 0x22); t.u8(0xCC, 0x33); t.u8(0xCD, 0x44); t.u8(0xCE, 0x55); t.u8(0xCF, 0x66);
  t.u8(0xE8, 1); t.u8(0xE9, 2); t.u16(0xEA, 56);
  for (uint32_t i = 0; i < 10; ++i) {
    const uint32_t at = 0xEE + i * 5;
    t.u8(at, static_cast<uint8_t>(i)); t.u8(at + 1, static_cast<uint8_t>(0x10 + i)); t.u8(at + 2, static_cast<uint8_t>(0x20 + i));
    t.u8(at + 3, static_cast<uint8_t>(0x30 + i)); t.u8(at + 4, static_cast<uint8_t>(0x40 + i));
  }
  for (uint8_t crev : {11, 12}) {
    Rig rig;
    rig.builder.data(data::kintegratedsysteminfo, t.body(), 1, crev);
    CHECK(rig.open());
    auto d = std::make_unique<AtomIntegratedDisplay>();
    CHECK(read_integrated_display(rig.image, d.get()) == AtomError::None);
    const AtomPhyTuning& p = d->phy_tuning;
    const AtomTmdsTuning& tm = p.tmds[kTuningTmds];
    CHECK(tm.present && tm.max_symclk_10khz == 60000 && tm.encoder_mode == 2 && tm.phy_sel == 3);
    CHECK(p.tmds[kTuningHdmiClk5].present && p.tmds[kTuningHdmiClk8].present && !p.tmds[kTuningHdmiClk6].present);   // CLK6 at 0x2F8: cut
    const AtomDpTuning& rbr = p.dp[kTuningRbr];
    CHECK(rbr.present && rbr.phy_sel == 1 && rbr.version == 2 && rbr.table_size == 56 && rbr.levels[9].vs_pemph_level == 9);
    CHECK(p.dp[kTuningHbr3].present && !p.dp[kTuningHbr].present && !p.dp[kTuningHbr2].present && !p.dp[kTuningEdp].present);
    if (crev == 11) {
      CHECK(p.layout == AtomPhyTuningLayout::Phy14nm && tm.margin_deemph == 0x2211 && tm.deemph_6db_4 == 0x33 && tm.boostadj == 0x44 &&
            tm.tx_driver_fifty_ohms == 0x55 && tm.deemph_sel == 0x66 && tm.tx_eq_main == 0);
      CHECK(rbr.levels[3].margin_deemph == 0x2313 && rbr.levels[3].deemph_6db_4 == 0x33 && rbr.levels[3].boostadj == 0x43 &&
            rbr.levels[3].tx_eq_main == 0);
    } else {
      CHECK(p.layout == AtomPhyTuningLayout::Dcn && tm.tx_eq_main == 0x11 && tm.tx_eq_pre == 0x22 && tm.tx_eq_post == 0x33 &&
            tm.tx_vboost_lvl == 0x55 && tm.margin_deemph == 0);
      CHECK(rbr.levels[3].tx_eq_main == 0x13 && rbr.levels[3].tx_eq_pre == 0x23 && rbr.levels[3].tx_eq_post == 0x33 &&
            rbr.levels[3].tx_vboost_lvl == 0x43 && rbr.levels[3].margin_deemph == 0);
    }
  }
  // 2.1: every set at its own offsets; 2.2 has none.
  for (uint8_t crev : {1, 2}) {
    TableBytes v = integrated_v2(crev);
    v.u32(0x124, 59400);
    if (crev == 1) v.u8(0x234, 7);
    Rig rig;
    rig.builder.data(data::kintegratedsysteminfo, v.body(), 2, crev);
    CHECK(rig.open());
    auto d = std::make_unique<AtomIntegratedDisplay>();
    CHECK(read_integrated_display(rig.image, d.get()) == AtomError::None);
    const AtomPhyTuning& p = d->phy_tuning;
    if (crev == 1) {
      CHECK(p.layout == AtomPhyTuningLayout::Dcn && p.tmds[kTuningHdmiClk6].present && p.tmds[kTuningHdmiClk6].max_symclk_10khz == 59400);
      bool all = true;
      for (const AtomDpTuning& dp : p.dp) all &= dp.present;
      CHECK(all && p.dp[kTuningEdp].phy_sel == 7);
    } else {
      CHECK(p.layout == AtomPhyTuningLayout::None && !p.tmds[kTuningTmds].present && !p.dp[kTuningRbr].present);
    }
  }
}

void test_integrated_camera_and_ids() {
  // 1.11/1.12: the camera data at 0x158.
  TableBytes t = integrated_v11();
  t.u32(0x158, 0x01020304);
  t.u8(0x15C, 7); t.u8(0x15D, 'C'); t.u8(0x164, 'Z'); t.u8(0x165, 3); t.u32(0x166, 0xAABBCCDD);
  t.u8(0x15C + 2 * 39, 9); t.u8(0x15C + 2 * 39 + 9 + 5 * 5, 0x44); t.u32(0x15C + 2 * 39 + 9 + 5 * 5 + 1, 0x12345678);
  t.u8(0x1D1, 2); t.u8(0x1D2, 'F'); t.u8(0x1D9, 'L');
  t.u16(0x1DA, 0x1111); t.u16(0x1DC, 0x2222); t.u16(0x1DE, 0x3333); t.u32(0x1E0, 0xC0FFEE);
  for (uint8_t crev : {11, 12}) {
    Rig rig;
    rig.builder.data(data::kintegratedsysteminfo, t.body(), 1, crev);
    CHECK(rig.open());
    auto d = std::make_unique<AtomIntegratedDisplay>();
    CHECK(read_integrated_display(rig.image, d.get()) == AtomError::None && d->has_camera && !d->has_v23_ids);
    const AtomCameraData& c = d->camera;
    CHECK(c.version_code == 0x01020304 && c.crc == 0xC0FFEE && c.modules[0].id == 7 && c.modules[0].name[0] == 'C' && c.modules[0].name[7] == 'Z' &&
          c.modules[0].timing[0].profile_id == 3 && c.modules[0].timing[0].param == 0xAABBCCDD && c.modules[2].id == 9 &&
          c.modules[2].timing[5].profile_id == 0x44 && c.modules[2].timing[5].param == 0x12345678);
    CHECK(c.flashlight_id == 2 && c.flashlight_name[0] == 'F' && c.flashlight_name[7] == 'L' && c.dphy_elec[0] == 0x1111 && c.dphy_elec[2] == 0x3333);
  }
  // Cut inside the camera data: absent.
  TableBytes cut = integrated_v11();
  cut.t.resize(0x1E0);
  {
    Rig rig;
    rig.builder.data(data::kintegratedsysteminfo, cut.body(), 1, 11);
    CHECK(rig.open());
    auto d = std::make_unique<AtomIntegratedDisplay>();
    CHECK(read_integrated_display(rig.image, d.get()) == AtomError::None && !d->has_camera && d->camera.version_code == 0);
  }
  // 2.3: package id, CPUID and VRAM width; 2.1 and 2.2 have none.
  for (uint8_t crev : {1, 2, 3}) {
    TableBytes v = integrated_v2(crev);
    v.u8(0x1F, 5); v.u32(0x60, 0x00A70F00); v.u32(0x64, 128);
    Rig rig;
    rig.builder.data(data::kintegratedsysteminfo, v.body(), 2, crev);
    CHECK(rig.open());
    auto d = std::make_unique<AtomIntegratedDisplay>();
    CHECK(read_integrated_display(rig.image, d.get()) == AtomError::None && !d->has_camera);
    if (crev == 3) CHECK(d->has_v23_ids && d->gpu_package_id == 5 && d->cpuid == 0x00A70F00 && d->vram_bit_width == 128);
    else CHECK(!d->has_v23_ids && d->vram_bit_width == 0);
  }
}

void test_integrated_errors() {
  auto d = std::make_unique<AtomIntegratedDisplay>();
  struct Rev { uint8_t frev, crev; };
  for (const Rev r : {Rev{1, 10}, Rev{1, 13}, Rev{2, 0}, Rev{2, 4}, Rev{3, 1}}) {
    Rig rig;
    rig.builder.data(data::kintegratedsysteminfo, integrated_v11().body(), r.frev, r.crev);
    CHECK(rig.open());
    CHECK(read_integrated_display(rig.image, d.get()) == AtomError::BadRevision);
  }
  {
    Rig rig;
    TableBytes t = integrated_v11();
    t.t.resize(0x35);   // one byte short of htc_tmp_limit
    rig.builder.data(data::kintegratedsysteminfo, t.body(), 1, 11);
    CHECK(rig.open());
    CHECK(read_integrated_display(rig.image, d.get()) == AtomError::TableMalformed && d->crev == 0);
  }
  Rig none;
  CHECK(none.open());
  CHECK(read_integrated_display(none.image, d.get()) == AtomError::TableMissing);
}

void test_fw_display_ss() {
  bool found = false;
  AtomSpreadSpectrum ss;
  // dce_info 4.1: every signal from dce_info itself.
  {
    Rig rig;
    rig.builder.data(data::kdce_info, dce(56).body(), 4, 1);
    rig.builder.data(data::ksmu_info, smu(3).body(), 3, 3);
    CHECK(rig.open());
    CHECK(find_fw_display_ss(rig.image, AtomFwSsSignal::Dvi, &found, &ss) == AtomError::None && found && ss.percentage == 250 &&
          ss.percentage_divider == 1000 && ss.rate == 3000 && !ss.rate_in_khz && ss.centre_spread() && !ss.external());
    CHECK(find_fw_display_ss(rig.image, AtomFwSsSignal::Hdmi, &found, &ss) == AtomError::None && found && ss.percentage == 300 && !ss.centre_spread());
    CHECK(find_fw_display_ss(rig.image, AtomFwSsSignal::Dp, &found, &ss) == AtomError::None && found && ss.percentage == 350 && ss.rate == 3200);
    CHECK(find_fw_display_ss(rig.image, AtomFwSsSignal::Xgmi, &found, &ss) == AtomError::None && found && ss.percentage == 500 && ss.rate == 0 &&
          ss.type == 1);
  }
  // dce_info 4.2-4.4: DP from smu_info's GPU clock; no smu_info means no DP spread.
  for (uint8_t crev : {2, 3, 4}) {
    Rig rig;
    rig.builder.data(data::kdce_info, dce(84).body(), 4, crev);
    rig.builder.data(data::ksmu_info, smu(1).body(), 3, 1);
    CHECK(rig.open());
    CHECK(find_fw_display_ss(rig.image, AtomFwSsSignal::Dp, &found, &ss) == AtomError::None && found && ss.percentage == 400 && ss.rate == 3300 &&
          ss.type == 3 && ss.external());
    CHECK(find_fw_display_ss(rig.image, AtomFwSsSignal::Hdmi, &found, &ss) == AtomError::None && found && ss.percentage == 300);
    CHECK(find_fw_display_ss(rig.image, AtomFwSsSignal::Xgmi, &found, &ss) == AtomError::None && !found);   // smu_info 3.1: no WAFL
    Rig no_smu;
    no_smu.builder.data(data::kdce_info, dce(84).body(), 4, crev);
    CHECK(no_smu.open());
    CHECK(find_fw_display_ss(no_smu.image, AtomFwSsSignal::Dp, &found, &ss) == AtomError::None && !found);
    CHECK(find_fw_display_ss(no_smu.image, AtomFwSsSignal::Xgmi, &found, &ss) == AtomError::TableMissing && !found);
  }
  // dce_info 4.5: DP from integrated_info when present, else dce_info.
  {
    Rig rig;
    rig.builder.data(data::kdce_info, dce(212).body(), 4, 5);
    rig.builder.data(data::kintegratedsysteminfo, integrated_v2(2).body(), 2, 2);
    CHECK(rig.open());
    CHECK(find_fw_display_ss(rig.image, AtomFwSsSignal::Dp, &found, &ss) == AtomError::None && found && ss.percentage == 425 && ss.rate == 0 &&
          ss.type == 1);
    Rig alone;
    alone.builder.data(data::kdce_info, dce(212).body(), 4, 5);
    CHECK(alone.open());
    CHECK(find_fw_display_ss(alone.image, AtomFwSsSignal::Dp, &found, &ss) == AtomError::None && found && ss.percentage == 350);
    Rig bad;   // an integrated_info of another revision is an error, not a fallback
    bad.builder.data(data::kdce_info, dce(212).body(), 4, 5);
    bad.builder.data(data::kintegratedsysteminfo, integrated_v2(2).body(), 1, 9);
    CHECK(bad.open());
    CHECK(find_fw_display_ss(bad.image, AtomFwSsSignal::Dp, &found, &ss) == AtomError::BadRevision && !found);
  }
  // A zero percentage is no spread.
  {
    Rig rig;
    TableBytes t = dce(56);
    t.u16(0x10, 0);
    rig.builder.data(data::kdce_info, t.body(), 4, 1);
    CHECK(rig.open());
    CHECK(find_fw_display_ss(rig.image, AtomFwSsSignal::Dvi, &found, &ss) == AtomError::None && !found && ss.percentage == 0);
    Rig none;
    CHECK(none.open());
    CHECK(find_fw_display_ss(none.image, AtomFwSsSignal::Hdmi, &found, &ss) == AtomError::TableMissing);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// HDMI external chip programming

struct FakeBus final : public IAtomI2cBus {
  struct Op {
    bool read;
    uint8_t address;
    std::vector<uint8_t> bytes;
    bool operator==(const Op& o) const { return read == o.read && address == o.address && bytes == o.bytes; }
  };
  std::vector<Op> ops;
  std::map<uint8_t, uint8_t> regs;
  int fail_at = -1;   // the access (0-based) that fails
  bool write(uint8_t address, ConstByteView data) override {
    const bool ok = static_cast<int>(ops.size()) != fail_at;
    ops.push_back({false, address, std::vector<uint8_t>(data.begin(), data.end())});
    return ok;
  }
  bool read_register(uint8_t address, uint8_t index, uint8_t* value) override {
    const bool ok = static_cast<int>(ops.size()) != fail_at;
    ops.push_back({true, address, {index}});
    if (ok) *value = regs.count(index) ? regs[index] : 0;
    return ok;
  }
};
FakeBus::Op w(uint8_t a, std::vector<uint8_t> b) { return {false, a, b}; }
FakeBus::Op r(uint8_t a, uint8_t index) { return {true, a, {index}}; }

void test_retimer_from_table() {
  Rig rig;
  rig.builder.data(data::kintegratedsysteminfo, integrated_v11().body(), 1, 11);
  CHECK(rig.open());
  auto in = std::make_unique<AtomIntegratedDisplay>();
  CHECK(read_integrated_display(rig.image, in.get()) == AtomError::None);
  AtomHdmiChipRequest q;
  q.chip_caps = in->ext_display.chip_caps(0x3113);
  q.dig = 0;
  q.integrated = in.get();
  // Above 340 MHz: the pairs, the apply writes, then the 6G pairs.
  {
    FakeBus bus;
    bus.regs[0x0A] = 0x30;
    q.tmds_clock_khz = 594000;
    AtomHdmiChipAction action = AtomHdmiChipAction::None;
    CHECK(program_hdmi_ext_chip(bus, q, &action) == AtomError::None && action == AtomHdmiChipAction::RetimerFromTable);
    const uint8_t s = 0xBC >> 1;
    CHECK(bus.ops == (std::vector<FakeBus::Op>{w(s, {0x0A, 0x11}), w(s, {0x0A, 0x15}), w(s, {0x0B, 0x22}), r(s, 0x0A), w(s, {0x0A, 0x34}),
                                               w(s, {0x05, 0x33}), w(s, {0x0C, 0x44}), r(s, 0x0A), w(s, {0x0A, 0x34})}));
  }
  // At 340 MHz exactly: no 6G pairs. A 640 x 480 mode adds the three writes.
  {
    FakeBus bus;
    q.tmds_clock_khz = 340000;
    q.vga_640x480 = true;
    CHECK(program_hdmi_ext_chip(bus, q) == AtomError::None);
    const uint8_t s = 0xBC >> 1;
    CHECK(bus.ops == (std::vector<FakeBus::Op>{w(s, {0x0A, 0x11}), w(s, {0x0A, 0x15}), w(s, {0x0B, 0x22}), r(s, 0x0A), w(s, {0x0A, 0x04}),
                                               w(s, {0x05, 0x33}), w(s, {0xFF, 0x01}), w(s, {0x00, 0x23}), w(s, {0xFF, 0x00})}));
  }
  // Each access failing in turn stops the sequence there.
  for (int fail = 0; fail < 9; ++fail) {
    FakeBus bus;
    bus.fail_at = fail;
    q.tmds_clock_khz = 594000;
    q.vga_640x480 = false;
    CHECK(program_hdmi_ext_chip(bus, q) == AtomError::I2cFailed && static_cast<int>(bus.ops.size()) == fail + 1);
  }
}

std::vector<FakeBus::Op> default_sequence(bool over, bool vga) {
  const uint8_t s = 0x5D;
  std::vector<FakeBus::Op> v = {w(s, {0x0A, 0x13}), w(s, {0x0A, 0x17}), w(s, {0x0B, static_cast<uint8_t>(over ? 0xDA : 0xD8)}), w(s, {0x0A, 0x17}),
                                w(s, {0x0C, static_cast<uint8_t>(over ? 0x1D : 0x91)}), w(s, {0x0A, 0x17})};
  if (vga) v.insert(v.end(), {w(s, {0xFF, 0x01}), w(s, {0x00, 0x23}), w(s, {0xFF, 0x00})});
  return v;
}

void test_retimer_default() {
  Rig rig;
  rig.builder.data(data::kintegratedsysteminfo, integrated_v11().body(), 1, 11);
  CHECK(rig.open());
  auto in = std::make_unique<AtomIntegratedDisplay>();
  CHECK(read_integrated_display(rig.image, in.get()) == AtomError::None);
  auto no_cap = std::make_unique<AtomIntegratedDisplay>(*in);
  no_cap->gpucapinfo = 0;
  struct Case { const AtomIntegratedDisplay* in; uint8_t dig; };
  // No table, the cap bit clear, DIG E, and the unusable sets of DIG B-D all use the default sequence.
  const Case cases[] = {{nullptr, 0}, {no_cap.get(), 0}, {in.get(), 4}, {in.get(), 1}, {in.get(), 2}, {in.get(), 3}};
  for (const Case& c : cases) {
    for (bool over : {false, true}) {
      for (bool vga : {false, true}) {
        FakeBus bus;
        AtomHdmiChipRequest q;
        q.chip_caps = 0x8;
        q.dig = c.dig;
        q.integrated = c.in;
        q.tmds_clock_khz = over ? 600000 : 148500;
        q.vga_640x480 = vga;
        AtomHdmiChipAction action = AtomHdmiChipAction::None;
        CHECK(program_hdmi_ext_chip(bus, q, &action) == AtomError::None && action == AtomHdmiChipAction::RetimerDefault);
        CHECK(bus.ops == default_sequence(over, vga));
      }
    }
  }
  FakeBus bus;
  bus.fail_at = 2;
  AtomHdmiChipRequest q;
  q.chip_caps = 0x8;
  CHECK(program_hdmi_ext_chip(bus, q) == AtomError::I2cFailed && bus.ops.size() == 3);
}

void test_redriver_and_others() {
  for (bool over : {false, true}) {
    FakeBus bus;
    AtomHdmiChipRequest q;
    q.chip_caps = 0x0004 | 0x0001;
    q.tmds_clock_khz = over ? 340001 : 340000;
    AtomHdmiChipAction action = AtomHdmiChipAction::None;
    CHECK(program_hdmi_ext_chip(bus, q, &action) == AtomError::None && action == AtomHdmiChipAction::Redriver);
    std::vector<uint8_t> buffer(16, 0);
    buffer[3] = buffer[4] = buffer[5] = 0x4E;
    buffer[6] = over ? 0x4E : 0x4A;
    CHECK(bus.ops == (std::vector<FakeBus::Op>{w(0x78, buffer)}));
    bus.ops.clear();
    bus.fail_at = 0;
    CHECK(program_hdmi_ext_chip(bus, q) == AtomError::I2cFailed);
  }
  // Other chips, no chip, and the older un-prefixed codes (0x10 PI3EQX1204, 0x12 SN65DP159RSBT) do nothing.
  for (uint16_t caps : {0x0, 0x1, 0x2, 0x6, 0xC, 0xE, 0x10, 0x12, 0x80}) {
    FakeBus bus;
    AtomHdmiChipRequest q;
    q.chip_caps = caps;
    AtomHdmiChipAction action = AtomHdmiChipAction::Redriver;
    CHECK(program_hdmi_ext_chip(bus, q, &action) == AtomError::None && action == AtomHdmiChipAction::None && bus.ops.empty());
  }
}

void test_retimer_usable() {
  AtomRetimerSet s;
  CHECK(!s.usable());
  s.slave_address_8bit = 0xBC;
  CHECK(s.usable());   // no pairs is usable
  s.reg_count = 9;
  s.regs[8].index = 0x20;
  CHECK(s.usable());
  s.regs[8].index = 0x21;
  CHECK(!s.usable());
  s.reg_count = 8;     // the bad index is beyond the count
  CHECK(s.usable());
  s.reg_count = 10;
  CHECK(!s.usable());
  s.reg_count = 0;
  s.reg6g_count = 3;
  s.regs6g[2].index = 0x30;
  CHECK(!s.usable());
  s.reg6g_count = 4;
  s.regs6g[2].index = 0;
  CHECK(!s.usable());
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The adapter over ProcessI2cChannelTransaction

std::vector<uint8_t> cat(std::initializer_list<std::vector<uint8_t>> parts) {
  std::vector<uint8_t> out;
  for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}
std::vector<uint8_t> le32(uint32_t v) { return {lo(v), hi(v), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)}; }

// REG 0x100/0x101 <- PS0/PS1 per run; FB dword 0 <- 0x44332211 (read data); PS0 <- `ps0_out` (byte 1 the status).
std::vector<uint8_t> i2c_table(uint32_t ps0_out) {
  return cat({{kMove + kDReg, attr(kSPs), 0x00, 0x01, 0}, {kMove + kDReg, attr(kSPs), 0x01, 0x01, 1},
              cat({{kMove + kDFb, attr(kSImm), 0}, le32(0x44332211)}), cat({{kMove + kDPs, attr(kSImm), 0}, le32(ps0_out)}), {kEot}});
}

void test_hw_bus() {
  Rig rig;
  rig.builder.command(command::kProcessI2cChannelTransaction, i2c_table(1u << 8), 0, 8);
  CHECK(rig.open_interpreter());
  AtomHwI2cBus bus(*rig.interp, rig.image, 0x93);
  const uint8_t pair[2] = {0x0A, 0x17};
  CHECK(bus.write(0x5D, ConstByteView(pair, 2)));
  uint8_t value = 0;
  CHECK(bus.read_register(0x5D, 0x0A, &value) && value == 0x11);
  std::vector<uint32_t> ps1;
  for (const FakeAtomHost::Access& a : rig.host.writes())
    if (a.index == 0x101) ps1.push_back(a.value);
  // Write: flag 1, 1 byte after the index, slave 0xBA, line 0x93. Read: the index write, then a 1-byte read.
  CHECK(ps1.size() == 3);
  if (ps1.size() == 3) {
    CHECK((ps1[0] & 0xFF) == 1 && ((ps1[0] >> 8) & 0xFF) == 1 && ((ps1[0] >> 16) & 0xFF) == 0xBA && (ps1[0] >> 24) == 0x93);
    CHECK((ps1[2] & 0xFF) == 0 && ((ps1[2] >> 8) & 0xFF) == 1 && ((ps1[2] >> 16) & 0xFF) == 0xBA);
  }
  // A failing status: both calls fail and the value is untouched.
  Rig bad;
  bad.builder.command(command::kProcessI2cChannelTransaction, i2c_table(0), 0, 8);
  CHECK(bad.open_interpreter());
  AtomHwI2cBus failing(*bad.interp, bad.image, 0x93);
  value = 0x99;
  CHECK(!failing.write(0x5D, ConstByteView(pair, 2)) && !failing.read_register(0x5D, 0x0A, &value) && value == 0x99);
  // The whole retimer sequence through the adapter.
  AtomHdmiChipRequest q;
  q.chip_caps = 0x8;
  CHECK(program_hdmi_ext_chip(bus, q) == AtomError::None);
  CHECK(program_hdmi_ext_chip(failing, q) == AtomError::I2cFailed);
}

// ---------------------------------------------------------------------------------------------------------------------------------------

template <typename Read>
void fuzz_table(uint8_t index, const TableBytes& t, uint8_t frev, uint8_t crev, Read read) {
  Rig base;
  const uint32_t at = base.builder.data(index, t.body(), frev, crev);
  CHECK(base.open());
  const std::vector<uint8_t> good = base.bytes;
  uint32_t ok = 0;
  for (uint32_t byte = 0; byte < t.t.size(); ++byte) {
    for (uint32_t b = 0; b < 8; ++b) {
      std::vector<uint8_t> image = good;
      image[at + byte] ^= static_cast<uint8_t>(1u << b);
      AmdAtomImage img;
      if (img.open(ConstByteView(image.data(), image.size())) != AtomError::None) continue;
      const AtomError e = read(img);
      CHECK(e == AtomError::None || e == AtomError::TableMalformed || e == AtomError::BadRevision || e == AtomError::TableMissing);
      ok += e == AtomError::None;
    }
  }
  CHECK(ok > 0);
  for (size_t len = 0x49; len < good.size(); len += 5) {
    AmdAtomImage img;
    if (img.open(ConstByteView(good.data(), len)) != AtomError::None) continue;
    const AtomError e = read(img);
    CHECK(e == AtomError::None || e == AtomError::TableMalformed || e == AtomError::TableMissing);
  }
}

void test_fuzz() {
  TableBytes d44 = dce(84 + 36);
  d44.u16(0x44, 84);
  d44.u16(0x46, 1);
  set_golden(d44, 84, 0x1000);
  auto dce_read = [](const AmdAtomImage& img) {
    AtomDceInfo d;
    const AtomError e = read_dce_info(img, &d);
    bool found = false;
    AtomSpreadSpectrum ss;
    const AtomError f = find_fw_display_ss(img, AtomFwSsSignal::Dp, &found, &ss);
    CHECK(f == AtomError::None || !found);
    return e;
  };
  fuzz_table(data::kdce_info, d44, 4, 4, dce_read);
  fuzz_table(data::kdce_info, dce(212), 4, 5, dce_read);
  auto integrated_read = [](const AmdAtomImage& img) {
    auto d = std::make_unique<AtomIntegratedDisplay>();
    const AtomError e = read_integrated_display(img, d.get());
    FakeBus bus;
    AtomHdmiChipRequest q;
    q.chip_caps = 0x8;
    q.integrated = d.get();
    q.tmds_clock_khz = 600000;
    CHECK(program_hdmi_ext_chip(bus, q) == AtomError::None && bus.ops.size() <= 3 * (kRetimerRegs + kRetimer6gRegs) + 3);
    return e;
  };
  fuzz_table(data::kintegratedsysteminfo, integrated_v11(), 1, 11, integrated_read);
  fuzz_table(data::kintegratedsysteminfo, integrated_v2(1), 2, 1, integrated_read);
  auto smu_read = [](const AmdAtomImage& img) {
    AtomSmuSpread s;
    return read_smu_spread(img, &s);
  };
  fuzz_table(data::ksmu_info, smu(3), 3, 3, smu_read);
}

}  // namespace

int main() {
  test_dce_41();
  test_dce_44_golden();
  test_dce_45();
  test_dce_errors();
  test_display_clocks();
  test_smu_spread();
  test_integrated_v11();
  test_integrated_v2();
  test_phy_tuning();
  test_integrated_camera_and_ids();
  test_integrated_errors();
  test_fw_display_ss();
  test_retimer_from_table();
  test_retimer_default();
  test_redriver_and_others();
  test_retimer_usable();
  test_hw_bus();
  test_fuzz();
  if (g_failed) {
    printf("AmdAtomDceInfoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomDceInfoTest: all passed\n");
  return 0;
}
