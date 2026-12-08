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
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Bus/Usb/Ehci/EhciRegisters.hpp"
#include "Hardware/Bus/Usb/Hub/UsbHubTree.hpp"
#include "Hardware/Bus/Usb/IUsbHostController.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/ByteStream.hpp"
#include "uefi.hpp"

namespace hardware {

// Polling EHCI driver for USB 2.0 controllers. initialize() takes the controller
// from the firmware, resets and starts it, routes every port to it and, for each
// high-speed device on a root port, resets the port, assigns an address and reads
// its descriptors. Low- and full-speed devices on root ports are handed to the
// companion controller (UHCI or OHCI). Hubs are taken up by the hub driver
// (UsbHubTree): devices behind them get the handles ("ports") after the root
// ports, and low- and full-speed ones behind a high-speed hub are reached with
// split transactions through its transaction translator. Root ports are watched
// for devices plugged in and out (poll_hotplug).
//
// Control and bulk transfers use the asynchronous schedule (one queue head per
// endpoint, linked in once and left there); interrupt endpoints use the
// periodic schedule, polled once per frame. Everything is polled, interrupts
// stay off. shutdown() resets the controller and hands it back to the firmware.
class EhciController final : public IUsbHostController, private IUsbHubHost {
 public:
  static constexpr uint32_t kMaxPorts = 15;
  static constexpr uint32_t kMaxHandles = kMaxPorts + UsbHubTree::kMaxDevices;   // root ports, then devices behind hubs

  EhciController(const IPciBus& pci, const PciDeviceInfo& device, allocators::IAllocator& allocator,
                 efi::SystemTable* st)
      : pci_(pci), device_(device), allocator_(allocator), st_(st) {}

  const char* name() const override { return "EHCI controller"; }
  bool initialize() override;
  void shutdown() override;

  UsbControllerKind kind() const override { return UsbControllerKind::Ehci; }
  uint32_t port_count() const override { return ports_ ? hubs_.handle_count() : 0; }
  bool supports_hotplug() const override { return true; }
  bool poll_hotplug(UsbHotplugEvent* event) override;
  uint32_t port_generation(uint32_t port) const override;
  bool port_info(uint32_t port, UsbPortInfo* out) const override;
  bool device_descriptor(uint32_t port, UsbDeviceDescriptor* out) const override;
  bool configuration_descriptor(uint32_t port, ByteView buffer, uint16_t* length) const override;
  bool set_configuration(uint32_t port, uint8_t configuration) override;
  bool control_out(uint32_t port, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index) override;
  bool control_in(uint32_t port, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index,
                  ByteView buffer) override;
  bool start_interrupt_in(uint32_t port, uint8_t endpoint_address, uint16_t max_packet, uint8_t interval) override;
  bool poll_interrupt_in(uint32_t port, uint8_t endpoint_address, ByteView buffer, uint16_t* length) override;
  bool start_bulk_in_stream(uint32_t port, uint8_t endpoint_address, uint16_t max_packet) override;
  bool start_bulk_endpoint(uint32_t port, uint8_t endpoint_address, uint16_t max_packet) override;
  bool bulk_transfer(uint32_t port, uint8_t endpoint_address, ByteView data, uint32_t* transferred) override;
  bool reset_bulk_endpoint(uint32_t port, uint8_t endpoint_address) override;

 private:
  static constexpr uint32_t kMaxEndpoints = 8;
  static constexpr uint32_t kPoolQtds = 8;
  static constexpr uint32_t kFrameListEntries = 1024;
  static constexpr uint32_t kChunkBytes = 16384;  // always fits five pages

  struct Endpoint {
    bool active = false;
    bool interrupt = false;
    bool periodic = false;  // its queue head is in the periodic schedule (else the asynchronous one)
    uint8_t address = 0;  // USB endpoint address
    uint16_t max_packet = 0;
    ehci::Qh* qh = nullptr;
    ehci::Qtd* qtd = nullptr;  // interrupt endpoints: the one outstanding transfer
    ByteView buffer;
  };

