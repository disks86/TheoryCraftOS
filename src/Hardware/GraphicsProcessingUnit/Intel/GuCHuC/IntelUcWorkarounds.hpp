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

// The workaround rows of docs/Hardware/Intel/GuCHuC.md 16.2 that the ADS needs (the KLV rows and the save/restore rows; the boot-flag,
// reset and GSC rows are in IntelUcPlatform.hpp), and the workaround KLV list of 16.3 that goes into the ADS (8.4).
//
// Policy (as in IntelUcPlatform.hpp): xe's list on every platform. The two KLVs only i915 sends (0x9001 serialized RA mode and 0x9006 avoid
// GFX clear while active, Wa_14019159160 on graphics 12.70..12.74) and i915's extra firmware gate on 0x9002 are therefore not used; the
// predicate for Wa_14019159160 is still here for the boot flag i915 sets from it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

bool uc_wa_1607983814(const UcPlatform& p);    // LNCFCMOCS in the render save/restore list
bool uc_wa_16021333562(const UcPlatform& p);   // KLV 0x9002
bool uc_wa_18024947630(const UcPlatform& p);   // KLV 0x9005
bool uc_wa_16022287689(const UcPlatform& p);   // KLV 0x9007
bool uc_wa_14022866841(const UcPlatform& p);   // KLV 0x900A
bool uc_wa_13011645652(const UcPlatform& p);   // KLV 0x9008
bool uc_wa_14022293748(const UcPlatform& p);   // KLV 0x9009 (with 22019794406: the same rows)
bool uc_wa_22019794406(const UcPlatform& p);
bool uc_wa_16026508708(const UcPlatform& p);   // KLV 0x900B
bool uc_wa_16026007364(const UcPlatform& p);   // KLV 0x900C
bool uc_wa_14020001231(const UcPlatform& p);   // KLV 0x9004 (PSMI only)
bool uc_wa_22022079272(const UcPlatform& p);   // KLV 0x900F
bool uc_wa_16029897822(const UcPlatform& p);   // KLV 0x9010
bool uc_wa_16030224309(const UcPlatform& p);   // KLV 0x9011
bool uc_wa_16023105232(const UcPlatform& p);   // RING_IDLEDLY in the save/restore list
bool uc_wa_14025941587(const UcPlatform& p);   // RING_IDLEDLY in the save/restore list (not on a VF)
bool uc_wa_22019338487(const UcPlatform& p);   // SLPC frequency caps (15.1)
bool uc_wa_14022085890(const UcPlatform& p);   // SLPC 1200 MHz minimum (15.1), Battlemage G21
bool uc_wa_14019159160(const UcPlatform& p);   // i915 only: render/compute switch-out boot flag, KLVs 0x9001 and 0x9006 (not used: policy)

// RING_IDLEDLY belongs in the save/restore lists.
inline bool uc_wants_ring_idledly(const UcPlatform& p) { return uc_wa_16023105232(p) || uc_wa_14025941587(p); }

struct UcWaKlvOptions {
  bool multi_queue_disabled = false;   // the administrator turned multi-queue off (KLV 0x5001 on the primary GT)
};

// The ADS workaround list holds at most one page.
inline constexpr uint32_t kUcWaKlvListMaxDwords = 4096 / 4;

// Writes the workaround KLV list of 16.3 for this GT and GuC release into `out`: header `(key << 16) | length` then the values, in the
// table's order. `*dwords` is the length written (0: no list; the ADS then gets no address). False when `out` is too small (nothing
// meaningful is left in it).
[[nodiscard]] bool uc_build_workaround_klvs(const UcPlatform& p, const UcVersion& guc_release, const UcWaKlvOptions& options, ArrayView<uint32_t> out,
                                            uint32_t* dwords);

}  // namespace hardware::intel_uc
