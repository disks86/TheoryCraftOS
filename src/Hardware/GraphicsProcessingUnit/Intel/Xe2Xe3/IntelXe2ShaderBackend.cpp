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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2ShaderBackend.hpp"

namespace hardware::intel_xe2 {

intel_eu::Platform eu_platform(Xe2Platform platform) {
  using EP = intel_eu::Platform;
  switch (platform) {
    case Xe2Platform::LunarLake: return EP::LunarLake;
    case Xe2Platform::Battlemage: return EP::Battlemage;
    case Xe2Platform::PantherLake: return EP::PantherLake;
    case Xe2Platform::WildcatLake: return EP::WildcatLake;
    case Xe2Platform::NovaLakeS: return EP::NovaLakeU;   // the EU unit's one Xe3 Nova Lake row (S/U/H/HX, 1.6)
    default: return EP::Unknown;
  }
}

uint8_t eu_stepping(Xe2Platform platform, uint8_t pci_revision) {
  const ShaderStepping s = shader_stepping(platform, pci_revision);
  if (s.release) return intel_eu::kSteppingProduction;
  // This unit counts four steppings per letter (1.3); the EU unit puts the letter in the high nibble.
  const uint8_t letter = static_cast<uint8_t>(s.stepping / 4u), digit = static_cast<uint8_t>(s.stepping % 4u);
  return static_cast<uint8_t>(letter << 4 | digit);
}

Optional<intel_eu::DeviceTraits> eu_device_traits(const Xe2Identity& identity) {
  if (!identity.valid()) [[unlikely]] return {};
  if (!identity.graphics->has_render) return {};   // Crescent Island: compute and copy only (1.3)
  const uint16_t version = identity.graphics->version;
  const Optional<intel_eu::Generation> generation = intel_eu::generation_from_version(version / 100u, version % 100u);
  if (!generation.has_value()) [[unlikely]] return {};
  const intel_eu::Platform platform = eu_platform(identity.platform);
  intel_eu::DeviceTraits traits = intel_eu::default_device_traits(generation.value());
  if (platform != intel_eu::Platform::Unknown) {
    const Optional<intel_eu::DeviceTraits> named = intel_eu::platform_device_traits(platform);
    // The platform's row must be of the generation that was read; a part reporting another one keeps the generation's defaults.
    if (named.has_value() && named.value().generation == generation.value()) traits = named.value();
  }
  traits.stepping = eu_stepping(identity.platform, identity.pci_revision);
  // 1.6: 64-bit float and integer on every part; the native 32x32 multiply on Xe3P only.
  const Xe2MesaView mesa = mesa_view(identity);
  traits.float64 = true;
  traits.int64 = true;
  traits.dword_multiply = mesa.native_32x32_multiply;
  return traits;
}

bool IntelXe2ShaderCompiler::attach(allocators::IAllocator& allocator, const Xe2Identity& identity,
                                    const intel_eu::ShaderBackendConfig& config) {
  backend_.reset();
  const Optional<intel_eu::DeviceTraits> traits = eu_device_traits(identity);
  if (!traits.has_value()) return false;
  if (!intel_eu::shader_backend_supports(traits.value().generation)) [[unlikely]] return false;
  backend_.emplace(allocator, traits.value(), config);
  return true;
}

}  // namespace hardware::intel_xe2
