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

// The map downloads' way onto the machine's network: the assistant's downloads' (Ai/HttpModelNetwork.hpp), under a name of its own.
#pragma once
#include "Ai/HttpModelNetwork.hpp"
#include "Maps/MapNetwork.hpp"

namespace maps {

// Requests say `agent` (a string constant) and nothing about the user. One call at a time per object. (The Knowledge Base has one of its own.)
class HttpMapNetwork final : public IMapNetwork {
 public:
  // `tls` (null: https cannot be used) must outlive this. `referer` (a constant, may be empty): sent as the Referer header.
  HttpMapNetwork(allocators::IAllocator& allocator, const network::TlsConfig* tls, StringView agent = "TheoryCraftOS-Maps/1.0", StringView referer = StringView())
      : http_(allocator, tls, agent, referer) {}
  bool fetch(StringView url, uint64_t max_bytes, String* body, uint32_t* status) override { return http_.fetch(url, "*/*", max_bytes, body, status); }
  bool download(StringView url, uint64_t offset, uint64_t bytes, uint64_t* start, Sink sink, void* context, const bool* cancel) override { return http_.download_part(url, offset, bytes, start, sink, context, cancel); }
  StringView last_error() const override { return http_.last_error(); }

 private:
  ai::HttpModelNetwork http_;
};

}  // namespace maps
