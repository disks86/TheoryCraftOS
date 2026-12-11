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

// A Kerberos 5 client (RFC 4120) that gets service tickets with a password: the AS exchange with PA-ENC-TIMESTAMP pre-authentication
// (the key from the salt and the iteration count the KDC names in its KDC_ERR_PREAUTH_REQUIRED error's ETYPE-INFO2) and the PAC request
// Windows KDCs want, then the TGS exchange for the service, following referrals to other realms (RFC 6806: canonicalize, referral TGTs,
// KDC_ERR_WRONG_REALM). A clock that is off is corrected from the KDC's time once (KRB_AP_ERR_SKEW). The KDCs are found through DNS SRV
// records (_kerberos._tcp.REALM, then _kerberos._udp.REALM), else the realm's name as a host; requests go over TCP (with its four-byte
// length) or UDP, and a UDP answer that would not fit (KRB_ERR_RESPONSE_TOO_BIG) is asked for again over TCP. Tickets are kept in a
// TicketCache in memory, never in files.
//
// Armoring (FAST, RFC 6113): a KDC that offers PA-FX-FAST is asked inside the armor when a ticket-granting ticket of its realm is there to
// armor with (FX_FAST_ARMOR_AP_REQUEST: the IArmorSource's - a machine's TGT, or later the anonymous one of PKINIT, RFC 8062 - else one in the
// cache); the pre-authentication inside is encrypted challenge (PA-ENCRYPTED-CHALLENGE, RFC 6113 5.4.6, with the KDC's own challenge checked)
// or PA-ENC-TIMESTAMP, the cookie (PA-FX-COOKIE) goes back unchanged, errors come in PA-FX-ERROR, the reply key is strengthened as the
// KrbFastResponse says and its finished checksum over the ticket is checked. TGS requests with a TGT from a KDC that does FAST are armored by
// the TGT itself (an authenticator subkey, RFC 6113 5.4.1.1). Windows' PA-PAC-OPTIONS (claims) goes with armored requests. A KDC that will
// only take armored requests and no armor at hand: ArmorRequired. Without FAST, PA-ENC-TIMESTAMP as before.
//
// Changing a password (change_password()): a ticket for kadmin/changepw from an AS exchange with the old password (which a KDC gives for an
// expired one), then the kpasswd request (Kpasswd.hpp: version 1, and RFC 3244's 0xFF80 when the server does not know version 1) to the
// _kpasswd._tcp / _kpasswd._udp SRV records' servers (else the domain's name) on port 464, the AP-REP checked and the result decoded.
//
//   TicketCache cache(allocator);
//   KerberosClient client(allocator, transport, random, cache, clock, context);
//   Credential ticket(allocator);
//   KrbStatus s = client.get_ticket({"alice@corp.example.com", "", password, "rdp.corp.example.com"}, "TERMSRV/rdp.corp.example.com", &ticket);
#pragma once
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Kerberos/Kpasswd.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::kerberos {

// How the client reaches KDCs (the system's network, or a test's).
class IKdcTransport {
 public:
  // The SRV records of `name`, best first (priority, then weight); how many were written.
  virtual uint32_t lookup_service(StringView name, ArrayView<SrvRecord> out) = 0;
  // Sends `request` to `host` (a name or an address) on `port` and appends the answer to `reply`. UDP: one datagram each way. TCP:
  // `request` already has its four-byte length in front; the answer is read until tcp_message_size() says it is whole. False if the KDC
  // could not be reached or did not answer in time.
  virtual bool exchange(StringView host, uint16_t port, bool tcp, ConstByteView request, ByteBuffer* reply) = 0;
  // For a request that names this machine's address (kpasswd's KRB-PRIV, RFC 4120 5.7.1): `build` makes the request (framed as exchange()
  // takes it) once the address the request leaves from is known (4 bytes for IPv4, 16 for IPv6, empty if it is not known), then it is sent as
  // exchange() sends it. This default knows no address.
  using BuildRequest = bool (*)(void* context, ConstByteView local_address, ByteBuffer* request);
  virtual bool exchange_built(StringView host, uint16_t port, bool tcp, BuildRequest build, void* context, ByteBuffer* reply);

 protected:
  ~IKdcTransport() = default;
};

constexpr uint16_t kKdcPort = 88;
constexpr uint64_t kMaxKdcMessage = 1u << 20;
// RFC 4120 7.2.2: how long a TCP message that starts with `prefix` is with its length: 0 until four bytes are there, ~0 if the length is not
// valid (the reserved top bit set, or longer than kMaxKdcMessage).
uint64_t tcp_message_size(ConstByteView prefix);

// A ticket and what goes with it.
struct Credential {
  explicit Credential(allocators::IAllocator& allocator) : ticket(allocator), client_realm(allocator), client_name(allocator), server(allocator), server_realm(allocator) {}
  Credential(const Credential&) = delete;
  Credential& operator=(const Credential&) = delete;
  ByteBuffer ticket;             // the Ticket's encoding
  Key session_key;
  String client_realm;           // as the KDC canonicalized it
  int32_t client_name_type = 0;
  String client_name;            // components joined with '/'
  String server;                 // "TERMSRV/host" or "krbtgt/REALM"
  String server_realm;
  uint64_t endtime = 0;
  uint32_t flags = 0;
  bool fast = false;             // a TGT from a KDC that does FAST: TGS requests with it are armored
  [[nodiscard]] bool assign(const Credential& other);
};

// Where armor tickets come from (RFC 6113 5.4.1.1): a ticket-granting ticket of the realm that is not the user's own - the machine's, when it
// is joined to the domain, or an anonymous one from PKINIT (RFC 8062). Called on the thread that signs in.
class IArmorSource {
 public:
  // A TGT of `realm` into `out` (with its session key); false if there is none.
  virtual bool armor_ticket(StringView realm, Credential* out) = 0;

 protected:
  ~IArmorSource() = default;
};

// The tickets of one session, in memory. Not thread-safe: one session's thread uses it.
class TicketCache {
 public:
  static constexpr uint32_t kMaxEntries = 16;
  explicit TicketCache(allocators::IAllocator& allocator) : allocator_(allocator), entries_(allocator) {}
  ~TicketCache() { clear(); }
  TicketCache(const TicketCache&) = delete;
  TicketCache& operator=(const TicketCache&) = delete;

  // A ticket of `identity` for `server` ("TERMSRV/host") in `server_realm` (empty: any) still valid at `now` (with a minute to spare); null if none.
  const Credential* find(StringView identity, StringView server, StringView server_realm, uint64_t now) const;
  // The identity's ticket-granting ticket for its own realm.
  const Credential* find_tgt(StringView identity, uint64_t now) const;
  // Any identity's TGT for `realm` (its own realm's), to armor another's request with.
  const Credential* find_realm_tgt(StringView realm, uint64_t now) const;
  [[nodiscard]] bool store(StringView identity, const Credential& credential);
  // Forgets the tickets of `identity` (its password was refused, or changed).
  void forget(StringView identity);
  void clear();
  uint32_t count() const { return static_cast<uint32_t>(entries_.count()); }

  // The seconds this machine's clock is behind the KDCs' (learned from KRB_AP_ERR_SKEW).
  int64_t clock_offset() const { return clock_offset_; }
  void set_clock_offset(int64_t seconds) { clock_offset_ = seconds; }

 private:
  struct Entry {
    explicit Entry(allocators::IAllocator& allocator) : identity(allocator), credential(allocator) {}
    String identity;
    Credential credential;
  };
  allocators::IAllocator& allocator_;
  List<UniquePointer<Entry>> entries_;
  int64_t clock_offset_ = 0;
};

enum class KrbStatus : uint8_t {
  Ok,
  NoRealm,            // the user's realm could not be worked out (a plain name, a host given as an address)
  NoKdc,              // no KDC of the realm answered
  WrongPassword,      // KDC_ERR_PREAUTH_FAILED (or the reply did not decrypt with the password's key)
  UnknownClient,      // KDC_ERR_C_PRINCIPAL_UNKNOWN
  UnknownService,     // KDC_ERR_S_PRINCIPAL_UNKNOWN: the server is not known by that name
  ClockSkew,          // the clocks differ too much even after correcting once
  AccountRestricted,  // KDC_ERR_CLIENT_REVOKED, KDC_ERR_POLICY: locked, disabled, expired, logon hours (ntstatus() says which)
  PasswordExpired,    // KDC_ERR_KEY_EXPIRED
  NotSupported,       // no encryption type or pre-authentication method in common
  KdcError,           // another KRB-ERROR (error_code())
  Malformed,          // the KDC's answer is not a valid message
  OutOfMemory,
  ArmorRequired,      // the KDC takes only armored (FAST) requests and there is no ticket to armor with (no machine TGT, no PKINIT)
  PasswordRejected,   // change_password(): the password service refused the new password (the outcome says why)
  NoPasswordService,  // change_password(): no password service (kpasswd) of the realm answered
};

// What a password change came to.
struct PasswordChangeOutcome {
  explicit PasswordChangeOutcome(allocators::IAllocator& allocator) : message(allocator) {}
  bool answered = false;   // the password service answered (code and message are its)
  uint16_t code = 0;       // kpasswd::kSuccess, kSoftError...
  uint16_t version = 0;    // the protocol version that was answered
  bool has_policy = false;
  PasswordPolicy policy;
  String message;          // describe_kpasswd_result()'s words
};
const char* krb_status_name(KrbStatus status);

struct KerberosIdentity {
  StringView user;       // "alice", "CORP\alice" or "alice@corp.example.com"
  StringView domain;     // the domain field (may be empty)
  StringView password;
  StringView host;       // the server's name as typed: its DNS domain is the realm's when nothing else names one
};

class KerberosClient {
 public:
  static constexpr uint32_t kMaxReferrals = 5;
  KerberosClient(allocators::IAllocator& allocator, IKdcTransport& transport, crypto::IRandom& random, TicketCache& cache, uint64_t (*unix_now)(void* context),
                 void* context)
      : allocator_(allocator), transport_(transport), random_(random), cache_(cache), unix_now_(unix_now), context_(context) {}

  // A ticket for `service` (e.g. "TERMSRV/rdp.corp.example.com") for the identity, copied into `out`.
  KrbStatus get_ticket(const KerberosIdentity& identity, StringView service, Credential* out);
  // Changes the identity's password (identity.password the old one) to `new_password` through the realm's password service. Ok when it was
  // changed (the identity's cached tickets are forgotten: sign in again with the new password); PasswordRejected with the server's reasons
  // in `outcome`; NoPasswordService when none answered; the AS exchange's errors (WrongPassword for a wrong old password...).
  KrbStatus change_password(const KerberosIdentity& identity, StringView new_password, PasswordChangeOutcome* outcome);
  // Where armor tickets come from besides the cache (null: none). Must outlive the client.
  void set_armor_source(IArmorSource* source) { armor_source_ = source; }

  // The last KRB-ERROR's code and the NTSTATUS Windows put in it (0 if none).
  int32_t error_code() const { return error_code_; }
  uint32_t ntstatus() const { return ntstatus_; }
  // The time as the KDC sees it (this clock with the learned offset).
  uint64_t now() const;

  // --- Pieces, public for the tests
  // The realm an identity belongs to (upper case) and the client name, as get_ticket() works them out.
  struct ParsedIdentity {
    StringView name;          // the name to put in the request
    int32_t name_type = 0;
    StringView realm_text;    // before upper-casing
    bool from_host = false;   // the realm is the host's domain
  };
  static bool parse_identity(const KerberosIdentity& identity, ParsedIdentity* out);
  // The DNS domain whose KDCs serve `realm` (lower case): the realm itself, or for a NetBIOS-style name without dots, the domain of `host`
  // whose first label is that name (else the host's own domain).
  static bool kdc_domain(StringView realm, StringView host, String* out);

 private:
  struct FastArmor;
  struct KpasswdRequest;
  // The AS exchange for `service` ("kadmin/changepw"; empty: krbtgt/REALM) with the password.
  KrbStatus as_exchange(String& realm, const PrincipalName& cname, StringView password, StringView host, StringView service, Credential* out);
  KrbStatus tgs_exchange(const Credential& tgt, const PrincipalName& sname, StringView host, Credential* out, bool* referral);
  // An armor of `realm` for an AS-REQ: an AP-REQ with an armor TGT and a fresh subkey, and the armor key from both. False if there is no TGT.
  bool make_armor(StringView realm, FastArmor* out);
  // Sends a request to a KDC of `realm`; the answer (unframed) into `reply`. NoKdc if none answered.
  KrbStatus send(StringView realm, StringView host, ConstByteView request, ByteBuffer* reply);
  bool try_kdc(StringView target, uint16_t port, bool tcp, ConstByteView request, ByteBuffer* reply);
  // One kpasswd exchange with the realm's password service (each server in turn); the answer (unframed) into `reply`.
  KrbStatus send_kpasswd(StringView realm, StringView host, KpasswdRequest& request, ByteBuffer* reply);
  KrbStatus from_error(const KrbError& error);
  uint32_t nonce();
  uint32_t usec();

  allocators::IAllocator& allocator_;
  IKdcTransport& transport_;
  crypto::IRandom& random_;
  TicketCache& cache_;
  uint64_t (*unix_now_)(void*);
  void* context_;
  IArmorSource* armor_source_ = nullptr;
  int32_t error_code_ = 0;
  uint32_t ntstatus_ = 0;
};

}  // namespace network::kerberos
