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

// The DMC wakelock of display version 20 and later (docs/Hardware/Intel/DisplaySkylakeAndLater.md 6.5). With the wakelock enabled
// (Lunar Lake opt-in, Panther Lake and later by default) the DMC keeps the display in DC5/DC6/DC3CO while the driver runs; registers
// in the ranges of 6.5 are only reachable while the driver holds the lock:
//
//   take:     DMC_WAKELOCK1_CTL (0x8F140) REQ [31] = 1, wait ACK [15] = 1 (5 ms)
//   release:  REQ = 0, wait ACK = 0 (5 ms)
//   enabling DC:   DMC_WAKELOCK_CFG (0x8F1B0) ENABLE [31] = 1 right before writing a DC5/DC6/DC3CO value into DC_STATE_EN; take the
//                  lock at once if someone wanted it before
//   disabling DC:  take, DC_STATE_EN = 0, release (and release any lock still held), clear ENABLE
//
// IntelDisplaySklWakelock counts its users: the hardware lock is taken by the first user while a DC state is enabled and released by
// the last. IntelDisplaySklWakelockedRegisters is an IRegisterSpace over the raw one that takes the lock around each access to a
// covered register, so the rest of the unit can use it as if there were no DMC. The DC state code (D2) writes DC_STATE_EN through the
// raw space, between before_dc_enable() or begin_dc_disable() / end_dc_disable().
//
// Linux keeps the lock 5 ms after the last access to avoid churn; this object releases it with the last user (correct, only slower).
// Users must not hold a spin lock or run in an interrupt handler: the waits may sleep (the unit handles interrupts in a thread).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_display_skl {

// What DC_STATE_EN allows, as far as the wakelock cares.
enum class WakelockDcMode : uint8_t { None, Dc5Dc6, Dc3co };
enum class [[nodiscard]] WakelockStatus : uint8_t { Ok, AckTimeout, ReleaseTimeout, DeviceNotAnswering };
const char* wakelock_status_name(WakelockStatus status);

// The mode a DC_STATE_EN value enables ([1:0]: 1 DC5, 2 DC6, 3 DC3CO).
[[nodiscard]] WakelockDcMode wakelock_mode_of(uint32_t dc_state_en);
// Whether an access to `offset` needs the lock while `mode` is enabled (the ranges of 6.5, inclusive).
[[nodiscard]] bool wakelock_covers(uint32_t offset, WakelockDcMode mode);
// Whether the platform uses the wakelock by default: version 30 and later (on version 20 it is opt-in).
[[nodiscard]] constexpr bool wakelock_default(const DisplayInfo& info) { return info.version >= 30; }

class IntelDisplaySklWakelock {
 public:
  static constexpr uint32_t kCfg = 0x8F1B0, kCtl = 0x8F140;
  static constexpr uint32_t kCfgEnable = 1u << 31, kReq = 1u << 31, kAck = 1u << 15;
  static constexpr uint64_t kAckTimeoutUs = 5'000;

  // `use` false (versions below 20, or version 20 without the opt-in): every call is a no-op that succeeds, because then nothing
  // needs waking: the registers are always reachable.
  IntelDisplaySklWakelock(driver::IRegisterSpace& raw, driver::ITimeSource& time, bool use) : r_(raw), time_(time), use_(use) {}

  bool in_use() const { return use_; }
  WakelockDcMode mode() const;
  bool held() const;
  uint32_t users() const;

  // Before writing a DC5/DC6/DC3CO value into DC_STATE_EN: sets ENABLE and records the mode; takes the lock if users are waiting.
  // A value enabling none of them changes nothing.
  [[nodiscard]] WakelockStatus before_dc_enable(uint32_t dc_state_en);
  // Before writing DC_STATE_EN = 0: takes the lock (as a user) if a DC state is enabled.
  [[nodiscard]] WakelockStatus begin_dc_disable();
  // After it: drops that user, releases the hardware lock if it is still held (other users or not), mode None, clears ENABLE.
  [[nodiscard]] WakelockStatus end_dc_disable();

  // A user: the lock is taken by the first user while a DC state is enabled. On failure the user is not counted.
  [[nodiscard]] WakelockStatus get();
  [[nodiscard]] WakelockStatus put();
  // get() only when `offset` is covered in the mode enabled now (decided under the lock); *counted says whether a user was added
  // (then put() follows the access).
  [[nodiscard]] WakelockStatus get_if_covered(uint64_t offset, bool* counted);

 private:
  WakelockStatus take_locked();
  WakelockStatus release_locked();

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  const bool use_;
  mutable kernel::Mutex mutex_;
  WakelockDcMode mode_ = WakelockDcMode::None;
  bool held_ = false, disable_user_ = false;
  uint32_t users_ = 0;
};

// An IRegisterSpace that wakes the DMC around accesses to covered registers. An access whose wake failed still goes ahead (the
// interface cannot fail); it is counted in wake_failures() so that the caller can report it.
class IntelDisplaySklWakelockedRegisters final : public driver::IRegisterSpace {
 public:
  IntelDisplaySklWakelockedRegisters(driver::IRegisterSpace& raw, IntelDisplaySklWakelock& wakelock) : raw_(raw), wakelock_(wakelock) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return raw_.length(); }
  uint32_t wake_failures() const { return __atomic_load_n(&wake_failures_, __ATOMIC_RELAXED); }

 private:
  bool wake(uint64_t offset);
  void sleep(bool counted);

  driver::IRegisterSpace& raw_;
  IntelDisplaySklWakelock& wakelock_;
  uint32_t wake_failures_ = 0;
};

}  // namespace hardware::intel_display_skl
