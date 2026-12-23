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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscoveryLoad.hpp"

namespace hardware::amd_core {

namespace {

DiscoveryLoadResult parsed(DiscoveryLoadResult result, DiscoverySource source, ByteBuffer& binary, DiscoveryTable& table, AmdCoreMmio* mmio) {
  result.source = source;
  result.parse = parse_discovery(binary.view(), table);
  if (result.parse != DiscoveryError::kNone) [[unlikely]] {
    result.error = DiscoveryLoadError::kParse;
    // 7.2: the RAS boot status explains a failure of the device's own binary (not of a file).
    if (mmio) result.ras_status_hint = discovery_failure_has_ras_status(*mmio);
  }
  return result;
}

}  // namespace

DiscoveryLoadResult load_discovery(AmdCoreMmio& mmio, const DiscoveryLoadInputs& inputs, ByteBuffer& binary, DiscoveryTable& table) {
  DiscoveryLoadResult result;
  binary.clear();
  table = DiscoveryTable{};

  // 1. The forced override: the file or nothing.
  if (inputs.forced_override) {
    if (!inputs.firmware || !inputs.firmware->read(StringView(kForcedDiscoveryFile), binary)) [[unlikely]] {
      binary.clear();
      result.error = DiscoveryLoadError::kNoForcedFile;
      return result;
    }
    return parsed(result, DiscoverySource::kForcedFile, binary, table, nullptr);
  }

  // 2. The chips whose own table is wrong or absent: their optional file, else their fixed table.
  const char* override_name = discovery_override_file(inputs.chip, inputs.identity);
  if (override_name && inputs.firmware && inputs.firmware->read(StringView(override_name), binary)) {
    return parsed(result, DiscoverySource::kOverrideFile, binary, table, nullptr);
  }
  binary.clear();
  if (const FixedChip* fixed = fixed_chip_for(inputs.chip, inputs.identity)) {
    fill_fixed_table(*fixed, table);
    result.source = DiscoverySource::kFixedTable;
    return result;
  }

  // 3. The binary in the device.
  result.locate = locate_discovery(mmio, inputs.locate, &result.location);
  if (result.locate != LocateError::kNone) [[unlikely]] {
    result.error = DiscoveryLoadError::kLocate;
    return result;
  }
  const DiscoveryLocation& at = result.location;
  const uint32_t bytes = (at.bytes + 3) & ~3u;   // whole words (MM_DATA reads 32 bits); the parser checks binary_size against the buffer
  const bool system = at.source == DiscoveryLocation::Source::kSystemMemory;
  if (bytes == 0 || (system && !inputs.system_memory)) [[unlikely]] {
    result.error = DiscoveryLoadError::kRead;
    return result;
  }
  bool read_ok = true;
  const bool appended = binary.append_filled(bytes, [&](ByteView out) {
    read_ok = system ? inputs.system_memory->read(at.offset, out) : mmio.vram_read(at.offset, out, inputs.locate.aperture);
    return read_ok;
  });
  if (!appended) [[unlikely]] {
    binary.clear();
    result.error = read_ok ? DiscoveryLoadError::kOutOfMemory : DiscoveryLoadError::kRead;
    return result;
  }
  binary.truncate(at.bytes);
  return parsed(result, system ? DiscoverySource::kSystemMemory : DiscoverySource::kVram, binary, table, &mmio);
}

}  // namespace hardware::amd_core
