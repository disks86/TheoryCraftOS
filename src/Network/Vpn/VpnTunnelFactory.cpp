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

#include "Network/Vpn/IVpnTunnel.hpp"

namespace network::vpn {

UniquePointer<IVpnTunnel> make_tunnel(const TunnelEnvironment& env) {
  if (!env.profile) return UniquePointer<IVpnTunnel>();
  switch (env.profile->protocol) {
    case VpnProtocol::WireGuard: return make_wireguard_tunnel(env);
    case VpnProtocol::OpenVpn: return make_openvpn_tunnel(env);
    case VpnProtocol::Ikev2: return make_ikev2_tunnel(env);
    case VpnProtocol::L2tpIpsec: return make_l2tp_ipsec_tunnel(env);
    case VpnProtocol::Sstp: return make_sstp_tunnel(env);
    case VpnProtocol::Pptp: return make_pptp_tunnel(env);
    case VpnProtocol::OpenConnect: return make_openconnect_tunnel(env);
    case VpnProtocol::Fortinet: return make_fortinet_tunnel(env);
    case VpnProtocol::GlobalProtect: return make_globalprotect_tunnel(env);
  }
  return UniquePointer<IVpnTunnel>();
}

}  // namespace network::vpn
