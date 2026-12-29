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

// register_nv_maxwell(): the Maxwell and Pascal GPUs as a driver unit (docs/Hardware/Nvidia/MaxwellPascal.md section 4, PciIds companion,
// DriverArchitecture.md 3.14). The description matches vendor 0x10de, display class 0x03, and the device IDs 0x1340..0x1d7f, the range in
// which the companion places every Maxwell and Pascal product (envytools' die ranges GM108 0x1340 to GP108 0x1d7f, with GM200's 0x17cX and
// the GM107/GM108 refreshes at 0x174x/0x179x inside it), as six aligned blocks; every ID of both name tables lies in one of them (checked
// at compile time). The chip itself comes from PMC_BOOT_0 (1.2): an ID in the range that is not a Maxwell or Pascal die fails start()
// before anything is written. The HD audio functions (class 0x04) do not match.
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPciIds.hpp"

namespace hardware::nv_maxwell {

namespace {

struct Block {
  uint16_t first, last;
};
constexpr Block kBlocks[] = {{0x1340, 0x137f}, {0x1380, 0x13ff}, {0x1400, 0x17ff}, {0x1800, 0x1bff}, {0x1c00, 0x1cff}, {0x1d00, 0x1d7f}};
constexpr uint32_t kBlockCount = sizeof(kBlocks) / sizeof(kBlocks[0]);

constexpr bool blocks_are_masks() {
  for (const Block& b : kBlocks) {
    const uint32_t span = static_cast<uint32_t>(b.last - b.first) + 1;
    if ((span & (span - 1)) != 0 || (b.first & (span - 1)) != 0) return false;
  }
  for (uint32_t i = 1; i < kBlockCount; ++i)
    if (kBlocks[i].first != kBlocks[i - 1].last + 1) return false;
  return true;
}
constexpr bool covered(uint16_t device) {
  for (const Block& b : kBlocks)
    if (device >= b.first && device <= b.last) return true;
  return false;
}
template <class Table>
constexpr bool all_covered(const Table& table) {
  for (const auto& row : table)
    if (!covered(row.device)) return false;
  return true;
}
static_assert(blocks_are_masks(), "every device-ID block must be one aligned power-of-two block, and they must be contiguous");
static_assert(all_covered(kNvMaxwellNouveauNames) && all_covered(kNvMaxwellNvidiaNames) && all_covered(kNvMaxwellNouveauSubsystemNames) &&
                  all_covered(kNvMaxwellNvidiaSubsystemNames),
              "every PciIds row must lie in a matched block");

struct Matches {
  driver::PciMatch entries[kBlockCount];
  constexpr Matches() : entries{} {
    for (uint32_t i = 0; i < kBlockCount; ++i) {
      entries[i].vendor = kNvMaxwellPciVendor;
      entries[i].device = kBlocks[i].first;
      entries[i].device_mask = static_cast<uint16_t>(~(kBlocks[i].last - kBlocks[i].first));
      entries[i].class_code = kNvMaxwellPciClassDisplay;
      entries[i].subclass = 0xff;
    }
  }
};
constexpr Matches kMatches{};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!services.allocator || !services.time || !services.pci || !context.is_pci()) [[unlikely]] return nullptr;
  if (!services.registers && !services.register_spaces) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<NvMaxwellInstance>(*services.allocator, context);
}

}  // namespace

void register_nv_maxwell(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "nv-maxwell";
  description.kind = driver::DriverKind::Gpu;
  description.pci = ArrayView<const driver::PciMatch>(kMatches.entries, kBlockCount);
  description.create = &create;
  description.priority = 1;   // over a generic NVIDIA probe for the same IDs
  (void)registry.add(description);
}

}  // namespace hardware::nv_maxwell
