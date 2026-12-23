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

// The VMware SVGA unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md 3.14): PCI 15AD:0405 (SVGA II) and 15AD:0406 (SVGA3).
// The registry knows instances only as IDriverInstance; without RTTI an instance of this unit is recognised by its name ("vmware-svga"), which no
// other unit uses, so the layers above that need the device itself (3D) reach it through vmw_svga_device().
#pragma once
#include "Hardware/Driver/DriverRegistry.hpp"

namespace hardware::vmw_svga {

class VmwSvgaDevice;

void register_vmw_svga(driver::DriverRegistry& registry);
// The device of a running or suspended instance of this unit; null for any other instance or a stopped one.
VmwSvgaDevice* vmw_svga_device(driver::IDriverInstance& instance);

}  // namespace hardware::vmw_svga
