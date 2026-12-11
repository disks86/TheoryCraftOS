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
//   TicketCache cache(allocator);
//   KerberosClient client(allocator, transport, random, cache, clock, context);
//   Credential ticket(allocator);
//   KrbStatus s = client.get_ticket({"alice@corp.example.com", "", password, "rdp.corp.example.com"}, "TERMSRV/rdp.corp.example.com", &ticket);
#pragma once
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Kerberos/KerberosMessages.hpp"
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
  [[nodiscard]] bool assign(const Credential& other);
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
  KrbStatus as_exchange(String& realm, const PrincipalName& cname, StringView password, StringView host, Credential* tgt);
  KrbStatus tgs_exchange(const Credential& tgt, const PrincipalName& sname, StringView host, Credential* out, bool* referral);
  // Sends a request to a KDC of `realm`; the answer (unframed) into `reply`. NoKdc if none answered.
  KrbStatus send(StringView realm, StringView host, ConstByteView request, ByteBuffer* reply);
  bool try_kdc(StringView target, uint16_t port, bool tcp, ConstByteView request, ByteBuffer* reply);
  KrbStatus from_error(const KrbError& error);
  uint32_t nonce();

  allocators::IAllocator& allocator_;
  IKdcTransport& transport_;
  crypto::IRandom& random_;
  TicketCache& cache_;
  uint64_t (*unix_now_)(void*);
  void* context_;
  int32_t error_code_ = 0;
  uint32_t ntstatus_ = 0;
};

}  // namespace network::kerberos
