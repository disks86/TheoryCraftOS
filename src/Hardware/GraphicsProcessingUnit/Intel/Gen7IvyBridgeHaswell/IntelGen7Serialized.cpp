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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Serialized.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::intel_gen7 {

namespace {

// One pause of the waiting loop: the x86 spin-wait hint (the unit is built for x86-64 only).
inline void spin_pause() { __builtin_ia32_pause(); }

}  // namespace

void IntelGen7SerializedBar::lock() {
  if (try_lock()) return;
  __atomic_fetch_add(&contended_, 1u, __ATOMIC_RELAXED);
  uint32_t spins = 0;
  for (;;) {
    // Spin on a plain load and try the exchange only when the lock looks free (no read-modify-write while it is held).
    while (__atomic_load_n(&locked_, __ATOMIC_RELAXED)) {
      if (++spins < kSpinsBeforeYield) {
        spin_pause();
      } else {
        spins = 0;
        kernel::yield();
      }
    }
    if (try_lock()) return;
  }
}

uint64_t IntelGen7SerializedBar::read(uint64_t offset, uint8_t bytes) {
  lock();
  const uint64_t value = bar_->read(offset, bytes);
  unlock();
  return value;
}

void IntelGen7SerializedBar::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  lock();
  bar_->write(offset, bytes, value);
  unlock();
}

bool IntelGen7SerializedBar::try_read32(uint32_t offset, uint32_t* value) {
  if (!try_lock()) {
    __atomic_fetch_add(&try_failures_, 1u, __ATOMIC_RELAXED);
    return false;
  }
  *value = static_cast<uint32_t>(bar_->read(offset, 4));
  unlock();
  return true;
}

bool IntelGen7SerializedBar::try_write32(uint32_t offset, uint32_t value) {
  if (!try_lock()) {
    __atomic_fetch_add(&try_failures_, 1u, __ATOMIC_RELAXED);
    return false;
  }
  bar_->write(offset, 4, value);
  unlock();
  return true;
}

}  // namespace hardware::intel_gen7
