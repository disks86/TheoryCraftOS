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
// Configuration files of other VPN programs, and key pairs: the part of VpnService the windows use to make profiles. Each protocol's folder
// has the reader of its own file format; this file tells the formats apart and hands the text to the right one.
#include "Network/Vpn/VpnService.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnImport.hpp"
#include "Network/Vpn/WireGuard/WireGuard.hpp"

namespace network::vpn {

namespace {

// What kind of configuration file `text` is, from its contents first and its name second.
enum class ConfigFormat : uint8_t { Unknown, WireGuard, OpenVpn };

ConfigFormat detect_format(StringView file_name, StringView text) {
  // wg-quick: an [Interface] section (and [Peer] ones). OpenVPN: "client"/"remote"/"dev tun" directives or <ca> blocks.
  for (uint64_t cursor = 0;;) {
    StringView line;
    if (!VpnSettings::next_line(text, &cursor, &line)) break;
    if (line.starts_with('#') || line.starts_with(';')) continue;
    if (line.equals_ignore_case("[Interface]") || line.equals_ignore_case("[Peer]")) return ConfigFormat::WireGuard;
    if (line.starts_with("remote ") || line.equals("client") || line.starts_with("dev tun") || line.starts_with("dev tap") || line.equals("<ca>"))
      return ConfigFormat::OpenVpn;
  }
  if (file_name.ends_with(".ovpn")) return ConfigFormat::OpenVpn;
  return ConfigFormat::Unknown;
}

}  // namespace

// The importers hand secrets to a sink: they are collected as the windows want them (sealed with the profile once it is saved).
struct SecretCollector {
  allocators::IAllocator& allocator;
  List<VpnImportedSecret>* secrets;
  bool failed = false;
  static void take(void* self, StringView name, StringView value) {
    auto& c = *static_cast<SecretCollector*>(self);
    VpnImportedSecret secret(c.allocator);
    if (!secret.name.assign(name) || !secret.value.assign(value) || !c.secrets->push_back(util::move(secret))) [[unlikely]] c.failed = true;
  }
};

bool import_vpn_config(allocators::IAllocator& allocator, StringView file_path, StringView text, const IVpnImportFiles* files, VpnProfile* out,
                       List<VpnImportedSecret>* secrets, String* why, String* notes) {
  StringView file_name = file_path;
  const uint64_t slash = file_name.rfind('/');
  if (slash != StringView::npos) file_name = file_name.substr(slash + 1);
  secrets->clear();
  notes->clear();
  SecretCollector collector{allocator, secrets};
  bool good = false;
  switch (detect_format(file_name, text)) {
    case ConfigFormat::WireGuard:
      good = import_wireguard_config(text, out, &SecretCollector::take, &collector, why, notes);
      break;
    case ConfigFormat::OpenVpn:
      good = openvpn::import_openvpn_config(text, file_path, files, out, &SecretCollector::take, &collector, why, notes);
      break;
    case ConfigFormat::Unknown:
      static_cast<void>(why->assign("The file is not a VPN configuration that can be read: a WireGuard .conf or an OpenVPN .ovpn file."));
      return false;
  }
  if (good && collector.failed) [[unlikely]] {
    good = false;
    static_cast<void>(why->assign("There was not enough memory to read it."));
  }
  if (!good)
    for (VpnImportedSecret& secret : secrets->view()) secret.value.wipe();
  if (!good) secrets->clear();
  return good;
}

bool generate_vpn_key_pair(allocators::IAllocator&, crypto::IRandom& random, VpnProtocol protocol, String* private_key, String* public_key) {
  return protocol == VpnProtocol::WireGuard && wireguard_generate_key_pair(random, private_key, public_key);
}

bool vpn_public_key(allocators::IAllocator&, VpnProtocol protocol, StringView private_key, String* out) {
  return protocol == VpnProtocol::WireGuard && wireguard_public_key(private_key, out);
}

}  // namespace network::vpn
