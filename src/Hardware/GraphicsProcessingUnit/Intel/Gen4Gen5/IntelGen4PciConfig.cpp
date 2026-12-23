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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4PciConfig.hpp"

namespace hardware::intel_gen4 {

bool IntelGen4PciConfigSpace::valid(uint64_t offset, uint8_t bytes) const {
  const bool width = bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8;
  return width && offset < kBytes && bytes <= kBytes - offset && (offset & (bytes - 1u)) == 0;
}

uint64_t IntelGen4PciConfigSpace::read(uint64_t offset, uint8_t bytes) {
  if (!valid(offset, bytes)) [[unlikely]] return ~uint64_t{0};
  if (bytes == 8) {
    const uint64_t low = bus_.read32(function_, static_cast<uint16_t>(offset));
    return low | (uint64_t{bus_.read32(function_, static_cast<uint16_t>(offset + 4))} << 32);
  }
  const uint32_t dword = bus_.read32(function_, static_cast<uint16_t>(offset & ~uint64_t{3}));
  const uint32_t shift = static_cast<uint32_t>(offset & 3u) * 8u;
  const uint32_t mask = bytes == 4 ? 0xFFFFFFFFu : ((1u << (bytes * 8u)) - 1u);
  return (dword >> shift) & mask;
}

void IntelGen4PciConfigSpace::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (!valid(offset, bytes)) [[unlikely]] return;
  if (bytes == 8) {
    bus_.write32(function_, static_cast<uint16_t>(offset), static_cast<uint32_t>(value));
    bus_.write32(function_, static_cast<uint16_t>(offset + 4), static_cast<uint32_t>(value >> 32));
    return;
  }
  const uint16_t aligned = static_cast<uint16_t>(offset & ~uint64_t{3});
  if (bytes == 4) {
    bus_.write32(function_, aligned, static_cast<uint32_t>(value));
    return;
  }
  const uint32_t shift = static_cast<uint32_t>(offset & 3u) * 8u;
  const uint32_t mask = ((1u << (bytes * 8u)) - 1u) << shift;
  uint32_t dword = bus_.read32(function_, aligned);
  // The status register (upper half of the dword at 4) clears the bits written as one: keep it 0 unless it is what is being written.
  if (aligned == kCommand) dword &= 0x0000FFFFu;
  dword = (dword & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask);
  bus_.write32(function_, aligned, dword);
}

bool probe_memory_bar(driver::IRegisterSpace& config, uint32_t bar_offset, PciMemoryBar* out) {
  *out = PciMemoryBar{};
  if (bar_offset < 0x10 || bar_offset > 0x24 || (bar_offset & 3u) != 0) [[unlikely]] return false;
  const uint32_t low = config.read32(bar_offset);
  if (low == 0xFFFFFFFFu || (low & 1u) != 0) [[unlikely]] return false;   // dead, or an I/O BAR
  const bool is64 = ((low >> 1) & 3u) == 2u;
  if (is64 && bar_offset > 0x20) [[unlikely]] return false;
  const uint32_t high = is64 ? config.read32(bar_offset + 4) : 0;
  const uint16_t command = config.read16(IntelGen4PciConfigSpace::kCommand);
  config.write16(IntelGen4PciConfigSpace::kCommand, static_cast<uint16_t>(command & ~kPciCommandMemory));
  config.write32(bar_offset, 0xFFFFFFFFu);
  const uint32_t size_low = config.read32(bar_offset);
  uint32_t size_high = 0xFFFFFFFFu;
  if (is64) {
    config.write32(bar_offset + 4, 0xFFFFFFFFu);
    size_high = config.read32(bar_offset + 4);
    config.write32(bar_offset + 4, high);
  }
  config.write32(bar_offset, low);
  config.write16(IntelGen4PciConfigSpace::kCommand, command);
  const uint64_t mask = (uint64_t{size_high} << 32) | (size_low & ~uint32_t{0xF});
  const uint64_t bits = is64 ? mask : (mask | (uint64_t{0xFFFFFFFFu} << 32));
  const uint64_t bytes = ~bits + 1u;   // the lowest writable address bit
  if ((size_low & ~uint32_t{0xF}) == 0 && (!is64 || size_high == 0)) [[unlikely]] return false;   // decodes nothing
  out->base = (uint64_t{high} << 32) | (low & ~uint32_t{0xF});
  out->bytes = bytes;
  out->is64 = is64;
  out->prefetchable = (low & 0x8u) != 0;
  return true;
}

}  // namespace hardware::intel_gen4
