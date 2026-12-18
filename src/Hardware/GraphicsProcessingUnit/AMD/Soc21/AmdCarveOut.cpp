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

#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdCarveOut.hpp"
#include "Hardware/VideoCodec/AMD/AmdVcnWorkMemory.hpp"

namespace hardware {

namespace {
constexpr uint64_t kPage = 4096;
// An access outside its block is a driver bug, never something the device did: it stops the system, as the view checks do.
void check(const AmdCarveOut::Block& b, uint64_t offset, uint64_t bytes) {
  if (bytes > b.bytes || offset > b.bytes - bytes) [[unlikely]] bounds_violation("AmdCarveOut::Block", offset, b.bytes);
}
}  // namespace

AmdCarveOut::Block AmdCarveOut::allocate(uint64_t bytes, uint64_t alignment) {
  Block b;
  if (!valid() || bytes == 0 || alignment < kPage || (alignment & (alignment - 1)) != 0) [[unlikely]] return b;
  if (bytes > window_.length()) [[unlikely]] return b;
  const uint64_t size = (bytes + kPage - 1) & ~(kPage - 1);
  // Aligned in the GPU's addresses (where the PSP checks it): the window starts at mc_, so align mc_ + offset.
  const uint64_t start_mc = (mc_ + next_ + alignment - 1) & ~(alignment - 1);
  const uint64_t offset = start_mc - mc_;
  if (offset > window_.length() || size > window_.length() - offset) [[unlikely]] return b;
  b.offset = offset;
  b.mc = start_mc;
  b.physical = physical_ + offset;
  b.bytes = size;
  next_ = offset + size;
  return b;
}

void AmdCarveOut::write32(const Block& b, uint64_t offset, uint32_t value) const {
  check(b, offset, 4);
  window_.write32(b.offset + offset, value);
}

uint32_t AmdCarveOut::read32(const Block& b, uint64_t offset) const {
  check(b, offset, 4);
  return window_.read32(b.offset + offset);
}

void AmdCarveOut::write_bytes(const Block& b, uint64_t offset, ConstByteView data) const {
  check(b, offset, data.size());
  mmio_write_bytes(window_, b.offset + offset, data);
}

void AmdCarveOut::read_bytes(const Block& b, uint64_t offset, ByteView out) const {
  check(b, offset, out.size());
  mmio_read_bytes(window_, b.offset + offset, out);
}

void AmdCarveOut::fill(const Block& b, uint64_t offset, uint64_t bytes, uint8_t value) const {
  check(b, offset, bytes);
  mmio_fill(window_, b.offset + offset, bytes, value);
}

void AmdCarveOut::flush_cpu_caches() const {
#if defined(__x86_64__)
  // clflush works on the line of a linear address whatever its memory type, so the uncached 1:1 window's own addresses do. The cast is only to give the
  // instruction that address: nothing is read or written through the pointer.
  constexpr uint64_t kLine = 64;
  const uint64_t start = window_.address() & ~(kLine - 1), end = window_.address() + window_.length();
  for (uint64_t at = start; at < end; at += kLine) __builtin_ia32_clflush(reinterpret_cast<const void*>(at));
  __builtin_ia32_mfence();
#endif
}

}  // namespace hardware
