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

#include "Hardware/GameController/Valve/UsbSteamController.hpp"
#include "Hardware/Bus/Usb/UsbDescriptors.hpp"
#include "Hardware/GameController/GameControllerCatalog.hpp"

namespace hardware {

namespace {
constexpr uint8_t kClassHid = 3;
constexpr uint8_t kTransferInterrupt = 3;
constexpr uint8_t kStandardInterfaceIn = 0x81;   // device-to-host, standard, interface
constexpr uint8_t kClassInterfaceIn = 0xA1;      // device-to-host, class, interface
constexpr uint8_t kClassInterfaceOut = 0x21;     // host-to-device, class, interface
constexpr uint8_t kRequestGetDescriptor = 0x06, kDescriptorReport = 0x22;
constexpr uint8_t kHidGetReport = 0x01, kHidSetReport = 0x09;
constexpr uint16_t kReportTypeOutput = 2, kReportTypeFeature = 3;
constexpr uint32_t kMaxReportDescriptor = 1024;
constexpr uint32_t kCommandAttempts = 3;   // (the 2015 controller's firmware sometimes stalls a feature report; Linux tries again)

// One HID interface of the configuration, with its interrupt endpoints and the length of its report descriptor.
struct HidInterface {
  SteamUsbChannel channel;
  uint16_t report_length = 0;
  bool hid = false;
};

// Calls visit(const HidInterface&) for every HID interface (alternate setting 0) that has an interrupt IN endpoint.
template <class Visit>
bool for_each_hid_interface(ConstByteView configuration, Visit&& visit) {
  UsbDescriptorWalker walker(configuration);
  ConstByteView d;
  UsbConfigurationInfo config;
  if (!walker.next(&d) || !parse_usb_configuration(d, &config)) [[unlikely]] return false;
  HidInterface current;
  bool open = false;
  auto close = [&]() {
    if (open && current.hid && current.channel.in_endpoint) visit(current);
    open = false;
  };
  while (walker.next(&d)) {
    UsbInterfaceInfo interface;
    UsbEndpointInfo endpoint;
    const uint8_t type = usb_descriptor_type(d);
    if (type == kUsbDescriptorInterface && parse_usb_interface(d, &interface)) {
      close();
      current = HidInterface{};
      current.channel.configuration = config.value;
      current.channel.interface_number = interface.number;
      current.hid = interface.device_class == kClassHid;
      open = interface.alternate_setting == 0;
    } else if (!open) {
      continue;
    } else if (type == kUsbDescriptorHid && d.size() >= 9) {
      current.report_length = static_cast<uint16_t>(d[7] | (d[8] << 8));
    } else if (type == kUsbDescriptorEndpoint && parse_usb_endpoint(d, &endpoint) && endpoint.transfer_type() == kTransferInterrupt) {
      SteamUsbChannel& c = current.channel;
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
  return true;
}

// The interface's report descriptor, read into `buffer`; empty when it cannot be read.
ConstByteView read_report_descriptor(IUsbHostController& host, uint32_t port, const HidInterface& i, ByteView buffer) {
  if (i.report_length == 0) [[unlikely]] return ConstByteView();
  const uint16_t want = static_cast<uint16_t>(i.report_length < buffer.size() ? i.report_length : buffer.size());
  if (!host.control_in(port, kStandardInterfaceIn, kRequestGetDescriptor, uint16_t{kDescriptorReport} << 8, i.channel.interface_number,
                       buffer.first(want)))
    return ConstByteView();
  return ConstByteView(buffer.first(want));
}

// What an interface of a Valve controller device is.
enum class Role : uint8_t { Other, Controller, Pogo };
Role role_of(IUsbHostController& host, uint32_t port, const HidInterface& i) {
  uint8_t buffer[kMaxReportDescriptor];
  const ConstByteView descriptor = read_report_descriptor(host, port, i, ByteView(buffer));
  if (descriptor.empty() || !steam::has_feature_report(descriptor)) return Role::Other;
  return steam::is_ibex_pogo_interface(descriptor) ? Role::Pogo : Role::Controller;
}

bool configuration_of(IUsbHostController& host, uint32_t port, ByteView buffer, ConstByteView* out) {
  uint16_t length = 0;
  if (!host.configuration_descriptor(port, buffer, &length)) [[unlikely]] return false;
  *out = ConstByteView(buffer).at_most(length);
  return true;
}

SteamUsbDevice device_on(IUsbHostController& host, uint32_t port) {
  UsbDeviceDescriptor d;
  if (!host.device_descriptor(port, &d)) return SteamUsbDevice::None;
  const uint16_t vendor = d.vendor_id, product = d.product_id;   // (copies: the descriptor is packed)
  return steam_usb_device(vendor, product);
}

const char* default_name(SteamUsbDevice d) {
  switch (d) {
    case SteamUsbDevice::Controller2015:
    case SteamUsbDevice::Receiver2015: return "Steam Controller";
    case SteamUsbDevice::Deck: return "Steam Deck Controller";
    case SteamUsbDevice::Ibex:
    case SteamUsbDevice::IbexReceiver: return "Steam Controller (2026)";
    case SteamUsbDevice::None: break;
  }
  return "Valve controller";
}
}  // namespace

SteamUsbDevice steam_usb_device(uint16_t vendor, uint16_t product) {
  if (vendor != steam::kVendor) return SteamUsbDevice::None;
  switch (product) {
    case steam::kSteamControllerWired: return SteamUsbDevice::Controller2015;
    case steam::kSteamControllerReceiver: return SteamUsbDevice::Receiver2015;
    case steam::kSteamDeck: return SteamUsbDevice::Deck;
    case steam::kIbexWired: return SteamUsbDevice::Ibex;
    case steam::kIbexPuck:
    case steam::kIbexSteamMachine: return SteamUsbDevice::IbexReceiver;
    default: return SteamUsbDevice::None;
  }
}

uint32_t find_steam_channels(IUsbHostController& host, uint32_t port, ArrayView<SteamUsbChannel> out) {
  if (device_on(host, port) == SteamUsbDevice::None) return 0;
  uint8_t config[512];
  ConstByteView configuration;
  if (!configuration_of(host, port, ByteView(config), &configuration)) [[unlikely]] return 0;
  uint32_t found = 0;
  bool configured = false;
  (void)for_each_hid_interface(configuration, [&](const HidInterface& i) {
    if (found >= out.size()) return;
    if (!configured) {
      if (!host.set_configuration(port, i.channel.configuration)) [[unlikely]] return;
      configured = true;
    }
    if (role_of(host, port, i) == Role::Controller) out[found++] = i.channel;
  });
  return found;
}

bool steam_claims_interface(IUsbHostController& host, uint32_t port, uint8_t interface_number) {
  if (device_on(host, port) == SteamUsbDevice::None) return false;
  uint8_t config[512];
  ConstByteView configuration;
  if (!configuration_of(host, port, ByteView(config), &configuration)) [[unlikely]] return false;
  bool claimed = false;
  (void)for_each_hid_interface(configuration, [&](const HidInterface& i) {
    if (i.channel.interface_number != interface_number || !host.set_configuration(port, i.channel.configuration)) return;
    claimed = role_of(host, port, i) != Role::Other;
  });
  return claimed;
}

UsbSteamController::UsbSteamController(IUsbHostController& host, uint32_t port, const SteamUsbChannel& channel, SteamUsbDevice device,
                                       uint16_t vendor, uint16_t product)
    : host_(host), port_(port), channel_(channel), device_(device), generation_(host.port_generation(port)) {
  family_ = device == SteamUsbDevice::Deck ? steam::Family::Deck
            : device == SteamUsbDevice::Ibex || device == SteamUsbDevice::IbexReceiver ? steam::Family::Ibex
                                                                                       : steam::Family::Controller2015;
  info_.protocol = family_ == steam::Family::Deck ? gamepad::Protocol::SteamDeck : gamepad::Protocol::SteamController;
  info_.vendor_id = vendor;
  info_.product_id = product;
  info_.capabilities = gamepad::protocol_capabilities(info_.protocol);
  if (is_steam_receiver(device) || family_ == steam::Family::Ibex) info_.capabilities |= gamepad::kCapBattery;
  const char* name = default_name(device);
  uint32_t i = 0;
  for (; name[i] && i + 1 < sizeof(info_.name); ++i) info_.name[i] = name[i];
  info_.name[i] = 0;
}

bool UsbSteamController::send_command(ConstByteView message) {
  if (message.size() != steam::kReportSize) [[unlikely]] return false;
  uint8_t report[steam::kReportSize];
  uint16_t value = kReportTypeFeature << 8;
  ConstByteView data = message;
  if (family_ == steam::Family::Ibex) {     // (report id 1: the controller, whether on its cable or behind a receiver)
    if (!steam::encode_ibex_feature(steam::kIbexFeatureController, message, ByteView(report))) [[unlikely]] return false;
    value |= steam::kIbexFeatureController;
    data = ConstByteView(report);
  }
  for (uint32_t attempt = 0; attempt < kCommandAttempts; ++attempt)
    if (host_.control_out_data(port_, kClassInterfaceOut, kHidSetReport, value, channel_.interface_number, data)) return true;
  return false;
}

bool UsbSteamController::read_reply(uint8_t report_id, ByteView reply) {
  uint8_t buffer[steam::kReportSize];
  const uint16_t value = static_cast<uint16_t>((kReportTypeFeature << 8) | report_id);
  if (!host_.control_in(port_, kClassInterfaceIn, kHidGetReport, value, channel_.interface_number, ByteView(buffer))) return false;
  const ConstByteView body = report_id ? ConstByteView(buffer).dropped(1) : ConstByteView(buffer);   // (the id comes first when there is one)
  const ConstByteView part = body.at_most(reply.size());
  reply.fill(0);
  reply.first(part.size()).copy_from(part);
  return true;
}

bool UsbSteamController::send_simple(uint8_t message) {
  uint8_t report[steam::kReportSize];
  return steam::encode_simple(message, ByteView(report)) && send_command(ConstByteView(report));
}

bool UsbSteamController::send_output_report(ConstByteView report) {
  if (report.empty()) [[unlikely]] return false;
  if (out_ready_) return host_.interrupt_out(port_, channel_.out_endpoint, report);
  return host_.control_out_data(port_, kClassInterfaceOut, kHidSetReport, static_cast<uint16_t>((kReportTypeOutput << 8) | report[0]),
                                channel_.interface_number, report);
}

void UsbSteamController::read_serial() {
  uint8_t request[steam::kReportSize];
  uint8_t reply[steam::kReportSize];
  serial_[0] = 0;
  if (!steam::encode_get_string_attribute(steam::kAttributeUnitSerial, ByteView(request)) || !send_command(ConstByteView(request))) return;
  const uint8_t id = family_ == steam::Family::Ibex ? steam::kIbexFeatureController : 0;
  if (!read_reply(id, ByteView(reply)) ||
      !steam::decode_string_attribute(ConstByteView(reply), steam::kAttributeUnitSerial, ArrayView<char>(serial_)))
    serial_[0] = 0;
}

bool UsbSteamController::initialize() {
  if (!host_.set_configuration(port_, channel_.configuration)) [[unlikely]] return false;
  if (channel_.out_endpoint)
    out_ready_ = host_.start_interrupt_out(port_, channel_.out_endpoint, channel_.out_max_packet, channel_.out_interval);
  if (!host_.start_interrupt_in(port_, channel_.in_endpoint, channel_.in_max_packet, channel_.in_interval)) [[unlikely]] return false;
  if (!is_steam_receiver(device_)) {
    connected_ = true;
    if (family_ != steam::Family::Deck) state_.battery_kind = gamepad::BatteryKind::Wired;
    read_serial();
    return true;
  }
  // A receiver's slot: ask whether a controller is paired to it now (later the wireless events say so).
  uint8_t request[steam::kReportSize];
  uint8_t reply[steam::kReportSize];
  if (!steam::encode_simple(steam::kDongleGetWirelessState, ByteView(request))) [[unlikely]] return false;
  bool sent = false;
  uint8_t id = 0;
  if (family_ == steam::Family::Ibex) {
    uint8_t report[steam::kReportSize];
    id = steam::kIbexFeatureReceiver;
    sent = steam::encode_ibex_feature(id, ConstByteView(request), ByteView(report)) &&
           host_.control_out_data(port_, kClassInterfaceOut, kHidSetReport, static_cast<uint16_t>((kReportTypeFeature << 8) | id),
                                  channel_.interface_number, ConstByteView(report));
  } else {
    sent = send_command(ConstByteView(request));
  }
  bool paired = false;
  if (sent && read_reply(id, ByteView(reply)) && steam::decode_wireless_state(ConstByteView(reply), &paired)) connected_ = paired;
  return true;
}

void UsbSteamController::shutdown() {
  if (!connected()) return;
  gamepad::Output quiet;
  quiet.player = output_.player;
  (void)set_output(quiet);
  if (!lizard_) apply_lizard(true);   // (the keyboard and mouse back, for whoever uses the controller next)
}

void UsbSteamController::apply_lizard(bool on) {
  uint8_t report[steam::kReportSize];
  bool ok;
  if (on) {
    ok = send_simple(steam::kSetDefaultDigitalMappings) && send_simple(steam::kLoadDefaultSettings);
  } else {
    ok = send_simple(steam::kClearDigitalMappings) && steam::encode_lizard_off(family_, ByteView(report)) && send_command(ConstByteView(report));
  }
  if (ok) lizard_ = on;
  lizard_sent_at_ = polls_;
}

void UsbSteamController::set_in_use(bool in_use) {
  in_use_ = in_use;
  if (connected() && lizard_ == in_use) apply_lizard(!in_use);
}

bool UsbSteamController::send_motors() {
  uint8_t report[steam::kReportSize];
  motors_sent_at_ = polls_;
  switch (family_) {
    case steam::Family::Deck:
      return steam::encode_deck_rumble(output_.low_frequency, output_.high_frequency, ByteView(report)) && send_command(ConstByteView(report));
    case steam::Family::Ibex:
      return send_output_report(ConstByteView(report).first(steam::encode_ibex_rumble(output_.low_frequency, output_.high_frequency, ByteView(report))));
    case steam::Family::Controller2015: {
      // A buzz on each trackpad whose "motor" runs (renewed by poll() while it runs).
      bool ok = true;
      const struct { uint16_t strength; steam::HapticPad pad; } kMotors[] = {
          {output_.low_frequency, steam::HapticPad::Left}, {output_.high_frequency, steam::HapticPad::Right}};
      for (const auto& m : kMotors)
        if (steam::encode_rumble_train(m.pad, m.strength, ByteView(report))) ok = send_command(ConstByteView(report)) && ok;
      return ok;
    }
  }
  return false;
}

bool UsbSteamController::set_output(const gamepad::Output& output) {
  if (!connected()) return false;
  const bool was_running = output_.low_frequency || output_.high_frequency;
  output_ = output;
  const bool running = output.low_frequency || output.high_frequency;
  if (!running && !was_running) return true;   // (nothing to start or stop: the lights are not this controller's)
  if (!running && family_ == steam::Family::Controller2015) return true;   // (the pulse trains end by themselves)
  return send_motors();
}

bool UsbSteamController::poll() {
  if (!present()) return false;
  ++polls_;
  bool changed = false;
  uint8_t report[steam::kReportSize];
  uint16_t length = 0;
  for (uint32_t budget = 0; budget < 32 && host_.poll_interrupt_in(port_, channel_.in_endpoint, ByteView(report), &length); ++budget) {
    if (length > sizeof(report)) length = sizeof(report);
    const ConstByteView r = ConstByteView(report).first(length);
    const gamepad::State before = state_;
    steam::Decoded d;
    switch (family_) {
      case steam::Family::Controller2015: d = steam::decode_controller(r, &state_, &extended_); break;
      case steam::Family::Deck: d = steam::decode_deck(r, &state_, &extended_); break;
      case steam::Family::Ibex: d = steam::decode_ibex(r, &state_, &extended_); break;
    }
    switch (d.message) {
      case steam::Message::Wireless:
        if (d.wireless_event == steam::kWirelessConnected || d.wireless_event == steam::kWirelessPairing) {
          if (!connected_) {
            connected_ = true;
            lizard_ = true;              // (a controller that just connected starts in its firmware's default)
            changed = true;
            if (in_use_) apply_lizard(false);
          }
        } else if (d.wireless_event == steam::kWirelessDisconnected) {
          changed = changed || connected_;
          connected_ = false;
          state_ = gamepad::State();
          output_ = gamepad::Output();
        }
        break;
      case steam::Message::State:
        if (!connected_) {               // (input from a controller whose connection event was missed)
          connected_ = true;
          if (in_use_) apply_lizard(false);
        }
        changed = changed || before.buttons != state_.buttons || before.left_x != state_.left_x || before.left_y != state_.left_y ||
                  before.right_x != state_.right_x || before.right_y != state_.right_y || before.left_trigger != state_.left_trigger ||
                  before.right_trigger != state_.right_trigger;
        break;
      default:
        break;
    }
  }
  if (connected()) {
    const bool running = output_.low_frequency || output_.high_frequency;
    const uint32_t every = family_ == steam::Family::Controller2015 ? kHapticResendPolls : kMotorResendPolls;
    if (running && polls_ - motors_sent_at_ >= every) (void)send_motors();
    if (!lizard_ && polls_ - lizard_sent_at_ >= kLizardRefreshPolls) apply_lizard(false);   // (in case the firmware restarted)
  }
  return changed;
}

}  // namespace hardware
