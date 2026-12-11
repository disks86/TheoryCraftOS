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
// The Smart Cards service: finds the USB CCID readers of the machine (those present at start-up and those plugged in later), gives each slot to
// the resource manager as a reader, takes it back when the reader is pulled out, and has the manager look at the readers for cards coming and
// going (every kPollMs on its thread, "smart-cards"). The system's manager is reached with system_smart_cards() (the Remote Desktop
// redirection uses it).
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Usb/IUsbBus.hpp"
#include "Hardware/Bus/Usb/UsbPortWatcher.hpp"
#include "ObjectContainer/List.hpp"
#include "SmartCard/Ccid.hpp"
#include "SmartCard/SmartCardManager.hpp"

namespace kernel { struct Thread; }

namespace smartcard {

class SmartCardService {
 public:
  static constexpr uint32_t kPollMs = 200, kScanMs = 1000;

  SmartCardService(allocators::IAllocator& allocator, hardware::IUsbBus* usb, SmartCardManager& manager)
      : allocator_(allocator), usb_(usb), manager_(manager), devices_(allocator), watcher_(usb) {}
  ~SmartCardService();
  SmartCardService(const SmartCardService&) = delete;
  SmartCardService& operator=(const SmartCardService&) = delete;

  // Takes up the readers present now; returns how many (devices).
  uint32_t initialize();
  // Takes up readers plugged in since the last look and lets go of those pulled out; returns how many came or went. One thread at a time.
  uint32_t scan();
  [[nodiscard]] bool start_service();
  void stop_service();
  uint32_t device_count() const { return static_cast<uint32_t>(devices_.count()); }

 private:
  bool take_up(hardware::IUsbHostController& host, uint32_t port);
  static void service_main(void* self);

  allocators::IAllocator& allocator_;
  hardware::IUsbBus* usb_;
  SmartCardManager& manager_;
  List<UniquePointer<CcidDevice>> devices_;
  hardware::UsbPortWatcher watcher_;
  kernel::Thread* service_ = nullptr;
  bool stop_ = false;
};

// The system's resource manager (null until the service is set up).
SmartCardManager* system_smart_cards();
void set_system_smart_cards(SmartCardManager* manager);

}  // namespace smartcard
