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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPci.hpp"

namespace hardware::amd_navi3x {

namespace {

template <class T, uint64_t N, class Less>
const T* lower_bound(const T (&table)[N], Less less) {
  uint64_t first = 0, count = N;
  while (count > 0) {
    const uint64_t half = count / 2;
    if (less(table[first + half])) {
      first += half + 1;
      count -= half + 1;
    } else {
      count = half;
    }
  }
  return first < N ? &table[first] : nullptr;
}

static_assert(sizeof(pci::kDevices) / sizeof(pci::kDevices[0]) == sizeof(pci::kMatches) / sizeof(pci::kMatches[0]), "one pattern per device");

}  // namespace

const pci::Device* pci_device(uint16_t device) {
  const pci::Device* found = lower_bound(pci::kDevices, [device](const pci::Device& d) { return d.device < device; });
  return found && found->device == device ? found : nullptr;
}

const char* product_name(uint16_t device, uint8_t revision) {
  const uint32_t key = uint32_t{device} << 8 | revision;
  const pci::Product* found =
      lower_bound(pci::kProducts, [key](const pci::Product& p) { return (uint32_t{p.device} << 8 | p.revision) < key; });
  return found && found->device == device && found->revision == revision ? found->name : nullptr;
}

bool identify_pci(const amd_core::PciIdentity& identity, PciIdentification* out) {
  PciIdentification result;
  if (identity.vendor != 0x1002 || identity.class_code != 0x03) [[unlikely]] return false;
  result.device = pci_device(identity.device);
  if (!result.device) [[unlikely]] return false;
  result.core = amd_core::match_pci(identity);
  if (!result.core.accepted()) [[unlikely]] return false;
  result.product = product_name(identity.device, identity.revision);
  *out = result;
  return true;
}

}  // namespace hardware::amd_navi3x
