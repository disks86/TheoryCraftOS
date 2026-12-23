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

// Host test of the SOR arithmetic and tables (Tegra.md 12.11, 16, Tegra.Tables.md): the generated production settings and drive tables against literal
// rows of the document, the row choice, the head timing words, pixel depth, the HDMI 2.0 threshold, MAX_AC_PACKET, the audio pairs, the DP link choice,
// rates and AUX intervals (the corrected ones of 16), and the transfer unit with the downstream watermark, worked out by hand for 1080p60 on four HBR
// lanes (an exact fit at TU 56), 1280x1024 on four RBR lanes (the zero-fraction case), the watermark caps and the impossible modes.
//
// Run: tests/run_host_tests.sh NvTegraSorMathTest
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSorMath.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Soc = NvTegraSoc;

NvTegraMode mode(uint32_t khz, uint32_t hd, uint32_t hss, uint32_t hse, uint32_t ht, uint32_t vd, uint32_t vss, uint32_t vse, uint32_t vt) {
  NvTegraMode m;
  m.clock_khz = khz;
  m.hdisplay = hd;
  m.hsync_start = hss;
  m.hsync_end = hse;
  m.htotal = ht;
  m.vdisplay = vd;
  m.vsync_start = vss;
  m.vsync_end = vse;
  m.vtotal = vt;
  return m;
}
NvTegraMode mode_1080p() { return mode(148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125); }

void test_tables() {
  // Literal rows of Tegra.Tables.md.
  CHECK(tables::kTegra210SorHdmiSettings[3].max_pixel_hz == 300000000 && tables::kTegra210SorHdmiSettings[3].bg_vref_level == 0x0a &&
        tables::kTegra210SorHdmiSettings[3].drive_current[1] == 0x3f && tables::kTegra210SorHdmiSettings[3].preemphasis[1] == 0x17);
  CHECK(tables::kTegra186SorHdmiSettings[0].filter == 0x05 && tables::kTegra186SorHdmiSettings[0].sparepll == 0x54 &&
        tables::kTegra186SorHdmiSettings[2].drive_current[3] == 0x37 && tables::kTegra194SorHdmiSettings[4].tmds_termadj == 0x0c &&
        tables::kTegra194SorHdmiSettings[4].tx_pu == 0x60);
  CHECK(tables::kTegra124SorVoltageSwing[0][0][0] == 0x13 && tables::kTegra124SorVoltageSwing[1][2][1] == 0x2f && tables::kTegra124SorVoltageSwing[3][3][0] == 0x32);
  CHECK(tables::kTegra124SorPreEmphasis[0][0][3] == 0x25 && tables::kTegra124SorPreEmphasis[0][2][1] == 0x14);
  CHECK(tables::kTegra132SorPreEmphasis[0][0][1] == 0x08 && tables::kTegra132SorPreEmphasis[0][1][0] == 0x01);
  CHECK(tables::kTegra124SorPostCursor[1][3][0] == 0x05 && tables::kTegra124SorPostCursor[2][1][2] == 0x0b);
  CHECK(tables::kTegra124SorTxPu[0][0][3] == 0x60 && tables::kTegra124SorTxPu[0][1][1] == 0x40);
  CHECK(tables::kTegra186SorVoltageSwing[0][0][3] == 0x28);
  // Row choice: the first row whose limit is >= the clock; none above 600 MHz; no HDMI SOR before Tegra210.
  CHECK(sor_hdmi_settings(Soc::Tegra210, 54'000'000) == &tables::kTegra210SorHdmiSettings[0]);
  CHECK(sor_hdmi_settings(Soc::Tegra210, 54'000'001) == &tables::kTegra210SorHdmiSettings[1]);
  CHECK(sor_hdmi_settings(Soc::Tegra186, 148'500'000) == &tables::kTegra186SorHdmiSettings[2]);
  CHECK(sor_hdmi_settings(Soc::Tegra194, 594'000'000) == &tables::kTegra194SorHdmiSettings[4]);
  CHECK(sor_hdmi_settings(Soc::Tegra194, 600'000'001) == nullptr && sor_hdmi_settings(Soc::Tegra124, 148'500'000) == nullptr);
  // Drive tables by chip.
  CHECK(!sor_drive_tables(Soc::Tegra30).has_value() && !sor_drive_tables(Soc::Tegra234).has_value());
  const NvTegraSorDriveTables t124 = sor_drive_tables(Soc::Tegra124).value();
  CHECK(t124.swing == &tables::kTegra124SorVoltageSwing && t124.pre_emphasis == &tables::kTegra124SorPreEmphasis && t124.post_cursor == &tables::kTegra124SorPostCursor &&
        t124.tx_pu == &tables::kTegra124SorTxPu);
  CHECK(sor_drive_tables(Soc::Tegra132).value().pre_emphasis == &tables::kTegra132SorPreEmphasis &&
        sor_drive_tables(Soc::Tegra132).value().swing == &tables::kTegra124SorVoltageSwing);
  CHECK(sor_drive_tables(Soc::Tegra210).value().swing == &tables::kTegra124SorVoltageSwing);
  const NvTegraSorDriveTables t194 = sor_drive_tables(Soc::Tegra194).value();
  CHECK(t194.swing == &tables::kTegra186SorVoltageSwing && t194.pre_emphasis == &tables::kTegra186SorPreEmphasis && t194.post_cursor == &tables::kTegra124SorPostCursor);
  NvTegraSorLaneDrive d = sor_lane_drive(t124, 0, 3, 0);   // swing 0, pre-emphasis 3, post cursor 0
  CHECK(d.swing == 0x28 && d.pre_emphasis == 0x25 && d.tx_pu == 0x60 && d.post_cursor == tables::kTegra124SorPostCursor[0][0][3]);
  d = sor_lane_drive(t124, 4, 0, 0);
  CHECK(d.swing == 0 && d.pre_emphasis == 0 && d.tx_pu == 0);
}

