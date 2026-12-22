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

#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/NeuralProcessingUnit/Software/SoftwareNeuralProcessingUnit.hpp"

namespace hardware {

// What the NPUs that multiply by kept matrices have in common: products of two given matrices are made by keeping the one for as long as it takes, and before a unit
// is trusted it multiplies two matrices whose product is known. A vendor's class has the kept matrices themselves. Small products, everything in floating point,
// and all products once the unit has failed are done by the CPU.
class KeptMatrixUnit : public SoftwareNeuralProcessingUnit {
 public:
  // Products with fewer multiplications than this are quicker on the CPU than the way to the NPU and back.
  static constexpr uint64_t kSmallest = 4u << 20;

  bool computes_in_hardware() const override { return works_; }
  bool matmul_i8(ArrayView<const int8_t> a, ArrayView<const int8_t> b, ArrayView<int32_t> c, uint32_t m, uint32_t n, uint32_t k) override;

 protected:
  KeptMatrixUnit(ICentralProcessingUnit& cpu, scheduling::ICPUScheduler& scheduler, allocators::IAllocator& allocator) : SoftwareNeuralProcessingUnit(cpu, scheduler), allocator_(allocator) {
    set_allocator(&allocator);   // (the CPU's quantized convolutions keep their copies there)
  }
  ~KeptMatrixUnit() = default;

  enum class Check : uint8_t { Right, Wrong, NotDone };
  // Multiplies a matrix of made-up numbers, many of them extreme, by as many vectors as each of `counts` says, and compares sums with the CPU's. NotDone when
  // there was no memory or the unit refused.
  Check check_products(uint32_t rows, uint32_t columns, ArrayView<const uint32_t> counts);

  allocators::IAllocator& allocator_;
  bool works_ = false;
};

}  // namespace hardware
