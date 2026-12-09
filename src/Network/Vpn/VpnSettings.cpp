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

#include "Network/Vpn/VpnSettings.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Utility/Move.hpp"

namespace network::vpn {

bool VpnSettings::valid_key(StringView key) {
  if (key.empty() || key.size() > kMaxKeyBytes) return false;
  for (char c : key) {
    const bool ok = static_cast<uint32_t>(c - 'a') < 26 || static_cast<uint32_t>(c - 'A') < 26 || static_cast<uint32_t>(c - '0') < 10 || c == '_' || c == '-' || c == '.';
    if (!ok) return false;
  }
  return true;
}

int64_t VpnSettings::find(StringView key) const {
  for (uint64_t i = 0; i < entries_.count(); ++i)
    if (entries_[i].key.view().equals(key)) return static_cast<int64_t>(i);
  return -1;
}

bool VpnSettings::assign(const VpnSettings& other) {
  if (this == &other) return true;
  entries_.clear();
  for (const Entry& e : other.entries_) {
    Entry made(*allocator_);
    if (!made.key.assign(e.key.view()) || !made.value.assign(e.value.view()) || !entries_.push_back(util::move(made))) [[unlikely]] {
      entries_.clear();
      return false;
    }
  }
  return true;
}

StringView VpnSettings::get(StringView key) const {
  const int64_t i = find(key);
  return i < 0 ? StringView() : entries_[static_cast<uint64_t>(i)].value.view();
}

bool VpnSettings::has(StringView key) const { return find(key) >= 0; }

bool VpnSettings::set(StringView key, StringView value) {
  if (!valid_key(key) || value.size() > kMaxValueBytes || value.contains('\0')) return false;
  const int64_t i = find(key);
  if (value.empty()) {
    if (i >= 0) entries_.remove_at(static_cast<uint64_t>(i));
    return true;
  }
  if (i >= 0) return entries_[static_cast<uint64_t>(i)].value.assign(value);
  if (entries_.count() >= kMaxSettings) return false;
  Entry made(*allocator_);
  if (!made.key.assign(key) || !made.value.assign(value)) [[unlikely]] return false;
  return entries_.push_back(util::move(made));
}

void VpnSettings::remove(StringView key) {
  const int64_t i = find(key);
  if (i >= 0) entries_.remove_at(static_cast<uint64_t>(i));
}

bool VpnSettings::get_bool(StringView key, bool fallback) const {
  const StringView v = get(key).trimmed();
  if (v.equals("1") || v.equals_ignore_case("true") || v.equals_ignore_case("yes") || v.equals_ignore_case("on")) return true;
  if (v.equals("0") || v.equals_ignore_case("false") || v.equals_ignore_case("no") || v.equals_ignore_case("off")) return false;
  return fallback;
}

uint64_t VpnSettings::get_uint(StringView key, uint64_t fallback, uint64_t limit) const {
  const StringView v = get(key).trimmed();
  uint64_t value = 0;
  if (v.empty() || v.size() > 19 || !v.parse_uint(&value) || value > limit) return fallback;
  return value;
}

bool VpnSettings::set_uint(StringView key, uint64_t value) {
  String text(*allocator_);
  return text.append_uint(value) && set(key, text.view());
}

bool VpnSettings::next_line(StringView list, uint64_t* cursor, StringView* line) {
  while (*cursor < list.size()) {
    uint64_t end = list.find('\n', *cursor);
    if (end == StringView::npos) end = list.size();
    const StringView piece = list.substr(*cursor, end - *cursor).trimmed();
    *cursor = end + 1;
    if (!piece.empty()) {
      *line = piece;
      return true;
    }
  }
  return false;
}

bool VpnSettings::serialize(String* out) const {
  out->clear();
  for (const Entry& e : entries_) {
    if (!out->append(e.key.view()) || !out->push_back('=')) [[unlikely]] return false;
    for (char c : e.value.view()) {
      bool good;
      if (c == '\\') good = out->append("\\\\");
      else if (c == '\n') good = out->append("\\n");
      else if (c == '\r') good = out->append("\\r");
      else good = out->push_back(c);
      if (!good) [[unlikely]] return false;
    }
    if (!out->push_back('\n')) [[unlikely]] return false;
  }
  return true;
}

bool VpnSettings::parse(StringView text) {
  entries_.clear();
  uint64_t at = 0;
  while (at < text.size()) {
    uint64_t end = text.find('\n', at);
    if (end == StringView::npos) end = text.size();
    const StringView line = text.substr(at, end - at);
    at = end + 1;
    if (line.empty()) continue;
    StringView key, raw;
    if (!line.split_once('=', &key, &raw) || !valid_key(key) || has(key) || entries_.count() >= kMaxSettings) {
      entries_.clear();
      return false;
    }
    Entry made(*allocator_);
    bool good = made.key.assign(key);
    for (uint64_t i = 0; good && i < raw.size(); ++i) {
      char c = raw[i];
      if (c == '\\') {
        if (i + 1 >= raw.size()) {
          good = false;
          break;
        }
        const char e = raw[++i];
        c = e == 'n' ? '\n' : e == 'r' ? '\r' : e == '\\' ? '\\' : '\0';
        if (c == '\0') {
          good = false;
          break;
        }
      } else if (c == '\0') {
        good = false;
        break;
      }
      good = made.value.push_back(c);
    }
    good = good && made.value.size() <= kMaxValueBytes && !made.value.empty() && entries_.push_back(util::move(made));
    if (!good) {
      entries_.clear();
      return false;
    }
  }
  return true;
}

// --- profiles

bool VpnProfile::assign(const VpnProfile& other) {
  if (this == &other) return true;
  id = other.id;
  protocol = other.protocol;
  port = other.port;
  return name.assign(other.name.view()) && server.assign(other.server.view()) && settings.assign(other.settings);
}

StringView VpnProfile::host() const {
  StringView h = server.view().trimmed();
  if (h.starts_with('[')) {
    const uint64_t close = h.find(']');
    return close == StringView::npos ? StringView() : h.substr(1, close - 1);
  }
  const uint64_t slash = h.find('/');
  return slash == StringView::npos ? h : h.first(slash);
}

namespace {

bool has_control(StringView text) {
  for (char c : text)
    if (static_cast<uint8_t>(c) < 0x20 || c == 0x7F) return true;
  return false;
}

bool valid_host(StringView host) {
  if (host.empty() || host.size() > VpnProfile::kMaxServerBytes) return false;
  Ipv6Address v6;
  if (parse_ipv6(host, &v6)) return true;
  for (char c : host) {
    const bool ok = static_cast<uint32_t>(c - 'a') < 26 || static_cast<uint32_t>(c - 'A') < 26 || static_cast<uint32_t>(c - '0') < 10 || c == '.' || c == '-' || c == '_';
    if (!ok) return false;
  }
  return host.front() != '.' && host.front() != '-';
}

bool valid_list(const VpnSettings& settings, StringView key, bool prefixes) {
  const StringView list = settings.get(key);
  uint64_t cursor = 0;
  StringView line;
  while (VpnSettings::next_line(list, &cursor, &line)) {
    if (prefixes) {
      IpPrefix p;
      if (!parse_prefix(line, &p)) return false;
    } else {
      Ipv4Address v4;
      Ipv6Address v6;
      if (!parse_ipv4(line, &v4) && !parse_ipv6(line, &v6)) return false;
    }
  }
  return true;
}

}  // namespace

bool valid_profile(const VpnProfile& profile, const char** why) {
  const char* reason = nullptr;
  const StringView name = profile.name.view().trimmed();
  const StringView server = profile.server.view().trimmed();
  if (name.empty() || name.size() > VpnProfile::kMaxNameBytes || has_control(profile.name.view())) reason = "Type a name for the connection.";
  else if (static_cast<uint32_t>(profile.protocol) >= kVpnProtocolCount) reason = "Choose the type of VPN.";
  else if (server.empty() || has_control(server) || !valid_host(profile.host()) ||
           (profile.protocol != VpnProtocol::OpenConnect && server.size() != profile.host().size() && !server.starts_with('[')))
    reason = "Type the server's name or address.";
  else if (!valid_list(profile.settings, keys::kDns, false)) reason = "A DNS server is not an address.";
  else if (!valid_list(profile.settings, keys::kRoutes, true) || !valid_list(profile.settings, keys::kExcludedRoutes, true)) reason = "A route is not an address range such as 10.0.0.0/8.";
  else if (profile.settings.has(keys::kMtu) && profile.settings.get_uint(keys::kMtu, 0, 9000) != 0 && profile.settings.get_uint(keys::kMtu, 0, 9000) < 576)
    reason = "The largest packet size must be between 576 and 9000 bytes.";
  else if (profile.settings.has(keys::kMtu) && profile.settings.get_uint(keys::kMtu, 1u << 20, 9000) == (1u << 20)) reason = "The largest packet size must be between 576 and 9000 bytes.";
  if (why) *why = reason;
  return reason == nullptr;
}

}  // namespace network::vpn
