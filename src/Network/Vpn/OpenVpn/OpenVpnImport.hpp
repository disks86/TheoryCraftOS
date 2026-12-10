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

// Reading an OpenVPN client configuration (.ovpn / .conf) into a VPN profile, as OpenVPN 2.6 reads it.
//
// What a client configuration says becomes the profile's settings (OpenVpnSettings.hpp and the common keys), and the secrets in it (the
// private key, the PKCS #12 bundle and its password (askpass), the tls-auth / tls-crypt key or the static key of secret, the
// auth-user-pass and proxy passwords) go to `secret` with their secrets:: names, for the caller to put in the vault.
//
// The files the directives name (ca, cert, key, extra-certs, tls-auth, tls-crypt, tls-crypt-v2, secret, pkcs12, auth-user-pass, askpass,
// http-proxy and socks-proxy auth files, http-proxy-user-pass, crl-verify) are read through `files`: relative to the folder of
// `file_path` (the configuration's absolute path), or as the absolute path says. Their contents are kept as inline blocks (<ca>...</ca>)
// would be. A file that is not there, or a configuration with no `files` or no folder that names one, cannot be imported: *why names it.
// crl-verify DIR dir lists the folder (IVpnImportFiles::list) and keeps the names that are serial numbers in decimal (openvpn_crl_revoked).
//
// <connection> blocks are the servers to try in order, each with the options it gives (OpenVPN's connection options, starting from the
// ones the configuration set before the block: proto, port, proxies, tls-auth / tls-crypt, server-poll-timeout, connect-retry,
// explicit-exit-notify, tun-mtu, link-mtu, tun-mtu-extra, fragment, mssfix, and the proxy's sign-in: its method and its auth file's user
// name and password); the first becomes the profile's server, the others openvpn_remotes lines with their own options spelled out (a
// proxy password of its own goes to `secret` as "proxy_password_<n>"). Remote lines outside the blocks are then ignored, as OpenVPN does.
//
// Taken as well: dev tap / dev-type tap and lladdr (layer 2), static key mode (secret [file|inline] [direction], <secret>, ifconfig,
// ifconfig-ipv6, topology, route-gateway, replay-window, no-replay, cipher none), fragment, mssfix, and the compression options in their
// order (compress, comp-lzo, comp-noadapt, allow-compression).
//
// Options this client has no use for are left out with a line in *notes saying so (and why) instead of failing, unless the configuration
// cannot work without them. Refused with a reason, as OpenVPN 2.6 refuses them: server configurations, keys in the Windows certificate
// store or PKCS #11 tokens, an HTTP proxy method other than none, basic, ntlm and ntlm2, a tls-cipher or tls-groups list OpenSSL would
// refuse, tun-mtu with link-mtu.
#pragma once
#include "Network/Vpn/VpnControl.hpp"
#include "Network/Vpn/VpnSettings.hpp"

namespace network::vpn::openvpn {

// Where secrets found in the configuration go: called once per secret, `name` one of secrets::kPrivateKey, kPkcs12, kKeyPassword,
// kTlsAuthKey (and "tls_auth_<n>" for a <connection> block's own key, which its openvpn_remotes line names), kPassword, kProxyPassword.
using ImportSecretSink = void (*)(void* context, StringView name, StringView value);

// Fills *profile (protocol, server, port, settings; its name and id are left alone) from the configuration `text`, read from `file_path`
// (an absolute path, or just a name when the folder is not known) with the files it names read through `files` (may be null). What was
// left out goes to *notes (if not null), a line each. False, with the reason in *why (if not null), when the configuration cannot be used;
// the profile may then be partly filled.
[[nodiscard]] bool import_openvpn_config(StringView text, StringView file_path, const IVpnImportFiles* files, VpnProfile* profile, ImportSecretSink secret,
                                         void* context, String* why, String* notes);

}  // namespace network::vpn::openvpn
