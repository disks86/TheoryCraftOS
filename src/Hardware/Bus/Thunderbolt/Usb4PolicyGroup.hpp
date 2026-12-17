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

// The connection policies of a machine with several USB4 controllers, for whoever asks the user: the next device that waits behind any of them, and an answer for the policy whose
// device it is about. The policies have to outlive the group's use. add() comes first; the other calls may come from any thread.
#pragma once
#include "Hardware/Bus/Thunderbolt/Usb4Policy.hpp"

namespace hardware {

class Usb4PolicyGroup {
 public:
  static constexpr uint32_t kMost = 8;
  // False if there is no room.
  [[nodiscard]] bool add(Usb4Policy& policy) {
    if (count_ == kMost) [[unlikely]] return false;
    policies_[count_++] = &policy;
    return true;
  }
  [[nodiscard]] bool next_request(Usb4DeviceInfo* out) const {
    for (uint32_t i = 0; i < count_; ++i)
      if (policies_[i]->next_request(out)) return true;
    return false;
  }
  void approve(uint64_t uid, bool always) {
    for_owners(uid, [&](Usb4Policy& policy) { policy.approve(uid, always); });
  }
  void deny(uint64_t uid) {
    for_owners(uid, [&](Usb4Policy& policy) { policy.deny(uid); });
  }

 private:
  // (only to a policy that has the device: one whose controller sleeps would keep the answer, and let the device in unasked when it is plugged in there later)
  template <class Action>
  void for_owners(uint64_t uid, Action action) {
    for (uint32_t i = 0; i < count_; ++i) {
      Usb4DeviceInfo info;
      bool has = false;
      for (uint32_t d = 0; !has && policies_[i]->device(d, &info); ++d) has = info.uid == uid;
      if (has) action(*policies_[i]);
    }
  }
  Usb4Policy* policies_[kMost] = {};
  uint32_t count_ = 0;
};

}  // namespace hardware
