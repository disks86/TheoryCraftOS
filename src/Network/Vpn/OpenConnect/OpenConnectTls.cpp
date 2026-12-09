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

// The connection point to the TLS layer (see OpenConnectTlsHooks): the RFC 5705 / RFC 8446 7.5 exporter of TlsSocket, which ocserv's DTLS
// PSK-NEGOTIATE derives its key with.
#include "Network/Vpn/OpenConnect/OpenConnect.hpp"

namespace network::vpn {

namespace {

bool export_from_socket(void*, TlsSocket& socket, StringView label, ByteView out) {
  return socket.export_keying_material(label, ConstByteView(), false, out);   // (no context, as openconnect asks)
}

}  // namespace

OpenConnectTlsHooks default_openconnect_tls_hooks() {
  OpenConnectTlsHooks hooks;
  hooks.export_keying_material = &export_from_socket;
  return hooks;
}

}  // namespace network::vpn
