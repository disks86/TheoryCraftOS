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

// Getting the IP table of a device (docs/Hardware/AMD/AmdgpuCore.md 7.1 step 4, 7.2): the forced firmware-file override, the per-chip
// override file, the fixed table of the chips without a usable binary, or the binary itself, located (7.2 "Locating it"), copied into a
// buffer from VRAM (frame-buffer aperture first, then MM_INDEX) or from system memory (APUs without carved-out VRAM), and validated and
// walked (parse_discovery). After a failed parse the RAS boot-status hint of 7.2 is reported.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_core {

// A read of system memory by bus address (the APU's trusted-memory region): the platform maps it.
class ISystemMemoryReader {
 public:
  [[nodiscard]] virtual bool read(uint64_t bus_address, ByteView out) = 0;

 protected:
  constexpr ISystemMemoryReader() = default;
  ~ISystemMemoryReader() = default;
};

struct DiscoveryLoadInputs {
  Chip chip = Chip::kUnknown;
  PciIdentity identity;
  bool forced_override = false;                 // the option that forces "amdgpu/ip_discovery.bin"
  driver::IFirmwareSource* firmware = nullptr;  // null: no files (the binary in the device is used)
  ISystemMemoryReader* system_memory = nullptr; // null: a location in system memory cannot be read
  LocateOptions locate;
};

enum class DiscoveryLoadError : uint8_t {
  kNone,
  kNoForcedFile,    // the forced override is set and "amdgpu/ip_discovery.bin" cannot be read
  kLocate,          // locate_discovery failed (`locate` says why)
  kRead,            // the VRAM or system-memory read failed, or system memory cannot be read here
  kOutOfMemory,
  kParse,           // parse_discovery refused the binary (`parse` says why)
};
enum class DiscoverySource : uint8_t { kNone, kForcedFile, kOverrideFile, kFixedTable, kVram, kSystemMemory };

struct DiscoveryLoadResult {
  DiscoveryLoadError error = DiscoveryLoadError::kNone;
  DiscoverySource source = DiscoverySource::kNone;
  LocateError locate = LocateError::kNone;
  DiscoveryError parse = DiscoveryError::kNone;
  DiscoveryLocation location;
  bool ras_status_hint = false;   // after a parse failure: IP_DISCOVERY_VERSION reads 4, the RAS boot status explains the failure
};

// Fills `table` (and, for a binary, `binary` with its bytes; it stays empty for a fixed table).
[[nodiscard]] DiscoveryLoadResult load_discovery(AmdCoreMmio& mmio, const DiscoveryLoadInputs& inputs, ByteBuffer& binary,
                                                 DiscoveryTable& table);

}  // namespace hardware::amd_core
