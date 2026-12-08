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


#include "Hardware/Bus/Usb/Hub/UsbHubDescriptors.hpp"
#include "Hardware/Bus/Usb/UsbDescriptors.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::usbhub {

namespace {
PowerSwitching power_switching_of(uint16_t characteristics) {
  const uint32_t mode = characteristics & 3u;
  return mode == 0 ? PowerSwitching::Ganged : mode == 1 ? PowerSwitching::PerPort : PowerSwitching::None;
}
OverCurrent over_current_of(uint16_t characteristics) {
  const uint32_t mode = (characteristics >> 3) & 3u;
  return mode == 0 ? OverCurrent::Global : mode == 1 ? OverCurrent::PerPort : OverCurrent::None;
}
}  // namespace

Optional<HubDescriptor> parse_hub_descriptor(ConstByteView bytes, bool super_speed) {
  ByteReader in(bytes);
  const uint8_t length = in.u8();
  const uint8_t type = in.u8();
  HubDescriptor d;
  d.super_speed = super_speed;
  d.ports = in.u8();
  const uint16_t characteristics = in.le16();
  d.power_on_to_good_ms = static_cast<uint16_t>(in.u8() * 2u);
  d.control_current_ma = in.u8();
  if (!in.ok() || length > bytes.size()) [[unlikely]] return {};
  if (type != (super_speed ? kDescriptorSuperSpeedHub : kDescriptorHub)) [[unlikely]] return {};
  if (d.ports == 0 || (super_speed && d.ports > kMaxSuperSpeedPorts)) [[unlikely]] return {};
  d.power_switching = power_switching_of(characteristics);
  d.compound = characteristics & 4u;
  d.over_current = over_current_of(characteristics);
  if (super_speed) {
    // bHubHdrDecLat, wHubDelay and a 16-bit DeviceRemovable: 12 bytes in all.
    d.header_decode_latency = in.u8();
    d.hub_delay_ns = in.le16();
    const uint16_t removable = in.le16();
    if (!in.ok() || length < 12) [[unlikely]] return {};
    d.removable[0] = static_cast<uint8_t>(removable);
    d.removable[1] = static_cast<uint8_t>(removable >> 8);
    return d;
  }
  d.think_time = static_cast<uint8_t>((characteristics >> 5) & 3u);
  d.port_indicators = characteristics & 0x80u;
  // DeviceRemovable: one bit per port and bit 0 reserved, rounded up to whole bytes. (PortPwrCtrlMask after it is only there for USB 1.0
  // software and is not needed.)
  const uint32_t removable_bytes = (uint32_t{d.ports} + 1 + 7) / 8;
  if (length < 7 + removable_bytes) [[unlikely]] return {};
  if (!in.read_into(ByteView(d.removable).first(removable_bytes))) [[unlikely]] return {};
  return d;
}

Optional<PortStatus> parse_port_status(ConstByteView bytes, bool super_speed) {
  ByteReader in(bytes);
  PortStatus s;
  s.status = in.le16();
  s.change = in.le16();
  s.super_speed = super_speed;
  if (!in.ok()) [[unlikely]] return {};
  return s;
}

Optional<HubStatus> parse_hub_status(ConstByteView bytes) {
  ByteReader in(bytes);
  HubStatus s;
  s.status = in.le16();
  s.change = in.le16();
  if (!in.ok()) [[unlikely]] return {};
  return s;
}

Optional<SublinkSpeeds> parse_bos_sublink_speeds(ConstByteView bos) {
  ByteReader header(bos);
  const uint8_t length = header.u8();
  const uint8_t type = header.u8();
  const uint16_t total = header.le16();
  header.u8();   // bNumDeviceCaps (the walk below goes by the lengths)
  if (!header.ok() || type != kDescriptorBos || length < 5 || length > total || total > bos.size()) [[unlikely]] return {};
  SublinkSpeeds speeds;
  UsbDescriptorWalker walker(bos.first(total).dropped(length));
  ConstByteView capability;
  uint32_t walked = length;
  while (walker.next(&capability)) {
    walked += capability.size();
    if (capability[1] != kDescriptorDeviceCapability || capability.size() < 3 || capability[2] != kCapabilitySuperSpeedPlus) continue;
    ByteReader in(capability);
    in.skip(4);   // bLength, bDescriptorType, bDevCapabilityType, bReserved
    const uint32_t attributes = in.le32();
    in.skip(4);   // wFunctionalitySupport, wReserved
    const uint32_t count = (attributes & 0x1Fu) + 1;   // SSAC + 1 sublink speed attributes
    if (!in.ok() || in.remaining() < count * 4) [[unlikely]] return {};
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t attribute = in.le32();
      const uint32_t id = attribute & 0xFu;
      const uint32_t protocol = (attribute >> 14) & 3u;   // LP: 0 SuperSpeed, 1 SuperSpeedPlus
      speeds.known_ids |= static_cast<uint16_t>(1u << id);
      speeds.plus_ids |= static_cast<uint16_t>(uint32_t{protocol == 1} << id);
    }
  }
  if (walked != total) [[unlikely]] return {};   // a descriptor ran past the end or was malformed
  return speeds;
}

UsbSpeed extended_port_speed(uint32_t extended_status, const SublinkSpeeds& speeds) {
  const uint32_t rx_id = extended_status & 0xFu;
  return (speeds.plus_ids >> rx_id) & 1u ? UsbSpeed::SuperPlus : UsbSpeed::Super;
}

Optional<StatusEndpoint> find_status_endpoint(ConstByteView configuration) {
  UsbDescriptorWalker walker(configuration);
  ConstByteView descriptor;
  StatusEndpoint found;
  bool in_hub_interface = false;
  while (walker.next(&descriptor)) {
    const uint8_t type = usb_descriptor_type(descriptor);
    if (type == kUsbDescriptorConfiguration) {
      UsbConfigurationInfo config;
      if (!parse_usb_configuration(descriptor, &config)) [[unlikely]] return {};
      found.configuration = config.value;
    } else if (type == kUsbDescriptorInterface) {
      UsbInterfaceInfo iface;
      if (!parse_usb_interface(descriptor, &iface)) [[unlikely]] return {};
      // The hub interface: class 9, alternate setting 0 (a multi-TT hub's alternate setting 1 has the same endpoint).
      in_hub_interface = iface.device_class == kClassHub && iface.alternate_setting == 0;
    } else if (type == kUsbDescriptorEndpoint && in_hub_interface) {
      UsbEndpointInfo endpoint;
      if (!parse_usb_endpoint(descriptor, &endpoint)) [[unlikely]] return {};
      if (!endpoint.is_in() || endpoint.transfer_type() != 3 || endpoint.max_packet == 0) continue;
      found.address = endpoint.address;
      found.max_packet = endpoint.max_packet;
      found.interval = endpoint.interval;
      return found;
    }
  }
  return {};
}

bool is_hub(const UsbDeviceDescriptor& device, ConstByteView configuration) {
  if (device.device_class == kClassHub) return true;
  if (device.device_class != 0) return false;
  UsbDescriptorWalker walker(configuration);
  ConstByteView descriptor;
  while (walker.next(&descriptor)) {
    if (usb_descriptor_type(descriptor) != kUsbDescriptorInterface) continue;
    UsbInterfaceInfo iface;
    return parse_usb_interface(descriptor, &iface) && iface.device_class == kClassHub;   // (the first interface decides)
  }
  return false;
}

}  // namespace hardware::usbhub
