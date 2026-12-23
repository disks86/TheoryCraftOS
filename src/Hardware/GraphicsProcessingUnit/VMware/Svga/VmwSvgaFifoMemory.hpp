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

// The SVGA II FIFO memory (BAR2) as the unit reaches it (Svga.md 4, 5.4, 6.2): ordinary memory the host reads while the guest writes it, with 32-bit
// words, full barriers between the guest's stores and its publication of NEXT_CMD, and one compare-and-exchange (FIFO BUSY, the doorbell). The shared
// IRegisterSpace has no compare-and-exchange, so the FIFO has this small interface of its own: VmwSvgaMappedFifo in the kernel, the device model's
// memory in a host test.
#pragma once
#include <stdint.h>
#include "Hardware/Mmio.hpp"
#include "Utility/Bounds.hpp"

namespace hardware::vmw_svga {

class IVmwSvgaFifoMemory {
 public:
  // `offset` is a byte offset, 4-byte aligned, below length(). An access outside stops the OS (as for a register window).
  virtual uint32_t load(uint32_t offset) = 0;
  virtual void store(uint32_t offset, uint32_t value) = 0;
  // Atomically: if the word holds `expected`, write `desired`. Returns what the word held before.
  virtual uint32_t compare_exchange(uint32_t offset, uint32_t expected, uint32_t desired) = 0;
  // A full barrier: every load and store before it is visible to the host before any after it.
  virtual void barrier() = 0;
  virtual uint32_t length() const = 0;

 protected:
  constexpr IVmwSvgaFifoMemory() = default;
  ~IVmwSvgaFifoMemory() = default;
};

// The FIFO BAR mapped by the kernel (IRegisterMapper::map_cached where it can, else map_registers; Svga.md 4: Linux maps it write-back, and on x86 the
// host reads it as plain memory, so no cache maintenance is needed). The words are reached through atomics on the mapped address: the one place in the
// unit where an address becomes a pointer, valid because the mapping is the BAR's and every offset is checked against it and 4-byte aligned.
class VmwSvgaMappedFifo final : public IVmwSvgaFifoMemory {
 public:
  constexpr VmwSvgaMappedFifo() = default;
  explicit VmwSvgaMappedFifo(const MmioRegion& region) : region_(region) {}
  bool valid() const { return region_.valid(); }

  uint32_t load(uint32_t offset) override { return __atomic_load_n(word(offset), __ATOMIC_ACQUIRE); }
  void store(uint32_t offset, uint32_t value) override { __atomic_store_n(word(offset), value, __ATOMIC_RELEASE); }
  uint32_t compare_exchange(uint32_t offset, uint32_t expected, uint32_t desired) override {
    __atomic_compare_exchange_n(word(offset), &expected, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return expected;   // (on failure the builtin stores what it found there)
  }
  void barrier() override { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
  uint32_t length() const override { return region_.length() > 0xFFFFFFFFu ? 0xFFFFFFFCu : static_cast<uint32_t>(region_.length()); }

 private:
  uint32_t* word(uint32_t offset) {
    if (offset > length() - 4 || (offset & 3) != 0 || length() < 4) [[unlikely]] bounds_violation("VmwSvgaMappedFifo", offset, length());
    return reinterpret_cast<uint32_t*>(region_.address_of(offset));   // (aligned: the BAR is page aligned and the offset is a multiple of 4)
  }
  MmioRegion region_;
};

}  // namespace hardware::vmw_svga
