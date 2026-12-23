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

// The unit's status for a result of the Falcon unit (docs/Hardware/Nvidia/Falcon.md), used wherever a falcon sequence of that unit runs
// for this one (VPR scrub, FECS/GPCCS start, ACR).
#pragma once
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"

namespace hardware::nv_maxwell {

constexpr NvMaxwellStatus nvmaxwell_from_falcon(nv_falcon::NvFalconStatus status) {
  using F = nv_falcon::NvFalconStatus;
  switch (status) {
    case F::Ok: return NvMaxwellStatus::Ok;
    case F::Timeout: return NvMaxwellStatus::Timeout;
    case F::BadArgument:
    case F::OutOfRange:
    case F::NotProbed: return NvMaxwellStatus::BadArgument;
    case F::BadImage:
    case F::NoSignature: return NvMaxwellStatus::BadFirmware;
    case F::NoFirmware: return NvMaxwellStatus::NoFirmware;
    case F::FirmwareError:
    case F::QueueFull:
    case F::Protocol: return NvMaxwellStatus::FirmwareError;
    case F::Unsupported: return NvMaxwellStatus::Unsupported;
    case F::PrivBlocked: return NvMaxwellStatus::PrivError;
    case F::DeviceLost: return NvMaxwellStatus::DeviceLost;
    case F::OutOfMemory: return NvMaxwellStatus::OutOfMemory;
  }
  return NvMaxwellStatus::FirmwareError;
}

}  // namespace hardware::nv_maxwell
