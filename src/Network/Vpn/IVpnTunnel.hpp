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

// What every VPN protocol implements: a tunnel that carries inner IP packets to a server over the physical network.
//
//   TunnelEnvironment env{...};                       // the physical stack, the server, the profile, where packets go
//   UniquePointer<IVpnTunnel> t = make_tunnel(env);   // by env.profile->protocol
//   t->start();
//   for (;;) {
//     t->poll();                                      // handshakes, timers, packets from the server (to env.sink->deliver)
//     while (an inner packet is waiting) t->send_packet(packet);   // only while state() == Up
//     if (tunnel_finished(t->state())) break;
//   }
//
// A tunnel is single-threaded: start(), poll(), send_packet() and stop() are all called from one thread (VpnManager's), never at the
// same time. poll() must not block for long: it sends and receives on the transport sockets without waiting, and asks ISecretSource only
// for what it cannot go on without (that call may block while the user answers). Timers use env.transport->now_ms().
//
// The tunnel reaches the server only through env.transport, the physical network stack VpnManager chose for the server's address; its
// own packets therefore never enter the VPN. It delivers each inner packet it receives, whole, to env.sink->deliver(), and is given the
// packets to send with send_packet(): whole IPv4 or IPv6 packets of at most addresses().mtu bytes.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Crypto/Random.hpp"
#include "Crypto/X509.hpp"
#include "Network/INetworkStack.hpp"
#include "Network/Vpn/VpnSettings.hpp"
#include "Utility/UniquePointer.hpp"

namespace network {
class TlsSessionCache;
}

namespace network::vpn {

// Where a tunnel's packets and news go.
class ITunnelSink {
 public:
  // An inner IP packet (IPv4 or IPv6, whole) that came out of the tunnel. Called from within poll().
  virtual void deliver(ConstByteView ip_packet) = 0;
  // A line for the connection's log: what was agreed with the server, why something failed. No secrets.
  virtual void log(StringView line) = 0;

 protected:
  ITunnelSink() = default;
  ~ITunnelSink() = default;
};

// Secrets and questions for the user, answered by the vault or the windows. Every call may block until the user answers.
class ISecretSource {
 public:
  // The secret called `name` (see secrets:: in VpnSettings.hpp): from the vault, else asked from the user. False if there is none and
  // the user gave none (cancelled).
  virtual bool secret(StringView name, String* out) = 0;
  // Asks the user something the server wants (a one-time code, a group, a second password): `title` names the connection's question,
  // `prompt` is the server's text, `hidden` for something not to show as it is typed. False if the user cancelled.
  virtual bool ask(StringView title, StringView prompt, bool hidden, String* answer) = 0;
  // A server whose identity no configured authority vouches for (a self-signed certificate with no CA in the profile, a server key seen
  // for the first time): `key` names it ("openvpn:vpn.example.com:1194"), `fingerprint` is the SHA-256 of what it showed, `description`
  // says what it is ("certificate for CN=vpn.example.com, issued by ..."). True if the user trusts it; the answer is remembered for the key,
  // and a changed fingerprint later is asked about again (as a warning).
  virtual bool confirm_identity(StringView key, const uint8_t (&fingerprint)[32], StringView description) = 0;
  // A sign-in the server leaves to a web page (SAML single sign-on): open `login_url` in a browser with cookies of its own, let the user
  // sign in there, and when the browser reaches an address that starts with `final_url`, give back the value of the cookie `token_cookie`
  // it holds for that address (Done), or of `error_cookie` if that one is set instead (Refused). `title` says what for. The default: no
  // browser (NoBrowser), and the tunnel asks for the token with ask().
  virtual WebSignInResult web_sign_in(StringView title, StringView login_url, StringView final_url, StringView token_cookie, StringView error_cookie,
                                      String* value) {
    (void)title, (void)login_url, (void)final_url, (void)token_cookie, (void)error_cookie, (void)value;
    return WebSignInResult::NoBrowser;
  }
  // The same for a server that puts the result in the final page itself rather than in a cookie (GlobalProtect's SAML: the page the
  // identity provider posts back to on the VPN server holds <prelogin-cookie> and <saml-username> in an HTML comment): when the browser
  // has loaded a page whose address starts with `final_url` and whose source contains `marker`, give back that page's source as it came
  // (Done; at most kMaxSignInPage bytes, VpnTypes.hpp). The default: no browser (NoBrowser).
  virtual WebSignInResult web_sign_in_page(StringView title, StringView login_url, StringView final_url, StringView marker, String* page) {
    (void)title, (void)login_url, (void)final_url, (void)marker, (void)page;
    return WebSignInResult::NoBrowser;
  }
  // The same, for a server that may give the result in the final response's headers instead of (or as well as) in the page (GlobalProtect
  // gateways send saml-auth-status, saml-username, prelogin-cookie or portal-userauthcookie as HTTP headers): the page counts once its
  // address starts with `final_url` and either its source contains `marker` or its response carries a header called `header_marker`.
  // Gives back the page's source in *page and that response's header lines in *headers ("Name: value\r\n" each, as the server sent them;
  // at most kMaxSignInPage bytes each). The default asks web_sign_in_page() and gives no headers, so a browser without them still works
  // for servers that put the result in the page.
  virtual WebSignInResult web_sign_in_response(StringView title, StringView login_url, StringView final_url, StringView marker, StringView header_marker,
                                               String* page, String* headers) {
    (void)header_marker;
    headers->clear();
    return web_sign_in_page(title, login_url, final_url, marker, page);
  }

