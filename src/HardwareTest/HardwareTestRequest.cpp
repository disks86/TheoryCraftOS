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

#include "HardwareTest/HardwareTestRequest.hpp"

namespace hardware_test {

namespace {

bool is_token(StringView text) {
  if (text.size() < Request::kMinTokenBytes || text.size() > Request::kMaxTokenBytes) return false;
  for (char c : text) {
    const bool digit = uint32_t(c - '0') < 10;
    const bool letter = uint32_t((c | 0x20) - 'a') < 26;
    if (!(digit | letter)) return false;
  }
  return true;
}

bool parse_limited(StringView text, uint64_t limit, uint64_t* out) {
  return text.size() <= 10 && text.parse_uint(out) && *out <= limit;
}

// One "name=value" line into `r`; false for a value the name does not take.
bool apply(StringView name, StringView value, Request* r) {
  uint64_t number = 0;
  if (name == "host") {
    const Optional<network::Ipv4Address> address = parse_dotted_quad(value);
    if (!address) [[unlikely]] return false;
    r->host = *address;
  } else if (name == "port") {
    if (!parse_limited(value, 65535, &number) || number == 0) [[unlikely]] return false;
    r->port = uint16_t(number);
  } else if (name == "token") {
    if (!is_token(value) || !r->token.assign(value)) [[unlikely]] return false;
  } else if (name == "end") {
    r->restart_at_end = value == "restart";
    return r->restart_at_end || value == "poweroff";
  } else if (name == "disks") {
    r->boot_disk_only = value == "boot";
    return r->boot_disk_only || value == "all";
  } else if (name == "panic-restart") {
    if (!parse_limited(value, 3600, &number)) [[unlikely]] return false;
    r->panic_restart_seconds = uint32_t(number);
  }
  return true;
}

}  // namespace

Optional<network::Ipv4Address> parse_dotted_quad(StringView text) {
  network::Ipv4Address address{};
  for (uint32_t i = 0; i < 4; ++i) {
    StringView part = text;
    if (i < 3 && !text.split_once('.', &part, &text)) [[unlikely]] return {};
    uint64_t value = 0;
    if (part.size() > 3 || !part.parse_uint(&value) || value > 255) [[unlikely]] return {};
    address.octets[i] = uint8_t(value);
  }
  return address;
}

Optional<Request> parse_request(StringView text) {
  if (text.size() > Request::kMaxFileBytes) [[unlikely]] return {};
  StringView line;
  if (!text.next_token('\n', &line) || line.trimmed() != Request::kFirstLine) [[unlikely]] return {};
  Request request;
  while (text.next_token('\n', &line)) {
    line = line.trimmed();
    if (line.empty() || line.starts_with('#')) continue;
    StringView name, value;
    if (!line.split_once('=', &name, &value) || !apply(name.trimmed(), value.trimmed(), &request)) [[unlikely]] return {};
  }
  if (request.host.is_unspecified() || request.port == 0 || request.token.empty()) [[unlikely]] return {};
  return request;
}

HostCommand HostCommandReader::take(char c) {
  if (c != '\n') {
    if (c != '\r' && !line_.push_back(c)) overlong_ = true;
    return HostCommand::None;
  }
  const HostCommand command = overlong_                  ? HostCommand::None
                              : line_.view() == "restart"  ? HostCommand::Restart
                              : line_.view() == "poweroff" ? HostCommand::PowerOff
                              : line_.view() == "picture"  ? HostCommand::Picture
                                                           : HostCommand::None;
  line_.clear();
  overlong_ = false;
  return command;
}

}  // namespace hardware_test
