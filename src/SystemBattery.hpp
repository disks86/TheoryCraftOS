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

// The battery for the desktop (desktop::IBatterySettings): its charge, read through a function the system gives (SystemMonitor::battery(),
// in the running system), and the firmware's charge limit, whichever the machine has (LaptopChargeLimit's ThinkPad, IdeaPad or ASUS, or a
// FrameworkChargeLimitControl or SteamDeckChargeLimitControl). A limit that the firmware took is kept in the IChargeLimitStore (the system
// settings, "power" / "battery_charge_limit"), and restore() gives it back to the firmware at the next start.
//
// Everything is set up before the desktop is given it. After that the desktop's threads call it: one firmware call runs at a time.
#pragma once
#include "Desktop/BatteryStatus.hpp"
#include "Hardware/EmbeddedController/ChromeEc/ChromeEcStack.hpp"
#include "Hardware/Platform/Laptop/LaptopChargeLimit.hpp"
#include "Kernel/Sync.hpp"

class SystemBattery final : public desktop::IBatterySettings {
 public:
  using StatusReader = desktop::TaskBattery (*)(void* context);

  explicit SystemBattery(hardware::IChargeLimitStore& store) : store_(store) {}
  SystemBattery(const SystemBattery&) = delete;
  SystemBattery& operator=(const SystemBattery&) = delete;

  void set_status_reader(StatusReader reader, void* context) { reader_ = reader; reader_context_ = context; }
  // The firmware's charge limit (nullptr: none). It must outlive this.
  void set_control(hardware::ILaptopChargeLimit* control) { control_ = control; known_ = Optional<uint8_t>(); }
  hardware::ILaptopChargeLimit* control() const { return control_; }
  // Gives the firmware the limit the store kept. False when there is no control, nothing was kept, or the firmware refused.
  [[nodiscard]] bool restore();

  desktop::TaskBattery status() override;
  desktop::BatteryChargeLimit charge_limit() override;
  bool set_charge_limit(uint8_t percent) override;

 private:
  hardware::IChargeLimitStore& store_;
  StatusReader reader_ = nullptr;
  void* reader_context_ = nullptr;
  hardware::ILaptopChargeLimit* control_ = nullptr;
  kernel::Mutex mutex_;                      // (one firmware call at a time)
  Optional<uint8_t> known_;                  // the last limit set, for a firmware that cannot be asked
};
