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

// L2TP/IPsec: the L2TP tunnel (L2tpTunnel.cpp) over the IPsec channel (Ipsec/L2tpIpsecChannel.hpp: IKEv1 and ESP in transport mode
// carrying UDP port 1701). Renamed to .cpp when the IPsec channel is merged; until then Pending/L2tpIpsec.cpp keeps the kernel linking.
#include "Network/Vpn/Ipsec/L2tpIpsecChannel.hpp"
#include "Network/Vpn/L2tp/L2tp.hpp"

namespace network::vpn {

UniquePointer<IVpnTunnel> make_l2tp_ipsec_tunnel(const TunnelEnvironment& env) {
  return make_l2tp_tunnel_over(env, make_l2tp_ipsec_channel(env));
}

}  // namespace network::vpn
