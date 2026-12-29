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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklShaders.hpp"

namespace hardware::intel_skl {

namespace {

// Indexed by Stepping: None, A0, B0, C0, D0, D1, E0, F0, G0, H0, I1, J0, Future.
constexpr uint8_t kEuSteppings[] = {intel_eu::kSteppingProduction, 0x00, 0x10, 0x20, 0x30, 0x31, 0x40, 0x50, 0x60, 0x70, 0x81, 0x90,
                                    intel_eu::kSteppingProduction};
static_assert(sizeof(kEuSteppings) == static_cast<uint32_t>(Stepping::Future) + 1, "one entry per stepping");

}  // namespace

uint8_t eu_stepping(Stepping stepping) {
  const uint32_t index = static_cast<uint32_t>(stepping);
  return index < sizeof(kEuSteppings) ? kEuSteppings[index] : intel_eu::kSteppingProduction;
}

Optional<intel_eu::DeviceTraits> eu_device_traits(const IntelSklIdentity& identity) {
  const uint8_t stepping = eu_stepping(identity.stepping);
  switch (identity.platform) {
    case intel_mem::Platform::Broxton: return intel_eu::platform_device_traits(intel_eu::Platform::Broxton, stepping);
    case intel_mem::Platform::Geminilake: return intel_eu::platform_device_traits(intel_eu::Platform::GeminiLake, stepping);
    case intel_mem::Platform::Skylake:
    case intel_mem::Platform::KabyLake:
    case intel_mem::Platform::CoffeeLake:
    case intel_mem::Platform::CometLake: {
      intel_eu::DeviceTraits traits = intel_eu::default_device_traits(intel_eu::Generation::Gen9);
      traits.stepping = stepping;
      return traits;
    }
    default: [[unlikely]] return {};
  }
}

}  // namespace hardware::intel_skl
