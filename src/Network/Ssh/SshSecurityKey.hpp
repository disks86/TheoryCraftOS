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

// FIDO authenticators ("security keys") as SSH uses them (OpenSSH's PROTOCOL.u2f): the private key of an sk-ssh-ed25519@openssh.com or
// sk-ecdsa-sha2-nistp256@openssh.com key stays in the authenticator, and a key file holds only a handle that the authenticator turns
// back into the key when it is asked to sign.
//   ISecurityKeyDevice     something that makes such a signature (an assertion).
//   ISecurityKeyTransport  64 byte HID reports to and from one authenticator (USB: src/Hardware/SecurityKey/UsbSecurityKey.hpp).
//   CtapHidDevice          an ISecurityKeyDevice that speaks CTAPHID over a transport (FIDO Client to Authenticator Protocol 2.1, section
//                          11.2): CTAP2 authenticatorGetAssertion where the authenticator has it, the U2F (CTAP1) authenticate message
//                          for ECDSA keys where it does not.
// Not done: a PIN or other user verification (CTAP2 authenticatorClientPIN). A key made with "verify-required" is refused as Unsupported.
#pragma once
#include "FileSystem/FileSystemTypes.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace network {

enum class SecurityKeyAlgorithm : uint8_t { EcdsaP256, Ed25519 };

struct SecurityKeyAssertion {
  uint8_t flags = 0;         // what the authenticator says happened: 0x01 the user touched it, 0x04 the user was verified
  uint32_t counter = 0;      // its signature counter
  uint8_t signature[64] = {};   // ECDSA: r then s, 32 bytes each, big endian. Ed25519: the signature.
};

class ISecurityKeyDevice {
 public:
  // A signature by the key behind `key_handle` for `application` (an SSH key's is "ssh:" unless it was made otherwise) over
  //   SHA-256(application) || flags || counter (big endian) || message_hash
  // which is what the authenticator signs (PROTOCOL.u2f). `sk_flags` are the key's (SshPrivateKey::kSkUserPresence, ...). It waits for the
  // user's touch for as long as the device's own time limit.
  //   Ok
  //   NoMedia        no authenticator is connected
  //   AccessDenied   the authenticator does not know the key (another authenticator made it), or nobody touched it in time
  //   Unsupported    the authenticator cannot do it: it has no such algorithm, or the key wants a PIN (user verification)
  //   IoError        the authenticator stopped answering or answered nonsense
  //   OutOfMemory
  [[nodiscard]] virtual filesystem::Status get_assertion(SecurityKeyAlgorithm algorithm, StringView application, ConstByteView key_handle,
                                                         const uint8_t message_hash[32], uint8_t sk_flags, SecurityKeyAssertion* out) = 0;

 protected:
  ISecurityKeyDevice() = default;
  ~ISecurityKeyDevice() = default;
};

// The authenticator that keys without one of their own sign with (SshPrivateKey::set_security_key_device): whoever drives the USB ports
// installs it. Null (the start value): none.
void set_security_key_device(ISecurityKeyDevice* device);
ISecurityKeyDevice* security_key_device();

// HID reports to and from one authenticator. A report is kReportSize bytes of payload (no report number).
class ISecurityKeyTransport {
 public:
  static constexpr uint32_t kReportSize = 64;
  // Sends one output report. False if the device is gone or the transfer failed.
  [[nodiscard]] virtual bool send_report(ConstByteView report) = 0;
  // Waits up to `timeout_ms` for an input report (into `report`, kReportSize bytes).
  //   Ok, Busy (none came in that time: not an error), NoMedia (the device is gone), IoError
  [[nodiscard]] virtual filesystem::Status receive_report(ByteView report, uint32_t timeout_ms) = 0;

 protected:
  ISecurityKeyTransport() = default;
  ~ISecurityKeyTransport() = default;
};

class CtapHidDevice final : public ISecurityKeyDevice {
 public:
  // `nonce_seed` makes the eight byte nonce of the channel request different for every device and start (any value will do; two clients
  // of one device must not use the same).
  CtapHidDevice(allocators::IAllocator& allocator, ISecurityKeyTransport& transport, uint64_t nonce_seed);

  // How long get_assertion() waits for the user's touch (the default is 30 seconds), and how long for any other answer (3 seconds).
  void set_timeouts(uint32_t touch_ms, uint32_t reply_ms) {
    touch_ms_ = touch_ms;
    reply_ms_ = reply_ms;
  }
  [[nodiscard]] filesystem::Status get_assertion(SecurityKeyAlgorithm algorithm, StringView application, ConstByteView key_handle, const uint8_t message_hash[32],
                                                 uint8_t sk_flags, SecurityKeyAssertion* out) override;

  // What CTAPHID_INIT told about the device (after the first get_assertion(), or open()).
  static constexpr uint8_t kCapabilityWink = 0x01, kCapabilityCbor = 0x04, kCapabilityNoMsg = 0x08;
  [[nodiscard]] filesystem::Status open();
  uint8_t capabilities() const { return capabilities_; }
  uint8_t protocol_version() const { return protocol_version_; }

 private:
  [[nodiscard]] filesystem::Status exchange(uint8_t command, ConstByteView request, ByteBuffer* reply, uint32_t timeout_ms);
  [[nodiscard]] filesystem::Status send_message(uint32_t channel, uint8_t command, ConstByteView payload);
  [[nodiscard]] filesystem::Status receive_message(uint32_t channel, uint8_t command, ByteBuffer* payload, uint32_t timeout_ms);
  void cancel();
  [[nodiscard]] filesystem::Status assert_ctap2(SecurityKeyAlgorithm algorithm, StringView application, ConstByteView key_handle, const uint8_t message_hash[32],
                                                uint8_t sk_flags, SecurityKeyAssertion* out);
  [[nodiscard]] filesystem::Status assert_u2f(StringView application, ConstByteView key_handle, const uint8_t message_hash[32], uint8_t sk_flags,
                                              SecurityKeyAssertion* out);

  allocators::IAllocator& allocator_;
  ISecurityKeyTransport& transport_;
  uint64_t nonce_seed_;
  uint32_t channel_ = 0;
  uint32_t touch_ms_ = 30000, reply_ms_ = 3000;
  uint8_t capabilities_ = 0, protocol_version_ = 0;
  bool open_ = false;
};

}  // namespace network
