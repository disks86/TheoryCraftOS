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

// The generated display tables (Nv30DisplayTables.generated.hpp) against NV30NV40.TvEncoder.md and NV30NV40.I2cDevices.md: the
// values below are copied by hand from the documents, and the rules the documents state (the CH7006 PLL formula and PLLCAP rule, the
// SD mode refresh and clock limit, the family of each FSCI column, the fixed-point scales of the filter parameters) are checked over
// every row.
#include "FakeNv30Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30DisplayTables.generated.hpp"

using namespace hardware::nv_nv30;

namespace {

bool same(const char* a, const char* b) {
  while (*a != 0 && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

void sd_standards() {
  CHECK(kNv30TvSdStandards == 8);
  CHECK(same(kNv30TvSd[0].name, "PAL") && same(kNv30TvSd[4].name, "NTSC-M") && same(kNv30TvSd[7].name, "hd576i"));
  CHECK(static_cast<uint32_t>(Nv30TvSdStandard::NtscJ) == 5);
  // PAL: 720x576 at 50 Hz; registers 0x00-0x03 2a 09 8a cb, 0x0b 0x35, 0x20 0xd3, 0x22 0xd4, 0x3c 0x3e.
  const Nv30TvSdStandardRow& pal = kNv30TvSd[0];
  CHECK(pal.width == 720 && pal.height == 576 && pal.field_rate_mhz == 50000);
  CHECK(pal.image[0x00] == 0x2a && pal.image[0x01] == 0x09 && pal.image[0x02] == 0x8a && pal.image[0x03] == 0xcb);
  CHECK(pal.image[0x0b] == 0x35 && pal.image[0x20] == 0xd3 && pal.image[0x22] == 0xd4 && pal.image[0x3c] == 0x3e);
  // PAL-Nc 0x01 0xf6, NTSC-J 0x37 0xa4, PAL-M 0x34 0x40.
  CHECK(kNv30TvSd[3].image[0x01] == 0xf6 && kNv30TvSd[5].image[0x37] == 0xa4 && kNv30TvSd[1].image[0x34] == 0x40);
  CHECK(kNv30TvSd[1].width == 720 && kNv30TvSd[1].height == 480 && kNv30TvSd[1].field_rate_mhz == 59940);
  // The same in every standard: 0x07 0x18 (overridden per connector), 0x2a 0xff, 0x3e 0 (pulsed after the load).
  for (const Nv30TvSdStandardRow& s : kNv30TvSd) {
    CHECK(s.image[0x07] == 0x18 && s.image[0x2a] == 0xff && s.image[0x3e] == 0x00 && s.image[0x31] == 0xb4);
    // 50 Hz standards are 576 lines, 59.94 Hz ones 480.
    CHECK((s.field_rate_mhz == 50000 && s.height == 576) || (s.field_rate_mhz == 59940 && s.height == 480));
  }
  // The "*" rows: a register is marked exactly when two standards differ.
  for (uint32_t i = 0; i < 64; ++i) {
    bool differs = false;
    for (const Nv30TvSdStandardRow& s : kNv30TvSd) differs |= s.image[i] != kNv30TvSd[0].image[i];
    CHECK(differs == (((kNv30TvSdDifferMask >> i) & 1) != 0));
  }
  CHECK(((kNv30TvSdDifferMask >> 0x09) & 1) != 0 && ((kNv30TvSdDifferMask >> 0x07) & 1) == 0);
}

void hd_standards() {
  CHECK(kNv30TvHdStandards == 4 && kNv30CtvWords == 38);
  const Nv30TvHdStandardRow& p720 = kNv30TvHd[static_cast<uint32_t>(Nv30TvHdStandard::Hd720P)];
  CHECK(same(p720.name, "hd720p") && p720.clock_khz == 74250 && !p720.interlaced);
  CHECK(p720.h[0] == 1280 && p720.h[1] == 1349 && p720.h[2] == 1357 && p720.h[3] == 1650);
  CHECK(p720.v[0] == 720 && p720.v[3] == 750);
  CHECK(p720.ctv[0] == 0x01260394 && p720.ctv[14] == 0x00000fff && p720.ctv[30] == 0x810c0039 && p720.ctv[37] == 0);
  const Nv30TvHdStandardRow& i1080 = kNv30TvHd[3];
  CHECK(same(i1080.name, "hd1080i") && i1080.interlaced && i1080.h[3] == 2200 && i1080.v[3] == 1125);
  CHECK(i1080.ctv[1] == 0x044c0478 && i1080.ctv[22] == 0x01f70464 && i1080.ctv[34] == 0x3206004c);
  CHECK(kNv30TvHd[0].ctv[37] == 0x400 && kNv30TvHd[1].ctv[23] == 0x69 && kNv30TvHd[0].ctv[23] == 0x70);
  for (const Nv30TvHdStandardRow& s : kNv30TvHd) {
    // Each timing is ordered, and the shared words are the same in all four.
    CHECK(s.h[0] < s.h[1] && s.h[1] < s.h[2] && s.h[2] < s.h[3] && s.v[0] < s.v[1] && s.v[1] < s.v[2] && s.v[2] < s.v[3]);
    CHECK(s.ctv[26] == 0x002e001e && s.ctv[27] == 0x0258012c && s.ctv[28] == 0xa0aa04ec && s.ctv[33] == 0x600);
  }
}

void sd_modes() {
  CHECK(kNv30TvSdModes == 8);
  const Nv30TvSdModeRow& m320 = kNv30TvSdModeList[0];
  CHECK(same(m320.name, "320x200") && m320.double_scan && !m320.hsync_positive && !m320.vsync_positive && m320.h[3] == 560);
  const Nv30TvSdModeRow& m800 = kNv30TvSdModeList[6];
  CHECK(same(m800.name, "800x600") && !m800.double_scan && m800.hsync_positive && m800.vsync_positive);
  CHECK(m800.h[0] == 800 && m800.h[1] == 840 && m800.h[2] == 920 && m800.h[3] == 1040 && m800.v[3] == 618);
  CHECK(kNv30TvSdModeList[2].hsync_positive && kNv30TvSdModeList[2].double_scan);   // 400x300
  // The document's listing rule: every mode reaches a 50 Hz and a 59.94 Hz standard within the 70 MHz limit.
  for (const Nv30TvSdModeRow& m : kNv30TvSdModeList) {
    for (const Nv30TvSdStandardRow& s : kNv30TvSd) {
      uint64_t khz = uint64_t{s.field_rate_mhz} * m.h[3] / 1000 * m.v[3] / 1000;
      khz *= m.double_scan ? 2 : 1;
      CHECK(khz <= 70000);
    }
  }
}

void filter_params() {
  // H group 0: k1 = 64.311690 x 2^48 (truncated), ki3 = 0.000002 x 2^48, kr = 0.051285 x 2^32, ki3rf = -0.000000 x 2^8 = 0.
  CHECK(kNv30TvFilterParams[0][0][0] == 18102131444972928ll);
  CHECK(kNv30TvFilterParams[0][0][3] == 562949953ll);
  CHECK(kNv30TvFilterParams[0][0][4] == 220267397ll);
  CHECK(kNv30TvFilterParams[0][0][15] == 0);
  // Negative values truncate toward zero: H group 0 ki3r = -0.000001 x 2^32 = -4294.967296 -> -4294.
  CHECK(kNv30TvFilterParams[0][0][7] == -4294);
  // V group 3 krf = -17.296835 x 2^8 = -4427.989... -> -4427; ki3rf = 0.385491 x 2^8 = 98.68 -> 98.
  CHECK(kNv30TvFilterParams[1][3][12] == -4427 && kNv30TvFilterParams[1][3][15] == 98);
  // H group 3 ki3r is "-1.15823" in the document (fewer digits): -1.15823 x 2^32 = -4974559971.3 -> -4974559971.
  CHECK(kNv30TvFilterParams[0][3][7] == -4974559971ll);
  // The model's products stay within 64 bits for i <= 6: |P(k1)| < 2^63 needs |k1| + 6|ki| + 36|ki2| + 216|ki3| < 2^15.
  for (const auto& bank : kNv30TvFilterParams) {
    for (const auto& g : bank) {
      for (uint32_t t = 0; t < 16; t += 4) {
        const int64_t shift = t == 0 ? 48 : t == 4 ? 32 : t == 8 ? 24 : 8;
        __int128 sum = 0;
        const int64_t weight[4] = {1, 6, 36, 216};
        for (uint32_t k = 0; k < 4; ++k) sum += static_cast<__int128>(g[t + k] < 0 ? -g[t + k] : g[t + k]) * weight[k];
        CHECK(sum < (static_cast<__int128>(1) << (shift + 15)));
      }
    }
  }
}

void ch7006() {
  // Registers: DISPMODE 0x6a, FFILTER 0x32, POWER 0x0b, PLLM 0x41, PLLN 0x80, VERSION_ID 0x2a; no row for the unlisted 0x02/0x05.
  bool found_power = false, found_version = false;
  for (const Nv30Ch7006RegisterRow& r : kNv30Ch7006Registers) {
    CHECK(r.reg != 0x02 && r.reg != 0x05 && r.reg != 0x0c && r.reg < 0x40);
    found_power |= r.reg == 0x0e && r.reset == 0x0b && same(r.name, "POWER");
    found_version |= r.reg == 0x25 && r.reset == 0x2a;
  }
  CHECK(found_power && found_version && kNv30Ch7006Registers[0].reset == 0x6a && kNv30Ch7006Registers[1].reset == 0x32);
  CHECK(kNv30Ch7006Modes == 25);
  // Mode 0: 21000 kHz 512x384 840x500, PAL 5/4, mask 0x6, Linux 20, 13 (20999), PLLCAP 1, datasheet 0: 20, 13, 1, FSCI PAL 806,021,060
  // and PAL-Nc 651,209,077.
  const Nv30Ch7006ModeRow& m0 = kNv30Ch7006ModeList[0];
  CHECK(m0.clock_khz == 21000 && m0.width == 512 && m0.htotal == 840 && m0.vtotal == 500 && !m0.positive_sync);
  CHECK(m0.input_resolution == 0 && m0.scaling == 0 && m0.pal_family && m0.scale_mask == 0x6);
  CHECK(m0.n == 20 && m0.m == 13 && m0.pll_khz == 20999 && m0.pllcap == 1 && m0.datasheet_mode == 0);
  CHECK(m0.fsci_pal == 806021060u && m0.fsci_pal_nc == 651209077u && m0.fsci_ntsc == 0 && m0.fsci_pal_m == 0);
  // Mode 2 (NTSC 800x420): Linux 209, 148, PLLCAP 0 against the datasheet's 126, 89, 1; FSCI NTSC 763,363,328, PAL-M 762,524,466, PAL-60
  // 945,500,605.
  const Nv30Ch7006ModeRow& m2 = kNv30Ch7006ModeList[2];
  CHECK(m2.n == 209 && m2.m == 148 && m2.pllcap == 0 && m2.datasheet_n == 126 && m2.datasheet_m == 89 && m2.datasheet_pllcap == 1);
  CHECK(m2.fsci_ntsc == 763363328u && m2.fsci_pal_m == 762524466u && m2.fsci_pal == 945500605u && m2.fsci_pal_nc == 0);
  // The 720x576 PAL mode is sent as the 800x600 input (code 4) at 1/1; the last is 800x600 NTSC 7/10 (code 5).
  const Nv30Ch7006ModeRow& m19 = kNv30Ch7006ModeList[19];
  CHECK(m19.width == 720 && m19.height == 576 && m19.input_resolution == 4 && m19.scaling == 1 && m19.positive_sync && m19.scale_mask == 7);
  CHECK(kNv30Ch7006ModeList[24].scaling == 5 && kNv30Ch7006ModeList[24].fsci_ntsc == 428554851u);
  for (const Nv30Ch7006ModeRow& m : kNv30Ch7006ModeList) {
    // The PLL: 14318 x (N + 2) / (M + 2) kHz, within a kHz of the mode clock; N 0-649, M 0-314; PLLCAP 1 when N < 108.
    CHECK(14318u * (m.n + 2u) / (m.m + 2u) == m.pll_khz);
    CHECK(m.pll_khz + 1 >= m.clock_khz && m.pll_khz <= m.clock_khz + 1 && m.n <= 649 && m.m <= 314);
    CHECK(m.pllcap == (m.n < 108 ? 1 : 0));
    // The datasheet's pair gives the same clock to within a kHz.
    const uint32_t ds = 14318u * (m.datasheet_n + 2u) / (m.datasheet_m + 2u);
    CHECK(ds + 1 >= m.clock_khz && ds <= m.clock_khz + 1);
    // PAL-family modes have PAL and PAL-Nc increments only; NTSC-family modes NTSC, PAL-M and PAL-60.
    CHECK(m.pal_family ? (m.fsci_ntsc == 0 && m.fsci_pal_m == 0 && m.fsci_pal != 0 && m.fsci_pal_nc != 0)
                       : (m.fsci_ntsc != 0 && m.fsci_pal_m != 0 && m.fsci_pal != 0 && m.fsci_pal_nc == 0));
    // The PAL-M subcarrier is just below NTSC's, so its increment is too.
    CHECK(m.pal_family || m.fsci_pal_m < m.fsci_ntsc);
    CHECK(m.input_resolution <= 4 && m.scaling <= 5 && m.scale_mask != 0 && m.scale_mask <= 7);
  }
}

void sil164() {
  // Vendor 0x0001, device 0x0006, FREQ_MIN 25 MHz, FREQ_MAX 100 (165 MHz), CONTROL1 0x90, DUALLINK 0x80.
  uint8_t reset[16] = {};
  bool known[16] = {};
  for (const Nv30Sil164RegisterRow& r : kNv30Sil164Registers) {
    CHECK(r.reg < 16 && !known[r.reg]);
    if (r.reg < 16) {
      reset[r.reg] = r.reset;
      known[r.reg] = true;
    }
  }
  CHECK(known[0] && known[1] && reset[0] == 0x01 && reset[1] == 0x00 && reset[2] == 0x06 && reset[3] == 0x00);
  CHECK(reset[6] == 25 && reset[7] == 100 && reset[0x0a] == 0x90 && reset[0x0d] == 0x80);
  CHECK(same(kNv30Sil164Registers[1].name, "VENDOR_HI") && same(kNv30Sil164Registers[3].name, "DEVICE_HI"));
  // Registers whose reset is partly undefined have no row: 0x08, 0x09, 0x0b, 0x0c.
  CHECK(!known[0x08] && !known[0x09] && !known[0x0b] && !known[0x0c]);
}

}  // namespace

int main() {
  sd_standards();
  hd_standards();
  sd_modes();
  filter_params();
  ch7006();
  sil164();
  return nv30test::report("Nv30DisplayTablesTest");
}
