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

// The workaround rows of docs/Hardware/Intel/GuCHuC.md 16.2 that feed the ADS, and the workaround KLV list of 16.3 (GuCHuC/IntelUcWorkarounds):
// golden lists worked out by hand from the two tables for each platform's primary and media GT, the firmware version gates, the PSMI and
// multi-queue switches, the VF exclusions, and a list that does not fit.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWorkarounds.hpp"

using namespace hardware::intel_uc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

UcPlatform gt(UcPlatformId id, uint16_t graphics, uint16_t media, bool media_gt, uint8_t stepping = kSteppingUnknown) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media;
  p.media_gt = media_gt;
  p.graphics_stepping = stepping;
  p.media_stepping = stepping;
  return p;
}

std::vector<uint32_t> list(const UcPlatform& p, uint16_t major, uint16_t minor, UcWaKlvOptions options = {}) {
  uint32_t out[kUcWaKlvListMaxDwords] = {};
  uint32_t dwords = 99;
  if (!uc_build_workaround_klvs(p, UcVersion{major, minor, 0, 0}, options, ArrayView<uint32_t>(out, kUcWaKlvListMaxDwords), &dwords)) return {0xDEAD};
  return std::vector<uint32_t>(out, out + dwords);
}

void test_lists() {
  // Gen9: no row applies.
  CHECK(list(gt(UcPlatformId::Skylake, 900, 900, false), 70, 99).empty());
  // Tiger Lake: 16021333562 (12.00..12.74); 16026508708 (12.00..30.05) from 70.44.
  CHECK(list(gt(UcPlatformId::TigerLake, 1200, 1200, false), 70, 40) == std::vector<uint32_t>({0x90020000}));
  CHECK(list(gt(UcPlatformId::TigerLake, 1200, 1200, false), 70, 44) == std::vector<uint32_t>({0x90020000, 0x900B0000}));
  // Meteor Lake, both GTs.
  CHECK(list(gt(UcPlatformId::MeteorLake, 1270, 1300, false), 70, 44) == std::vector<uint32_t>({0x90020000, 0x900B0000}));
  CHECK(list(gt(UcPlatformId::MeteorLake, 1270, 1300, true), 70, 44) == std::vector<uint32_t>({0x90020000, 0x900B0000}));
  // Lunar Lake primary: 0x9005, 0x9007, 0x9008 {0xC40}, 0x9009, 0x900B, 0x900E (14025515070, 20.04, from 70.53).
  CHECK(list(gt(UcPlatformId::LunarLake, 2004, 2000, false), 70, 53) ==
        std::vector<uint32_t>({0x90050000, 0x90070000, 0x90080001, 0xC40, 0x90090000, 0x900B0000, 0x900E0000}));
  CHECK(list(gt(UcPlatformId::LunarLake, 2004, 2000, false), 70, 52) ==
        std::vector<uint32_t>({0x90050000, 0x90070000, 0x90080001, 0xC40, 0x90090000, 0x900B0000}));
  // Lunar Lake media: 0x9005 (media 20.00), 0x900B, 0x900E (media 13.01..30.00); with PSMI also 0x9004, before 0x900E.
  CHECK(list(gt(UcPlatformId::LunarLake, 2004, 2000, true), 70, 53) == std::vector<uint32_t>({0x90050000, 0x900B0000, 0x900E0000}));
  UcPlatform psmi = gt(UcPlatformId::LunarLake, 2004, 2000, true);
  psmi.psmi_enabled = true;
  CHECK(list(psmi, 70, 53) == std::vector<uint32_t>({0x90050000, 0x900B0000, 0x90040000, 0x900E0000}));
  // Battlemage primary (20.01, media 13.01): 0x9005, 0x9007, 0x9009, 0x900B; media GT: 0x900B, 0x900E.
  CHECK(list(gt(UcPlatformId::Battlemage, 2001, 1301, false), 70, 53) == std::vector<uint32_t>({0x90050000, 0x90070000, 0x90090000, 0x900B0000}));
  CHECK(list(gt(UcPlatformId::Battlemage, 2001, 1301, true), 70, 53) == std::vector<uint32_t>({0x900B0000, 0x900E0000}));
  // Panther Lake A0 primary: 0x900A, 0x9008, 0x9009, 0x900B, 0x900E; B0 drops 0x900A.
  CHECK(list(gt(UcPlatformId::PantherLake, 3000, 3000, false, kSteppingA0), 70, 73) ==
        std::vector<uint32_t>({0x900A0000, 0x90080001, 0xC40, 0x90090000, 0x900B0000, 0x900E0000}));
  CHECK(list(gt(UcPlatformId::PantherLake, 3000, 3000, false, kSteppingB0), 70, 73) ==
        std::vector<uint32_t>({0x90080001, 0xC40, 0x90090000, 0x900B0000, 0x900E0000}));
  // Panther Lake media: 0x900A (A0), 0x900B, 0x900C {0, 0xF} from 70.47, 0x900E from 70.53.
  CHECK(list(gt(UcPlatformId::PantherLake, 3000, 3000, true, kSteppingA0), 70, 47) ==
        std::vector<uint32_t>({0x900A0000, 0x900B0000, 0x900C0002, 0x0, 0xF}));
  CHECK(list(gt(UcPlatformId::PantherLake, 3000, 3000, true, kSteppingB0), 70, 53) ==
        std::vector<uint32_t>({0x900B0000, 0x900C0002, 0x0, 0xF, 0x900E0000}));
  CHECK(list(gt(UcPlatformId::PantherLake, 3000, 3000, true, kSteppingB0), 70, 46) == std::vector<uint32_t>({0x900B0000}));
  // Graphics 35.10 (Nova Lake-P): 0x900F from 70.62, 0x9010 from 70.69, 0x9011 from 70.73; 35.10 A0 also 0x900E. Not 0x9010 on Nova Lake-S.
  CHECK(list(gt(UcPlatformId::NovaLakeP, 3510, 3500, false, kSteppingB0), 70, 73) == std::vector<uint32_t>({0x900F0000, 0x90100000, 0x90110000}));
  CHECK(list(gt(UcPlatformId::NovaLakeP, 3510, 3500, false, kSteppingA0), 70, 73) ==
        std::vector<uint32_t>({0x900E0000, 0x900F0000, 0x90100000, 0x90110000}));
  CHECK(list(gt(UcPlatformId::NovaLakeS, 3510, 3500, false, kSteppingB0), 70, 73) == std::vector<uint32_t>({0x900F0000, 0x90110000}));
  CHECK(list(gt(UcPlatformId::NovaLakeP, 3510, 3500, false, kSteppingB0), 70, 61).empty());
  // Media 35.00: 0x900E (14025515070) and 0x9010 (16029897822).
  CHECK(list(gt(UcPlatformId::NovaLakeP, 3510, 3500, true), 70, 69) == std::vector<uint32_t>({0x900E0000, 0x90100000}));
  // Media 35.03: 0x900F (22022079272).
  CHECK(list(gt(UcPlatformId::NovaLakeP, 3510, 3503, true), 70, 69) == std::vector<uint32_t>({0x900F0000}));
}

