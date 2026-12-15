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

// The Kerberos tests' other end, written from RFC 4120, RFC 4121, RFC 4757 and RFC 6806 with its own DER on std::vector (it shares only the
// RFC 3961 cryptography with the client, which tests/KerberosTest.cpp checks against the RFCs' vectors):
//   FakeKdc        a KDC of one realm: the AS exchange with PA-ENC-TIMESTAMP pre-authentication (KDC_ERR_PREAUTH_REQUIRED with ETYPE-INFO2),
//                  the TGS exchange (the PA-TGS-REQ authenticator and its checksum of the request body checked), referrals to other realms
//                  (cross-realm TGTs, KDC_ERR_WRONG_REALM for enterprise names of another realm), clock skew, KRB_ERR_RESPONSE_TOO_BIG
//                  over UDP and the errors Windows sends (with the NTSTATUS in KERB-ERROR-DATA).
//   FakeTransport  the DNS SRV records and the KDCs on their hosts and ports, TCP framing checked.
//   TestAcceptor   the GSS-API Kerberos acceptor (RFC 4121): the AP-REQ decrypted with the service key, the 0x8003 checksum and its flags checked,
//                  an AP-REP with an acceptor subkey, and Wrap/MIC tokens (CFX, with Windows' EC and RRC, or RFC 4757's for rc4-hmac).
#pragma once
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <functional>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>
#include "Crypto/Crypto.hpp"
#include "Crypto/Random.hpp"
#include "Crypto/Rc4.hpp"
#include "Network/Kerberos/KerberosClient.hpp"
#include "Network/Kerberos/KerberosCrypto.hpp"
#include "Utility/ByteBuffer.hpp"

namespace krb_test {
using Bytes = std::vector<uint8_t>;
using network::kerberos::Key;

struct MallocAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return size ? malloc(size) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { free(p); }
};
inline ConstByteView view(const Bytes& v) { return ConstByteView(v.data(), v.size()); }
inline Bytes bytes(const ByteBuffer& b) { return Bytes(b.view().data(), b.view().data() + b.size()); }
inline Bytes bytes(ConstByteView b) { return Bytes(b.data(), b.data() + b.size()); }
inline Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes o;
  for (const Bytes& p : parts) o.insert(o.end(), p.begin(), p.end());
  return o;
}
inline Bytes unhex(const char* s) {
  Bytes v;
  auto nib = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
  for (size_t i = 0; s[i];) {
    if (s[i] == ' ') {
      ++i;
      continue;
    }
    if (!s[i + 1]) break;
    v.push_back(static_cast<uint8_t>(nib(s[i]) * 16 + nib(s[i + 1])));
    i += 2;
  }
  return v;
}
inline StringView sv(const std::string& s) { return StringView(s.data(), s.size()); }

struct ScriptRandom final : crypto::IRandom {
  std::vector<Bytes> script;
  size_t next = 0;
  uint8_t counter = 0x40;
  bool fill(ByteView out) override {
    if (next < script.size() && script[next].size() == out.size()) {
      memcpy(out.data(), script[next].data(), out.size());
      ++next;
      return true;
    }
    for (uint8_t& b : out) b = counter++;
    return true;
  }
};

// --- DER, the test's own ---

