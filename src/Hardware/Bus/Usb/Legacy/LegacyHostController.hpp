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
#include "Kernel/Delay.hpp"
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Bus/Usb/Hub/UsbHubTree.hpp"
#include "Hardware/Bus/Usb/IUsbHostController.hpp"
#include "Kernel/Sync.hpp"
#include "uefi.hpp"

namespace hardware {

// What UHCI and OHCI have in common: both are USB 1.1 controllers (low and full
// speed) whose root ports each carry at most one device, enumerated the same way.
// The base does the enumeration sequence and the control-request API; a derived
// controller supplies the pipe handling and the root-port logic.
// The part UHCI and OHCI share: the standard device requests, enumeration, the hubs behind their root ports (full-speed hubs, with low-
// and full-speed devices; the controller sends the preamble for a low-speed device behind one by itself) and hot-plug, on the root
// ports and the hubs' ports. Devices behind hubs get the handles ("ports") after the root ports.
class LegacyHostController : public IUsbHostController, private IUsbHubHost {
 public:
  static constexpr uint32_t kMaxRootPorts = 15;
  static constexpr uint32_t kMaxHandles = kMaxRootPorts + UsbHubTree::kMaxDevices;

  bool supports_hotplug() const override { return true; }
  bool poll_hotplug(UsbHotplugEvent* event) override;
  uint32_t port_generation(uint32_t port) const override;
  bool device_descriptor(uint32_t port, UsbDeviceDescriptor* out) const override;
  bool configuration_descriptor(uint32_t port, ByteView buffer, uint16_t* length) const override;
  bool set_configuration(uint32_t port, uint8_t configuration) override;
  bool control_out(uint32_t port, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index) override;
  bool control_in(uint32_t port, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index,
                  ByteView buffer) override;

 protected:
  struct DeviceState {
    bool present = false;
    bool low_speed = false;
    uint8_t address = 0;
    uint16_t max_packet0 = 8;
    UsbDeviceDescriptor descriptor{};
    uint8_t config[256] = {};
    uint16_t config_length = 0;
    uint8_t configuration = 0;
  };

  LegacyHostController(const IPciBus& pci, const PciDeviceInfo& device, allocators::IAllocator& allocator,
                       efi::SystemTable* st)
      : pci_(pci), device_(device), allocator_(allocator), st_(st) {}
  ~LegacyHostController() = default;

  // The device slot of a root port, or null if the port does not exist.
  virtual DeviceState* state(uint32_t port) const = 0;
  // One control transfer on the device's default pipe. With `data_in`, the data
  // stage reads data.size() bytes (at most 4096) into `data`; otherwise there is no
  // data stage and `data` is empty.
  virtual bool control_transfer(uint32_t port, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index,
                                ByteView data, bool data_in) = 0;
  // Creates the default pipe at address 0 and the state's max_packet0.
  virtual bool open_control_pipe(uint32_t port) = 0;
  virtual void update_control_pipe(uint32_t port, uint8_t address, uint16_t max_packet) = 0;
  // Throws away everything the controller holds for a device.
  virtual void close_device(uint32_t port) = 0;

  // Address 0 -> descriptor -> SET_ADDRESS -> descriptors. True if the device is usable (its generation moved).
  bool enumerate_device(uint32_t port, bool low_speed);
  // Lets go of an enumerated device (its generation moves).
  void release_device(uint32_t port);
  // Root ports: a device plugged in or out since the last look, at most one (called with the lock held). The controller's own registers.
  virtual bool poll_root_ports(UsbHotplugEvent* event) = 0;
  // A handle of a device behind a hub: as it was enumerated.
  bool child_port_info(uint32_t port, UsbPortInfo* out) const;
  bool is_handle(uint32_t port) const { return port < root_port_count() || hubs_.is_child_handle(port); }
  uint32_t handle_count() const { return root_port_count() ? hubs_.handle_count() : 0; }

  // IUsbHubHost (root_port_count() comes from the controller).
  IUsbHostController& hub_controller() override { return *this; }
  bool configure_hub(uint32_t handle, const UsbHubSetup& setup) override;
  bool enumerate_child(uint32_t handle, const UsbDeviceLocation& location) override;
  void release_child(uint32_t handle) override;
  void hub_sleep_ms(uint32_t ms) override { delay_us(uint64_t{ms} * 1000); }
  void delay_us(uint64_t us) const { hardware::delay_us(us); }

  mutable kernel::Mutex lock_;  // one thread in the controller at a time
  const IPciBus& pci_;
  PciDeviceInfo device_;
  allocators::IAllocator& allocator_;
  efi::SystemTable* st_;
  UsbHubTree hubs_{*this};
  uint32_t generation_[kMaxHandles] = {};
};

}  // namespace hardware
