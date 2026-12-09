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

// The connection points to the TLS layer (see OpenConnectTlsHooks). src/Network/Tls has neither an RFC 5705 exporter nor client
// certificates on this branch, so both are null here: PSK-NEGOTIATE DTLS is then not offered (the legacy DTLS and CSTP work without it),
// and a profile with a client certificate fails with TunnelError::Unsupported, saying why. When TlsSocket gains them, this function is
// where they are connected.
#include "Network/Vpn/OpenConnect/OpenConnect.hpp"

namespace network::vpn {

OpenConnectTlsHooks default_openconnect_tls_hooks() { return OpenConnectTlsHooks{}; }

}  // namespace network::vpn
