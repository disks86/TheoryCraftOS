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

// The AGX unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md 3.14): every compatible of Agx.md 1.1 and 4.1, both
// the mainline per-generation spellings and the Asahi per-SoC ones, matched to one AgxInstance per GPU node.
#include "AgxRegistration.hpp"
#include "AgxInstance.hpp"

namespace hardware::agx {

namespace {

// Most specific first is the node's business; the registry takes any entry. The Asahi per-SoC names, then the mainline ones.
constexpr StringView kCompatibles[] = {
    "apple,agx-t8103", "apple,agx-t8112", "apple,agx-t6000", "apple,agx-t6001", "apple,agx-t6002", "apple,agx-t6020", "apple,agx-t6021",
    "apple,agx-t6022", "apple,agx-g13g",  "apple,agx-g13s",  "apple,agx-g13c",  "apple,agx-g13d",  "apple,agx-g14g",  "apple,agx-g14s",
    "apple,agx-g14c",  "apple,agx-g14d",
};
static_assert(sizeof(kCompatibles) / sizeof(kCompatibles[0]) == 2 * kSocCount, "both spellings of every chip of the table");

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  const AgxCpu cpu = agx_cpu();
  if (!context.platform_device || !services.allocator || !services.time || !services.platform || !cpu.tlb || !cpu.counter) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  return UniquePointer<driver::IDriverInstance>::make_as<AgxInstance>(*services.allocator, context, cpu);
}

}  // namespace

ArrayView<const StringView> agx_compatibles() { return ArrayView<const StringView>(kCompatibles, sizeof(kCompatibles) / sizeof(kCompatibles[0])); }

void register_agx(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "agx";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = agx_compatibles();
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::agx
