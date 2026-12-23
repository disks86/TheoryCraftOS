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

#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUMemory.hpp"

namespace hardware::ethos_u {

const char* memory_error_name(MemoryError error) {
  switch (error) {
    case MemoryError::None: return "ok";
    case MemoryError::Empty: return "empty";
    case MemoryError::OutOfMemory: return "out of memory";
    case MemoryError::Unreachable: return "beyond the device's address width";
    case MemoryError::NoProperty: return "no sram property";
    case MemoryError::BadProperty: return "sram property is not one phandle";
    case MemoryError::NoNode: return "sram phandle names no node";
    case MemoryError::NotSram: return "sram node is not an enabled mmio-sram";
    case MemoryError::NoRange: return "sram node has no range";
    case MemoryError::NoWindow: return "no CPU window onto the SRAM";
  }
  return "?";
}

MemoryError allocate_region_buffer(allocators::IAllocator& allocator, Product product, uint64_t bytes, driver::DmaBuffer& out) {
  if (bytes == 0) [[unlikely]] return MemoryError::Empty;
  if (bytes > device_address_limit(product) - kBufferAlignment) [[unlikely]] return MemoryError::Unreachable;
  driver::DmaBuffer buffer;
  const driver::DmaZone zone = product == Product::U55 ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere;
  if (!buffer.allocate(allocator, bytes, kBufferAlignment, zone)) [[unlikely]] return MemoryError::OutOfMemory;
  if (!device_reaches(product, buffer.bus(), buffer.size())) [[unlikely]] return MemoryError::Unreachable;   // the buffer is freed on return
  out = static_cast<driver::DmaBuffer&&>(buffer);
  return MemoryError::None;
}

MemoryError find_sram_pool(const driver::IPlatformBus& bus, const driver::PlatformDevice& npu, driver::PlatformRange* out) {
  ConstByteView value;
  if (!bus.property(npu, "sram", &value)) return MemoryError::NoProperty;
  if (value.size() != 4) [[unlikely]] return MemoryError::BadProperty;
  const uint32_t phandle = (uint32_t{value[0]} << 24) | (uint32_t{value[1]} << 16) | (uint32_t{value[2]} << 8) | value[3];   // a big-endian cell
  const driver::PlatformDevice* node = phandle ? bus.by_phandle(phandle) : nullptr;
  if (!node) [[unlikely]] return MemoryError::NoNode;
  if (!node->enabled || !node->is_compatible("mmio-sram")) [[unlikely]] return MemoryError::NotSram;
  if (node->range_count == 0) [[unlikely]] return MemoryError::NoRange;
  if (node->ranges[0].bytes == 0) [[unlikely]] return MemoryError::Empty;
  *out = node->ranges[0];
  return MemoryError::None;
}

MemoryError EthosUSram::bind(Product product, uint64_t base, uint64_t bytes, driver::IRegisterSpace* cpu) {
  release();
  if (bytes == 0) [[unlikely]] return MemoryError::Empty;
  if (!device_reaches(product, base, bytes)) [[unlikely]] return MemoryError::Unreachable;
  if (!cpu || cpu->length() < bytes) [[unlikely]] return MemoryError::NoWindow;
  cpu_ = cpu;
  base_ = base;
  bytes_ = bytes;
  return MemoryError::None;
}

void EthosUSram::release() {
  cpu_ = nullptr;
  base_ = 0;
  bytes_ = 0;
}

void EthosUSram::zero() {
  if (!cpu_) return;
  uint64_t at = 0;
  for (; at + 8 <= bytes_; at += 8) cpu_->write64(at, 0);
  for (; at + 4 <= bytes_; at += 4) cpu_->write32(at, 0);
  for (; at < bytes_; ++at) cpu_->write8(at, 0);
  ++zeroed_;
}

}  // namespace hardware::ethos_u