void test_head_and_hdmi() {
  namespace st1 = sor_reg::SOR_STATE1_;
  CHECK(sor_pixel_depth(6) == st1::SOR_STATE_ASY_PIXELDEPTH_BPP_18_444 && sor_pixel_depth(8) == st1::SOR_STATE_ASY_PIXELDEPTH_BPP_24_444 &&
        sor_pixel_depth(10) == st1::SOR_STATE_ASY_PIXELDEPTH_BPP_30_444 && sor_pixel_depth(12) == st1::SOR_STATE_ASY_PIXELDEPTH_BPP_36_444 &&
        sor_pixel_depth(16) == st1::SOR_STATE_ASY_PIXELDEPTH_BPP_48_444 && sor_pixel_depth(7) == st1::SOR_STATE_ASY_PIXELDEPTH_BPP_24_444);
  CHECK(st1::SOR_STATE_ASY_PIXELDEPTH_BPP_24_444 == 0xa0000);
  // 1080p: sync end 4/43, blank end 40/191, blank start 1120/2111.
  const NvTegraSorHeadTiming t = sor_head_timing(mode_1080p()).value();
  CHECK(t.state1 == 0x04650898 && t.state2 == 0x0004002B && t.state3 == 0x002800BF && t.state4 == 0x0460083F && t.state5 == 0x001);
  NvTegraMode bad = mode_1080p();
  bad.hsync_end = bad.hsync_start;   // no sync width
  CHECK(!sor_head_timing(bad).has_value());
  // HDMI 2.0 from 340 MHz.
  NvTegraSorHdmiLink l = sor_hdmi_link(339'999'999);
  CHECK(l.link_speed == 0x28 && l.link_rate_code == 10 && l.sor_clock_hz == 339'999'999 && !l.scrambling);
  l = sor_hdmi_link(594'000'000);
  CHECK(l.link_speed == 0x50 && l.link_rate_code == 20 && l.sor_clock_hz == 297'000'000 && l.scrambling);
  // MAX_AC_PACKET: 1080p blanking 280: (280 - 74) / 32 = 6; short blanking 0; capped at 31.
  CHECK(sor_hdmi_max_ac_packet(mode_1080p()) == 6);
  CHECK(sor_hdmi_max_ac_packet(mode(25000, 640, 650, 680, 700, 480, 490, 492, 525)) == 0);
  CHECK(sor_hdmi_max_ac_packet(mode(25000, 640, 650, 680, 3000, 480, 490, 492, 525)) == 31);
  // Audio pairs: 48 kHz (128 x 48 = 6144), 44.1 kHz (5644 after integer division), 0.
  NvTegraSorAudioPair p[kSorAudioPairs];
  sor_audio_pairs(48000, p);
  CHECK(p[0].nval == 4096 && p[0].aval == 16000 && p[1].nval == 4704 && p[1].aval == 20000 && p[2].nval == 9408 && p[3].nval == 18816 &&
        p[3].aval == 20000 && p[4].nval == 6144 && p[4].aval == 24000 && p[5].nval == 12288 && p[5].aval == 48000 && p[6].nval == 24576 && p[6].aval == 96000);
  sor_audio_pairs(44100, p);
  CHECK(p[0].aval == 17417 && p[4].aval == 26126 && p[1].aval == 20000 && p[2].aval == 20000);
  sor_audio_pairs(0, p);
  CHECK(p[0].aval == 0 && p[6].aval == 0 && p[1].aval == 20000);
}

