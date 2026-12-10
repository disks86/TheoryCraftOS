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

#include "Network/Vpn/Ppp/PppSettings.hpp"
#include "Network/Vpn/Ppp/Mppe.hpp"

namespace network::vpn::ppp {

namespace {

// A comma-separated list of names, each mapped to a bit. False for an unknown name or an empty list.
template <uint32_t N>
bool parse_list(StringView text, const char* const (&names)[N], const uint32_t (&bits)[N], uint32_t* out) {
  uint32_t value = 0;
  StringView rest = text;
  StringView token;
  bool any = false;
  while (rest.next_token(',', &token)) {
    const StringView name = token.trimmed();
    if (name.empty()) continue;
    bool known = false;
    for (uint32_t i = 0; i < N; ++i)
      if (name.equals_ignore_case(StringView(names[i]))) {
        value |= bits[i];
        known = true;
      }
    if (!known) [[unlikely]] return false;
    any = true;
  }
  if (!any) [[unlikely]] return false;
  *out = value;
  return true;
}

}  // namespace

bool config_from_settings(const VpnSettings& settings, const PppConfig& defaults, bool pptp, PppConfig* out, const char** why) {
  PppConfig c = defaults;
  static const char* const kAuthNames[] = {"pap", "chap", "mschapv2", "eap", "eap-tls", "peap"};
  static const uint32_t kAuthBits[] = {kAuthPap, kAuthChap, kAuthMsChapV2, kAuthEap, kAuthEapTls, kAuthPeap};
  const StringView auth = settings.get(keys::kAuth).trimmed();
  if (!auth.empty() && !parse_list(auth, kAuthNames, kAuthBits, &c.auth)) [[unlikely]] {
    *why = "ppp_auth must list pap, chap, mschapv2, eap, peap or eap-tls";
    return false;
  }
  const StringView binding = settings.get(keys::kPeapCryptoBinding).trimmed();
  if (!binding.empty()) {
    if (binding.equals_ignore_case("require")) c.peap_require_binding = true;
    else if (binding.equals_ignore_case("allow")) c.peap_require_binding = false;
    else [[unlikely]] {
      *why = "peap_crypto_binding must be require or allow";
      return false;
    }
  }
  const StringView inner = settings.get(keys::kEapInner).trimmed();
  if (!inner.empty()) {
    if (inner.equals_ignore_case("mschapv2") || inner.equals_ignore_case("eap-mschapv2")) c.peap_inner = 26;
    else if (inner.equals_ignore_case("gtc") || inner.equals_ignore_case("eap-gtc")) c.peap_inner = 6;
    else if (inner.equals_ignore_case("tls") || inner.equals_ignore_case("eap-tls")) c.peap_inner = 13;
    else [[unlikely]] {
      *why = "eap_inner must be mschapv2, gtc or tls";
      return false;
    }
  }
  const StringView version = settings.get(keys::kPeapVersion).trimmed();
  if (!version.empty()) {
    if (version.equals("0")) c.peap_max_version = 0;
    else if (version.equals("1")) c.peap_max_version = 1;
    else [[unlikely]] {
      *why = "peap_version must be 0 or 1";
      return false;
    }
  }
  const StringView label = settings.get(keys::kPeapV1Label).trimmed();
  if (!label.empty()) {
    if (label.equals_ignore_case("peap")) c.peap_v1_eap_label = false;
    else if (label.equals_ignore_case("eap")) c.peap_v1_eap_label = true;
    else [[unlikely]] {
      *why = "peap_v1_label must be peap or eap";
      return false;
    }
  }
  const StringView mppe = settings.get(keys::kMppe).trimmed();
  if (!mppe.empty()) {
    if (mppe.equals_ignore_case("require")) c.mppe = MppePolicy::Require;
    else if (mppe.equals_ignore_case("allow")) c.mppe = MppePolicy::Allow;
    else if (mppe.equals_ignore_case("refuse")) c.mppe = MppePolicy::Refuse;
    else [[unlikely]] {
      *why = "mppe must be require, allow or refuse";
      return false;
    }
  }
  static const char* const kBitNames[] = {"40", "56", "128"};
  static const uint32_t kBitValues[] = {kMppe40, kMppe56, kMppe128};
  const StringView bits = settings.get(keys::kMppeBits).trimmed();
  if (!bits.empty() && !parse_list(bits, kBitNames, kBitValues, &c.mppe_bits)) [[unlikely]] {
    *why = "mppe_bits must list 40, 56 or 128";
    return false;
  }
  c.mppe_stateful = settings.get_bool(keys::kMppeStateful, defaults.mppe_stateful);
  c.mppc = settings.get_bool(keys::kMppc, defaults.mppc);
  const uint64_t mru = settings.get_uint(keys::kMru, defaults.mru, 65535);
  if (mru < 128 || mru > 1500) [[unlikely]] {
    *why = "ppp_mru must be 128 to 1500";
    return false;
  }
  c.mru = static_cast<uint16_t>(mru);
  c.header_compression = settings.get_bool(keys::kHeaderCompression, defaults.header_compression);
  c.ipv6 = settings.get_bool(keys::kIpv6, defaults.ipv6);
  c.echo_interval_ms = static_cast<uint32_t>(settings.get_uint(keys::kEchoInterval, defaults.echo_interval_ms / 1000, 3600) * 1000);
  c.echo_failures = static_cast<uint32_t>(settings.get_uint(keys::kEchoFailure, defaults.echo_failures, 100));
  if (c.echo_failures == 0) c.echo_failures = 1;
  const uint64_t mtu = settings.get_uint(network::vpn::keys::kMtu, 0, 9000);
  c.mtu_override = static_cast<uint16_t>(mtu);
  if (pptp) {
    if (c.mppe != MppePolicy::Require || c.mppe_bits != kMppe128) [[unlikely]] {
      *why = "PPTP needs 128-bit MPPE: mppe must be require and mppe_bits 128";
      return false;
    }
    if ((c.auth & ~(kAuthMsChapV2 | kAuthEapAny)) != 0) [[unlikely]] {
      *why = "PPTP needs a sign-in that makes MPPE keys: ppp_auth may list mschapv2, eap, peap and eap-tls";
      return false;
    }
  }
  if (c.mppe == MppePolicy::Require && !(c.auth & (kAuthMsChapV2 | kAuthEapAny))) [[unlikely]] {
    *why = "MPPE keys come from MS-CHAPv2, PEAP or EAP-TLS: mppe require needs mschapv2, eap, peap or eap-tls in ppp_auth";
    return false;
  }
  *out = c;
  return true;
}

}  // namespace network::vpn::ppp
