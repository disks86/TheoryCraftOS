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
#include "Crypto/Aead.hpp"
#include "Crypto/X509.hpp"
#include "Network/Vpn/VpnService.hpp"

namespace network::vpn {

namespace {

constexpr uint32_t kKeyBytes = 32;
constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// Standard base64 with padding, as wg(8) writes keys (44 characters for 32 bytes).
bool append_base64(ConstByteView bytes, String* out) {
  for (uint64_t i = 0; i < bytes.size(); i += 3) {
    const uint64_t left = bytes.size() - i;
    const uint32_t b0 = bytes[i], b1 = left > 1 ? bytes[i + 1] : 0, b2 = left > 2 ? bytes[i + 2] : 0;
    const uint32_t group = (b0 << 16) | (b1 << 8) | b2;
    const char text[4] = {kBase64[(group >> 18) & 63], kBase64[(group >> 12) & 63], left > 1 ? kBase64[(group >> 6) & 63] : '=', left > 2 ? kBase64[group & 63] : '='};
    if (!out->append(StringView(text, 4))) [[unlikely]] return false;
  }
  return true;
}

// A WireGuard key: exactly 32 bytes in base64 (surrounding blanks ignored).
bool decode_key(StringView text, uint8_t (&key)[kKeyBytes]) {
  text = text.trimmed();
  if (text.size() != 44 || text[43] != '=') return false;
  uint8_t bytes[kKeyBytes + 2] = {};
  const int64_t length = crypto::base64_decode(text.data(), text.size(), bytes, sizeof(bytes));
  const bool good = length == kKeyBytes;
  if (good) ByteView(key, kKeyBytes).copy_from(ConstByteView(bytes, kKeyBytes));
  ByteView(bytes, sizeof(bytes)).fill(0);
  return good;
}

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

bool import_vpn_config(allocators::IAllocator& allocator, StringView file_name, StringView text, VpnProfile* out, List<VpnImportedSecret>* secrets, String* why, String* notes) {
  static_cast<void>(notes);
  static_cast<void>(allocator);
  static_cast<void>(out);
  static_cast<void>(secrets);
  switch (detect_format(file_name, text)) {
    case ConfigFormat::WireGuard: return why->assign("WireGuard configuration files cannot be read yet.") && false;
    case ConfigFormat::OpenVpn: return why->assign("OpenVPN configuration files cannot be read yet.") && false;
    case ConfigFormat::Unknown: break;
  }
  static_cast<void>(why->assign("The file is not a VPN configuration that can be read: a WireGuard .conf or an OpenVPN .ovpn file."));
  return false;
}

bool generate_vpn_key_pair(allocators::IAllocator&, crypto::IRandom& random, VpnProtocol protocol, String* private_key, String* public_key) {
  if (protocol != VpnProtocol::WireGuard) return false;
  uint8_t secret[kKeyBytes] = {}, open[kKeyBytes] = {};
  if (!random.fill(ByteView(secret, kKeyBytes))) [[unlikely]] return false;
  // Clamped as RFC 7748 and wg(8) do, so the key is the same whatever reads it.
  secret[0] &= 248;
  secret[31] = static_cast<uint8_t>((secret[31] & 127) | 64);
  crypto::x25519_public_key(secret, open);
  private_key->clear();
  public_key->clear();
  const bool good = append_base64(ConstByteView(secret, kKeyBytes), private_key) && append_base64(ConstByteView(open, kKeyBytes), public_key);
  ByteView(secret, kKeyBytes).fill(0);
  if (!good) [[unlikely]] private_key->wipe();
  return good;
}

bool vpn_public_key(allocators::IAllocator&, VpnProtocol protocol, StringView private_key, String* out) {
  if (protocol != VpnProtocol::WireGuard) return false;
  uint8_t secret[kKeyBytes] = {}, open[kKeyBytes] = {};
  if (!decode_key(private_key, secret)) return false;
  crypto::x25519_public_key(secret, open);
  ByteView(secret, kKeyBytes).fill(0);
  out->clear();
  return append_base64(ConstByteView(open, kKeyBytes), out);
}

}  // namespace network::vpn
