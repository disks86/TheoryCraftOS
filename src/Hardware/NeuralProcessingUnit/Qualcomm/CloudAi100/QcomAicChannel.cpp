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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicChannel.hpp"

namespace hardware::qcom_aic {

bool QcomAicDumpBuffer::begin(uint64_t total_bytes) {
  kernel::ScopedMutex lock(mutex_);
  if (total_bytes == 0 || total_bytes > limit_) [[unlikely]] {
    __atomic_fetch_add(&refused_, 1u, __ATOMIC_RELAXED);
    return false;
  }
  // A new dump replaces the last one: the card is crashing again, and the newer state is the one that matters.
  ready_ = false;
  ByteBuffer& data = data_.emplace(allocator_);
  if (!data.reserve_more(total_bytes)) [[unlikely]] {
    data_.reset();
    __atomic_fetch_add(&refused_, 1u, __ATOMIC_RELAXED);
    return false;
  }
  expected_ = total_bytes;
  collecting_ = true;
  return true;
}

bool QcomAicDumpBuffer::append(ConstByteView bytes) {
  kernel::ScopedMutex lock(mutex_);
  if (!collecting_ || !data_.has_value()) [[unlikely]] return false;
  ByteBuffer& data = data_.value();
  if (bytes.size() > expected_ - data.size()) [[unlikely]] return false;   // more than was announced
  return data.append(bytes);
}

void QcomAicDumpBuffer::end(bool complete) {
  kernel::ScopedMutex lock(mutex_);
  if (!collecting_) [[unlikely]] return;
  collecting_ = false;
  if (complete && data_.has_value() && data_.value().size() == expected_) {
    ready_ = true;
    __atomic_fetch_add(&complete_, 1u, __ATOMIC_RELAXED);
    return;
  }
  data_.reset();
  __atomic_fetch_add(&abandoned_, 1u, __ATOMIC_RELAXED);
}

bool QcomAicDumpBuffer::copy_last(ByteBuffer& out) {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_ || !data_.has_value()) return false;
  out.clear();
  return out.append(data_.value().view());
}

bool QcomAicDumpBuffer::has_dump() {
  kernel::ScopedMutex lock(mutex_);
  return ready_;
}

}  // namespace hardware::qcom_aic
