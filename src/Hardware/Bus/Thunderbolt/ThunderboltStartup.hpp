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

// Brings a Thunderbolt / USB4 controller up on a thread of its own, so that nothing waits for one that does not answer (2 seconds) or for a cable whose link is slow to come up.
//
//   if (driver.attach(pci, device, mapper)) { startup = make(driver); startup->begin(); }
//   ...in a loop: if (startup && startup->finished()) { outcome = startup->finish(); startup = {}; ... }
//
// Between begin() and finish() the driver belongs to the thread: nobody else calls it.
#pragma once
#include "Hardware/Bus/Thunderbolt/ThunderboltDriver.hpp"
#include "Kernel/Thread.hpp"

namespace hardware {

class ThunderboltStartup {
 public:
  explicit ThunderboltStartup(ThunderboltDriver& driver) : driver_(driver) {}
  ~ThunderboltStartup() { (void)finish(); }
  ThunderboltStartup(const ThunderboltStartup&) = delete;
  ThunderboltStartup& operator=(const ThunderboltStartup&) = delete;

  // Starts the thread; without one (threads are not running, or none could be made) the controller is brought up here and now. Once only.
  void begin() {
    if (begun_) [[unlikely]] return;
    begun_ = true;
    if (kernel::running()) thread_ = kernel::spawn(&thread_main, this, "thunderbolt");
    if (!thread_) run();
  }
  // Whether the controller is up or has failed: finish() does not wait any more.
  bool finished() const { return __atomic_load_n(&finished_, __ATOMIC_ACQUIRE); }
  // Waits for the thread (every wait of the bring-up is bounded) and hands the driver back to the caller.
  ThunderboltDriver::Outcome finish() {
    if (thread_) {
      kernel::join(thread_);
      thread_ = nullptr;
    }
    return driver_.outcome();
  }

 private:
  static void thread_main(void* self) { static_cast<ThunderboltStartup*>(self)->run(); }
  void run() {
    (void)driver_.bring_up();                                  // (the driver keeps the outcome)
    __atomic_store_n(&finished_, true, __ATOMIC_RELEASE);
  }
  ThunderboltDriver& driver_;
  kernel::Thread* thread_ = nullptr;
  bool begun_ = false, finished_ = false;
};

}  // namespace hardware
