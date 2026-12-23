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

// The AdrenoA3xx unit's registry entry and factory (AdrenoA3xxRegistration.cpp).
#pragma once
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxCatalog.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a3xx {

// The chip of a GPU node (1.2): compatible strings, then `qcom,chipid`. Invalid when it is no A3xx.
ChipConfig chip_of_node(const driver::DriverServices& services, const driver::PlatformDevice& device);
// The factory: an empty pointer for a node that is not an A3xx.
UniquePointer<driver::IDriverInstance> create_adreno_a3xx(const driver::DriverBindContext& context);
void register_adreno_a3xx(driver::DriverRegistry& registry);

}  // namespace hardware::adreno_a3xx
