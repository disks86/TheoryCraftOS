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

// The registration function the manifest names (Driver.unit), and the compatible strings it registers.
#pragma once
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::nv_tegra {

class NvTegraDisplay;
class NvTegraDrmDevice;
class NvTegraEngine;

void register_nv_tegra(driver::DriverRegistry& registry);
ArrayView<const StringView> host1x_compatibles();
// The DRM device of a running host1x instance of this unit (null for any other instance, or while it is stopped): what the render node opens files on.
NvTegraDrmDevice* nv_tegra_drm_device(driver::IDriverInstance& instance);
// The platform display of a host1x instance of this unit (null for any other instance); running() says whether it was built.
NvTegraDisplay* nv_tegra_display(driver::IDriverInstance& instance);
// The engine of a running host1x instance that serves `host1x_class` (null: none).
NvTegraEngine* nv_tegra_engine(driver::IDriverInstance& instance, uint32_t host1x_class);

}  // namespace hardware::nv_tegra
