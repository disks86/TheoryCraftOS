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

// The Mali Bifrost unit's registration (docs/Hardware/DriverArchitecture.md): adds the unit to the registry for the compatibles of
// docs/Hardware/Arm/MaliBifrost.md section 1 (MaliBifrostPlatform.hpp).
#pragma once

namespace hardware::driver {
class DriverRegistry;
}

namespace hardware::mali_bifrost {

void register_mali_bifrost(driver::DriverRegistry& registry);

}  // namespace hardware::mali_bifrost
