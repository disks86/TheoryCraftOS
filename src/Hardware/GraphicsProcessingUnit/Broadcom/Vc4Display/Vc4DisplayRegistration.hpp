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

// The unit's registration function (named by Driver.unit): "vc4-display" for the top-level DRM nodes and "vc4-firmware-kms" for the firmware KMS nodes.
#pragma once
#include "Hardware/Driver/DriverRegistry.hpp"

namespace hardware::vc4_display {

void register_vc4_display(driver::DriverRegistry& registry);

}  // namespace hardware::vc4_display
