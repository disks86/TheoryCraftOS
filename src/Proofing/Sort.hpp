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

// Sorting for the proofing library's small arrays (issues, suggestions, a user's words).
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace proofing {

// Sorts `items` in place so that before(a, b) holds for no later-earlier pair. A shell sort (Ciura's gaps, extended): it needs no
// memory, which matters where a failed allocation would have to be reported, and it is fast on input that is nearly in order, which
// is what the checkers produce. Not stable.
template <class T, class Before>
void sort_in_place(ArrayView<T> items, Before&& before) {
  static constexpr uint64_t kGaps[] = {510774, 227011, 100894, 44842, 19930, 8858, 3937, 1750, 701, 301, 132, 57, 23, 10, 4, 1};
  for (uint64_t gap : kGaps) {
    for (uint64_t i = gap; i < items.size(); ++i) {
      T moving = static_cast<T&&>(items[i]);
      uint64_t j = i;
      for (; j >= gap && before(moving, items[j - gap]); j -= gap) items[j] = static_cast<T&&>(items[j - gap]);
      items[j] = static_cast<T&&>(moving);
    }
  }
}

}  // namespace proofing
