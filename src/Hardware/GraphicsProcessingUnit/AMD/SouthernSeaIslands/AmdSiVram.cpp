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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVram.hpp"

namespace hardware::amd_si {

uint64_t AmdSiVram::visible_bytes() const {
  const uint64_t window = window_.length();
  return window < vram_bytes_ ? window : vram_bytes_;
}

bool AmdSiVram::visible(uint64_t mc_address, uint64_t bytes) const {
  if (mc_address < mc_start_) [[unlikely]] return false;
  const uint64_t offset = mc_address - mc_start_;
  const uint64_t size = visible_bytes();
  return offset <= size && bytes <= size - offset;
}

bool AmdSiVram::reset(uint64_t reserved_low) {
  kernel::ScopedMutex lock(mutex_);
  const uint64_t size = visible_bytes();
  if (reserved_low >= size) [[unlikely]] return false;
  if (mc_start_ > ~uint64_t{0} - size) [[unlikely]] return false;
  return ranges_.reset(mc_start_ + reserved_low, size - reserved_low);
}

bool AmdSiVram::reserve(uint64_t mc_address, uint64_t bytes) {
  kernel::ScopedMutex lock(mutex_);
  return ranges_.reserve(mc_address, bytes);
}

Optional<uint64_t> AmdSiVram::allocate(uint64_t bytes, uint64_t alignment) {
  if (bytes == 0 || (bytes & 3) != 0 || alignment < 4) [[unlikely]] return {};
  kernel::ScopedMutex lock(mutex_);
  const Optional<uint64_t> at = ranges_.allocate(bytes, alignment);
  if (!at.has_value()) return {};
  if (!fill_locked(at.value(), bytes, 0)) [[unlikely]] {
    (void)ranges_.release(at.value());
    return {};
  }
  return at;
}

bool AmdSiVram::release(uint64_t mc_address) {
  kernel::ScopedMutex lock(mutex_);
  return ranges_.release(mc_address);
}

bool AmdSiVram::write32(uint64_t mc_address, uint32_t value) {
  if ((mc_address & 3) != 0 || !visible(mc_address, 4)) [[unlikely]] return false;
  window_.write32(mc_address - mc_start_, value);
  return true;
}

bool AmdSiVram::read32(uint64_t mc_address, uint32_t* value) {
  if ((mc_address & 3) != 0 || !visible(mc_address, 4)) [[unlikely]] return false;
  *value = window_.read32(mc_address - mc_start_);
  return true;
}

bool AmdSiVram::write64(uint64_t mc_address, uint64_t value) {
  if ((mc_address & 7) != 0 || !visible(mc_address, 8)) [[unlikely]] return false;
  window_.write64_split(mc_address - mc_start_, value);
  return true;
}

bool AmdSiVram::read64(uint64_t mc_address, uint64_t* value) {
  if ((mc_address & 7) != 0 || !visible(mc_address, 8)) [[unlikely]] return false;
  *value = window_.read64_split(mc_address - mc_start_);
  return true;
}

bool AmdSiVram::fill_locked(uint64_t mc_address, uint64_t bytes, uint32_t value) {
  if ((mc_address & 3) != 0 || (bytes & 3) != 0 || !visible(mc_address, bytes)) [[unlikely]] return false;
  const uint64_t first = mc_address - mc_start_;
  for (uint64_t at = 0; at < bytes; at += 4) window_.write32(first + at, value);
  return true;
}

bool AmdSiVram::fill32(uint64_t mc_address, uint64_t bytes, uint32_t value) {
  kernel::ScopedMutex lock(mutex_);
  return fill_locked(mc_address, bytes, value);
}

uint64_t AmdSiVram::free_bytes() {
  kernel::ScopedMutex lock(mutex_);
  return ranges_.free_bytes();
}

}  // namespace hardware::amd_si
