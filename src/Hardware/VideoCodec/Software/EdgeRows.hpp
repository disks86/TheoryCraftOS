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

// Reading a run of samples of a plane whose edge samples are repeated outside it (what motion vectors that leave the picture see). The edges are dealt with once per run, so
// the filters and comparisons behind it are straight loops over a small local array.
#pragma once
#include "Utility/ArrayView.hpp"

namespace hardware {

// out.size() samples of row y from column x on, of a plane of width x height samples (both at least 1), `pitch` samples a row.
template <class T>
inline void read_row_with_edges(ArrayView<const T> plane, int width, int height, int pitch, int x, int y, ArrayView<T> out) {
  const int row = y < 0 ? 0 : y >= height ? height - 1 : y;
  const ArrayView<const T> samples = plane.subview(static_cast<uint64_t>(row) * static_cast<uint64_t>(pitch), static_cast<uint64_t>(width));
  const int count = static_cast<int>(out.size());
  if (x >= 0 && count <= width && x <= width - count) {
    out.copy_from(samples.subview(static_cast<uint64_t>(x), out.size()));
    return;
  }
  for (T& sample : out) {
    sample = samples[static_cast<uint64_t>(x < 0 ? 0 : x >= width ? width - 1 : x)];
    ++x;
  }
}

}  // namespace hardware
