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
#include "Hardware/Bus/Usb/UsbTypes.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware {

// The USB hub class (class 0x09): its descriptors, requests and port status words, as USB 2.0 chapter 11 and USB 3.2 chapter 10 define
// them. Everything a hub sends is untrusted: the parsers check every length and field against the bytes received.

namespace usbhub {

constexpr uint8_t kClassHub = 0x09;
constexpr uint8_t kDescriptorHub = 0x29, kDescriptorSuperSpeedHub = 0x2A, kDescriptorBos = 0x0F, kDescriptorDeviceCapability = 0x10;
constexpr uint8_t kCapabilitySuperSpeedPlus = 0x0A;

// Requests (bRequest) and their bmRequestType.
constexpr uint8_t kRequestGetStatus = 0, kRequestClearFeature = 1, kRequestSetFeature = 3, kRequestGetDescriptor = 6,
                  kRequestSetHubDepth = 12;
constexpr uint8_t kTypeHubIn = 0xA0, kTypeHubOut = 0x20, kTypePortIn = 0xA3, kTypePortOut = 0x23;

// Hub features (CLEAR_FEATURE to the hub).
constexpr uint16_t kHubLocalPowerChange = 0, kHubOverCurrentChange = 1;
// Port features.
constexpr uint16_t kPortConnection = 0, kPortEnable = 1, kPortSuspend = 2, kPortOverCurrent = 3, kPortReset = 4, kPortLinkState = 5,
                   kPortPower = 8, kPortLowSpeed = 9, kPortConnectionChange = 16, kPortEnableChange = 17, kPortSuspendChange = 18,
                   kPortOverCurrentChange = 19, kPortResetChange = 20, kPortTest = 21, kPortIndicator = 22, kPortU1Timeout = 23,
                   kPortU2Timeout = 24, kPortLinkStateChange = 25, kPortConfigErrorChange = 26, kPortRemoteWakeMask = 27,
                   kBhPortReset = 28, kBhPortResetChange = 29, kForceLinkPmAccept = 30;

// GET_STATUS(port) wValue: the plain status, or (USB 3.1 hubs) the extended one with the link's speed.
constexpr uint16_t kPortStatusPlain = 0, kPortStatusExtended = 2;

// A hub tells the host how many tiers deep it is (SuperSpeed only); five hubs at most between a device and the root port.
constexpr uint8_t kMaxTiers = 5;
constexpr uint32_t kMaxPorts = 255;   // a USB 2.0 hub descriptor's bNbrPorts
constexpr uint32_t kMaxSuperSpeedPorts = 15;

// wHubCharacteristics, decoded.
enum class PowerSwitching : uint8_t { Ganged, PerPort, None };
enum class OverCurrent : uint8_t { Global, PerPort, None };

struct HubDescriptor {
  bool super_speed = false;          // from a SuperSpeed hub descriptor (0x2A)
  uint8_t ports = 0;                 // bNbrPorts
  PowerSwitching power_switching = PowerSwitching::Ganged;
  OverCurrent over_current = OverCurrent::Global;
  bool compound = false;             // part of a compound device
  uint8_t think_time = 0;            // USB 2.0: the TT's think time, in units of 8 FS bit times minus one (0..3)
  bool port_indicators = false;
  uint16_t power_on_to_good_ms = 0;  // bPwrOn2PwrGood * 2
  uint8_t control_current_ma = 0;   // bHubContrCurrent (USB 2.0: mA; SuperSpeed: in 4 mA units, kept raw here)
  uint8_t header_decode_latency = 0; // SuperSpeed: bHubHdrDecLat (0.1 us units)
  uint16_t hub_delay_ns = 0;         // SuperSpeed: wHubDelay
  uint8_t removable[32] = {};        // DeviceRemovable: bit n set = port n's device is NOT removable (bit 0 reserved)

  bool removable_port(uint32_t port) const { return port == 0 || port > 255 || !((removable[port / 8] >> (port % 8)) & 1); }
};

// Parses a hub descriptor of either kind. `super_speed` says which one was asked for (the type byte must match it).
[[nodiscard]] Optional<HubDescriptor> parse_hub_descriptor(ConstByteView bytes, bool super_speed);

// A port's GET_STATUS answer: wPortStatus and wPortChange (USB 2.0 table 11-21/11-22, USB 3.2 table 10-13/10-14).
struct PortStatus {
  uint16_t status = 0, change = 0;
  bool super_speed = false;   // decoded as a SuperSpeed hub's

