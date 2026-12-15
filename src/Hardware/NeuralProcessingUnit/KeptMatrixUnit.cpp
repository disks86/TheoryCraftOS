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

#include "Hardware/NeuralProcessingUnit/KeptMatrixUnit.hpp"
#include "Utility/AllocatedView.hpp"

namespace hardware {

KeptMatrixUnit::Check KeptMatrixUnit::check_products(uint32_t rows, uint32_t columns, ArrayView<const uint32_t> counts) {
  constexpr uint32_t kRowStep = 3;  // a third of the rows is compared
  const uint32_t strips = (columns + kStripColumns - 1) / kStripColumns;
  ArrayView<int8_t> a = allocate_view<int8_t>(allocator_, uint64_t{rows} * columns, 64), b = allocate_view<int8_t>(allocator_, uint64_t{kMostVectors} * columns, 64);
  ArrayView<int32_t> sums = allocate_view<int32_t>(allocator_, uint64_t{strips} * kMostVectors, 64);
  Check result = a.empty() || b.empty() || sums.empty() ? Check::NotDone : Check::Right;
  uint32_t state = 1;
  const auto next = [&] {
    state = state * 1664525 + 1013904223;
    return static_cast<int8_t>((state >> 16 & 15) == 0 ? -128 : static_cast<int32_t>(state >> 24) - 128);
  };
  for (int8_t& v : a) v = next();
  for (int8_t& v : b) v = next();
  const MatrixId id = result == Check::Right ? keep_matrix(a, rows, columns) : 0;
  if (id == 0) result = Check::NotDone;
  for (const uint32_t count : counts) {
    if (result == Check::Right && !multiply_matrix(id, b.first(uint64_t{count} * columns), count)) result = Check::NotDone;
    for (uint32_t row = 0; result == Check::Right && row < rows; row += kRowStep) {
      if (!matrix_sums(row, sums.first(uint64_t{strips} * count))) result = Check::NotDone;
      for (uint32_t s = 0; result == Check::Right && s < strips; ++s) {
        const uint32_t from = s * kStripColumns, width = columns - from < kStripColumns ? columns - from : kStripColumns;
        const ArrayView<const int8_t> left = a.subview(uint64_t{row} * columns + from, width);
        for (uint32_t t = 0; t < count; ++t) {
          const ArrayView<const int8_t> right = b.subview(uint64_t{t} * columns + from, width);
          int32_t sum = 0;
          for (uint32_t k = 0; k < width; ++k) sum += int32_t{left[k]} * right[k];
          if (sum != sums[uint64_t{s} * count + t]) result = Check::Wrong;
        }
      }
    }
  }
  drop_matrix(id);
  release_view(allocator_, a);
  release_view(allocator_, b);
  release_view(allocator_, sums);
  return result;
}

bool KeptMatrixUnit::matmul_i8(ArrayView<const int8_t> a, ArrayView<const int8_t> b, ArrayView<int32_t> c, uint32_t m, uint32_t n, uint32_t k) {
  if (!works_ || uint64_t{m} * n < kSmallest / (k ? k : 1) || a.size() / (k ? k : 1) < m || b.size() / (k ? k : 1) < n || c.size() / (n ? n : 1) < m)
    return SoftwareNeuralProcessingUnit::matmul_i8(a, b, c, m, n, k);  // (which refuses views that are too small)
  const MatrixId id = keep_matrix(a, m, k);
  const uint64_t strips = (uint64_t{k} + kStripColumns - 1) / kStripColumns;
  ArrayView<int8_t> vectors = allocate_view<int8_t>(allocator_, uint64_t{kMostVectors} * k, 64);
  ArrayView<int32_t> sums = allocate_view<int32_t>(allocator_, strips * kMostVectors, 64);
  bool ok = id != 0 && !vectors.empty() && !sums.empty();
  for (uint32_t from = 0; ok && from < n; from += kMostVectors) {
    const uint32_t count = n - from < kMostVectors ? n - from : kMostVectors;
    for (uint32_t row = 0; row < k; ++row)
      for (uint32_t t = 0; t < count; ++t) vectors[uint64_t{t} * k + row] = b[uint64_t{row} * n + from + t];
    ok = multiply_matrix(id, vectors, count);
    for (uint32_t row = 0; ok && row < m; ++row) {
      ok = matrix_sums(row, sums);
      const ArrayView<int32_t> to = c.subview(uint64_t{row} * n + from, count);
      to.fill(0);
      for (uint64_t s = 0; s < strips; ++s)
        for (uint32_t t = 0; t < count; ++t) to[t] = static_cast<int32_t>(static_cast<uint32_t>(to[t]) + static_cast<uint32_t>(sums[s * count + t]));
    }
  }
  drop_matrix(id);
  release_view(allocator_, vectors);
  release_view(allocator_, sums);
  return ok || SoftwareNeuralProcessingUnit::matmul_i8(a, b, c, m, n, k);
}

}  // namespace hardware
