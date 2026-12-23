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

// The memory an Ethos-U reaches (docs/Hardware/Arm/EthosU.md 4, 9): region buffers and the SoC SRAM.
//
// - Region buffers (M1): there is no MMU, so every buffer is one physically contiguous block from the device allocator, page aligned and page rounded
//   (9.2, as Linux allocates them), inside the device's address width: 40 bits on U65/U85, below 4 GiB on the U55 (11.9). The CPU cleans a buffer
//   before a job (it wrote, the NPU reads) and invalidates the written ones after it (the NPU wrote, the CPU reads): EthosUDevice does both around a job.
// - The SRAM pool (M2): the `sram` property of the NPU node names an `mmio-sram` node by phandle (1.2); the whole pool is taken by the one NPU instance
//   (4: Linux allocates its full size at probe and owns it exclusively) and is region 2 of the jobs that ask for it. It is zeroed after every reset
//   (7.2 step 6, 15.1), so no data survives from one job to a later one across a power cycle. Without the property the size is 0 and region 2 needs an
//   ordinary buffer.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUIdentity.hpp"

namespace hardware::ethos_u {

inline constexpr uint64_t kBufferAlignment = 4096;   // 9.2: page aligned and page rounded

// Where the device reaches: 2^40 (U65, U85) or 2^32 (U55).
constexpr uint64_t device_address_limit(Product product) { return uint64_t{1} << (product == Product::U55 ? 32 : 40); }
// Whether [bus, bus + bytes) lies inside the device's reach.
constexpr bool device_reaches(Product product, uint64_t bus, uint64_t bytes) {
  const uint64_t limit = device_address_limit(product);
  return bus < limit && bytes <= limit - bus;
}

enum class MemoryError : uint8_t {
  None,
  Empty,           // a zero-byte buffer or pool
  OutOfMemory,
  Unreachable,     // the block lies beyond the device's address width
  NoProperty,      // the NPU node has no `sram` property: an ordinary outcome (no SRAM)
  BadProperty,     // `sram` is not one phandle
  NoNode,          // the phandle names no node of the bus
  NotSram,         // the node is not compatible with "mmio-sram", or disabled
  NoRange,         // the node has no register range
  NoWindow,        // the CPU window to the SRAM is missing or shorter than the pool
};
const char* memory_error_name(MemoryError error);

// One region buffer: zeroed, page aligned and rounded, reachable by the device (M1).
[[nodiscard]] MemoryError allocate_region_buffer(allocators::IAllocator& allocator, Product product, uint64_t bytes, driver::DmaBuffer& out);

// The pool the `sram` property names (M2): the first range of the mmio-sram node.
[[nodiscard]] MemoryError find_sram_pool(const driver::IPlatformBus& bus, const driver::PlatformDevice& npu, driver::PlatformRange* out);

// The SoC SRAM the NPU owns, with the CPU's window onto it for zeroing.
class EthosUSram {
 public:
  EthosUSram() = default;
  EthosUSram(const EthosUSram&) = delete;
  EthosUSram& operator=(const EthosUSram&) = delete;

  // Takes the whole pool [base, base + bytes) (the NPU's bus address, which is the physical address: no MMU) with `cpu`, a window of at least `bytes`
  // through which the CPU writes it.
  [[nodiscard]] MemoryError bind(Product product, uint64_t base, uint64_t bytes, driver::IRegisterSpace* cpu);
  void release();
  bool present() const { return bytes_ != 0; }
  uint64_t base() const { return base_; }
  uint64_t bytes() const { return bytes_; }

  // 7.2 step 6: every byte to 0, through the CPU window (64-bit stores, 32-bit for a tail). Not under a spin lock: 2 MiB on the Corstone-1000.
  void zero();
  uint32_t zeroed() const { return zeroed_; }

 private:
  driver::IRegisterSpace* cpu_ = nullptr;
  uint64_t base_ = 0;
  uint64_t bytes_ = 0;
  uint32_t zeroed_ = 0;
};

}  // namespace hardware::ethos_u
