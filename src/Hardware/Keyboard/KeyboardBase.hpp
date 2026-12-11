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

#pragma once
#include "Kernel/Sync.hpp"
#include "Hardware/Keyboard/IKeyboard.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace hardware {

// Event queue, modifier and lock-key tracking shared by keyboards. A subclass implements
// fetch(), which reads whatever the device has and calls push() for each event, and write_leds() where the device has LEDs.
// A press of Caps Lock, Num Lock or Scroll Lock toggles its lock (a held key's auto-repeat does not); the LEDs are brought in line after
// the events of one fetch(), outside the device's reading.
class KeyboardBase : public IKeyboard {
 public:
  bool poll(KeyEvent* out) override;
  uint8_t modifiers() const override { return modifiers_; }
  uint8_t locks() const override { return __atomic_load_n(&locks_, __ATOMIC_ACQUIRE); }
  void set_locks(uint8_t locks) override;
  // The device is going away: queues a release for every key it still holds down, so nothing stays pressed in whoever reads the events.
  void release_all();

 protected:
  constexpr KeyboardBase() = default;
  ~KeyboardBase() = default;

  virtual void fetch() = 0;
  virtual void on_release_all() {}   // (with the lock held) push() the releases
  // Shows `locks` (lock_key:: bits) on the device's LEDs (with the lock held). False if the device did not take it (it is asked again at
  // the next change only). The default: a keyboard without LEDs. (PS/2 0xED, USB HID SET_REPORT, virtio-input EV_LED on the status queue,
  // Bluetooth HID the LED output report that HIDP or HID over GATT sends.)
  virtual bool write_leds(uint8_t locks) { (void)locks; return true; }
  void push(uint8_t usage, bool pressed);
  // Brings the LEDs in line with the state (with the lock held): for initialize().
  void update_leds();

 private:
  static constexpr uint32_t kCapacity = 64;
  KeyEvent queue_[kCapacity] = {};
  uint32_t head_ = 0, count_ = 0;
  uint8_t modifiers_ = 0;
  uint8_t locks_ = lock_key::kInitial;   // (written under mutex_, read by locks() from any thread)
  uint8_t locks_held_ = 0;               // the lock keys held down (their repeats toggle nothing)
  uint8_t leds_shown_ = 0xFF;            // what the LEDs were last set to (0xFF: not known)
  kernel::Mutex mutex_;  // polling threads take turns
};

}  // namespace hardware
