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
#include <stdint.h>
#include "Hardware/Bus/Usb/Hub/UsbHubDescriptors.hpp"
#include "Hardware/Bus/Usb/IUsbHostController.hpp"
#include "Hardware/Bus/Usb/UsbTypes.hpp"

namespace hardware {

// Where a device behind one or more hubs sits, in the terms a host controller needs to address it.
struct UsbDeviceLocation {
  uint32_t parent = 0;        // handle ("port") of the hub it is plugged into
  uint8_t parent_port = 0;    // that hub's port, from 1
  uint8_t tier = 0;           // hubs between the device and its root port (1..5)
  uint32_t root_port = 0;     // the root port (0-based) the chain starts at
  uint32_t route = 0;         // xHCI route string: the hub port at each tier, 4 bits a tier, the hub on the root port's in bits 3:0
  UsbSpeed speed = UsbSpeed::Unknown;
  // A low- or full-speed device behind a high-speed hub is reached through that hub's transaction translator (split transactions).
  bool translated = false;
  uint32_t tt_hub = 0;        // handle of the high-speed hub whose translator serves it
  uint8_t tt_port = 0;        // that hub's port (from 1) the chain leaves it by
  bool tt_multi = false;      // that hub has a translator per port
};

// What a host controller is told about a device once it is known to be a hub.
struct UsbHubSetup {
  uint8_t ports = 0;
  uint8_t think_time = 0;   // the translator's think time field (wHubCharacteristics 6:5)
  bool multi_tt = false;    // the hub runs one translator per port
  bool super_speed = false;
};

// The side of a host controller the hub driver works through. Devices are named by handles, the "ports" of IUsbHostController: the root
// ports first, then the handles of devices behind hubs. Each call takes the controller's lock itself, so the hub driver never calls them
// while holding it.
class IUsbHubHost {
 public:
  virtual IUsbHostController& hub_controller() = 0;
  virtual uint32_t root_port_count() const = 0;
  // Marks the device on `handle` as a hub (an xHCI slot's hub fields, an EHCI translator's think time). False if that failed.
  virtual bool configure_hub(uint32_t handle, const UsbHubSetup& setup) = 0;
  // Addresses the device that `location` describes, which a hub port has just reset and enabled, under the free handle `handle`, and
  // reads its descriptors. On success the device is enumerated there (its generation moved) exactly as one on a root port would be.
  virtual bool enumerate_child(uint32_t handle, const UsbDeviceLocation& location) = 0;
  // Lets go of the device on a hub handle (its slot or address and endpoints; the generation moves). Nothing happens on a free handle.
  virtual void release_child(uint32_t handle) = 0;
  virtual void hub_sleep_ms(uint32_t ms) = 0;

 protected:
  ~IUsbHubHost() = default;
};

// The hub class driver of one host controller. It finds the hubs among the devices the controller enumerated (on root ports and behind
// other hubs), configures and powers them, and follows their ports through the hub's status change pipe: a device plugged into a hub port
// is debounced, reset and handed to the controller to enumerate under a handle of its own (from root_port_count() on), so every class
// driver that walks the controller's ports finds it, and watches it through its port generation like any other. A device unplugged from a
// hub port, or one whose hub went away, is released, hubs below it first.
//
// One thread at a time calls poll() and settle() (the bus's hot-plug thread, or the controller's initialize() before anyone else can).
class UsbHubTree {
 public:
  static constexpr uint32_t kMaxHubs = 16;
  static constexpr uint32_t kMaxDevices = 64;      // handles for devices behind hubs (the hubs among them included)
  static constexpr uint32_t kMaxRootPorts = 64;

  explicit UsbHubTree(IUsbHubHost& host) : host_(host) {}

  // How many handles the controller has: its root ports and kMaxDevices more.
  uint32_t handle_count() const { return host_.root_port_count() + kMaxDevices; }
  bool is_child_handle(uint32_t handle) const {
    return handle >= host_.root_port_count() && handle < handle_count();
  }

  // Does the next piece of work: takes up a new hub, notices one that went away, or follows one change on a hub port. Reports a device
  // that came or went in *event (its controller left 0). False when nothing happened.
  bool poll(UsbHotplugEvent* event);
  // Polls until the hubs present have been taken up and their devices enumerated (start-up), within a bounded number of steps.
  void settle();
  // Hubs being managed now.
  uint32_t hub_count() const;
  // Forgets every hub and device without calling the controller (it is shutting down and releases its devices itself).
  void clear();

 private:
  struct Port {
    uint8_t child = 0;      // index + 1 of the device in children_, 0 when there is none
    uint8_t attempts = 0;   // failed enumerations since the device appeared
    bool pending = false;   // look at the port on the next poll
  };
  struct Hub {
    bool used = false;
    bool interrupt = false;              // the status change pipe is running (else the ports are polled)
    bool extended_status = false;        // SuperSpeedPlus hub: the extended port status tells the speed
    uint8_t fallback_countdown = 0;
    uint32_t handle = 0;
    uint32_t generation = 0;             // the handle's generation when the hub was taken up
    UsbSpeed speed = UsbSpeed::Unknown;
    UsbDeviceLocation location;          // where the hub itself is (tier 0 on a root port)
    usbhub::HubDescriptor descriptor;
    usbhub::SublinkSpeeds sublinks;
    usbhub::StatusEndpoint status_endpoint;
    bool hub_change_pending = false;
    Port ports[usbhub::kMaxPorts];       // port n at ports[n - 1]
  };
  struct Child {
    bool used = false;
    uint8_t hub = 0;      // index in hubs_ of the hub it is plugged into
    uint8_t port = 0;     // that hub's port (from 1)
    UsbDeviceLocation location;
  };

  bool find_new_hubs();
  bool add_hub(uint32_t handle);
  bool check_gone_hubs(UsbHotplugEvent* event);
  void read_status_changes(Hub& hub);
  bool service_port(Hub& hub, uint8_t port, UsbHotplugEvent* event);
  void service_hub_status(Hub& hub);
  bool attach(Hub& hub, uint8_t port, usbhub::PortStatus status, UsbHotplugEvent* event);
  bool reset_port(Hub& hub, uint8_t port, bool warm, usbhub::PortStatus* after);
  bool debounce(Hub& hub, uint8_t port);
  void release(uint32_t handle);
  void drop_hub(uint32_t index);
  int32_t hub_index(uint32_t handle) const;
  Optional<usbhub::PortStatus> port_status(const Hub& hub, uint8_t port);
  bool clear_port_feature(const Hub& hub, uint8_t port, uint16_t feature);
  bool set_port_feature(const Hub& hub, uint8_t port, uint16_t feature);
  void clear_changes(const Hub& hub, uint8_t port, const usbhub::PortStatus& status);
  void power_ports(const Hub& hub);
  bool device_present(uint32_t handle, UsbDeviceDescriptor* descriptor);
  UsbDeviceLocation child_location(const Hub& hub, uint8_t port, UsbSpeed speed) const;

  IUsbHubHost& host_;
  Hub hubs_[kMaxHubs];
  Child children_[kMaxDevices];
  uint32_t seen_[kMaxRootPorts + kMaxDevices] = {};   // each handle's generation as find_new_hubs() last looked
};

}  // namespace hardware