void test_multi_queue() {
  UcWaKlvOptions off;
  off.multi_queue_disabled = true;
  const UcPlatform primary = gt(UcPlatformId::NovaLakeP, 3510, 3500, false, kSteppingB0);
  CHECK(list(primary, 70, 66, off) == std::vector<uint32_t>({0x900F0000, 0x50010001, 1}));
  CHECK(list(primary, 70, 65, off) == std::vector<uint32_t>({0x900F0000}));
  CHECK(list(gt(UcPlatformId::NovaLakeP, 3510, 3500, true), 70, 66, off) == std::vector<uint32_t>({0x900E0000}));   // primary GT only
}

void test_predicates() {
  CHECK(uc_wa_1607983814(gt(UcPlatformId::TigerLake, 1200, 1200, false)));
  CHECK(uc_wa_1607983814(gt(UcPlatformId::Dg1, 1210, 1210, false)));
  CHECK(!uc_wa_1607983814(gt(UcPlatformId::Dg2, 1255, 1255, false)));
  CHECK(!uc_wants_ring_idledly(gt(UcPlatformId::MeteorLake, 1270, 1300, false)));
  CHECK(!uc_wants_ring_idledly(gt(UcPlatformId::MeteorLake, 1270, 1300, true)));
  CHECK(uc_wants_ring_idledly(gt(UcPlatformId::Battlemage, 2001, 1301, true)));
  UcPlatform vf = gt(UcPlatformId::NovaLakeP, 3510, 3500, false);
  CHECK(uc_wa_14025941587(vf) && !uc_wa_16023105232(vf));
  vf.virtual_function = true;
  CHECK(!uc_wa_14025941587(vf) && !uc_wants_ring_idledly(vf));
  // 22019338487: media 20.00 always; graphics 20.01 and media 30.00 A0..B0 not on a VF.
  UcPlatform lnl_media = gt(UcPlatformId::LunarLake, 2004, 2000, true);
  CHECK(uc_wa_22019338487(lnl_media));
  lnl_media.virtual_function = true;
  CHECK(uc_wa_22019338487(lnl_media));
  UcPlatform bmg = gt(UcPlatformId::Battlemage, 2001, 1301, false);
  CHECK(uc_wa_22019338487(bmg));
  bmg.virtual_function = true;
  CHECK(!uc_wa_22019338487(bmg));
  CHECK(uc_wa_22019338487(gt(UcPlatformId::PantherLake, 3000, 3000, true, kSteppingA0)));
  CHECK(!uc_wa_22019338487(gt(UcPlatformId::PantherLake, 3000, 3000, true, kSteppingB0)));
  UcPlatform g21 = gt(UcPlatformId::Battlemage, 2001, 1301, true);
  CHECK(!uc_wa_14022085890(g21));
  g21.bmg_g21 = true;
  CHECK(uc_wa_14022085890(g21));   // device-level: both GTs
  CHECK(uc_wa_14019159160(gt(UcPlatformId::ArrowLake, 1274, 1300, false)) && !uc_wa_14019159160(gt(UcPlatformId::LunarLake, 2004, 2000, false)));
  // PSMI rows need the switch.
  CHECK(!uc_wa_14020001231(gt(UcPlatformId::LunarLake, 2004, 2000, false)));
}

void test_too_small() {
  const UcPlatform lnl = gt(UcPlatformId::LunarLake, 2004, 2000, false);
  uint32_t out[6] = {};
  uint32_t dwords = 99;
  CHECK(!uc_build_workaround_klvs(lnl, UcVersion{70, 53, 0, 0}, UcWaKlvOptions{}, ArrayView<uint32_t>(out, 6), &dwords));
  CHECK(dwords == 0);
  uint32_t exact[7] = {};
  CHECK(uc_build_workaround_klvs(lnl, UcVersion{70, 53, 0, 0}, UcWaKlvOptions{}, ArrayView<uint32_t>(exact, 7), &dwords));
  CHECK(dwords == 7 && exact[6] == 0x900E0000);
  CHECK(uc_build_workaround_klvs(gt(UcPlatformId::Skylake, 900, 900, false), UcVersion{70, 0, 0, 0}, UcWaKlvOptions{}, ArrayView<uint32_t>(), &dwords));
  CHECK(dwords == 0);
}

}  // namespace

int main() {
  test_lists();
  test_multi_queue();
  test_predicates();
  test_too_small();
  if (g_failed) {
    printf("IntelUcWorkaroundTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcWorkaroundTest: all passed\n");
  return 0;
}
