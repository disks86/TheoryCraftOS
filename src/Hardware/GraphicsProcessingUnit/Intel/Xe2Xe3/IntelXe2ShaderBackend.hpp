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

// The shader compiler of an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 11.6, 1.6; DriverArchitecture.md 4.4): the wave 1 Intel EU
// unit's IntelEuShaderBackend (docs/Hardware/Intel/ExecutionUnitIsa.md) for the generation and stepping of the device that was read.
// The family unit never encodes instructions itself.
//
//   - Generation: from the graphics IP version read from GMD_ID (1.3), not from the platform: 20.xx Xe2, 30.xx Xe3, 35.xx Xe3P.
//   - Platform: the EU unit's platform of the same parts, for its per-device workarounds (Lunar Lake, Battlemage, Panther Lake,
//     Wildcat Lake; Nova Lake S is the EU unit's Xe3 Nova Lake). Nova Lake P (35.10) has no row of its own in the EU unit and gets the
//     Xe3P generation's defaults.
//   - Stepping: 1.6's "stepping from PCI revision as used by the shader compiler" (shader_stepping), converted to the EU unit's
//     (letter << 4 | digit); any other revision is a release stepping (kSteppingProduction).
//   - Traits from 1.6: 64-bit float and integer in the EU on every part, half float and bfloat16 from the generation, the native 32x32
//     integer multiply only on Xe3P (Xe2 and Xe3 get the EU unit's split multiply, its workaround DwordMultiply).
//   - The back end compiles vertex and fragment programs (ExecutionUnitIsa.md 18). Crescent Island (35.11) has no render engine (1.3),
//     so it has no shader back end: the stages it would need are not those the back end compiles, and nothing could run them.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xe2 {

// The EU unit's platform of `platform` (Unknown for Nova Lake P and Crescent Island, which it does not list).
intel_eu::Platform eu_platform(Xe2Platform platform);
// The EU unit's stepping ((letter << 4) | digit, or kSteppingProduction) for 1.6's shader stepping of this platform and revision.
uint8_t eu_stepping(Xe2Platform platform, uint8_t pci_revision);
// The EU unit's traits of a device that was identified. Empty for an invalid identity, a graphics version the EU unit has no
// generation for, or a device without a render engine (Crescent Island).
[[nodiscard]] Optional<intel_eu::DeviceTraits> eu_device_traits(const Xe2Identity& identity);

// The back end of one device, made once the device is identified and dropped with it.
class IntelXe2ShaderCompiler {
 public:
  IntelXe2ShaderCompiler() = default;
  IntelXe2ShaderCompiler(const IntelXe2ShaderCompiler&) = delete;
  IntelXe2ShaderCompiler& operator=(const IntelXe2ShaderCompiler&) = delete;

  // Makes the back end for `identity`. False (and none) where eu_device_traits is empty.
  // The back end allocates its working memory from `allocator` while it compiles.
  [[nodiscard]] bool attach(allocators::IAllocator& allocator, const Xe2Identity& identity,
                            const intel_eu::ShaderBackendConfig& config = {});
  void detach() { backend_.reset(); }
  // The back end, or null before attach() or for a device without one.
  gpu::IShaderBackend* backend() { return backend_.has_value() ? &backend_.value() : nullptr; }
  const intel_eu::IntelEuShaderBackend* eu_backend() const { return backend_.has_value() ? &backend_.value() : nullptr; }

 private:
  Optional<intel_eu::IntelEuShaderBackend> backend_;
};

}  // namespace hardware::intel_xe2
