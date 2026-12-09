// Build scaffolding on the vpn branch only: keeps the kernel linking until the L2tpIpsec tunnel lands. The protocol's own change deletes this
// file; it never reaches main.
#include "Network/Vpn/IVpnTunnel.hpp"

namespace network::vpn {
UniquePointer<IVpnTunnel> make_l2tp_ipsec_tunnel(const TunnelEnvironment&) { return UniquePointer<IVpnTunnel>(); }
}  // namespace network::vpn
