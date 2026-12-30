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

// The CPU's view of a part of BAR1 (NVC0Fermi.md 9.5), shared by the 3D device (NvFermiGraphicsDevice) and the video decoder
// (NvFermiVideo): both map their CPU areas into a BAR1 range the owner lends them and reach the bytes through this window.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

// `bytes` bytes at BAR1 address `bar1` (inside the range the owner lent), empty when the owner has not mapped that range. The registration
// maps each range once (uncached, as the scanout window); the tests resolve it through the BAR1 page tables.
class INvFermiBar1Window {
 public:
  virtual ByteView bar1_view(uint64_t bar1, uint64_t bytes) = 0;

 protected:
  constexpr INvFermiBar1Window() = default;
  ~INvFermiBar1Window() = default;
};

}  // namespace hardware::nv_fermi
