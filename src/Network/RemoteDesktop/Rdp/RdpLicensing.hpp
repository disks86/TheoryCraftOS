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

// RDP licensing, the client side (MS-RDPELE, MS-RDPBCGR 2.2.1.12). Most servers end it at once with an error alert that says
// STATUS_VALID_CLIENT; a Remote Desktop Session Host with a licence server sends a License Request instead, and the client answers with a
// New License Request (a premaster secret encrypted with the server's RSA key, from its proprietary certificate or the X.509 chain it
// sends), proves it holds the licensing keys in the Platform Challenge Response, and is given a licence (New License or Upgrade License),
// which is decrypted and checked. Licences are not kept between sessions (every connection asks for a new one, as a client without a
// licence store does: the server issues temporary licences to such clients and permanent ones on their second connection).
//
// The PDUs are what follows the security header (the preamble and the message); answers are appended without the security header (the
// caller adds SEC_LICENSE_PKT).
#pragma once
#include "Crypto/Random.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::remote::rdp {

class RdpLicensing {
 public:
  enum class Result : uint8_t { Continue, Done, Failed };

  // `user` and `machine` are what the server records the licence for. Copied.
  RdpLicensing(allocators::IAllocator& allocator, crypto::IRandom& random);
  ~RdpLicensing();
  RdpLicensing(const RdpLicensing&) = delete;
  RdpLicensing& operator=(const RdpLicensing&) = delete;

  [[nodiscard]] bool set_client(StringView user, StringView machine);
  // One licensing PDU from the server. Continue: send what was appended to `out`; Done: licensing is over and the session goes on; Failed:
  // error() says why.
  Result receive(ConstByteView pdu, ByteBuffer* out);
  // Why licensing failed, as a sentence fragment ("the server has no licences left"); empty otherwise.
  StringView error() const { return error_.view(); }

  // --- Pieces, public for the tests (MS-RDPELE 5.1, MS-RDPBCGR 5.3.5)
  // The master secret and the session key blob from the premaster secret and the two randoms.
  static void derive_keys(const uint8_t premaster[48], const uint8_t client_random[32], const uint8_t server_random[32], uint8_t mac_salt[16], uint8_t licensing_key[16]);
  // The MAC of licensing data: MD5(salt || pad2 || SHA1(salt || pad1 || length || data)), 16 bytes.
  static void mac(const uint8_t mac_salt[16], ConstByteView data, uint8_t out[16]);

 private:
  struct State;
  Result fail(StringView why);
  Result on_license_request(ConstByteView body, ByteBuffer* out);
  Result on_platform_challenge(ConstByteView body, ByteBuffer* out);
  Result on_new_license(ConstByteView body);
  Result on_error_alert(ConstByteView body, ByteBuffer* out);

  allocators::IAllocator& allocator_;
  crypto::IRandom& random_;
  String user_, machine_, error_;
  UniquePointer<State> state_;   // (made by the License Request)
};

}  // namespace network::remote::rdp
