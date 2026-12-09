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

// A FIDO authenticator ("security key") on USB: the HID interface whose report descriptor has the application collection of usage page
// 0xF1D0 (FIDO Alliance), usage 1 (U2F authenticator device), with a 64 byte input and a 64 byte output report and no report numbers
// (FIDO CTAP 2.1, section 11.2.8). UsbSecurityKeyTransport carries those reports for network::CtapHidDevice.
//
// Reports go out on the interface's interrupt OUT endpoint, or as SET_REPORT requests on the control pipe when the interface has none
// or the host controller cannot drive one; they come in on its interrupt IN endpoint, which is polled.
#pragma once
#include <atomic>
#include "Hardware/Bus/Usb/IUsbBus.hpp"
#include "Hardware/Bus/Usb/IUsbHostController.hpp"
#include "Network/Ssh/SshSecurityKey.hpp"

namespace hardware {

struct UsbSecurityKeyChannel {
  uint8_t configuration = 0, interface_number = 0;
  uint8_t in_endpoint = 0, out_endpoint = 0;   // out_endpoint 0: the interface has none
  uint16_t in_max_packet = 0, out_max_packet = 0;
  uint8_t in_interval = 0, out_interval = 0;
};

// The FIDO interface of the device at `port`. False if it has none (the device is then left as it was found, but for its configuration
// being set when it has HID interfaces at all).
[[nodiscard]] bool find_usb_security_key(IUsbHostController& host, uint32_t port, UsbSecurityKeyChannel* out);
// Whether the report descriptor is a FIDO authenticator's.
[[nodiscard]] bool is_fido_report_descriptor(ConstByteView descriptor);

class UsbSecurityKeyTransport final : public network::ISecurityKeyTransport {
 public:
  // How receive_report() waits between two polls of the endpoint: sleeps the calling thread for about so many milliseconds.
  using Sleep = void (*)(uint32_t milliseconds);
  UsbSecurityKeyTransport(IUsbHostController& host, uint32_t port, const UsbSecurityKeyChannel& channel, Sleep sleep);

  // Sets the configuration and starts the endpoints. False if the device does not take it.
  [[nodiscard]] bool initialize();
  // Whether the device that was there at construction still is (the port has not seen an unplug since).
  bool present() const;

  [[nodiscard]] bool send_report(ConstByteView report) override;
  [[nodiscard]] filesystem::Status receive_report(ByteView report, uint32_t timeout_ms) override;

 private:
  IUsbHostController& host_;
  uint32_t port_;
  UsbSecurityKeyChannel channel_;
  Sleep sleep_;
  uint32_t generation_;
  bool started_ = false, out_ready_ = false;
};

// Every FIDO authenticator on a USB bus as one ISecurityKeyDevice: a request goes to each authenticator plugged in at that moment, one
// after the other, until one knows the key (an authenticator that does not know a key handle says so at once, without waiting for a
// touch). Nothing is kept between requests, so authenticators may come and go.
//   network::set_security_key_device(&keys);   // makes it the system's
// One request at a time: a second caller waits for the first (for as long as a touch may take), then gets Busy.
class UsbSecurityKeys final : public network::ISecurityKeyDevice {
 public:
  UsbSecurityKeys(allocators::IAllocator& allocator, IUsbBus& bus, UsbSecurityKeyTransport::Sleep sleep);
  [[nodiscard]] filesystem::Status get_assertion(network::SecurityKeyAlgorithm algorithm, StringView application, ConstByteView key_handle, const uint8_t message_hash[32],
                                                 uint8_t sk_flags, network::SecurityKeyAssertion* out) override;
  // How many authenticators are plugged in now.
  uint32_t count();
  void set_timeouts(uint32_t touch_ms, uint32_t reply_ms) {
    touch_ms_ = touch_ms;
    reply_ms_ = reply_ms;
  }

 private:
  allocators::IAllocator& allocator_;
  IUsbBus& bus_;
  UsbSecurityKeyTransport::Sleep sleep_;
  std::atomic<bool> busy_{false};
  std::atomic<uint64_t> requests_{0};
  uint32_t touch_ms_ = 30000, reply_ms_ = 3000;
};

}  // namespace hardware
