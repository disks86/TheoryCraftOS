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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicBufferObject.hpp"

namespace hardware::qcom_aic {

QcomAicBufferObject::QcomAicBufferObject(allocators::IAllocator& allocator, uint32_t client)
    : allocator_(allocator), client_(client), blocks_(allocator), segments_(allocator), requests_(allocator), slices_(allocator) {}

bool QcomAicBufferObject::allocate(uint64_t bytes) {
  if (bytes == 0 || bytes > UINT64_MAX - (kPageBytes - 1) || size_ != 0) [[unlikely]] return false;
  const uint64_t total = (bytes + kPageBytes - 1) & ~(kPageBytes - 1);
  uint64_t left = total;
  uint64_t block = kMaxBlockBytes;
  while (left > 0) {
    // The highest order that fits what is left, at most the largest block, falling back to smaller orders when the allocator refuses (9.2).
    while (block > left) block >>= 1;
    driver::DmaBuffer memory;
    while (!memory.allocate(allocator_, block, kPageBytes, driver::DmaZone::Anywhere)) {
      if (block == kPageBytes) [[unlikely]] {
        blocks_.clear();
        segments_.clear();
        return false;
      }
      block >>= 1;
    }
    const dbc::Segment segment{memory.bus(), memory.size()};
    if (!segments_.push_back(segment) || !blocks_.push_back(static_cast<driver::DmaBuffer&&>(memory))) [[unlikely]] {
      blocks_.clear();
      segments_.clear();
      return false;
    }
    left -= block;
  }
  size_ = total;
  return true;
}

template <typename Visit>
bool QcomAicBufferObject::walk(uint64_t offset, uint64_t bytes, Visit visit) const {
  if (offset > size_ || bytes > size_ - offset) [[unlikely]] return false;
  uint64_t start = 0, done = 0;
  for (const driver::DmaBuffer& block : blocks_) {
    const uint64_t block_bytes = block.size();
    if (done == bytes) break;
    const uint64_t at = offset + done;
    if (at < start + block_bytes) {
      const uint64_t within = at - start;
      const uint64_t take = block_bytes - within < bytes - done ? block_bytes - within : bytes - done;
      visit(block.view().subview(within, take), done);
      done += take;
    }
    start += block_bytes;
  }
  return true;
}

bool QcomAicBufferObject::write(uint64_t offset, ConstByteView data) {
  return walk(offset, data.size(), [&](ByteView piece, uint64_t done) { piece.copy_from(data.subview(done, piece.size())); });
}

bool QcomAicBufferObject::read(uint64_t offset, ByteView out) const {
  return walk(offset, out.size(), [&](ByteView piece, uint64_t done) { out.subview(done, piece.size()).copy_from(piece); });
}

void QcomAicBufferObject::clean() const {
  for (const driver::DmaBuffer& block : blocks_) block.clean();
}

void QcomAicBufferObject::invalidate() const {
  for (const driver::DmaBuffer& block : blocks_) block.invalidate();
}

}  // namespace hardware::qcom_aic
