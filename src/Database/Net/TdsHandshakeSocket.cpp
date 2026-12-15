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

#include "Database/Net/TdsHandshakeSocket.hpp"

namespace database {

bool TdsHandshakeSocket::pump() {
  if (!out_.view().empty() && wire_sent_ == wire_.size()) {
    wire_.clear();
    wire_sent_ = 0;
    ConstByteView rest = out_.view();
    for (uint8_t number = 1; !rest.empty(); ++number) {
      const uint64_t part = rest.size() < kMaxPacket - kHeader ? rest.size() : kMaxPacket - kHeader;
      const uint64_t length = part + kHeader;
      const uint8_t header[kHeader] = {kPrelogin, static_cast<uint8_t>(part == rest.size()), static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length), 0, 0, number, 0};
      if (!wire_.append(ConstByteView(header, kHeader)) || !wire_.append(rest.first(part))) [[unlikely]] {
        bad_ = true;
        return false;
      }
      rest = rest.subview(part);
    }
    out_.clear();
  }
  if (wire_sent_ < wire_.size()) wire_sent_ += inner_->send(wire_.view().subview(wire_sent_));
  return wire_sent_ == wire_.size() && out_.view().empty();
}

uint32_t TdsHandshakeSocket::send(ConstByteView data) {
  if (raw_) return inner_->send(data);
  if (bad_ || data.size() > (1u << 20)) [[unlikely]] return 0;
  if (!out_.append(data)) [[unlikely]] {
    bad_ = true;
    return 0;
  }
  return static_cast<uint32_t>(data.size());
}

uint32_t TdsHandshakeSocket::receive(ByteView buffer) {
  if (raw_ && body_left_ == 0) return inner_->receive(buffer);
  if (!raw_ && !pump()) return 0;   // (the server cannot have answered what it has not seen)
  if (bad_ || buffer.empty()) return 0;
  while (body_left_ == 0) {
    header_have_ += inner_->receive(ByteView(header_, kHeader).subview(header_have_));
    if (header_have_ < kHeader) return 0;
    header_have_ = 0;
    const uint32_t length = (uint32_t{header_[2]} << 8) | header_[3];
    if ((header_[0] != kPrelogin && header_[0] != kReply) || length < kHeader) [[unlikely]] {
      bad_ = true;
      return 0;
    }
    body_left_ = length - kHeader;
  }
  const uint32_t got = inner_->receive(buffer.size() > body_left_ ? buffer.first(body_left_) : buffer);
  body_left_ -= got;
  return got;
}

uint32_t TdsHandshakeSocket::available() const {
  const uint32_t below = inner_->available();
  if (raw_ && body_left_ == 0) return below;
  return body_left_ ? (below < body_left_ ? below : body_left_) : (below > kHeader ? below - kHeader : 0);
}

}  // namespace database
