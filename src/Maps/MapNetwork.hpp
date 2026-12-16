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

// The way to the servers maps are downloaded from: HttpMapNetwork on the machine's network; the tests have a pretended one.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace maps {

class IMapNetwork {
 public:
  using Sink = bool (*)(void* context, ConstByteView bytes);
  // Small answers. True if one arrived whole, whatever its status; *status is the HTTP status (0: no connection).
  virtual bool fetch(StringView url, uint64_t max_bytes, String* body, uint32_t* status) = 0;
  // Streams `bytes` bytes (0: all there are) from `offset` on. *start says, before the first bytes are given to `sink`, where what comes really starts: 0 if the
  // server ignored the range. `cancel` (atomic; may be null) is watched also while nothing arrives. True if all of it arrived.
  virtual bool download(StringView url, uint64_t offset, uint64_t bytes, uint64_t* start, Sink sink, void* context, const bool* cancel) = 0;
  // Why the last call failed, for the status line.
  virtual StringView last_error() const = 0;

 protected:
  constexpr IMapNetwork() = default;
  ~IMapNetwork() = default;
};

}  // namespace maps