void test_link() {
  CHECK(dp_bandwidth_code(162000) == 0x06 && dp_bandwidth_code(270000) == 0x0a && dp_bandwidth_code(540000) == 0x14 && dp_bandwidth_code(810000) == 0 &&
        dp_bandwidth_code(216000) == 0);
  CHECK(dp_load_adjust(162000) == 3 && dp_load_adjust(270000) == 4 && dp_load_adjust(540000) == 6 && dp_load_adjust(1) == 0);
  CHECK(dp_lower_rate(540000).value() == 270000 && dp_lower_rate(270000).value() == 162000 && !dp_lower_rate(162000).has_value() &&
        !dp_lower_rate(810000).has_value());
  CHECK(dp_rate_supported(270000) && !dp_rate_supported(243000) && !dp_rate_supported(810000));
  // 1080p, 8 bpc: 3 564 000 needed; one lane at 5.4 Gbps (4 320 000) when allowed, else two at 2.7.
  Optional<NvTegraDpLink> l = dp_choose_link(148500, 8, 4, 540000);
  CHECK(l.has_value() && l.value().lanes == 1 && l.value().rate_khz == 540000);
  l = dp_choose_link(148500, 8, 4, 270000);
  CHECK(l.has_value() && l.value().lanes == 2 && l.value().rate_khz == 270000);
  l = dp_choose_link(148500, 8, 1, 270000);
  CHECK(!l.has_value());
  l = dp_choose_link(594000, 8, 4, 540000);   // 4K60: four lanes at 5.4
  CHECK(l.has_value() && l.value().lanes == 4 && l.value().rate_khz == 540000);
  CHECK(!dp_choose_link(594000, 8, 2, 540000).has_value() && !dp_choose_link(0, 8, 4, 540000).has_value());
  l = dp_choose_link(148500, 6, 2, 162000);   // 6 bpc: 2 673 000 <= 2 x 1 296 000? no; refused at RBR on two lanes
  CHECK(!l.has_value());
  l = dp_choose_link(148500, 6, 4, 162000);
  CHECK(l.has_value() && l.value().lanes == 4 && l.value().rate_khz == 162000);
  // AUX read intervals, corrected (16).
  CHECK(dp_aux_read_interval_us(0, 0x12, true) == 100 && dp_aux_read_interval_us(2, 0x12, true) == 8000 && dp_aux_read_interval_us(2, 0x14, true) == 100);
  CHECK(dp_aux_read_interval_us(0, 0x12, false) == 400 && dp_aux_read_interval_us(3, 0x14, false) == 12000 && dp_aux_read_interval_us(9, 0x11, false) == 16000);
}

