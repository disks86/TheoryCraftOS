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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dRegisters.hpp"

namespace hardware::vc4_v3d {

Optional<Variant> variant_from_compatible(StringView compatible) {
  if (compatible.equals(kCompatibleBcm2835)) return Variant::Bcm283x;
  if (compatible.equals(kCompatibleCygnus)) return Variant::Cygnus;
  return {};
}

Optional<DmaWindow> dma_window(vc4_display::Chip chip) {
  switch (chip) {
    case vc4_display::Chip::Bcm2835: return DmaWindow{0x40000000, 0x20000000};
    case vc4_display::Chip::Bcm2837: return DmaWindow{0xC0000000, 0x3f000000};
    case vc4_display::Chip::Cygnus: return DmaWindow{0, uint64_t{1} << 32};
    default: return {};
  }
}

Optional<uint32_t> bus_address(const DmaWindow& window, uint64_t physical, uint64_t bytes) {
  if (bytes == 0 || physical > window.bytes || bytes > window.bytes - physical) [[unlikely]] return {};
  const uint64_t bus = window.bus_offset + physical;
  if (bus > UINT32_MAX || bytes - 1 > UINT32_MAX - bus) [[unlikely]] return {};
  return static_cast<uint32_t>(bus);
}

Optional<uint64_t> physical_address(const DmaWindow& window, uint32_t bus, uint64_t bytes) {
  if (bytes == 0 || bus < window.bus_offset) [[unlikely]] return {};
  const uint64_t physical = bus - window.bus_offset;
  if (physical > window.bytes || bytes > window.bytes - physical) [[unlikely]] return {};
  return physical;
}

const char* identify_error_name(IdentifyError error) {
  switch (error) {
    case IdentifyError::None: return "none";
    case IdentifyError::WrongIdent0: return "IDENT0 is not 0x02443356";
    case IdentifyError::WrongVersion: return "V3D version is neither 2.1 nor 2.6";
  }
  return "?";
}

Optional<Identity> decode_identity(uint32_t ident0, uint32_t ident1, uint32_t ident2, IdentifyError* error) {
  if (error) *error = IdentifyError::None;
  if (ident0 != reg::kIdent0Value) [[unlikely]] {
    if (error) *error = IdentifyError::WrongIdent0;
    return {};
  }
  Identity id;
  id.ident0 = ident0;
  id.ident1 = ident1;
  id.ident2 = ident2;
  id.technology = static_cast<uint8_t>(reg::kIdent0_Tver.take(ident0));
  id.revision = static_cast<uint8_t>(reg::kIdent1_Rev.take(ident1));
  id.slices = static_cast<uint8_t>(reg::kIdent1_Nslc.take(ident1));
  id.qpus_per_slice = static_cast<uint8_t>(reg::kIdent1_Qups.take(ident1));
  id.tmus_per_slice = static_cast<uint8_t>(reg::kIdent1_Tups.take(ident1));
  id.semaphores = static_cast<uint8_t>(reg::kIdent1_Nsem.take(ident1));
  id.vpm_kib = static_cast<uint8_t>(reg::kIdent1_Vpmsz.take(ident1));
  id.version = static_cast<uint8_t>(id.technology * 10 + id.revision);
  if (id.version != 21 && id.version != 26) [[unlikely]] {
    if (error) *error = IdentifyError::WrongVersion;
    return {};
  }
  return id;
}

Optional<Identity> read_identity(driver::IRegisterSpace& v3d, IdentifyError* error) {
  const uint32_t ident0 = v3d.read32(reg::kIdent0);
  const uint32_t ident1 = v3d.read32(reg::kIdent1);
  const uint32_t ident2 = v3d.read32(reg::kIdent2);
  return decode_identity(ident0, ident1, ident2, error);
}

}  // namespace hardware::vc4_v3d