  struct Device {
    bool present = false;
    uint8_t address = 0;
    UsbSpeed speed = UsbSpeed::High;
    uint8_t tt_address = 0, tt_port = 0;   // full and low speed: the high-speed hub (USB address) and port whose translator serves it
    uint32_t root_port = 0;
    ehci::Qh* control_qh = nullptr;
    UsbDeviceDescriptor descriptor{};
    uint8_t config[256] = {};
    uint16_t config_length = 0;
    uint8_t configuration = 0;
    Endpoint endpoints[kMaxEndpoints];
  };

  // Bring-up.
  bool take_ownership();
  bool reset();
  bool setup_memory();
  bool start();

  // Ports and devices.
  uint64_t port_register(uint32_t port) const { return op_ + ehci::kOpPortSc + uint64_t{port} * 4; }
  bool reset_port(uint32_t port);
  bool enumerate_port(uint32_t port);
  bool enumerate_device(uint32_t handle, Device& d);   // the device is reset and enabled at address 0; releases it on failure
  void release_device(Device& d);
  bool poll_root_ports(UsbHotplugEvent* event);   // with the lock held
  bool handle_valid(uint32_t handle) const { return handle < ports_ || hubs_.is_child_handle(handle); }

  // IUsbHubHost: the hub driver's way in.
  IUsbHostController& hub_controller() override { return *this; }
  uint32_t root_port_count() const override { return ports_; }
  bool configure_hub(uint32_t handle, const UsbHubSetup& setup) override;
  bool enumerate_child(uint32_t handle, const UsbDeviceLocation& location) override;
  void release_child(uint32_t handle) override;
  void hub_sleep_ms(uint32_t ms) override { delay_us(uint64_t{ms} * 1000); }

  // Queue heads and transfer descriptors.
  ehci::Qh* make_queue_head(const Device& d, uint8_t address, uint8_t endpoint, uint16_t max_packet, bool control);
  void link_async(ehci::Qh* qh);
  void link_periodic(ehci::Qh* qh);
  // Take a queue head out of its schedule and wait until the controller holds no pointer to it, so it can be freed.
  void unlink_async(ehci::Qh* qh);
  void unlink_periodic(ehci::Qh* qh);
  void free_queue_head(ehci::Qh* qh);
  void recover_queue_head(ehci::Qh* qh);
  bool start_in_queue(uint32_t port, uint8_t endpoint_address, uint16_t max_packet, bool periodic);
  void fill_qtd(ehci::Qtd* qtd, uint32_t pid, uint64_t data, uint32_t bytes, uint32_t toggle, bool interrupt_on_complete);
  bool run(ehci::Qh* qh, ArrayView<ehci::Qtd> descriptors, uint32_t timeout_ms, uint32_t* remaining);
  ByteView control_data() const { return buffer_.subview(4096, 4096); }  // data stage area of control transfers
  bool control(Device& d, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index, uint16_t length,
               bool data_in);
  Endpoint* find_endpoint(Device& d, uint8_t address);

  bool reachable(const void* p, uint64_t length) const;
  void delay_us(uint64_t us) const;
  bool wait_for(uint64_t address, uint32_t mask, uint32_t value, uint32_t timeout_ms);

  const IPciBus& pci_;
  PciDeviceInfo device_;
  allocators::IAllocator& allocator_;
  efi::SystemTable* st_;

  uint64_t cap_ = 0, op_ = 0;
  uint32_t ports_ = 0;
  bool address64_ = false;
  bool owns_controller_ = false;
  mutable kernel::Mutex lock_;  // one thread in the controller at a time
  bool running_ = false;

  ehci::Qh* async_head_ = nullptr;
  ArrayView<ehci::Qtd> pool_;  // kPoolQtds descriptors for the one synchronous transfer in flight
  ArrayView<uint32_t> frame_list_;
  ehci::Qh* periodic_first_ = nullptr;
  ByteView buffer_;  // control transfers: setup packet at 0, data page from 4096
  Device devices_[kMaxHandles];
  uint32_t generation_[kMaxHandles] = {};   // bumped when a device on the port (handle) is enumerated or released
  bool replugged_[kMaxPorts] = {};          // a root port whose device was replaced between two looks
  UsbHubTree hubs_{*this};
};

}  // namespace hardware
