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

// Reading an OpenVPN client configuration (.ovpn / .conf) into a VPN profile.
//
// What a client configuration says becomes the profile's settings (OpenVpnSettings.hpp and the common keys), and the secrets in it (the
// private key, the tls-auth / tls-crypt key or the static key of secret, an inline auth-user-pass password, an inline proxy password) go to `secret` with their
// secrets:: names, for the caller to put in the vault. Files are never read: everything must be inline (<ca>...</ca>, <cert>, <key>,
// <tls-auth>, <tls-crypt>, <tls-crypt-v2>, <secret>, <extra-certs>, <auth-user-pass>, <http-proxy-user-pass>); a directive that names a file is
// refused with the reason, except auth-user-pass, whose file is simply not read (the user is asked instead).
//
// Taken as well: dev tap / dev-type tap and lladdr (layer 2), static key mode (secret [inline] [direction], <secret>, ifconfig,
// ifconfig-ipv6, topology, route-gateway, replay-window, no-replay, cipher none), fragment, mssfix, and the compression options in their
// order (compress, comp-lzo, comp-noadapt, allow-compression).
//
// Refused with a reason: server configurations, <pkcs12>, and files.
#pragma once
#include "Network/Vpn/VpnSettings.hpp"

namespace network::vpn::openvpn {

// Where secrets found in the configuration go: called once per secret, `name` one of secrets::kPrivateKey, kTlsAuthKey, kPassword,
// kProxyPassword.
using ImportSecretSink = void (*)(void* context, StringView name, StringView value);

// Fills *profile (protocol, server, port, settings; its name and id are left alone) from the configuration `text`. False, with the reason
// in *why (if not null), when the configuration cannot be used; the profile may then be partly filled.
[[nodiscard]] bool import_openvpn_config(StringView text, VpnProfile* profile, ImportSecretSink secret, void* context, String* why);

}  // namespace network::vpn::openvpn
