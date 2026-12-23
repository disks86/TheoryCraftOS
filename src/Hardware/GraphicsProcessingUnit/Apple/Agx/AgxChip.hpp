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

// The AGX chips of Agx.md 1.1: which SoC a devicetree compatible names, the chip classes user space selects behaviour by, and the
// product name. The per-chip constants the firmware needs are in AgxChipConfig.hpp (generated).
#pragma once
#include <stdint.h>
#include "AgxChipConfig.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/StringView.hpp"

namespace hardware::agx {

struct ChipInfo {
  Soc soc;
  uint16_t chip_id;                 // BCD SoC number, as GET_PARAMS reports it (0x8103)
  const char* soc_name;             // "T8103"
  const char* mainline_compatible;  // the most specific mainline compatible (apple,agx-g13g ...)
  const char* asahi_compatible;     // the Asahi device trees' per-SoC compatible (apple,agx-t8103 ...)
};

inline constexpr ChipInfo kChips[kSocCount] = {
    {Soc::T8103, 0x8103, "T8103", "apple,agx-g13g", "apple,agx-t8103"},
    {Soc::T8112, 0x8112, "T8112", "apple,agx-g14g", "apple,agx-t8112"},
    {Soc::T6000, 0x6000, "T6000", "apple,agx-g13s", "apple,agx-t6000"},
    {Soc::T6001, 0x6001, "T6001", "apple,agx-g13c", "apple,agx-t6001"},
    {Soc::T6002, 0x6002, "T6002", "apple,agx-g13d", "apple,agx-t6002"},
    {Soc::T6020, 0x6020, "T6020", "apple,agx-g14s", "apple,agx-t6020"},
    {Soc::T6021, 0x6021, "T6021", "apple,agx-g14c", "apple,agx-t6021"},
    {Soc::T6022, 0x6022, "T6022", "apple,agx-g14d", "apple,agx-t6022"},
};

inline constexpr const ChipInfo& chip_info(Soc soc) { return kChips[static_cast<uint8_t>(soc)]; }

// The SoC one compatible string names, or nothing. Both spellings are accepted; the generic `apple,agx-g13s` and `apple,agx-g14s` that the
// Max and Ultra nodes also list name the Pro: a caller walks a node's list most specific first and takes the first match (chip_for_compatibles).
[[nodiscard]] bool chip_for_compatible(StringView compatible, Soc* out);
// The first entry of `compatibles` (most specific first) that names a chip.
[[nodiscard]] bool chip_for_compatibles(const StringView* compatibles, uint32_t count, Soc* out);

enum class ChipClass : uint8_t { G13G, G13X, G14G, G14X };
constexpr ChipClass chip_class(uint32_t generation, uint32_t clusters) {
  return generation == 13 ? (clusters > 1 ? ChipClass::G13X : ChipClass::G13G) : (clusters > 1 ? ChipClass::G14X : ChipClass::G14G);
}
// Generation 13 with several clusters, or several dies: selects the coherent atomic encoding (Agx.md 1.1, 11.9).
constexpr bool needs_g13x_coherency(uint32_t generation, uint32_t clusters, uint32_t dies) { return (generation == 13 && clusters > 1) || dies > 1; }

// "Apple M1 Pro (G13S C1)": M<generation - 12>, the suffix of the variant, then the generation, variant and revision (revision code + 0xA0 in
// hex, so 0x21 prints C1). False if the name does not fit (it always does in 64 characters).
[[nodiscard]] bool product_name(uint32_t generation, char variant, uint32_t revision_code, FixedString<64>* out);

}  // namespace hardware::agx
