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

// Memory for a calculation: an array of plain numbers that is given back when the block ends.
#pragma once
#include "Utility/AllocatedView.hpp"

namespace ai {

// Not zeroed. False: there was not enough memory.
template <class T>
class Room {
 public:
  Room(allocators::IAllocator& allocator, uint64_t count) : allocator_(allocator), view_(allocate_view<T>(allocator, count, 64)) {}
  ~Room() { release_view(allocator_, view_); }
  Room(const Room&) = delete;
  Room& operator=(const Room&) = delete;
  explicit operator bool() const { return !view_.empty(); }
  ArrayView<T> view() const { return view_; }

 private:
  allocators::IAllocator& allocator_;
  ArrayView<T> view_;
};

}  // namespace ai
