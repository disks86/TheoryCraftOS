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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRadix3.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"

namespace hardware::nv_gsp {

// --- NvGspPagedMemory

bool NvGspPagedMemory::allocate(uint64_t bytes, uint64_t chunk_bytes) {
  release();
  if (bytes == 0 || chunk_bytes == 0 || chunk_bytes % kGspPageBytes != 0 || bytes > UINT64_MAX - kGspPageBytes) [[unlikely]] return false;
  const uint64_t total = align_up(bytes, kGspPageBytes);
  const uint64_t chunks = (total + chunk_bytes - 1) / chunk_bytes;
  if (!chunks_.reserve(chunks)) [[unlikely]] return false;
  for (uint64_t done = 0; done < total; done += chunk_bytes) {
    const uint64_t piece = total - done < chunk_bytes ? total - done : chunk_bytes;
    driver::DmaBuffer chunk;
    if (!chunk.allocate(allocator_, piece, kGspPageBytes)) [[unlikely]] {
      release();
      return false;
    }
    if (!chunks_.push_back(static_cast<driver::DmaBuffer&&>(chunk))) [[unlikely]] {   // cannot fail after reserve(); kept for safety
      release();
      return false;
    }
  }
  chunk_bytes_ = chunk_bytes;
  size_ = total;
  return true;
}

void NvGspPagedMemory::release() {
  chunks_.clear();
  chunk_bytes_ = 0;
  size_ = 0;
}

uint64_t NvGspPagedMemory::page_address(uint64_t index) const {
  const uint64_t offset = index * kGspPageBytes;
  return chunks_[offset / chunk_bytes_].bus() + offset % chunk_bytes_;
}

bool NvGspPagedMemory::write(uint64_t offset, ConstByteView bytes) {
  if (offset > size_ || bytes.size() > size_ - offset) [[unlikely]] return false;
  uint64_t done = 0;
  while (done < bytes.size()) {
    const uint64_t at = offset + done;
    const ByteView chunk = chunks_[at / chunk_bytes_].view();
    const uint64_t inside = at % chunk_bytes_;
    const uint64_t piece = chunk.size() - inside < bytes.size() - done ? chunk.size() - inside : bytes.size() - done;
    (void)chunk.subview(inside, piece).copy_from(bytes.subview(done, piece));
    done += piece;
  }
  return true;
}

bool NvGspPagedMemory::read(uint64_t offset, ByteView out) const {
  if (offset > size_ || out.size() > size_ - offset) [[unlikely]] return false;
  uint64_t done = 0;
  while (done < out.size()) {
    const uint64_t at = offset + done;
    const ByteView chunk = chunks_[at / chunk_bytes_].view();
    const uint64_t inside = at % chunk_bytes_;
    const uint64_t piece = chunk.size() - inside < out.size() - done ? chunk.size() - inside : out.size() - done;
    (void)out.subview(done, piece).copy_from(ConstByteView(chunk.subview(inside, piece)));
    done += piece;
  }
  return true;
}

void NvGspPagedMemory::clean() const {
  for (const driver::DmaBuffer& chunk : chunks_.view()) chunk.clean();
}

void NvGspPagedMemory::invalidate() const {
  for (const driver::DmaBuffer& chunk : chunks_.view()) chunk.invalidate();
}

// --- NvGspRadix3

bool NvGspRadix3::build(const NvGspPagedMemory& memory) {
  release();
  const uint64_t pages = memory.page_count();
  if (pages == 0 || memory.size() > kMaxBytes) [[unlikely]] return false;
  const uint64_t level2_pages = (pages + kEntriesPerPage - 1) / kEntriesPerPage;
  if (!level0_.allocate(allocator_, kGspPageBytes, kGspPageBytes) || !level1_.allocate(allocator_, kGspPageBytes, kGspPageBytes) ||
      !level2_.allocate(allocator_, level2_pages * kGspPageBytes, kGspPageBytes)) [[unlikely]] {
    release();
    return false;
  }
  const ByteView level2 = level2_.view();
  for (uint64_t i = 0; i < pages; ++i) put64(level2, i * 8, memory.page_address(i));
  const ByteView level1 = level1_.view();
  for (uint64_t i = 0; i < level2_pages; ++i) put64(level1, i * 8, level2_.bus() + i * kGspPageBytes);
  put64(level0_.view(), 0, level1_.bus());
  level2_.clean();
  level1_.clean();
  level0_.clean();
  pages_ = pages;
  return true;
}

void NvGspRadix3::release() {
  level0_.release();
  level1_.release();
  level2_.release();
  pages_ = 0;
}

uint64_t NvGspRadix3::translate(uint64_t offset) const {
  if (!built()) return 0;
  const uint64_t page = offset / kGspPageBytes;
  if (page >= pages_) return 0;
  const uint64_t level1 = get64(level0_.view(), 0);
  // The table's own addresses are bus addresses of memory this object owns: read them through its views, not by dereferencing.
  if (level1 != level1_.bus()) return 0;
  const uint64_t level2 = get64(level1_.view(), (page / kEntriesPerPage) * 8);
  if (level2 < level2_.bus() || level2 - level2_.bus() >= level2_.size()) return 0;
  const uint64_t entry = get64(level2_.view(), (level2 - level2_.bus()) + (page % kEntriesPerPage) * 8);
  return entry + offset % kGspPageBytes;
}

}  // namespace hardware::nv_gsp
