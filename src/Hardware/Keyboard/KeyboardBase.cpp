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

#include "Hardware/Keyboard/KeyboardBase.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

void KeyboardBase::push(uint8_t usage, bool pressed) {
  if (usage >= key::kLeftControl && usage <= key::kRightGui) {
    const uint8_t bit = 1u << (usage - key::kLeftControl);
    modifiers_ = pressed ? (modifiers_ | bit) : (modifiers_ & ~bit);
  }
  if (const uint8_t lock = lock_of_key(usage)) {
    const bool toggle = pressed && !(locks_held_ & lock);
    locks_held_ = pressed ? (locks_held_ | lock) : (locks_held_ & ~lock);
    if (toggle) __atomic_store_n(&locks_, static_cast<uint8_t>(locks_ ^ lock), __ATOMIC_RELEASE);
  }
  if (count_ == kCapacity) return;  // drop on overflow
  ArrayView<KeyEvent>{queue_}[(head_ + count_) % kCapacity] = KeyEvent{usage, pressed};
  ++count_;
}

void KeyboardBase::release_all() {
  kernel::ScopedMutex guard(mutex_);
  on_release_all();
}

void KeyboardBase::update_leds() {
  if (leds_shown_ == locks_) return;
  leds_shown_ = locks_;   // (also when the device refused: a keyboard that takes no LED commands is not asked again on every poll)
  (void)write_leds(locks_);
}

void KeyboardBase::set_locks(uint8_t locks) {
  kernel::ScopedMutex guard(mutex_);
  __atomic_store_n(&locks_, static_cast<uint8_t>(locks & lock_key::kAll), __ATOMIC_RELEASE);
  update_leds();
}

bool KeyboardBase::poll(KeyEvent* out) {
  kernel::ScopedMutex guard(mutex_);
  if (count_ == 0) {
    fetch();
    update_leds();   // (a lock key among what came: its LED, after the device has been read)
  }
  if (count_ == 0 || !out) return false;
  *out = ArrayView<KeyEvent>(queue_)[head_];
  head_ = (head_ + 1) % kCapacity;
  --count_;
  return true;
}

}  // namespace hardware
