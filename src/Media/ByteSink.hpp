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

// Where a muxer writes a file to: bytes at an offset, so that a header whose sizes are only known at the end can be written over
// afterwards. A file of a volume, or memory (MemoryByteSink).
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace media {

class IByteSink {
 public:
  // Writes all of `data` at `offset` (which may be past what was written so far only by zero: the sink fills the gap with zeros).
  // False if that failed (the disk is full, memory ran out): the file is not usable then.
  [[nodiscard]] virtual bool write(uint64_t offset, ConstByteView data) = 0;

 protected:
  constexpr IByteSink() = default;
  ~IByteSink() = default;
};

// A sink into memory: the file is in data().
class MemoryByteSink final : public IByteSink {
 public:
  explicit MemoryByteSink(allocators::IAllocator& allocator) : bytes_(allocator) {}
  ConstByteView data() const { return bytes_.view(); }
  ByteBuffer& buffer() { return bytes_; }

  [[nodiscard]] bool write(uint64_t offset, ConstByteView data) override {
    if (offset > bytes_.size()) {
      if (!bytes_.put_zeros(offset - bytes_.size())) [[unlikely]] return false;
    }
    const uint64_t inside = bytes_.size() - offset;
    const uint64_t over = data.size() < inside ? data.size() : inside;
    if (over) bytes_.writable_view().subview(offset, over).copy_from(data.first(over));
    return over == data.size() || bytes_.append(data.subview(over));
  }

 private:
  ByteBuffer bytes_;
};

}  // namespace media
