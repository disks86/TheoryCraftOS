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

// The server's side of EAP-TLS inside PEAP ("PEAP-TLS", Windows' "Smart card or other certificate" inside Protected EAP) for the test
// servers: TLS 1.2 through octest::TlsServer, the client's certificate required, the EAP-TLS framing (RFC 5216 3.1: L, M and S flags,
// acknowledgements both ways) written out here from the RFC on its own. The MSK is the RFC 5216 2.3 key material's first 64 bytes; the
// PEAP server takes its first 32 as the ISK ([MS-PEAP] 3.1.5.5.2.2).
#pragma once
#include <memory>
#include <string>
#include <vector>
#include "OpenConnectTestTls.hpp"

namespace vpntest {

struct InnerEapTlsServer {
  enum class Step { Send, Done, Failed };
  size_t fragment = 700;   // TLS data per request
  std::unique_ptr<octest::TlsServer> tls;
  std::vector<uint8_t> in, out, client_certificate, msk;
  size_t out_at = 0;
  std::string failure;
  int fragments_in = 0, fragments_out = 0;

  // The EAP-TLS Start (type data: type 13, the S flag).
  std::vector<uint8_t> start(crypto::IRandom& random, const std::vector<uint8_t>& server_der, const uint8_t* server_key) {
    tls = std::make_unique<octest::TlsServer>(random, server_der, server_key);
    tls->request_certificate = true;
    in.clear();
    out.clear();
    out_at = 0;
    return {13, 0x20};
  }
  std::vector<uint8_t> next_fragment() {
    const size_t remaining = out.size() - out_at, n = remaining < fragment ? remaining : fragment;
    uint8_t flags = 0;
    if (out_at == 0 && n < remaining) flags = 0x80;
    if (n < remaining) flags |= 0x40;
    std::vector<uint8_t> d = {13, flags};
    if (flags & 0x80) {
      const uint32_t t = static_cast<uint32_t>(out.size());
      d.insert(d.end(), {static_cast<uint8_t>(t >> 24), static_cast<uint8_t>(t >> 16), static_cast<uint8_t>(t >> 8), static_cast<uint8_t>(t)});
    }
    d.insert(d.end(), out.begin() + out_at, out.begin() + out_at + n);
    out_at += n;
    if (out_at == out.size()) out.clear(), out_at = 0;
    ++fragments_out;
    return d;
  }
  // One response's type data (13, flags, [length], TLS data): Send with *next the next request's type data, or Done (msk and
  // client_certificate set), or Failed (failure says why).
  Step response(const std::vector<uint8_t>& data, std::vector<uint8_t>* next) {
    if (!tls || data.size() < 2 || data[0] != 13) return failure = "not an EAP-TLS response", Step::Failed;
    const uint8_t flags = data[1];
    const size_t at = 2 + ((flags & 0x80) ? 4 : 0);
    if (at > data.size()) return failure = "a short EAP-TLS response", Step::Failed;
    const std::vector<uint8_t> piece(data.begin() + static_cast<long>(at), data.end());
    if (!piece.empty()) {
      ++fragments_in;
      in.insert(in.end(), piece.begin(), piece.end());
      if (flags & 0x40) {
        *next = {13, 0};   // (an acknowledgement: the next fragment, please)
        return Step::Send;
      }
      const bool ok = tls->receive(ConstByteView(in.data(), in.size()));
      in.clear();
      if (!ok) return failure = std::string("inner TLS: ") + tls->failure(), Step::Failed;
      const std::vector<uint8_t> t = tls->take_output();
      out.insert(out.end(), t.begin(), t.end());
    } else if (!out.empty()) {
      *next = next_fragment();   // (the client acknowledged a fragment)
      return Step::Send;
    }
    if (!out.empty()) {
      *next = next_fragment();
      return Step::Send;
    }
    if (!tls->established()) return failure = "the inner TLS handshake stalled", Step::Failed;
    if (tls->client_certificate.empty()) return failure = "no client certificate inside PEAP", Step::Failed;
    client_certificate = tls->client_certificate;
    uint8_t material[64];
    if (!tls->export_keying_material("client EAP encryption", nullptr, 0, false, material, 64)) return failure = "no inner key material", Step::Failed;
    msk.assign(material, material + 64);
    return Step::Done;
  }
};

}  // namespace vpntest
