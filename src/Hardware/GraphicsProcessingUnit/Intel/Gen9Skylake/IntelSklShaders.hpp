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

// The shader compiler of a Gen9 device (docs/Hardware/DriverArchitecture.md 4.4; docs/Hardware/Intel/Gen9Skylake.md 1.2, 1.3, 11.6):
// the ExecutionUnitIsa unit's EU back end (hardware::intel_eu::IntelEuShaderBackend) for the device the identity names. This unit never
// encodes instructions itself.
//
//   - Generation Gen9 for every part of the family (Skylake, Broxton/Apollo Lake, Kaby Lake, Gemini Lake, Coffee Lake, Comet Lake: graphics
//     version 9 and 9.5 share the Gen9 encoding, ExecutionUnitIsa.md 1.2).
//   - The LP parts (Broxton, Gemini Lake) are named to the EU unit, which then applies what 11.6 says compilers must do there: no 32x32
//     integer multiply in one instruction (dword_multiply false) and the 64-bit operand restrictions (restricted_64bit). The big-core parts
//     have no platform of their own in the EU unit: the Gen9 defaults are theirs.
//   - The stepping of 1.2 in the EU unit's form ((letter - 'A') << 4 | digit); a platform without a stepping table (Coffee Lake, Comet Lake)
//     and a part past the table are production parts.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"

namespace hardware::intel_skl {

// The EU unit's encoding of a stepping of 1.2 (A0 = 0x00, B0 = 0x10, D1 = 0x31, I1 = 0x81, J0 = 0x90); None and Future are
// intel_eu::kSteppingProduction.
uint8_t eu_stepping(Stepping stepping);

// The EU device traits of the identity: Gen9, the platform for Broxton and Gemini Lake, the stepping. Empty for an identity that names no
// Gen9 platform (identify() never produced it).
[[nodiscard]] Optional<intel_eu::DeviceTraits> eu_device_traits(const IntelSklIdentity& identity);

}  // namespace hardware::intel_skl
