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

// Every VR device of the machine: the Lighthouse headsets' sensor devices and the Watchman dongles with their controllers and trackers,
// those plugged in at start-up and later. A thread polls them every 2 ms (step() does one round, for tests and machines without threads)
// and looks for new ones eight times a second. One mutex covers the devices, so a reader never meets a device being polled or dropped.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Usb/IUsbBus.hpp"
#include "Hardware/Bus/Usb/UsbPortWatcher.hpp"
#include "Hardware/VirtualReality/IVrDevice.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace kernel { struct Thread; }

namespace hardware {

struct VrDeviceInfo {
  vr::DeviceKind kind = vr::DeviceKind::Unknown;
  vr::Hand hand = vr::Hand::None;
  bool connected = false;
  char name[48] = {};
  char serial[32] = {};
};

class VrDeviceService {
 public:
  static constexpr uint32_t kMaxDevices = 16;
  static constexpr uint32_t kRoundsPerScan = 64;   // (a round is about 2 ms)

  // `usb` may be null: then only added devices are served.
  VrDeviceService(IUsbBus* usb, allocators::IAllocator& allocator);
  ~VrDeviceService();
  VrDeviceService(const VrDeviceService&) = delete;
  VrDeviceService& operator=(const VrDeviceService&) = delete;

  using Notifier = void (*)(void* context, StringView text);
  void set_notifier(Notifier notifier, void* context) { notifier_ = notifier; notifier_context_ = context; }

  [[nodiscard]] bool start();
  void stop();
  void step(bool scan);
  // A device from another driver; its index, or -1 when every place is taken.
  int32_t add(UniquePointer<IVrDevice> device);

  uint32_t count() const;
  [[nodiscard]] bool info(uint32_t index, VrDeviceInfo* out) const;
  [[nodiscard]] bool imu(uint32_t index, vr::ImuReading* latest, uint64_t* samples) const;
  [[nodiscard]] bool controller(uint32_t index, vr::ControllerState* out) const;
  [[nodiscard]] bool haptic(uint32_t index, uint32_t frequency_hz, uint16_t amplitude, uint32_t duration_ms);
  uint64_t pulses(uint32_t index) const;

  // Whether the device on a root port is one this service takes (so that the keyboard and mouse drivers leave its HID interfaces alone).
  static bool is_vr_device(IUsbHostController& host, uint32_t port);

 private:
  static void thread_main(void* self);
  void scan_all();                                        // (locked)
  void take_up(IUsbHostController& host, uint32_t port);  // (locked)
  void drop_gone();                                       // (locked)
  int32_t place(UniquePointer<IVrDevice> device);         // (locked)
  void notify(const char* name, const char* what);
  IVrDevice* at(uint32_t index) const;                    // (locked) the index-th device present, or null

  IUsbBus* usb_;
  allocators::IAllocator& allocator_;
  mutable kernel::Mutex mutex_;
  UniquePointer<IVrDevice> devices_[kMaxDevices];
  bool was_connected_[kMaxDevices] = {};
  UsbPortWatcher watcher_;
  Notifier notifier_ = nullptr;
  void* notifier_context_ = nullptr;
  kernel::Thread* thread_ = nullptr;
  bool stop_ = false;
  bool started_ = false;
};

}  // namespace hardware
