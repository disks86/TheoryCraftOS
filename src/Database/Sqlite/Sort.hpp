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

// Sorting views in place.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/Move.hpp"

namespace database::sqlite {

// Heap sort: no memory, no recursion, and no input that makes it slow. `less(a, b)`: does a come before b? Equal elements may change places.
template <class T, class Less>
void sort(ArrayView<T> items, Less&& less) {
  const uint64_t n = items.size();
  if (n < 2) return;
  const auto sift = [&](uint64_t root, uint64_t end) {
    for (;;) {
      uint64_t child = root * 2 + 1;
      if (child >= end) return;
      if (child + 1 < end && less(items[child], items[child + 1])) ++child;
      if (!less(items[root], items[child])) return;
      T t = util::move(items[root]);
      items[root] = util::move(items[child]);
      items[child] = util::move(t);
      root = child;
    }
  };
  for (uint64_t i = n / 2; i-- > 0;) sift(i, n);
  for (uint64_t end = n - 1; end > 0; --end) {
    T t = util::move(items[0]);
    items[0] = util::move(items[end]);
    items[end] = util::move(t);
    sift(0, end);
  }
}

// Merge sort that keeps the order of equal elements; `spare` is as long as `items` and its contents do not matter. For small plain elements.
template <class T, class Less>
void stable_sort(ArrayView<T> items, ArrayView<T> spare, Less&& less) {
  const uint64_t n = items.size();
  constexpr uint64_t kRun = 8;
  for (uint64_t start = 0; start < n; start += kRun) {
    const uint64_t end = n - start < kRun ? n : start + kRun;
    for (uint64_t i = start + 1; i < end; ++i) {
      const T t = items[i];
      uint64_t k = i;
      for (; k > start && less(t, items[k - 1]); --k) items[k] = items[k - 1];
      items[k] = t;
    }
  }
  ArrayView<T> from = items, to = spare;
  for (uint64_t width = kRun; width < n; width *= 2) {
    for (uint64_t start = 0; start < n; start += 2 * width) {
      const uint64_t middle = n - start < width ? n : start + width, end = n - start < 2 * width ? n : start + 2 * width;
      uint64_t a = start, b = middle;
      for (uint64_t k = start; k < end; ++k) {
        const bool right = a >= middle || (b < end && less(from[b], from[a]));
        to[k] = right ? from[b++] : from[a++];
      }
    }
    const ArrayView<T> t = from;
    from = to;
    to = t;
  }
  if (from.data() != items.data()) (void)items.copy_from(from);
}

}  // namespace database::sqlite
