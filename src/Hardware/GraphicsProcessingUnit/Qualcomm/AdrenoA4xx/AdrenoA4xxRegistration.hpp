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

// The A4xx unit's registration (AdrenoA4xxRegistration.cpp).
#pragma once
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxChip.hpp"

namespace hardware::adreno_a4xx {

class AdrenoA4xxGpu;

void register_adreno_a4xx(driver::DriverRegistry& registry);

// The catalog entry of a GPU node (1): the first `qcom,adreno-...` compatible that names a chip ID, else the `qcom,chipid` property. nullptr when
// neither gives an A4xx in the catalog.
const ChipInfo* chip_for_node(const driver::PlatformDevice& node, const driver::IPlatformBus* bus);

// The device behind an instance this unit's factory made (for its tests and for the graphics device built on it); nullptr until it started.
AdrenoA4xxGpu* adreno_a4xx_gpu(driver::IDriverInstance& instance);

}  // namespace hardware::adreno_a4xx
