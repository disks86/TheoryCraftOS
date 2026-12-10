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

// What PPTP, SSTP and L2TP give the PPP engine for EAP-TLS and PEAP (PppEngine::set_eap_tls): this computer's certificate and key (the
// profile's `cert` with the `private_key` and `key_password` secrets), and the check of the EAP server's certificate: against the profile's
// `ca` if set (nothing else then), else the system's roots, else the user is asked to trust its fingerprint; it must name
// eap_server_name (default: the server's host name; "*": any name). TLS sessions are resumed from the manager's cache
// (TunnelEnvironment::tls_sessions), kept under the profile, the server, the user and a hash of the trust settings (RFC 9190 2.1.2,
// [MS-PEAP] fast reconnect).
#pragma once
#include "Network/Tls/TlsClientKey.hpp"
#include "Network/Vpn/Eap/EapTlsPeer.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Network/Vpn/Ppp/PppSettings.hpp"
#include "Utility/String.hpp"

namespace network::vpn::ppp {

class EapTlsSetup final : public eap::IServerCheck {
 public:
  EapTlsSetup(const TunnelEnvironment& env, const PppConfig& config);
  // Whether the profile allows EAP-TLS or PEAP at all (otherwise nothing here is needed).
  static bool wanted(const PppConfig& config) { return (config.auth & (kAuthEapTls | kAuthPeap)) != 0; }
  // Reads the profile: the certificate (when one is set, or EAP-TLS is the only sign-in allowed), the names. False, with the error and
  // the reason, for a certificate or key that cannot be used, or a key that was not given.
  [[nodiscard]] bool load(TunnelError* error, const char** why);
  // What PppEngine::set_eap_tls takes (valid while this object lives).
  eap::TlsPeerConfig peer_config();

  TunnelError check_eap_server(ConstByteView leaf, const char** why) override;

 private:
  TunnelEnvironment env_;
  PppConfig config_;
  tls::ClientIdentity identity_;
  bool have_identity_ = false;
  String server_name_, tofu_key_, session_name_;
};

}  // namespace network::vpn::ppp