  // The user changed the secret called `name` on the server (an expired password replaced during the sign-in) to `value`: if the profile
  // has it saved, the vault's copy is replaced. True if the vault now holds `value`; false if the profile had not saved it, or the vault
  // could not be opened or written (the connection goes on: only the saved copy is out of date). The default saves nothing.
  virtual bool update_secret(StringView name, StringView value) {
    (void)name;
    (void)value;
    return false;
  }

 protected:
  ISecretSource() = default;
  ~ISecretSource() = default;
};

// Where the server is, for a tunnel the server sends elsewhere (IKEv2 redirects, RFC 5685), and names looked up over the physical networks
// (GlobalProtect's internal host detection). Answered by VpnManager on its own thread.
class IServerLocator {
 public:
  // Resolves a host name over the physical networks (never through the tunnel). False if it was not found. May block for a DNS lookup.
  virtual bool resolve(StringView name, IpAddress* out) = 0;
  // A reverse lookup over the physical networks (never through the tunnel): the host name the PTR record of `address` names (dotted, no
  // trailing dot) in *name. False if there is none, or no server answered. May block for a DNS lookup. The default has no way to look.
  virtual bool resolve_address(const IpAddress& address, String* name) {
    (void)address;
    (void)name;
    return false;
  }
  // From now on the tunnel talks to `server` instead of the server it was given: it is kept out of the tunnel's routes as the first one
  // was. Returns the physical stack that reaches it (it outlives the tunnel), or null if none does.
  virtual INetworkStack* move_server(const IpAddress& server) = 0;

 protected:
  IServerLocator() = default;
  ~IServerLocator() = default;
};

struct VpnProfile;
class IEndpointInfo;

// Everything a tunnel is given. Pointers, all set (they outlive the tunnel), except where said.
struct TunnelEnvironment {
  allocators::IAllocator* allocator = nullptr;
  INetworkStack* transport = nullptr;       // the physical network stack the server is reached through
  IpAddress server_address;                 // the server, resolved
  StringView server_name;                   // the server as configured (TLS: SNI and the certificate's name, unless remote_id says otherwise)
  uint16_t port = 0;                        // the server's port (the profile's, or the protocol's usual one)
  const VpnProfile* profile = nullptr;      // the connection's settings (protocol, settings)
  ITunnelSink* sink = nullptr;
  ISecretSource* secrets = nullptr;
  crypto::IRandom* random = nullptr;        // for keys and nonces
  IServerLocator* locator = nullptr;        // (null: a tunnel that is redirected stays on env.transport and cannot look up names)
  const crypto::TrustStore* trust = nullptr;   // the system's root certificates (null: none)
  // Seconds since 1970 (certificate dates, WireGuard's TAI64N timestamps). Null: no wall clock (date checks are skipped, and
  // WireGuard counts from the transport's clock plus `boot_seconds`).
  uint64_t (*wall_clock)(void* context) = nullptr;
  void* wall_clock_context = nullptr;
  // TLS sessions kept across the connections of this manager (IKEv2's EAP-TLS resumes them; the tunnel names them by profile, server and
  // settings). Null: a tunnel keeps its own, for the reconnections it makes itself.
  TlsSessionCache* tls_sessions = nullptr;
  // What an endpoint check (AnyConnect's Cisco Secure Desktop host scan) is told about this computer (EndpointInfo.hpp). Null: nothing
  // is known, and a server that asks for one is refused (Unsupported).
  IEndpointInfo* endpoint = nullptr;
  uint64_t wall_seconds() const { return wall_clock ? wall_clock(wall_clock_context) : 0; }
};

class IVpnTunnel {
 public:
  // Starts connecting. False (state() Failed, error() says why) if it cannot even begin: the profile lacks something, no memory.
  [[nodiscard]] virtual bool start() = 0;
  // Does whatever is due: reads what the server sent, advances the handshake, sends keepalives, renews keys, notices a dead server.
  virtual void poll() = 0;
  // Sends an inner packet through the tunnel. False if it was dropped (not Up, larger than the MTU, the transport has no room).
  virtual bool send_packet(ConstByteView ip_packet) = 0;
  // Ends the connection in good order (tells the server, where the protocol can); state() becomes Closing, then Closed. A tunnel that is
  // not Up closes at once.
  virtual void stop() = 0;

