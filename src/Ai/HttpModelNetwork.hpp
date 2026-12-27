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

// The model downloads' way onto the network: the kernel's HTTP client over the machine's network interfaces (network::system_network_stacks()), as the App
// Manager's (Desktop/AppMan/HttpNetwork). Requests say "TheoryCraftOS-Assistant/1.0" and nothing about the user. One call at a time per object.
#pragma once
#include "Ai/ModelDownload.hpp"
#include "Allocators/IAllocator.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "Utility/String.hpp"

namespace network {
class HttpClient;
}

namespace ai {

class HttpModelNetwork final : public IModelNetwork {
 public:
  // `tls` (nullptr: https cannot be used) must outlive this.
  // `agent` (a string constant): what the requests say they come from. `referer` (also a constant, may be empty): sent as the Referer header.
  HttpModelNetwork(allocators::IAllocator& allocator, const network::TlsConfig* tls, StringView agent = "TheoryCraftOS-Assistant/1.0", StringView referer = StringView())
      : allocator_(allocator), tls_(tls), agent_(agent), referer_(referer), error_(allocator) {}

  bool fetch(StringView url, StringView accept, uint64_t max_bytes, String* body, uint32_t* status) override;
  bool post(StringView url, StringView content_type, ConstByteView body, uint64_t max_bytes, String* answer, uint32_t* status) override;
  bool download(StringView url, uint64_t offset, uint64_t* start, Sink sink, void* context, const bool* cancel) override { return download_part(url, offset, 0, start, sink, context, cancel); }
  // The same for `bytes` bytes only (0: to the end).
  bool download_part(StringView url, uint64_t offset, uint64_t bytes, uint64_t* start, Sink sink, void* context, const bool* cancel);
  StringView last_error() const override { return error_; }

 private:
  bool fail(StringView why);
  bool fail_status(uint32_t status);
  bool prepare(network::HttpClient& http);

  allocators::IAllocator& allocator_;
  const network::TlsConfig* tls_;
  StringView agent_;
  StringView referer_;
  String error_;
};

}  // namespace ai
