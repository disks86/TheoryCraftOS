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

// A line for a tunnel's log, built on the stack without allocating: text, numbers and addresses, cut off at the buffer's end.
#pragma once
#include <stdint.h>
#include "Network/Vpn/VpnTypes.hpp"
#include "Utility/StringView.hpp"

namespace network::vpn::ppp {

class LogLine {
 public:
  LogLine() = default;
  explicit LogLine(StringView text) { s(text); }
  LogLine& s(StringView text) {
    for (char c : text) {
      if (n_ >= sizeof buffer_) break;
      // (control characters from a server's message are shown as '?': a log line is one line)
      buffer_[n_++] = static_cast<uint8_t>(c) < 0x20 || c == 0x7F ? '?' : c;
    }
    return *this;
  }
  LogLine& u(uint64_t value) {
    char digits[20];
    uint32_t d = 0;
    do {
      digits[d++] = static_cast<char>('0' + value % 10);
      value /= 10;
    } while (value);
    while (d) s(StringView(&digits[--d], 1));
    return *this;
  }
  LogLine& hex(uint64_t value, uint32_t digits) {
    static constexpr char kHex[] = "0123456789abcdef";
    for (uint32_t i = digits; i-- > 0;) {
      const char c = kHex[(value >> (4 * i)) & 15];
      s(StringView(&c, 1));
    }
    return *this;
  }
  LogLine& ip(const IpAddress& address) {
    IpPrefix prefix;
    prefix.address = address;
    prefix.length = address.v6 ? 128 : 32;
    char text[64];
    const uint32_t n = format_prefix(prefix, ArrayView<char>(text, sizeof text));
    StringView all(text, n);
    const uint64_t slash = all.rfind('/');
    return s(slash == StringView::npos ? all : all.first(slash));
  }
  StringView view() const { return StringView(buffer_, n_); }

 private:
  char buffer_[320] = {};
  uint32_t n_ = 0;
};

}  // namespace network::vpn::ppp