  virtual TunnelState state() const = 0;
  virtual TunnelError error() const = 0;
  // Why it failed, in words, for the log and the windows ("" if it did not).
  virtual StringView error_text() const = 0;
  // What the server gave this end; meaningful once state() is Up (and may change while up, after a rekey or a server push).
  virtual const TunnelAddresses& addresses() const = 0;
  virtual TunnelStatistics statistics() const = 0;
  // How long poll() may wait before it is called again, at most (it is also called whenever a packet arrives on the transport, or one
  // is waiting to be sent). The manager never waits less than 1 ms or more than 250 ms.
  virtual uint32_t poll_interval_ms() const { return 20; }
  // A short description of what was negotiated, for the connection's details ("ChaCha20-Poly1305", "AES-256-GCM, TLS 1.3"); "" before.
  virtual StringView description() const { return StringView(); }
  // The server is now reached through another physical network (VpnManager noticed that `transport` routes to it instead of the stack
  // the tunnel was given; it outlives the tunnel). True if the tunnel carries on over it by itself (IKEv2 with MOBIKE); false if it cannot,
  // and the manager then connects again from the start.
  virtual bool network_changed(INetworkStack& transport) {
    (void)transport;
    return false;
  }
  // True if the tunnel does its own connection retrying before it is first up (OpenVPN: round after round through its servers with
  // connect-retry's pauses, connect-retry-max times or for ever). The manager then takes an Unreachable or Timeout failure before the
  // tunnel was up as final, and does not add its own tries on top; a tunnel that was up and dropped is still connected again by it.
  virtual bool retries_by_itself() const { return false; }

 protected:
  // (Not virtual, as in every interface of this OS: a UniquePointer made with make_as destroys the object as what it really is. A virtual
  // destructor would make the compiler ask for a sized operator delete, which the kernel does not have.)
  IVpnTunnel() = default;
  ~IVpnTunnel() = default;
};

// The tunnel for env.profile->protocol. Null if memory ran out (a protocol always has a tunnel; one that cannot work with the profile
// fails in start() with TunnelError::Configuration).
UniquePointer<IVpnTunnel> make_tunnel(const TunnelEnvironment& env);

// Each protocol's own (in its folder under src/Network/Vpn).
UniquePointer<IVpnTunnel> make_wireguard_tunnel(const TunnelEnvironment& env);
UniquePointer<IVpnTunnel> make_openvpn_tunnel(const TunnelEnvironment& env);
UniquePointer<IVpnTunnel> make_ikev2_tunnel(const TunnelEnvironment& env);
UniquePointer<IVpnTunnel> make_l2tp_ipsec_tunnel(const TunnelEnvironment& env);
UniquePointer<IVpnTunnel> make_sstp_tunnel(const TunnelEnvironment& env);
UniquePointer<IVpnTunnel> make_pptp_tunnel(const TunnelEnvironment& env);
UniquePointer<IVpnTunnel> make_openconnect_tunnel(const TunnelEnvironment& env);
UniquePointer<IVpnTunnel> make_fortinet_tunnel(const TunnelEnvironment& env);
UniquePointer<IVpnTunnel> make_globalprotect_tunnel(const TunnelEnvironment& env);

}  // namespace network::vpn
