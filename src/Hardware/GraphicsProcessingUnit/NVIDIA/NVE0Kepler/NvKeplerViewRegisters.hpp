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

// GPU memory the CPU sees through a BAR aperture (USERD in BAR1, objects in BAR2), as a register space: the USERD words of 10.2 are
// read and written one 32-bit access at a time, as the host reads them, never merged or torn by the compiler.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Bounds.hpp"

namespace hardware::nv_kepler {

class NvKeplerViewRegisters final : public driver::IRegisterSpace {
 public:
  constexpr NvKeplerViewRegisters() = default;
  explicit constexpr NvKeplerViewRegisters(ByteView view) : view_(view) {}
  ByteView view() const { return view_; }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    switch (bytes) {
      case 1: return __atomic_load_n(at<uint8_t>(offset), __ATOMIC_ACQUIRE);
      case 2: return __atomic_load_n(at<uint16_t>(offset), __ATOMIC_ACQUIRE);
      case 4: return __atomic_load_n(at<uint32_t>(offset), __ATOMIC_ACQUIRE);
      case 8: return __atomic_load_n(at<uint64_t>(offset), __ATOMIC_ACQUIRE);
      default: bounds_violation("NvKeplerViewRegisters::read width", bytes, 8);
    }
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    switch (bytes) {
      case 1: __atomic_store_n(at<uint8_t>(offset), static_cast<uint8_t>(value), __ATOMIC_RELEASE); return;
      case 2: __atomic_store_n(at<uint16_t>(offset), static_cast<uint16_t>(value), __ATOMIC_RELEASE); return;
      case 4: __atomic_store_n(at<uint32_t>(offset), static_cast<uint32_t>(value), __ATOMIC_RELEASE); return;
      case 8: __atomic_store_n(at<uint64_t>(offset), value, __ATOMIC_RELEASE); return;
      default: bounds_violation("NvKeplerViewRegisters::write width", bytes, 8);
    }
  }
  uint64_t length() const override { return view_.size(); }

 private:
  // The one cast of this class: the access lies inside the view (checked) and is naturally aligned (checked: the views are the BAR
  // apertures' pages, so an aligned offset is an aligned address); the memory outlives the view by the windows' contract.
  template <class T>
  volatile T* at(uint64_t offset) const {
    if (offset > view_.size() || sizeof(T) > view_.size() - offset || ((reinterpret_cast<uint64_t>(view_.data()) + offset) & (sizeof(T) - 1)) != 0)
        [[unlikely]] {
      bounds_violation("NvKeplerViewRegisters", offset, view_.size());
    }
    return reinterpret_cast<volatile T*>(view_.data() + offset);
  }

  ByteView view_;
};

}  // namespace hardware::nv_kepler
