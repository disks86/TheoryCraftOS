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

#include "Network/Vpn/Ppp/PppEapTls.hpp"
#include "Crypto/X509.hpp"
#include "Network/Vpn/Ipsec/IpsecIdentity.hpp"
#include "Network/Vpn/VpnSettings.hpp"

namespace network::vpn::ppp {

EapTlsSetup::EapTlsSetup(const TunnelEnvironment& env, const PppConfig& config)
    : env_(env), config_(config), identity_(*env.allocator), server_name_(*env.allocator), tofu_key_(*env.allocator), session_name_(*env.allocator) {}

bool EapTlsSetup::load(TunnelError* error, const char** why) {
  const VpnSettings& s = env_.profile->settings;
  const StringView name = s.get(keys::kEapServerName).trimmed();
  if (!server_name_.assign(name.empty() ? env_.server_name : name.equals("*") ? StringView() : name) ||
      !tofu_key_.assign("ppp-eap:") || !tofu_key_.append(env_.server_name)) [[unlikely]] {
    *error = TunnelError::Internal;
    *why = "out of memory";
    return false;
  }
  const StringView cert = s.get(network::vpn::keys::kClientCertificate);
  // The name TLS sessions are kept under: "ppp-eap:<profile>:<server>:<user>:<hash>", the hash (FNV-1a) covering the CA, the EAP server
  // name and the certificate, so that a session is never resumed after the trust it was made under changed.
  uint64_t h = 0xCBF29CE484222325ull;
  auto mix = [&h](StringView text) {
    for (char c : text) h = (h ^ static_cast<uint8_t>(c)) * 0x100000001B3ull;
    h = (h ^ 0xFF) * 0x100000001B3ull;
  };
  mix(s.get(network::vpn::keys::kCaCertificate));
  mix(server_name_.view());
  mix(cert);
  if (!session_name_.assign("ppp-eap:") || !session_name_.append_uint(env_.profile->id) || !session_name_.append(":") ||
      !session_name_.append(env_.server_name) || !session_name_.append(":") || !session_name_.append(s.get(network::vpn::keys::kUser)) ||
      !session_name_.append(":") || !session_name_.append_uint(h)) [[unlikely]] {
    *error = TunnelError::Internal;
    *why = "out of memory";
    return false;
  }
  const bool only_tls = (config_.auth & ~kAuthEapTls) == 0;
  const bool peap_tls = (config_.auth & kAuthPeap) && config_.peap_inner == 13;
  if (cert.trimmed().empty()) {
    if (only_tls) [[unlikely]] {
      *error = TunnelError::Configuration;
      *why = "EAP-TLS signs in with this computer's certificate, and none is set (cert)";
      return false;
    }
    if (peap_tls) [[unlikely]] {
      *error = TunnelError::Configuration;
      *why = "PEAP with EAP-TLS inside signs in with this computer's certificate, and none is set (cert)";
      return false;
    }
    return true;   // (EAP-TLS is then Nak-ed; PEAP answers a certificate request with an empty Certificate, [MS-PEAP] 3.1.5.4)
  }
  String key(*env_.allocator);
  if (!env_.secrets || !env_.secrets->secret(network::vpn::secrets::kPrivateKey, &key)) [[unlikely]] {
    *error = TunnelError::Cancelled;
    *why = "no private key was given for the certificate (private_key)";
    return false;
  }
  tls::KeyLoadStatus st = tls::ClientIdentity::key_is_encrypted(key.view()) ? tls::KeyLoadStatus::NeedPassword : identity_.load(cert, key.view(), StringView());
  if (st == tls::KeyLoadStatus::NeedPassword) {
    String pass(*env_.allocator);
    if (!env_.secrets->secret(network::vpn::secrets::kKeyPassword, &pass)) [[unlikely]] {
      key.wipe();
      *error = TunnelError::Cancelled;
      *why = "the private key's password was not given";
      return false;
    }
    st = identity_.load(cert, key.view(), pass.view());
    pass.wipe();
  }
  key.wipe();
  if (st != tls::KeyLoadStatus::Ok) [[unlikely]] {
    *error = st == tls::KeyLoadStatus::OutOfMemory     ? TunnelError::Internal
             : st == tls::KeyLoadStatus::WrongPassword ? TunnelError::Authentication
             : st == tls::KeyLoadStatus::Unsupported   ? TunnelError::Unsupported
                                                        : TunnelError::Configuration;
    *why = st == tls::KeyLoadStatus::WrongPassword ? "the private key's password is wrong"
           : st == tls::KeyLoadStatus::Unsupported ? "the private key's type is not supported for EAP-TLS (RSA, ECDSA P-256 and P-384 are)"
           : st == tls::KeyLoadStatus::OutOfMemory ? "out of memory"
                                                   : "the certificate (cert) or its private key cannot be read, or they do not belong together";
    return false;
  }
  have_identity_ = true;
  return true;
}

eap::TlsPeerConfig EapTlsSetup::peer_config() {
  eap::TlsPeerConfig c;
  c.transport = env_.transport;
  c.wall_clock = env_.wall_clock;
  c.wall_clock_context = env_.wall_clock_context;
  c.random = env_.random;
  c.identity = have_identity_ ? &identity_ : nullptr;
  c.server_check = this;
  c.require_crypto_binding = config_.peap_require_binding;
  c.sessions = env_.tls_sessions;
  c.session_name = session_name_.c_str();
  return c;
}

TunnelError EapTlsSetup::check_eap_server(ConstByteView leaf, const char** why) {
  if (leaf.empty()) [[unlikely]] {
    *why = "it showed no certificate";
    return TunnelError::ServerIdentity;
  }
  ipsec::CertificateSet chain(*env_.allocator);
  if (!chain.add(leaf)) [[unlikely]] {
    *why = "out of memory";
    return TunnelError::Internal;
  }
  crypto::Certificate parsed;
  // (The user is shown "<what><the name>, not vouched for by any configured certificate authority".)
  const StringView what = server_name_.empty() ? StringView("the EAP server's certificate (eap_server_name \"*\": any name)")
                                               : StringView("the EAP server certificate of ");
  return ipsec::check_server_chain(env_, env_.profile->settings.get(network::vpn::keys::kCaCertificate), chain, server_name_.view(), tofu_key_.view(),
                                   &parsed, why, what);
}

}  // namespace network::vpn::ppp