  bool connected() const { return status & 1u; }
  bool enabled() const { return status & 2u; }
  bool over_current() const { return status & 8u; }
  bool resetting() const { return status & 16u; }
  bool powered() const { return super_speed ? (status & (1u << 9)) : (status & (1u << 8)); }
  uint8_t link_state() const { return super_speed ? (status >> 5) & 0xF : 0; }   // SuperSpeed: 0 U0 .. 5 SS.Disabled, 6 Rx.Detect, 7 SS.Inactive, 10 compliance
  // The speed of the attached device. A SuperSpeed hub reports SuperSpeed for every port (SuperSpeedPlus comes from the extended status).
  UsbSpeed speed() const {
    if (super_speed) return UsbSpeed::Super;
    if (status & (1u << 9)) return UsbSpeed::Low;
    if (status & (1u << 10)) return UsbSpeed::High;
    return UsbSpeed::Full;
  }
  bool connect_changed() const { return change & 1u; }
  bool enable_changed() const { return !super_speed && (change & 2u); }
  bool suspend_changed() const { return !super_speed && (change & 4u); }
  bool over_current_changed() const { return change & 8u; }
  bool reset_changed() const { return change & 16u; }
  bool warm_reset_changed() const { return super_speed && (change & 32u); }
  bool link_state_changed() const { return super_speed && (change & 64u); }
  bool config_error_changed() const { return super_speed && (change & 128u); }
};
constexpr uint8_t kLinkU0 = 0, kLinkU3 = 3, kLinkDisabled = 4, kLinkRxDetect = 5, kLinkInactive = 6, kLinkPolling = 7, kLinkRecovery = 8,
                  kLinkHotReset = 9, kLinkCompliance = 10, kLinkLoopback = 11;
// (USB 3.2 table 10-13 numbers the link states 0 U0, 1 U1, 2 U2, 3 U3, 4 SS.Disabled, 5 Rx.Detect, 6 SS.Inactive, 7 Polling, 8 Recovery,
// 9 Hot Reset, 0xA Compliance, 0xB Loopback.)

[[nodiscard]] Optional<PortStatus> parse_port_status(ConstByteView bytes, bool super_speed);
// The hub's own GET_STATUS: wHubStatus (bit 0 local power lost, bit 1 over-current) and wHubChange.
struct HubStatus {
  uint16_t status = 0, change = 0;
  bool local_power_changed() const { return change & 1u; }
  bool over_current_changed() const { return change & 2u; }
};
[[nodiscard]] Optional<HubStatus> parse_hub_status(ConstByteView bytes);

// The sublink speeds a SuperSpeedPlus hub's BOS descriptor lists (its SuperSpeedPlus USB device capability): which sublink speed ids
// mean a SuperSpeedPlus (Gen 2 or faster) link, so that the Rx speed id of a port's extended status tells a 10/20 Gb/s device from a
// 5 Gb/s one.
struct SublinkSpeeds {
  uint16_t plus_ids = 0;   // bit n: sublink speed id n is SuperSpeedPlus
  uint16_t known_ids = 0;  // bit n: the hub listed id n at all
};
// Walks a BOS descriptor set; empty if it is malformed. No SuperSpeedPlus capability in a well-formed set gives empty masks.
[[nodiscard]] Optional<SublinkSpeeds> parse_bos_sublink_speeds(ConstByteView bos);
// The speed of the device behind a SuperSpeedPlus hub's port from its extended port status (wValue 2): its Rx sublink speed id.
UsbSpeed extended_port_speed(uint32_t extended_status, const SublinkSpeeds& speeds);

// The first interrupt IN endpoint of the hub's interface: the status change pipe.
struct StatusEndpoint {
  uint8_t address = 0;
  uint16_t max_packet = 0;
  uint8_t interval = 0;
  uint8_t configuration = 0;   // bConfigurationValue of the configuration it is in
};
[[nodiscard]] Optional<StatusEndpoint> find_status_endpoint(ConstByteView configuration);

// True when the device (or, for class 0 devices, its first interface) is a hub.
bool is_hub(const UsbDeviceDescriptor& device, ConstByteView configuration);

}  // namespace usbhub
}  // namespace hardware