void test_transfer_unit() {
  // 1080p60, 24 bpp, four HBR lanes, enhanced framing: ratio 41250; TU 64 (error -544 440), 63 (-66 310), 61 (-20 940), then 56 fits exactly
  // (active 2 310 000 = 23 symbols and 1/10).
  Optional<NvTegraDpTu> tu = dp_transfer_unit(mode_1080p(), 24, 4, 270000, true);
  CHECK(tu.has_value());
  const NvTegraDpTu& a = tu.value();
  CHECK(a.tu_size == 56 && a.active_count == 23 && a.active_frac == 10 && !a.active_polarity && a.error == 0);
  // Watermark: 41250 x 56 x 58750 / 100000 = 1 357 125, / 100000 = 13, + 24 / 4 - 1 = 18.
  CHECK(a.watermark == 18 && !a.watermark_clamped);
  // hblank (273 x 270 / 148.5 = 496) - 3 - 3; vblank (1895 x 270 / 148.5 = 3445) - 13.
  CHECK(a.hblank_symbols == 490 && a.vblank_symbols == 3432);
  const NvTegraDpTuWords w = dp_tu_words(a);
  CHECK(w.linkctl_tu == 0xE0 && w.config0 == 0x840A1712 && w.hblank == 490 && w.vblank == 3432);
  // Without enhanced framing hblank is 3 more.
  CHECK(dp_transfer_unit(mode_1080p(), 24, 4, 270000, false).value().hblank_symbols == 493);

  // 1280x1024@60 (108 MHz), 24 bpp, four RBR lanes: ratio exactly 0.5, TU 64 with no fraction: count 32 - 1, frac 1 (step 4).
  const NvTegraMode sxga = mode(108000, 1280, 1328, 1440, 1688, 1024, 1025, 1028, 1066);
  tu = dp_transfer_unit(sxga, 24, 4, 162000, true);
  CHECK(tu.has_value() && tu.value().tu_size == 64 && tu.value().active_count == 31 && tu.value().active_frac == 1 && !tu.value().active_polarity);
  // Watermark: 50000 x 64 x 50000 / 100000 / 100000 = 16, + 5.
  CHECK(tu.value().watermark == 21 && !tu.value().watermark_clamped);
  CHECK((dp_tu_words(tu.value()).config0 & 0x3F) == 21 && (dp_tu_words(tu.value()).config0 & 0x1000000) == 0);

  // A line too short for the watermark: capped at hdisplay x bpp / (8 x lanes) = 25 x 18 / 32 = 14, and marked clamped.
  tu = dp_transfer_unit(mode(14850, 25, 40, 50, 300, 10, 12, 14, 20), 18, 4, 270000, false);
  CHECK(tu.has_value() && tu.value().watermark <= 14 && (tu.value().watermark == 14) == tu.value().watermark_clamped);
  // 48 bpp at a high ratio: the cap of 30 holds.
  tu = dp_transfer_unit(mode(178000, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125), 48, 4, 270000, false);
  CHECK(tu.has_value() && tu.value().watermark <= 30);

  // Impossible: 4K60 at 24 bpp on one RBR lane; malformed inputs.
  CHECK(!dp_transfer_unit(mode(594000, 3840, 4016, 4104, 4400, 2160, 2168, 2178, 2250), 24, 1, 162000, false).has_value());
  CHECK(!dp_transfer_unit(mode_1080p(), 0, 4, 270000, false).has_value() && !dp_transfer_unit(mode_1080p(), 24, 0, 270000, false).has_value() &&
        !dp_transfer_unit(mode_1080p(), 24, 4, 0, false).has_value());
  NvTegraMode zero = mode_1080p();
  zero.clock_khz = 0;
  CHECK(!dp_transfer_unit(zero, 24, 4, 270000, false).has_value());
  // Every TU found for a sweep of clocks keeps its fields in their registers' ranges.
  for (uint32_t khz = 25000; khz <= 600000; khz += 4999) {
    const Optional<NvTegraDpTu> s = dp_transfer_unit(mode(khz, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125), 24, 4, 540000, true);
    if (!s.has_value()) continue;
    CHECK(s.value().tu_size >= 32 && s.value().tu_size <= 64 && s.value().active_count < 64 && s.value().active_frac >= 1 && s.value().active_frac <= 15 &&
          s.value().watermark <= 30);
  }
}

}  // namespace

int main() {
  test_tables();
  test_head_and_hdmi();
  test_link();
  test_transfer_unit();
  if (g_failed) {
    printf("NvTegraSorMathTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraSorMathTest: all passed\n");
  return 0;
}