inline Bytes tlv(uint8_t tag, const Bytes& content) {
  Bytes o{tag};
  const size_t n = content.size();
  if (n < 0x80) {
    o.push_back(uint8_t(n));
  } else {
    Bytes len;
    for (size_t v = n; v; v >>= 8) len.insert(len.begin(), uint8_t(v));
    o.push_back(uint8_t(0x80 | len.size()));
    o.insert(o.end(), len.begin(), len.end());
  }
  o.insert(o.end(), content.begin(), content.end());
  return o;
}
inline Bytes seq(std::initializer_list<Bytes> parts) { return tlv(0x30, cat(parts)); }
inline Bytes ctx(int n, const Bytes& inner) { return tlv(uint8_t(0xA0 | n), inner); }
inline Bytes app(int n, const Bytes& inner) { return tlv(uint8_t(0x60 | n), inner); }
inline Bytes der_int(int64_t v) {
  Bytes o;
  for (int i = 7; i >= 0; --i) o.push_back(uint8_t(uint64_t(v) >> (8 * i)));
  while (o.size() > 1 && ((o[0] == 0 && !(o[1] & 0x80)) || (o[0] == 0xFF && (o[1] & 0x80)))) o.erase(o.begin());
  return tlv(0x02, o);
}
inline Bytes der_str(const std::string& s) { return tlv(0x1B, Bytes(s.begin(), s.end())); }
inline Bytes der_oct(const Bytes& b) { return tlv(0x04, b); }
inline Bytes der_bits32(uint32_t v) { return tlv(0x03, Bytes{0, uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)}); }
inline int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = unsigned(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  return era * 146097 + int64_t(yoe * 365 + yoe / 4 - yoe / 100 + doy) - 719468;
}
inline Bytes der_time(int64_t unix) {
  int64_t z = unix / 86400 + 719468;
  const int64_t secs = unix % 86400;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = unsigned(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  const unsigned d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
  const int64_t y = int64_t(yoe) + era * 400 + (m <= 2);
  char text[32];
  snprintf(text, sizeof text, "%04d%02u%02u%02d%02d%02dZ", int(y), m, d, int(secs / 3600), int(secs / 60 % 60), int(secs % 60));
  return tlv(0x18, Bytes(text, text + 15));
}
inline Bytes principal(int type, std::initializer_list<std::string> parts) {
  Bytes names;
  for (const std::string& p : parts) names = cat({names, der_str(p)});
  return seq({ctx(0, der_int(type)), ctx(1, tlv(0x30, names))});
}
inline Bytes principal(int type, const std::vector<std::string>& parts) {
  Bytes names;
  for (const std::string& p : parts) names = cat({names, der_str(p)});
  return seq({ctx(0, der_int(type)), ctx(1, tlv(0x30, names))});
}
inline Bytes encrypted(int32_t etype, const Bytes& cipher) { return seq({ctx(0, der_int(etype)), ctx(2, der_oct(cipher))}); }

// A parsed TLV with its children (for constructed ones), and the bytes it came from.
struct Node {
  uint8_t tag = 0;
  Bytes value, raw;
  std::vector<Node> sub;
  // The value inside the explicit tag [n] among the children (null if absent).
  const Node* get(int n) const {
    for (const Node& s : sub)
      if (s.tag == uint8_t(0xA0 | n)) return s.sub.size() == 1 ? &s.sub[0] : nullptr;
    return nullptr;
  }
  int64_t integer() const {
    if (tag != 0x02 || value.empty() || value.size() > 8) return INT64_MIN;
    int64_t v = (value[0] & 0x80) ? -1 : 0;
    for (uint8_t b : value) v = int64_t(uint64_t(v) << 8 | b);
    return v;
  }
  std::string text() const { return std::string(value.begin(), value.end()); }
  int64_t time() const {   // GeneralizedTime YYYYMMDDHHMMSSZ
    if (tag != 0x18 || value.size() < 15) return -1;
    auto num = [&](size_t at, size_t n) {
      int64_t v = 0;
      for (size_t i = at; i < at + n; ++i) v = v * 10 + (value[i] - '0');
      return v;
    };
    return days_from_civil(num(0, 4), unsigned(num(4, 2)), unsigned(num(6, 2))) * 86400 + num(8, 2) * 3600 + num(10, 2) * 60 + num(12, 2);
  }
  uint32_t bits32() const {
    if (tag != 0x03 || value.size() < 2) return 0;
    uint32_t v = 0;
    for (size_t i = 1; i < 5; ++i) v = v << 8 | (i < value.size() ? value[i] : 0);
    return v;
  }
};

inline bool parse_tlvs(const uint8_t* p, size_t n, std::vector<Node>* out, int depth = 0) {
  size_t at = 0;
  while (at < n) {
    if (n - at < 2 || depth > 20) return false;
    Node node;
    const size_t start = at;
    node.tag = p[at++];
    size_t len = p[at++];
    if (len & 0x80) {
      const size_t k = len & 0x7F;
      if (k == 0 || k > 4 || n - at < k) return false;
      len = 0;
      for (size_t i = 0; i < k; ++i) len = len << 8 | p[at++];
    }
    if (len > n - at) return false;
    node.value.assign(p + at, p + at + len);
    node.raw.assign(p + start, p + at + len);
    if ((node.tag & 0x20) && !parse_tlvs(p + at, len, &node.sub, depth + 1)) return false;
    at += len;
    out->push_back(std::move(node));
  }
  return true;
}
inline bool parse(const Bytes& in, Node* out) {
  std::vector<Node> all;
  if (!parse_tlvs(in.data(), in.size(), &all) || all.size() != 1) return false;
  *out = std::move(all[0]);
  return true;
}
inline std::vector<std::string> names_of(const Node* p) {
  std::vector<std::string> v;
  const Node* list = p ? p->get(1) : nullptr;
  if (list)
    for (const Node& s : list->sub) v.push_back(s.text());
  return v;
}
inline std::string joined(const std::vector<std::string>& v) {
  std::string s;
  for (size_t i = 0; i < v.size(); ++i) s += (i ? "/" : "") + v[i];
  return s;
}
inline std::string upper(std::string s) {
  for (char& c : s) c = char(toupper(uint8_t(c)));
  return s;
}

// The RFC 3961 operations on the test's types.
inline Bytes seal(const Key& key, uint32_t usage, const Bytes& plain, crypto::IRandom& random) {
  MallocAllocator a;
  ByteBuffer out(a);
  if (!network::kerberos::encrypt(a, key, usage, view(plain), random, &out)) return {};
  return bytes(out);
}
inline bool open_sealed(const Key& key, uint32_t usage, const Bytes& cipher, Bytes* plain) {
  MallocAllocator a;
  ByteBuffer out(a);
  if (!network::kerberos::decrypt(a, key, usage, view(cipher), &out)) return false;
  *plain = bytes(out);
  return true;
}
inline Key password_key(int32_t etype, const std::string& password, const std::string& salt, const Bytes& params = {}) {
  MallocAllocator a;
  Key k;
  if (!network::kerberos::string_to_key(a, etype, sv(password), sv(salt), view(params), &k)) abort();
  return k;
}
inline Key make_key(int32_t etype, crypto::IRandom& random) {
  Key k;
  if (!network::kerberos::random_key(etype, random, &k)) abort();
  return k;
}
inline Bytes key_der(const Key& k) { return seq({ctx(0, der_int(k.etype)), ctx(1, der_oct(bytes(k.view())))}); }
inline bool key_from(const Node* n, Key* out) {
  const Node* t = n ? n->get(0) : nullptr;
  const Node* v = n ? n->get(1) : nullptr;
  return t && v && v->tag == 0x04 && out->set(int32_t(t->integer()), view(v->value));
}

// --- The KDC ---

namespace kerr {
constexpr int kCPrincipalUnknown = 6, kSPrincipalUnknown = 7, kPolicy = 12, kEtypeNoSupp = 14, kClientRevoked = 18, kKeyExpired = 23, kPreauthFailed = 24,
              kPreauthRequired = 25, kBadIntegrity = 31, kSkew = 37, kModified = 41, kResponseTooBig = 52, kGeneric = 60, kWrongRealm = 68,
              kPreauthExpired = 90, kMorePreauthDataRequired = 91;
}
namespace kpa {   // PA-DATA types
constexpr int kTgsReq = 1, kEncTimestamp = 2, kPkAsReq = 16, kEtypeInfo2 = 19, kPacRequest = 128, kFxCookie = 133, kFxFast = 136, kFxError = 137,
              kEncryptedChallenge = 138, kPacOptions = 167;
}

inline Key cf2(const Key& a, const Key& b, const char* p1, const char* p2) {
  Key k;
  if (!network::kerberos::fx_cf2(a, b, p1, p2, &k)) abort();
  return k;
}
inline Bytes pa_item(int type, const Bytes& value) { return seq({ctx(1, der_int(type)), ctx(2, der_oct(value))}); }
inline Bytes pa_list(const std::vector<Bytes>& items) {
  Bytes all;
  for (const Bytes& i : items) all = cat({all, i});
  return tlv(0x30, all);
}
inline Bytes checksum_der(int32_t type, const Bytes& value) { return seq({ctx(0, der_int(type)), ctx(1, der_oct(value))}); }
inline Bytes make_sum(const Key& key, uint32_t usage, const Bytes& data) {
  MallocAllocator a;
  uint8_t sum[24];
  const int32_t type = network::kerberos::checksum_type_for(key.etype);
  if (!network::kerberos::make_checksum(a, key, type, usage, view(data), sum)) abort();
  return Bytes(sum, sum + network::kerberos::checksum_size(type));
}

struct FakeKdc {
  struct User {
    std::string name, password, salt;   // salt: empty for the default (realm and name)
    int32_t etype = 18;
    Bytes s2kparams;
    int error = 0;          // an error to refuse with after pre-authentication (KDC_ERR_CLIENT_REVOKED...)
    uint32_t ntstatus = 0;  // and the NTSTATUS to put in its e-data
  };
  std::string realm;
  Key krbtgt;
  std::map<std::string, User> users;                    // by name ("alice")
  std::map<std::string, std::string> upns;              // "alice@corp.example.com" -> "alice"
  std::map<std::string, std::string> upn_realms;        // a UPN suffix of another realm -> that realm (KDC_ERR_WRONG_REALM)
  std::map<std::string, Key> services;                  // "TERMSRV/rdp.corp.example.com" -> its key ("kadmin/changepw" for the password service)
  std::map<std::string, std::pair<std::string, Key>> referral_suffixes;   // host suffix -> the realm and the cross-realm key krbtgt/THAT@THIS
  std::map<std::string, Key> trusted;                   // realm -> the key of krbtgt/THIS@realm (cross-realm TGTs from it)
  bool require_preauth = true, preauth_ntstatus = true, always_skew = false;
  int64_t now = 1700000000, skew = 300;
  size_t udp_limit = 1400;
  ScriptRandom random;
  // FAST (RFC 6113).
  bool fast = false;              // offers PA-FX-FAST and answers armored requests
  bool require_fast = false;      // refuses unarmored AS requests (PREAUTH_REQUIRED offering only PA-FX-FAST)
  bool policy_unarmored = false;  // ... with KDC_ERR_POLICY instead
  bool fast_challenge = true;     // inside the armor: PA-ENCRYPTED-CHALLENGE (else PA-ENC-TIMESTAMP)
  bool send_cookie = true;        // PA-FX-COOKIE with PREAUTH_REQUIRED inside the armor
  bool strengthen = true;         // a strengthen key with the AS-REP (always with a TGS-REP and with encrypted challenge)
  int expire_cookie = 0;          // answer this many armored pre-authenticated requests with KDC_ERR_PREAUTH_EXPIRED
  int fast_damage = 0;            // 1 finished checksum wrong, 2 nonce wrong, 3 no KDC challenge, 4 KDC challenge wrong, 5 no strengthen key,
                                  // 6 errors outside the armor, 7 the KDC challenge's time an hour off
  // What was seen.
  int as_requests = 0, tgs_requests = 0, preauth_accepted = 0;
  int fast_as = 0, fast_tgs = 0, challenges = 0, cookies_returned = 0;
  bool saw_pac_request = false, saw_pac_options = false;
  std::string armor_client;       // the client of the last armor ticket
  uint32_t last_options = 0;
  std::vector<int64_t> last_etypes;
  int last_error = 0;
  std::string last_service;

  // The armor of the request being answered (errors and replies go back inside it).
  struct Fast {
    bool active = false;
    Key armor_key;
    int64_t nonce = 0;
  };
  Fast cur;
  std::string issued_cookie;
  int cookie_serial = 0;

  // The error, wrapped in the armor when the request was armored (RFC 6113 5.4.4): PA-FX-ERROR with the error (no e-data) and the METHOD-DATA
  // items in the KrbFastResponse; the outer error the same, its e-data only PA-FX-FAST.
  Bytes error(int code, const std::string& crealm = "", const Bytes& edata = {}, const std::string& e_realm = "") {
    last_error = code;
    if (cur.active && fast_damage != 6) {
      std::vector<Bytes> items{pa_item(kpa::kFxError, plain_error(code, crealm, {}, e_realm))};
      Node md;
      if (!edata.empty() && parse(edata, &md) && md.tag == 0x30 && !md.sub.empty() && md.sub[0].tag == 0x30 && md.sub[0].get(1))
        for (const Node& item : md.sub) items.push_back(item.raw);
      return plain_error(code, crealm, pa_list({pa_item(kpa::kFxFast, fast_reply(items, {}, false, {}))}), e_realm);
    }
    return plain_error(code, crealm, edata, e_realm);
  }
  Bytes plain_error(int code, const std::string& crealm, const Bytes& edata, const std::string& e_realm) {
    Bytes body = cat({ctx(0, der_int(5)), ctx(1, der_int(30)), ctx(4, der_time(now)), ctx(5, der_int(0)), ctx(6, der_int(code))});
    if (!crealm.empty()) body = cat({body, ctx(7, der_str(crealm))});
    body = cat({body, ctx(9, der_str(e_realm.empty() ? realm : e_realm)), ctx(10, principal(2, {"krbtgt", realm}))});
    if (!edata.empty()) body = cat({body, ctx(12, der_oct(edata))});
    return app(30, tlv(0x30, body));
  }
  // PA-FX-FAST-REPLY: [0] KrbFastArmoredRep { [0] EncryptedData of KrbFastResponse { padata, strengthen-key, finished, nonce } (usage 52) }.
  Bytes fast_reply(const std::vector<Bytes>& padata, const Bytes& strengthen_key, bool with_finished, const Bytes& finished) {
    Bytes response = ctx(0, pa_list(padata));
    if (!strengthen_key.empty()) response = cat({response, ctx(1, strengthen_key)});
    if (with_finished) response = cat({response, ctx(2, finished)});
    response = tlv(0x30, cat({response, ctx(3, der_int(cur.nonce + (fast_damage == 2 ? 1 : 0)))}));
    return ctx(0, seq({ctx(0, encrypted(cur.armor_key.etype, seal(cur.armor_key, 52, response, random)))}));
  }
  // KrbFastFinished { timestamp, usec, crealm, cname, ticket-checksum (armor key, usage 53) }.
  Bytes finished(const std::string& crealm, const Bytes& cname, const Bytes& ticket_der) {
    Bytes sum = make_sum(cur.armor_key, 53, ticket_der);
    if (fast_damage == 1) sum[0] ^= 1;
    return seq({ctx(0, der_time(now)), ctx(1, der_int(0)), ctx(2, der_str(crealm)), ctx(3, cname), ctx(4, checksum_der(network::kerberos::checksum_type_for(cur.armor_key.etype), sum))});
  }
  // KERB-ERROR-DATA { data-type 3 (KERB_ERR_TYPE_EXTENDED), data-value: NTSTATUS, reserved, flags (little-endian) }
  static Bytes ntstatus_edata(uint32_t status) {
    Bytes v{uint8_t(status), uint8_t(status >> 8), uint8_t(status >> 16), uint8_t(status >> 24), 0, 0, 0, 0, 1, 0, 0, 0};
    return seq({ctx(1, der_int(3)), ctx(2, der_oct(v))});
  }
  // The realm as asked for: its name, or (as Active Directory takes it) its NetBIOS name, the first label.
  bool is_realm(const std::string& asked) const {
    const std::string u = upper(asked);
    return u == realm || u == realm.substr(0, realm.find('.'));
  }
  std::string salt_of(const User& u) const { return u.salt.empty() ? realm + u.name : u.salt; }
  Key key_of(const User& u) const { return password_key(u.etype, u.password, salt_of(u), u.s2kparams); }

  Bytes ticket(const std::vector<std::string>& sname, const Key& server_key, const Key& session, const std::string& crealm, const std::string& cname) {
    const Bytes part = app(3, seq({ctx(0, der_bits32(0x40e10000)), ctx(1, key_der(session)), ctx(2, der_str(crealm)), ctx(3, principal(1, {cname})),
                                   ctx(4, seq({ctx(0, der_int(1)), ctx(1, der_oct({}))})), ctx(5, der_time(now)), ctx(7, der_time(now + 36000))}));
    return app(1, seq({ctx(0, der_int(5)), ctx(1, der_str(realm)), ctx(2, principal(2, sname)),
                       ctx(3, seq({ctx(0, der_int(server_key.etype)), ctx(1, der_int(2)), ctx(2, der_oct(seal(server_key, 2, part, random)))}))}));
  }
  Bytes enc_rep_part(int application, const Key& session, int64_t nonce, const std::vector<std::string>& sname, const std::string& srealm) {
    return app(application, seq({ctx(0, key_der(session)), ctx(1, seq({seq({ctx(0, der_int(0)), ctx(1, der_time(now))})})), ctx(2, der_int(nonce)),
                                 ctx(4, der_bits32(0x40e10000)), ctx(5, der_time(now)), ctx(6, der_time(now)), ctx(7, der_time(now + 36000)), ctx(9, der_str(srealm)),
                                 ctx(10, principal(2, sname))}));
  }

  Bytes handle(const Bytes& request) {
    cur = Fast();
    Bytes answer = dispatch(request);
    cur = Fast();
    return answer;
  }
  Bytes dispatch(const Bytes& request) {
    Node msg;
    if (!parse(request, &msg) || msg.sub.size() != 1) return error(kerr::kGeneric);
    const Node& body = msg.sub[0];
    const Node* pvno = body.get(1);
    const Node* type = body.get(2);
    const Node* req = body.get(4);
    if (!pvno || pvno->integer() != 5 || !type || !req || req->tag != 0x30) return error(kerr::kGeneric);
    if (msg.tag == 0x6A && type->integer() == 10) return as(body, *req);
    if (msg.tag == 0x6C && type->integer() == 12) return tgs(body, *req);
    return error(kerr::kGeneric);
  }

  static const Node* pa_in(const Node* list, int type) {
    if (!list) return nullptr;
    for (const Node& p : list->sub) {
      const Node* t = p.get(1);
      if (t && t->integer() == type) return p.get(2);
    }
    return nullptr;
  }
  const Node* padata(const Node& body, int type) { return pa_in(body.get(3), type); }

  // An AP-REQ (armor or PA-TGS-REQ): the ticket opened with krbtgt (or a trusted realm's key), the authenticator with its session key.
  struct ApReq {
    Key session, subkey;
    bool has_subkey = false;
    std::string crealm, client;
    std::vector<std::string> cname;
    Node authenticator;   // the Authenticator's SEQUENCE
    int64_t ctime = -1;
  };
  bool open_ap_req(const Bytes& der, uint32_t usage, ApReq* out, int* code) {
    Node apreq;
    *code = kerr::kGeneric;
    if (!parse(der, &apreq) || apreq.tag != 0x6E || apreq.sub.size() != 1) return false;
    const Node& a = apreq.sub[0];
    const Node* tk = a.get(3);
    const Node* auth = a.get(4);
    if (!tk || tk->tag != 0x61 || tk->sub.size() != 1 || !auth) return false;
    const Node& t = tk->sub[0];
    const std::vector<std::string> tsn = names_of(t.get(2));
    const Node* tenc = t.get(3);
    *code = kerr::kSPrincipalUnknown;
    if (tsn.size() != 2 || tsn[0] != "krbtgt" || upper(tsn[1]) != realm || !tenc || !tenc->get(2)) return false;
    const std::string issuer = upper(t.get(1) ? t.get(1)->text() : "");
    Key tkey = krbtgt;
    if (issuer != realm) {
      auto tr = trusted.find(issuer);
      *code = kerr::kGeneric;
      if (tr == trusted.end()) return false;
      tkey = tr->second;
    }
    Bytes plain;
    Node etp;
    *code = kerr::kBadIntegrity;
    if (!open_sealed(tkey, 2, tenc->get(2)->value, &plain) || !parse(plain, &etp) || etp.tag != 0x63 || etp.sub.size() != 1) return false;
    if (!key_from(etp.sub[0].get(1), &out->session)) return false;
    out->crealm = etp.sub[0].get(2) ? etp.sub[0].get(2)->text() : "";
    out->cname = names_of(etp.sub[0].get(3));
    out->client = joined(out->cname);
    Node aed, au;
    if (!parse(auth->raw, &aed) || !aed.get(2) || !open_sealed(out->session, usage, aed.get(2)->value, &plain) || !parse(plain, &au) || au.tag != 0x62 ||
        au.sub.size() != 1)
      return false;
    out->authenticator = au.sub[0];
    const Node& af = out->authenticator;
    if (!af.get(1) || af.get(1)->text() != out->crealm || names_of(af.get(2)) != out->cname) return false;
    out->has_subkey = af.get(6) && key_from(af.get(6), &out->subkey);
    out->ctime = af.get(5) ? af.get(5)->time() : -1;
    *code = kerr::kSkew;
    if (out->ctime < now - skew || out->ctime > now + skew) return false;
    return true;
  }

  // PA-FX-FAST-REQUEST [0] KrbFastArmoredReq { armor [0] OPTIONAL, req-checksum [1], enc-fast-req [2] }: checks the checksum of `checksummed`
  // (usage 50) and opens the KrbFastReq (usage 51) into `inner`. `armor_key` set already for a TGS-REQ; from the AP-REQ armor for an AS-REQ.
  bool open_fast(const Node& fx, const Bytes& checksummed, bool tgs, Node* inner, int* code) {
    Node outer;
    *code = kerr::kGeneric;
    if (!parse(fx.value, &outer) || outer.tag != 0xA0 || outer.sub.size() != 1) return false;
    const Node& armored = outer.sub[0];
    const Node* armor = armored.get(0);
    const Node* ck = armored.get(1);
    const Node* enc = armored.get(2);
    if (!ck || !enc || !enc->get(2)) return false;
    if (tgs) {
      if (armor) return false;   // (the PA-TGS-REQ is the armor)
    } else {
      // FX_FAST_ARMOR_AP_REQUEST: armor key = KRB-FX-CF2(subkey, ticket session key, "subkeyarmor", "ticketarmor").
      if (!armor || !armor->get(0) || armor->get(0)->integer() != 1 || !armor->get(1)) return false;
      ApReq ap;
      if (!open_ap_req(armor->get(1)->value, 11, &ap, code) || !ap.has_subkey) return false;
      armor_client = ap.client;
      cur.armor_key = cf2(ap.subkey, ap.session, "subkeyarmor", "ticketarmor");
    }
    MallocAllocator alloc;
    *code = kerr::kModified;
    if (!ck->get(0) || !ck->get(1) ||
        !network::kerberos::verify_checksum(alloc, cur.armor_key, int32_t(ck->get(0)->integer()), 50, view(checksummed), view(ck->get(1)->value)))
      return false;
    Bytes plain;
    *code = kerr::kBadIntegrity;
    if (!open_sealed(cur.armor_key, 51, enc->get(2)->value, &plain) || !parse(plain, inner) || inner->tag != 0x30 || !inner->get(1) || !inner->get(2)) return false;
    return true;
  }

  Bytes as(const Node& outer_body, const Node& outer_req) {
    ++as_requests;
    // Armored: the KrbFastReq's padata and body are the request.
    Node fast_req;
    const Node* list = outer_body.get(3);
    const Node* reqp = &outer_req;
    if (const Node* fx = padata(outer_body, kpa::kFxFast)) {
      if (!fast) return error(kerr::kGeneric);
      int code;
      if (!open_fast(*fx, outer_req.raw, false, &fast_req, &code)) return error(code);
      cur.active = true;
      ++fast_as;
      list = fast_req.get(1);
      reqp = fast_req.get(2);
      if (const Node* c = pa_in(list, kpa::kFxCookie); c && !issued_cookie.empty() && c->text() == issued_cookie) ++cookies_returned;
      if (const Node* po = pa_in(list, kpa::kPacOptions)) {
        Node p;
        saw_pac_options = parse(po->value, &p) && p.get(0) && (p.get(0)->bits32() & 0x80000000u);
      }
    }
    const Node& req = *reqp;
    const Node* options = req.get(0);
    const Node* cname = req.get(1);
    const Node* rrealm = req.get(2);
    const Node* sname = req.get(3);
    const Node* till = req.get(5);
    const Node* nonce = req.get(7);
    const Node* etypes = req.get(8);
    if (!options || !cname || !rrealm || !sname || !till || !nonce || !etypes) return error(kerr::kGeneric);
    cur.nonce = nonce->integer();
    last_options = options->bits32();
    last_etypes.clear();
    for (const Node& e : etypes->sub) last_etypes.push_back(e.integer());
    saw_pac_request = false;
    if (const Node* pac = pa_in(list, kpa::kPacRequest)) {
      Node p;
      saw_pac_request = parse(pac->value, &p) && p.get(0) && p.get(0)->tag == 0x01 && p.get(0)->value == Bytes{0xFF};
    }
    if (!is_realm(rrealm->text())) return error(kerr::kWrongRealm, realm);
    const std::vector<std::string> sn = names_of(sname);
    const bool changepw = sn == std::vector<std::string>{"kadmin", "changepw"};
    if (!changepw && (sn.size() != 2 || sn[0] != "krbtgt" || !is_realm(sn[1]))) return error(kerr::kSPrincipalUnknown);
    if (changepw && !services.count("kadmin/changepw")) return error(kerr::kSPrincipalUnknown);
    // The client: a principal name, or an enterprise name (RFC 6806 5) the KDC canonicalizes.
    const Node* ntype = cname->get(0);
    const std::vector<std::string> cn = names_of(cname);
    if (!ntype || cn.size() != 1) return error(kerr::kCPrincipalUnknown);
    std::string name = cn[0];
    if (ntype->integer() == 10) {
      const size_t at = name.rfind('@');
      auto u = upns.find(name);
      if (u == upns.end()) {
        auto other = at == std::string::npos ? upn_realms.end() : upn_realms.find(name.substr(at + 1));
        if (other != upn_realms.end()) return error(kerr::kWrongRealm, other->second);
        return error(kerr::kCPrincipalUnknown);
      }
      name = u->second;
    } else if (ntype->integer() != 1) {
      return error(kerr::kCPrincipalUnknown);
    }
    auto found = users.find(name);
    if (found == users.end()) return error(kerr::kCPrincipalUnknown, "", preauth_ntstatus ? ntstatus_edata(0xC0000064) : Bytes{});
    const User& user = found->second;
    bool offered = false;
    for (int64_t e : last_etypes) offered |= e == user.etype;
    if (!offered) return error(kerr::kEtypeNoSupp);
    const Key key = key_of(user);
    if (always_skew) return error(kerr::kSkew);
    if (!cur.active && require_fast && policy_unarmored) return error(kerr::kPolicy);
    // Pre-authentication (RFC 4120 5.2.7.2): PA-ENC-TIMESTAMP, its key named by ETYPE-INFO2; inside the armor PA-ENCRYPTED-CHALLENGE (RFC 6113 5.4.6).
    const Node* ts = pa_in(list, kpa::kEncTimestamp);
    const Node* challenge = cur.active ? pa_in(list, kpa::kEncryptedChallenge) : nullptr;
    if (!cur.active && require_fast) ts = nullptr;   // (only armored requests count)
    bool challenged = false;
    if (!ts && !challenge) {
      if (require_preauth || (cur.active && fast_challenge)) {
        Bytes info = seq({ctx(0, der_int(user.etype)), ctx(1, der_str(salt_of(user)))});
        if (!user.s2kparams.empty()) info = seq({ctx(0, der_int(user.etype)), ctx(1, der_str(salt_of(user))), ctx(2, der_oct(user.s2kparams))});
        std::vector<Bytes> methods{pa_item(kpa::kEtypeInfo2, seq({info}))};
        if (cur.active) {
          methods.push_back(pa_item(fast_challenge ? kpa::kEncryptedChallenge : kpa::kEncTimestamp, {}));
          if (send_cookie) {
            issued_cookie = "cookie-" + std::to_string(++cookie_serial);
            methods.push_back(pa_item(kpa::kFxCookie, Bytes(issued_cookie.begin(), issued_cookie.end())));
          }
        } else {
          if (!require_fast) methods.push_back(pa_item(kpa::kEncTimestamp, {}));
          methods.push_back(pa_item(kpa::kPkAsReq, {}));
          if (fast) methods.push_back(pa_item(kpa::kFxFast, {}));
        }
        return error(kerr::kPreauthRequired, "", pa_list(methods));
      }
    } else {
      if (cur.active && expire_cookie > 0) {
        --expire_cookie;
        return error(kerr::kPreauthExpired);
      }
      const Node* pa = challenge ? challenge : ts;
      Key with = key;
      uint32_t usage = 1;
      if (challenge) {
        with = cf2(cur.armor_key, key, "clientchallengearmor", "challengelongterm");
        usage = 54;
      }
      Node ed, tsenc;
      Bytes plain;
      if (!parse(pa->value, &ed) || !ed.get(0) || !ed.get(2) || ed.get(0)->integer() != with.etype) return error(kerr::kEtypeNoSupp);
      if (!open_sealed(with, usage, ed.get(2)->value, &plain)) return error(kerr::kPreauthFailed, "", preauth_ntstatus ? ntstatus_edata(0xC000006A) : Bytes{});
      if (!parse(plain, &tsenc) || !tsenc.get(0)) return error(kerr::kGeneric);
      const int64_t t = tsenc.get(0)->time();
      if (t < now - skew || t > now + skew) return error(kerr::kSkew);
      ++preauth_accepted;
      if (challenge) {
        ++challenges;
        challenged = true;
      }
    }
    if (user.error && !(changepw && user.error == kerr::kKeyExpired)) return error(user.error, "", user.ntstatus ? ntstatus_edata(user.ntstatus) : Bytes{});
    const Key session = make_key(int32_t(last_etypes[0]), random);
    const std::vector<std::string> server_name = changepw ? std::vector<std::string>{"kadmin", "changepw"} : std::vector<std::string>{"krbtgt", realm};
    const Bytes t = ticket(server_name, changepw ? services["kadmin/changepw"] : krbtgt, session, realm, user.name);
    const Bytes part = enc_rep_part(25, session, nonce->integer(), server_name, realm);
    const Bytes info = seq({ctx(0, der_int(user.etype)), ctx(1, der_str(salt_of(user)))});
    const Bytes etype_info = pa_item(kpa::kEtypeInfo2, seq({info}));
    if (!cur.active)
      return app(11, seq({ctx(0, der_int(5)), ctx(1, der_int(11)), ctx(2, tlv(0x30, etype_info)), ctx(3, der_str(realm)), ctx(4, principal(1, {user.name})),
                          ctx(5, t), ctx(6, encrypted(key.etype, seal(key, 3, part, random)))}));
    // Armored: the reply key strengthened (KRB-FX-CF2(strengthen-key, reply key, "strengthenkey", "replykey")), the KDC's challenge, finished.
    std::vector<Bytes> fast_padata{etype_info};
    if (challenged && fast_damage != 3) {
      const Key kdc_key = cf2(cur.armor_key, key, "kdcchallengearmor", "challengelongterm");
      const Bytes ts_plain = seq({ctx(0, der_time(now + (fast_damage == 7 ? 3600 : 0))), ctx(1, der_int(0))});
      Bytes sealed = seal(kdc_key, 55, ts_plain, random);
      if (fast_damage == 4) sealed[sealed.size() / 2] ^= 1;
      fast_padata.push_back(pa_item(kpa::kEncryptedChallenge, encrypted(kdc_key.etype, sealed)));
    }
    Key reply_key = key;
    Bytes strengthen_der;
    if ((strengthen || challenged) && fast_damage != 5) {
      const Key sk = make_key(key.etype, random);
      strengthen_der = key_der(sk);
      reply_key = cf2(sk, key, "strengthenkey", "replykey");
    }
    const Bytes client = principal(1, {user.name});
    const Bytes fx = fast_reply(fast_padata, strengthen_der, true, finished(realm, client, t));
    return app(11, seq({ctx(0, der_int(5)), ctx(1, der_int(11)), ctx(2, tlv(0x30, pa_item(kpa::kFxFast, fx))), ctx(3, der_str(realm)), ctx(4, client), ctx(5, t),
                        ctx(6, encrypted(reply_key.etype, seal(reply_key, 3, part, random)))}));
  }

  Bytes tgs(const Node& body, const Node& outer_req) {
    ++tgs_requests;
    const Node* ap = padata(body, kpa::kTgsReq);
    if (!ap) return error(kerr::kGeneric);
    last_options = outer_req.get(0) ? outer_req.get(0)->bits32() : 0;
    // PA-TGS-REQ: AP-REQ [APPLICATION 14] { pvno, msg-type 14, ap-options, ticket, authenticator }
    ApReq a;
    int code;
    if (!open_ap_req(ap->value, 7, &a, &code)) return error(code);
    const Node& af = a.authenticator;
    // The authenticator (usage 7) carries the checksum of the request body (usage 6).
    const Node* ck = af.get(3);
    MallocAllocator alloc;
    if (!ck || !ck->get(0) || !ck->get(1) ||
        !network::kerberos::verify_checksum(alloc, a.session, int32_t(ck->get(0)->integer()), 6, view(outer_req.raw), view(ck->get(1)->value)))
      return error(kerr::kModified);
    // Armored by the TGT (RFC 6113 5.4.1.1): armor key = KRB-FX-CF2(authenticator subkey, TGT session key, ...); the checksum covers the AP-REQ.
    Node fast_req;
    const Node* reqp = &outer_req;
    if (const Node* fx = padata(body, kpa::kFxFast)) {
      if (!fast || !a.has_subkey) return error(kerr::kGeneric);
      cur.armor_key = cf2(a.subkey, a.session, "subkeyarmor", "ticketarmor");
      if (!open_fast(*fx, ap->value, true, &fast_req, &code)) return error(code);
      cur.active = true;
      ++fast_tgs;
      reqp = fast_req.get(2);
      if (const Node* po = pa_in(fast_req.get(1), kpa::kPacOptions)) {
        Node p;
        saw_pac_options = parse(po->value, &p) && p.get(0) && (p.get(0)->bits32() & 0x80000000u);
      }
    }
    const Node& req = *reqp;
    const Node* sname = req.get(3);
    const Node* nonce = req.get(7);
    const Node* rrealm = req.get(2);
    if (!sname || !nonce || !rrealm) return error(kerr::kGeneric);
    cur.nonce = nonce->integer();
    if (!is_realm(rrealm->text())) return error(kerr::kWrongRealm, realm);
    // A subkey in the authenticator encrypts the reply (usage 9); else the session key (usage 8).
    Key reply_key = a.session;
    uint32_t reply_usage = 8;
    if (a.has_subkey) {
      reply_key = a.subkey;
      reply_usage = 9;
    }
    const std::vector<std::string> sn = names_of(sname);
    last_service = joined(sn);
    std::vector<std::string> issued = sn;
    Key server_key, new_session = make_key(a.session.etype, random);
    auto svc = services.find(last_service);
    if (svc != services.end()) {
      server_key = svc->second;
    } else {
      // Another realm's host: a referral TGT (RFC 6806 8), krbtgt/THAT@THIS.
      bool referred = false;
      const std::string host = sn.size() == 2 ? sn[1] : "";
      for (auto& r : referral_suffixes)
        if (host.size() > r.first.size() && host.compare(host.size() - r.first.size(), r.first.size(), r.first) == 0) {
          issued = {"krbtgt", r.second.first};
          server_key = r.second.second;
          referred = true;
          break;
        }
      if (!referred) return error(kerr::kSPrincipalUnknown, "", preauth_ntstatus ? ntstatus_edata(0xC000018B) : Bytes{});
    }
    const Bytes nt = ticket(issued, server_key, new_session, a.crealm, a.cname.empty() ? "" : a.cname[0]);
    const Bytes part = enc_rep_part(26, new_session, nonce->integer(), issued, realm);
    const Bytes client = principal(1, a.cname);
    Bytes padata_field;
    if (cur.active) {
      const Key sk = make_key(reply_key.etype, random);
      reply_key = cf2(sk, reply_key, "strengthenkey", "replykey");
      padata_field = ctx(2, tlv(0x30, pa_item(kpa::kFxFast, fast_reply({}, fast_damage == 5 ? Bytes{} : key_der(sk), true, finished(a.crealm, client, nt)))));
    }
    return app(13, seq({ctx(0, der_int(5)), ctx(1, der_int(13)), padata_field, ctx(3, der_str(a.crealm)), ctx(4, client), ctx(5, nt),
                        ctx(6, encrypted(reply_key.etype, seal(reply_key, reply_usage, part, random)))}));
  }
};

// The password service (kpasswd, port 464) of a FakeKdc's realm: version 1 and RFC 3244's 0xFF80, the AP-REQ for kadmin/changepw checked (its
// subkey seals the KRB-PRIV), the sender's address checked, Active Directory's password policy (length, complexity, history) answered with
// KRB5_KPASSWD_SOFTERROR and the 30-byte policy, and the result in a KRB-PRIV under the subkey (or a KRB-ERROR).
struct FakeKpasswd {
  FakeKdc* kdc = nullptr;
  ScriptRandom random;
  bool accept_v1 = true, accept_v2 = true;   // 1 and 0xFF80
  uint32_t min_length = 0, history = 0;      // policy
  bool complex = false;
  uint64_t min_age = 0;                      // (100 ns units; only reported)
  bool ad_policy = true;                     // a refusal carries the 30-byte policy (else text)
  int force_code = -1;                       // answer every request with this result code and force_text
  std::string force_text;
  bool error_reply = false;                  // answer with a KRB-ERROR (AP-REP length 0) whose e-data holds the result
  bool reply_subkey = false;                 // an AP-REP subkey (then the reply KRB-PRIV is sealed with it)
  int skew_ap = 0;                           // 1: the AP-REP's ctime is wrong
  Bytes want_address;                        // the s-address the KRB-PRIV must name (type 2 for 4 bytes, 24 for 16)
  int want_type = 0;                         // 0: not checked
  std::map<std::string, std::vector<std::string>> used;   // passwords each user had
  // What was seen.
  int requests = 0;
  uint16_t last_version = 0;
  std::string last_user, last_password, why;
  int last_addr_type = -1;
  Bytes last_addr;

  static Bytes be16(uint32_t v) { return {uint8_t(v >> 8), uint8_t(v)}; }
  static Bytes result(int code, const Bytes& text) { return cat({be16(uint32_t(code)), text}); }
  static Bytes policy_blob(uint32_t len, uint32_t hist, uint32_t props, uint64_t max_age, uint64_t min_age) {
    Bytes b{0, 0};
    for (uint32_t v : {len, hist, props})
      for (int i = 3; i >= 0; --i) b.push_back(uint8_t(v >> (8 * i)));
    for (uint64_t v : {max_age, min_age})
      for (int i = 7; i >= 0; --i) b.push_back(uint8_t(v >> (8 * i)));
    return b;
  }
  static bool complex_enough(const std::string& p) {
    int kinds = 0;
    bool upper_ = false, lower_ = false, digit = false, other = false;
    for (char c : p) {
      upper_ |= isupper(uint8_t(c)) != 0;
      lower_ |= islower(uint8_t(c)) != 0;
      digit |= isdigit(uint8_t(c)) != 0;
      other |= !isalnum(uint8_t(c));
    }
    kinds = int(upper_) + int(lower_) + int(digit) + int(other);
    return kinds >= 3;
  }

  Bytes fail_message(int error_code, int code) {
    const Bytes e = kdc->plain_error(error_code, "", result(code, Bytes()), "");
    return cat({be16(uint32_t(6 + e.size())), be16(1), be16(0), e});
  }

  Bytes handle(const Bytes& m) {
    ++requests;
    if (m.size() < 6) return fail_message(kerr::kGeneric, 1);
    const size_t length = size_t(m[0]) << 8 | m[1], version = size_t(m[2]) << 8 | m[3], ap_len = size_t(m[4]) << 8 | m[5];
    if (length != m.size() || ap_len > m.size() - 6) return fail_message(kerr::kGeneric, 1);
    last_version = uint16_t(version);
    const Bytes ap_req(m.begin() + 6, m.begin() + 6 + long(ap_len)), priv(m.begin() + 6 + long(ap_len), m.end());
    // The AP-REQ: the ticket for kadmin/changepw, the authenticator with a subkey and a sequence number.
    Node apreq;
    if (!parse(ap_req, &apreq) || apreq.tag != 0x6E || apreq.sub.size() != 1 || !apreq.sub[0].get(3) || !apreq.sub[0].get(4)) return fail_message(kerr::kGeneric, 1);
    const Node& tk = *apreq.sub[0].get(3);
    if (tk.tag != 0x61 || tk.sub.size() != 1 || names_of(tk.sub[0].get(2)) != std::vector<std::string>{"kadmin", "changepw"} || !tk.sub[0].get(3)) {
      why = "not a changepw ticket";
      return fail_message(kerr::kGeneric, 3);
    }
    Bytes plain;
    Node etp, aed, au;
    if (!open_sealed(kdc->services["kadmin/changepw"], 2, tk.sub[0].get(3)->get(2)->value, &plain) || !parse(plain, &etp) || etp.tag != 0x63) {
      why = "ticket";
      return fail_message(kerr::kModified, 3);
    }
    Key session, subkey;
    if (!key_from(etp.sub[0].get(1), &session)) return fail_message(kerr::kGeneric, 3);
    const std::string client = joined(names_of(etp.sub[0].get(3)));
    if (!parse(apreq.sub[0].get(4)->raw, &aed) || !aed.get(2) || !open_sealed(session, 11, aed.get(2)->value, &plain) || !parse(plain, &au) || au.tag != 0x62) {
      why = "authenticator";
      return fail_message(kerr::kModified, 3);
    }
    const Node& af = au.sub[0];
    if (!af.get(6) || !key_from(af.get(6), &subkey) || !af.get(7) || !af.get(5) || !af.get(4)) {
      why = "no subkey or sequence number";
      return fail_message(kerr::kGeneric, 1);
    }
    const Bytes ctime = af.get(5)->raw, cusec = af.get(4)->raw;
    // The KRB-PRIV: [APPLICATION 21] { pvno, msg-type 21, enc-part (the subkey, usage 13) }.
    Node pm, part;
    if (!parse(priv, &pm) || pm.tag != 0x75 || pm.sub.size() != 1 || !pm.sub[0].get(1) || pm.sub[0].get(1)->integer() != 21 || !pm.sub[0].get(3) ||
        !pm.sub[0].get(3)->get(2) || !open_sealed(subkey, 13, pm.sub[0].get(3)->get(2)->value, &plain) || !parse(plain, &part) || part.tag != 0x7C) {
      why = "KRB-PRIV";
      return fail_message(kerr::kModified, 1);
    }
    const Node& pf = part.sub[0];
    const Node* addr = pf.get(4);
    if (!pf.get(0) || !addr || !addr->get(0) || !addr->get(1) || !pf.get(3) || pf.get(3)->integer() != af.get(7)->integer()) {
      why = "KRB-PRIV fields";
      return fail_message(kerr::kGeneric, 1);
    }
    last_addr_type = int(addr->get(0)->integer());
    last_addr = addr->get(1)->value;
    std::string password;
    int code = 0;
    Bytes text;
    if (want_type && (last_addr_type != want_type || last_addr != want_address)) {
      why = "s-address";
      code = 1;
    } else if (version == 1 && accept_v1) {
      password.assign(pf.get(0)->value.begin(), pf.get(0)->value.end());
    } else if (version == 0xFF80 && accept_v2) {
      Node cd;
      if (!parse(pf.get(0)->value, &cd) || cd.tag != 0x30 || !cd.get(0) || cd.get(1) || cd.get(2)) {
        code = 1;
      } else {
        password.assign(cd.get(0)->value.begin(), cd.get(0)->value.end());
      }
    } else {
      code = 6;   // KRB5_KPASSWD_BAD_VERSION
    }
    last_user = client;
    if (code == 0) {
      last_password = password;
      FakeKdc::User& user = kdc->users[client];
      std::vector<std::string>& old = used[client];
      bool reused = password == user.password;
      for (size_t i = 0; i < old.size() && i + 1 < history; ++i) reused |= old[old.size() - 1 - i] == password;
      if (force_code >= 0) {
        code = force_code;
        text.assign(force_text.begin(), force_text.end());
      } else if (password.size() < min_length || (complex && !complex_enough(password)) || (history && reused)) {
        code = 4;
        text = ad_policy ? policy_blob(min_length, history, complex ? 1 : 0, 0, min_age) : Bytes{'P', 'o', 'l', 'i', 'c', 'y'};
      } else {
        old.push_back(user.password);
        user.password = password;
        if (user.error == kerr::kKeyExpired) user.error = 0;
      }
    }
    if (error_reply) {
      const Bytes e = kdc->plain_error(kerr::kGeneric, "", result(code, text), "");
      return cat({be16(uint32_t(6 + e.size())), be16(1), be16(0), e});
    }
    // AP-REP { EncAPRepPart (usage 12): ctime, cusec, subkey?, seq }, and the KRB-PRIV with the result under the reply key (usage 13).
    Key reply_key = subkey;
    Bytes rep_body = cat({ctx(0, skew_ap ? der_time(1) : ctime), ctx(1, cusec)});
    if (reply_subkey) {
      reply_key = make_key(subkey.etype, random);
      rep_body = cat({rep_body, ctx(2, key_der(reply_key))});
    }
    rep_body = cat({rep_body, ctx(3, der_int(4242))});
    const Bytes ap_rep = app(15, seq({ctx(0, der_int(5)), ctx(1, der_int(15)), ctx(2, encrypted(session.etype, seal(session, 12, app(27, tlv(0x30, rep_body)), random)))}));
    const Bytes enc_part = app(28, seq({ctx(0, der_oct(result(code, text))), ctx(1, der_time(kdc->now)), ctx(3, der_int(4242)),
                                        ctx(4, seq({ctx(0, der_int(2)), ctx(1, der_oct({10, 0, 0, 1}))}))}));
    const Bytes krb_priv = app(21, seq({ctx(0, der_int(5)), ctx(1, der_int(21)), ctx(3, encrypted(reply_key.etype, seal(reply_key, 13, enc_part, random)))}));
    return cat({be16(uint32_t(6 + ap_rep.size() + krb_priv.size())), be16(1), be16(uint32_t(ap_rep.size())), ap_rep, krb_priv});
  }
};

// The DNS records and the KDCs on their hosts. Every exchange is logged ("tcp host:port", "udp host:port", "srv name").
struct FakeTransport final : network::kerberos::IKdcTransport {
  struct Target {
    std::string host;
    uint16_t port;
  };
  std::map<std::string, std::vector<Target>> srv;
  std::map<std::string, FakeKdc*> kdcs;   // "host:port" -> its KDC (TCP and UDP)
  std::map<std::string, FakeKpasswd*> kpasswds;   // "host:464" -> its password service (TCP and UDP)
  Bytes local_tcp{10, 0, 0, 9};          // the address TCP requests leave from (exchange_built); UDP's is not known
  std::vector<std::string> log;
  std::function<void(Bytes&)> mangle;     // damages the replies, for the parsers' tests
  bool exchange_built(StringView host, uint16_t port, bool tcp, BuildRequest build, void* context, ByteBuffer* reply) override {
    MallocAllocator a;
    ByteBuffer request(a);
    if (!build(context, tcp ? view(local_tcp) : ConstByteView(), &request)) return false;
    return exchange(host, port, tcp, request.view(), reply);
  }
  uint32_t lookup_service(StringView name, ArrayView<network::SrvRecord> out) override {
    const std::string n(name.data(), name.size());
    log.push_back("srv " + n);
    auto it = srv.find(n);
    if (it == srv.end()) return 0;
    uint32_t count = 0;
    for (const Target& t : it->second) {
      if (count >= out.size()) break;
      network::SrvRecord& r = out[count++];
      r = network::SrvRecord();
      r.port = t.port;
      memcpy(r.target, t.host.data(), t.host.size() < 253 ? t.host.size() : 253);
      r.target[t.host.size() < 253 ? t.host.size() : 253] = 0;
    }
    return count;
  }
  bool exchange(StringView host, uint16_t port, bool tcp, ConstByteView request, ByteBuffer* reply) override {
    const std::string where = std::string(host.data(), host.size()) + ":" + std::to_string(port);
    log.push_back((tcp ? "tcp " : "udp ") + where);
    auto it = kdcs.find(where);
    auto pw = kpasswds.find(where);
    if (it == kdcs.end() && pw == kpasswds.end()) return false;
    Bytes req = bytes(request);
    if (tcp) {
      // RFC 4120 7.2.2: four bytes of length, the top bit clear.
      if (req.size() < 4) return false;
      const size_t n = size_t(req[0]) << 24 | size_t(req[1]) << 16 | size_t(req[2]) << 8 | req[3];
      if ((req[0] & 0x80) || n != req.size() - 4) return false;
      req.erase(req.begin(), req.begin() + 4);
    }
    Bytes answer;
    if (pw != kpasswds.end()) {
      answer = pw->second->handle(req);
    } else {
      answer = it->second->handle(req);
      if (!tcp && answer.size() > it->second->udp_limit) answer = it->second->error(kerr::kResponseTooBig);
    }
    if (mangle) mangle(answer);
    if (tcp) {
      const size_t n = answer.size();
      answer.insert(answer.begin(), {uint8_t(n >> 24), uint8_t(n >> 16), uint8_t(n >> 8), uint8_t(n)});
    }
    return reply->append(view(answer));
  }
  bool logged(const std::string& entry) const {
    for (const std::string& l : log)
      if (l == entry) return true;
    return false;
  }
};

// --- The GSS-API acceptor (RFC 4121, RFC 4757 7) ---

struct TestAcceptor {
  Key service_key;
  ScriptRandom random;
  // How it answers.
  bool send_subkey = true;         // an acceptor subkey in the AP-REP (as Windows sends)
  uint16_t ec = 0;                 // the EC of its sealed Wrap tokens
  bool windows_rotation = false;   // rotates them by RRC + EC, as Windows does (MS-KILE 3.4.5.4.1)
  int error_code = 0;              // answers the AP-REQ with this KRB-ERROR instead
  int64_t now = 1700000000;
  Bytes expected_binding;          // the hash of the channel binding that the checksum must have (empty: none)
  // What it found.
  std::string why;                 // why accept() failed
  uint32_t checksum_flags = 0, ap_options = 0;
  std::string client, client_realm;
  Key session, initiator_subkey, context_key;
  bool acceptor_subkey = false, rc4 = false;
  uint64_t send_seq = 0, recv_seq = 0;

  static Bytes frame(const Bytes& inner) {
    static const uint8_t krb5[] = {0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x12, 0x01, 0x02, 0x02};
    return tlv(0x60, cat({Bytes(krb5, krb5 + 11), inner}));
  }
  static bool unframe(const Bytes& token, Bytes* inner) {
    static const uint8_t krb5[] = {0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x12, 0x01, 0x02, 0x02};
    std::vector<Node> top;
    // (the inner token is not DER: parse only the outer tag and the OID)
    if (token.size() < 2 || token[0] != 0x60) return false;
    size_t at = 1, len = token[at++];
    if (len & 0x80) {
      const size_t k = len & 0x7F;
      if (k == 0 || k > 4 || token.size() - at < k) return false;
      len = 0;
      for (size_t i = 0; i < k; ++i) len = len << 8 | token[at++];
    }
    if (len != token.size() - at || len < 11 || memcmp(token.data() + at, krb5, 11) != 0) return false;
    inner->assign(token.begin() + at + 11, token.end());
    return true;
  }

  // The initiator's InitialContextToken; the AP-REP (or KRB-ERROR) token into `reply`.
  bool accept(const Bytes& token, Bytes* reply) {
    Bytes inner;
    if (!unframe(token, &inner) || inner.size() < 2 || inner[0] != 0x01 || inner[1] != 0x00) return fail("not an InitialContextToken");
    inner.erase(inner.begin(), inner.begin() + 2);
    Node apreq;
    if (!parse(inner, &apreq) || apreq.tag != 0x6E || apreq.sub.size() != 1) return fail("not an AP-REQ");
    const Node& a = apreq.sub[0];
    if (!a.get(0) || a.get(0)->integer() != 5 || !a.get(1) || a.get(1)->integer() != 14 || !a.get(2)) return fail("AP-REQ header");
    ap_options = a.get(2)->bits32();
    const Node* tk = a.get(3);
    const Node* auth = a.get(4);
    if (!tk || tk->tag != 0x61 || tk->sub.size() != 1 || !auth || !auth->get(2)) return fail("AP-REQ fields");
    const Node* tenc = tk->sub[0].get(3);
    Bytes plain;
    Node etp;
    if (!tenc || !tenc->get(2) || !open_sealed(service_key, 2, tenc->get(2)->value, &plain) || !parse(plain, &etp) || etp.tag != 0x63) return fail("ticket");
    if (!key_from(etp.sub[0].get(1), &session)) return fail("ticket key");
    client_realm = etp.sub[0].get(2) ? etp.sub[0].get(2)->text() : "";
    client = joined(names_of(etp.sub[0].get(3)));
    if (error_code) {
      // KRB-ERROR [APPLICATION 30], as a GSS token 03 00.
      const Bytes e = app(30, seq({ctx(0, der_int(5)), ctx(1, der_int(30)), ctx(4, der_time(now)), ctx(5, der_int(0)), ctx(6, der_int(error_code)),
                                   ctx(9, der_str(client_realm)), ctx(10, principal(2, {"TERMSRV", "x"}))}));
      *reply = frame(cat({Bytes{0x03, 0x00}, e}));
      return true;
    }
    Node au;
    if (auth->get(0)->integer() != session.etype || !open_sealed(session, 11, auth->get(2)->value, &plain) || !parse(plain, &au) || au.tag != 0x62) return fail("authenticator");
    const Node& f = au.sub[0];
    if (!f.get(1) || f.get(1)->text() != client_realm || joined(names_of(f.get(2))) != client) return fail("authenticator client");
    // RFC 4121 4.1.1: cksumtype 0x8003, Lgth 16, Bnd, Flags.
    const Node* ck = f.get(3);
    if (!ck || !ck->get(0) || ck->get(0)->integer() != 0x8003 || !ck->get(1)) return fail("no GSS checksum");
    const Bytes& c = ck->get(1)->value;
    if (c.size() < 24 || c[0] != 16 || c[1] || c[2] || c[3]) return fail("GSS checksum length");
    const Bytes bound = expected_binding.empty() ? Bytes(16, 0) : expected_binding;
    if (Bytes(c.begin() + 4, c.begin() + 20) != bound) return fail("channel bindings");
    checksum_flags = uint32_t(c[20]) | uint32_t(c[21]) << 8 | uint32_t(c[22]) << 16 | uint32_t(c[23]) << 24;
    if (checksum_flags & 1) return fail("delegation asked for");
    if (c.size() != 24) return fail("GSS checksum extensions");
    const int64_t ctime = f.get(5) ? f.get(5)->time() : -1;
    const int64_t cusec = f.get(4) ? f.get(4)->integer() : -1;
    if (ctime < now - 300 || ctime > now + 300) return fail("authenticator time");
    if (!key_from(f.get(6), &initiator_subkey)) return fail("no initiator subkey");
    if (!f.get(7)) return fail("no sequence number");
    recv_seq = uint64_t(f.get(7)->integer());
    rc4 = session.etype == 23;
    // The AP-REP: EncAPRepPart [APPLICATION 27] { ctime, cusec, subkey, seq-number } with the session key (usage 12).
    send_seq = 0x12345678 & 0x7FFFFFFF;
    acceptor_subkey = send_subkey;
    context_key = send_subkey ? make_key(session.etype, random) : initiator_subkey;
    Bytes part = cat({ctx(0, der_time(ctime)), ctx(1, der_int(cusec))});
    if (send_subkey) part = cat({part, ctx(2, key_der(context_key))});
    part = app(27, tlv(0x30, cat({part, ctx(3, der_int(int64_t(send_seq)))})));
    const Bytes rep = app(15, seq({ctx(0, der_int(5)), ctx(1, der_int(15)), ctx(2, encrypted(session.etype, seal(session, 12, part, random)))}));
    *reply = frame(cat({Bytes{0x02, 0x00}, rep}));
    return true;
  }
  bool fail(const char* reason) {
    why = reason;
    return false;
  }

  // CFX (RFC 4121 4.2.6).
  static void be64(Bytes& b, size_t at, uint64_t v) {
    for (int i = 0; i < 8; ++i) b[at + i] = uint8_t(v >> (56 - 8 * i));
  }
  static uint64_t get64(const Bytes& b, size_t at) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = v << 8 | b[at + i];
    return v;
  }
  static void rotate_right(Bytes& b, size_t at, size_t count) {
    const size_t n = b.size() - at;
    if (!n) return;
    count %= n;
    Bytes copy(b.begin() + at, b.end());
    for (size_t i = 0; i < n; ++i) b[at + (i + count) % n] = copy[i];
  }
  uint8_t flags(bool sealed) const { return uint8_t(1 | (sealed ? 2 : 0) | (acceptor_subkey ? 4 : 0)); }
  int32_t cksum() const { return network::kerberos::checksum_type_for(context_key.etype); }

  Bytes wrap(const Bytes& message) {
    if (rc4) return wrap_rc4(message);
    Bytes header{0x05, 0x04, flags(true), 0xFF, uint8_t(ec >> 8), uint8_t(ec), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    be64(header, 8, send_seq++);
    const Bytes plain = cat({message, Bytes(ec, 0xEE), header});
    const Bytes e = seal(context_key, 22, plain, random);
    const uint16_t rrc = 28;
    header[6] = 0;
    header[7] = rrc;
    Bytes token = cat({header, e});
    rotate_right(token, 16, windows_rotation ? rrc + ec : rrc);
    return token;
  }
  bool unwrap(const Bytes& token, Bytes* message) {
    if (rc4) return unwrap_rc4(token, message);
    if (token.size() < 16 || token[0] != 0x05 || token[1] != 0x04 || token[3] != 0xFF) return fail("not a Wrap token");
    const uint8_t want = uint8_t(2 | (acceptor_subkey ? 4 : 0));
    if (token[2] != want) return fail("Wrap flags");
    const size_t ec_in = size_t(token[4]) << 8 | token[5], rrc = size_t(token[6]) << 8 | token[7];
    Bytes body(token.begin() + 16, token.end());
    // left by RRC
    if (!body.empty()) {
      Bytes copy = body;
      for (size_t i = 0; i < body.size(); ++i) body[i] = copy[(i + rrc) % body.size()];
    }
    Bytes plain;
    if (!open_sealed(context_key, 24, body, &plain) || plain.size() < 16 + ec_in) return fail("Wrap decryption");
    Bytes copy(plain.end() - 16, plain.end()), header(token.begin(), token.begin() + 16);
    header[6] = header[7] = 0;
    if (copy != header) return fail("Wrap header copy");
    if (get64(token, 8) != recv_seq) return fail("Wrap sequence");
    ++recv_seq;
    message->assign(plain.begin(), plain.end() - 16 - ec_in);
    return true;
  }
  Bytes mic(const Bytes& message) {
    if (rc4) return mic_rc4(message);
    Bytes header{0x04, 0x04, uint8_t(1 | (acceptor_subkey ? 4 : 0)), 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0};
    be64(header, 8, send_seq++);
    MallocAllocator a;
    uint8_t sum[24];
    if (!network::kerberos::make_checksum(a, context_key, cksum(), 23, view(cat({message, header})), sum)) return {};
    return cat({header, Bytes(sum, sum + network::kerberos::checksum_size(cksum()))});
  }
  bool verify_mic(const Bytes& message, const Bytes& token) {
    if (rc4) return verify_mic_rc4(message, token);
    if (token.size() < 16 || token[0] != 0x04 || token[1] != 0x04 || token[2] != uint8_t(acceptor_subkey ? 4 : 0)) return fail("MIC header");
    MallocAllocator a;
    const Bytes header(token.begin(), token.begin() + 16), sum(token.begin() + 16, token.end());
    if (!network::kerberos::verify_checksum(a, context_key, cksum(), 25, view(cat({message, header})), view(sum))) return fail("MIC checksum");
    if (get64(token, 8) != recv_seq) return fail("MIC sequence");
    ++recv_seq;
    return true;
  }

  // RFC 4757 7.2 and 7.3 (the rc4-hmac GSS tokens). The context key is the session key or a subkey of the same type.
  static void hmac_md5(const Bytes& key, const Bytes& data, uint8_t out[16]) { crypto::hmac(crypto::HashKind::Md5, view(key), view(data), out); }
  Bytes rc4_cksum(uint32_t usage, const Bytes& header8, const Bytes& rest) const {
    uint8_t ksign[16], md5[16], mac[16];
    static const char kSig[] = "signaturekey";
    hmac_md5(bytes(context_key.view()), Bytes(kSig, kSig + 13), ksign);
    crypto::Hasher h(crypto::HashKind::Md5);
    const Bytes all = cat({Bytes{uint8_t(usage), 0, 0, 0}, header8, rest});
    h.update(view(all));
    h.finish(md5);
    hmac_md5(Bytes(ksign, ksign + 16), Bytes(md5, md5 + 16), mac);
    return Bytes(mac, mac + 8);
  }
  static Bytes rc4_apply(const Bytes& key, const Bytes& data) {
    crypto::Rc4 r;
    Bytes out = data;
    if (!r.set_key(view(key))) abort();
    r.apply(ByteView(out.data(), out.size()));
    return out;
  }
  Bytes derive(const Bytes& key, const Bytes& data) const {
    uint8_t t[16], o[16];
    hmac_md5(key, Bytes{0, 0, 0, 0}, t);
    hmac_md5(Bytes(t, t + 16), data, o);
    return Bytes(o, o + 16);
  }
  Bytes seq_plain(uint64_t n, bool from_acceptor) const {
    const uint8_t d = from_acceptor ? 0xFF : 0x00;
    return Bytes{uint8_t(n >> 24), uint8_t(n >> 16), uint8_t(n >> 8), uint8_t(n), d, d, d, d};
  }
  Bytes klocal() const {
    Bytes k = bytes(context_key.view());
    for (uint8_t& b : k) b ^= 0xF0;
    return k;
  }
  Bytes wrap_rc4(const Bytes& message) {
    const Bytes header{0x02, 0x01, 0x11, 0x00, 0x10, 0x00, 0xFF, 0xFF};
    const Bytes conf{1, 2, 3, 4, 5, 6, 7, 8}, data = cat({message, Bytes{1}});
    const Bytes sum = rc4_cksum(13, header, cat({conf, data}));
    const Bytes sp = seq_plain(send_seq++, true);
    const Bytes kcrypt = derive(klocal(), Bytes(sp.begin(), sp.begin() + 4));
    const Bytes sealed = rc4_apply(kcrypt, cat({conf, data}));
    const Bytes snd = rc4_apply(derive(bytes(context_key.view()), sum), sp);
    return frame(cat({header, snd, sum, sealed}));
  }
  bool unwrap_rc4(const Bytes& token, Bytes* message) {
    Bytes inner;
    if (!unframe(token, &inner) || inner.size() < 33) return fail("rc4 Wrap framing");
    const Bytes header(inner.begin(), inner.begin() + 8), snd(inner.begin() + 8, inner.begin() + 16), sum(inner.begin() + 16, inner.begin() + 24);
    if (header != Bytes{0x02, 0x01, 0x11, 0x00, 0x10, 0x00, 0xFF, 0xFF}) return fail("rc4 Wrap header");
    const Bytes sp = rc4_apply(derive(bytes(context_key.view()), sum), snd);
    if (sp != seq_plain(recv_seq, false)) return fail("rc4 Wrap sequence");
    const Bytes kcrypt = derive(klocal(), Bytes(sp.begin(), sp.begin() + 4));
    const Bytes plain = rc4_apply(kcrypt, Bytes(inner.begin() + 24, inner.end()));
    if (rc4_cksum(13, header, plain) != sum) return fail("rc4 Wrap checksum");
    const uint8_t pad = plain.back();
    if (pad < 1 || pad > 8 || plain.size() < 8 + size_t(pad)) return fail("rc4 Wrap padding");
    ++recv_seq;
    message->assign(plain.begin() + 8, plain.end() - pad);
    return true;
  }
  Bytes mic_rc4(const Bytes& message) {
    const Bytes header{0x01, 0x01, 0x11, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
    const Bytes sum = rc4_cksum(15, header, message);
    const Bytes snd = rc4_apply(derive(bytes(context_key.view()), sum), seq_plain(send_seq++, true));
    return frame(cat({header, snd, sum}));
  }
  bool verify_mic_rc4(const Bytes& message, const Bytes& token) {
    Bytes inner;
    if (!unframe(token, &inner) || inner.size() != 24) return fail("rc4 MIC framing");
    const Bytes header(inner.begin(), inner.begin() + 8), snd(inner.begin() + 8, inner.begin() + 16), sum(inner.begin() + 16, inner.end());
    if (header != Bytes{0x01, 0x01, 0x11, 0x00, 0xFF, 0xFF, 0xFF, 0xFF} || rc4_cksum(15, header, message) != sum) return fail("rc4 MIC checksum");
    if (rc4_apply(derive(bytes(context_key.view()), sum), snd) != seq_plain(recv_seq, false)) return fail("rc4 MIC sequence");
    ++recv_seq;
    return true;
  }
};

// A domain for the tests: CORP.EXAMPLE.COM (its KDC dc1.corp.example.com, by SRV over TCP) with the users alice (aes256), carol (aes128 with
// a salt and 4096 iterations), dave (rc4-hmac), erin (aes256-sha384) and the server TERMSRV/rdp.corp.example.com.
struct TestDomain {
  FakeKdc kdc;
  FakeKpasswd kpasswd;
  FakeTransport transport;
  ScriptRandom random;
  Key termsrv;
  explicit TestDomain(int32_t service_etype = 18) {
    kdc.realm = "CORP.EXAMPLE.COM";
    kdc.krbtgt = make_key(18, kdc.random);
    auto add = [&](const std::string& name, const std::string& password, int32_t etype, const std::string& salt = "", Bytes params = {}) {
      FakeKdc::User u;
      u.name = name;
      u.password = password;
      u.etype = etype;
      u.salt = salt;
      u.s2kparams = params;
      kdc.users[name] = u;
      kdc.upns[name + "@corp.example.com"] = name;
    };
    add("alice", "S3cret!", 18);
    add("carol", "pässwörd", 17, "CORP.EXAMPLE.COMhostcarol", {0, 0, 0x10, 0});
    add("dave", "rc4 password", 23);
    add("erin", "sha2 password", 20);
    termsrv = make_key(service_etype, kdc.random);
    kdc.services["TERMSRV/rdp.corp.example.com"] = termsrv;
    transport.srv["_kerberos._tcp.corp.example.com"] = {{"dc1.corp.example.com", 88}};
    transport.kdcs["dc1.corp.example.com:88"] = &kdc;
    // The password service: kadmin/changepw, on the domain controller by SRV over TCP.
    kdc.services["kadmin/changepw"] = make_key(18, kdc.random);
    kpasswd.kdc = &kdc;
    transport.srv["_kpasswd._tcp.corp.example.com"] = {{"dc1.corp.example.com", 464}};
    transport.kpasswds["dc1.corp.example.com:464"] = &kpasswd;
  }
};

}  // namespace krb_test
