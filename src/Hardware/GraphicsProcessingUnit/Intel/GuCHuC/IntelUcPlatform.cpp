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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"

namespace hardware::intel_uc {

namespace {
// Does a row of the given kind look at this GT? (A platform without a standalone media GT has one GT that both kinds of row look at.)
bool graphics_row_applies(const UcPlatform& p) { return !p.media_gt; }
bool media_row_applies(const UcPlatform& p) { return p.media_gt || !uc_has_standalone_media(p); }
}  // namespace

bool uc_graphics_in(const UcPlatform& p, uint16_t first, uint16_t last) {
  return graphics_row_applies(p) && p.graphics_ip >= first && p.graphics_ip <= last;
}
bool uc_media_in(const UcPlatform& p, uint16_t first, uint16_t last) { return media_row_applies(p) && p.media_ip >= first && p.media_ip <= last; }
bool uc_graphics_stepping_in(const UcPlatform& p, uint16_t ip, uint8_t first, uint8_t before) {
  return uc_graphics_in(p, ip, ip) && p.graphics_stepping >= first && p.graphics_stepping < before;
}
bool uc_media_stepping_in(const UcPlatform& p, uint16_t ip, uint8_t first, uint8_t before) {
  return uc_media_in(p, ip, ip) && p.media_stepping >= first && p.media_stepping < before;
}

// 16.2: graphics 12.00..12.50; 7.3 adds Gen11 (i915: "Gen11 up to, not including, 12.55").
bool uc_wa_22012773006(const UcPlatform& p) { return uc_graphics_in(p, 1100, 1250); }
bool uc_wa_14014475959(const UcPlatform& p) { return p.platform == UcPlatformId::Dg2; }
bool uc_wa_22011391025(const UcPlatform& p) { return p.platform == UcPlatformId::Dg2; }
bool uc_wa_22012727170(const UcPlatform& p) { return p.platform == UcPlatformId::Dg2 && p.dg2_g11; }
bool uc_wa_18020744125(const UcPlatform& p) { return p.platform == UcPlatformId::Pvc; }
bool uc_wa_14018913170(const UcPlatform& p) {
  return uc_graphics_in(p, 1270, 1274) || uc_media_in(p, 1300, 1300) || p.platform == UcPlatformId::Dg2;
}
bool uc_wa_16023683509(const UcPlatform& p) {
  return p.psmi_enabled && (uc_media_in(p, 2000, 2000) || uc_media_stepping_in(p, 3000, kSteppingA0, kSteppingB0));
}
bool uc_wa_14025883347(const UcPlatform& p) { return uc_media_in(p, 1301, 3500) || uc_graphics_in(p, 2004, 3005); }
bool uc_wa_14025515070(const UcPlatform& p) {
  return uc_graphics_in(p, 2004, 2004) || uc_graphics_in(p, 3000, 3001) || uc_graphics_in(p, 3003, 3005) ||
         uc_graphics_stepping_in(p, 3510, kSteppingA0, kSteppingB0) || uc_media_in(p, 1301, 3000) || uc_media_in(p, 3002, 3002) ||
         uc_media_in(p, 3500, 3500);
}
bool uc_wa_22016122933(const UcPlatform& p) { return p.media_gt && p.media_ip == 1300; }
// "Tested on the primary GT, so it applies to the media GT's GSC load": the graphics IP decides whichever GT asks.
bool uc_wa_14018094691(const UcPlatform& p) { return (p.graphics_ip >= 2001 && p.graphics_ip <= 2002) || p.graphics_ip == 2004; }
bool uc_wa_14015076503(const UcPlatform& p) { return uc_media_in(p, 1300, 1300); }

}  // namespace hardware::intel_uc
