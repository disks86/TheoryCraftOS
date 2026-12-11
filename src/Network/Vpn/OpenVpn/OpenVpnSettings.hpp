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

// The settings an OpenVPN profile has beyond the common ones (VpnSettings.hpp), and the secrets it uses.
//
// Common keys an OpenVPN profile uses: user (auth-user-pass), ca (PEM), cert (PEM, the client certificate; its key is the private_key secret),
// mtu (tun-mtu), full_tunnel (redirect-gateway in the profile), routes, dns, ignore_server_routes (route-nopull), ignore_server_dns.
// Secrets: password, private_key (PEM), key_password (an encrypted private_key's or the PKCS #12 bundle's password: askpass), pkcs12 (a
// PKCS #12 bundle, base64: the client certificate, its key and CA certificates, used when there is no cert / private_key), tls_auth (the
// tls-auth / tls-crypt static key file, the tls-crypt-v2 client key, or in static key mode the --secret key), proxy_password, and the
// tls-auth keys of other servers named in openvpn_remotes.
//
// Values are the profile's text; a key that is absent takes the default given.
#pragma once

namespace network::vpn::openvpn::keys {

// "udp" (default) or "tcp" ("udp4", "udp6", "tcp4", "tcp6", "tcp-client" are taken too: the family is the resolved server's).
constexpr const char* kProto = "openvpn_proto";
// Further servers to try, in order, after the profile's server (and after a server's RESTART with [N]): one per line,
// "host [port [udp|tcp]] [options]" (the profile's port and proto when left out). The options are what an OpenVPN <connection> block can
// give a server of its own; left out, the profile's own setting applies:
//   http-proxy HOST PORT | socks-proxy HOST PORT | direct     the proxy (or none) for this server
//   proxy-auth METHOD    proxy-user USER    proxy-password SECRET
//                            the sign-in of this server's proxy, its own when any of these is given (else the profile's): the method
//                            (openvpn_http_proxy_auth's values, "auto" for ""), the user name (quoted when it has spaces or '\'), and
//                            the secret with its password (default "proxy_password_<n>", n the server's place: 2 for the first line);
//                            what is missing is asked for when the proxy wants it
//   server-poll-timeout N    explicit-exit-notify N    tun-mtu N    connect-retry N MAX
//   link-mtu N (0: none: tun-mtu applies)    tun-mtu-extra N|- (-: the default)
//   fragment MAX [mtu] | fragment 0 (off)    mssfix MAX [mtu|fixed] | mssfix - (OpenVPN's default)
//   tls-wrap none|tls-auth|tls-crypt|tls-crypt-v2 0|1|- SECRET   the control channel's protection, the tls-auth key-direction ("-":
//                            bidirectional) and the secret that holds its key
constexpr const char* kRemotes = "openvpn_remotes";
// The options of the profile's own server, as an openvpn_remotes line gives them after "host port proto" (the server of the first
// <connection> block). "" (default): the profile's settings.
constexpr const char* kServerOptions = "openvpn_server_options";
// The data channel ciphers offered (OpenVPN's data-ciphers, NCP), colon-separated, best first. Default
// "AES-256-GCM:AES-128-GCM:CHACHA20-POLY1305". Known: AES-128-GCM, AES-192-GCM, AES-256-GCM, CHACHA20-POLY1305, AES-128-CBC, AES-192-CBC,
// AES-256-CBC, BF-CBC.
constexpr const char* kDataCiphers = "openvpn_data_ciphers";
// The cipher used with a server that does not negotiate one (OpenVPN 2.3 and older, or "ncp-disable"): data-ciphers-fallback / cipher.
// Default "BF-CBC" (OpenVPN's own default before 2.5).
constexpr const char* kCipher = "openvpn_cipher";
// The HMAC digest of the CBC data channel and of tls-auth: "SHA1" (default), "SHA256", "SHA384", "SHA512", "SHA224", "MD5" or "none".
constexpr const char* kAuth = "openvpn_auth";
// How the control channel is protected with the tls_auth secret: "" or "none" (default), "tls-auth", "tls-crypt", "tls-crypt-v2".
constexpr const char* kTlsWrap = "openvpn_tls_wrap";
// tls-auth's key-direction: "0", "1" (usual for clients) or "" (bidirectional, the default).
constexpr const char* kKeyDirection = "openvpn_key_direction";
// remote-cert-tls: "server" (the server's certificate must have the TLS Web Server Authentication extended key usage and a key usage of
// digitalSignature and/or keyEncipherment) or "" (default: not checked).
constexpr const char* kRemoteCertTls = "openvpn_remote_cert_tls";
// verify-x509-name: the name to require of the server's certificate ("" : any), and how: "subject" (default: the whole subject, as
// "C=US, O=Example, CN=server"), "name" (the common name) or "name-prefix" (the common name starts with it).
constexpr const char* kVerifyX509Name = "openvpn_verify_x509_name";
constexpr const char* kVerifyX509Type = "openvpn_verify_x509_type";
// ns-cert-type server: the server's certificate must be one for an SSL server (Netscape's certificate type extension with the SSL server
// bit, or the TLS Web Server Authentication extended key usage), as OpenVPN 2.5+ checks it. "" (default): not checked.
constexpr const char* kNsCertType = "openvpn_ns_cert_type";
// remote-cert-ku: the key usage the server's certificate must have: "*" (any, but present), or hex values separated by spaces, as
// OpenVPN writes them (digitalSignature 80, nonRepudiation 40, keyEncipherment 20, dataEncipherment 10, keyAgreement 08, ...), of which
// the certificate must have all the bits of at least one. "" (default): not checked.
constexpr const char* kRemoteCertKu = "openvpn_remote_cert_ku";
// remote-cert-eku: an extended key usage the server's certificate must have, as a dotted OID or an OpenSSL name ("serverAuth",
// "TLS Web Server Authentication", ...). "" (default): not checked.
constexpr const char* kRemoteCertEku = "openvpn_remote_cert_eku";
// peer-fingerprint: the SHA-256 fingerprints ("AB:CD:..." , one per line) one of which the server's certificate must have. With no CA,
// the certificate is then trusted by its fingerprint alone (no chain, no dates), as OpenVPN does.
constexpr const char* kPeerFingerprint = "openvpn_peer_fingerprint";
// verify-hash: the fingerprint (one per line) one of which the certificate that issued the server's (depth 1) must have, and its hash:
// "SHA1" (default) or "SHA256".
constexpr const char* kVerifyHash = "openvpn_verify_hash";
constexpr const char* kVerifyHashAlgorithm = "openvpn_verify_hash_algorithm";
// crl-verify: the CRLs (PEM "X509 CRL" blocks) the server's certificate is checked against; its issuer's CRL must be there and current.
constexpr const char* kCrl = "openvpn_crl";
// crl-verify DIR dir: "1", and the names of the files the folder held when it was imported, the serial numbers in decimal, a line each.
// A certificate of the server's chain (its own, those above it, the CA) whose serial number (decimal, "-" before a negative one, as
// OpenSSL's BN_bn2dec writes it) is listed is refused, as OpenVPN's verify_check_crl_dir refuses one whose file it can open.
constexpr const char* kCrlDir = "openvpn_crl_dir";
constexpr const char* kCrlRevoked = "openvpn_crl_revoked";
// tls-cipher: the TLS 1.2 cipher suites, as an OpenSSL cipher string read as OpenVPN with OpenSSL 3 reads it (OpenVpnTlsOptions.hpp):
// names (OpenSSL's, IANA's), keywords (HIGH, ECDHE, AESGCM, CHACHA20, aRSA, SHA1, ...), '!', '-' and '+' rules, @STRENGTH and @SECLEVEL=n
// (which also sets the smallest RSA key: 0 any, 1 1024 bits, 2 2048, 3 3072, 4 7680, 5 15360, and allows SHA-1 signatures at 0). ""
// (default): OpenVPN's own "DEFAULT:!EXP:!LOW:!MEDIUM:!kDH:!kECDH:!DSS:!PSK:!SRP:!kRSA". When nothing this TLS has is left, TLS 1.2 is not
// offered.
// tls-ciphersuites: the TLS 1.3 suites, colon-separated (dashes taken as underscores; unknown names left out). "" (default): OpenSSL's
// TLS_AES_256_GCM_SHA384:TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256. When none is left, TLS 1.3 is not offered.
constexpr const char* kTlsCipher = "openvpn_tls_cipher";
constexpr const char* kTlsCiphersuites = "openvpn_tls_ciphersuites";
// tls-groups: the key exchange groups offered, colon-separated, best first, in OpenSSL's names (any case): X25519, X448, P-256 /
// prime256v1 / secp256r1, P-384 / secp384r1, P-521 / secp521r1, ffdhe2048 to ffdhe8192, brainpoolP256r1 / P384r1 / P512r1 (TLS 1.2) and
// brainpoolP256r1tls13 / P384r1tls13 / P512r1tls13 (TLS 1.3); groups OpenSSL has and this TLS does not (secp224r1, binary curves, ML-KEM)
// are left out; an unknown name (unless it starts with '?') or one named twice is refused, as OpenSSL refuses it. TLS 1.3 sends its key
// share for the first it can. "" (default): OpenSSL 3's list, X25519, P-256, X448, P-521, P-384, ffdhe2048 to ffdhe8192.
constexpr const char* kTlsGroups = "openvpn_tls_groups";
// tls-version-min / tls-version-max: "1.2" or "1.3" ("" : 1.2 to 1.3; 1.0 and 1.1 are not spoken).
constexpr const char* kTlsVersionMin = "openvpn_tls_version_min";
constexpr const char* kTlsVersionMax = "openvpn_tls_version_max";
// reneg-sec (default 3600; 0: never by time), reneg-bytes (default 0: never), reneg-pkts (default 0: never).
constexpr const char* kRenegSeconds = "openvpn_reneg_sec";
constexpr const char* kRenegBytes = "openvpn_reneg_bytes";
constexpr const char* kRenegPackets = "openvpn_reneg_pkts";
// hand-window: seconds the TLS handshake and the push may take (default 60).
constexpr const char* kHandWindow = "openvpn_hand_window";
// transition-window: seconds an old key stays usable after a renegotiation (default 60).
constexpr const char* kTransitionWindow = "openvpn_tran_window";
// ping / ping-restart of the profile (seconds; 0 or absent: what the server pushes, or none).
constexpr const char* kPing = "openvpn_ping";
constexpr const char* kPingRestart = "openvpn_ping_restart";
// explicit-exit-notify: how many times to tell a UDP server we leave (default 1; 0: not at all).
constexpr const char* kExplicitExitNotify = "openvpn_explicit_exit_notify";
// Compression (OpenVPN 2.6's --compress / --comp-lzo, as the last of them in the profile left it): "" (none, default), "stub" (compress
// stub: the swap framing, nothing compressed), "stub-v2", "lz4" (compress lz4), "lz4-v2", "lzo" (compress lzo, comp-lzo yes), "lzo-adaptive"
// (comp-lzo, comp-lzo adaptive: LZO that stops trying for 60 seconds when packets do not shrink by 5%), "lzo-no" (comp-lzo no: the LZO
// framing byte, nothing compressed), "migrate". A server's push changes it the way the same option in the profile would.
// Packets that come in compressed (LZ4, LZO) are always decompressed; what goes out is compressed only with allow-compression yes, and
// then only packets of 100 bytes or more that get smaller.
constexpr const char* kCompress = "openvpn_compress";
// allow-compression: "" (not given: OpenVPN 2.6's default, which is "asym" when the profile compresses and "no" otherwise), "no" (only
// the stub framings; a server that pushes real compression is refused), "asym" (decompress, never compress), "yes" (compress too).
constexpr const char* kAllowCompression = "openvpn_allow_compression";
// "1": a username and password are sent (auth-user-pass; `user` and the password secret). Default: "1" when `user` is set.
constexpr const char* kAuthUserPass = "openvpn_auth_user_pass";
// static-challenge: the text to ask the user (the answer goes with the password as "SCRV1:..."), and whether the answer is shown as typed
// ("1") or hidden ("0", default).
constexpr const char* kStaticChallenge = "openvpn_static_challenge";
constexpr const char* kStaticChallengeEcho = "openvpn_static_challenge_echo";
// pull-filter: one rule per line, "accept|ignore|reject <text>", the first whose text starts a pushed option decides.
constexpr const char* kPullFilter = "openvpn_pull_filter";
// http-proxy: "host port" (CONNECT; TCP only), with openvpn_http_proxy_user for Basic or Digest authentication (its password is the
// proxy_password secret; asked for when the proxy wants one).
constexpr const char* kHttpProxy = "openvpn_http_proxy";
constexpr const char* kHttpProxyUser = "openvpn_http_proxy_user";
// How to sign in to the proxy: "" or "auto" (default: nothing until the proxy asks, then what it asks for: Digest, NTLM or Basic: OpenVPN's
// "auto"), "auto-nct" (the same, but never Basic), "none" (never: a proxy that asks for a sign-in fails the attempt, which goes on to the
// next server, as OpenVPN 2.6's http-proxy with no auth file does), "basic", "ntlm" (NTLMv1) or "ntlm2" (NTLMv2). A user name
// "DOMAIN\\user" names the NTLM domain. For a SOCKS proxy, "none" offers only no authentication (socks-proxy with no auth file), anything
// else the user name and password method too.
constexpr const char* kHttpProxyAuth = "openvpn_http_proxy_auth";
// socks-proxy: "host port" (SOCKS 5: CONNECT for TCP, UDP ASSOCIATE for UDP; no authentication, or the http_proxy_user / proxy_password
// pair when set, RFC 1929).
constexpr const char* kSocksProxy = "openvpn_socks_proxy";
// remote-random: "1": the servers (the profile's and openvpn_remotes) are tried in a random order, shuffled once when the tunnel starts.
constexpr const char* kRemoteRandom = "openvpn_remote_random";
// remote-random-hostname: "1": a random label of 12 hexadecimal digits goes in front of each server's name (not of an address).
constexpr const char* kRemoteRandomHostname = "openvpn_remote_random_hostname";
// connect-retry: "n [max]": seconds to wait before trying a server again after a failure (default 1), doubling after five rounds through
// the servers, up to max (default 300).
constexpr const char* kConnectRetry = "openvpn_connect_retry";
// connect-retry-max: how many rounds through the servers are tried before the tunnel fails ("" or 0, the default: for ever, as OpenVPN
// does). The tunnel does its own retrying (IVpnTunnel::retries_by_itself): before it was first up, its report that no server could be
// reached is final for the VPN manager, which adds no tries of its own.
constexpr const char* kConnectRetryMax = "openvpn_connect_retry_max";
// server-poll-timeout (connect-timeout): seconds to wait for a server (and for its TCP connection or proxy) before the next is tried
// (default 120; hand-window ends the wait first when shorter).
constexpr const char* kServerPollTimeout = "openvpn_server_poll_timeout";
// auth-nocache: "1": the password is forgotten once sent, and asked for (or read from the vault) again when it is needed again.
constexpr const char* kAuthNoCache = "openvpn_auth_nocache";
// push-peer-info: "1": the setenv UV_ variables (openvpn_setenv) go to the server with the peer information.
constexpr const char* kPushPeerInfo = "openvpn_push_peer_info";
// setenv: "NAME=value" lines; those starting with UV_ are sent to the server with push-peer-info, IV_GUI_VER always.
constexpr const char* kSetenv = "openvpn_setenv";

// "static" (--secret): static key mode, a pre-shared key and no TLS (deprecated in OpenVPN 2.6, still spoken). The key is the tls_auth
// secret (an OpenVPN static key file of 2048 bits); openvpn_key_direction says which half sends; openvpn_cipher (default BF-CBC; the CBC
// ciphers or "none") and openvpn_auth (default SHA1) protect the packets; the addresses are openvpn_ifconfig / openvpn_ifconfig_ipv6.
// "" (default): TLS (--client / --tls-client).
constexpr const char* kMode = "openvpn_mode";
// replay-window "n [t]" (default "64 15": n packets back, and t seconds a received packet id is remembered; static key mode), and
// no-replay ("1": static key mode with CBC or none sends no packet ids and checks none).
constexpr const char* kReplayWindow = "openvpn_replay_window";
constexpr const char* kNoReplay = "openvpn_no_replay";
// "tap": the tunnel carries Ethernet frames (dev tap): this computer gets a MAC address of its own (openvpn_lladdr, or one made from the
// profile), answers and sends ARP and IPv6 neighbor discovery, and takes its address from the push (ifconfig address netmask,
// route-gateway) or, when the server pushes none (server-bridge with a DHCP server on the bridged network, or route-gateway dhcp), from
// DHCP over the tunnel. "tun" or "" (default): IP packets.
constexpr const char* kDev = "openvpn_dev";
constexpr const char* kLladdr = "openvpn_lladdr";
// ifconfig "local remote" (dev tun, topology net30 or p2p), "local netmask" (topology subnet, or dev tap), ifconfig-ipv6 "address/bits
// [remote]", topology ("net30" default, "p2p", "subnet"), and route-gateway (an address or "dhcp"): the profile's own addresses, used
// when the server pushes none (always in static key mode).
constexpr const char* kIfconfig = "openvpn_ifconfig";
constexpr const char* kIfconfigIpv6 = "openvpn_ifconfig_ipv6";
constexpr const char* kTopology = "openvpn_topology";
constexpr const char* kRouteGateway = "openvpn_route_gateway";
// fragment "max [mtu]": OpenVPN's own fragmentation of data packets so that no UDP datagram is larger than max bytes ("mtu": counting the
// outer IP and UDP headers too); 68 at least; UDP only. "" (default): off.
constexpr const char* kFragment = "openvpn_fragment";
// link-mtu: the size of the packets on the link; the tunnel's MTU is it less OpenVPN's protocol header for the profile's cipher (2.6's
// get_frame_mtu: the opcode, the packet id and the cipher's OCC overhead, the TCP length, SOCKS's UDP header). Cannot go with mtu. ""
// (default): none.
constexpr const char* kLinkMtu = "openvpn_link_mtu";
// tun-mtu-extra: bytes the tunnel may carry beyond tun-mtu (default 32 for dev tap, 0 otherwise; only with tun-mtu, not link-mtu): a packet
// from the server larger than max(tun-mtu, 1600) and this is dropped, as OpenVPN's buffers would not take it.
constexpr const char* kTunMtuExtra = "openvpn_tun_mtu_extra";
// mssfix "[max] [mtu|fixed]": TCP segments inside the tunnel are kept small enough that their packets fit max bytes once sealed (OpenVPN
// 2.6's rules: "" is the default, 1492 with "mtu", or the fragment size when fragment is on, or tun-mtu when that is not 1500), "0" off.
constexpr const char* kMssfix = "openvpn_mssfix";

}  // namespace network::vpn::openvpn::keys
