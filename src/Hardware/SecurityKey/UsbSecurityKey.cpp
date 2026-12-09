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

#include "Hardware/SecurityKey/UsbSecurityKey.hpp"
#include "Hardware/Bus/Usb/UsbDescriptors.hpp"

namespace hardware {

using filesystem::Status;

namespace {
constexpr uint8_t kClassHid = 3;
constexpr uint8_t kTransferInterrupt = 3;
constexpr uint8_t kStandardInterfaceIn = 0x81;   // device-to-host, standard, interface
constexpr uint8_t kClassInterfaceOut = 0x21;     // host-to-device, class, interface
constexpr uint8_t kRequestGetDescriptor = 0x06, kDescriptorReport = 0x22;
constexpr uint8_t kHidSetReport = 0x09;
constexpr uint16_t kReportTypeOutput = 2;
constexpr uint32_t kMaxReportDescriptor = 256;   // (an authenticator's is about 34 bytes)
constexpr uint32_t kPageFido = 0xF1D0, kUsageU2fDevice = 0x01;
constexpr uint32_t kPollMs = 2;

struct Candidate {
  UsbSecurityKeyChannel channel;
  uint16_t report_length = 0;
  bool hid = false;
};
}  // namespace

// Walks the short items up to the first collection: FIDO's is an application collection with usage page 0xF1D0 and usage 1.
bool is_fido_report_descriptor(ConstByteView descriptor) {
  uint32_t page = 0, usage = 0;
  uint64_t at = 0;
  while (at < descriptor.size()) {
    const uint8_t prefix = descriptor[at];
    if (prefix == 0xFE) {   // a long item: its data size follows
      if (descriptor.size() - at < 3) [[unlikely]] return false;
      const uint64_t skip = uint64_t{3} + descriptor[at + 1];
      if (skip > descriptor.size() - at) [[unlikely]] return false;
      at += skip;
      continue;
    }
    static constexpr uint8_t kSizes[4] = {0, 1, 2, 4};
    const uint32_t size = kSizes[prefix & 3];
    if (size > descriptor.size() - at - 1) [[unlikely]] return false;
    uint32_t value = 0;
    for (uint32_t i = 0; i < size; ++i) value |= uint32_t{descriptor[at + 1 + i]} << (8 * i);
    at += 1 + size;
    switch (prefix & 0xFC) {
      case 0x04: page = value; break;                                  // Usage Page (global)
      case 0x08:                                                       // Usage (local); four bytes carry their page
        if (size == 4) page = value >> 16;
        usage = value & 0xFFFF;
        break;
      case 0xA0: return value == 1 && page == kPageFido && usage == kUsageU2fDevice;   // Collection (application)
      default: break;
    }
  }
  return false;
}

bool find_usb_security_key(IUsbHostController& host, uint32_t port, UsbSecurityKeyChannel* out) {
  uint8_t config[512];
  uint16_t length = 0;
  if (!host.configuration_descriptor(port, ByteView(config), &length)) [[unlikely]] return false;
  UsbDescriptorWalker walker(ConstByteView(config).at_most(length));
  ConstByteView d;
  UsbConfigurationInfo info;
  if (!walker.next(&d) || !parse_usb_configuration(d, &info)) [[unlikely]] return false;
  Candidate current;
  bool open = false, configured = false, found = false;
  const auto close = [&]() {
    const bool worth = open && !found && current.hid && current.channel.in_endpoint != 0 && current.report_length != 0 &&
                       current.report_length <= kMaxReportDescriptor;
    open = false;
    if (!worth) return;
    if (!configured) {
      if (!host.set_configuration(port, info.value)) [[unlikely]] return;
      configured = true;
    }
    uint8_t report[kMaxReportDescriptor];
    const ByteView buffer = ByteView(report).first(current.report_length);
    if (!host.control_in(port, kStandardInterfaceIn, kRequestGetDescriptor, uint16_t{kDescriptorReport} << 8, current.channel.interface_number, buffer)) return;
    if (!is_fido_report_descriptor(ConstByteView(buffer))) return;
    *out = current.channel;
    found = true;
  };
  while (walker.next(&d)) {
    UsbInterfaceInfo interface;
    UsbEndpointInfo endpoint;
    const uint8_t type = usb_descriptor_type(d);
    if (type == kUsbDescriptorInterface && parse_usb_interface(d, &interface)) {
      close();
      current = Candidate{};
      current.channel.configuration = info.value;
      current.channel.interface_number = interface.number;
      current.hid = interface.device_class == kClassHid;
      open = interface.alternate_setting == 0;
    } else if (!open) {
      continue;
    } else if (type == kUsbDescriptorHid && d.size() >= 9) {
      current.report_length = static_cast<uint16_t>(d[7] | (d[8] << 8));
    } else if (type == kUsbDescriptorEndpoint && parse_usb_endpoint(d, &endpoint) && endpoint.transfer_type() == kTransferInterrupt) {
      UsbSecurityKeyChannel& c = current.channel;
      if (endpoint.is_in() && !c.in_endpoint) {
        c.in_endpoint = endpoint.address;
        c.in_max_packet = endpoint.max_packet;
        c.in_interval = endpoint.interval;
      } else if (!endpoint.is_in() && !c.out_endpoint) {
        c.out_endpoint = endpoint.address;
        c.out_max_packet = endpoint.max_packet;
        c.out_interval = endpoint.interval;
      }
    }
  }
  close();
  return found;
}

UsbSecurityKeyTransport::UsbSecurityKeyTransport(IUsbHostController& host, uint32_t port, const UsbSecurityKeyChannel& channel, Sleep sleep)
    : host_(host), port_(port), channel_(channel), sleep_(sleep), generation_(host.port_generation(port)) {}

bool UsbSecurityKeyTransport::present() const {
  UsbPortInfo info;
  return host_.port_generation(port_) == generation_ && host_.port_info(port_, &info) && info.connected;
}

bool UsbSecurityKeyTransport::initialize() {
  if (!present() || !host_.set_configuration(port_, channel_.configuration)) [[unlikely]] return false;
  if (channel_.out_endpoint) out_ready_ = host_.start_interrupt_out(port_, channel_.out_endpoint, channel_.out_max_packet, channel_.out_interval);
  if (!host_.start_interrupt_in(port_, channel_.in_endpoint, channel_.in_max_packet, channel_.in_interval)) [[unlikely]] return false;
  started_ = true;
  return true;
}

bool UsbSecurityKeyTransport::send_report(ConstByteView report) {
  if (report.size() != kReportSize || !started_ || !present()) [[unlikely]] return false;
  if (out_ready_) return host_.interrupt_out(port_, channel_.out_endpoint, report);
  // (Report number 0: the interface has none.)
  return host_.control_out_data(port_, kClassInterfaceOut, kHidSetReport, static_cast<uint16_t>(kReportTypeOutput << 8), channel_.interface_number, report);
}

Status UsbSecurityKeyTransport::receive_report(ByteView report, uint32_t timeout_ms) {
  if (report.size() < kReportSize) [[unlikely]] return Status::InvalidArgument;
  if (!started_) [[unlikely]] return Status::NoMedia;
  uint32_t waited = 0;
  for (;;) {
    if (!present()) return Status::NoMedia;
    uint8_t packet[kReportSize];
    uint16_t length = 0;
    if (host_.poll_interrupt_in(port_, channel_.in_endpoint, ByteView(packet), &length)) {
      if (length != kReportSize) [[unlikely]] return Status::IoError;   // (a CTAPHID packet is always the whole report)
      report.first(kReportSize).copy_from(ConstByteView(packet));
      return Status::Ok;
    }
    if (waited >= timeout_ms) return Status::Busy;
    const uint32_t step = timeout_ms - waited < kPollMs ? timeout_ms - waited : kPollMs;
    if (sleep_) sleep_(step);
    waited += step;
  }
}

UsbSecurityKeys::UsbSecurityKeys(allocators::IAllocator& allocator, IUsbBus& bus, UsbSecurityKeyTransport::Sleep sleep)
    : allocator_(allocator), bus_(bus), sleep_(sleep) {}

uint32_t UsbSecurityKeys::count() {
  uint32_t found = 0;
  for (uint32_t c = 0; c < bus_.controller_count(); ++c) {
    IUsbHostController* host = bus_.host_controller(c);
    if (!host) continue;
    for (uint32_t port = 0; port < host->port_count(); ++port) {
      UsbPortInfo info;
      UsbSecurityKeyChannel channel;
      found += host->port_info(port, &info) && info.connected && find_usb_security_key(*host, port, &channel);
    }
  }
  return found;
}

Status UsbSecurityKeys::get_assertion(network::SecurityKeyAlgorithm algorithm, StringView application, ConstByteView key_handle, const uint8_t message_hash[32],
                                      uint8_t sk_flags, network::SecurityKeyAssertion* out) {
  // One conversation with the authenticators at a time (the wait is a plain load until the flag is likely free).
  uint32_t waited = 0;
  for (;;) {
    if (!busy_.load(std::memory_order_relaxed) && !busy_.exchange(true, std::memory_order_acquire)) break;
    if (waited >= touch_ms_ || !sleep_) return Status::Busy;
    sleep_(kPollMs);
    waited += kPollMs;
  }
  // What to say when no authenticator signs: the most telling of what the ones there said.
  Status result = Status::NoMedia;
  const uint64_t request = requests_.fetch_add(1, std::memory_order_relaxed) + 1;
  for (uint32_t c = 0; c < bus_.controller_count() && result != Status::Ok; ++c) {
    IUsbHostController* host = bus_.host_controller(c);
    if (!host) continue;
    for (uint32_t port = 0; port < host->port_count(); ++port) {
      UsbPortInfo info;
      UsbSecurityKeyChannel channel;
      if (!host->port_info(port, &info) || !info.connected || !find_usb_security_key(*host, port, &channel)) continue;
      UsbSecurityKeyTransport transport(*host, port, channel, sleep_);
      if (!transport.initialize()) [[unlikely]] {
        if (result == Status::NoMedia) result = Status::IoError;
        continue;
      }
      // (The channel request's nonce: different for every request, controller and port.)
      network::CtapHidDevice device(allocator_, transport, (request << 16) ^ (uint64_t{c} << 8) ^ port);
      device.set_timeouts(touch_ms_, reply_ms_);
      const Status s = device.get_assertion(algorithm, application, key_handle, message_hash, sk_flags, out);
      if (s == Status::Ok) {
        result = s;
        break;
      }
      // AccessDenied (this one does not know the key, or was not touched) says more than Unsupported, which says more than a failure.
      if (s == Status::AccessDenied || result == Status::NoMedia || (s == Status::Unsupported && result != Status::AccessDenied)) result = s;
    }
  }
  busy_.store(false, std::memory_order_release);
  return result;
}

}  // namespace hardware
